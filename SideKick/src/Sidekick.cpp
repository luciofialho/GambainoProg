#include <Arduino.h>
//#include <IRRemoteESP8266.h>
//#include <IRac.h>
#include <WiFi.h>
#include "GambainoCommon.h"
#include "IOTK_WifiConfig.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "Sidekick-log.h"
#include "Sidekick-cloud.h"
#include "Sidekick-ambient.h"
#include "Sidekick-health.h"
#include "Sidekick-heapwatch.h"
#include "HealthProtocol.h"
#include "BuildId.h"
#include "IOTK_DallasMgr.h"
#include "IOTK.h"
#include <RCSwitch.h>
#include <esp_now.h>
#include <Preferences.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <esp_heap_caps.h>
#include <stdio.h>

// Task handle para envio de logs
TaskHandle_t logSendTaskHandle = NULL;

//HTTPClient http;
//bool httpInitialized = false;


// ================== DISPLAY ==================
// #define SCREEN_WIDTH 128
// #define SCREEN_HEIGHT 64
// #define OLED_RESET    -1
// #define SCREEN_ADDRESS 0x3C
// 
// #define I2C_SDA 27
// #define I2C_SCL 14
// 
// Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);


#define RESETBREWCOREPIN 16

// ================== IR Remote =======

//#define IR_RECEIVE_PIN 04
//IRrecv irrecv(IR_RECEIVE_PIN, kCaptureBufferSize, kTimeout, true);
//const uint8_t  kTimeout            = 255;
//const uint16_t kCaptureBufferSize  = 1024;
//decode_results results;
//const uint8_t  kTolerancePercentage = 40;

#define PINRF 22
RCSwitch rf = RCSwitch();

#define SERIAL2_RX 18
#define SERIAL2_TX 19

#define MAX_INSTABILITY_MSGS 5
char exceptionMsgs[MAX_INSTABILITY_MSGS][100] = {"","","","",""};
byte nextInstabilityMsgIndex = 0;
char sentinelMsg[100] = "";

// ================== RF COMMAND LOG ==================
#define MAX_RF_LOG 8
struct RFLogEntry {
  unsigned long millis;
  unsigned long rfCode;
  char          command[4];
};
static RFLogEntry rfLog[MAX_RF_LOG];
static byte       rfLogHead = 0;
static byte       rfLogCount = 0;

static void logRFCommand(unsigned long code, const char *cmd) {
  rfLog[rfLogHead].millis  = millis();
  rfLog[rfLogHead].rfCode  = code;
  strncpy(rfLog[rfLogHead].command, cmd, sizeof(rfLog[0].command) - 1);
  rfLog[rfLogHead].command[sizeof(rfLog[0].command) - 1] = '\0';
  rfLogHead = (rfLogHead + 1) % MAX_RF_LOG;
  if (rfLogCount < MAX_RF_LOG) rfLogCount++;
}


char serial2Buffer[MAXPACKETSIZE+1];  // Buffer global para recepção Serial2

// ===== ESP-NOW receive queue (callback → loop) =====
// The ESP-NOW callback runs on Core 0; loop() runs on Core 1.
// A FreeRTOS queue publishes complete frames across cores without waiting.
#define ESPNOW_QUEUE_SLOTS  16
#define ESPNOW_MAX_FRAME   250
struct EspNowFrame {
  uint8_t data[ESPNOW_MAX_FRAME];
  int     len;
  uint8_t senderMac[6];
  uint32_t receivedAt;
};
static EspNowFrame espnowQueueStorage[ESPNOW_QUEUE_SLOTS];
static StaticQueue_t espnowQueueControl;
static QueueHandle_t espnowQueue = nullptr;
static std::atomic<unsigned long> espnowQueueDrops{0};

static volatile unsigned long resetBrewCoreUntil = 0;

static void handleResetBrewCore(AsyncWebServerRequest *request) {
  digitalWrite(RESETBREWCOREPIN, HIGH);
  resetBrewCoreUntil = millis() + 500UL;
  responseConfirmation(request, "BrewCore reset pulse sent", "/getstatus");
}

