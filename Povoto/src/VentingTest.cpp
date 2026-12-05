#include <Arduino.h>
#include <math.h>
#include <algorithm>
#include <memory>
#include "VentingTest.h"
#include "PressureWait.h"
#include "PressureControl.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "GambainoCommon.h"
#include "PovotoTasks.h"
#include "PovotoFilesystem.h"
#include "AtmosphericPressure.h"
#include "CalibrationEvents.h"
#include "BuildId.h"
#include "datalog.h"
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

unsigned long int NTPEpoch(); // IOTK_NTP (not #included: see AtmosphericPressure.cpp)

// docs/venting-test.md
// Two stages, each from ~2.0 bar (start above the highest fermentation pressure + ~3%): the levels of the first
// stage, then the operator pressurizes again and the second stage runs its levels. Gauge bar. The wide spacing
// leaves room for the phi openings and the 9 openings of a level before the next level; the last level (0.2 bar,
// for fermentations at 0.3 bar) is in the first stage.
static const float VT_STAGE1_LEVELS[] = {1.1f, 0.5f, 0.2f};
static const float VT_STAGE2_LEVELS[] = {1.5f, 0.8f};
static constexpr uint8_t VT_STAGE1_COUNT = sizeof(VT_STAGE1_LEVELS) / sizeof(VT_STAGE1_LEVELS[0]);
static constexpr uint8_t VT_STAGE2_COUNT = sizeof(VT_STAGE2_LEVELS) / sizeof(VT_STAGE2_LEVELS[0]);
static constexpr uint8_t VT_STAGE_MAX_LEVELS = VT_STAGE1_COUNT + 1; // start + the levels of a stage
// phi openings (docs/venting-test.md, section 8): at the start of a level, before its other openings, each after
// VT_PHI_SETTLE of settling, all of VT_PHI_SECONDS (the drop of a fermentation vent of 6%). Per level: the start,
// then the table above. The start of stage 2 has none (stage 1 has them at that pressure), except in a "stage 2
// only" test; none at or below VT_EXTRA_MIN_LEVEL (P1 below the 0.35 bar of the fit).
static const uint8_t VT_STAGE1_PHI[] = {3, 3, 2, 0};
static const uint8_t VT_STAGE2_PHI[] = {0, 2, 2};
static constexpr uint8_t VT_STAGE2_ONLY_START_PHI = 3;
static constexpr float VT_PHI_SECONDS = 8.0f;
static unsigned long vtPhiSettleMs() { return debugging ? 20000UL : 420000UL; } // 7 min after closing (or from the start)
// Alternating durations at one level. The first one (0.5 s) conditions the level: it follows the step (or the
// start of the stage) and is left out of the fits (the gas is still recovering from the long step: in the tests of
// 03/12 the release after it read ~150 ms slow and raised phi). The 2 s after it and the last 2 s give the drift.
// The extra ones (3, 6 and 5 s) feed the fit of the post-relief exponent: only at levels above VT_EXTRA_MIN_LEVEL,
// and only when the settled pressure is predicted to stay VT_EXTRA_MARGIN above the next level of the stage after
// them and the remaining ones.
static const float VT_DURATIONS[] = {0.5f, 2.0f, 8.0f, 3.0f, 1.0f, 6.0f, 4.0f, 5.0f, 2.0f};
static const bool VT_EXTRA[] = {false, false, false, true, false, true, false, true, false};
static constexpr uint8_t VT_DURATION_COUNT = sizeof(VT_DURATIONS) / sizeof(VT_DURATIONS[0]);
static constexpr float VT_EXTRA_MIN_LEVEL = 0.35f;
static constexpr float VT_EXTRA_MARGIN = 0.05f;
// Stage 1: 8 phi + 3 levels of 9 + 1 of 6 + 3 steps (44); stage 2: 4 phi + 3 levels of 9 + 2 steps (33).
static constexpr uint8_t VT_MAX_RELEASES = 80;
static constexpr uint8_t VT_MAX_LEVELS = VT_STAGE1_COUNT + VT_STAGE2_COUNT + 2;
static constexpr float VT_STAGE2_MIN_START = 0.95f; // the 0.8 level must be 0.15 bar below it
// After the operator pressurizes again: a settling of 15 min, then the usual slope criterion.
static unsigned long vtRefillSettleMs() { return debugging ? 10000UL : 900000UL; }
static unsigned long vtRefillTimeoutMs() { return debugging ? 120000UL : 7200000UL; }
static constexpr float VT_END_PRESSURE = 0.1f;            // below it the test ends
// Reduced chi-square: noise floor of a settled reading and timing noise.
static constexpr float VT_NOISE_FLOOR_BAR = 0.00005f;
static constexpr float VT_TIMING_NOISE_S = 0.002f;
// Settling error of each settled reading (the slow errors the noise of the 10 s mean does not see), in the
// chi-square only. PROVISIONAL: 0.3 mbar took the chi-square of the Aimbere test of 26/10/2026 (68.25 L, no zero
// compensation) from 4.77 to 0.89 (0.2 -> 1.60, 0.4 -> 0.55), so part of it is zero drift. To be fixed by the
// rms of the residuals of two or three new tests with the compensation on (docs/venting-test.md, section 2).
static constexpr float VT_SETTLE_BAR = 0.0003f;
// Standard error of a zero drift slope with none saved (typed, or saved before it was kept): this fraction of it.
static constexpr float VT_ZERO_SLOPE_ERROR_FRACTION = 0.1f;
static constexpr uint8_t VT_ZERO_SE_NONE = 0, VT_ZERO_SE_STORED = 1, VT_ZERO_SE_FRACTION = 2;
static constexpr float VT_MIN_START_PRESSURE = 0.8f;
static constexpr float VT_LEVEL_MARGIN = 0.15f;     // a level must be this far below the start
// The maximum of a step: with a flow restriction at the valve outlet (docs/vent.md) a step of 0.4 bar in 130 L takes 100-175 s.
static constexpr float VT_STEP_MIN_SECONDS = 3.0f, VT_STEP_MAX_SECONDS = 240.0f;
// Polytropic exponent used to plan the first step of a test (1.2-1.3 measured in the steps of 20-21/10/2026).
static constexpr float VT_STEP_EXPONENT = 1.22f;
// A wait ends when the slope of the pressure, a least-squares line over the last VT_SLOPE_WINDOW_MS, falls below the
// limit. (Before, the difference of two single readings < 0.3 mbar in 30 s: with ~0.2 mbar of noise it stopped the waits
// while the pressure was still rising 1-2 mbar/min.) Around the releases of 1 s or less (the one that just ended or
// the next one) the limit is half: a settled-pressure error of ~1 mbar is 10% of the drop of a 0.5 s release.
static constexpr float VT_STABLE_SLOPE_MBAR_MIN = 0.6f;         // the same as 0.3 mbar in 30 s
static constexpr float VT_STABLE_SLOPE_STRICT_MBAR_MIN = 0.3f;
static constexpr float VT_SHORT_RELEASE_SECONDS = 1.0f;
static constexpr unsigned long VT_SLOPE_WINDOW_MS = 40000UL;
static constexpr unsigned long VT_AVERAGE_MS = 10000UL;
// P_close: the first acquisition VENT_CLOSE_READING_MS after closing, as in a fermentation vent.
static bool refillWait = false; // the P1 wait of the second stage (settling after the operator pressurized)
static unsigned long vtWaitMinMs() { return refillWait ? vtRefillSettleMs() : debugging ? 5000UL : 45000UL; }
static unsigned long vtWaitMaxMs() { return (refillWait ? vtRefillSettleMs() : 0UL) + (debugging ? 10000UL : 300000UL); }
static constexpr uint8_t VT_KIND_LEVEL = 0, VT_KIND_STEP = 1, VT_KIND_PHI = 2;
// Bit of VentReleaseRaw::kind (the record size stays): the wait ended at the maximum, not stable.
static constexpr uint8_t VT_KIND_UNSETTLED = 0x80;
// Long wait (the wait before a phi opening, docs/venting-test.md, section 8; every wait in the "long waits" tests
// of 04/12/2026, section 6): it goes on to 7 min after closing. The P2 of the stop criterion is taken as usual; the
// means at the checkpoints, the slope and the temperatures at the end go to the release and to the CSV. The next
// P1 is the reading at the end of the long wait.
static constexpr uint8_t VT_LONG_CHECKS = 3;
static unsigned long vtLongCheckMs(uint8_t i) {
  static const unsigned long real[VT_LONG_CHECKS] = {180000UL, 300000UL, 420000UL}; // 3, 5, 7 min after closing
  static const unsigned long debug[VT_LONG_CHECKS] = {12000UL, 16000UL, 20000UL};
  return debugging ? debug[i] : real[i];
}
static unsigned long vtLongSlopeMs() { return debugging ? 8000UL : 120000UL; }
// Bits of VentTestRecord::flags.
static constexpr uint8_t VT_FLAG_LONG_WAITS = 0x01;  // every wait long (the research option of 04/12/2026, removed)
static constexpr uint8_t VT_FLAG_STAGE2_ONLY = 0x02; // started at the second stage (the first one ran in another test)
static constexpr uint8_t VT_FLAG_PHI_OPENINGS = 0x04; // phi from the phi openings, phi = a + b P_close (since 05/12/2026)

static const char *const LABELS[VENTING_LABEL_COUNT] = {
  "as-is", "muffler-cleaned", "valve-cleaned", "new-valve", "after-cleaning-cycle"};

const char *ventingTestLabelName(uint8_t label) {
  return label < VENTING_LABEL_COUNT ? LABELS[label] : "?";
}

// ----- History file -----
// Readings of a long wait (NAN when the wait was not long).
struct VentLongRaw {
  float p[VT_LONG_CHECKS];    // 10 s means at the checkpoints after closing (gauge bar)
  float slope;                // least-squares slope of the last vtLongSlopeMs() at the end (bar/min)
  float ambientEndC;          // ambient of the zero compensation at the end
  float tempEndK;             // fermenter at the end
} __attribute__((packed));

