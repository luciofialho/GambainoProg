#ifndef ZERO_DRIFT_H
#define ZERO_DRIFT_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

// Thermal drift of the pressure sensor zero (docs/zero-drift.md): with the fermenter open to the atmosphere
// the real gauge pressure is zero, so any change of the reading is the sensor. The test logs the INA226 current
// and the temperatures once a minute, in the PSRAM, until it is stopped or the memory is full (7 days), and
// fits the current against the ambient temperature (least squares), after the warm-up. The fit gives the
// slope of the compensation (uA/C) and the zero (point A): the mean current at the mean temperature (and Patm).
// The fermenter temperatures (control thermometer and gas) are only in the CSV. The atmospheric pressure (SideKick) decides the type of the
// sensor: vented (the reading ignores it) or sealed reference (the reading follows it 1:1); the two hypotheses are
// fitted with the pressure coefficient fixed at 0 and at 1 mbar/hPa, and the clearly smaller residual wins.

struct ZeroDriftFit {
  bool valid;           // enough samples and temperature span
  uint16_t samples;     // in the fit: after the warm-up, with the ambient temperature
  float tMin, tMax;     // C, range of the temperature in the fit
  float slope;          // mbar/C: change of the reading per degree (gain of the stored line; display only)
  float slopeMilliamp;  // mA/C
  float slopeMicroamp;  // uA/C: what is saved
  float slopeError;     // mbar/C, standard error of the slope
  float slopeErrorMicroamp; // uA/C
  float meanCurrent;    // mA: the least-squares line passes through (meanCelsius, meanCurrent)
  float meanCelsius;    // C
  float meanPatm;       // hPa, mean measured Patm of the fit samples that have it (NAN = none)
  bool sealed;          // fitted with the reading taken to meanPatm at 1 mbar/hPa (only samples with a Patm)
  float r2;
  float residual;       // mbar, standard deviation of the residuals
  float residualPerDay; // mbar/day, slope of the residuals against the time: drift that is not thermal
  float spread;         // mbar, change of the fitted reading over the range of the temperature
};

// Current against the ambient temperature AND the atmospheric pressure, over the samples of the fit that have
// a measured pressure (SideKick): information only, never saved.
struct ZeroDriftPatmFit {
  bool valid;               // 10 samples, 0.5 C and 0.5 hPa of span
  uint16_t samples;
  float pMin, pMax;         // hPa
  float slopeMicroamp;      // uA/C with the pressure in the fit
  float slope;              // mbar/C (gain of the stored line)
  float patmMicroamp;       // uA/hPa
  float patmMbar;           // mbar/hPa (1 = the reading follows the barometer as a sealed sensor would)
  float patmMbarError;      // standard error
  float residual;           // mbar, sd of the residuals (compare with the fit without the pressure)
};

// Type of sensor decided by the atmospheric pressure (docs/zero-drift.md).
enum ZeroDriftPatmVerdict : uint8_t { PATM_VERDICT_UNDECIDED, PATM_VERDICT_VENTED, PATM_VERDICT_SEALED };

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
  ZeroDriftFit byAmbient;       // the fit to save: the verdict's hypothesis, or the current setting when undecided
  ZeroDriftPatmFit withPatm;    // pressure coefficient free (information)
  ZeroDriftFit fitVented, fitSealed; // coefficient 0 and 1 mbar/hPa, both over the samples with a measured Patm
  ZeroDriftPatmVerdict patmVerdict;
  const char *patmWhy;          // HTML: why undecided (nullptr when decided)
  float patmCorrelation;        // of the ambient temperature and the Patm in the fit (NAN = none)
  float patm, patmMin, patmMax; // hPa, last sample and whole run (NAN without a measured pressure)
  float zeroDifference;         // mA: mean current minus the stored zero taken to the mean temperature (and Patm) by the test
  float zeroDifferenceMbar;
  bool zeroSaved;               // "Use test zero and slope" done for this run
};

// Criteria to offer the test slope, and the zero with it (docs/zero-drift.md); why is HTML.
bool zeroDriftSlopeUsable(const ZeroDriftResult &r, const char *&why);
bool zeroDriftZeroUsable(const ZeroDriftResult &r, const char *&why);
// Saves the test zero and slope together (point B moved by the same difference), with the Patm of the zero and
// the sealed-reference setting of the fit.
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
