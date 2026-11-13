#include "PovotoWifi.h"

#include <ESPAsyncWebServer.h>
#include <WiFi.h>
#include <qrcode.h>

#include "IOTK_ESPAsyncServer.h"
#include "IOTK_WifiConfig.h"
#include <Preferences.h>
#include "PovotoFilesystem.h"
#include "GambainoCommon.h"
#include "PovotoCommon.h"
#include "PovotoData.h"
#include "displayUtils.h"
#include "PovotoAlarms.h"

// Connection, setup AP and the /wifi page come from IOTK_WifiConfig; this file only
// renders its state on the TFT and the LED.

void statusLedWrite(uint8_t red, uint8_t green, uint8_t blue) {
  const int level = constrain(UserConfigurationData.ledBrightness, 1, 10);
  const auto scaled = [level](uint8_t value) { return (uint8_t)((value * level + 5) / 10); };
  neopixelWrite(PINLED, scaled(red), scaled(green), scaled(blue));
}

namespace {
constexpr char SETUP_AP_NAME[] = "Povoto";   // "Povoto-XXXX"
constexpr char SETUP_AP_PASSWORD[] = "povoto123";
constexpr unsigned long INFO_REFRESH_MS = 200UL;
constexpr unsigned long QR_TOUCH_GUARD_MS = 1000UL;

IotkWifiInfo info;
// Full-screen QR only for an AP opened on request (double tap, /wifi/reconfigure);
// a fallback AP shows only in the status indicator. A touch closes the QR, the AP stays.
bool qrDismissed = false;
bool qrDrawn = false;
unsigned long qrShownAt = 0;
bool qrTouchHeld = false;
unsigned long lastStatusTapAt = 0;
bool statusTouchHeld = false;

void refreshInfo() {
  const bool wasForced = info.apForced;
  iotkWifiGetInfo(info);
  if (info.apForced && !wasForced) qrDismissed = false;
}

bool qrScreenActive() {
  return info.apForced && !qrDismissed;
}

void updateWiFiStatusLed() {
  static uint32_t previousColor = 0xFFFFFFFFUL;
  // An active alarm owns the LED (PovotoAlarms.cpp).
  if (activePovotoAlarm() != ALARM_NONE) {
    previousColor = 0xFFFFFFFFUL; // rewrite the Wi-Fi color when it ends
    return;
  }
  const bool pulseOn = (millis() % 1000UL) < 200UL;
  uint8_t red = 0;
  uint8_t green = 0;
  uint8_t blue = 0;

  if (pulseOn && info.station == IotkWifiStation::Unconfigured) {
    red = 255;                             // No Wi-Fi configured: yellow.
    green = 180;
  }
  else if (pulseOn && info.station == IotkWifiStation::Connected) {
    green = 255;                           // Connected: green.
  }
  else if (pulseOn) {
    red = 255;                             // Disconnected or router silent: red.
  }

  // The brightness is part of the key: changing it rewrites the LED.
  const uint32_t color = (uint32_t(red) << 16) | (uint32_t(green) << 8) | blue |
                         (uint32_t(UserConfigurationData.ledBrightness) << 24);
  if (color == previousColor) return;
  previousColor = color;
  statusLedWrite(red, green, blue);
}

// Status indicator text; empty when connected (signal bars instead).
void statusText(char *text, size_t size) {
  if (size) text[0] = '\0';
  if (info.station == IotkWifiStation::Connected) return;
  if (info.apActive) snprintf(text, size, "WiFi setup");
  else if (info.station == IotkWifiStation::Unconfigured) snprintf(text, size, "No WiFi configured");
  else if (info.station == IotkWifiStation::RouterSilent) snprintf(text, size, "Router not answering");
  else snprintf(text, size, "Connecting to %.16s", info.ssid);
}

void drawQrCode(const char *text, int centerX, int topY) {
  QRCode qr;
  uint8_t data[qrcode_getBufferSize(5)];
  qrcode_initText(&qr, data, 5, ECC_LOW, text);
  const int scale = 4;
  const int qrSize = qr.size * scale;
  const int left = centerX - qrSize / 2;
  tft.fillRect(left - 8, topY - 8, qrSize + 16, qrSize + 16, TFT_WHITE);
  for (uint8_t y = 0; y < qr.size; ++y) {
    for (uint8_t x = 0; x < qr.size; ++x) {
      tft.fillRect(left + x * scale, topY + y * scale, scale, scale,
                   qrcode_getModule(&qr, x, y) ? TFT_BLACK : TFT_WHITE);
    }
  }
}
}

void povotoWiFiInit() {
  IotkWifiConfig config;
  config.apName = SETUP_AP_NAME;
  config.apPassword = SETUP_AP_PASSWORD;
  config.uiPath = "/dashboard/";
  config.homePath = "/menu";
  config.setupServer = false;   // Povoto.cpp sets up the server; routes in povotoWiFiRegisterRoutes()
  config.onStationUp = updateDebugModeFromWiFi;
  config.legacyNamespace = "pvt_wifi";
  config.legacyPasswordKey = "password";
  iotkWifiBegin(config);
  { // The legacy network is erased once iotk_wifi holds a network: the NVS has no room to
    // keep both (docs/NVS-storage.md). An older firmware flashed back needs Wi-Fi set up again.
    Preferences current;
    const bool copied = current.begin("iotk_wifi", true) && current.isKey("ssid");
    current.end();
    if (copied) eraseLegacyNvs("pvt_wifi", NULL);
  }
  refreshInfo();
}