struct VentReleaseRaw {
  float requested, seconds;   // real opening time
  float p1, pClose, p2;       // gauge bar
  float tempK;                // fermenter at P1
  float ambientC;             // ambient temperature when the release opened (NAN = none received)
  float waitSeconds;          // settling after the release
  float pInf, tauSeconds, ampBar; // exponential recovery of the wait (PressureWait::fitRecovery): settled pressure, tau, amplitude
  float endSlope, tempEndK;       // least-squares slope of the last 60 s of the wait (bar/min) and the fermenter temperature at its end
  float p1Noise, p2Noise;     // standard error of the P1 / P2 means (bar)
  float ambientEndC;          // ambient of the zero compensation (pressureCompensationCelsius) at the end of the wait
  uint16_t ambientAgeS;       // age of that reading, s (0xFFFF = none)
  float pinfPredicted;        // residual the P_inf would predict, s (NAN: not fitted or without both P_inf)
  uint16_t closeDelayMs;      // acquisition of P_close - closing, ms (0 = none)
  uint8_t stage;              // 1 or 2
  uint8_t level, kind;        // level: index over both stages
  VentLongRaw lng;            // the long wait after this release
} __attribute__((packed));

static constexpr uint16_t VT_AGE_NONE = 0xFFFF;

static inline uint8_t releaseKind(const VentReleaseRaw &x) { return x.kind & ~VT_KIND_UNSETTLED; }

struct VentTestRecord {
  uint32_t epoch;
  uint16_t batch;
  uint8_t label, co2, patmSource, count, fitted, flags; // flags: VT_FLAG_* (0 in the tests before 04/12/2026)
  float volume, patm, ambientC, fermenterC;
  char firmware[24];
  VentModel::Curve curve;
  float shapeRmsPercent, driftPercent, driftSePercent;
  float chiSquare;            // reduced chi-square of the fit: mean noise, settling and zero drift
  float chiSquareWhite;       // with the mean noise and the timing only (the chi-square before 03/11/2026)
  float chiSquareNoSettle, chiSquareNoZero; // without the settling term / without the zero term
  float pinfCorrelation;      // residuals against the ones the P_inf would predict
  float settleMbar;           // VT_SETTLE_BAR of the test, mbar
  float zeroSlope, zeroSlopeError; // compensation slope in use and the sigma of it used, mbar/C (0 / NAN = off)
  uint8_t zeroCompensated, zeroSeSource; // VT_ZERO_SE_*
  float vsReference[3], vsSaved[3];
  VentModel::ExponentFit phi;    // post-relief exponent (valid when phiFitted)
  uint8_t phiFitted;
  uint8_t skippedExtras;         // extra openings left out to keep above the next level
  uint8_t stages;                // stages run (1 or 2)
  VentReleaseRaw rel[VT_MAX_RELEASES];
  uint8_t skippedPhi;            // phi openings left out to keep above the next level
} __attribute__((packed));

// The first release of each stage: its P1 is the pressure of the start, not the settled P2 of a release.
static inline bool stageStart(const VentTestRecord &r, uint8_t i) {
  return i == 0 || r.rel[i].stage != r.rel[i - 1].stage;
}

// Left out of the fits of the curve and of phi (kept in the CSV): the first release of a stage and the first
// opening after a step or after the phi openings (the long step leaves the gas recovering: it read ~150 ms slow in
// the tests of 03/12). A phi opening is never: it comes after 7 min of settling.
static inline bool conditioningRelease(const VentTestRecord &r, uint8_t i) {
  if (releaseKind(r.rel[i]) == VT_KIND_PHI) return false;
  return stageStart(r, i) || releaseKind(r.rel[i - 1]) != VT_KIND_LEVEL;
}

struct VentHistoryHeader {
  uint32_t magic;
  uint16_t slotSize;
  uint8_t count, next;
} __attribute__((packed));

// The histories of earlier versions (/venttests.bin, /venttest2.bin to /venttest8.bin, /venttestlong.bin) are not
// read: a firmware with another record starts a new file (docs/venting-test.md).
static constexpr const char *VT_FILE = "/venttest9.bin";
static constexpr uint32_t VT_MAGIC = 0x42485456UL; // "VTHB": 80 releases with their long-wait readings, phi openings, skipped phi openings
static constexpr uint8_t VT_HISTORY = 50;

static bool readHeader(File &f, VentHistoryHeader &h) {
  return f && f.read((uint8_t *)&h, sizeof(h)) == sizeof(h) && h.magic == VT_MAGIC &&
         h.slotSize == sizeof(VentTestRecord) && h.count <= VT_HISTORY && h.next < VT_HISTORY &&
         f.size() >= sizeof(h) + (size_t)h.count * sizeof(VentTestRecord);
}

uint8_t ventingTestHistoryCount() {
  File f = povotoDataFS().open(VT_FILE, "r");
  VentHistoryHeader h;
  const uint8_t count = readHeader(f, h) ? h.count : 0;
  if (f) f.close();
  return count;
}

static bool readRecord(uint8_t index, VentTestRecord &r) {
  File f = povotoDataFS().open(VT_FILE, "r");
  VentHistoryHeader h;
  bool ok = readHeader(f, h) && index < h.count;
  if (ok) {
    const uint8_t slot = (h.next + VT_HISTORY - 1 - index) % VT_HISTORY;
    ok = f.seek(sizeof(h) + (size_t)slot * sizeof(VentTestRecord)) &&
         f.read((uint8_t *)&r, sizeof(r)) == sizeof(r);
  }
  if (f) f.close();
  return ok;
}

static bool appendRecord(const VentTestRecord &r) {
  VentHistoryHeader h = {VT_MAGIC, sizeof(VentTestRecord), 0, 0};
  {
    File f = povotoDataFS().open(VT_FILE, "r");
    VentHistoryHeader old;
    if (readHeader(f, old)) h = old;
    if (f) f.close();
  }
  const uint8_t slot = h.next;
  File f = povotoDataFS().exists(VT_FILE) && h.count > 0 ? povotoDataFS().open(VT_FILE, "r+")
                                                         : povotoDataFS().open(VT_FILE, "w");
  if (!f) return false;
  h.next = (h.next + 1) % VT_HISTORY;
  if (h.count < VT_HISTORY) ++h.count;
  bool ok = f.seek(0) && f.write((const uint8_t *)&h, sizeof(h)) == sizeof(h) &&
            f.seek(sizeof(h) + (size_t)slot * sizeof(VentTestRecord)) &&
            f.write((const uint8_t *)&r, sizeof(r)) == sizeof(r);
  f.close();
  return ok;
}

static void clearLong(VentLongRaw &l) {
  for (uint8_t k = 0; k < VT_LONG_CHECKS; ++k) l.p[k] = NAN;
  l.slope = l.ambientEndC = l.tempEndK = NAN;
}

// ----- Fit -----
// Change of the sensor zero between the P1 reading (end of the previous wait) and the P2 reading (end of this
// one), bar: the sigma of the compensation slope times the change of its ambient temperature. NAN (no term)
// without compensation, for the first release or without both ambient temperatures.
static float zeroSigmaBar(const VentTestRecord &r, uint8_t i) {
  if (!r.zeroCompensated || i >= r.count || stageStart(r, i) || !isfinite(r.zeroSlopeError)) return NAN;
  const float now = r.rel[i].ambientEndC, before = r.rel[i - 1].ambientEndC;
  return isfinite(now) && isfinite(before) ? r.zeroSlopeError * fabsf(now - before) / 1000.0f : NAN;
}

// The ambient reading at the end of this wait is the one of the end of the previous wait (a SideKick packet comes
// every 60 s): its change is 0 and the zero term is underestimated. -1 = unknown.
static int sameAmbientReading(const VentTestRecord &r, uint8_t i) {
  const VentReleaseRaw &x = r.rel[i];
  if (stageStart(r, i) || x.ambientAgeS == VT_AGE_NONE || !isfinite(x.seconds) || !isfinite(x.waitSeconds)) return -1;
  return x.ambientAgeS > x.seconds + x.waitSeconds ? 1 : 0;
}

static float tauRatioMinusOne(const VentModel::Curve &other, const VentModel::Curve &test, float p) {
  if (!VentModel::validCurve(other)) return NAN;
  return float(VentModel::tauRef(other, p, Patm) / VentModel::tauRef(test, p, Patm) - 1.0); // test flow / other flow - 1
}

static unsigned long lastFitMillis = 0; // duration of the last fit (it takes seconds on the board)

static void fitYield() { delay(1); } // let the other tasks run between the evaluations of the fit

// phi = (n - 1) / (gamma - 1) of release i (NAN when undefined); `selected` when it enters the fit of the
// post-relief exponent: the phi openings with P1 above 0.35 bar (tests since 05/12/2026); in the tests before, a level
// release of 1.5-8 s with P1 above 0.35 bar, not the first of a stage nor right after a step.
static float phiOfRelease(const VentTestRecord &r, uint8_t i, bool &selected) {
  const VentReleaseRaw &x = r.rel[i];
  const double gamma = r.co2 ? VentModel::GAMMA_CO2 : VentModel::GAMMA_AIR;
  const double n = isfinite(x.pClose) && x.p1 > x.p2 + 0.001f
      ? VentModel::rawReleaseExponent(x.p1, x.pClose, x.p2, r.patm) : NAN;
  const float phi = isfinite(n) ? float((n - 1.0) / (gamma - 1.0)) : NAN;
  if (r.flags & VT_FLAG_PHI_OPENINGS)
    selected = isfinite(phi) && releaseKind(x) == VT_KIND_PHI && x.p1 > VentModel::PHI_FIT_MIN_P1;
  else
    selected = isfinite(phi) && !conditioningRelease(r, i) && releaseKind(x) == VT_KIND_LEVEL &&
               x.seconds >= VentModel::PHI_FIT_MIN_SECONDS && x.seconds <= VentModel::PHI_FIT_MAX_SECONDS &&
               x.p1 > VentModel::PHI_FIT_MIN_P1;
  return phi;
}

