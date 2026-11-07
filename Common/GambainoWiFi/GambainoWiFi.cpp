#include "GambainoWiFi.h"

#include <atomic>
#include <AsyncUDP.h>
#include <Preferences.h>
#include <WiFi.h>

#include "IOTK_ESPAsyncServer.h"
#include "GambainoCommon.h"

namespace {
constexpr char NVS_NAMESPACE[] = "gmb_wifi";
constexpr char KEY_SSID[]      = "ssid";
constexpr char KEY_PASSWORD[]  = "pass";
constexpr char KEY_CHANNEL[]   = "channel";
constexpr unsigned long SCAN_MAX_AGE_MS = 30000UL;
constexpr unsigned long SCAN_RETRY_MS   = 2000UL;
constexpr int MAX_SCANNED_NETWORKS = 20;

enum class State : uint8_t { Connecting, Connected, AccessPoint };

// Captive portal DNS: every A query gets the AP address, other types an empty answer.
// Not the core DNSServer: it drops queries carrying an EDNS record (ARCount != 0),
// which is how Android asks, so the phone never detected the portal.
class CaptiveDns {
public:
  bool start(const IPAddress &ip) {
    address = ip;
    udp.close();
    udp.onPacket([this](AsyncUDPPacket &packet) { reply(packet); });
    return udp.listen(53);
  }
  void stop() { udp.close(); }

private:
  AsyncUDP udp;
  IPAddress address;

  void reply(AsyncUDPPacket &request) {
    const uint8_t *q = request.data();
    const size_t len = request.length();
    if (len < 17 || (q[2] & 0x80) || (q[2] & 0x78)) return;   // short, a response, or not a standard query
    if (q[4] != 0 || q[5] != 1) return;                       // exactly one question

    size_t pos = 12;                                          // question name: labels up to the 0 byte
    while (pos < len && q[pos] != 0) {
      if (q[pos] & 0xC0) return;                              // no compression in a question
      pos += q[pos] + 1;
    }
    const size_t questionEnd = pos + 5;                       // 0 byte + type + class
    if (questionEnd > len) return;
    const uint16_t type = (q[pos + 1] << 8) | q[pos + 2];
    const bool answer = type == 1 || type == 255;             // A or ANY

    const uint8_t header[12] = {q[0], q[1], uint8_t(0x84 | (q[2] & 0x01)), 0x00,   // response, authoritative, RD echoed
                                0, 1, 0, uint8_t(answer ? 1 : 0), 0, 0, 0, 0};
    AsyncUDPMessage message;
    message.write(header, sizeof(header));
    message.write(q + 12, questionEnd - 12);
    if (answer) {
      const uint8_t record[16] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4,          // name at offset 12, A, IN, TTL 60 s
                                  address[0], address[1], address[2], address[3]};
      message.write(record, sizeof(record));
    }
    udp.sendTo(message, request.remoteIP(), request.remotePort());
  }
};

CaptiveDns dnsServer;
State state = State::Connecting;
char apSsid[33] = "";
char apPassword[65] = "";
const char *uiPath = nullptr;

// configured network (NVS); empty ssid: nothing to try, only the setup AP
// (no network is built into the code)
char ssid[33] = "";
char password[65] = "";
uint8_t lastChannel = 0;   // channel of the last connection, hint for attempts and for the AP
char attemptSsid[33] = "";

bool staWasUp = false;
bool attemptActive = false;
unsigned long attemptStart = 0;
unsigned long disconnectedSince = 0;
unsigned long reconnectedAt = 0;   // AP mode: station connected again, AP waiting to close
bool apForced = false;
unsigned long apForcedUntil = 0;

volatile uint8_t lastFailReason = 0;
volatile unsigned long lastFailAt = 0;

// requests from web handlers / other tasks, executed by gambainoWiFiProcess()
std::atomic<bool> reqReconnect{false};
std::atomic<bool> reqAccessPoint{false};
std::atomic<bool> reqCredentials{false};
std::atomic<bool> reqScan{false};
char pendingSsid[33];
char pendingPassword[65];

GambainoSettingsField settingsFields[GAMBAINOWIFI_MAX_SETTINGS_FIELDS];
int settingsFieldCount = 0;

