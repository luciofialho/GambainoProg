#define USER_SETUP_INFO
#include <FS.h>
#include <LittleFS.h>
#include <TFT_eSPI.h>  // Biblioteca TFT_eSPI
#include <SPI.h>
#include <Wire.h>      // Biblioteca I2C
#include "IOTK.h"

#include "displayUtils.h"
#include "Povoto_UI.h"
#include "GambainoCommon.h"
#include "HealthProtocol.h"
#include "PovotoHealth.h"
#include <user_setup.h>
#include "PovotoData.h"
#include "PovotoPages.h"
#include "PovotoWifi.h"
#include "PovotoMail.h"
#include "IOTK_WifiConfig.h"

#include "IOTK_NTP.h"
#include "IOTK_Dallas.h"
#include "IOTK_DallasMgr.h"
#include "DallasSensors.h"
#include "TemperatureLearning.h"
#include "PovotoAlarms.h"
#include "IOTK_GLog.h"

#include "PovotoCommon.h"

#include "TemperatureControl.h"
#include "PressureControl.h"
#include "datalog.h"
#include "IOTK_ESPAsyncServer.h"
#include <ElegantOTA.h>
#include "PovotoTasks.h"
#include "AutoSetpoints.h"
#include "GraphHistory.h"
#include "CloudLog.h"
#include "CloudSync.h"
#include "PovotoFilesystem.h"
#include "PovotoGraphScreen.h"
#include "AtmosphericPressure.h"
#include "CalibrationEvents.h"
#include "VentingTest.h"
#include "ExpansionTank.h"
#include "LeakHold.h"
#include "HoldTest.h"
#include "ZeroDrift.h"
#include "Feedback.h"
#include "Additions.h"
#include "SGReadings.h"
#include "VolumeRebase.h"
#include "BuildId.h"
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>

//#include "esp_heap_caps.h"


TFT_eSPI tft = TFT_eSPI();  // Usa as definições do User_Setup.h
TFT_eSPI_Button touchBtn; 

//#define MAXSTATUSLEN 4096

char buf[PRESSURE_STATUS_SIZE]; // The pressure status is the largest section written here.

static volatile bool resetDisplayRequested = false;
static char datalogBuffer[MAXPACKETSIZE+2];
// /getstatus page, in PSRAM (allocated on the first request); its own size,
// independent of the library's MAXSTATUSLEN (tests/check_status_sizes.py).
static constexpr size_t POVOTO_STATUS_SIZE = 16384;
static char *webStatusBuffer = nullptr;
bool soundAlarm = false;
volatile uint8_t buzzerBeepRequest = 0;

static constexpr unsigned long LOOP_SLOW_MS = 1000UL;
static unsigned long loopPrevStart = 0;
static unsigned long loopMaxMs = 0;
static uint32_t loopMaxEpoch = 0;
static uint32_t loopSlowCount = 0;
static unsigned long loopLastSlowMs = 0;
static uint32_t loopLastSlowEpoch = 0;

char *getPovotoStatus(char *st);
static char *appendPovotoStatus(char *st, size_t size);

void handleResetDisplay(AsyncWebServerRequest *request) {
  Serial.println(">>> RESET DISPLAY REQUEST <<<");
  resetDisplayRequested = true;  // defer to main loop — cannot call delay()/SPI from async task
  request->redirect("/control");
}

void handleReconnectNetwork(AsyncWebServerRequest *request) {
  Serial.println(">>> RECONNECTNETWORK REQUEST <<<");
  povotoWiFiReconnect();
  responseConfirmation(request, "Reconnecting to WiFi...", "/control");
}

void handleFactoryReset(AsyncWebServerRequest *request) {
  if (!resetPovotoDataToFactoryDefaults()) {
    request->send(500, "text/plain", "Factory reset could not be saved to NVS.");
    return;
  }
  request->send(200, "text/plain", "Factory defaults restored.");
}

const char *resetReasonToString(esp_reset_reason_t reason); // IOTK_ESPAsyncServer

// Own handler (static buffer, not the library's): it must carry the header
// lines of the library's status too (uptime, reset reason).
void handlePovotoStatus(AsyncWebServerRequest *request) {
  if (!webStatusBuffer)
    webStatusBuffer = (char *)heap_caps_malloc(POVOTO_STATUS_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!webStatusBuffer) {
    request->send(500, "text/plain", "No memory for the status page.");
    return;
  }
  char uptime[16];
  snprintf(webStatusBuffer, POVOTO_STATUS_SIZE,
    "Povoto<br>Build: %s<br>Network: %s<br>RSSI: %d (uptime: %s)<br>Reset: %s<br>",
    BUILD_ID,
    WiFi.status() == WL_CONNECTED ? WiFi.SSID().c_str() : "not connected",
    WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0, formatedUptime(uptime),
    resetReasonToString(esp_reset_reason()));
  const size_t used = strlen(webStatusBuffer);
  const size_t withNvs = used + formatNvsStatus(webStatusBuffer + used, POVOTO_STATUS_SIZE - used); // IOTK_ESPAsyncServer
  const size_t withFailure = withNvs + storageFailureStatus(webStatusBuffer + withNvs, POVOTO_STATUS_SIZE - withNvs);
  dallasMgrProblems(webStatusBuffer + withFailure, POVOTO_STATUS_SIZE - withFailure); // trim changed
  appendPovotoStatus(webStatusBuffer, POVOTO_STATUS_SIZE);
  request->send(200, "text/html; charset=utf-8", webStatusBuffer);
}