// Fit of phi = a + b P_close (docs/venting-test.md, section 8): at least 8 phi openings from 3 levels over 0.6 bar.
static void fitPhi(VentTestRecord &r) {
  r.phiFitted = 0;
  memset(&r.phi, 0, sizeof(r.phi));
  VentModel::PhiSample *s = new (std::nothrow) VentModel::PhiSample[VT_MAX_RELEASES];
  if (!s) return;
  uint16_t delays[VT_MAX_RELEASES];
  bool levels[VT_MAX_LEVELS] = {};
  int n = 0, nd = 0;
  float pLow = INFINITY, pHigh = -INFINITY;
  for (uint8_t i = 0; i < r.count; ++i) {
    bool selected;
    const float phi = phiOfRelease(r, i, selected);
    if (!selected) continue;
    const VentReleaseRaw &x = r.rel[i];
    s[n++] = {x.pClose, x.seconds, phi};
    if (x.level < VT_MAX_LEVELS) levels[x.level] = true;
    if (x.closeDelayMs) delays[nd++] = x.closeDelayMs;
    pLow = fminf(pLow, x.pClose);
    pHigh = fmaxf(pHigh, x.pClose);
  }
  int nLevels = 0;
  for (uint8_t l = 0; l < VT_MAX_LEVELS; ++l) nLevels += levels[l] ? 1 : 0;
  VentModel::ExponentFit f = {};
  if (n >= VentModel::PHI_FIT_MIN_COUNT && nLevels >= VentModel::PHI_FIT_MIN_LEVELS &&
      pHigh - pLow >= VentModel::PHI_FIT_MIN_SPAN && VentModel::fitExponent(s, n, f)) {
    if (nd) {
      std::sort(delays, delays + nd);
      f.delayMs = delays[nd / 2];
    }
    f.epoch = r.epoch;
    if (VentModel::validExponentFit(f)) {
      r.phi = f;
      r.phiFitted = 1;
    }
  }
  delete[] s;
}

// Work arrays of the fit (heap: with 66 releases they would take ~3.5 KB of the loop stack).
struct FitWork {
  VentModel::Release rel[VT_MAX_RELEASES];
  uint8_t index[VT_MAX_RELEASES];
  float exponents[VT_MAX_RELEASES], residuals[VT_MAX_RELEASES], measured[VT_MAX_RELEASES];
  float noise1[VT_MAX_RELEASES], noise2[VT_MAX_RELEASES], zero[VT_MAX_RELEASES], predicted[VT_MAX_RELEASES];
};

static void fitRecord(VentTestRecord &r) {
  const unsigned long fitStart = millis();
  for (uint8_t i = 0; i < r.count; ++i) r.rel[i].pinfPredicted = NAN;
  r.chiSquare = r.chiSquareWhite = r.chiSquareNoSettle = r.chiSquareNoZero = r.pinfCorrelation = NAN;
  r.settleMbar = 1000.0f * VT_SETTLE_BAR;
  r.fitted = 0;
  FitWork *work = new (std::nothrow) FitWork;
  if (!work) return;
  std::unique_ptr<FitWork> owner(work);
  VentModel::Release *rel = work->rel;
  uint8_t *index = work->index;
  float *exponents = work->exponents, *residuals = work->residuals, *measured = work->measured;
  float *noise1 = work->noise1, *noise2 = work->noise2, *zero = work->zero;
  uint8_t n = 0, nm = 0;
  for (uint8_t i = 0; i < r.count; ++i) {
    const VentReleaseRaw &x = r.rel[i];
    // The first release of each stage is left out: its P1 is the pressure of the start, not the settled P2 of a
    // release, and it was the outlier of every test (residual of -130 to -150 ms). The release right after a step
    // too: the gas is still recovering from the long step. Both stay in the CSV.
    if (conditioningRelease(r, i)) continue;
    // The phi openings are not in the curve fit: it stays the one of the openings of the levels.
    if (releaseKind(x) == VT_KIND_PHI) continue;
    if (!(x.seconds > 0.2f) || !(x.p2 > 0.05f) || !(x.p1 > x.p2 + 0.001f) || !(x.tempK > 200.0f)) continue;
    rel[n] = {x.seconds, x.p1, x.pClose, x.p2, x.tempK};
    noise1[n] = x.p1Noise;
    noise2[n] = x.p2Noise;
    zero[n] = zeroSigmaBar(r, i);
    index[n++] = i;
    if (isfinite(x.pClose)) {
      const double m = VentModel::releaseExponent(x.p1, x.pClose, x.p2, r.patm, NAN);
      if (isfinite(m)) measured[nm++] = (float)m;
    }
  }
  float fallback = 1.0f;
  if (nm > 0) {
    std::sort(measured, measured + nm);
    fallback = (nm % 2) ? measured[nm / 2] : 0.5f * (measured[nm / 2 - 1] + measured[nm / 2]);
  }
  VentModel::Curve curve = {};
  const bool fitOk = VentModel::fitVentingTest(rel, n, r.volume, r.patm, r.co2, fallback, curve, residuals,
                                               exponents, fitYield);
  lastFitMillis = millis() - fitStart;
  if (!fitOk) return;
  float pMin = INFINITY, pMax = 0.0f;
  for (uint8_t i = 0; i < n; ++i) { pMin = fminf(pMin, rel[i].p2); pMax = fmaxf(pMax, rel[i].p1); }
  curve.pMin = pMin;
  curve.pMax = pMax;
  curve.epoch = r.epoch;
  r.curve = curve;
  r.fitted = VentModel::validCurve(curve) ? 1 : 0;
  double shape = 0.0, shortSum = 0.0, shortSquares = 0.0, drift = 0.0;
  uint8_t shapeN = 0, shortN = 0, driftN = 0;
  for (uint8_t i = 0; i < n; ++i) {
    if (rel[i].seconds >= 4.0f) {
      const double relative = residuals[i] / rel[i].seconds;
      shape += relative * relative;
      ++shapeN;
    }
    if (rel[i].seconds <= 2.2f) {
      shortSum += residuals[i];
      shortSquares += (double)residuals[i] * residuals[i];
      ++shortN;
    }
  }
  for (uint8_t level = 0; level < VT_MAX_LEVELS; ++level) {
    int first = -1, last = -1;
    for (uint8_t i = 0; i < n; ++i) {
      const VentReleaseRaw &x = r.rel[index[i]];
      if (x.level != level || releaseKind(x) != VT_KIND_LEVEL || fabsf(x.requested - 2.0f) > 0.01f) continue;
      if (first < 0) first = i;
      last = i;
    }
    if (first >= 0 && last > first) {
      drift += (residuals[last] - residuals[first]) / 2.0;
      ++driftN;
    }
  }
  // The short releases are dominated by the reading noise (~15-45 ms): the drift is judged against it.
  const double shortSd = shortN > 1 ? sqrt(fmax(0.0, (shortSquares - shortSum * shortSum / shortN) / (shortN - 1))) : NAN;
  r.shapeRmsPercent = shapeN ? float(100.0 * sqrt(shape / shapeN)) : NAN;
  r.driftPercent = driftN ? float(100.0 * drift / driftN) : NAN;
  r.driftSePercent = driftN ? float(100.0 * shortSd * sqrt(2.0) / 2.0 / sqrt((double)driftN)) : NAN;
  // Residuals against the expected error of each reading (mean noise, settling, zero drift): ~1 when the model
  // follows the data; above 3, the shape, the waits or the drift are off (the chi-squares without each term tell
  // how much each one changes it).
  const auto chi = [&](float settle, bool withZero) {
    return float(VentModel::reducedChiSquare(curve, rel, noise1, noise2, residuals, exponents, n, r.volume, r.patm,
                                             r.co2, VT_NOISE_FLOOR_BAR, VT_TIMING_NOISE_S, settle,
                                             withZero ? zero : nullptr));
  };
  r.chiSquare = chi(VT_SETTLE_BAR, true);
  r.chiSquareWhite = chi(0.0f, false);
  r.chiSquareNoSettle = chi(0.0f, true);
  r.chiSquareNoZero = chi(VT_SETTLE_BAR, false);
  // Diagnostic only: does the extrapolated P_inf predict the residual of each release? (The P1 of a release is the
  // P2 of the record before it.)
  float *predicted = work->predicted;
  for (uint8_t i = 0; i < n; ++i) {
    const float pInf1 = r.rel[index[i] - 1].pInf; // index[i] >= 1: the first release of a stage is not fitted
    predicted[i] = float(VentModel::pinfPredictedResidual(curve, rel[i], r.volume, r.patm, exponents[i], r.co2, pInf1,
                                                          r.rel[index[i]].pInf));
    r.rel[index[i]].pinfPredicted = predicted[i];
  }
  r.pinfCorrelation = float(VentModel::finiteCorrelation(residuals, predicted, n));
  const float pressures[3] = {1.8f, 1.2f, 0.8f};
  for (uint8_t i = 0; i < 3; ++i) {
    r.vsReference[i] = tauRatioMinusOne(FMTData.ventReferenceCurve, curve, pressures[i]);
    r.vsSaved[i] = tauRatioMinusOne(FMTData.ventCurve, curve, pressures[i]);
  }
}

static void summaryFrom(const VentTestRecord &r, VentingTestSummary &s) {
  s.available = true;
  s.epoch = r.epoch;
  s.batch = r.batch;
  s.label = r.label;
  s.co2 = r.co2;
  s.volume = r.volume;
  s.patm = r.patm;
  s.patmSource = r.patmSource;
  s.ambientC = r.ambientC;
  s.fermenterC = r.fermenterC;
  s.releases = r.count;
  s.fitted = r.fitted;
  s.curve = r.curve;
  s.shapeRmsPercent = r.shapeRmsPercent;
  s.chiSquare = r.chiSquare;
  s.chiSquareWhite = r.chiSquareWhite;
  s.driftPercent = r.driftPercent;
  s.driftSePercent = r.driftSePercent;
  s.phiFitted = r.phiFitted != 0;
  s.phi = r.phi;
  s.skippedExtras = r.skippedExtras;
  s.skippedPhi = r.skippedPhi;
  s.phiOpenings = (r.flags & VT_FLAG_PHI_OPENINGS) != 0;
  s.stages = r.stages;
  for (uint8_t i = 0; i < 3; ++i) {
    s.vsReference[i] = r.vsReference[i];
    s.vsSaved[i] = r.vsSaved[i];
  }
}

bool getVentingTestSummary(uint8_t index, VentingTestSummary &out) {
  out = {};
  VentTestRecord *r = new (std::nothrow) VentTestRecord;
  if (!r) return false;
  const bool ok = readRecord(index, *r);
  if (ok) summaryFrom(*r, out);
  delete r;
  return ok;
}

uint8_t defaultVentingTestLabel() {
  return lastCalibrationEventType() == "valve-cleaning" ? 4 : 0;
}

