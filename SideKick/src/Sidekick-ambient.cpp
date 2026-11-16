#include <Arduino.h>
#include <Wire.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <IOTK_Dallas.h>
#include <IOTK_DallasMgr.h>
#include <math.h>
#include "GambainoCommon.h"
#include "GambainoBMP581.h"
#include "Sidekick-ambient.h"

// BMP581 on I2C (SDA 32, SCL 33); the Dallas bus on a free GPIO.
#define AMBIENT_I2C_SDA 32
#define AMBIENT_I2C_SCL 33
#define AMBIENT_DALLAS_PIN 17

// Every AMBIENT_SEND_MS both packets go out together: 'A' with the mean of the
// barometer samples since the last packet, 'V' with one Dallas reading whose
// conversion was requested DALLAS_CONVERSION_LEAD_MS before (12 bits: 750 ms).
static constexpr unsigned long AMBIENT_SEND_MS = 10000UL;
static constexpr unsigned long BAROMETER_SAMPLE_MS = 1000UL;
static constexpr unsigned long DALLAS_CONVERSION_LEAD_MS = 2000UL;
static constexpr unsigned long DALLAS_RESCAN_MS = 60000UL;   // hot-plugged sensor
static constexpr float PRESSURE_MIN_HPA = 700.0f;
static constexpr float PRESSURE_MAX_HPA = 1100.0f;
static const uint8_t BROADCAST_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static GambainoBMP581 barometer(Wire);
static bool barometerPresent = false;
static double pressureSum = 0.0;
static uint16_t pressureCount = 0;
static float lastPressureHPa = NAN;
static float lastBarometerTempC = NAN;
static unsigned long barometerErrors = 0;
static unsigned long nextSendMillis = 0;

static OneWire ambientOneWire(AMBIENT_DALLAS_PIN);
static DallasTemperature dallas(&ambientOneWire);
static bool dallasPresent = false;
static DeviceAddress dallasAddress;
static float lastDallasC = NAN;
static unsigned long lastDallasValidMillis = 0;
static bool dallasConversionRequested = false;

// Genuine or clone (IOTK_Dallas identifyDallas, read-only, ~10 ms), as the Povoto's
// Identify button. Repeated while the scratchpad does not decide, up to a few times.
static constexpr uint8_t DALLAS_IDENTIFY_TRIES = 5;
static portMUX_TYPE dallasIdentifyMux = portMUX_INITIALIZER_UNLOCKED;
static char dallasIdentifyText[640] = "";
static uint8_t dallasIdentifyTries = 0;
static bool dallasIdentified = false;

static bool validDallas(float t) {
  return isfinite(t) && t != DEVICE_DISCONNECTED_C && t != 85.0f && t > -40.0f && t < 70.0f;
}

static void identifyAmbientDallas() {
  const String text = identifyDallas(&ambientOneWire, dallasAddress);
  ++dallasIdentifyTries;
  dallasIdentified = text.indexOf("Rating: ") >= 0 && text.indexOf("Rating: Unknown") < 0;
  Serial.printf("[AMBIENT] Dallas identify:\n%s\n", text.c_str());
  portENTER_CRITICAL(&dallasIdentifyMux);
  strlcpy(dallasIdentifyText, text.c_str(), sizeof(dallasIdentifyText));
  portEXIT_CRITICAL(&dallasIdentifyMux);
}

static void scanAmbientDallas() {
  dallas.begin();
  dallasPresent = dallas.getAddress(dallasAddress, 0);
  dallasIdentified = false;
  dallasIdentifyTries = 0;
  dallasConversionRequested = false; // the send cycle requests it
  if (dallasPresent) {
    dallas.setResolution(dallasAddress, 12);
    dallas.setWaitForConversion(false);
  }
  Serial.printf("[AMBIENT] Dallas thermometer %s\n", dallasPresent ? "found" : "not found");
  dallasMgrRequestRescan(); // a hot-plugged sensor joins the trim watch
}

void ambientSensorsBegin() {
  Wire.begin(AMBIENT_I2C_SDA, AMBIENT_I2C_SCL);
  barometerPresent = barometer.begin();
  Serial.printf("[AMBIENT] BMP581 %s", barometerPresent ? "found" : "not found");
  if (barometerPresent) Serial.printf(" at 0x%02X", barometer.address());
  Serial.println();
  scanAmbientDallas();
  // Trim watch and the /dallas page (IOTK_DallasMgr): warnings only here (Serial, /getstatus).
  dallasMgrAddBus(&ambientOneWire, "Ambient");
  dallasMgrBegin();
  nextSendMillis = millis() + AMBIENT_SEND_MS;
}