// Library's status source (its handler, not used by the Povoto, has MAXSTATUSLEN + 1 bytes).
char *getPovotoStatus(char *st) {
  return appendPovotoStatus(st, MAXSTATUSLEN);
}

static char *appendPovotoStatus(char *st, size_t size) {
  char smallBuf[100] = "Implementar";
  NTPFormatedDateTime(smallBuf);
  
  snprintf(buf,199,"<BR>Time: %s<BR>",smallBuf);
  strnncat(st,buf,size);

  snprintf(buf,199,"<BR>Debug: %s<br>",debugging ? "ON" : "OFF");
  strnncat(st,buf,size);

  const size_t webTotal = povotoWebFS().totalBytes();
  const size_t webUsed = povotoWebFS().usedBytes();
  const size_t dataTotal = povotoDataFS().totalBytes();
  const size_t dataUsed = povotoDataFS().usedBytes();
  snprintf(buf, sizeof(buf),
           "FS web: %u / %u B used (%u free)<br>"
           "FS data: %u / %u B used (%u free)%s<br>"
           "PSRAM: %u / %u B used (%u free; largest block %u)<br>"
           "Graph: %u points<br>",
           unsigned(webUsed), unsigned(webTotal), unsigned(webTotal >= webUsed ? webTotal - webUsed : 0),
           unsigned(dataUsed), unsigned(dataTotal), unsigned(dataTotal >= dataUsed ? dataTotal - dataUsed : 0),
           povotoHasSeparateDataFS() ? "" : " (shared with web)",
           unsigned(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) -
                    heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
           unsigned(heap_caps_get_total_size(MALLOC_CAP_SPIRAM)),
           unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
           unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
           unsigned(graphHistoryCount()));
  strnncat(st, buf, size);

  snprintf(buf, 199, "<br>Temp: %.2f C (considered %.2f C); pressure %.3f bar<br>",
           dallasTemperature, ControlData.temperature, ControlData.pressure);
  strnncat(st, buf, size);
  buf[0] = '\0';
  getTemperatureControlStatus(buf);
  strnncat(st,buf,size);
  buf[0] = '\0';
  getPressureControlStatus(buf);
  strnncat(st,buf,size);
  buf[0] = '\0';
  GLogGetEspNowStatus(buf, sizeof(buf));
  strnncat(st,buf,size);

  getPeerStatus(st, size);

  { // Window type and end time, in one line (room in the page for the additions)
    static const char *taskLabels[] = { "none", "Dump", "Gas venting/injection", "Addition", "Dry hopping", "Dynamic hopping" };
    const char *label = (taskWindowType <= 5) ? taskLabels[taskWindowType] : "Unknown";
    const unsigned long now = millis();
    const long secsLeft = taskWindowEndTime > now ? (long)((taskWindowEndTime - now) / 1000UL) : 0;
    snprintf(buf, 199, "<br>Window: %s; end %lu ms (%ld s)<br>",
             label, taskWindowEndTime, secsLeft);
    strnncat(st, buf, size);
  }

  { // loop duration since boot
    char maxWhen[20] = "", slowWhen[20] = "";
    if (loopMaxEpoch) formatLocalEpochISO(loopMaxEpoch, maxWhen, sizeof(maxWhen));
    if (loopLastSlowEpoch) formatLocalEpochISO(loopLastSlowEpoch, slowWhen, sizeof(slowWhen));
    snprintf(buf, 199, "<br><b>Loop:</b> max %lu ms (%s); %lu over %lu ms",
             loopMaxMs, maxWhen[0] ? maxWhen : "-", (unsigned long)loopSlowCount, LOOP_SLOW_MS);
    strnncat(st, buf, size);
    if (loopSlowCount) {
      snprintf(buf, 199, ", last %lu ms at %s", loopLastSlowMs, slowWhen);
      strnncat(st, buf, size);
    }
    strnncat(st, "<br>", size);
  }

  povotoHealthStatus(buf, 199);
  strnncat(st, buf, size);

  // Estado atual dos pinos digitais
  snprintf(buf, 199,
    "<br><b>Pins:</b> Chiller=%d LedChiller=%d Heater=%d LedHeater=%d Valve=%d VentLed=%d Buzzer=%d Led=%d<br>",
    digitalRead(PINCHILLER), digitalRead(PINLEDCHILLER), digitalRead(PINHEATER), digitalRead(PINLEDHEATER),
    digitalRead(PINTRANSFERVALVE), digitalRead(PINVENTINGLED), digitalRead(PINBUZZER), digitalRead(PINLED));
  strnncat(st, buf, size);

  return st;
}

