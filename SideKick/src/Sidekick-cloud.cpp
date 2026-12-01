#include <Arduino.h>
#include <FS.h>
#include <LittleFS.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <IOTK_ESPAsyncServer.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <sys/stat.h>
#include <stdarg.h>
#include <mbedtls/x509.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <ssl_client.h>
#include <new>
#include "Sidekick-cloud.h"
#include "GambainoCommon.h"
#include "IOTK_WifiConfig.h"
#include "HttpsRootCAs.h"
#include <esp_heap_caps.h>

extern TaskHandle_t logSendTaskHandle; // Sidekick.cpp: woken to post an answer at once

namespace {
constexpr char LITTLEFS_MOUNT[] = "/littlefs";
constexpr char SPOOL_DIR[] = "/cloud";
constexpr char SPOOL_FILE[] = "/cloud/spool.txt";
constexpr char OFFSET_FILE[] = "/cloud/sent";
constexpr char NVS_NAMESPACE[] = "sk_cloud";
// All production SideKicks post to this single public ingest route. The token
// remains per SideKick/site and is the only cloud setting stored in NVS.
constexpr char CLOUD_INGEST_URL[] = "https://public.brewtal.one/api/ingest";
constexpr char CLOUD_HOST[] = "public.brewtal.one";
// ~1,300 records: more than a day of 4 Povotos every 5 min.
constexpr size_t SPOOL_MAX_BYTES = 600UL * 1024UL;
constexpr size_t RECORD_MAX_BYTES = 1024;
// Small posts: TLS needs two ~16.7 KB contiguous buffers and the heap is
// fragmented; 8 records still drain a day of backlog in ~40 min.
constexpr size_t POST_MAX_RECORDS = 8;
constexpr size_t POST_MAX_BYTES = 3072;
// Debug mode keeps about one post of records; more is dropped (see cashCloudLogRecord).
constexpr size_t DEBUG_MAX_PENDING_BYTES = 4096;
std::atomic<unsigned long> backlogsDropped{0};

SemaphoreHandle_t spoolMutex = nullptr;
bool spoolReady = false;

// Phase 2: with nothing to send, the SideKick still posts every POLL_MS, and
// the cloud answers each post with the pending requests of this site (one
// TLS connection per minute at most). LogSend hands them to loop(), which
// sends them to the Povotos (the ESP-NOW sends stay in one task).
constexpr unsigned long POLL_MS = 60000;
// One request at a time, in a single buffer owned by whoever the flag says
// (false: LogSend may write it; true: loop() reads and sends it, then clears
// the flag). LogSend waits for the buffer instead of queueing: the cloud marks
// requests as sent when it answers, so a request dropped here is lost. Before
// 2026-11-30 a 3-slot queue plus two working copies took 5.5 KB of the byte
// heap that the TLS handshakes need.
constexpr size_t COMMAND_MAX_BYTES = 1100;
constexpr unsigned long COMMAND_HANDOFF_WAIT_MS = 3000;
char commandJson[COMMAND_MAX_BYTES];
std::atomic<bool> commandPending{false};
std::atomic<unsigned long> commandsReceived{0};
std::atomic<unsigned long> commandsForwarded{0};
std::atomic<unsigned long> commandsUndeliverable{0};

// Batch state: only the latest version of each Povoto, in RAM (not spooled);
// posted with the history while newer than the last one the cloud accepted.
// A reboot loses it, but the Povoto sends a new one every slot.
constexpr size_t STATE_MAX_BYTES = 400;
// One per Povoto of the site (4 at most): each slot is static RAM taken from
// the byte heap that the TLS handshakes need.
constexpr int STATE_SLOTS = 4;
struct CloudState {
  uint8_t num;            // PovotoNum, 0 = free slot
  uint32_t version;       // bumped on every state received
  uint32_t sentVersion;   // version the cloud accepted
  char json[STATE_MAX_BYTES];
};
CloudState cloudStates[STATE_SLOTS];  // guarded by spoolMutex

// Written by the web task, read by LogSend under the mutex.
String cloudToken;
std::atomic<bool> cloudConfigured{false};
// Bumped on every settings change: a whoami answer for older settings is dropped.
std::atomic<uint32_t> cloudConfigGeneration{0};

// Site of the token, asked to the cloud (GET /api/whoami): >0 site, 0 unknown, -1 invalid token.
constexpr unsigned long WHOAMI_RETRY_MS = 5UL * 60UL * 1000UL;
std::atomic<int> cloudSite{0};
std::atomic<unsigned long> lastWhoamiMs{0};
// Name of the site (cloud table sidekicks), written by LogSend, read by the web task.
char cloudSiteName[48] = "";
portMUX_TYPE cloudSiteNameMux = portMUX_INITIALIZER_UNLOCKED;

// Reads the JSON string value of key ("name") from the whoami answer.
String jsonStringField(const String &body, const char *key) {
  const String pattern = String("\"") + key + "\":\"";
  int pos = body.indexOf(pattern);
  if (pos < 0) return String();
  String value;
  for (pos += pattern.length(); pos < (int)body.length() && body[pos] != '"'; ++pos) {
    if (body[pos] == '\\' && pos + 1 < (int)body.length()) {
      const char escaped = body[++pos];
      if (escaped == 'u') { pos += 4; value += '?'; }   // non-ASCII: not needed here
      else value += escaped == 'n' || escaped == 't' ? ' ' : escaped;
    }
    else value += body[pos];
  }
  return value;
}

std::atomic<unsigned long> recordsSpooled{0};
std::atomic<unsigned long> recordsDropped{0};
std::atomic<unsigned long> recordsPosted{0};
std::atomic<unsigned long> statesPosted{0};
std::atomic<unsigned long> postsFailed{0};
std::atomic<int> lastHttpCode{0};
// Of the last failed post: the TLS error (mbedtls, 0 = none) and the largest
// free block just before connecting; there is no serial to read them from.
std::atomic<int> lastFailTlsError{0};
std::atomic<unsigned> lastFailLargestBlock{0};
std::atomic<unsigned long> lastPostOkMs{0};
std::atomic<unsigned long> lastPostAttemptMs{0};

// Certificate diagnosis, after a post refused with "certificate verification
// failed" (at most every CERT_DIAG_RETRY_MS): what the server sent and why the
// firmware roots do not accept it. Written by LogSend, read by the web task.
constexpr unsigned long CERT_DIAG_RETRY_MS = 10UL * 60UL * 1000UL;
std::atomic<unsigned long> lastCertDiagMs{0};
char certDiag[480] = "";
portMUX_TYPE certDiagMux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<size_t> pendingBytes{0};

// stat() on the VFS path: unlike LittleFS.open()/exists(), a missing file is
// not logged as an error. The spool files are absent whenever everything was
// sent, and LogSend looks at them every 15 s.
bool fileSize(const char *path, size_t &size) {
  char full[48];
  snprintf(full, sizeof(full), "%s%s", LITTLEFS_MOUNT, path);
  struct stat info;
  if (stat(full, &info) != 0) return false;
  size = (size_t)info.st_size;
  return true;
}

// Callers hold spoolMutex.
size_t readOffset() {
  size_t size;
  if (!fileSize(OFFSET_FILE, size)) return 0;
  File file = LittleFS.open(OFFSET_FILE, "r");
  if (!file) return 0;
  const size_t offset = (size_t)file.parseInt();
  file.close();
  return offset;
}

bool writeOffset(size_t offset) {
  File file = LittleFS.open(OFFSET_FILE, "w");
  if (!file) return false;
  const bool ok = file.print((unsigned long)offset) > 0;
  file.close();
  return ok;
}

size_t spoolSize() {
  size_t size;
  return fileSize(SPOOL_FILE, size) ? size : 0;
}

void clearSpool() {
  size_t size;
  if (fileSize(SPOOL_FILE, size)) LittleFS.remove(SPOOL_FILE);
  if (fileSize(OFFSET_FILE, size)) LittleFS.remove(OFFSET_FILE);
  pendingBytes = 0;
}

void updatePending() {
  const size_t size = spoolSize();
  const size_t offset = readOffset();
  pendingBytes = size > offset ? size - offset : 0;
}

void loadConfig() {
  Preferences store;
  if (!store.begin(NVS_NAMESPACE, true)) return;
  cloudToken = store.getString("token", "");
  store.end();
  cloudConfigured = cloudToken.length();
}

// Connection settings field (web task): the token only. The endpoint is fixed.
bool saveTokenSetting(const char *value) {
  String text(value);
  text.trim();
  if (!spoolMutex || xSemaphoreTake(spoolMutex, pdMS_TO_TICKS(500)) != pdTRUE) return false;
  bool saved = true;
  if (text != cloudToken) {
    Preferences store;
    saved = store.begin(NVS_NAMESPACE, false) && store.putString("token", text) == text.length();
    store.end();
    if (saved) {
      cloudToken = text;
      cloudConfigured = cloudToken.length();
      ++cloudConfigGeneration;
      cloudSite = 0;
      lastWhoamiMs = 0;
    }
  }
  xSemaphoreGive(spoolMutex);
  return saved;
}

// The token itself never leaves the SideKick: the page only learns whether it is set.
void getTokenSetting(char *buf, size_t size) {
  if (!spoolMutex || xSemaphoreTake(spoolMutex, pdMS_TO_TICKS(500)) != pdTRUE) return;
  strlcpy(buf, cloudToken.length() ? "*" : "", size);
  xSemaphoreGive(spoolMutex);
}

bool setTokenSetting(const char *value) { return saveTokenSetting(value); }

// LogSend task: asks the cloud which site the token belongs to, while unknown.
void refreshCloudSite() {
  if (cloudSite != 0) return;
  const unsigned long last = lastWhoamiMs;
  if (last && millis() - last < WHOAMI_RETRY_MS) return;
  String url(CLOUD_INGEST_URL), token;
  if (xSemaphoreTake(spoolMutex, portMAX_DELAY) != pdTRUE) return;
  token = cloudToken;
  const uint32_t generation = cloudConfigGeneration;
  xSemaphoreGive(spoolMutex);
  // the whoami route sits next to the ingest one
  if (!token.length() || !url.endsWith("/api/ingest")) return;
  lastWhoamiMs = millis() | 1UL;
  url = url.substring(0, url.length() - strlen("ingest")) + "whoami";

  WiFiClientSecure client;
  client.setCACert(httpsRootCAs);
  client.setTimeout(10);          // seconds
  client.setHandshakeTimeout(10); // seconds
  HTTPClient http;
  if (!http.begin(client, url)) return;
  http.setConnectTimeout(10000);
  http.setTimeout(10000);
  http.addHeader("Authorization", "Bearer " + token);
  const int code = http.GET();
  const String body = code > 0 ? http.getString() : String();
  http.end();
  if (generation != cloudConfigGeneration) return;

  const int sitePos = body.indexOf("\"site\":");
  if (code == 200 && sitePos >= 0 && body.substring(sitePos + 7).toInt() > 0) {
    const String name = jsonStringField(body, "name");
    portENTER_CRITICAL(&cloudSiteNameMux);
    strlcpy(cloudSiteName, name.c_str(), sizeof(cloudSiteName));
    portEXIT_CRITICAL(&cloudSiteNameMux);
    cloudSite = body.substring(sitePos + 7).toInt();
  }
  // A Worker without /api/whoami answers 401 too, but with the Access page.
  else if (code == 401 && body.indexOf("invalid token") >= 0)
    cloudSite = -1;
  else
    Serial.printf("[CLOUD] whoami failed: %d\n", code);
}

} // namespace