// Free memory per heap region (TLS needs two ~16.7 KB blocks): the IDF report
// goes to the serial port, so stdout is pointed at a buffer for this task.
static void handleHeapInfo(AsyncWebServerRequest *request) {
  // Only while the page is built, not kept out of the heap the rest of the time.
  constexpr size_t REPORT_SIZE = 2048;
  char *report = static_cast<char *>(malloc(REPORT_SIZE));
  if (!report) {
    request->send(503, "text/plain", "no memory for the heap report");
    return;
  }
  memset(report, 0, REPORT_SIZE);
  FILE *memoryFile = fmemopen(report, REPORT_SIZE - 1, "w");
  if (memoryFile) {
    setvbuf(memoryFile, nullptr, _IONBF, 0);
    FILE *previous = stdout;
    stdout = memoryFile;
    heap_caps_print_heap_info(MALLOC_CAP_8BIT);
    stdout = previous;
    fclose(memoryFile);
  }
  const String text = report[0] ? String(report) : String("heap report unavailable");
  free(report);
  request->send(200, "text/plain", text);
}

static void handleReconnectNetwork(AsyncWebServerRequest *request) {
  Serial.println(">>> RECONNECTNETWORK REQUEST <<<");
  responseConfirmation(request, "Reconnecting to WiFi...", "/getstatus");
  iotkWifiReconnect();
}

static void handlePacket(char type, const char *payload) {
  switch (type) {
    case RCCOMMANDPACKET:
      healthSerial(payload);
      break;
    case LOGPACKET: {
      const size_t length = strlen(payload);
      if (length == 0) break;
      char last = payload[length - 1];
      if (last == '}' || last == ',') {
        cashLogRequest(payload);
      } else {
        Serial.println("Invalid log packet received - missing closing brace");
      }
    } break;

    case BREWFATHERLOGPACKET: {
      const size_t length = strlen(payload);
      if (length == 0) break;
      char last = payload[length - 1];
      if (last == '}') {
        cashBrewfatherLogRequest(payload);
      } else {
        Serial.println("Invalid Brewfather packet received - missing closing brace");
      }
    } break;

    case CLOUDLOGPACKET:
      cashCloudLogRecord(payload);
      break;

    case CLOUDSTATEPACKET:
      cashCloudState(payload);
      break;

    case SENTINELPACKET:
      Serial.print("Sentinel from Brewcore: ");
      Serial.println(payload);
      strncpy(sentinelMsg, payload, sizeof(sentinelMsg) - 1);
      sentinelMsg[sizeof(sentinelMsg) - 1] = '\0';
      break;

    case INSTABILITYMSGPACKET:
      Serial.print("Instability message from Brewcore: ");
      Serial.println(payload);
      strncpy(exceptionMsgs[nextInstabilityMsgIndex], payload, sizeof(exceptionMsgs[0]) - 1);
      exceptionMsgs[nextInstabilityMsgIndex][sizeof(exceptionMsgs[0]) - 1] = '\0';
      nextInstabilityMsgIndex = (nextInstabilityMsgIndex + 1) % MAX_INSTABILITY_MSGS;
      break;
  }
}

// Wrapper called from loop with senderMac context
static void handlePacketWithMac(char type, const char *payload, const uint8_t *senderMac, uint32_t receivedAt) {
  if (type == HEALTH_PACKET) {
    // A health packet fits one frame. Queued old data cannot prove current life.
    if (uint32_t(millis() - receivedAt) <= 5000) healthReceive(payload, senderMac);
  } else if (type == PEERBROADCASTPACKET || type == PEERREPLYPACKET) {
    handlePeerEspNow(type, payload, senderMac);
  } else {
    handlePacket(type, payload);
  }
}

static void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (!espnowQueue || !data || len <= 0 || len > ESPNOW_MAX_FRAME) {
    ++espnowQueueDrops;
    return;
  }
  EspNowFrame frame = {};
  memcpy(frame.data, data, len);
  frame.len = len;
  frame.receivedAt = millis();
  if (mac) memcpy(frame.senderMac, mac, sizeof(frame.senderMac));
  if (xQueueSend(espnowQueue, &frame, 0) != pdTRUE) ++espnowQueueDrops;
}

// ================== TASK DE ENVIO DE LOGS ====
void logSendTask(void *pvParameters) {
  const TickType_t xDelay = pdMS_TO_TICKS(15000); // 15 segundos
  
  for(;;) {
    // Each send tagged: the status shows which one reaches the heap low point.
    heapWatchPhase(PHASE_MAIL);
    healthSendMail();
    heapWatchPhase(PHASE_GOOGLE);
    sendLogToGoogleSheets();
    heapWatchPhase(PHASE_BREWFATHER);
    sendLogToBrewfather();
    heapWatchPhase(PHASE_CLOUD);
    sendCloudLog();
    heapWatchPhase(PHASE_IDLE);

    // 15 s, or less when woken: an answer of a Povoto to a cloud request goes
    // out at once (cashCloudLogRecord).
    ulTaskNotifyTake(pdTRUE, xDelay);
  }
}

