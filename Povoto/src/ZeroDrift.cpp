#include <Arduino.h>
#include <math.h>
#include <esp_heap_caps.h>
#include <memory>
#include "ZeroDrift.h"
#include "PressureControl.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "GambainoCommon.h"
#include "PovotoTasks.h"
#include "TemperatureControl.h"
#include "CalibrationEvents.h"
#include "BuildId.h"
#include "datalog.h"
#include "AtmosphericPressure.h"
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

unsigned long int NTPEpoch(); // IOTK_NTP (not #included: see AtmosphericPressure.cpp)

// docs/zero-drift.md
static constexpr uint16_t DRIFT_MAX_SAMPLES = 10080;      // 7 days at one sample per minute
static constexpr uint16_t DRIFT_MIN_FIT_SAMPLES = 10;
static constexpr float DRIFT_MIN_SPAN = 0.5f;             // C of temperature span for a fit
static constexpr uint32_t DRIFT_WARMUP_SECONDS = 1800;    // first samples left out of the fit (the board warms up)
// To offer the slope (and the zero) as the compensation: conservative limits.
static constexpr float DRIFT_USE_MIN_SPAN = 2.0f;         // C
static constexpr float DRIFT_USE_MIN_R2 = 0.8f;
static constexpr float DRIFT_USE_MIN_SLOPE_ERRORS = 3.0f; // |slope| in standard errors
// 4 mbar: the 11-14/12/2026 run (20-29 C) left 1.8 (FMT1) and 3.2 mbar (FMT2), mostly common to both sensors (the
// ambient thermometer, not the sensor); the 09-10/12 night with the FMT2 zero jump left 5.4.
static constexpr float DRIFT_ZERO_MAX_RESIDUAL_MBAR = 4.0f;
// Type of sensor (vented or sealed reference) from the atmospheric pressure: a range of it, not following the
// temperature, and one hypothesis with a residual clearly below the other's.
static constexpr float DRIFT_PATM_MIN_RANGE_HPA = 2.0f;
static constexpr float DRIFT_PATM_MAX_CORRELATION = 0.7f;
static constexpr float DRIFT_PATM_MIN_RATIO = 1.15f;
// Ambient temperature and measured Patm are required: a reading older than this does not count, and an interval
// without one of them stops the test (the SideKick sends both every 10 s; the sources themselves expire at 10 min).
static constexpr unsigned long DRIFT_SOURCE_MAX_AGE_MS = 2UL * 60000UL;
static unsigned long sampleMs() { return debugging ? 5000UL : 60000UL; }

struct DriftSample {
  uint32_t seconds;  // since the start
  float current, currentMin, currentMax; // mA, mean, minimum and maximum of the readings of the interval
  float ta, tf, tg;  // C: ambient, fermenter (control) thermometer, fermenter gas (NAN when missing)
  float pa;          // hPa, atmospheric pressure measured by the SideKick (NAN: none, or the altitude default)
};

static bool running = false;
static DriftSample *samples = nullptr; // PSRAM
static uint16_t sampleCount = 0;
static unsigned long startMillis = 0, lastReading = 0, intervalIndex = 0;
static uint32_t runEpoch = 0;
static double accI = 0, accTa = 0, accTf = 0, accTg = 0, accPa = 0;
static float minI = NAN, maxI = NAN;
static uint16_t accN = 0, accA = 0, accF = 0, accG = 0, accP = 0;
static float lineP0 = NAN, lineB = NAN, lineBBar = NAN; // the pressure line when the test started
static portMUX_TYPE driftLock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool stopRequested = false;
static char statusText[120] = "Not run";
static bool zeroSaved = false; // this run's zero and slope were saved

bool zeroDriftActive() { return running; }
bool zeroDriftHasData() { return sampleCount > 0; }

static float environmentCelsius() {
  if (environmentTempAgeMs() > DRIFT_SOURCE_MAX_AGE_MS) return NAN;
  return isfinite(environmentTemp) && environmentTemp != NOTaTEMP && environmentTemp > -20.0f && environmentTemp < 60.0f ? environmentTemp : NAN;
}