// scan cache, filled by the loop and read by web handlers (fixed buffers: no reallocation races)
char scannedSsids[MAX_SCANNED_NETWORKS][33];
int8_t scannedRssi[MAX_SCANNED_NETWORKS];
volatile int scannedCount = 0;
volatile bool scanRunning = false;
unsigned long scanAt = 0;
bool scanDone = false;

bool timeReached(unsigned long now, unsigned long start, unsigned long interval) {
  return now - start >= interval;
}

void loadSettings() {
  Preferences store;
  if (!store.begin(NVS_NAMESPACE, true)) return;  // namespace absent on first boot
  store.getString(KEY_SSID, ssid, sizeof(ssid));
  store.getString(KEY_PASSWORD, password, sizeof(password));
  lastChannel = store.getUChar(KEY_CHANNEL, 0);
  store.end();
}

bool saveCredentials() {
  Preferences store;
  if (!store.begin(NVS_NAMESPACE, false)) return false;
  const bool saved = store.putString(KEY_SSID, ssid) == strlen(ssid) &&
                     store.putString(KEY_PASSWORD, password) == strlen(password);
  store.end();
  return saved;
}

void saveChannel(uint8_t channel) {
  if (channel == lastChannel || channel == 0) return;
  lastChannel = channel;
  Preferences store;
  if (!store.begin(NVS_NAMESPACE, false)) return;
  store.putUChar(KEY_CHANNEL, channel);
  store.end();
}

const char *failReasonText(uint8_t reason) {
  switch (reason) {
    case 0:                                return "";
    case WIFI_REASON_NO_AP_FOUND:          return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:    return "authentication failed (wrong password?)";
    default:                               return WiFi.disconnectReasonName((wifi_err_reason_t)reason);
  }
}

// last failure arrived after the current attempt started: the station is idle again
bool attemptFailed() {
  return lastFailAt != 0 && (long)(lastFailAt - attemptStart) >= 0;
}

void startAccessPoint(unsigned long now, bool forced);

void startAttempt(unsigned long now) {
  attemptStart = now;
  if (!ssid[0]) {
    // No network configured: the setup AP is the only way to get one.
    attemptActive = false;
    if (state != State::AccessPoint) startAccessPoint(now, false);
    return;
  }
  strlcpy(attemptSsid, ssid, sizeof(attemptSsid));
  // disconnect(false,...) keeps the radio on: ESP-NOW and the AP survive the retry
  WiFi.disconnect(false, false);
  WiFi.begin(attemptSsid, password, lastChannel);
  attemptActive = true;
  Serial.printf("WiFi: trying '%s'\n", attemptSsid);
}

void startAccessPoint(unsigned long now, bool forced) {
  if (forced) {
    apForced = true;
    apForcedUntil = now + GAMBAINOWIFI_AP_FORCED_MS;
  }
  if (state == State::AccessPoint) return;

  // AP on the channel of the last connection, so ESP-NOW peers that stayed on the
  // router keep hearing us; with the station connected the driver forces its channel.
  uint8_t channel = staWasUp ? WiFi.channel() : lastChannel;
  if (channel < 1 || channel > 13) channel = 1;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apSsid, apPassword[0] ? apPassword : nullptr, channel);
  dnsServer.start(WiFi.softAPIP());
  state = State::AccessPoint;
  reconnectedAt = staWasUp ? now : 0;
  attemptStart = now;   // next station attempt after GAMBAINOWIFI_AP_RETRY_MS
  attemptActive = true;
  reqScan = true;
  Serial.printf("WiFi: setup AP '%s' active at %s (channel %u)%s\n", apSsid,
                WiFi.softAPIP().toString().c_str(), channel, forced ? " on request" : "");
}

void stopAccessPoint() {
  dnsServer.stop();
  WiFi.softAPdisconnect(true);  // AP only: back to WIFI_STA, the station stays connected
  apForced = false;
  state = State::Connected;
  Serial.println("WiFi: setup AP closed");
}

void onStationUp(unsigned long now) {
  attemptActive = false;
  lastFailReason = 0;
  saveChannel(WiFi.channel());
  Serial.printf("WiFi: connected to '%s', IP %s, channel %d\n", WiFi.SSID().c_str(),
                WiFi.localIP().toString().c_str(), WiFi.channel());
  if (state == State::AccessPoint) reconnectedAt = now;
  else state = State::Connected;
  updateDebugModeFromWiFi();
}

