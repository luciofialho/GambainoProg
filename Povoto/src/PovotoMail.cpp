#include <Arduino.h>
#include <WiFi.h>
#include <IOTK_ESPAsyncServer.h> // Before IOTK_SimpleMail.h: keeps its dependencies in the graph.
#include <IOTK_SimpleMail.h>
#include "IOTK_WifiConfig.h"
#include "PovotoFilesystem.h"
#include "PovotoMail.h"

// SMTP (server, account) comes from IOTK_SimpleMail, as in BrewCore. The
// recipients are a field of the /wifi page, kept in a record file (a string this
// long does not go to the NVS, docs/NVS-storage.md); blank uses the library default.
// sendSimpleMail() blocks for seconds, so it runs in its own task; a failure is
// only reported on Serial and never affects the control loop.

static const char MAIL_RECIPIENTS_RECORD[] = "mailto.bin";
struct MailRecipientsRecord {
  char list[SIMPLEMAIL_RECIPIENTS_MAXLEN + 1];
};

static void getMailRecipientsSetting(char *buf, size_t size) { getSimpleMailRecipients(buf, size); }

// Web task. The record is written first, so the list in use is always the saved one.
static bool setMailRecipientsSetting(const char *value) {
  String text(value);
  text.trim();
  if (!simpleMailRecipientsValid(text.c_str())) return false;
  MailRecipientsRecord record = {};
  getSimpleMailRecipients(record.list, sizeof(record.list));
  if (text == record.list) return true;
  memset(&record, 0, sizeof(record));
  strlcpy(record.list, text.c_str(), sizeof(record.list));
  bool saved;
  if (record.list[0]) saved = writeDataRecord(MAIL_RECIPIENTS_RECORD, &record, sizeof(record));
  else {
    removeDataRecord(MAIL_RECIPIENTS_RECORD);
    saved = true;
  }
  if (!saved) return false;
  setSimpleMailRecipients(record.list);
  Serial.printf("[MAIL] recipients: %s\n", record.list[0] ? record.list : "(default)");
  return true;
}

void povotoMailInit() {
  MailRecipientsRecord record = {};
  if (readDataRecord(MAIL_RECIPIENTS_RECORD, &record, sizeof(record))) {
    record.list[sizeof(record.list) - 1] = '\0';
    if (!setSimpleMailRecipients(record.list)) Serial.println("[MAIL] saved recipients invalid; using the default");
  }
  iotkWifiAddSettingsField({"mailto", "Mail recipients (comma separated, blank: default)",
                            SIMPLEMAIL_RECIPIENTS_MAXLEN, getMailRecipientsSetting, setMailRecipientsSetting});
}

void povotoMailFactoryReset() {
  removeDataRecord(MAIL_RECIPIENTS_RECORD);
  setSimpleMailRecipients("");
}

static constexpr size_t MAIL_SUBJECT_SIZE = 160;
static constexpr size_t MAIL_BODY_SIZE = 1536;
static constexpr int MAIL_QUEUE_LENGTH = 3;
static constexpr int MAIL_ATTEMPTS = 3;
static constexpr uint32_t MAIL_RETRY_DELAY_MS = 60000UL;
// TLS needs a large contiguous block; skip an attempt instead of failing inside it.
static constexpr uint32_t MAIL_MIN_FREE_BLOCK = 45000UL;

struct PovotoMail_t {
  char subject[MAIL_SUBJECT_SIZE];
  char body[MAIL_BODY_SIZE];
};

static QueueHandle_t mailQueue = nullptr;

static bool trySendMail(const PovotoMail_t &mail, int attempt) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[MAIL] attempt %d: WiFi not connected\n", attempt);
    return false;
  }
  const uint32_t freeBlock = ESP.getMaxAllocHeap();
  if (freeBlock < MAIL_MIN_FREE_BLOCK) {
    Serial.printf("[MAIL] attempt %d: not enough memory (%lu bytes)\n", attempt, (unsigned long)freeBlock);
    return false;
  }
  // SMTP requires CRLF line endings in the message body.
  String body(mail.body);
  body.replace("\r\n", "\n");
  body.replace("\n", "\r\n");
  const bool sent = sendSimpleMail(String(mail.subject), body, false);
  Serial.printf("[MAIL] attempt %d: %s\n", attempt, sent ? "sent" : "failed");
  return sent;
}

static void mailTask(void *) {
  static PovotoMail_t mail; // Too large for the task stack.
  for (;;) {
    if (xQueueReceive(mailQueue, &mail, portMAX_DELAY) != pdTRUE) continue;
    bool sent = false;
    for (int attempt = 1; attempt <= MAIL_ATTEMPTS && !sent; attempt++) {
      if (attempt > 1) vTaskDelay(pdMS_TO_TICKS(MAIL_RETRY_DELAY_MS));
      sent = trySendMail(mail, attempt);
    }
    if (!sent) Serial.printf("[MAIL] giving up: %s\n", mail.subject);
  }
}

static bool startMailTask() {
  if (mailQueue) return true;
  mailQueue = xQueueCreate(MAIL_QUEUE_LENGTH, sizeof(PovotoMail_t));
  if (!mailQueue) return false;
  // Core 0, low priority: the control loop runs on core 1. TLS needs a deep stack.
  if (xTaskCreatePinnedToCore(mailTask, "povotoMail", 16384, nullptr, 1, nullptr, 0) != pdPASS) {
    vQueueDelete(mailQueue);
    mailQueue = nullptr;
    return false;
  }
  return true;
}

bool queuePovotoMail(const char *subject, const String &body) {
  if (!startMailTask()) {
    Serial.println("[MAIL] could not start the mail task");
    return false;
  }
  static PovotoMail_t mail; // Only called from loop().
  strlcpy(mail.subject, subject, sizeof(mail.subject));
  strlcpy(mail.body, body.c_str(), sizeof(mail.body));
  if (xQueueSend(mailQueue, &mail, 0) != pdTRUE) {
    Serial.printf("[MAIL] queue full, dropped: %s\n", mail.subject);
    return false;
  }
  return true;
}