// hPa, only a fresh SideKick reading (the altitude default is a constant).
static float measuredPatmHpa() {
  if (atmosphericPressureSource() != PATM_SOURCE_SIDEKICK || sidekickPatmAgeMs() > DRIFT_SOURCE_MAX_AGE_MS) return NAN;
  const float hPa = Patm * 1000.0f;
  return isValidPressurePatm(hPa) ? hPa : NAN;
}

static float gasCelsius() {
  const float t = gasTemperature();
  return isfinite(t) && t > -20.0f && t < 60.0f ? t : NAN;
}

// The control thermometer (the liquid one); with no headspace thermometer it is also the gas one.
static float fermenterCelsius() {
  const float t = ControlData.temperature;
  return isfinite(t) && t != NOTaTEMP && t > -20.0f && t < 60.0f ? t : NAN;
}

// The stored line without any compensation: the test measures the drift itself.
static float readingMbar(float current) { return 1000.0f * convertCurrentToPressureAt(current, NAN, NAN); }

// mbar per mA at the gain of the stored line (NAN when the line is not valid).
static float mbarPerMilliamp() { return pressureLineMbarPerMilliamp(); }

static bool inFit(const DriftSample &s) { return s.seconds > DRIFT_WARMUP_SECONDS && isfinite(s.ta) && s.current > 0.0f; }
static bool inFit(const DriftSample &s, bool needPatm) { return inFit(s) && (!needPatm || isfinite(s.pa)); }

// Least squares of the current (mA) against the ambient temperature (C), over the samples after the warm-up
// that have it (and a measured Patm when needPatm). sealed: each current is first taken to the mean Patm at
// 1 mbar/hPa (the gain of the stored line); the fit then needs the Patm. In the current domain the vented fit
// does not depend on the stored line; only the mbar values do.
static ZeroDriftFit fit(uint16_t count, bool sealed, bool needPatm) {
  ZeroDriftFit r = {};
  needPatm = needPatm || sealed;
  double sp = 0, np = 0;
  for (uint16_t i = 0; i < count; ++i)
    if (inFit(samples[i], needPatm) && isfinite(samples[i].pa)) { sp += samples[i].pa; np += 1; }
  const double mp = np > 0 ? sp / np : NAN;
  const float mbar = mbarPerMilliamp();
  const auto y = [&](const DriftSample &s) { return sealed ? s.current - (s.pa - mp) / mbar : (double)s.current; };
  double n = 0, sx = 0, sy = 0, sTime = 0;
  float lo = NAN, hi = NAN;
  for (uint16_t i = 0; i < count; ++i) {
    const DriftSample &s = samples[i];
    if (!inFit(s, needPatm)) continue;
    n += 1; sx += s.ta; sy += y(s); sTime += s.seconds;
    lo = isfinite(lo) ? min(lo, s.ta) : s.ta;
    hi = isfinite(hi) ? max(hi, s.ta) : s.ta;
  }
  r.samples = (uint16_t)n;
  r.tMin = lo;
  r.tMax = hi;
  r.sealed = sealed;
  r.meanPatm = float(mp);
  if (n < DRIFT_MIN_FIT_SAMPLES || !(hi - lo >= DRIFT_MIN_SPAN) || !isfinite(mbar)) return r;
  const double mx = sx / n, my = sy / n, mTime = sTime / n;
  double sxx = 0, sxy = 0, syy = 0;
  for (uint16_t i = 0; i < count; ++i) {
    if (!inFit(samples[i], needPatm)) continue;
    const double dx = samples[i].ta - mx, dy = y(samples[i]) - my;
    sxx += dx * dx; sxy += dx * dy; syy += dy * dy;
  }
  if (!(sxx > 0.0)) return r;
  const double b = sxy / sxx;
  // The residuals against the time (days).
  double stt = 0, str = 0;
  for (uint16_t i = 0; i < count; ++i) {
    const DriftSample &s = samples[i];
    if (!inFit(s, needPatm)) continue;
    const double dt = (s.seconds - mTime) / 86400.0, residual = y(s) - my - b * (s.ta - mx);
    stt += dt * dt; str += dt * residual;
  }
  const double rss = max(0.0, syy - b * sxy);
  const double sd = sqrt(rss / (n - 2.0));
  r.valid = true;
  r.slopeMilliamp = float(b);
  r.slopeMicroamp = float(b * 1000.0);
  r.slope = float(b * mbar);
  r.slopeErrorMicroamp = float(sd / sqrt(sxx) * 1000.0);
  r.slopeError = float(sd / sqrt(sxx) * mbar);
  r.meanCurrent = float(my);
  r.meanCelsius = float(mx);
  r.r2 = syy > 0.0 ? float(sxy * sxy / (sxx * syy)) : 0.0f;
  r.residual = float(sd * mbar);
  r.residualPerDay = stt > 0.0 ? float(str / stt * mbar) : NAN;
  r.spread = float(b * mbar * (hi - lo));
  return r;
}