void onStationDown(unsigned long now) {
  Serial.printf("WiFi: connection lost%s%s\n", lastFailReason ? ": " : "", failReasonText(lastFailReason));
  disconnectedSince = now;
  reconnectedAt = 0;
  if (state == State::Connected) state = State::Connecting;
  if (state == State::Connecting && !attemptActive) startAttempt(now);
}

void processScan(unsigned long now) {
  if (scanRunning) {
    const int16_t result = WiFi.scanComplete();
    if (result == WIFI_SCAN_RUNNING) return;
    int count = 0;
    for (int i = 0; i < result && count < MAX_SCANNED_NETWORKS; ++i) {
      const String name = WiFi.SSID(i);
      if (name.isEmpty()) continue;
      bool duplicate = false;
      for (int j = 0; j < count && !duplicate; ++j) duplicate = name == scannedSsids[j];
      if (duplicate) continue;
      strlcpy(scannedSsids[count], name.c_str(), sizeof(scannedSsids[count]));
      scannedRssi[count] = WiFi.RSSI(i);
      ++count;
    }
    WiFi.scanDelete();
    if (result >= 0) {
      scannedCount = count;
      scanAt = now;
      scanDone = true;
    }
    else reqScan = true;   // failed: try again
    scanRunning = false;
    return;
  }

  if (!reqScan) return;
  // a station connection attempt in progress makes the scan fail
  if (attemptActive && !attemptFailed() && !timeReached(now, attemptStart, GAMBAINOWIFI_ATTEMPT_MS)) return;
  static unsigned long lastScanTry = 0;
  if (lastScanTry && !timeReached(now, lastScanTry, SCAN_RETRY_MS)) return;
  lastScanTry = now;
  if (WiFi.scanNetworks(true) == WIFI_SCAN_RUNNING) {
    scanRunning = true;
    reqScan = false;
  }
}

void processRequests(unsigned long now) {
  if (reqCredentials.exchange(false)) {
    char newSsid[33], newPassword[65];
    strlcpy(newSsid, pendingSsid, sizeof(newSsid));
    strlcpy(newPassword, pendingPassword, sizeof(newPassword));
    // empty password for the network already saved keeps the saved password
    if (newPassword[0] || strcmp(newSsid, ssid) != 0)
      strlcpy(password, newPassword, sizeof(password));
    strlcpy(ssid, newSsid, sizeof(ssid));
    Serial.printf("WiFi: credentials for '%s' saved: %s\n", ssid, saveCredentials() ? "ok" : "FAILED");
    startAttempt(now);
  }
  if (reqAccessPoint.exchange(false)) startAccessPoint(now, true);
  if (reqReconnect.exchange(false)) startAttempt(now);
}

String htmlEscape(const char *value) {
  String escaped;
  for (const char *c = value; *c; ++c) {
    switch (*c) {
      case '&':  escaped += "&amp;";  break;
      case '<':  escaped += "&lt;";   break;
      case '>':  escaped += "&gt;";   break;
      case '"':  escaped += "&quot;"; break;
      case '\'': escaped += "&#39;";  break;
      default:   escaped += *c;       break;
    }
  }
  return escaped;
}

String jsonEscape(const char *value) {
  String escaped;
  for (const char *c = value; *c; ++c) {
    if (*c == '"' || *c == '\\') { escaped += '\\'; escaped += *c; }
    else if ((uint8_t)*c < 0x20) escaped += ' ';
    else escaped += *c;
  }
  return escaped;
}

String statusText() {
  char buf[200];
  String text;
  if (wifiReallyConnected()) {
    snprintf(buf, sizeof(buf), "Connected to '%s' - IP %s, channel %d, signal %d dBm",
             WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.RSSI());
    text = htmlEscape(buf);
  }
  else {
    snprintf(buf, sizeof(buf), "Not connected - trying '%s' (offline for %lus)",
             attemptSsid, (millis() - disconnectedSince) / 1000UL);
    text = htmlEscape(buf);
    if (lastFailReason) {
      text += "<br>Last failure: ";
      text += failReasonText(lastFailReason);
    }
  }
  if (state == State::AccessPoint) {
    snprintf(buf, sizeof(buf), "<br>Setup access point '%s' active at %s (%d client(s))",
             apSsid, WiFi.softAPIP().toString().c_str(), WiFi.softAPgetStationNum());
    text += buf;
    text += reconnectedAt ? " - closing once clients leave" : " - network retried every 30s";
  }
  if (!ssid[0]) text += "<br>No network saved: choose one on this page";
  return text;
}