bool initCloudLog() {
  spoolMutex = xSemaphoreCreateMutex();
  if (!spoolMutex) return false;
  loadConfig();
  // The partition holds only this spool; a blank or old SPIFFS image is formatted.
  if (!LittleFS.begin(true, LITTLEFS_MOUNT)) {
    Serial.println("[CLOUD] LittleFS unavailable; cloud log disabled");
    return false;
  }
  if (!LittleFS.exists(SPOOL_DIR)) LittleFS.mkdir(SPOOL_DIR);
  if (readOffset() > spoolSize()) clearSpool();
  updatePending();
  spoolReady = true;
  return true;
}

void cashCloudLogRecord(const char *record) {
  if (!spoolReady || !record) return;
  const size_t length = strnlen(record, RECORD_MAX_BYTES + 1);
  if (length < 2 || length > RECORD_MAX_BYTES || record[0] != '{' ||
      record[length - 1] != '}' || memchr(record, '\n', length)) {
    Serial.println("[CLOUD] Invalid record ignored");
    ++recordsDropped;
    return;
  }
  // The loop must not wait long behind an HTTP read of the spool.
  if (xSemaphoreTake(spoolMutex, pdMS_TO_TICKS(200)) != pdTRUE) {
    ++recordsDropped;
    return;
  }
  // Debug (a bench, by IP): no backlog. A test only needs current data, so
  // what could not be sent is dropped instead of being replayed in order.
  if (debugging && pendingBytes > DEBUG_MAX_PENDING_BYTES) {
    clearSpool();
    ++backlogsDropped;
    Serial.println("[CLOUD] Debug mode: unsent backlog dropped");
  }
  bool ok = false;
  if (spoolSize() + length + 1 <= SPOOL_MAX_BYTES) {
    File file = LittleFS.open(SPOOL_FILE, FILE_APPEND);
    if (file) {
      ok = file.write((const uint8_t *)record, length) == length && file.write('\n') == 1;
      file.close();
    }
  }
  if (ok) {
    ++recordsSpooled;
    pendingBytes += length + 1;
  } else {
    ++recordsDropped;
  }
  xSemaphoreGive(spoolMutex);
  // An answer to a cloud request, or a new set point / rule copy: post now,
  // the set point page is waiting for them.
  if (ok && logSendTaskHandle && (strstr(record, "\"k\":\"ack\"") || strstr(record, "\"k\":\"sp\"") ||
                                  strstr(record, "\"k\":\"r\""))) {
    xTaskNotifyGive(logSendTaskHandle);
  }
}