// Two-variable least squares: current against the ambient temperature and the atmospheric pressure.
static ZeroDriftPatmFit fitWithPatm(uint16_t count) {
  ZeroDriftPatmFit r = {};
  r.pMin = r.pMax = NAN;
  double n = 0, sx = 0, sp = 0, sy = 0;
  float tLo = NAN, tHi = NAN;
  for (uint16_t i = 0; i < count; ++i) {
    const DriftSample &s = samples[i];
    if (!inFit(s) || !isfinite(s.pa)) continue;
    n += 1; sx += s.ta; sp += s.pa; sy += s.current;
    tLo = isfinite(tLo) ? min(tLo, s.ta) : s.ta;
    tHi = isfinite(tHi) ? max(tHi, s.ta) : s.ta;
    r.pMin = isfinite(r.pMin) ? min(r.pMin, s.pa) : s.pa;
    r.pMax = isfinite(r.pMax) ? max(r.pMax, s.pa) : s.pa;
  }
  r.samples = (uint16_t)n;
  const float mbar = mbarPerMilliamp();
  if (n < DRIFT_MIN_FIT_SAMPLES || !(tHi - tLo >= DRIFT_MIN_SPAN) || !(r.pMax - r.pMin >= 0.5f) || !isfinite(mbar)) return r;
  const double mx = sx / n, mp = sp / n, my = sy / n;
  double sxx = 0, spp = 0, sxp = 0, sxy = 0, spy = 0, syy = 0;
  for (uint16_t i = 0; i < count; ++i) {
    const DriftSample &s = samples[i];
    if (!inFit(s) || !isfinite(s.pa)) continue;
    const double dx = s.ta - mx, dp = s.pa - mp, dy = s.current - my;
    sxx += dx * dx; spp += dp * dp; sxp += dx * dp; sxy += dx * dy; spy += dp * dy; syy += dy * dy;
  }
  const double det = sxx * spp - sxp * sxp;
  if (!(det > 0.0) || n < 4) return r;
  const double bt = (sxy * spp - spy * sxp) / det, bp = (spy * sxx - sxy * sxp) / det;
  const double rss = max(0.0, syy - bt * sxy - bp * spy);
  const double sd = sqrt(rss / (n - 3.0));
  r.valid = true;
  r.slopeMicroamp = float(bt * 1000.0);
  r.slope = float(bt * mbar);
  r.patmMicroamp = float(bp * 1000.0);
  r.patmMbar = float(bp * mbar);
  r.patmMbarError = float(sd * sqrt(sxx / det) * mbar);
  r.residual = float(sd * mbar);
  return r;
}

// The stored zero taken to the mean temperature of the test with the TEST slope (mA/C), not the stored one:
// after saving, points A and B are both moved by the new slope, so the additive offset that the test sees at
// its mean temperature is the one left against the old point A moved by that same slope. A sealed fit also
// takes the old zero to the mean Patm (when point A has its Patm).
static float zeroDifference(const ZeroDriftFit &f) {
  const float mbar = mbarPerMilliamp();
  const float oldAtMean = FMTData.pressure0Current +
      (isfinite(FMTData.pressure0Celsius) ? f.slopeMilliamp * (f.meanCelsius - FMTData.pressure0Celsius) : 0.0f) +
      (f.sealed && isValidPressurePatm(FMTData.pressure0Patm) && isfinite(f.meanPatm) && isfinite(mbar)
           ? (f.meanPatm - FMTData.pressure0Patm) / mbar : 0.0f);
  return f.meanCurrent - oldAtMean;
}