void handleWiFiPage(AsyncWebServerRequest *request) {
  String html;
  html.reserve(4096);
  html += "<!DOCTYPE html><html><head><meta charset='utf-8'>"
          "<meta name='viewport' content='width=device-width,initial-scale=1'><title>Connection settings - ";
  html += htmlEscape(ESP_AppName);
  html += "</title><style>body{font-family:Arial,sans-serif;margin:16px;background:#eee;color:#222}"
          ".box{max-width:520px;margin:auto;background:#fff;padding:16px;border-radius:8px}"
          "label{display:block;font-weight:bold;margin:14px 0 4px}"
          "input[type=text],input[type=password]{width:100%;box-sizing:border-box;padding:9px;font-size:16px}"
          "button,.btn{display:inline-block;margin-top:14px;padding:10px 16px;border:0;border-radius:4px;"
          "background:#2e7d32;color:#fff;font-size:16px;text-decoration:none}"
          ".pw{position:relative}.pw input{padding-right:46px}"
          ".eye{position:absolute;right:2px;top:2px;margin:0;padding:6px 9px;background:transparent;color:#333;font-size:20px}"
          ".st{background:#f4f4f4;padding:8px;border-radius:4px}#nets a{display:block;padding:4px 0}"
          "small{color:#555}h3{margin:22px 0 0}</style></head><body><div class='box'><h2>";
  html += htmlEscape(ESP_AppName);
  html += " - Connection settings</h2><p><a href='/getstatus'>&larr; Status</a></p><p class='st'>";
  html += statusText();
  html += "</p>";
  if (uiPath) {
    html += "<p><a class='btn' href='";
    html += uiPath;
    html += "'>Open equipment interface</a>";
    if (state == State::AccessPoint) {
      html += "<br><small>Through the setup access point use http://";
      html += WiFi.softAPIP().toString();
      html += "/ in a regular browser. Charts need internet and may not load.</small>";
    }
    html += "</p>";
  }
  html += "<form method='POST' action='/wifi/save'><h3>WiFi</h3><label for='ssid'>SSID</label>"
          "<input type='text' id='ssid' name='ssid' maxlength='32' required value='";
  html += htmlEscape(ssid);
  html += "'><div id='nets'><small>Scanning...</small></div>"
          "<label for='pw'>Password</label><div class='pw'>"
          "<input type='password' id='pw' name='password' maxlength='63' autocomplete='current-password'>"
          "<button class='eye' type='button' aria-label='Show password' onclick=\"var p=document.getElementById('pw');"
          "p.type=p.type==='password'?'text':'password'\">&#128065;</button></div>"
          "<small>Blank keeps the saved password of this network.</small>";
  if (settingsFieldCount) html += "<h3>Other settings</h3>";
  for (int i = 0; i < settingsFieldCount; ++i) {
    const GambainoSettingsField &field = settingsFields[i];
    char value[256] = "";
    field.getValue(value, sizeof(value));
    html += "<label for='";
    html += field.name;
    html += "'>";
    html += htmlEscape(field.label);
    html += field.secret ? "</label><input type='password' autocomplete='off' id='" : "</label><input type='text' id='";
    html += field.name;
    html += "' name='";
    html += field.name;
    html += "' maxlength='";
    html += (int)field.maxLen;
    if (field.secret) {
      // never sent to the browser: only whether it is set
      html += value[0] ? "' placeholder='(set - blank keeps it)'>" : "' placeholder='(not set)'>";
      continue;
    }
    html += "' value='";
    html += htmlEscape(value);
    html += "'>";
  }
  html += "<br><button type='submit'>Save</button></form>"
          "<p><a href='#' onclick='poll(1);return false'>Rescan</a> &middot; "
          "<a href='/wifi/reconnect'>Retry connection now</a> &middot; "
          "<a href='/wifi/ap'>Open setup access point</a></p></div>"
          "<script>function poll(r){fetch('/wifi/networks'+(r?'?rescan=1':'')).then(x=>x.json()).then(j=>{"
          "var d=document.getElementById('nets');d.innerHTML=j.scanning?'<small>Scanning...</small>':'';"
          "j.nets.forEach(n=>{var a=document.createElement('a');a.href='#';a.textContent=n.s+' ('+n.r+' dBm)';"
          "a.onclick=function(){document.getElementById('ssid').value=n.s;document.getElementById('pw').focus();return false};"
          "d.appendChild(a)});if(j.scanning)setTimeout(poll,2000)}).catch(()=>setTimeout(poll,3000))}poll(0)</script>"
          "</body></html>";
  request->send(200, "text/html; charset=utf-8", html);
}