static void handlePovotoEspNow(char type, const char *payload) {
  if (type == HEALTH_ACK_PACKET) {
    povotoHealthAck(payload, espNowSenderMac());
  }
  else if (type == TRANSFERSTARTPACKET) {
    // payload: "batchNum,inoculationTemp"
    char buf[32];
    strncpy(buf, payload, 31);
    buf[31] = '\0';
    char *comma = strchr(buf, ',');
    if (!comma) return;
    *comma = '\0';
    int   batchNum = atoi(buf);
    float inocTemp = atof(comma + 1);
    BatchData.batchNumber = (uint16_t)batchNum;
    writeBatchDataToNIV();
    SetPointData.setPointTemp = inocTemp;
    SetPointData.mode = MODE_BREWING_TRANSFERING;
    writeSetPointDataToNIV();
    resetChillHeatCycle();
    Serial.printf("TransferStart: batch=%d temp=%.1f\n", batchNum, inocTemp);
  }
  else if (type == TRANSFERENDPACKET) {
    SetPointData.mode = MODE_FERMENTING;
    writeSetPointDataToNIV();
    resetChillHeatCycle();
    resetCountersForNewBatch();
    Serial.println("TransferEnd: mode set to fermenting");
  }
  else if (type == CLOUDCMDPACKET) {
    cloudSyncReceive(payload, espNowSenderMac()); // applied in loop(), SideKick only
  }
  else if (type == ENVTEMPPACKET) {
    // The SideKick's own thermometer is preferred over the BrewCore's.
    const uint8_t *sender = espNowSenderMac();
    bool sidekickMac = false;
    for (uint8_t i = 0; i < 6; ++i) sidekickMac = sidekickMac || peerSideKick.mac[i] != 0;
    sidekickMac = sidekickMac && sender && memcmp(sender, peerSideKick.mac, 6) == 0;
    setEnvironmentTemperatureFromPacket(payload, sidekickMac);
  }
  else if (type == ATMPRESSUREPACKET) {
    setAtmosphericPressureFromPacket(payload);
  }
}

// 2026-11: the fermenter thermometer offset moved from FMTData ("fermOffset") to IOTK_DallasMgr,
// by ROM (page /dallas). Moved once: the old field is zeroed after the copy and no longer used.
// With no fermenter sensor assigned, or when that sensor already has an offset in the manager,
// the old value is discarded (accepted loss) and the event says so.
static void migrateFermenterOffset() {
  const float old = FMTData.fermenterThermometerOffset;
  if (old == 0.0f) return;
  const uint8_t *rom = FMTData.dallasAddress[DALLAS_ROLE_FERMENTER];
  const bool assigned = !dallasAddressEmpty(rom);
  const float existing = assigned ? dallasMgrOffset(rom) : 0.0f;
  char outcome[80];
  if (!assigned) {
    strlcpy(outcome, "discarded: no fermenter sensor assigned", sizeof(outcome));
  } else if (existing != 0.0f) {
    snprintf(outcome, sizeof(outcome), "discarded: the sensor already has %+.2f C in the Dallas manager", existing);
  } else if (!dallasMgrSetOffset(rom, old)) {
    Serial.printf("[DALLAS] fermenter offset %+.2f C not migrated (NVS)\n", old);
    return; // tried again at the next boot
  } else {
    strlcpy(outcome, "moved to the Dallas manager", sizeof(outcome));
  }
  char text[120];
  snprintf(text, sizeof(text), "fermenter offset %+.2f C %s", old, outcome);
  FMTData.fermenterThermometerOffset = 0.0f;
  writeFMTDataToNIV();
  calibrationEventAppend("dallas-trim", text);
  Serial.printf("[DALLAS] %s\n", text);
}