// Operational or debug mode: configured on the Connection settings page and kept in NVS (not IP based),
// like the Povoto. Devices only pair (ESP-NOW auto-detect) with peers in the same mode. Default: operational.
#define DEBUG_MODE_NVS_NAMESPACE "sidekick"
#define DEBUG_MODE_NVS_KEY       "debug"
static volatile bool configuredDebugMode = false;

static bool loadDebugModeSetting() {
  Preferences store;
  if (!store.begin(DEBUG_MODE_NVS_NAMESPACE, true)) return false;  // namespace absent: operational
  const bool debug = store.isKey(DEBUG_MODE_NVS_KEY) && store.getBool(DEBUG_MODE_NVS_KEY, false);
  store.end();
  return debug;
}

static void getDebugModeSetting(char *buf, size_t size) {
  strlcpy(buf, configuredDebugMode ? "debug" : "operational", size);
}

static bool setDebugModeSetting(const char *value) {
  String text(value);
  text.trim();
  text.toLowerCase();
  bool debug;
  if (text == "debug") debug = true;
  else if (text == "operational") debug = false;
  else return false;
  if (debug == configuredDebugMode) return true;
  Preferences store;
  const bool saved = store.begin(DEBUG_MODE_NVS_NAMESPACE, false) && store.putBool(DEBUG_MODE_NVS_KEY, debug) == sizeof(uint8_t);
  store.end();
  if (!saved) return false;
  configuredDebugMode = debug;
  applyDebugMode(debug);
  Serial.printf("[MODE] %s mode\n", debug ? "Debug" : "Operational");
  if (WiFi.status() == WL_CONNECTED) peerAutoDetect();  // the peers answer the ones in the same mode
  return true;
}

// Longest status page built so far (sizing data for MAXSTATUSLEN).
static size_t longestStatus = 0;

char *getSideKickStatus(char *st) {
  strcat(st, "Build: ");
  strcat(st, BUILD_ID);
  strcat(st, "<br>");
  // Same text as the BrewCore status (the SideKick mode is configured, see the Connection settings).
  strcat(st, debugging ? "DEBUG mode<BR>" : "Operational mode<BR>");
  char buf1[2048];
  strcat(st, getLogStatus(buf1));

  strcat(st, "<br>Performance issue Message:");
  strcat(st, sentinelMsg);


  strcat(st, "<br><br>Instability Messages:<br>");
  for (int i = 0; i < MAX_INSTABILITY_MSGS; i++) {
    byte idx = (nextInstabilityMsgIndex - i + 2*MAX_INSTABILITY_MSGS - 1) % MAX_INSTABILITY_MSGS;
    strcat(st, exceptionMsgs[idx]);
    strcat(st, "<br>"); 
  }

  strcat(st, "<br>Últimos comandos RF enviados ao BrewCore:<br>");
  if (rfLogCount == 0) {
    strcat(st, "(nenhum)<br>");
  } else {
    char rfBuf[80];
    for (byte i = 0; i < rfLogCount; i++) {
      byte idx = (rfLogHead + MAX_RF_LOG - rfLogCount + i) % MAX_RF_LOG;
      unsigned long age = (millis() - rfLog[idx].millis) / 1000UL;
      snprintf(rfBuf, sizeof(rfBuf), "&nbsp;&nbsp;[%c] código %lu &nbsp;(há %lus)<br>",
               rfLog[idx].command[0], rfLog[idx].rfCode, age);
      strcat(st, rfBuf);
    }
  }

  uint32_t espChunks, espDrops, espResets;
  getEspNowStats(&espChunks, &espDrops, &espResets);
  char buf2[128];
  snprintf(buf2, sizeof(buf2), "<br>ESP-NOW chunks: %lu<br>ESP-NOW drops: %lu<br>ESP-NOW resets: %lu<br>",
           (unsigned long)espChunks,
           (unsigned long)espDrops,
           (unsigned long)espResets);
  strcat(st, buf2);
  snprintf(buf2, sizeof(buf2), "ESP-NOW queue drops: %lu<br>",
           espnowQueueDrops.load());
  strcat(st, buf2);

  healthStatus(st, MAXSTATUSLEN);
  appendCloudLogStatus(st, MAXSTATUSLEN);
  appendHeapWatchStatus(st, MAXSTATUSLEN);
  appendAmbientSensorsStatus(st, MAXSTATUSLEN);
  if (logSendTaskHandle) {
    // Least free stack ever of the task that runs the three TLS clients.
    char stackLine[80];
    snprintf(stackLine, sizeof(stackLine), "LogSend stack free (minimum): %u bytes<br>",
             (unsigned)uxTaskGetStackHighWaterMark(logSendTaskHandle));
    strlcat(st, stackLine, MAXSTATUSLEN);
  }
  {
    // Sizing data: the web server (async_tcp) builds this page in a
    // MAXSTATUSLEN buffer on its stack; loopTask runs loop().
    const TaskHandle_t web = xTaskGetHandle("async_tcp");
    const TaskHandle_t loopTask = xTaskGetHandle("loopTask");
    char sizeLine[160];
    snprintf(sizeLine, sizeof(sizeLine),
             "Stack free (minimum): async_tcp %u, loopTask %u bytes; longest status %u of %u<br>",
             web ? (unsigned)uxTaskGetStackHighWaterMark(web) : 0u,
             loopTask ? (unsigned)uxTaskGetStackHighWaterMark(loopTask) : 0u, (unsigned)longestStatus,
             (unsigned)MAXSTATUSLEN);
    strlcat(st, sizeLine, MAXSTATUSLEN);
  }
  iotkWifiStatus(st, MAXSTATUSLEN);
  char gsURL[SHEETS_URL_MAXLEN + 1];
  getSheetsScriptURL(gsURL, sizeof(gsURL));
  strlcat(st, gsURL[0] ? "&nbsp;&nbsp;Google Sheets: configured<br>"
                       : "&nbsp;&nbsp;Google Sheets: not configured (sending disabled)<br>", MAXSTATUSLEN);
  char bfURL[BREWFATHER_URL_MAXLEN + 1];
  getBrewfatherStreamURL(bfURL, sizeof(bfURL));
  strlcat(st, bfURL[0] ? "&nbsp;&nbsp;Brewfather key: configured<br>"
                       : "&nbsp;&nbsp;Brewfather key: not configured (sending disabled)<br>", MAXSTATUSLEN);
  appendCloudSiteStatus(st, MAXSTATUSLEN);
  getPeerStatus(st, MAXSTATUSLEN);

  const size_t length = strlen(st);
  if (length > longestStatus) longestStatus = length;
  return st;
}