bool saveVentingTestCurve(uint8_t index, bool reference, char *reason, size_t reasonSize) {
  VentingTestSummary s;
  if (ventingTestActive() || !getVentingTestSummary(index, s) || !s.fitted || !VentModel::validCurve(s.curve)) {
    snprintf(reason, reasonSize, "No valid fitted curve in this test");
    return false;
  }
  if (SetPointData.mode == MODE_FERMENTING) {
    snprintf(reason, reasonSize, "Curves are saved between batches only (mode is Fermenting)");
    return false;
  }
  // The post-relief exponent of the same test goes with the curve; a test without it keeps the stored one.
  if (reference) FMTData.ventReferenceCurve = s.curve;
  else FMTData.ventCurve = s.curve;
  if (s.phiFitted) (reference ? FMTData.ventPhiRef : FMTData.ventPhi) = s.phi;
  if (!writeFMTDataToNIV()) {
    snprintf(reason, reasonSize, "Could not save to NVS");
    return false;
  }
  char when[20], details[240];
  formatLocalEpochISO(s.epoch, when, sizeof(when));
  const int used = snprintf(details, sizeof(details), "test of %s (%s): k %.3f s, beta %.4f, %.2f-%.2f bar", when,
                            ventingTestLabelName(s.label), s.curve.k, s.curve.beta, s.curve.pMin, s.curve.pMax);
  if (used > 0 && used < (int)sizeof(details)) {
    if (s.phiFitted && VentModel::pressureOnlyFit(s.phi))
      snprintf(details + used, sizeof(details) - used, "; phi %.4f %+.4f P_close (%u releases, %.2f-%.2f bar)",
               s.phi.a, s.phi.b, (unsigned)s.phi.count, s.phi.pMin, s.phi.pMax);
    else if (s.phiFitted)
      snprintf(details + used, sizeof(details) - used, "; phi %.4f %+.4f P %+.4f t (%u releases, %.2f-%.2f bar, %.1f-%.1f s)",
               s.phi.a, s.phi.b, s.phi.c, (unsigned)s.phi.count, s.phi.pMin, s.phi.pMax, s.phi.tMin, s.phi.tMax);
    else
      snprintf(details + used, sizeof(details) - used, "; no phi fit in the test: the stored one kept");
  }
  calibrationEventAppend(reference ? "reference-curve-saved" : "flow-curve-saved", details);
  return true;
}

// ----- Test -----
enum VtStage : uint8_t { VT_IDLE, VT_WAIT_P1, VT_OPEN, VT_SETTLE, VT_REFILL };
static VtStage stage = VT_IDLE;
static VentTestRecord *test = nullptr;  // the running test
static PressureWait *wait = nullptr;
static float levelTargets[VT_STAGE_MAX_LEVELS]; // levels of the current stage (the start first)
static uint8_t levelPhi[VT_STAGE_MAX_LEVELS];   // phi openings planned at each level of the current stage
static uint8_t levelCount = 0, currentLevel = 0, durationIndex = 0;
static uint8_t phiDone = 0;             // phi openings made (or skipped) at the current level
static bool stage2OnlyRun = false;      // a "stage 2 only" test: phi openings at the start of stage 2
static bool longWait = false;           // the current wait is long (a phi opening comes next)
static uint8_t stageNumber = 1;         // 1 or 2
static uint8_t levelBase = 0;           // index (over both stages) of the first level of the current stage
static float stage1Start = NAN;         // start pressure of the first stage (the target of the refill)
static unsigned long refillSince = 0;
static volatile bool continueRequested = false; // set by the web handler, taken by the loop
static uint8_t plannedReleases = 0;     // both stages: phi openings, 9 openings per level (6 at 0.2 bar) and the steps
static bool stepNext = false;           // the next release steps down to the next level
static float currentP1 = NAN;
static float currentP1Noise = NAN; // standard error of the P1 of the next release
static unsigned long stageMillis = 0, openPlannedMs = 0;
static int64_t openMicros = 0;
static volatile float waitSlope = NAN;  // mbar/min over the last 40 s of the wait (the web task never touches `wait`)
static volatile float stableLimit = VT_STABLE_SLOPE_MBAR_MIN; // limit of the current wait (mbar/min)
static bool settledTaken = false;       // long wait: the stop criterion of this wait was met (P2 taken)
static float simulatedPressure = NAN;   // debug boards
static char statusText[96] = "Idle";
// Set by the web handler; the loop aborts (buffers are freed in the loop only).
static volatile bool abortRequested = false;

bool ventingTestActive() {
  return stage != VT_IDLE;
}

// The page (web task) copies the finished releases of the running test while
// the loop writes it: `test`, its count and its deletion change under this lock.
// Nothing is written to flash for the copy.
static portMUX_TYPE testLock = portMUX_INITIALIZER_UNLOCKED;

static void releaseBuffers() {
  portENTER_CRITICAL(&testLock);
  VentTestRecord *oldTest = test;
  test = nullptr;
  portEXIT_CRITICAL(&testLock);
  delete oldTest;
  delete wait;
  wait = nullptr;
}

// Copy of the running test with its finished releases; false when none runs.
static bool copyRunningTest(VentTestRecord &out) {
  bool ok = false;
  portENTER_CRITICAL(&testLock);
  if (stage != VT_IDLE && test) {
    memcpy(&out, test, sizeof(out));
    ok = true;
  }
  portEXIT_CRITICAL(&testLock);
  return ok;
}

static float ambientNow() {
  return isfinite(environmentTemp) && environmentTemp != NOTaTEMP && environmentTemp > -20.0f && environmentTemp < 60.0f
      ? environmentTemp : NAN;
}

// Polytropic exponent to plan a step: that of the previous step of this test, else the median of the
// releases of 4 s or more of the current level, else VT_STEP_EXPONENT.
static float stepExponent() {
  float last = NAN, longE[VT_DURATION_COUNT];
  uint8_t n = 0;
  for (uint8_t i = 0; i < test->count; ++i) {
    const VentReleaseRaw &x = test->rel[i];
    const float e = (float)VentModel::releaseExponent(x.p1, x.pClose, x.p2, Patm, NAN);
    if (!isfinite(e)) continue;
    if (releaseKind(x) == VT_KIND_STEP) last = e;
    else if (x.level == levelBase + currentLevel && x.requested >= 4.0f && n < VT_DURATION_COUNT) longE[n++] = e;
  }
  if (isfinite(last)) return last;
  if (n) {
    std::sort(longE, longE + n);
    return (n % 2) ? longE[n / 2] : 0.5f * (longE[n / 2 - 1] + longE[n / 2]);
  }
  return VT_STEP_EXPONENT;
}

// Opening that takes the settled pressure from p1 to the next level: the model of the fit itself,
// t = k S with the release integral (docs/venting-test.md), the curve in use and the polytropic
// exponent of the steps. The old formula (a constant rebound and no cooling) landed 18-47 mbar low.
static float stepSeconds(float p1, float target) {
  if (!(p1 > target + 0.02f)) return VT_STEP_MIN_SECONDS;
  const double tK = 273.15 + (isfinite(ControlData.temperature) ? ControlData.temperature : 20.0f);
  const double s = VentModel::releaseIntegral(test->volume, tK, p1, target, Patm, stepExponent(), test->co2,
                                              (double)FMTData.ventCurve.beta);
  const double seconds = (double)FMTData.ventCurve.k * s;
  return isfinite(seconds) ? fminf(VT_STEP_MAX_SECONDS, fmaxf(VT_STEP_MIN_SECONDS, (float)seconds)) : VT_STEP_MIN_SECONDS;
}

static void showProgress(bool force) {
  static unsigned long lastShown = 0;
  const unsigned long now = millis();
  if (!force && now - lastShown < 1000UL) return;
  lastShown = now;
  char line1[48], line2[64], line3[64];
  if (stage == VT_REFILL) {
    snprintf(line1, sizeof(line1), "Venting test: STAGE 1 DONE");
    snprintf(line2, sizeof(line2), "Pressurize to ~%.2f bar, then Continue", stage1Start);
    snprintf(line3, sizeof(line3), "P: %.3f bar (Calibration page)", ControlData.pressure);
  } else if (stage != VT_IDLE) {
    snprintf(line1, sizeof(line1), "Venting test: RUN stage %u level %u/%u", stageNumber, currentLevel + 1, levelCount);
    snprintf(line2, sizeof(line2), "Release %u/%u | %s %lus", test ? test->count + 1 : 0, plannedReleases,
             stage == VT_OPEN ? "open" : "settling", (now - stageMillis) / 1000UL);
    snprintf(line3, sizeof(line3), "P: %.3f bar (%s)", ControlData.pressure, ventingTestLabelName(test ? test->label : 0));
  } else {
    snprintf(line1, sizeof(line1), "Venting test: END");
    snprintf(line2, sizeof(line2), "%s", statusText);
    snprintf(line3, sizeof(line3), "Result on the Calibration page");
  }
  showCalibrationPanel(line1, line2, line3);
}

String ventingTestProgressText() {
  if (stage == VT_IDLE) return String(statusText);
  char text[260];
  if (stage == VT_REFILL) {
    snprintf(text, sizeof(text), "Stage 1 done (%u releases). Pressurize again to about %.2f bar (at least %.2f), then "
             "press Continue; the second stage starts after 15 min of settling. Pressure %.3f bar, waiting for %lu min",
             test->count, stage1Start, VT_STAGE2_MIN_START, ControlData.pressure, (millis() - refillSince) / 60000UL);
    return String(text);
  }
  int n = snprintf(text, sizeof(text), "Running: stage %u of 2, level %u of %u, release %u/%u, %s for %lu s, pressure %.3f bar",
                   stageNumber, currentLevel + 1, levelCount, test->count + 1, plannedReleases,
                   stage == VT_OPEN ? (releaseKind(test->rel[test->count]) == VT_KIND_PHI ? "valve open (phi opening)" : "valve open")
                   : refillWait ? "settling after the refill"
                   : settledTaken || (stage == VT_WAIT_P1 && longWait) ? "long wait (before a phi opening)"
                   : "waiting for a stable pressure",
                   (millis() - stageMillis) / 1000UL, ControlData.pressure);
  if (((stage == VT_SETTLE && settledTaken) || (stage == VT_WAIT_P1 && longWait && !refillWait)) && n > 0 &&
      n < (int)sizeof(text)) {
    snprintf(text + n, sizeof(text) - n, " (until %lu s)", vtPhiSettleMs() / 1000UL);
  } else if (stage != VT_OPEN && n > 0 && n < (int)sizeof(text)) {
    const float slope = waitSlope; // mbar/min over the last 40 s
    if (isfinite(slope))
      snprintf(text + n, sizeof(text) - n, ", slope %+.2f mbar/min (limit %.2f)", slope, (float)stableLimit);
  }
  return String(text);
}