void handleNetworks(AsyncWebServerRequest *request) {
  if (request->hasParam("rescan") || !scanDone || timeReached(millis(), scanAt, SCAN_MAX_AGE_MS))
    if (!scanRunning) reqScan = true;
  String json = "{\"scanning\":";
  json += (reqScan || scanRunning) ? "true" : "false";
  json += ",\"nets\":[";
  const int count = scannedCount;
  for (int i = 0; i < count; ++i) {
    if (i) json += ',';
    json += "{\"s\":\"";
    json += jsonEscape(scannedSsids[i]);
    json += "\",\"r\":";
    json += (int)scannedRssi[i];
    json += '}';
  }
  json += "]}";
  request->send(200, "application/json", json);
}

void handleSave(AsyncWebServerRequest *request) {
  const String newSsid = request->hasParam("ssid", true) ? request->getParam("ssid", true)->value() : String();
  const String newPassword = request->hasParam("password", true) ? request->getParam("password", true)->value() : String();
  if (newSsid.isEmpty() || newSsid.length() > 32 || newPassword.length() > 63 ||
      (newPassword.length() > 0 && newPassword.length() < 8)) {
    request->send(400, "text/plain", "Invalid network name or password (WPA passwords have 8 to 63 characters).");
    return;
  }
  // same network with a blank password: Wi-Fi untouched, only the other settings are saved
  const bool wifiChanged = newSsid != ssid || !newPassword.isEmpty();
  if (wifiChanged && reqCredentials) {
    request->send(409, "text/plain", "Previous request still being applied, try again.");
    return;
  }

  for (int i = 0; i < settingsFieldCount; ++i) {
    const GambainoSettingsField &field = settingsFields[i];
    if (!request->hasParam(field.name, true)) continue;
    const String value = request->getParam(field.name, true)->value();
    if (field.secret && value.isEmpty()) continue;   // blank keeps the saved secret
    if (value.length() > field.maxLen || !field.setValue(value.c_str())) {
      request->send(400, "text/plain", String("Invalid value for ") + field.label + "; WiFi settings were not changed.");
      return;
    }
  }

  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
                "<meta http-equiv='refresh' content='";
  if (wifiChanged) {
    strlcpy(pendingSsid, newSsid.c_str(), sizeof(pendingSsid));
    strlcpy(pendingPassword, newPassword.c_str(), sizeof(pendingPassword));
    reqCredentials = true;
    html += "8;url=/wifi'></head><body style='font-family:Arial,sans-serif'><h3>Saved. Connecting to '";
    html += htmlEscape(newSsid.c_str());
    html += "'...</h3><p>The setup access point stays active until the connection is confirmed.</p></body></html>";
  }
  else
    html += "2;url=/wifi'></head><body style='font-family:Arial,sans-serif'><h3>Settings saved.</h3></body></html>";
  request->send(200, "text/html; charset=utf-8", html);
}

void handleCaptiveProbe(AsyncWebServerRequest *request) {
  if (state == State::AccessPoint) {
    Serial.printf("WiFi: captive probe %s%s\n", request->host().c_str(), request->url().c_str());
    request->redirect(String("http://") + WiFi.softAPIP().toString() + "/wifi");
  }
  else
    request->send(204);
}