// ================== SETUP =====================
void setup() {
  strcpy(ESP_AppName, "Gambaino - SideKick");  
  Serial.begin(115200);
  heapWatchBegin();
  delay(500);
  Serial.printf("[BUILD] %s (%s)\n", BUILD_ID, BUILD_INFO);

  // Initialize all storage before web callbacks, LogSend or ESP-NOW can run.
  healthBegin();
  const bool logQueuesReady = initLogQueues();
  if (!logQueuesReady) Serial.println("[LOG] Could not initialize log queues");
  espnowQueue = xQueueCreateStatic(ESPNOW_QUEUE_SLOTS, sizeof(EspNowFrame),
      reinterpret_cast<uint8_t *>(espnowQueueStorage), &espnowQueueControl);
  if (!espnowQueue) Serial.println("[ESP-NOW] Could not initialize receive queue");
  if (!initCloudLog()) Serial.println("[CLOUD] Cloud log unavailable");

  // WiFi Setup (never restarts on Wi-Fi failure: keeps the in-RAM log cache)
  configuredDebugMode = loadDebugModeSetting();
  debugModeProvider = []() { return (bool)configuredDebugMode; };
  applyDebugMode(configuredDebugMode);
  IotkWifiConfig wifiConfig;   // open AP
  wifiConfig.apName = "SideKick";
  wifiConfig.onStationUp = updateDebugModeFromWiFi;
  iotkWifiBegin(wifiConfig);
  loadLogSettings();
  iotkWifiAddSettingsField({"mode", "Mode (operational or debug)", 12, getDebugModeSetting, setDebugModeSetting});
  iotkWifiAddSettingsField({"gsurl", "Google Sheets script URL (blank disables)", SHEETS_URL_MAXLEN,
                            getSheetsScriptURL, setSheetsScriptURL});
  iotkWifiAddSettingsField({"gsfolderprod", "Google datalog folder (production)", GOOGLE_LOG_FOLDER_MAXLEN,
                            getGoogleLogProductionFolder, setGoogleLogProductionFolder});
  iotkWifiAddSettingsField({"gsfolderdebug", "Google datalog folder (debug)", GOOGLE_LOG_FOLDER_MAXLEN,
                            getGoogleLogDebugFolder, setGoogleLogDebugFolder});
  iotkWifiAddSettingsField({"bfurl", "Brewfather stream URL (blank disables)", BREWFATHER_URL_MAXLEN,
                            getBrewfatherStreamURL, setBrewfatherStreamURL});
  registerMailSettings();
  loadPeers();
  registerOwnPeer(PEERTYPE_SIDEKICK);

  setStatusSource(getSideKickStatus);
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) { request->redirect("/getstatus"); });
  registerPeerSetupRoute();
  server.on("/resetbrewcore", HTTP_GET, handleResetBrewCore);
  server.on("/net", HTTP_GET, handleReconnectNetwork);
  server.on("/heap", HTTP_GET, handleHeapInfo);
  dallasMgrWeb(server); // /dallas: sensors and trim watch (IOTK_DallasMgr)
  registerCloudLogSettings();

  pinMode(RESETBREWCOREPIN, OUTPUT);
  digitalWrite(RESETBREWCOREPIN, LOW); 


  BaseType_t taskCreated = logQueuesReady ? xTaskCreatePinnedToCore(
    logSendTask,           // Função da task
    "LogSend",             // Nome da task (para debug)
    12288,                 // Stack size in bytes (SMTP and HTTPS run sequentially). Was 16384,
                           // with at most ~7 KB used (status "LogSend stack free"); the 4 KB
                           // went back to the byte heap that the TLS handshakes need.
    NULL,                  // Parâmetros (não usado)
    1,                     // Prioridade (1 = baixa)
    &logSendTaskHandle,    // Handle da task
    1                      // Core 1 – TLS handshake é CPU-intensivo; Core 0 fica livre para IDLE/WiFi stack
  ) : pdFAIL;
  if (taskCreated == pdPASS) {
    Serial.println("Log send task created on core 1");
  } else {
    Serial.println("Failed to create log send task");
  }

  // I2C (comentado - display não está sendo usado)
  // Wire.begin(I2C_SDA, I2C_SCL);

  /*
  pinMode(IR_RECEIVE_PIN, INPUT_PULLUP);

  Serial.println("\nIniciando receptor IR...");
  irrecv.setTolerance(kTolerancePercentage);
  irrecv.enableIRIn();  // Start the receiver
  Serial.println("Receptor IR ATIVO - aguardando sinais...");
  Serial.print("Buffer size: ");
  Serial.println(kCaptureBufferSize);
  Serial.print("Timeout: ");
  Serial.print(kTimeout);
  Serial.println("us");
 */

  pinMode(PINRF, INPUT);
  rf.enableReceive(digitalPinToInterrupt(PINRF));

 
  // Serial2 – comunicação com outro ESP32 (definições em GambainoCommon.h)
  Serial2.setRxBufferSize(MAXPACKETSIZE*2+32); // aumenta buffer RX para evitar overflow
  Serial2.setTimeout(5);
  Serial2.begin(SERIAL2_SPEED, SERIAL_8N1, SERIAL2_RX, SERIAL2_TX);

  if (espnowQueue && esp_now_init() == ESP_OK) {
    esp_now_register_recv_cb(onEspNowRecv);
    Serial.println("ESP-NOW receiver initialized");
  } else {
    Serial.println("ESP-NOW init failed");
  }
  ambientSensorsBegin(); // barometer and environment thermometer, broadcast to the Povotos
}