static void finishTest(const char *outcome) {
  routineValve(false);
  stage = VT_IDLE;
  refillWait = false;
  continueRequested = false;
  if (test && test->count > 0) {
    test->stages = stageNumber;
    fitRecord(*test);
    fitPhi(*test);
    const bool saved = appendRecord(*test);
    char details[400];
    char phiText[120];
    if (test->phiFitted)
      snprintf(phiText, sizeof(phiText), "phi %.4f %+.4f P_close (se %.3f/%.3f, rms %.3f, %u phi openings)", test->phi.a,
               test->phi.b, test->phi.seA, test->phi.seB, test->phi.rms, (unsigned)test->phi.count);
    else
      snprintf(phiText, sizeof(phiText), "phi not fitted");
    snprintf(details, sizeof(details), "%s, %s, %u releases in %u stage(s)%s, %s; chi2 %.2f (white %.2f%s), drift %+.2f%%, "
             "vs reference %+.2f/%+.2f/%+.2f%%; %s, %u extra and %u phi openings skipped; fit %lu ms%s",
             ventingTestLabelName(test->label), test->co2 ? "CO2" : "air", test->count, (unsigned)test->stages,
             (test->flags & VT_FLAG_STAGE2_ONLY) ? ", stage 2 only" : "", outcome,
             test->chiSquare, test->chiSquareWhite, test->zeroCompensated ? "" : ", zero not compensated",
             test->driftPercent, 100.0f * test->vsReference[0], 100.0f * test->vsReference[1],
             100.0f * test->vsReference[2], phiText, (unsigned)test->skippedExtras, (unsigned)test->skippedPhi,
             lastFitMillis, saved ? "" : " (history NOT saved)");
    calibrationEventAppend("venting-test", details);
    snprintf(statusText, sizeof(statusText), "%s: %u releases%s%s%s", outcome, test->count,
             test->fitted ? ", fitted" : ", fit failed", test->phiFitted ? ", phi fitted" : ", phi not fitted",
             saved ? "" : ", history not saved");
  } else {
    snprintf(statusText, sizeof(statusText), "%s before the first release", outcome);
  }
  releaseBuffers();
  showProgress(true);
}

// Web task: only requests it; processVentingTest() aborts in the main loop.
void abortVentingTest() {
  if (stage != VT_IDLE) abortRequested = true;
}

bool ventingTestAwaitingRefill() {
  return stage == VT_REFILL;
}

// Web task: only requests it; processVentingTest() starts the second stage in the main loop.
bool continueVentingTest(char *reason, size_t reasonSize) {
  if (stage != VT_REFILL) {
    snprintf(reason, reasonSize, "The venting test is not waiting between its stages");
    return false;
  }
  if (!debugging && !(ControlData.pressure >= VT_STAGE2_MIN_START)) {
    snprintf(reason, reasonSize, "Pressurize to about %.2f bar first (at least %.2f bar; now %.3f bar)", stage1Start,
             VT_STAGE2_MIN_START, ControlData.pressure);
    return false;
  }
  continueRequested = true;
  return true;
}

// Levels of a stage from its start pressure: the start, then each level of the table well below it; phi: the
// phi openings planned at each of them.
static uint8_t stageLevels(uint8_t which, float start, float *targets, uint8_t *phi = nullptr) {
  uint8_t count = 0;
  const uint8_t *phiTable = which == 1 ? VT_STAGE1_PHI : VT_STAGE2_PHI;
  if (phi) phi[count] = which == 2 && stage2OnlyRun ? VT_STAGE2_ONLY_START_PHI : phiTable[0];
  targets[count++] = start;
  const float *table = which == 1 ? VT_STAGE1_LEVELS : VT_STAGE2_LEVELS;
  const uint8_t size = which == 1 ? VT_STAGE1_COUNT : VT_STAGE2_COUNT;
  for (uint8_t i = 0; i < size && count < VT_STAGE_MAX_LEVELS; ++i)
    if (table[i] < start - VT_LEVEL_MARGIN) {
      if (phi) phi[count] = table[i] > VT_EXTRA_MIN_LEVEL ? phiTable[i + 1] : 0;
      targets[count++] = table[i];
    }
  return count;
}

// Releases planned for a stage: the phi openings, 9 per level above VT_EXTRA_MIN_LEVEL (6 at or below), and the steps.
static uint8_t stageReleases(uint8_t which, float start) {
  float targets[VT_STAGE_MAX_LEVELS];
  uint8_t phi[VT_STAGE_MAX_LEVELS];
  const uint8_t count = stageLevels(which, start, targets, phi);
  uint8_t extras = 0;
  for (uint8_t i = 0; i < VT_DURATION_COUNT; ++i) extras += VT_EXTRA[i] ? 1 : 0;
  uint16_t total = count - 1;
  for (uint8_t i = 0; i < count; ++i)
    total += phi[i] + VT_DURATION_COUNT - (targets[i] > VT_EXTRA_MIN_LEVEL ? 0 : extras);
  return (uint8_t)std::min<uint16_t>(total, VT_MAX_RELEASES);
}

static void beginStage(uint8_t which, float start) {
  stageNumber = which;
  levelCount = stageLevels(which, start, levelTargets, levelPhi);
  currentLevel = 0;
  durationIndex = 0;
  phiDone = 0;
  stepNext = false;
}

bool startVentingTest(uint8_t label, bool co2, float volume, bool stage2Only, char *reason, size_t reasonSize) {
  const char *blocked = nullptr;
  if (label >= VENTING_LABEL_COUNT) blocked = "Invalid label";
  else if (SetPointData.mode != MODE_OFF) blocked = "Mode must be OFF";
  else if (taskWindowType != 0 || calibrationRoutineActive() || inTheMiddleOfRelief()) blocked = "Process in progress";
  else if (FMTData.pressureSensorDisabled) blocked = "Pressure sensor disabled";
  else if (!isfinite(ControlData.pressure) || ControlData.pressure < VT_MIN_START_PRESSURE)
    blocked = "Insufficient pressure (min 0.8 bar; start at ~1.9 bar)";
  else if (stage2Only && ControlData.pressure < VT_STAGE2_MIN_START)
    blocked = "Insufficient pressure for stage 2 (min 0.95 bar; start at ~1.9 bar)";
  else if (!(volume > 1.0f && volume <= 1000.0f)) blocked = "Invalid test volume";
  if (!blocked) {
    test = new (std::nothrow) VentTestRecord;
    wait = new (std::nothrow) PressureWait;
    if (!test || !wait) {
      releaseBuffers();
      blocked = "Out of memory";
    }
  }
  if (blocked) {
    snprintf(reason, reasonSize, "%s", blocked);
    return false;
  }
  memset(test, 0, sizeof(*test));
  test->flags |= VT_FLAG_PHI_OPENINGS;
  settledTaken = false;
  test->epoch = NTPEpoch();
  test->batch = BatchData.batchNumber;
  test->label = label;
  test->co2 = co2;
  test->volume = volume;
  test->patm = Patm;
  test->patmSource = atmosphericPressureSource();
  test->ambientC = ambientNow();
  test->fermenterC = ControlData.temperature;
  snprintf(test->firmware, sizeof(test->firmware), "%s", BUILD_ID); // 20 characters, fits the 24 of the stored record
  // Zero compensation in use: the sigma of its slope enters the chi-square (zero term). Without it the term is
  // 0 and the chi-square includes the uncompensated drift.
  test->zeroCompensated = pressureCompensationConfigured() ? 1 : 0;
  test->zeroSlope = FMTData.pressureDriftSlope;
  if (!test->zeroCompensated) {
    test->zeroSlopeError = NAN;
    test->zeroSeSource = VT_ZERO_SE_NONE;
  } else if (isfinite(FMTData.pressureDriftSlopeError)) {
    test->zeroSlopeError = FMTData.pressureDriftSlopeError;
    test->zeroSeSource = VT_ZERO_SE_STORED;
  } else {
    test->zeroSlopeError = VT_ZERO_SLOPE_ERROR_FRACTION * fabsf(FMTData.pressureDriftSlope);
    test->zeroSeSource = VT_ZERO_SE_FRACTION;
  }
  stage1Start = ControlData.pressure;
  continueRequested = false;
  stage2OnlyRun = stage2Only;
  if (stage2Only) {
    // Straight into the second stage, as after a refill: the 15 min settling, then its levels from the settled
    // pressure; the levels are numbered as in a full test from this pressure.
    test->flags |= VT_FLAG_STAGE2_ONLY;
    float stage1Targets[VT_STAGE_MAX_LEVELS];
    levelBase = stageLevels(1, stage1Start, stage1Targets);
    refillWait = true;
    beginStage(2, stage1Start);
    plannedReleases = stageReleases(2, stage1Start);
  } else {
    // Stage 1 from the start pressure; stage 2 is planned from the same pressure (the refill target).
    levelBase = 0;
    refillWait = false;
    beginStage(1, stage1Start);
    plannedReleases = (uint8_t)std::min<uint16_t>(VT_MAX_RELEASES,
        (uint16_t)stageReleases(1, stage1Start) + stageReleases(2, stage1Start));
  }
  // Phi openings at the start: the first wait is long (the refill settling of a "stage 2 only" test is longer).
  longWait = !refillWait && levelPhi[0] > 0;
  simulatedPressure = ControlData.pressure;
  wait->reset(millis());
  waitSlope = NAN;
  stableLimit = VT_STABLE_SLOPE_MBAR_MIN;
  stageMillis = millis();
  abortRequested = false;
  stage = VT_WAIT_P1;
  snprintf(statusText, sizeof(statusText), "Running");
  showProgress(true);
  return true;
}