// Correlation of the ambient temperature and the Patm over the samples of the fit that have both.
static float patmCorrelation(uint16_t count) {
  double n = 0, sx = 0, sp = 0;
  for (uint16_t i = 0; i < count; ++i)
    if (inFit(samples[i], true)) { n += 1; sx += samples[i].ta; sp += samples[i].pa; }
  if (n < 3) return NAN;
  const double mx = sx / n, mp = sp / n;
  double sxx = 0, spp = 0, sxp = 0;
  for (uint16_t i = 0; i < count; ++i) {
    if (!inFit(samples[i], true)) continue;
    const double dx = samples[i].ta - mx, dp = samples[i].pa - mp;
    sxx += dx * dx; spp += dp * dp; sxp += dx * dp;
  }
  return sxx > 0.0 && spp > 0.0 ? float(sxp / sqrt(sxx * spp)) : NAN;
}

ZeroDriftResult getZeroDriftResult() {
  ZeroDriftResult r = {};
  uint16_t count;
  portENTER_CRITICAL(&driftLock);
  count = sampleCount;
  portEXIT_CRITICAL(&driftLock);
  r.running = running;
  r.available = count > 0;
  r.samples = count;
  r.capacity = DRIFT_MAX_SAMPLES;
  r.intervalSeconds = (uint16_t)(sampleMs() / 1000UL);
  r.ambient = r.ambientMin = r.ambientMax = NAN;
  r.patm = r.patmMin = r.patmMax = NAN;
  if (!count) return r;
  for (uint16_t i = 0; i < count; ++i) {
    const DriftSample &s = samples[i];
    if (isfinite(s.ta)) {
      r.ambientMin = isfinite(r.ambientMin) ? min(r.ambientMin, s.ta) : s.ta;
      r.ambientMax = isfinite(r.ambientMax) ? max(r.ambientMax, s.ta) : s.ta;
    }
    if (isfinite(s.pa)) {
      r.patmMin = isfinite(r.patmMin) ? min(r.patmMin, s.pa) : s.pa;
      r.patmMax = isfinite(r.patmMax) ? max(r.patmMax, s.pa) : s.pa;
    }
  }
  const DriftSample &last = samples[count - 1];
  r.elapsedSeconds = last.seconds;
  r.ambient = last.ta;
  r.patm = last.pa;
  r.current = last.current;
  r.pressure = readingMbar(last.current);
  r.withPatm = fitWithPatm(count);
  // Vented (0) against sealed (1 mbar/hPa), over the same samples.
  r.fitVented = fit(count, false, true);
  r.fitSealed = fit(count, true, true);
  r.patmCorrelation = patmCorrelation(count);
  r.patmVerdict = PATM_VERDICT_UNDECIDED;
  r.patmWhy = nullptr;
  if (!r.fitVented.valid || !r.fitSealed.valid) r.patmWhy = "no fit with the atmospheric pressure";
  else if (!(r.patmMax - r.patmMin >= DRIFT_PATM_MIN_RANGE_HPA)) r.patmWhy = "atmospheric pressure range below 2 hPa";
  else if (!(fabsf(r.patmCorrelation) <= DRIFT_PATM_MAX_CORRELATION))
    r.patmWhy = "the atmospheric pressure follows the temperature (|r| above 0.7)";
  else if (r.fitVented.residual >= DRIFT_PATM_MIN_RATIO * r.fitSealed.residual) r.patmVerdict = PATM_VERDICT_SEALED;
  else if (r.fitSealed.residual >= DRIFT_PATM_MIN_RATIO * r.fitVented.residual) r.patmVerdict = PATM_VERDICT_VENTED;
  else r.patmWhy = "the residuals of the two hypotheses are within 15%";
  // The fit to save: the verdict, or the current setting when undecided.
  const bool sealed = r.patmVerdict == PATM_VERDICT_SEALED ||
                      (r.patmVerdict == PATM_VERDICT_UNDECIDED && FMTData.pressurePatmCompensation);
  r.byAmbient = sealed ? r.fitSealed : fit(count, false, false);
  r.zeroDifference = r.zeroDifferenceMbar = NAN;
  if (r.byAmbient.valid) {
    r.zeroDifference = zeroDifference(r.byAmbient);
    r.zeroDifferenceMbar = r.zeroDifference * mbarPerMilliamp();
  }
  r.zeroSaved = zeroSaved;
  return r;
}