void cashCloudState(const char *state) {
  if (!spoolReady || !state) return;
  const size_t length = strnlen(state, STATE_MAX_BYTES);
  const char *numKey = strstr(state, "\"p\":");
  const int num = numKey ? atoi(numKey + 4) : 0;
  if (length < 2 || length >= STATE_MAX_BYTES || state[0] != '{' || state[length - 1] != '}' ||
      memchr(state, '\n', length) || num < 1 || num > 99) {
    Serial.println("[CLOUD] Invalid state ignored");
    return;
  }
  if (xSemaphoreTake(spoolMutex, pdMS_TO_TICKS(200)) != pdTRUE) return;
  CloudState *slot = nullptr;
  for (CloudState &candidate : cloudStates) {
    if (candidate.num == num) { slot = &candidate; break; }
    if (!slot && candidate.num == 0) slot = &candidate;
  }
  if (slot) {
    slot->num = num;
    memcpy(slot->json, state, length + 1);
    ++slot->version;
  }
  else Serial.println("[CLOUD] No room for another Povoto state");
  xSemaphoreGive(spoolMutex);
}

static void appendf(char *buf, size_t size, const char *format, ...) {
  const size_t used = strlen(buf);
  if (used + 1 >= size) return;
  va_list args;
  va_start(args, format);
  vsnprintf(buf + used, size - used, format, args);
  va_end(args);
}