static bool waitDone() {
  const uint32_t last = wait->lastSampleElapsed();
  if (wait->count == 0) return false;
  const float slope = last >= VT_SLOPE_WINDOW_MS ? wait->slopePerMinute(VT_SLOPE_WINDOW_MS) : NAN; // bar/min
  waitSlope = isfinite(slope) ? 1000.0f * slope : NAN; // also for the status text
  if (last >= vtWaitMaxMs()) return true;
  if (last < vtWaitMinMs() || last < VT_SLOPE_WINDOW_MS) return false;
  return isfinite(waitSlope) && fabsf(waitSlope) < stableLimit;
}

// An extra opening (3, 6 or 5 s) is made when the settled pressure stays VT_EXTRA_MARGIN above the next level of
// the stage after it and the core openings still to come: the actual pressure of an exponential release with the
// tau of the curve in use at P1 (it falls more than the settled one, and tau grows at lower pressure: conservative).
static bool extraFits(float p1) {
  if (currentLevel + 1 >= levelCount) return true; // the last level of the stage: nothing below to protect
  const VentModel::Curve &c = FMTData.ventCurve;
  const double tK = 273.15 + (isfinite(ControlData.temperature) ? ControlData.temperature : 20.0f);
  const double tau = VentModel::tauRef(c, p1, Patm) * test->volume / VentModel::V_REF * sqrt(VentModel::T_REF / tK);
  if (!(tau > 0.0)) return false;
  double seconds = VT_DURATIONS[durationIndex];
  for (uint8_t i = durationIndex + 1; i < VT_DURATION_COUNT; ++i)
    if (!VT_EXTRA[i]) seconds += VT_DURATIONS[i];
  const double pEnd = (p1 + Patm) * exp(-seconds / tau) - Patm;
  return pEnd >= levelTargets[currentLevel + 1] + VT_EXTRA_MARGIN;
}

// The phi openings still to come at this level are made when the settled pressure stays VT_EXTRA_MARGIN above the
// next level of the stage after them and the core openings of the level (as extraFits).
static bool phiFits(float p1) {
  if (currentLevel + 1 >= levelCount) return true;
  const VentModel::Curve &c = FMTData.ventCurve;
  const double tK = 273.15 + (isfinite(ControlData.temperature) ? ControlData.temperature : 20.0f);
  const double tau = VentModel::tauRef(c, p1, Patm) * test->volume / VentModel::V_REF * sqrt(VentModel::T_REF / tK);
  if (!(tau > 0.0)) return false;
  double seconds = (levelPhi[currentLevel] - phiDone) * (double)VT_PHI_SECONDS;
  for (uint8_t i = 0; i < VT_DURATION_COUNT; ++i)
    if (!VT_EXTRA[i]) seconds += VT_DURATIONS[i];
  const double pEnd = (p1 + Patm) * exp(-seconds / tau) - Patm;
  return pEnd >= levelTargets[currentLevel + 1] + VT_EXTRA_MARGIN;
}

// The next opening of the level is a phi opening (before the first of its other openings).
static bool phiNext() {
  return !stepNext && durationIndex == 0 && phiDone < levelPhi[currentLevel];
}

static void openRelease(float p1, unsigned long now) {
  // The phi openings that do not fit are skipped one by one (and counted).
  while (phiNext() && !phiFits(p1)) {
    if (test->skippedPhi < 0xFF) ++test->skippedPhi;
    ++phiDone;
  }
  const bool phi = phiNext();
  // The extra openings: not at the levels at or below VT_EXTRA_MIN_LEVEL; skipped (and counted) when they do not fit.
  if (!stepNext && !phi) {
    const bool extrasHere = levelTargets[currentLevel] > VT_EXTRA_MIN_LEVEL;
    while (durationIndex < VT_DURATION_COUNT && VT_EXTRA[durationIndex] && !(extrasHere && extraFits(p1))) {
      if (extrasHere && test->skippedExtras < 0xFF) ++test->skippedExtras;
      ++durationIndex; // the last duration is never extra
    }
  }
  VentReleaseRaw &x = test->rel[test->count];
  memset(&x, 0, sizeof(x));
  x.p1 = p1;
  x.p1Noise = currentP1Noise;
  x.pClose = x.p2 = x.p2Noise = NAN;
  x.pInf = x.tauSeconds = x.ampBar = x.endSlope = x.tempEndK = x.ambientEndC = x.pinfPredicted = NAN;
  clearLong(x.lng);
  x.ambientAgeS = VT_AGE_NONE;
  x.tempK = 273.15f + ControlData.temperature;
  x.ambientC = ambientNow(); // SideKick packet every 60 s: it can be missing for a while after a reboot
  x.level = levelBase + currentLevel;
  x.stage = stageNumber;
  x.closeDelayMs = 0;
  if (stepNext) {
    x.kind = VT_KIND_STEP;
    x.requested = stepSeconds(p1, levelTargets[currentLevel + 1]);
  } else if (phi) {
    x.kind = VT_KIND_PHI;
    x.requested = VT_PHI_SECONDS;
  } else {
    x.kind = VT_KIND_LEVEL;
    x.requested = VT_DURATIONS[durationIndex];
  }
  openPlannedMs = (unsigned long)lroundf(x.requested * 1000.0f);
  openMicros = routineValve(true);
  stageMillis = now;
  stage = VT_OPEN;
}

void processVentingTest() {
  if (stage == VT_IDLE) return;
  if (abortRequested) {
    abortRequested = false;
    finishTest("Aborted");
    return;
  }
  if (SetPointData.mode != MODE_OFF || taskWindowType != 0 || !isfinite(ControlData.pressure) ||
      ControlData.pressure > FMTData.maximumPressure) {
    char reason[72];
    if (SetPointData.mode != MODE_OFF) snprintf(reason, sizeof(reason), "Aborted (mode is not OFF)");
    else if (taskWindowType != 0) snprintf(reason, sizeof(reason), "Aborted (a task started)");
    else if (!isfinite(ControlData.pressure)) snprintf(reason, sizeof(reason), "Aborted (invalid pressure)");
    else snprintf(reason, sizeof(reason), "Aborted (%.2f bar is above the %.2f bar security pressure)",
                  ControlData.pressure, FMTData.maximumPressure);
    finishTest(reason);
    return;
  }
  const unsigned long now = millis();
  VentReleaseRaw &x = test->rel[test->count];
  if (debugging) { // bench boards: exponential release with the current curve
    if (stage == VT_OPEN) {
      const double tau = VentModel::tauRef(FMTData.ventCurve, x.p1, Patm) * test->volume / VentModel::V_REF;
      const double t = (now - stageMillis) / 1000.0;
      simulatedPressure = float((x.p1 + Patm) * exp(-t / tau) - Patm);
    }
    ControlData.pressure = simulatedPressure + random(-3, 4) * 0.0001f;
  }
  const unsigned long acquisition = debugging ? 0 : pressureAcquisitionMillis();
  if (stage == VT_REFILL) {
    if (continueRequested) {
      continueRequested = false;
      // The second stage: its levels are set from the start pressure when the settling ends.
      levelBase += levelCount;
      stageNumber = 2;
      refillWait = true;
      if (debugging) simulatedPressure = stage1Start;
      wait->reset(now);
      waitSlope = NAN;
      stableLimit = VT_STABLE_SLOPE_MBAR_MIN;
      stageMillis = now;
      stage = VT_WAIT_P1;
      showProgress(true);
    } else if (now - refillSince >= vtRefillTimeoutMs()) {
      finishTest("Completed (stage 2 not started: no refill)");
    } else {
      showProgress(false);
    }
    return;
  }
  if (stage == VT_WAIT_P1) {
    wait->sample(now, ControlData.pressure, acquisition, 0);
    if (waitDone() && (!longWait || wait->lastSampleElapsed() >= vtPhiSettleMs())) {
      longWait = false;
      currentP1 = wait->mean(VT_AVERAGE_MS);
      currentP1Noise = wait->meanStandardError(VT_AVERAGE_MS);
      if (refillWait) { // the start of the second stage
        refillWait = false;
        beginStage(2, currentP1);
        plannedReleases = (uint8_t)std::min<uint16_t>(VT_MAX_RELEASES, (uint16_t)test->count + stageReleases(2, currentP1));
        if (levelCount < 2) {
          finishTest("Completed (stage 2 start too low for its levels)");
          return;
        }
      }
      openRelease(currentP1, now);
      showProgress(true);
    }
  } else if (stage == VT_OPEN && now - stageMillis >= openPlannedMs) {
    const int64_t closeMicros = routineValve(false);
    const unsigned long closeMillis = millis();
    x.seconds = float((closeMicros - openMicros) / 1e6);
    // The wait is long when a phi opening comes next: after a step to a level with them, or after a phi opening
    // that is not the last of its level.
    const uint8_t kind = releaseKind(x);
    longWait = (kind == VT_KIND_STEP && currentLevel + 1 < levelCount && levelPhi[currentLevel + 1] > 0) ||
               (kind == VT_KIND_PHI && phiDone + 1 < levelPhi[currentLevel]);
    // Stability limit of the wait that follows: strict next to a short release (this one or the next; an extra
    // opening that may be skipped is looked through). After a step or the last phi opening the next one is the
    // first of the level.
    const bool levelRelease = kind == VT_KIND_LEVEL;
    const bool shortNow = levelRelease && x.requested <= VT_SHORT_RELEASE_SECONDS;
    bool shortNext = !levelRelease && !longWait && VT_DURATIONS[0] <= VT_SHORT_RELEASE_SECONDS;
    for (uint8_t i = durationIndex + 1; levelRelease && i < VT_DURATION_COUNT; ++i) {
      if (VT_DURATIONS[i] <= VT_SHORT_RELEASE_SECONDS) shortNext = true;
      if (!VT_EXTRA[i]) break;
    }
    stableLimit = (shortNow || shortNext) ? VT_STABLE_SLOPE_STRICT_MBAR_MIN : VT_STABLE_SLOPE_MBAR_MIN;
    wait->reset(closeMillis);
    waitSlope = NAN;
    settledTaken = false;
    stageMillis = closeMillis;
    stage = VT_SETTLE;
    showProgress(true);
  } else if (stage == VT_SETTLE) {
    // P_close: the first acquisition VENT_CLOSE_READING_MS after closing, as in a fermentation vent.
    wait->sample(now, ControlData.pressure, acquisition, VENT_CLOSE_READING_MS, true);
    // Long wait: the checkpoint means (also before the stop criterion), then the end of the wait.
    if (longWait) {
      const uint32_t last = wait->lastSampleElapsed();
      for (uint8_t k = 0; k < VT_LONG_CHECKS; ++k)
        if (!isfinite(x.lng.p[k]) && wait->count && last >= vtLongCheckMs(k)) x.lng.p[k] = wait->mean(VT_AVERAGE_MS);
    }
    if (!settledTaken && waitDone()) {
      x.pClose = wait->first;
      x.closeDelayMs = (uint16_t)std::min<uint32_t>(wait->firstDelay, 0xFFFFUL);
      x.p2 = wait->mean(VT_AVERAGE_MS);
      x.p2Noise = currentP1Noise = wait->meanStandardError(VT_AVERAGE_MS); // the next P1
      x.waitSeconds = wait->lastSampleElapsed() / 1000.0f;
      // Settled pressure extrapolated from the recovery of the wait: logged next to the P2 read (it is not used by the fit).
      float pInf = NAN, tauSeconds = NAN, ampBar = NAN; // (x is packed: no references to its fields)
      if (!wait->fitRecovery(pInf, tauSeconds, ampBar)) pInf = tauSeconds = ampBar = NAN;
      x.pInf = pInf;
      x.tauSeconds = tauSeconds;
      x.ampBar = ampBar;
      // The pressure still falling at the end of the wait is a leak or the gas still cooling (10 mbar per K at 2 bar): both are logged.
      x.endSlope = wait->slopePerMinute(60000UL);
      x.tempEndK = 273.15f + ControlData.temperature;
      // The ambient the zero compensation applied to this P2, and the age of that reading.
      x.ambientEndC = pressureCompensationCelsius();
      const unsigned long ageMs = pressureCompensationAgeMs();
      x.ambientAgeS = ageMs == ULONG_MAX ? VT_AGE_NONE : (uint16_t)std::min<unsigned long>(ageMs / 1000UL, VT_AGE_NONE - 1);
      const float slope = waitSlope; // set by waitDone() in this same pass
      if (!(isfinite(slope) && fabsf(slope) < stableLimit)) x.kind |= VT_KIND_UNSETTLED;
      settledTaken = true;
    }
    if (settledTaken && longWait && wait->lastSampleElapsed() < vtPhiSettleMs()) {
      // still in the long wait
    } else if (settledTaken) {
      if (longWait) { // the end of the long wait: the next P1 is read here
        x.lng.slope = wait->slopePerMinute(vtLongSlopeMs());
        x.lng.ambientEndC = pressureCompensationCelsius();
        x.lng.tempEndK = 273.15f + ControlData.temperature;
        currentP1Noise = wait->meanStandardError(VT_AVERAGE_MS);
      }
      const float nextP1 = longWait ? wait->mean(VT_AVERAGE_MS) : x.p2;
      settledTaken = false;
      longWait = false;
      portENTER_CRITICAL(&testLock);
      ++test->count;
      portEXIT_CRITICAL(&testLock);
      // Next release: the next phi opening, the next duration, the step down, or the end of the stage.
      bool stageDone = false;
      if (releaseKind(x) == VT_KIND_STEP) {
        ++currentLevel;
        durationIndex = 0;
        phiDone = 0;
        stepNext = false;
      } else if (releaseKind(x) == VT_KIND_PHI) {
        ++phiDone;
      } else if (++durationIndex >= VT_DURATION_COUNT) {
        stepNext = currentLevel + 1 < levelCount;
        stageDone = !stepNext;
      }
      if (nextP1 < VT_END_PRESSURE) stageDone = true;
      if (test->count >= VT_MAX_RELEASES || (stageDone && stageNumber == 2)) {
        finishTest("Completed");
        return;
      }
      if (stageDone) { // the operator pressurizes again for the second stage
        refillSince = now;
        stageMillis = now;
        stage = VT_REFILL;
        char details[120];
        snprintf(details, sizeof(details), "stage 1 done: %u releases, waiting for a refill to ~%.2f bar", test->count,
                 stage1Start);
        Serial.printf("[VENTING TEST] %s\n", details);
        showProgress(true);
        return;
      }
      // millis() again, not `now`: the extrapolation above takes ~0.1-0.2 s, and the opening time is counted from this instant.
      openRelease(nextP1, millis());
      showProgress(true);
    }
  }
  if (stage != VT_IDLE) showProgress(false);
}