bool zeroDriftSlopeUsable(const ZeroDriftResult &r, const char *&why) {
  const ZeroDriftFit &f = r.byAmbient;
  why = nullptr;
  if (r.running) why = "the test is running";
  else if (!f.valid) why = f.sealed ? "no fit with the atmospheric pressure (sealed reference)" : "no fit";
  else if (!(f.tMax - f.tMin >= DRIFT_USE_MIN_SPAN)) why = "temperature range below 2 &deg;C";
  else if (!(f.r2 >= DRIFT_USE_MIN_R2)) why = "R&sup2; below 0.8";
  else if (!(fabsf(f.slopeMicroamp) >= DRIFT_USE_MIN_SLOPE_ERRORS * f.slopeErrorMicroamp)) why = "slope within 3 standard errors of zero";
  else if (!isValidPressureDriftMicroamp(f.slopeMicroamp)) why = "slope out of range";
  return !why;
}

bool zeroDriftZeroUsable(const ZeroDriftResult &r, const char *&why) {
  if (!zeroDriftSlopeUsable(r, why)) return false;
  if (r.zeroSaved) why = "already saved";
  else if (!(r.byAmbient.residual <= DRIFT_ZERO_MAX_RESIDUAL_MBAR)) why = "residual sd above 4 mbar";
  return !why;
}

bool saveZeroDriftZeroAndSlope(char *reason, size_t reasonSize) {
  const char *blocked = nullptr;
  if (SetPointData.mode != MODE_OFF) blocked = "Mode must be OFF";
  else if (taskWindowType != 0 || calibrationRoutineActive() || inTheMiddleOfRelief()) blocked = "Process in progress";
  else if (FMTData.pressureSensorDisabled) blocked = "Pressure sensor disabled";
  const ZeroDriftResult r = getZeroDriftResult();
  const char *why = nullptr;
  if (!blocked && !zeroDriftZeroUsable(r, why)) blocked = why;
  const ZeroDriftFit &f = r.byAmbient;
  // An offset of the transmitter or of the shunt is additive: point B moves by the same difference and the
  // gain is kept; its temperature does not change. Point A becomes the mean current at the mean temperature.
  const float shift = r.zeroDifference;
  const float newB = FMTData.pressure1Current + shift;
  // uA/C as measured: the compensation moves the currents by it, whatever the gain of the line.
  const float newSlope = f.slopeMicroamp;
  if (!blocked && !isValidPressureDriftMicroamp(newSlope)) blocked = "slope out of range";
  if (blocked) {
    snprintf(reason, reasonSize, "%s", blocked);
    return false;
  }
  const float oldA = FMTData.pressure0Current, oldACelsius = FMTData.pressure0Celsius, oldAPatm = FMTData.pressure0Patm;
  const float oldB = FMTData.pressure1Current, oldSlope = FMTData.pressureDriftMicroamp;
  const float oldSlopeError = FMTData.pressureDriftMicroampError;
  const bool oldSealed = FMTData.pressurePatmCompensation;
  const float newSlopeError = f.slopeErrorMicroamp; // the result stays only in the PSRAM
  FMTData.pressure0Current = f.meanCurrent;
  FMTData.pressure0Celsius = f.meanCelsius;
  FMTData.pressure0Patm = isValidPressurePatm(f.meanPatm) ? f.meanPatm : NAN;
  FMTData.pressurePatmCompensation = f.sealed;
  FMTData.pressure1Current = newB;
  FMTData.pressureDriftMicroamp = newSlope;
  FMTData.pressureDriftMicroampError = isfinite(newSlopeError) ? newSlopeError : NAN;
  if (!writeFMTDataToNIV()) {
    FMTData.pressure0Current = oldA;
    FMTData.pressure0Celsius = oldACelsius;
    FMTData.pressure0Patm = oldAPatm;
    FMTData.pressurePatmCompensation = oldSealed;
    FMTData.pressure1Current = oldB;
    FMTData.pressureDriftMicroamp = oldSlope;
    FMTData.pressureDriftMicroampError = oldSlopeError;
    snprintf(reason, reasonSize, "Could not save to NVS");
    return false;
  }
  zeroSaved = true;
  const char *verdict = r.patmVerdict == PATM_VERDICT_SEALED ? "sealed" : r.patmVerdict == PATM_VERDICT_VENTED ? "vented" : "undecided";
  char details[380];
  snprintf(details, sizeof(details),
           "zero %.4f mA at %.2f C, %.2f hPa (was %.4f mA at %.2f C, %.2f hPa); slope %.2f +- %.2f uA/C = %.2f mbar/C (was %.2f uA/C); "
           "Patm compensation %s (was %s; verdict %s); shift %+.4f mA (%+.2f mbar); %u samples, %.1f to %.1f C, sd %.2f mbar",
           f.meanCurrent, f.meanCelsius, f.meanPatm, oldA, oldACelsius, oldAPatm, newSlope, FMTData.pressureDriftMicroampError,
           pressureDriftMbarPerC(), oldSlope, f.sealed ? "on" : "off", oldSealed ? "on" : "off", verdict, shift,
           r.zeroDifferenceMbar, f.samples, f.tMin, f.tMax, f.residual);
  calibrationEventAppend("zero-from-drift-test", details);
  return true;
}