// Parent of child: a firmware root with the child's issuer name, else the next
// certificate the server sent.
static const mbedtls_x509_crt *findChainParent(const mbedtls_x509_crt *child, const mbedtls_x509_crt *roots,
                                               bool &isRoot) {
  for (const mbedtls_x509_crt *root = roots; root && root->version; root = root->next) {
    if (root->subject_raw.len == child->issuer_raw.len &&
        memcmp(root->subject_raw.p, child->issuer_raw.p, child->issuer_raw.len) == 0) {
      isRoot = true;
      return root;
    }
  }
  isRoot = false;
  return child->next && child->next->version ? child->next : nullptr;
}

// mbedtls return code of the signature of child checked with the parent key
// (0 = good; a failure here is what the verification reports as "not trusted").
static int checkChainSignature(const mbedtls_x509_crt *child, const mbedtls_x509_crt *parent) {
  const mbedtls_md_info_t *md = mbedtls_md_info_from_type(child->sig_md);
  if (!md) return -1;
  unsigned char hash[MBEDTLS_MD_MAX_SIZE];
  const int ret = mbedtls_md(md, child->tbs.p, child->tbs.len, hash);
  if (ret) return ret;
  return mbedtls_pk_verify_ext(child->sig_pk, child->sig_opts, const_cast<mbedtls_pk_context *>(&parent->pk),
                               child->sig_md, hash, mbedtls_md_get_size(md), child->sig.p, child->sig.len);
}