// ----- Page: phi per level and opening -----
String ventingTestPhiTableHtml(uint8_t index) {
  VentTestRecord *r = new (std::nothrow) VentTestRecord;
  if (!r) return String();
  std::unique_ptr<VentTestRecord> owner(r);
  if (!readRecord(index, *r) || r->count == 0) return String();
  static const float columns[] = {2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 8.0f};
  constexpr uint8_t COLUMNS = sizeof(columns) / sizeof(columns[0]);
  // Column COLUMNS: the steps; COLUMNS + 1: the phi openings (tests since 05/12/2026).
  const bool phiOpenings = r->flags & VT_FLAG_PHI_OPENINGS;
  String html = "<table style='font-size:0.85em'><tr><th>Stage</th><th>Level</th><th>P bar</th>";
  if (phiOpenings) html += "<th>phi (P close)</th>";
  for (const float c : columns) html += "<th>" + String(c, 0) + " s</th>";
  html += "<th>Step</th></tr>";
  for (uint8_t level = 0; level < VT_MAX_LEVELS; ++level) {
    float sum[COLUMNS + 2] = {}, pSum = 0.0f, pCloseSum = 0.0f;
    uint8_t n[COLUMNS + 2] = {}, pN = 0, stageOf = 0;
    bool inFit[COLUMNS + 2] = {};
    for (uint8_t i = 0; i < r->count; ++i) {
      const VentReleaseRaw &x = r->rel[i];
      if (x.level != level) continue;
      stageOf = x.stage;
      bool selected = false;
      const float phi = phiOfRelease(*r, i, selected);
      if (releaseKind(x) == VT_KIND_LEVEL) { pSum += 0.5f * (x.p1 + x.p2); ++pN; }
      int col = -1;
      if (releaseKind(x) == VT_KIND_STEP) col = COLUMNS;
      else if (releaseKind(x) == VT_KIND_PHI) {
        col = COLUMNS + 1;
        if (isfinite(phi)) pCloseSum += x.pClose;
      } else
        for (uint8_t c = 0; c < COLUMNS; ++c)
          if (fabsf(x.requested - columns[c]) < 0.01f) col = c;
      if (col < 0 || !isfinite(phi)) continue;
      sum[col] += phi;
      ++n[col];
      inFit[col] = inFit[col] || selected;
    }
    if (!pN) continue;
    html += "<tr><td>" + String(stageOf) + "</td><td>" + String(level + 1) + "</td><td>" + String(pSum / pN, 2) + "</td>";
    if (phiOpenings) {
      const uint8_t c = COLUMNS + 1;
      const String value = n[c] ? String(sum[c] / n[c], 2) + " (" + String(pCloseSum / n[c], 2) + ", " + String(n[c]) + ")"
                                : String("-");
      html += "<td>" + (n[c] && !inFit[c] ? "<i>" + value + "</i>" : value) + "</td>";
    }
    for (uint8_t c = 0; c <= COLUMNS; ++c) {
      const String value = n[c] ? String(sum[c] / n[c], 2) : String("-");
      html += "<td>" + (n[c] && !inFit[c] ? "<i>" + value + "</i>" : value) + "</td>";
    }
    html += "</tr>";
  }
  html += phiOpenings
      ? "</table><small>phi = (n - 1) / (1.40 - 1) of each release (mean of the two 2 s); phi openings: mean (P close, "
        "count). The fit uses the phi openings only; italics: not in the fit.</small>"
      : "</table><small>phi = (n - 1) / (1.40 - 1) of each release (mean of the two 2 s); italics: not in the fit "
        "(first release of a stage, level at or below 0.35 bar, or the steps).</small>";
  return html;
}

// ----- CSV -----
static void csvNumber(String &line, float value, uint8_t decimals) {
  if (isfinite(value)) {
    String text(value, (unsigned int)decimals);
    text.replace(".", ",");
    line += text;
  }
  line += ';';
}

struct VentCsvExport {
  int16_t testIndex;     // next test (history index)
  int16_t lastTest;      // last test to export
  uint8_t releaseIndex;  // next release of the current test
  bool headerSent;
  bool loaded;
  bool live;             // the running test (a copy of its finished releases)
  String pending;        // the row being sent: a row longer than the space the server offers goes in several calls
  size_t pendingPos = 0;
  VentTestRecord record;
};