void povotoWiFiProcess() {
  iotkWifiProcess();
  static unsigned long lastRefresh = 0;
  if (millis() - lastRefresh >= INFO_REFRESH_MS) {
    lastRefresh = millis();
    refreshInfo();
  }
  updateWiFiStatusLed();
}

void povotoWiFiReconnect() {
  iotkWifiReconnect();
}

void povotoWiFiStartConfiguration() {
  qrDismissed = false;
  iotkWifiStartAP();
}

bool povotoWiFiConfigurationActive() {
  return qrScreenActive();
}

bool povotoWiFiDrawTft() {
  if (!qrScreenActive()) {
    qrDrawn = false;
    return false;
  }
  if (qrDrawn) return true;

  const int width = tft.width();
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  char line[64];
  tft.drawString("Configure WiFi network", width / 2, 18, 4);
  tft.drawString("Scan to join the setup network", width / 2, 43, 2);
  drawQrCode(info.apJoinText, width / 2, 58);
  tft.drawString(info.apSsid, width / 2, 205, 2);
  snprintf(line, sizeof(line), "Open %s if the page does not open", info.apIp.toString().c_str());
  tft.drawString(line, width / 2, 230, 2);
  tft.drawString("The network login page should open automatically", width / 2, 258, 2);
  tft.drawString("Touch to return", width / 2, 290, 2);
  qrDrawn = true;
  qrShownAt = millis();
  return true;
}

bool povotoWiFiHandleTouch(uint16_t x, uint16_t y) {
  (void)x;
  (void)y;
  if (!qrScreenActive()) return false;
  // the finger of the double tap that opened the AP does not close the QR
  if (!statusTouchHeld && qrDrawn && millis() - qrShownAt >= QR_TOUCH_GUARD_MS) qrTouchHeld = true;
  return true;
}

bool povotoWiFiHandleStatusTouch(uint16_t x, uint16_t y) {
  if (x < tft.width() - 180 || y < tft.height() - 40) return false;
  if (statusTouchHeld) return true;
  statusTouchHeld = true;
  const unsigned long now = millis();
  const bool doubleTap = lastStatusTapAt != 0 && now - lastStatusTapAt >= 80 && now - lastStatusTapAt <= 500;
  lastStatusTapAt = now;
  if (!doubleTap) return true;

  lastStatusTapAt = 0;
  if (info.station == IotkWifiStation::Connected && !info.apActive) {
    showConfigQRCode();
  } else {
    povotoWiFiStartConfiguration();
  }
  return true;
}

void povotoWiFiNotifyTouchReleased() {
  statusTouchHeld = false;
  // closed on release, so the rest of the touch does not reach the main screen
  if (qrTouchHeld) {
    qrTouchHeld = false;
    qrDismissed = true;
  }
}

void povotoWiFiDrawStatusIndicator() {
  static bool previousBars = false;
  const int width = tft.width();
  const int height = tft.height();
  const int statusLeft = width - 180;
  const int statusTop = height - 32;
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);

  char status[32];
  statusText(status, sizeof(status));
  if (status[0]) {
    tft.fillRect(statusLeft, statusTop, width - statusLeft, height - statusTop, TFT_BLACK);
    tft.drawString(status, width - 5, statusTop + 9, 2);
    previousBars = false;
    return;
  }

  if (!previousBars &&
      !restoreMainBackgroundRect(statusLeft, statusTop, width - statusLeft, height - statusTop)) {
    tft.fillRect(statusLeft, statusTop, width - statusLeft, height - statusTop, TFT_BLACK);
  }

  const int right = width - 8;
  const int bottom = height - 6;
  for (int i = 0; i < 4; ++i) {
    const int barHeight = 3 + i * 3;
    const uint16_t color = i < info.bars ? TFT_GREEN : TFT_DARKGREY;
    tft.fillRect(right - (3 - i) * 5, bottom - barHeight, 3, barHeight, color);
  }
  previousBars = true;
}

int povotoWiFiStatusIndicator(char *text, size_t size) {
  statusText(text, size);
  return text[0] ? 0 : info.bars;
}

void povotoWiFiRegisterRoutes() {
  // "/wifi" also matches "/wifi/..." in AsyncWebServer: register the subpaths first.
  server.on("/wifi/reconfigure", HTTP_GET, [](AsyncWebServerRequest *request) {
    povotoWiFiStartConfiguration(); // the AP is started by iotkWifiProcess()
    request->redirect("/wifi");
  });
  iotkWifiRegisterRoutes();
  server.onNotFound([](AsyncWebServerRequest *request) {
    if (iotkWifiRequestViaAP(request)) request->redirect(String("http://") + WiFi.softAPIP().toString() + "/wifi");
    else request->send(404, "text/plain", "Not found");
  });
}