// LogSend task. Repeats the verified connection with its own ssl_client
// context, so the verification flags and the chain the handshake saw can be
// read before the context is freed (WiFiClientSecure frees it on failure).
// Then verifies that chain again against the firmware roots, outside the
// handshake: OK there and flags in the handshake point to the handshake
// conditions (memory), not to the certificate.
static void diagnoseCloudCertificate() {
  // From the heap, only while the check runs (after the failed post).
  char *text = (char *)calloc(1, sizeof(certDiag));
  if (!text) return;
  constexpr size_t TEXT_SIZE = sizeof(certDiag);
  constexpr int MAX_CERTS = 4;
  uint8_t *der[MAX_CERTS] = {};
  size_t derLength[MAX_CERTS] = {};
  int certs = 0;
  const char *rootPem = httpsRootCAs;
  appendf(text, TEXT_SIZE, "Certificate check (byte heap %u, largest block %u):<br>",
          (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  IPAddress ip;
  sslclient_context *probe = new (std::nothrow) sslclient_context;
  if (!probe) appendf(text, TEXT_SIZE, "&nbsp;&nbsp;no memory for the check<br>");
  else if (!WiFi.hostByName(CLOUD_HOST, ip)) appendf(text, TEXT_SIZE, "&nbsp;&nbsp;DNS failed<br>");
  else {
    ssl_init(probe);
    probe->handshake_timeout = 10000; // ms
    const int ret = start_ssl_client(probe, ip, 443, CLOUD_HOST, 10000, rootPem, false, nullptr, nullptr,
                                     nullptr, nullptr, false, nullptr);
    const uint32_t flags = mbedtls_ssl_get_verify_result(&probe->ssl_ctx);
    appendf(text, TEXT_SIZE, "&nbsp;&nbsp;handshake %s (%d), ip %s, verify flags 0x%X", ret >= 0 ? "OK" : "failed",
            ret, ip.toString().c_str(), (unsigned)flags);
    if (flags && flags != 0xFFFFFFFFu) {
      char info[200];
      if (mbedtls_x509_crt_verify_info(info, sizeof(info), "", flags) < 0) info[0] = '\0';
      for (char *c = info; *c; ++c) if (*c == '\n') *c = ';';
      appendf(text, TEXT_SIZE, ": %s", info);
    }
    appendf(text, TEXT_SIZE, "<br>");
    stop_ssl_socket(probe, rootPem, nullptr, nullptr);
  }
  delete probe;

  // mbedtls frees the chain of a failed handshake: read it again without verification.
  {
    WiFiClientSecure insecure;
    insecure.setInsecure();
    insecure.setTimeout(10);          // seconds
    insecure.setHandshakeTimeout(10); // seconds
    if (!insecure.connect(CLOUD_HOST, 443)) {
      appendf(text, TEXT_SIZE, "&nbsp;&nbsp;connection without verification failed: -0x%X<br>",
              (unsigned)-insecure.lastError(nullptr, 0));
    }
    else {
      for (const mbedtls_x509_crt *cert = insecure.getPeerCertificate(); cert && cert->version && certs < MAX_CERTS;
           cert = cert->next) {
        der[certs] = (uint8_t *)malloc(cert->raw.len);
        if (!der[certs]) break;
        memcpy(der[certs], cert->raw.p, cert->raw.len);
        derLength[certs++] = cert->raw.len;
      }
    }
    insecure.stop();
  }

  if (certs) {
    // Parsed after the connections are closed: their TLS buffers are free again.
    mbedtls_x509_crt chain, roots;
    mbedtls_x509_crt_init(&chain);
    mbedtls_x509_crt_init(&roots);
    int ret = 0;
    for (int i = 0; i < certs && ret == 0; ++i) ret = mbedtls_x509_crt_parse_der(&chain, der[i], derLength[i]);
    const int rootsRet = mbedtls_x509_crt_parse(&roots, (const unsigned char *)rootPem, strlen(rootPem) + 1);
    if (ret != 0) appendf(text, TEXT_SIZE, "&nbsp;&nbsp;chain parse error -0x%X<br>", (unsigned)-ret);
    else if (rootsRet < 0) appendf(text, TEXT_SIZE, "&nbsp;&nbsp;roots parse error -0x%X<br>", (unsigned)-rootsRet);
    else {
      char leafIssuer[64];
      if (mbedtls_x509_dn_gets(leafIssuer, sizeof(leafIssuer), &chain.issuer) < 0) strcpy(leafIssuer, "?");
      appendf(text, TEXT_SIZE, "&nbsp;&nbsp;chain: %d certificates, leaf issuer %s<br>", certs, leafIssuer);
      // Each signature of the chain (mbedtls code, 0 = good), then the whole
      // verification, outside the handshake.
      appendf(text, TEXT_SIZE, "&nbsp;&nbsp;outside the handshake (byte heap %u): signatures",
              (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
      for (const mbedtls_x509_crt *child = &chain; child && child->version;) {
        bool parentIsRoot = false;
        const mbedtls_x509_crt *parent = findChainParent(child, &roots, parentIsRoot);
        if (!parent) {
          appendf(text, TEXT_SIZE, " (no parent)");
          break;
        }
        const int sig = checkChainSignature(child, parent);
        appendf(text, TEXT_SIZE, " %s%X", sig ? "-0x" : "", (unsigned)(sig < 0 ? -sig : sig));
        if (parentIsRoot) break;
        child = parent;
      }
      uint32_t flags = 0;
      ret = mbedtls_x509_crt_verify(&chain, &roots, nullptr, CLOUD_HOST, &flags, nullptr, nullptr);
      appendf(text, TEXT_SIZE, "; verify %s0x%X flags 0x%X<br>", ret ? "-" : "", (unsigned)(ret < 0 ? -ret : ret),
              (unsigned)flags);
    }
    mbedtls_x509_crt_free(&chain);
    mbedtls_x509_crt_free(&roots);
  }
  for (int i = 0; i < certs; ++i) free(der[i]);

  portENTER_CRITICAL(&certDiagMux);
  memcpy(certDiag, text, sizeof(certDiag));
  portEXIT_CRITICAL(&certDiagMux);
  Serial.printf("[CLOUD] %s\n", text);
  free(text);
}

void sendCloudLog() {
  if (!spoolReady || WiFi.status() != WL_CONNECTED) return;
  refreshCloudSite();

  // Copy the settings and the next records under the lock; post without it.
  String url(CLOUD_INGEST_URL), token;
  String body;
  size_t count = 0;
  size_t nextOffset = 0;
  if (xSemaphoreTake(spoolMutex, portMAX_DELAY) != pdTRUE) return;
  token = cloudToken;
  size_t queued = 0;
  const unsigned long lastAttempt = lastPostAttemptMs;
  const bool pollDue = !lastAttempt || millis() - lastAttempt >= POLL_MS;
  if (url.length() && token.length() && fileSize(SPOOL_FILE, queued) && queued) {
    File file = LittleFS.open(SPOOL_FILE, "r");
    const size_t offset = readOffset();
    if (file && file.seek(offset)) {
      body.reserve(POST_MAX_BYTES + RECORD_MAX_BYTES + 32);
      nextOffset = offset;
      while (count < POST_MAX_RECORDS && body.length() < POST_MAX_BYTES && file.available()) {
        String line = file.readStringUntil('\n');
        nextOffset += line.length() + 1;
        line.trim();
        if (!line.length()) continue;
        // One JSON record per line: a damaged line costs only itself.
        body += line;
        body += '\n';
        ++count;
      }
    }
    if (file) file.close();
  }
  // Batch states newer than the cloud has ride in the same post (one TLS
  // connection), each with the version that is acknowledged after a 2xx.
  uint32_t stateVersions[STATE_SLOTS] = {};
  size_t stateCount = 0;
  if (url.length() && token.length()) {
    for (int i = 0; i < STATE_SLOTS; ++i) {
      const CloudState &state = cloudStates[i];
      if (!state.num || state.version == state.sentVersion) continue;
      body += state.json;
      body += '\n';
      stateVersions[i] = state.version;
      ++stateCount;
    }
  }
  xSemaphoreGive(spoolMutex);
  if (!count && !stateCount && !(pollDue && url.length() && token.length())) return;

  WiFiClientSecure client;
  client.setCACert(httpsRootCAs);
  client.setTimeout(10);          // seconds
  client.setHandshakeTimeout(10); // seconds
  HTTPClient http;
  lastPostAttemptMs = millis();
  if (!http.begin(client, url)) {
    ++postsFailed;
    lastHttpCode = -1000;
    return;
  }
  http.setConnectTimeout(10000);
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/x-ndjson");
  http.addHeader("Authorization", "Bearer " + token);
  const unsigned largestBefore = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  const int code = http.POST(body);
  const int tlsError = client.lastError(nullptr, 0);
  // NDJSON answer: a summary line, then one line per request for a Povoto.
  const String answer = code >= 200 && code < 300 ? http.getString() : String();
  http.end();
  lastHttpCode = code;
  for (int start = 0; start < (int)answer.length();) {
    int end = answer.indexOf('\n', start);
    if (end < 0) end = answer.length();
    if (answer.indexOf("\"k\":\"cmd\"", start) == -1) break;
    const String line = answer.substring(start, end);
    start = end + 1;
    if (line.indexOf("\"k\":\"cmd\"") < 0) continue;
    ++commandsReceived;
    if (line.length() >= sizeof(commandJson)) {
      ++commandsUndeliverable;
      continue;
    }
    // loop() frees the buffer within milliseconds; the wait only matters if it stalls.
    const unsigned long waitStart = millis();
    while (commandPending.load(std::memory_order_acquire) && millis() - waitStart < COMMAND_HANDOFF_WAIT_MS)
      vTaskDelay(pdMS_TO_TICKS(10));
    if (commandPending.load(std::memory_order_acquire)) {
      ++commandsUndeliverable;
      continue;
    }
    strlcpy(commandJson, line.c_str(), sizeof(commandJson));
    commandPending.store(true, std::memory_order_release);
  }

  // 2xx: stored (the cloud ignores records it already has and counts bad
  // lines as rejected). 400: the request itself was refused and would block
  // the spool forever, so it is skipped. Anything else (network, 401, 5xx)
  // is retried.
  const bool advance = (code >= 200 && code < 300) || code == 400;
  // the ingest route answers 401 only for a token unknown to the cloud
  if (code == 401) cloudSite = -1;
  else if (advance && cloudSite == -1) cloudSite = 0;   // token accepted again: ask the site
  if (!advance) {
    ++postsFailed;
    lastFailTlsError = tlsError;
    lastFailLargestBlock = largestBefore;
    Serial.printf("[CLOUD] POST failed: %d (heap %u, largest block %u)\n", code,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    const unsigned long lastDiag = lastCertDiagMs;
    if (tlsError == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED &&
        (!lastDiag || millis() - lastDiag >= CERT_DIAG_RETRY_MS)) {
      lastCertDiagMs = millis() | 1UL;
      diagnoseCloudCertificate();
    }
    return;
  }
  if (code == 400) Serial.println("[CLOUD] Batch rejected (400); skipped");
  else {
    recordsPosted += count;
    lastPostOkMs = millis();
  }

  if (xSemaphoreTake(spoolMutex, portMAX_DELAY) != pdTRUE) return;
  if (count) {
    if (nextOffset >= spoolSize()) clearSpool();
    else if (writeOffset(nextOffset)) updatePending();
  }
  // A state received during the post keeps its newer version pending.
  for (int i = 0; i < STATE_SLOTS; ++i) {
    if (stateVersions[i]) cloudStates[i].sentVersion = stateVersions[i];
  }
  if (code != 400) statesPosted += stateCount;
  xSemaphoreGive(spoolMutex);
}

static void appendAgo(char *st, size_t size, const char *label, unsigned long ms) {
  char line[96];
  if (!ms) snprintf(line, sizeof(line), "%s never<br>", label);
  else snprintf(line, sizeof(line), "%s %lu s ago<br>", label, (millis() - ms) / 1000UL);
  strncat(st, line, size - strlen(st) - 1);
}

void appendCloudLogStatus(char *st, size_t size) {
  char line[200];
  snprintf(line, sizeof(line),
           "<br>Cloud log: %s<br>Spooled: %lu, posted: %lu, dropped: %lu, failed posts: %lu, states posted: %lu<br>"
           "Pending: %u bytes, last HTTP code: %d<br>",
           !spoolReady ? "LittleFS unavailable" : cloudConfigured ? "configured" : "not configured (Connection settings)",
           recordsSpooled.load(), recordsPosted.load(), recordsDropped.load(), postsFailed.load(), statesPosted.load(),
           (unsigned)pendingBytes.load(), lastHttpCode.load());
  strncat(st, line, size - strlen(st) - 1);
  if (debugging) {
    snprintf(line, sizeof(line), "Debug mode: no cloud backlog (dropped %lu times)<br>", backlogsDropped.load());
    strncat(st, line, size - strlen(st) - 1);
  }
  // ESP.getFreeHeap() counts the IRAM heap too (~38 KB, 32-bit access only),
  // which mbedtls cannot use: the byte-addressable heap is what TLS has.
  snprintf(line, sizeof(line), "Heap free: %u, largest block: %u, minimum ever: %u<br>",
           (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getMinFreeHeap());
  strncat(st, line, size - strlen(st) - 1);
  snprintf(line, sizeof(line), "Byte heap (TLS) free: %u, largest block: %u, minimum ever: %u<br>",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
  strncat(st, line, size - strlen(st) - 1);
  if (postsFailed.load()) {
    snprintf(line, sizeof(line), "Last failed post: TLS error -0x%X, largest block before connect %u<br>",
             (unsigned)-lastFailTlsError.load(), lastFailLargestBlock.load());
    strncat(st, line, size - strlen(st) - 1);
  }
  const unsigned long lastDiag = lastCertDiagMs;
  if (lastDiag) {
    snprintf(line, sizeof(line), "Last certificate check: %lu s ago<br>", (millis() - lastDiag) / 1000UL);
    strncat(st, line, size - strlen(st) - 1);
    const size_t used = strlen(st);
    if (used + 1 < size) {
      portENTER_CRITICAL(&certDiagMux);
      strlcpy(st + used, certDiag, size - used);
      portEXIT_CRITICAL(&certDiagMux);
    }
  }
  snprintf(line, sizeof(line), "Cloud requests: received %lu, forwarded %lu, not delivered %lu<br>",
           commandsReceived.load(), commandsForwarded.load(), commandsUndeliverable.load());
  strncat(st, line, size - strlen(st) - 1);
  appendAgo(st, size, "Last cloud post attempt:", lastPostAttemptMs.load());
  appendAgo(st, size, "Last cloud post OK:", lastPostOkMs.load());
}

void appendCloudSiteStatus(char *st, size_t size) {
  const int site = cloudSite;
  char line[160];
  if (!cloudConfigured) snprintf(line, sizeof(line), "&nbsp;&nbsp;Site: cloud not configured<br>");
  else if (site == 0)   snprintf(line, sizeof(line), "&nbsp;&nbsp;Site: unknown (asking the cloud)<br>");
  else if (site < 0)    snprintf(line, sizeof(line), "&nbsp;&nbsp;Site: invalid cloud token<br>");
  else {
    char name[sizeof(cloudSiteName)];
    portENTER_CRITICAL(&cloudSiteNameMux);
    strlcpy(name, cloudSiteName, sizeof(name));
    portEXIT_CRITICAL(&cloudSiteNameMux);
    String escaped;
    for (const char *c = name; *c; ++c) {
      if (*c == '<') escaped += "&lt;";
      else if (*c == '>') escaped += "&gt;";
      else if (*c == '&') escaped += "&amp;";
      else escaped += *c;
    }
    if (escaped.length()) snprintf(line, sizeof(line), "&nbsp;&nbsp;Site: %d (%s)<br>", site, escaped.c_str());
    else                  snprintf(line, sizeof(line), "&nbsp;&nbsp;Site: %d<br>", site);
  }
  strlcat(st, line, size);
}

// loop(): each request goes to its Povoto ("p", the first key after "k").
void forwardCloudCommands() {
  if (!commandPending.load(std::memory_order_acquire)) return;
  const char *numKey = strstr(commandJson, "\"p\":");
  const int num = numKey ? atoi(numKey + 4) : 0;
  const uint8_t *mac = num >= 1 && num <= MAXFMTS ? peerPovotos[num - 1].mac : nullptr;
  bool known = false;
  for (int i = 0; mac && i < 6; ++i) known = known || mac[i];
  // sendEspNow copies each chunk into the ESP-NOW driver before returning.
  const bool sent = known && sendEspNow(mac, 0, false, (uint8_t)CLOUDCMDPACKET, commandJson) == ESP_OK;
  commandPending.store(false, std::memory_order_release);   // the buffer is LogSend's again
  if (!sent) {
    ++commandsUndeliverable;
    Serial.printf("[CLOUD] request for Povoto %d not delivered\n", num);
    return;
  }
  ++commandsForwarded;
}

void registerCloudLogSettings() {
  iotkWifiAddSettingsField({"cloudtoken", "Cloud token (SideKick site)", 100, getTokenSetting, setTokenSetting, true});
}