static bool appendCsvRow(VentCsvExport &e, String &line) {
  const VentTestRecord &r = e.record;
  const VentReleaseRaw &x = r.rel[e.releaseIndex];
  char date[24];
  formatLocalEpochISO(r.epoch, date, sizeof(date));
  line = "";
  line += (e.live ? String("current") : String(e.testIndex)) + ';' + date + ';' + String(r.epoch) + ';' + String(r.batch) + ';' +
          ventingTestLabelName(r.label) + ';' + (r.co2 ? "CO2" : "air") + ';';
  csvNumber(line, r.volume, 3);
  csvNumber(line, r.patm, 5);
  line += String(atmosphericPressureSourceLabel(r.patmSource)) + ';';
  line += String(r.firmware) + ';' + String(e.releaseIndex + 1) + ';' + String(x.level + 1) + ';' +
          (releaseKind(x) == VT_KIND_STEP ? "step" : releaseKind(x) == VT_KIND_PHI ? "phi" : "level") + ';';
  csvNumber(line, x.requested, 2);
  csvNumber(line, x.seconds, 4);
  csvNumber(line, x.p1, 6);
  csvNumber(line, x.pClose, 6);
  csvNumber(line, x.p2, 6);
  csvNumber(line, x.pInf, 6);
  csvNumber(line, x.tauSeconds, 1);
  csvNumber(line, 1000.0f * x.ampBar, 2);
  csvNumber(line, 1000.0f * x.endSlope, 3);
  csvNumber(line, x.tempEndK, 2);
  csvNumber(line, x.tempK, 2);
  csvNumber(line, x.ambientC, 2);
  csvNumber(line, x.waitSeconds, 1);
  line += (x.kind & VT_KIND_UNSETTLED ? "no" : "yes");
  line += ';';
  csvNumber(line, 1000.0f * x.p1Noise, 4);
  csvNumber(line, 1000.0f * x.p2Noise, 4);
  csvNumber(line, x.ambientEndC, 2);
  if (x.ambientAgeS != VT_AGE_NONE) line += String(x.ambientAgeS);
  line += ';';
  const int same = sameAmbientReading(r, e.releaseIndex);
  line += same < 0 ? "" : (same ? "yes" : "no");
  line += ';';
  // The sigmas of the chi-square, computed from what is stored.
  csvNumber(line, 1000.0f * fmaxf(isfinite(x.p1Noise) ? x.p1Noise : 0.0f, VT_NOISE_FLOOR_BAR), 4);
  csvNumber(line, 1000.0f * fmaxf(isfinite(x.p2Noise) ? x.p2Noise : 0.0f, VT_NOISE_FLOOR_BAR), 4);
  csvNumber(line, 1000.0f * zeroSigmaBar(r, e.releaseIndex), 4);
  csvNumber(line, 1000.0f * x.pinfPredicted, 1);
  csvNumber(line, r.fitted ? r.curve.k : NAN, 4);
  csvNumber(line, r.fitted ? r.curve.beta : NAN, 5);
  csvNumber(line, r.shapeRmsPercent, 3);
  csvNumber(line, r.chiSquare, 3);
  csvNumber(line, r.driftPercent, 3);
  csvNumber(line, r.driftSePercent, 3);
  for (uint8_t i = 0; i < 3; ++i) csvNumber(line, 100.0f * r.vsReference[i], 3);
  csvNumber(line, r.settleMbar, 2);
  csvNumber(line, r.chiSquareWhite, 3);
  csvNumber(line, r.chiSquareNoSettle, 3);
  csvNumber(line, r.chiSquareNoZero, 3);
  csvNumber(line, r.pinfCorrelation, 3);
  line += r.zeroCompensated ? "on;" : "off;";
  csvNumber(line, r.zeroCompensated ? r.zeroSlope : NAN, 3);
  csvNumber(line, r.zeroSlopeError, 4);
  line += r.zeroSeSource == VT_ZERO_SE_STORED ? "stored" : r.zeroSeSource == VT_ZERO_SE_FRACTION ? "10pct" : "";
  line += ';';
  // Two stages and the post-relief exponent (docs/venting-test.md, section 2).
  line += String(x.stage) + ';';
  if (x.closeDelayMs) line += String(x.closeDelayMs);
  line += ';';
  bool selected = false;
  const float phi = phiOfRelease(r, e.releaseIndex, selected);
  const double gamma = r.co2 ? VentModel::GAMMA_CO2 : VentModel::GAMMA_AIR;
  csvNumber(line, isfinite(phi) ? float(1.0 + (gamma - 1.0) * phi) : NAN, 4);
  csvNumber(line, phi, 4);
  line += selected ? "yes;" : "no;";
  const bool phiOk = r.phiFitted != 0;
  csvNumber(line, phiOk ? r.phi.a : NAN, 5);
  csvNumber(line, phiOk ? r.phi.b : NAN, 5);
  csvNumber(line, phiOk ? r.phi.c : NAN, 5);
  csvNumber(line, phiOk ? r.phi.seA : NAN, 5);
  csvNumber(line, phiOk ? r.phi.seB : NAN, 5);
  csvNumber(line, phiOk ? r.phi.seC : NAN, 5);
  csvNumber(line, phiOk ? r.phi.rms : NAN, 4);
  if (phiOk) line += String(r.phi.count);
  line += ';';
  csvNumber(line, phiOk ? r.phi.pMin : NAN, 4);
  csvNumber(line, phiOk ? r.phi.pMax : NAN, 4);
  csvNumber(line, phiOk ? r.phi.tMin : NAN, 3);
  csvNumber(line, phiOk ? r.phi.tMax : NAN, 3);
  if (phiOk && r.phi.delayMs) line += String(r.phi.delayMs);
  line += ';';
  line += String(r.skippedExtras) + ';';
  // Long wait after this release (docs/venting-test.md, sections 6 and 8): the means 3, 5 and 7 min after closing,
  // the slope of the last 2 min and the temperatures at the end (the next P1 is the 7 min reading); empty when the
  // wait was not long. long_wait: every wait long (the tests of 04/12/2026).
  line += (r.flags & VT_FLAG_LONG_WAITS) ? "yes;" : "no;";
  const VentLongRaw l = x.lng;
  for (uint8_t k = 0; k < VT_LONG_CHECKS; ++k) csvNumber(line, l.p[k], 6);
  csvNumber(line, 1000.0f * l.slope, 3);
  csvNumber(line, l.ambientEndC, 2);
  csvNumber(line, l.tempEndK, 2);
  line += String(r.skippedPhi) + ';';
  line.remove(line.length() - 1);
  line += '\n';
  return true;
}

void handleVentingTestCSV(AsyncWebServerRequest *request) {
  const String which = request->hasParam("test") ? request->getParam("test")->value() : "0";
  const uint8_t count = ventingTestHistoryCount();
  // Freed with the response, also when the client disconnects.
  std::shared_ptr<VentCsvExport> e(new (std::nothrow) VentCsvExport);
  if (!e) {
    request->send(500, "text/plain", "Out of memory");
    return;
  }
  e->live = false;
  String fileName;
  if (which == "current") {
    if (!copyRunningTest(e->record)) {
      request->send(404, "text/plain", "No venting test is running");
      return;
    }
    // Only finished releases; the fit columns do not exist yet.
    e->live = true;
    e->record.fitted = 0;
    e->record.shapeRmsPercent = e->record.chiSquare = NAN;
    e->record.chiSquareWhite = e->record.chiSquareNoSettle = e->record.chiSquareNoZero = NAN;
    e->record.pinfCorrelation = e->record.settleMbar = NAN;
    e->record.driftPercent = e->record.driftSePercent = NAN;
    e->record.phiFitted = 0;
    for (uint8_t i = 0; i < 3; ++i) e->record.vsReference[i] = e->record.vsSaved[i] = NAN;
    fileName = calibrationFileName("Venting", e->record.epoch, true);
  } else if (count == 0) {
    request->send(404, "text/plain", "No venting test in the history");
    return;
  }
  if (e->live) {
    e->testIndex = e->lastTest = 0;
  } else {
    e->testIndex = which == "all" ? count - 1 : (int16_t)constrain(which.toInt(), 0, count - 1);
    e->lastTest = which == "all" ? 0 : e->testIndex; // oldest first when exporting all
    if (which == "all") {
      fileName = calibrationFileName("VentingHistory", NTPEpoch(), false);
    } else {
      fileName = calibrationFileName("Venting", readRecord((uint8_t)e->testIndex, e->record) ? e->record.epoch : 0, false);
    }
  }
  e->releaseIndex = 0;
  e->headerSent = false;
  e->loaded = e->live;
  AsyncWebServerResponse *response = request->beginChunkedResponse("text/csv",
      [e](uint8_t *buffer, size_t maxLen, size_t index) -> size_t {
        (void)index;
        size_t len = 0;
        // Returning 0 ends the response, so a row is never held back for lack of space (a download over a slow link lost the
        // last rows of a test that way): it is sent in as many pieces as the server asks for.
        while (len < maxLen) {
          if (e->pendingPos >= e->pending.length()) {
            e->pending = "";
            e->pendingPos = 0;
            if (!e->headerSent) {
              e->pending = "test;date_time;epoch;batch;label;gas;volume_L;patm_bar;patm_source;"
                           "firmware;release;level;kind;t_requested_s;t_real_s;P1_bar;P_close_bar;P2_bar;Pinf_bar;Pinf_tau_s;Pinf_amp_mbar;end_slope_mbar_min;temp_end_K;temp_ferm_K;temp_amb_C;wait_s;settled;"
                           "P1_noise_mbar;P2_noise_mbar;"
                           "Tamb_end_C;Tamb_age_s;Tamb_same_reading;sigma_mean1_mbar;sigma_mean2_mbar;sigma_zero_mbar;"
                           "pinf_pred_residual_ms;"
                           "fit_K_s;fit_beta;shape_rms_pct;chi2_reduced;drift_pct;drift_se_pct;"
                           "vs_ref_1_8_pct;vs_ref_1_2_pct;vs_ref_0_8_pct;"
                           "settle_const_mbar;chi2_reduced_white;chi2_no_settle;chi2_no_zero;pinf_residual_corr;"
                           "zero_comp;zero_slope_mbar_C;zero_slope_se;zero_slope_se_source;"
                           "stage;close_delay_ms;n_release;phi_release;phi_in_fit;"
                           "phi_a;phi_b_per_bar;phi_c_per_s;phi_se_a;phi_se_b;phi_se_c;phi_rms;phi_count;"
                           "phi_P_min_bar;phi_P_max_bar;phi_t_min_s;phi_t_max_s;phi_delay_ms;skipped_extras;"
                           "long_wait;P_3min_bar;P_5min_bar;P_7min_bar;slope_7min_mbar_min;Tamb_7min_C;temp_ferm_7min_K;skipped_phi\n";
              e->headerSent = true;
            } else {
              bool row = false;
              while (e->testIndex >= e->lastTest) {
                if (!e->loaded) {
                  if (!readRecord((uint8_t)e->testIndex, e->record)) e->record.count = 0;
                  e->loaded = true;
                  e->releaseIndex = 0;
                }
                if (e->releaseIndex >= e->record.count || e->releaseIndex >= VT_MAX_RELEASES) {
                  --e->testIndex;
                  e->loaded = false;
                  continue;
                }
                appendCsvRow(*e, e->pending);
                ++e->releaseIndex;
                row = true;
                break;
              }
              if (!row) break; // all the tests are sent
            }
          }
          const size_t chunk = min(maxLen - len, e->pending.length() - e->pendingPos);
          memcpy(buffer + len, e->pending.c_str() + e->pendingPos, chunk);
          e->pendingPos += chunk;
          len += chunk;
        }
        return len;
      });
  response->addHeader("Content-Disposition", "attachment; filename=\"" + fileName + "\"");
  request->send(response);
}