String zeroDriftStatusText() {
  if (!running) return String(statusText);
  const unsigned long elapsed = (millis() - startMillis) / 1000UL;
  char text[120];
  snprintf(text, sizeof(text), "Running: %lu h %02lu min, %u samples, reading %.1f mbar", elapsed / 3600UL, (elapsed / 60UL) % 60UL,
           sampleCount, readingMbar(currentReading));
  return String(text);
}

static void showProgress(bool force) {
  static unsigned long lastShown = 0;
  const unsigned long now = millis();
  if (!force && now - lastShown < 1000UL) return;
  lastShown = now;
  char line1[48], line2[64], line3[64];
  if (running) {
    const unsigned long elapsed = (now - startMillis) / 1000UL;
    snprintf(line1, sizeof(line1), "Zero drift");
    snprintf(line2, sizeof(line2), "%lu h %02lu min", elapsed / 3600UL, (elapsed / 60UL) % 60UL);
    snprintf(line3, sizeof(line3), "%.1f mbar", readingMbar(currentReading));
  } else {
    snprintf(line1, sizeof(line1), "Zero drift: END");
    snprintf(line2, sizeof(line2), "%s", statusText);
    snprintf(line3, sizeof(line3), "Result on the Calibration page");
  }
  showCalibrationPanel(line1, line2, line3);
}

static void finish(const char *outcome) {
  running = false;
  const ZeroDriftResult r = getZeroDriftResult();
  if (r.available) {
    char details[560];
    int n = snprintf(details, sizeof(details), "%lu min, %u samples", (unsigned long)(r.elapsedSeconds / 60UL), r.samples);
    auto add = [&](const char *name, const ZeroDriftFit &f) {
      if (n > 0 && n < (int)sizeof(details) && f.valid)
        n += snprintf(details + n, sizeof(details) - n, "; %s %.1f to %.1f C: %.2f +-%.2f uA/C (%.2f mbar/C), mean %.4f mA at %.2f C, sd %.2f mbar",
                      name, f.tMin, f.tMax, f.slopeMicroamp, f.slopeErrorMicroamp, f.slope, f.meanCurrent, f.meanCelsius, f.residual);
    };
    add("ambient", r.byAmbient);
    const ZeroDriftPatmFit &p = r.withPatm;
    if (p.valid && n > 0 && n < (int)sizeof(details))
      n += snprintf(details + n, sizeof(details) - n, "; with Patm %.1f to %.1f hPa: %.2f uA/C, %.2f +-%.2f mbar/hPa, sd %.2f mbar",
                    p.pMin, p.pMax, p.slopeMicroamp, p.patmMbar, p.patmMbarError, p.residual);
    if (r.fitVented.valid && r.fitSealed.valid && n > 0 && n < (int)sizeof(details))
      n += snprintf(details + n, sizeof(details) - n, "; vented %.2f uA/C sd %.2f mbar, sealed %.2f uA/C sd %.2f mbar, r(T,Patm) %.2f: %s",
                    r.fitVented.slopeMicroamp, r.fitVented.residual, r.fitSealed.slopeMicroamp, r.fitSealed.residual,
                    r.patmCorrelation, r.patmVerdict == PATM_VERDICT_SEALED ? "sealed" :
                    r.patmVerdict == PATM_VERDICT_VENTED ? "vented" : "undecided");
    if (strcmp(outcome, "Completed") && n > 0 && n < (int)sizeof(details)) snprintf(details + n, sizeof(details) - n, " (%s)", outcome);
    calibrationEventAppend("zero-drift", details);
    snprintf(statusText, sizeof(statusText), "%s", outcome);
  } else {
    snprintf(statusText, sizeof(statusText), "%s without data", outcome);
  }
  showProgress(true);
}