// ================== LOOP ======================
void loop() {
  static unsigned long lastSerial2Read = 0;

  if (resetBrewCoreUntil && (long)(millis() - resetBrewCoreUntil) >= 0) {
    digitalWrite(RESETBREWCOREPIN, LOW);
    resetBrewCoreUntil = 0;
  }
  iotkWifiProcess();
  handle_IOTK();
  forwardCloudCommands();
  ambientSensorsProcess();

  // reads Serial2 
  if (MILLISDIFF(lastSerial2Read, 10)) {
    lastSerial2Read = millis();
    // readSerial2 has a bounded per-call budget. Drain enough calls for a
    // MAXPACKETSIZE frame before its 100 ms assembly timeout.
    for (int pass = 0; pass < 20 && Serial2.available(); pass++) {
      if (char type = readSerial2(serial2Buffer, sizeof(serial2Buffer))) {
        handlePacket(type, serial2Buffer);
      }
    }
  }

  // Bound each drain so continuous ESP-NOW traffic cannot starve Serial2.
  EspNowFrame frame;
  for (int pass = 0; espnowQueue && pass < ESPNOW_QUEUE_SLOTS &&
       xQueueReceive(espnowQueue, &frame, 0) == pdTRUE; ++pass) {
    // Store sender MAC in a static so the non-capturing lambda can access it
    static uint8_t espnowCurrentSenderMac_[6];
    static uint32_t espnowReceivedAt;
    espnowReceivedAt = frame.receivedAt;
    memcpy(espnowCurrentSenderMac_, frame.senderMac, 6);
    processEspNowData(frame.data, frame.len, frame.senderMac, [](char type, const char *payload) {
      handlePacketWithMac(type, payload, espnowCurrentSenderMac_, espnowReceivedAt);
    });
  }


  healthProcess();

  if (rf.available()) {
    // Obtém o valor recebido
    unsigned long value = rf.getReceivedValue();
    const unsigned int bitLength = rf.getReceivedBitlength();
    const bool validRFFrame = value != 0 && bitLength == 24;
    
    if (!validRFFrame) {
      //Serial.println("Código desconhecido recebido");
    } else {
      Serial.println("=============================");
      Serial.print("Código recebido: ");
      Serial.println(value);
      Serial.print("Bits: ");
      Serial.println(bitLength);
      Serial.print("Protocolo: ");
      Serial.println(rf.getReceivedProtocol());
      Serial.print("Delay: ");
      Serial.println(rf.getReceivedDelay());
      Serial.println("=============================");
    }
    
    // Reset para receber o próximo sinal
    rf.resetAvailable();

    // Anti-bouncing: ignora o mesmo código repetido dentro de 1 segundo
    static unsigned long lastRFMillis = 0;
    static unsigned long lastRFValue  = 0;
    if (validRFFrame && (value != lastRFValue || millis() - lastRFMillis >= 1000)) {
      lastRFValue  = value;
      lastRFMillis = millis();
      switch (value) {
        case 753828:
          sendSerial2(RCCOMMANDPACKET, "A");
          logRFCommand(value, "A");
          break;
        case 753832:
          sendSerial2(RCCOMMANDPACKET, "B");
          logRFCommand(value, "B");
          break;
        case 753825:
          sendSerial2(RCCOMMANDPACKET, "C");
          logRFCommand(value, "C");
          break;
        case 753826:
          sendSerial2(RCCOMMANDPACKET, "D");
          logRFCommand(value, "D");
          break;
        default:
          logRFCommand(value, "?");
          break;
      }
    }

  }



/*
  static unsigned long lastIrOk = 0;
  // Verifica receptor IR
  if (irrecv.decode(&results)) {
    uint32_t now = millis();
    lastIrOk = now;
    irrecv.resume();

    Serial.printf(D_STR_TIMESTAMP " : %06u.%03u\n", now / 1000, now % 1000);
    if (results.overflow)
      Serial.printf(D_WARN_BUFFERFULL "\n", kCaptureBufferSize);

    Serial.println(D_STR_LIBRARY "   : v" _IRREMOTEESP8266_VERSION_STR "\n");
    if (kTolerancePercentage != kTolerance)
      Serial.printf(D_STR_TOLERANCE " : %d%%\n", kTolerancePercentage);

    Serial.print(resultToHumanReadableBasic(&results));

    String description = IRAcUtils::resultAcToString(&results);
    if (description.length()) Serial.println(D_STR_MESGDESC ": " + description);
    yield();



    Serial.println(resultToSourceCode(&results));
    Serial.println();
    yield();


    // Mapeia comandos IR para Serial2
    switch (results.command) {
      case 0xDE:      // seta para cima controle creative
      case 0x17: // Verde controle antigo
        sendSerial2(RCCOMMANDPACKET, "W");
        break;

      case 0xB1:      // seta para baixo controle creative
      case 0x18:   // amarelo controle antigo
        sendSerial2(RCCOMMANDPACKET, "D");
        break;

      case 0x81:      // select controle creative
      case 0x16:    // vermelho controle antigo
        sendSerial2(RCCOMMANDPACKET, "S");
        break;
    }

    Serial.print("COMMAND: ");
    Serial.print(results.command, HEX);
    Serial.print("  ");
    Serial.println(results.command, BIN);
  }
  if (millis() - lastIrOk > 60000) {
    irrecv.disableIRIn();
    delay(5);
    irrecv.enableIRIn();
    lastIrOk = millis();
    //Serial.println("IR restarted (watchdog)");
  }  
    */

}