void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.printf("[BUILD] %s (%s)\n", BUILD_ID, BUILD_INFO);
  NTPBegin(-3);   // antes de WiFi/servidor: nenhum sync NTP pode ocorrer com fuso 0

  // Mounted before the data is loaded: rules, feedback and the daily headspace are record
  // files (PovotoFilesystem.h). The result is checked and reported further down.
  povotoFilesystemBegin();
  povotoDataInit();
  debugModeProvider = []() { return FMTData.debugMode; };
  // The SideKick owns the actual Google destinations. Keep the producer's
  // debug/production distinction in the record so it can route both safely.
  datalogFolderProvider = []() -> const char * {
    return debugging ? GOOGLE_LOG_FOLDER_DEBUG_MARKER : GOOGLE_LOG_FOLDER_PRODUCTION_MARKER;
  };
  applyDebugMode(FMTData.debugMode);
  cloudLogBegin();
  cloudSyncBegin();
  ElegantOTA.onStart([]() {
    writeCountersDataToNIV();
    saveCO2Buffers(); // the CO2 windows continue after the update (docs/gco2-rate.md)
    writeFeedbackToNIV(); // otherwise saved once per hour (docs/feedback.md)
  });
  //esp_register_shutdown_handler(writeCountersDataToNIV);

  updateAppName();
  povotoWiFiInit();
  povotoMailInit();
  loadPeers();
  registerOwnPeer(PEERTYPE_POVOTO, FMTData.PovotoNum);

  GLogEspNowInit();
  GLogEspNowSetPeer(peerSideKick.mac);
  GLogSetOutput(GLOG_OUTPUT_ESPNOW);
  setPeersSavedCallback([]() { GLogEspNowSetPeer(peerSideKick.mac); });
  initPeerEspNowReceive();  // must be after GLogEspNowInit (which calls esp_now_init)
  setExtraEspNowHandler(handlePovotoEspNow);

  // The browser opens on the dashboard; its menu icon leads to /menu.
  // Through the setup AP it opens on /wifi, which links to the dashboard.
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->redirect(iotkWifiRequestViaAP(request) ? "/wifi" : "/dashboard/");
  });
  server.on("/menu", HTTP_GET, handleMainMenu);
  // Old bookmarks and the previous dashboard point to /config.
  server.on("/config", HTTP_GET, [](AsyncWebServerRequest *request) { request->redirect("/menu"); });
  // Logos, with the web pages in LittleFS (data/www/assets); the cloud copies
  // the same files.
  server.on("/assets/povoto.svg", HTTP_GET, [](AsyncWebServerRequest *request) {
    sendWebPageFile(request, "/www/assets/povoto.svg", "image/svg+xml");
  });
  server.on("/assets/brewtal.svg", HTTP_GET, [](AsyncWebServerRequest *request) {
    sendWebPageFile(request, "/www/assets/brewtal.svg", "image/svg+xml");
  });
  
  server.on("/fmtsettings/save", HTTP_GET, handleFMTDataSave);
  server.on("/fmtsettings/load", HTTP_POST, handleFMTDataLoad);
  server.on("/fmtsettings/update", HTTP_POST, handleFMTDataUpdate);
  server.on("/fmtsettings/dallasscan", HTTP_GET, handleDallasScan);
  server.on("/fmtsettings/dallasidentify", HTTP_GET | HTTP_POST, handleDallasIdentify);
  server.on("/fmtsettings", HTTP_GET, handleFMTDataPage);
  // Old name of the page (bookmarks).
  server.on("/fmtdata", HTTP_GET, [](AsyncWebServerRequest *request) { request->redirect("/fmtsettings"); });
  server.on("/userConfig", HTTP_GET, handleUserConfigPage);
  server.on("/userConfig/update", HTTP_POST, handleUserConfigUpdate);
  
  server.on("/calibration/zero/start", HTTP_POST, handleSensorZeroStart);
  server.on("/calibration/zero/abort", HTTP_POST, handleSensorZeroAbort);
  server.on("/calibration/zero/save", HTTP_POST, handleSensorZeroSave);
  server.on("/calibration/pointb/start", HTTP_POST, handleSensorPointBStart);
  server.on("/calibration/pointb/save", HTTP_POST, handleSensorPointBSave);
  server.on("/calibration/events.txt", HTTP_GET, handleCalibrationEventsText);
  server.on("/calibration/venting/start", HTTP_POST, handleVentingTestStart);
  server.on("/calibration/venting/abort", HTTP_POST, handleVentingTestAbort);
  server.on("/calibration/venting/continue", HTTP_POST, handleVentingTestContinue);
  server.on("/calibration/venting/save", HTTP_POST, handleVentingTestSave);
  server.on("/calibration/venting.csv", HTTP_GET, handleVentingTestCSV);
  server.on("/calibration/cleaning/start", HTTP_POST, handleValveCleaningStart);
  server.on("/calibration/cleaning/abort", HTTP_POST, handleValveCleaningAbort);
  server.on("/calibration/expansion/start", HTTP_POST, handleExpansionTankStart);
  server.on("/calibration/expansion/abort", HTTP_POST, handleExpansionTankAbort);
  server.on("/calibration/expansion/save", HTTP_POST, handleExpansionTankSave);
  server.on("/calibration/expansion.csv", HTTP_GET, handleExpansionTankCSV);
  server.on("/calibration/leak/start", HTTP_POST, handleLeakHoldStart);
  server.on("/calibration/leak/abort", HTTP_POST, handleLeakHoldAbort);
  server.on("/calibration/leak.csv", HTTP_GET, handleLeakHoldCSV);
  server.on("/calibration/holdtest/start", HTTP_POST, handleHoldTestStart);
  server.on("/calibration/holdtest/abort", HTTP_POST, handleHoldTestAbort);
  server.on("/calibration/holdtest.csv", HTTP_GET, handleHoldTestCSV);
  server.on("/calibration/zerodrift/start", HTTP_POST, handleZeroDriftStart);
  server.on("/calibration/zerodrift/stop", HTTP_POST, handleZeroDriftStop);
  server.on("/calibration/zerodrift/save", HTTP_POST, handleZeroDriftSave);
  server.on("/calibration/zerodrift.csv", HTTP_GET, handleZeroDriftCSV);
  server.on("/calibration/feedback/nucleation", HTTP_POST, handleFeedbackUseNucleation);
  server.on("/calibration", HTTP_GET, handleCalibrationDataPage);
  server.on("/calibration/refresh-current", HTTP_GET, handleCalibrationCurrentRefresh);
  server.on("/calibration/update", HTTP_POST, handleCalibrationDataUpdate);
  
  server.on("/batch", HTTP_GET, handleBatchDataPage);
  server.on("/batch/update", HTTP_POST, handleBatchDataUpdate);
  // [ADDITIONS] Sub-routes before /additions (prefix matching).
  server.on("/additions/preview", HTTP_POST, handleAdditionsPreview);
  server.on("/additions/add", HTTP_POST, handleAdditionsAdd);
  server.on("/additions/undo", HTTP_POST, handleAdditionsUndo);
  server.on("/additions", HTTP_GET, handleAdditionsPage);
  server.on("/sg/action", HTTP_POST, handleSGAction); // before /sg (prefix matching)
  server.on("/volume/rebase", HTTP_POST, handleVolumeRebase); // before /volume (prefix matching)
  server.on("/volume", HTTP_GET, handleVolumePage);
  server.on("/sg", HTTP_GET, handleSGPage);

  server.on("/counters", HTTP_GET, handleCountersDataPage);
  server.on("/counters/update", HTTP_POST, handleCountersDataUpdate);
  
  // Sub-routes must be registered BEFORE the parent /setpoint route (ESPAsyncWebServer prefix matching)
  server.on("/setpoint/update", HTTP_POST, handleSetPointDataUpdate);
  server.on("/setpoint/auto/update", HTTP_POST, handleAutoSetpointUpdate);
  server.on("/setpoint/auto/reset", HTTP_POST, handleAutoSetpointReset);
  server.on("/setpoint/auto/trigger", HTTP_POST, handleAutoSetpointTrigger);
  server.on("/setpoint/auto/export", HTTP_GET, handleAutoSetpointExport);
  server.on("/setpoint/auto/import", HTTP_POST, handleAutoSetpointImport);
  server.on("/setpoint", HTTP_GET, handleSetPointDataPage);
  
  // Sub-routes must be registered BEFORE the parent /control route,
  // because ESPAsyncWebServer uses prefix matching (a /control handler
  // also matches /control/auto, /control/relief, etc.)
  server.on("/control/update", HTTP_POST, handleControlDataUpdate);
  server.on("/control/auto", HTTP_GET, handleControlAuto);
  server.on("/control/relief", HTTP_POST, handleControlReliefOnce);
  server.on("/control", HTTP_GET, handleControlDataPage);

  server.on("/debugparams/graphs/demo", HTTP_POST, handleGraphsGenerateDemo);
  server.on("/debugparams/update", HTTP_POST, handleDebugParamsUpdate);
  server.on("/debugparams/cloud", HTTP_POST, handleDebugCloudUpdate);
  server.on("/debugparams", HTTP_GET, handleDebugParamsPage);
  // Register child paths before /graphs (prefix-matching async server).
  server.on("/graphs/meta.json", HTTP_GET, handleGraphsMeta);
  server.on("/graphs/data.csv", HTTP_GET, handleGraphsCSV);
  server.on("/graphs/uPlot.iife.min.js", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/www/uPlot.iife.min.js", "application/javascript");
  });
  server.on("/graphs/uPlot.min.css", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/www/uPlot.min.css", "text/css");
  });
  server.on("/graphs/graphs.js", HTTP_GET, [](AsyncWebServerRequest *request) {
    sendWebPageFile(request, "/www/graphs.js", "application/javascript");
  });
  server.on("/graphs/graphs.css", HTTP_GET, [](AsyncWebServerRequest *request) {
    sendWebPageFile(request, "/www/graphs.css", "text/css");
  });
  server.on("/graphs/", HTTP_GET, handleGraphsPage);
  server.on("/graphs", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->redirect("/graphs/");
  });

  // Register child paths before /dashboard (prefix-matching async server).
  server.on("/dashboard/status.json", HTTP_GET, handleDashboardStatus);
  server.on("/dashboard/dashboard.js", HTTP_GET, [](AsyncWebServerRequest *request) {
    sendWebPageFile(request, "/www/dashboard.js", "application/javascript");
  });
  server.on("/dashboard/lcars.ttf", HTTP_GET, [](AsyncWebServerRequest *request) {
    AsyncWebServerResponse *response = request->beginResponse(LittleFS, "/www/lcars.ttf", "font/ttf");
    if (!response) {
      request->send(404, "text/plain", "File missing from LittleFS");
      return;
    }
    response->addHeader("Cache-Control", "max-age=86400");
    request->send(response);
  });
  // Same background bitmap as the TFT main screen; browsers render BMP natively.
  server.on("/dashboard/LCars.bmp", HTTP_GET, [](AsyncWebServerRequest *request) {
    AsyncWebServerResponse *response = request->beginResponse(LittleFS, "/LCars.bmp", "image/bmp");
    if (!response) {
      request->send(404, "text/plain", "File missing from LittleFS");
      return;
    }
    response->addHeader("Cache-Control", "max-age=86400");
    request->send(response);
  });
  server.on("/dashboard/", HTTP_GET, handleDashboardPage);
  server.on("/dashboard", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->redirect("/dashboard/");
  });

  // Sub-routes must be registered BEFORE the parent /tasks route (ESPAsyncWebServer prefix matching)
  server.on("/tasks/start", HTTP_POST, handleTaskStart); // POST only: a reload must not start a task
  server.on("/tasks/active", HTTP_GET, handleTaskActive);
  server.on("/tasks/finish", HTTP_GET, handleTaskFinish);
  server.on("/tasks/cancel", HTTP_GET, handleTaskCancel);
  server.on("/tasks", HTTP_GET, handleTasksPage);

  
  server.on("/resetdisplay", HTTP_GET, handleResetDisplay);
  server.on("/net", HTTP_GET, handleReconnectNetwork);
  server.on("/factoryreset", HTTP_POST, handleFactoryReset);
  server.on("/getstatus", HTTP_GET, handlePovotoStatus);
  server.on("/ventstatus", HTTP_GET, handleVentStatus);
  server.on("/temperaturestatus", HTTP_GET, [](AsyncWebServerRequest *request) {
    char status[1024];
    getAdaptiveTemperatureStatus(status, sizeof(status));
    request->send(200, "text/plain; charset=utf-8", status);
  });
  server.on("/restart", HTTP_GET, ESPRestart);
  // Read-only download of the core dump partition (last panic), decoded on the PC
  // with the firmware.elf of the build that crashed.
  server.on("/coredump", HTTP_GET, [](AsyncWebServerRequest *request) {
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    uint32_t header;
    if (!partition) {
      request->send(404, "text/plain", "No coredump partition");
      return;
    }
    if (esp_partition_read(partition, 0, &header, sizeof(header)) != ESP_OK || header == 0xFFFFFFFF) {
      request->send(404, "text/plain", "No coredump available");
      return;
    }
    AsyncWebServerResponse *response = request->beginChunkedResponse("application/octet-stream",
        [partition](uint8_t *buffer, size_t maxLen, size_t index) -> size_t {
          if (index >= partition->size) return 0;
          const size_t length = partition->size - index < maxLen ? partition->size - index : maxLen;
          return esp_partition_read(partition, index, buffer, length) == ESP_OK ? length : 0;
        });
    response->addHeader("Content-Disposition", "attachment; filename=\"coredump.bin\"");
    request->send(response);
  });
  povotoWiFiRegisterRoutes();

  setStatusSource(getPovotoStatus);
  registerPeerSetupRoute();
  ElegantOTA.begin(&server);

  // Legacy devices mount the original shared partition; migrated devices
  // mount independent web and persistent-data partitions. Never autoformat.
  if (!povotoFilesystemBegin()) {
    Serial.println("Erro ao montar o LittleFS (web ou dados)");
    return;
  }
  Serial.printf("LittleFS montado: %s\n",
                povotoHasSeparateDataFS() ? "web + persist" : "legado compartilhado");
  graphHistoryBegin();
  server.begin();

  initTFT();
  
  
  Wire.begin(PINSDA, PINSCL); 
  atmosphericPressureBegin(); // the pressure comes from the SideKick (docs/atmospheric-pressure.md)

  Wire.beginTransmission(FT_ADDR);
  bool touchPresent = (Wire.endTransmission() == 0);
  setTouchControllerReady(touchPresent);
  if (touchPresent) {
    uint8_t vend = rd(0xA8); // deve dar 0x11 (FocalTech)
    uint8_t chip = rd(0xA3); // 0x06 ou 0x36
    Serial.printf("VendorID=0x%02X, ChipID=0x%02X\n", vend, chip);
  } else {
    Serial.printf("Touch FocalTech nao detectado no I2C (addr 0x%02X, SDA=%d SCL=%d)\n", FT_ADDR, PINSDA, PINSCL);
  }

  
  // Teste de inicialização do touch SPI
  //Serial.println("Inicializando touch SPI...");
  //uint16_t calData[5];
  //uint8_t calDataOK = 0;
  
  pinMode(TFT_RST,OUTPUT);
  pinMode(PINCHILLER, OUTPUT);
  pinMode(PINLEDCHILLER, OUTPUT);
  pinMode(PINHEATER, OUTPUT);
  pinMode(PINLEDHEATER, OUTPUT);
  pinMode(PINTRANSFERVALVE, OUTPUT);
  pinMode(PINVENTINGLED, OUTPUT);
  pinMode(PINBUZZER, OUTPUT);
  pinMode(PINBTN, INPUT);
  digitalWrite(PINCHILLER, LOW);
  digitalWrite(PINLEDCHILLER, LOW);
  digitalWrite(PINHEATER, LOW); 
  digitalWrite(PINLEDHEATER, LOW);  
  digitalWrite(PINTRANSFERVALVE, LOW);
  digitalWrite(PINVENTINGLED, LOW);
  digitalWrite(PINBUZZER, LOW);
  statusLedWrite(0, 0, 0);
  povotoAlarmsSetup();

  mainScreen();

  // 1.5 s between conversions instead of the library's 1 s: with 1 s the QT18B20 clones gave
  // every other reading ~0.4 C high; measured 2026-11-12, the jumps stop between 1.2 and 1.3 s.
  extern int DallasInterval; // IOTK_Dallas.cpp, not in its header
  DallasInterval = 1500;
  // setResolution() would also copy the scratchpad to the sensor EEPROM (library default):
  // on the QT18B20 its 3-byte write puts the configuration into byte 6 and the copy keeps it.
  // The resolution is applied at every boot, so it does not need the EEPROM.
  Dallas.setAutoSaveScratchPad(false);
  DallasSetup(PINDALLAS);
  dallasSensorsSetup(); // one slot per role (docs/thermometers.md)
  // Trim watch of family A sensors and the /dallas page (IOTK_DallasMgr, docs/thermometers.md).
  dallasMgrAddBus(&oneWire, "Povoto");
  dallasMgrOnEvent([](const char *text, bool) { calibrationEventAppend("dallas-trim", text); });
  dallasMgrBegin();
  migrateFermenterOffset();
  dallasMgrOnOffsetChanged([](const uint8_t *rom, float) {
    // The readings step by the change: what was learned is in the old scale.
    if (memcmp(rom, FMTData.dallasAddress[DALLAS_ROLE_FERMENTER], 8) == 0) invalidateTemperatureLearning();
  });
  dallasMgrWeb(server);
  if (!dallasRoleAssigned(DALLAS_ROLE_FERMENTER))
    Serial.println("[DALLAS] Fermenter thermometer NOT assigned: temperature control idle");
  else if (!dallasOnBus(FMTData.dallasAddress[DALLAS_ROLE_FERMENTER]))
    Serial.println("[DALLAS] Fermenter thermometer NOT found on the bus");

  GLogSetBuffer(datalogBuffer, sizeof(datalogBuffer));
}