static void sampleBarometer(unsigned long now) {
  static unsigned long lastSample = 0;
  if (!barometerPresent || now - lastSample < BAROMETER_SAMPLE_MS) return;
  lastSample = now;
  float pressure = NAN, temperature = NAN;
  if (barometer.read(pressure, temperature) &&
      pressure >= PRESSURE_MIN_HPA && pressure <= PRESSURE_MAX_HPA) {
    pressureSum += pressure;
    ++pressureCount;
    lastPressureHPa = pressure;
    lastBarometerTempC = temperature;
  } else {
    ++barometerErrors;
  }
}

static void sendPressure() {
  if (pressureCount == 0) return; // no valid sample: the Povotos let it expire
  char payload[16];
  snprintf(payload, sizeof(payload), "%.2f", pressureSum / pressureCount);
  pressureSum = 0.0;
  pressureCount = 0;
  sendEspNow(BROADCAST_MAC, 0, false, (uint8_t)ATMPRESSUREPACKET, payload);
}

static void sendDallas(unsigned long now) {
  if (!dallasPresent || !dallasConversionRequested) return;
  dallasConversionRequested = false;
  float t = dallas.getTempC(dallasAddress);
  // Before the next conversion: the scratchpad still holds this reading.
  if (!dallasIdentified && dallasIdentifyTries < DALLAS_IDENTIFY_TRIES) identifyAmbientDallas();
  // Trim checking or in fault (or the reading before a compensation): not sent. Offset added.
  if (!dallasMgrCorrect(dallasAddress, t)) return;
  if (!validDallas(t)) return; // nothing sent: the Povotos expire the last one after 10 min
  lastDallasC = t;
  lastDallasValidMillis = now;
  char payload[16];
  snprintf(payload, sizeof(payload), "%.2f", t);
  sendEspNow(BROADCAST_MAC, 0, false, (uint8_t)ENVTEMPPACKET, payload);
}

void ambientSensorsProcess() {
  static unsigned long lastRescan = 0;
  const unsigned long now = millis();
  sampleBarometer(now);
  dallasMgrProcess();
  if (!dallasPresent && now - lastRescan >= DALLAS_RESCAN_MS) {
    lastRescan = now;
    scanAmbientDallas();
  }
  if (dallasPresent && !dallasConversionRequested &&
      (long)(now - (nextSendMillis - DALLAS_CONVERSION_LEAD_MS)) >= 0) {
    dallas.requestTemperatures();
    dallasConversionRequested = true;
  }
  if ((long)(now - nextSendMillis) < 0) return;
  nextSendMillis += AMBIENT_SEND_MS;
  if ((long)(now - nextSendMillis) >= 0) nextSendMillis = now + AMBIENT_SEND_MS; // loop stalled
  sendPressure();
  sendDallas(now);
}

void appendAmbientSensorsStatus(char *st, size_t size) {
  char line[160];
  if (barometerPresent)
    snprintf(line, sizeof(line), "<br>Barometer BMP581 (0x%02X): %.2f hPa, %.2f C; read errors %lu<br>",
             barometer.address(), lastPressureHPa, lastBarometerTempC, barometerErrors);
  else
    snprintf(line, sizeof(line), "<br>Barometer BMP581: not found (SDA %d, SCL %d)<br>",
             AMBIENT_I2C_SDA, AMBIENT_I2C_SCL);
  strlcat(st, line, size);
  if (dallasPresent)
    snprintf(line, sizeof(line), "Environment thermometer (Dallas, GPIO %d): %.2f C, %lu s ago<br>",
             AMBIENT_DALLAS_PIN, lastDallasC,
             lastDallasValidMillis ? (millis() - lastDallasValidMillis) / 1000UL : 0UL);
  else
    snprintf(line, sizeof(line), "Environment thermometer (Dallas, GPIO %d): not found<br>", AMBIENT_DALLAS_PIN);
  strlcat(st, line, size);
  if (!dallasPresent) return;
  if (dallasMgrProblemCount()) { // calibration (trim) changed
    char problems[300];
    dallasMgrProblems(problems, sizeof(problems));
    strlcat(st, "&nbsp;&nbsp;<b>", size);
    strlcat(st, problems, size);
    strlcat(st, "</b>", size);
  }
  strlcat(st, "&nbsp;&nbsp;<a href='/dallas'>Dallas sensors</a><br>", size);
  char text[sizeof(dallasIdentifyText)];
  portENTER_CRITICAL(&dallasIdentifyMux);
  strlcpy(text, dallasIdentifyText, sizeof(text));
  portEXIT_CRITICAL(&dallasIdentifyMux);
  if (!text[0]) {
    strlcat(st, "&nbsp;&nbsp;Identify: pending<br>", size);
    return;
  }
  char *rest = nullptr;
  for (char *row = strtok_r(text, "\n", &rest); row; row = strtok_r(nullptr, "\n", &rest)) {
    strlcat(st, "&nbsp;&nbsp;", size);
    strlcat(st, row, size);
    strlcat(st, "<br>", size);
  }
}
