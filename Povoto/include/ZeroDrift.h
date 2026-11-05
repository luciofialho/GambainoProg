#ifndef ZERO_DRIFT_H
#define ZERO_DRIFT_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

// Thermal drift of the pressure sensor zero (docs/zero-drift.md): with the fermenter open to the atmosphere
// the real gauge pressure is zero, so any change of the reading is the sensor. The test logs the INA226 current
// and the temperatures once a minute, in the PSRAM, until it is stopped or the memory is full (7 days), and
// fits the current against the ambient temperature (least squares), after the warm-up. The fit gives the
// slope of the compensation and the zero (point A): the mean current at the mean temperature. The fermenter
// gas temperature is only in the CSV.

struct ZeroDriftFit {
  bool valid;           // enough samples and temperature span
  uint16_t samples;     // in the fit: after the warm-up, with the ambient temperature
  float tMin, tMax;     // C, range of the temperature in the fit
  float slope;          // mbar/C: change of the reading per degree (gain of the stored line)
  float slopeMilliamp;  // mA/C
  float slopeError;     // mbar/C, standard error of the slope
  float meanCurrent;    // mA: the least-squares line passes through (meanCelsius, meanCurrent)
  float meanCelsius;    // C
  float r2;
  float residual;       // mbar, standard deviation of the residuals
  float residualPerDay; // mbar/day, slope of the residuals against the time: drift that is not thermal
  float spread;         // mbar, change of the fitted reading over the range of the temperature
};

struct ZeroDriftResult {
  bool running;
  bool available;               // at least one sample
  uint16_t samples;
  uint16_t capacity;
  uint32_t elapsedSeconds;      // of the last sample
  uint16_t intervalSeconds;
  float ambient;                // C, of the last sample (NAN when missing)
  float current, pressure;      // mA and mbar (not clipped), of the last sample
  float ambientMin, ambientMax; // C, whole run
  float chip, chipMin, chipMax; // C, ESP32 chip: last sample and whole run (diagnostic only)
  ZeroDriftFit byAmbient;
  float zeroDifference;         // mA: mean current minus the stored zero taken to the mean temperature by the test slope
  float zeroDifferenceMbar;
  bool zeroSaved;               // "Use test zero and slope" done for this run
};

// Criteria to offer the test slope, and the zero with it (docs/zero-drift.md); why is HTML.
bool zeroDriftSlopeUsable(const ZeroDriftResult &r, const char *&why);
bool zeroDriftZeroUsable(const ZeroDriftResult &r, const char *&why);
// Saves the test zero and slope together (point B moved by the same difference).
bool saveZeroDriftZeroAndSlope(char *reason, size_t reasonSize);
bool startZeroDrift(char *reason, size_t reasonSize);
void stopZeroDrift();
bool zeroDriftActive();
void processZeroDrift(); // pressureControl(), main loop
String zeroDriftStatusText();
ZeroDriftResult getZeroDriftResult();
bool zeroDriftHasData();
void handleZeroDriftCSV(AsyncWebServerRequest *request); // /calibration/zerodrift.csv

#endif