void loop() {
  { // time between consecutive loop() starts: a slow pass delays every reading and alarm
    const unsigned long t = millis();
    if (loopPrevStart) {
      const unsigned long d = t - loopPrevStart;
      if (d > loopMaxMs) {
        loopMaxMs = d;
        loopMaxEpoch = NTPEpoch();
      }
      if (d > LOOP_SLOW_MS) {
        ++loopSlowCount;
        loopLastSlowMs = d;
        loopLastSlowEpoch = NTPEpoch();
      }
    }
    loopPrevStart = t;
  }
  ElegantOTA.loop(); // required to actually reboot after a successful update
  povotoWiFiProcess();
  checkTaskExpiration();
  collectTaskLogSamples();
  additionsLoop(); // [ADDITIONS] applies a registration or undo from the page
  sgReadingsLoop(); // applies an SG reading from the page
  volumeRebaseLoop(); // applies a beer volume rebase from a page (docs/volume-rebase.md)
  updateTaskUIIfActive();
  handle_IOTK();
  { // controla sinalização de conexão do wifi
    static bool first = true;
    if (povotoWiFiDrawTft()) {
      first = true;
    }
    else {
      if (first) {
        first = false;
        if (!isTempKeyboardActive())
          mainScreen();
      }
    }
  }

  processTouch();

  // a cada 1 segundo: atualiza temperatura e tela (não durante o teclado)
  static unsigned long lastTempUpdate = 0;
  if (!isTempKeyboardActive() && MILLISDIFF(lastTempUpdate, 1000)) {
    lastTempUpdate = millis();
    //temperature += 0.1;
    screenData();
  }

  temperatureControl();
  atmosphericPressureProcess();
  // While in transfer mode (MODE_BREWING_TRANSFERING), report fermenter temp to BrewCore every 30s
  {
    static unsigned long lastFermReport = 0;
    if (SetPointData.mode == MODE_BREWING_TRANSFERING && MILLISDIFF(lastFermReport, 30000UL)) {
      lastFermReport = millis();
      char payload[24];
      snprintf(payload, sizeof(payload), "%d,%.2f", (int)FMTData.PovotoNum, ControlData.temperature);
      sendEspNow(peerBrewCore.mac, 0, false, (uint8_t)FERMERTEMPPACKET, payload);
    }
  }
  pressureControl();
  graphHistorySampleIfDue();
  updateGraphScreenIfNeeded();
  evaluateAutoSetpoints();
  maybeSendBrewfatherLog();
  maybeSendCloudLog();
  cloudSyncProcess();
  maybePersistCountersData();

  static unsigned long lastDataLog = 0;
  if (MILLISDIFF(lastDataLog, (unsigned long)FMTData.dataLogIntervalSeconds * 1000UL)) {
    lastDataLog = millis();
    doDataLog();
  }

  if (resetDisplayRequested) {
    resetDisplayRequested = false;
    resetDisplayHardware();
  }

  povotoHealthProcess(); // Main control loop progress, never a background heartbeat.
  processPovotoAlarms(); // sensor alarms: beeps, error screen, LEDs (docs/alarms.md)

  { // buzzer do alarme: liga por 1s a cada acionamento de soundAlarm;
    // buzzerBeepRequest toca N bipes curtos (250 ms ligado, 250 ms desligado)
    static unsigned long lastAlarm = 0;
    static unsigned long beepStart = 0;
    static uint8_t beepCount = 0;
    if (buzzerBeepRequest) {
      beepCount = buzzerBeepRequest;
      buzzerBeepRequest = 0;
      beepStart = millis();
    }
    if (soundAlarm) {
      lastAlarm = millis();
      soundAlarm = false;
      digitalWrite(PINBUZZER, millis() % 1000 < 250 ? HIGH : LOW);
    }
    else if (beepCount) {
      const unsigned long phase = (millis() - beepStart) / 250UL;
      if (phase >= 2UL * beepCount) {
        beepCount = 0;
        digitalWrite(PINBUZZER, LOW);
      }
      else
        digitalWrite(PINBUZZER, phase % 2 == 0 ? HIGH : LOW);
    }
    else if (millis() > lastAlarm + 1000) {
      digitalWrite(PINBUZZER, LOW);
    }
  }

  static unsigned long buttonPressStart = 0;
  static bool resetTriggered = false;
  bool buttonPressed = !digitalRead(PINBTN);

  if (buttonPressed) {
    //digitalWrite(PINBUZZER, HIGH);
    if (buttonPressStart == 0) {
      buttonPressStart = millis();
      resetTriggered = false;
    } else if (!resetTriggered && (MILLISDIFF(buttonPressStart, 3000))) {
      resetTriggered = true;
      resetDisplayHardware();
    }
  } else {
    //digitalWrite(PINBUZZER, LOW);
    if (buttonPressStart != 0 && !resetTriggered) {
      unsigned long pressDuration = millis() - buttonPressStart;
      if (pressDuration >= 50 && pressDuration < 3000) {

        forceScreenSaver(!isScreenSaverActive());
      }
    }
    buttonPressStart = 0;
    resetTriggered = false;
  }
}


/*
Calculo de vbolume do headspace está sensível a pressão ou a temperatura. volume caiu só de subir pressão/temperatura 
o task de dump está jogando o volume lá para cima

*/

/* Pendencias da revisao de logica e memoria (itens ainda nao corrigidos):
 * 6. SideKick/src/Sidekick-log.cpp: erro HTTP permanente no Brewfather retém
 *    o mesmo payload indefinidamente, bloqueando os seguintes e enchendo a
 *    fila. Distinguir erros permanentes de falhas que justificam nova tentativa.
 * 7. SideKick/src/Sidekick-log.cpp: o envio ao Google libera o lote apos escrever
 *    o POST mesmo com resposta HTTP 429/500. Distinguir rejeicao HTTP explicita
 *    de resposta ausente e registrar o codigo real no diagnostico.
 * 
 * 
 * a atualizacao dos campos na tela (temperatura, por exemplo), está deixando sujeira quando os caracteres ocupam menos espaço que a atualização anterior.
 * nao calcular as coisas (abv, volume, etc) quando estiver em off
 * Futuramente, tratar casos de fermentações muito rapidas
 * 
 */