void stopZeroDrift() {
  if (running) stopRequested = true;
}

bool startZeroDrift(char *reason, size_t reasonSize) {
  const char *blocked = nullptr;
  if (SetPointData.mode != MODE_OFF) blocked = "Mode must be OFF";
  else if (taskWindowType != 0 || calibrationRoutineActive() || inTheMiddleOfRelief()) blocked = "Process in progress";
  else if (FMTData.pressureSensorDisabled) blocked = "Pressure sensor disabled";
  else if (!isfinite(environmentCelsius())) blocked = "No ambient temperature";
  else if (!isfinite(measuredPatmHpa())) blocked = "No measured Patm (SideKick)";
  if (!blocked && !samples) {
    samples = static_cast<DriftSample *>(heap_caps_malloc(sizeof(DriftSample) * DRIFT_MAX_SAMPLES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!samples) blocked = "Not enough PSRAM";
  }
  if (blocked) {
    snprintf(reason, reasonSize, "%s", blocked);
    return false;
  }
  portENTER_CRITICAL(&driftLock);
  sampleCount = 0;
  runEpoch = NTPEpoch();
  portEXIT_CRITICAL(&driftLock);
  lineP0 = FMTData.pressure0Current;
  lineB = FMTData.pressure1Current;
  lineBBar = FMTData.pressure1Bar;
  zeroSaved = false;
  intervalIndex = 0;
  accI = accTa = accTf = accTg = accPa = 0;
  accN = accA = accF = accG = accP = 0;
  minI = maxI = NAN;
  lastReading = 0;
  routineValve(false); // de-energized: the fermenter stays closed from the expansion tank
  startMillis = millis();
  stopRequested = false;
  running = true;
  snprintf(statusText, sizeof(statusText), "Running");
  showProgress(true);
  return true;
}

void processZeroDrift() {
  if (!running) return;
  if (stopRequested) {
    stopRequested = false;
    finish("Stopped");
    return;
  }
  if (SetPointData.mode != MODE_OFF || taskWindowType != 0) {
    finish(SetPointData.mode != MODE_OFF ? "Stopped (mode is not OFF)" : "Stopped (a task started)");
    return;
  }
  const unsigned long now = millis();
  if (now - lastReading >= 1000UL) { // a reading of the filtered current each second goes into the mean of the interval
    lastReading = now;
    if (isfinite(currentReading) && currentReading > 0.0f) {
      accI += currentReading;
      minI = isfinite(minI) ? min(minI, currentReading) : currentReading;
      maxI = isfinite(maxI) ? max(maxI, currentReading) : currentReading;
      ++accN;
    }
    const float ta = environmentCelsius(), tf = fermenterCelsius(), tg = gasCelsius();
    if (isfinite(ta)) { accTa += ta; ++accA; }
    if (isfinite(tf)) { accTf += tf; ++accF; }
    if (isfinite(tg)) { accTg += tg; ++accG; }
    const float pa = measuredPatmHpa();
    if (isfinite(pa)) { accPa += pa; ++accP; }
  }
  const unsigned long elapsed = now - startMillis;
  if (elapsed >= (intervalIndex + 1) * sampleMs()) {
    ++intervalIndex;
    // A whole interval without a fresh ambient or Patm: the source was lost; this interval is not kept.
    if (accA == 0 || accP == 0) {
      finish(accA == 0 ? "Stopped (ambient temperature lost)" : "Stopped (Patm lost)");
      return;
    }
    if (accN > 0) {
      DriftSample s;
      s.seconds = (uint32_t)(intervalIndex * sampleMs() / 1000UL);
      s.current = float(accI / accN);
      s.currentMin = minI;
      s.currentMax = maxI;
      s.ta = accA ? float(accTa / accA) : NAN;
      s.tf = accF ? float(accTf / accF) : NAN;
      s.tg = accG ? float(accTg / accG) : NAN;
      s.pa = accP ? float(accPa / accP) : NAN;
      portENTER_CRITICAL(&driftLock);
      samples[sampleCount] = s;
      ++sampleCount;
      portEXIT_CRITICAL(&driftLock);
    }
    accI = accTa = accTf = accTg = accPa = 0;
    accN = accA = accF = accG = accP = 0;
    minI = maxI = NAN;
    if (sampleCount >= DRIFT_MAX_SAMPLES) {
      finish("Completed");
      return;
    }
  }
  showProgress(false);
}

// Chunked CSV: the 10 080 samples of a full run do not fit in a String.
struct DriftCsvCursor {
  uint16_t count = 0, next = 0;
  bool headerSent = false;
  char line[220];
  size_t used = 0, position = 0;
};

void handleZeroDriftCSV(AsyncWebServerRequest *request) {
  auto cursor = std::make_shared<DriftCsvCursor>();
  uint32_t epoch;
  portENTER_CRITICAL(&driftLock);
  cursor->count = sampleCount;
  epoch = runEpoch;
  portEXIT_CRITICAL(&driftLock);
  const float p0 = lineP0, pb = lineB, pbBar = lineBBar;
  const bool active = running;
  AsyncWebServerResponse *response = request->beginChunkedResponse(
      "text/csv; charset=utf-8",
      [cursor, epoch, p0, pb, pbBar](uint8_t *buffer, size_t maxLen, size_t) -> size_t {
        size_t written = 0;
        while (written < maxLen) {
          if (cursor->position == cursor->used) {
            cursor->position = 0;
            cursor->used = 0;
            if (!cursor->headerSent) {
              cursor->used = snprintf(cursor->line, sizeof(cursor->line),
                                      "date_time;t_s;T_amb_C;T_ferm_C;T_gas_C;Patm_hPa;I_mA;I_min_mA;I_max_mA;P_bar;p0_mA;pB_mA;pB_bar;build\n");
              cursor->headerSent = true;
            } else if (cursor->next < cursor->count) {
              const DriftSample &s = samples[cursor->next++];
              char when[24] = "";
              if (epoch >= 1600000000UL) formatLocalEpochISO(epoch + s.seconds, when, sizeof(when));
              char ta[12] = "", tf[12] = "", tg[12] = "", pa[12] = "";
              if (isfinite(s.ta)) snprintf(ta, sizeof(ta), "%.2f", s.ta);
              if (isfinite(s.tf)) snprintf(tf, sizeof(tf), "%.2f", s.tf);
              if (isfinite(s.tg)) snprintf(tg, sizeof(tg), "%.2f", s.tg);
              if (isfinite(s.pa)) snprintf(pa, sizeof(pa), "%.2f", s.pa);
              cursor->used = snprintf(cursor->line, sizeof(cursor->line), "%s;%lu;%s;%s;%s;%s;%.4f;%.4f;%.4f;%.6f;%.4f;%.4f;%.4f;%s\n", when,
                                      (unsigned long)s.seconds, ta, tf, tg, pa, s.current, s.currentMin, s.currentMax,
                                      pb - p0 > 0.000001f ? (s.current - p0) / (pb - p0) * pbBar : 0.0f, p0, pb, pbBar, BUILD_ID);
              for (size_t i = 0; i < cursor->used; ++i)
                if (cursor->line[i] == '.') cursor->line[i] = ','; // decimal comma, as the other calibration files
            } else {
              break;
            }
          }
          const size_t chunk = min(maxLen - written, cursor->used - cursor->position);
          memcpy(buffer + written, cursor->line + cursor->position, chunk);
          cursor->position += chunk;
          written += chunk;
        }
        return written;
      });
  response->addHeader("Content-Disposition", "attachment; filename=\"" + calibrationFileName("ZeroDrift", epoch, active) + "\"");
  request->send(response);
}