void registerRoutes() {
  // sub-routes before "/wifi": AsyncWebServer matches "/wifi" as a prefix of "/wifi/..."
  server.on("/wifi/networks",  HTTP_GET,  handleNetworks);
  server.on("/wifi/save",      HTTP_POST, handleSave);
  server.on("/wifi/reconnect", HTTP_GET, [](AsyncWebServerRequest *request) {
    gambainoWiFiReconnect();
    request->redirect("/wifi");
  });
  server.on("/wifi/ap",        HTTP_GET, [](AsyncWebServerRequest *request) {
    gambainoWiFiStartAP();
    request->redirect("/wifi");
  });
  server.on("/wifi",           HTTP_GET,  handleWiFiPage);

  // captive portal probes (Android, Apple, Windows, Firefox)
  for (const char *probe : {"/generate_204", "/gen_204", "/hotspot-detect.html", "/library/test/success.html",
                            "/connecttest.txt", "/ncsi.txt", "/canonical.html", "/success.txt"})
    server.on(probe, HTTP_GET, handleCaptiveProbe);
}
}

void gambainoWiFiBegin(const char *apName, const char *apPasswordArg, const char *uiPathArg) {
  // called again after server.reset() (BrewCore REINIT): only the routes are restored,
  // the connection and the AP are left untouched
  static bool started = false;
  if (started) {
    ESPSetupServerOnly();
    registerRoutes();
    return;
  }
  started = true;

  uiPath = uiPathArg;
  strlcpy(apPassword, apPasswordArg ? apPasswordArg : "", sizeof(apPassword));
  loadSettings();

  WiFi.persistent(false);       // credentials live in our NVS namespace; avoids flash writes per attempt
  WiFi.setAutoReconnect(false); // retries are paced here: the core would retry nonstop, hopping channels
  WiFi.mode(WIFI_STA);          // also required before esp_now_init()
  WiFi.setSleep(false);
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
    const uint8_t reason = info.wifi_sta_disconnected.reason;
    if (reason == WIFI_REASON_ASSOC_LEAVE) return;   // our own disconnect()
    lastFailReason = reason;
    lastFailAt = millis();
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(apSsid, sizeof(apSsid), "%s-%02X%02X", apName, mac[4], mac[5]);

  ESPSetupServerOnly();
  registerRoutes();

  const unsigned long now = millis();
  disconnectedSince = now;
  startAttempt(now);
}

void gambainoWiFiProcess() {
  const unsigned long now = millis();
  processRequests(now);

  const bool up = wifiReallyConnected();
  if (up != staWasUp) {
    staWasUp = up;
    if (up) onStationUp(now);
    else    onStationDown(now);
  }

  switch (state) {
    case State::Connected:
      break;

    case State::Connecting:
      if (timeReached(now, disconnectedSince, GAMBAINOWIFI_AP_FALLBACK_MS))
        startAccessPoint(now, false);
      else if (!scanRunning && timeReached(now, attemptStart, GAMBAINOWIFI_ATTEMPT_MS))
        startAttempt(now);
      break;

    case State::AccessPoint:
      if (up) {
        if (apForced && (long)(now - apForcedUntil) < 0) break;
        if (WiFi.softAPgetStationNum() == 0 || timeReached(now, reconnectedAt, GAMBAINOWIFI_AP_CLOSE_GRACE_MS))
          stopAccessPoint();
      }
      else if (!scanRunning && timeReached(now, attemptStart, GAMBAINOWIFI_AP_RETRY_MS))
        startAttempt(now);
      break;
  }

  processScan(now);
}

void gambainoWiFiReconnect() { reqReconnect = true; }
void gambainoWiFiStartAP()   { reqAccessPoint = true; }

bool gambainoWiFiConnected() { return wifiReallyConnected(); }
bool gambainoWiFiApActive()  { return state == State::AccessPoint; }
bool gambainoWiFiConfigured() { return ssid[0] != '\0'; }

void gambainoWiFiStatus(char *st, size_t maxLen) {
  if (!st || maxLen == 0) return;
  String block = "<br><a href='/wifi'>Connection settings</a><br>&nbsp;&nbsp;";
  block += statusText();
  block += "<br>";
  const size_t used = strnlen(st, maxLen);
  if (used + 1 < maxLen) strncat(st, block.c_str(), maxLen - used - 1);
}

void gambainoWiFiAddSettingsField(const GambainoSettingsField &field) {
  if (settingsFieldCount < GAMBAINOWIFI_MAX_SETTINGS_FIELDS) settingsFields[settingsFieldCount++] = field;
}
