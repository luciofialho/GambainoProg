#include <Arduino.h>
#include <math.h>
#include <algorithm>
#include "PovotoFilesystem.h"
#include "Feedback.h"
#include "FeedbackMath.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "PressureControl.h"
#include "PovotoTasks.h"
#include "GambainoCommon.h"
#include "CalibrationEvents.h"
#include "TemperatureControl.h"
#include "datalog.h"
#include "PovotoPages.h"

unsigned long int NTPEpoch(); // IOTK_NTP (not #included: see AtmosphericPressure.cpp)

// docs/feedback.md
using namespace FeedbackMath;

// 2 (2026-12-02): the measured exponent per pressure band with the predicted one (an older record is not read).
// 3 (2026-12-05): the apparent headspace per pressure band (an older record is not read).
static constexpr uint8_t FEEDBACK_STORE_VERSION = 3;
// Pressure bands of the exponent diagnostic (gauge bar, upper limits; the last one is open).
static const float BAND_LIMITS[] = {0.45f, 0.75f, 1.25f};
static constexpr uint8_t BANDS = 4, BAND_RING = 16;
static const char *const BAND_NAMES[BANDS] = {"below 0.45", "0.45-0.75", "0.75-1.25", "from 1.25"};
static constexpr uint8_t LEAK_NO_DATA = 0, LEAK_OK = 1, LEAK_POSSIBLE = 2;
static constexpr unsigned long SAVE_INTERVAL_MS = 3600000UL;
static unsigned long leakSampleMs() { return debugging ? 5000UL : 30000UL; }
static unsigned long leakWindowMs() { return debugging ? 300000UL : 3600000UL; }
static unsigned long ventSettleMs() { return debugging ? 60000UL : 180000UL; }
// After a task (its nucleation rest included), a set point change, a mode change or a boot.
static unsigned long eventSettleMs() {
  if (debugging) return 120000UL;
  return (unsigned long)max(FMTData.nucleationWindow, 30) * 60000UL;
}
// Temperature stable for at least this long; in Conditioning the dissolution of the CO2 in the cold beer
// also lowers the pressure, for hours after the temperature settles.
static uint32_t temperatureStableSeconds() {
  if (debugging) return 300UL;
  return SetPointData.mode == MODE_CONDITIONING ? 6UL * 3600UL : 2UL * 3600UL;
}

struct FeedbackStore_t {
  uint8_t version;
  double keptProduct;          // product of the moles kept by each vent of the batch
  float exponents[RING];       // measured exponents that passed the filters, newest at exponentNext - 1
  uint8_t exponentCount, exponentNext;
  float ratios[RING];          // fermenter side / flow of the vents where the check applied
  uint8_t ratioCount, ratioNext;
  float lastExponent, lastRatio, lastApparent, lastAirFraction;
  uint8_t leakState;           // LEAK_*
  uint8_t leakRun;             // consecutive windows that looked like a gas loss
  float leakSlope, leakSigma;  // mbar/min, last completed window
  uint32_t leakWindowEpoch;    // local NTP epoch at its end (0 = none)
  uint16_t leakWindows;        // completed windows in the batch
  // Measured exponent and the one the venting test predicted for the same vent, per pressure band.
  float bandMeasured[BANDS][BAND_RING], bandPredicted[BANDS][BAND_RING];
  uint8_t bandCount[BANDS], bandNext[BANDS];
  // Apparent headspace of the counted vents per pressure band (L): shifted by the dump, cleared by a Liquid task
  // or an addition. Equal bands = the exponent in use holds at every pressure (docs/feedback.md, section 1).
  float bandHeadspace[BANDS][BAND_RING];
  uint8_t bandHsCount[BANDS], bandHsNext[BANDS];
} __attribute__((packed));

static FeedbackStore_t defaultStore() {
  FeedbackStore_t s = {};
  s.version = FEEDBACK_STORE_VERSION;
  s.keptProduct = 1.0;
  s.lastExponent = s.lastRatio = s.lastApparent = s.lastAirFraction = NAN;
  s.leakSlope = s.leakSigma = NAN;
  return s;
}

static FeedbackStore_t store = defaultStore();
static bool dirty = false;
static unsigned long lastSaveMillis = 0;
// Relief whose exponent may enter the ring when the next one opens (0 = none).
static uint32_t eligibleRelief = 0;
// Leak window (RAM only: a boot starts a new one).
static LeakFit leakFit;
static unsigned long leakWindowStart = 0; // 0 = no window
static unsigned long lastLeakSample = 0;
static bool eventSeen = false;
static unsigned long lastEventMillis = 0, lastVentMillis = 0;
static const char *leakWaiting = "boot";

// Record file /store/feedback.bin (PovotoFilesystem.h).
static const char FEEDBACK_RECORD[] = "feedback.bin";

bool readFeedbackFromNIV() {
  FeedbackStore_t loaded = defaultStore();
  if (!readDataRecord(FEEDBACK_RECORD, &loaded, sizeof(loaded)) || loaded.version != FEEDBACK_STORE_VERSION)
    return false;
  if (loaded.exponentCount > RING || loaded.exponentNext >= RING || loaded.ratioCount > RING || loaded.ratioNext >= RING)
    return false;
  for (uint8_t b = 0; b < BANDS; ++b)
    if (loaded.bandCount[b] > BAND_RING || loaded.bandNext[b] >= BAND_RING || loaded.bandHsCount[b] > BAND_RING ||
        loaded.bandHsNext[b] >= BAND_RING)
      return false;
  store = loaded;
  return true;
}

bool writeFeedbackToNIV() {
  const bool saved = writeDataRecord(FEEDBACK_RECORD, &store, sizeof(store));
  if (!saved) Serial.println("Feedback: save to the record file failed");
  dirty = !saved;
  lastSaveMillis = millis();
  return noteStorageWrite(saved, "feedback");
}

static void push(float *ring, uint8_t &count, uint8_t &next, float value) {
  ring[next] = value;
  next = (next + 1) % RING;
  if (count < RING) ++count;
}

static uint8_t bandOf(float pOnGauge) {
  uint8_t b = 0;
  while (b < BANDS - 1 && pOnGauge >= BAND_LIMITS[b]) ++b;
  return b;
}

static void resetLeakWindow() {
  leakWindowStart = 0;
  leakFit.clear();
}

void feedbackFactoryReset() {
  store = defaultStore();
  dirty = false;
  eligibleRelief = 0;
  resetLeakWindow();
}

void feedbackResetForNewBatch() {
  feedbackFactoryReset();
  writeFeedbackToNIV();
}

// Gas at the start of the batch: air only, at the start pressure and temperature of the batch.
static double startAbs() {
  const float p = BatchData.startPressure;
  return (isfinite(p) && p >= 0.0f && p < 4.0f ? p : 0.0f) + Patm;
}

static double startKelvin() {
  const float t = BatchData.startTemperature;
  return (isfinite(t) && t > -5.0f && t < 60.0f ? t : 20.0f) + 273.15;
}

void feedbackVent(const FeedbackVent &vent) {
  store.keptProduct *= ventKeptFraction(vent.pOnGauge, vent.pAfterGauge, Patm, vent.gasKelvin);
  const float now = isfinite(vent.pAfterGauge) ? vent.pAfterGauge : vent.pOnGauge;
  const double air = airFraction(store.keptProduct, startAbs(), startKelvin(), now + Patm, vent.gasKelvin);
  store.lastAirFraction = float(air);
  eligibleRelief = vent.counted && air < AIR_FRACTION_LIMIT && taskWindowType == 0 ? vent.reliefNumber : 0;
  if (vent.ratioEvaluated && isfinite(vent.ratio)) {
    push(store.ratios, store.ratioCount, store.ratioNext, vent.ratio);
    store.lastRatio = vent.ratio;
  }
  if (isfinite(vent.apparentHeadspace)) store.lastApparent = vent.apparentHeadspace;
  // Headspace per band: the vents that feed the 24-hour average, without air (its gamma is another).
  if (vent.counted && air < AIR_FRACTION_LIMIT && isfinite(vent.pOnGauge) && isfinite(vent.apparentHeadspace) &&
      vent.apparentHeadspace > 0.0f && vent.apparentHeadspace < FMTData.FMTVolume) {
    const uint8_t b = bandOf(vent.pOnGauge);
    store.bandHeadspace[b][store.bandHsNext[b]] = vent.apparentHeadspace;
    store.bandHsNext[b] = (store.bandHsNext[b] + 1) % BAND_RING;
    if (store.bandHsCount[b] < BAND_RING) ++store.bandHsCount[b];
  }
  dirty = true;
}

void feedbackHeadspaceShift(float deltaL) {
  if (!isfinite(deltaL)) return;
  for (uint8_t b = 0; b < BANDS; ++b)
    for (uint8_t i = 0; i < store.bandHsCount[b]; ++i) store.bandHeadspace[b][i] += deltaL;
  dirty = true;
}

void feedbackHeadspaceClear() {
  memset(store.bandHeadspace, 0, sizeof(store.bandHeadspace));
  memset(store.bandHsCount, 0, sizeof(store.bandHsCount));
  memset(store.bandHsNext, 0, sizeof(store.bandHsNext));
  dirty = true;
}

void feedbackExponent(float exponent, float rmseBar, uint32_t sourceRelief, float predicted, float pOnGauge) {
  const bool valid = sourceRelief != 0 && sourceRelief == eligibleRelief && taskWindowType == 0 &&
      isfinite(exponent) && isfinite(rmseBar) && rmseBar <= EXPONENT_RMSE_LIMIT;
  eligibleRelief = 0;
  if (!valid) return;
  push(store.exponents, store.exponentCount, store.exponentNext, exponent);
  store.lastExponent = exponent;
  if (isfinite(predicted) && isfinite(pOnGauge)) {
    const uint8_t b = bandOf(pOnGauge);
    const uint8_t slot = store.bandNext[b];
    store.bandMeasured[b][slot] = exponent;
    store.bandPredicted[b][slot] = predicted;
    store.bandNext[b] = (slot + 1) % BAND_RING;
    if (store.bandCount[b] < BAND_RING) ++store.bandCount[b];
  }
  dirty = true;
}

static float gasKelvinOrNan() {
  const float t = gasTemperature();
  return isfinite(t) && t != NOTaTEMP && t > -20.0f && t < 60.0f ? t + 273.15f : NAN;
}

// nullptr when a leak window may run now; otherwise why not. Disturbances restart the settling.
static const char *leakBlocked(unsigned long now) {
  const uint8_t mode = SetPointData.mode;
  const char *event = nullptr;
  if (mode != MODE_FERMENTING && mode != MODE_CONDITIONING) event = "mode";
  else if (calibrationRoutineActive()) event = "calibration routine";
  else if (!pressureReadingValid() || pressureSensorAlarmActive()) event = "pressure sensor";
  else if (taskWindowType != 0) event = "task";
  else if (mode == MODE_FERMENTING && (CountersData.pressState == TEMP_STATE_CHANGING_DIRECT ||
                                       CountersData.pressState == TEMP_STATE_CHANGING_SLOW))
    event = "pressure set point changing";
  if (event) {
    eventSeen = true;
    lastEventMillis = now;
    return event;
  }
  if (inTheMiddleOfRelief() || ControlData.transferValve || ControlData.transferOverride == VALVE_OVERRIDE_OPEN) {
    lastVentMillis = now;
    return "vent";
  }
  if (now - lastEventMillis < eventSettleMs()) return "settling after a task, set point, mode or boot";
  if (lastVentMillis && now - lastVentMillis < ventSettleMs()) return "settling after a vent";
  if (!isfinite(gasKelvinOrNan())) return "gas temperature";
  if (CountersData.tempState != TEMP_STATE_STABLE || CountersData.tempStableSince == 0) return "temperature not stable";
  const uint32_t epoch = NTPEpoch();
  if (epoch == 0) return "no NTP time";
  if (epoch < CountersData.tempStableSince + temperatureStableSeconds()) return "temperature stable for too short";
  return nullptr;
}

static void evaluateLeakWindow() {
  double slope, sigma;
  if (!leakFit.slope(slope, sigma)) return;
  store.leakSlope = float(slope);
  store.leakSigma = float(sigma);
  store.leakWindowEpoch = NTPEpoch();
  if (store.leakWindows < 0xFFFF) ++store.leakWindows;
  if (leakLike(slope, sigma)) {
    if (store.leakRun < 0xFF) ++store.leakRun;
    if (store.leakRun >= LEAK_WINDOWS) store.leakState = LEAK_POSSIBLE;
  } else {
    store.leakRun = 0;
    store.leakState = LEAK_OK;
  }
  dirty = true;
}

static void processLeakWindow(unsigned long now) {
  const char *blocked = leakBlocked(now);
  if (blocked) {
    leakWaiting = blocked;
    if (leakWindowStart) resetLeakWindow();
    if (store.leakRun) { // only consecutive undisturbed windows count
      store.leakRun = 0;
      dirty = true;
    }
    return;
  }
  leakWaiting = "";
  if (inPressureNoiseWindow() || (lastLeakSample && now - lastLeakSample < leakSampleMs())) return;
  lastLeakSample = now;
  if (!leakWindowStart) {
    leakFit.clear();
    leakWindowStart = now;
  }
  leakFit.add((now - leakWindowStart) / 60000.0, ControlData.pressure + Patm, gasKelvinOrNan());
  if (now - leakWindowStart >= leakWindowMs() && leakFit.n >= 0.8 * leakWindowMs() / leakSampleMs()) {
    evaluateLeakWindow();
    resetLeakWindow();
  }
}

void processFeedback() {
  const unsigned long now = millis();
  if (!eventSeen) { // the boot counts as a disturbance
    eventSeen = true;
    lastEventMillis = now;
  }
  if (taskWindowType != 0) eligibleRelief = 0; // a task between two vents spoils the recovery
  processLeakWindow(now);
  if (dirty && now - lastSaveMillis >= SAVE_INTERVAL_MS) writeFeedbackToNIV();
}

// ----- Page -----

static String num(float v, int d) { return isfinite(v) ? String(v, d) : String("n/a"); }

static float exponentMedian() { return median(store.exponents, store.exponentCount); }

// Last nucleation estimate: false without one with a finite window.
// One nucleation-estimate event: the window (0 = none) and the quality.
static void parseNucleationEstimate(const String &details, int &minutes, String &quality) {
  minutes = 0;
  quality = "";
  const int w = details.indexOf("EstimatedWindowMin=");
  const int q = details.indexOf("Quality=");
  if (q >= 0) {
    int end = q + strlen("Quality=");
    while (end < (int)details.length() && details[end] != ',' && details[end] != '(') ++end;
    quality = details.substring(q + strlen("Quality="), end);
    quality.trim();
  }
  if (w < 0) return;
  const int start = w + strlen("EstimatedWindowMin=");
  if (start < (int)details.length() && isDigit(details[start])) minutes = details.substring(start).toInt();
}

static bool lastNucleationEstimate(String &when, int &minutes, String &quality) {
  String details;
  if (!lastCalibrationEventOfType("nucleation-estimate", when, details)) return false;
  parseNucleationEstimate(details, minutes, quality);
  return true;
}

// Median of the last NUCLEATION_MEDIAN_MAX estimates with quality ok (in the events file, across
// batches); count = how many entered it.
static constexpr uint8_t NUCLEATION_MEDIAN_MIN = 3, NUCLEATION_MEDIAN_MAX = 5;
static int nucleationMedian(uint8_t &count) {
  float windows[NUCLEATION_MEDIAN_MAX];
  count = 0;
  forEachCalibrationEventOfType("nucleation-estimate", [&](const String &, const String &details) {
    int minutes;
    String quality;
    parseNucleationEstimate(details, minutes, quality);
    if (quality == "ok" && minutes > 0) windows[count++] = minutes;
    return count < NUCLEATION_MEDIAN_MAX;
  });
  return count ? (int)lroundf(median(windows, count)) : 0;
}

static bool nucleationUsable(int minutes, uint8_t count) {
  return count >= NUCLEATION_MEDIAN_MIN && minutes > 0 && minutes != FMTData.nucleationWindow;
}

static String useButton(const char *action, const char *label) {
  return String("<form action='/calibration/feedback/") + action + "' method='POST' style='display:inline'>"
         "<button class='btn-use'>" + label + "</button></form>";
}

String feedbackTabHtml() {
  String html = "<h2>Polytropic exponent</h2><p>In use: " +
      String(VentModel::validPhiTable(FMTData.ventPhi) ? "the phi table of the venting test" : "the reserve ") +
      (VentModel::validPhiTable(FMTData.ventPhi) ? String() : num(FMTData.FMTEffectiveVentingExponent, 3)) +
      " (Calibration, Vent tab). Measured after the vents (parabola after 3 min, diagnostic only): median " +
      num(exponentMedian(), 3) + " of " + String(store.exponentCount) + " vents, last " + num(store.lastExponent, 3) +
      ". Air in the headspace " + num(100.0f * store.lastAirFraction, 1) + "%.</p>";
  html += "<table style='font-size:0.9em'><tr><th>P bar</th><th>Vents</th><th>Measured median (IQR)</th>"
          "<th>Predicted median</th></tr>";
  for (uint8_t b = 0; b < BANDS; ++b) {
    const uint8_t n = store.bandCount[b];
    html += String("<tr><td>") + BAND_NAMES[b] + "</td><td>" + String(n) + "</td><td>";
    if (n) {
      float sorted[BAND_RING];
      memcpy(sorted, store.bandMeasured[b], n * sizeof(float));
      std::sort(sorted, sorted + n);
      const float q1 = sorted[(n - 1) / 4], q3 = sorted[(3 * (n - 1) + 3) / 4];
      html += num(median(store.bandMeasured[b], n), 3) + " (" + num(q1, 3) + "-" + num(q3, 3) + ")</td><td>" +
              num(median(store.bandPredicted[b], n), 3);
    } else {
      html += "-</td><td>-";
    }
    html += "</td></tr>";
  }
  html += "</table><p><small>Only vents with the measured exponent of the venting test in use (the parabola also sees the "
          "CO2 of the beer).</small></p>";

  html += "<hr><h2>Nucleation window</h2><p>Configured " + String(FMTData.nucleationWindow) + " min. ";
  String when, quality;
  int minutes = 0;
  if (lastNucleationEstimate(when, minutes, quality)) {
    html += "Last estimate (" + when + "): " + (minutes > 0 ? String(minutes) + " min" : String("n/a")) + ", " +
            quality + ". ";
    uint8_t count = 0;
    const int med = nucleationMedian(count);
    if (count) html += "Median of the last " + String(count) + " ok: " + String(med) + " min.";
    html += "</p>";
    if (count < NUCLEATION_MEDIAN_MIN)
      html += "<p>Use: after " + String(NUCLEATION_MEDIAN_MIN) + " ok estimates.</p>";
    else if (nucleationUsable(med, count))
      html += "<p>" + useButton("nucleation", ("Use " + String(med) + " min").c_str()) + "</p>";
  } else {
    html += "No estimate.</p>";
  }

  const DailyHeadspaceLogData daily = getDailyHeadspaceLogData();
  html += "<hr><h2>Vent</h2><p>Fermenter side / flow: median " + num(median(store.ratios, store.ratioCount), 3) + " of " +
          String(store.ratioCount) + " vents, last " + num(store.lastRatio, 3) + ".<br>Apparent headspace: last " +
          num(store.lastApparent, 2) + " L, 24 h " + num(daily.daily, 2) + " L (" + daily.state + ", " +
          String(daily.hours) + " h), EMA " + num(daily.ema, 2) + " L.</p>";
  html += "<table style='font-size:0.9em'><tr><th>P bar</th><th>Vents</th><th>Headspace median L (IQR)</th>"
          "<th>Step from the band below L</th></tr>";
  float below = NAN;
  for (uint8_t b = 0; b < BANDS; ++b) {
    const uint8_t n = store.bandHsCount[b];
    html += String("<tr><td>") + BAND_NAMES[b] + "</td><td>" + String(n) + "</td><td>";
    if (n) {
      float sorted[BAND_RING];
      memcpy(sorted, store.bandHeadspace[b], n * sizeof(float));
      std::sort(sorted, sorted + n);
      const float med = median(store.bandHeadspace[b], n);
      html += num(med, 2) + " (" + num(sorted[(n - 1) / 4], 2) + "-" + num(sorted[(3 * (n - 1) + 3) / 4], 2) +
              ")</td><td>" + (isfinite(below) ? (med >= below ? "+" : "") + num(med - below, 2) : String("-"));
      below = med;
    } else {
      html += "-</td><td>-";
    }
    html += "</td></tr>";
  }
  html += "</table><p><small>Last " + String(BAND_RING) + " vents per band, shifted by the dumps. A step between bands "
          "is the error of the exponent in use.</small></p>";

  static const char *const states[] = {"no data", "ok", "<b>possible leak</b>"};
  html += "<hr><h2>Leak</h2><p>" + String(states[store.leakState <= LEAK_POSSIBLE ? store.leakState : 0]) + ". ";
  if (store.leakWindows) {
    char when2[20];
    formatLocalEpochISO(store.leakWindowEpoch, when2, sizeof(when2));
    html += "Last window (" + String(when2[0] ? when2 : "no time") + "): " + num(store.leakSlope, 3) + " &plusmn; " +
            num(store.leakSigma, 3) + " mbar/min; " + String(store.leakWindows) + " windows; " + String(store.leakRun) +
            " of " + String(LEAK_WINDOWS) + " in a row.";
  }
  html += "</p><p>Now: ";
  if (leakWindowStart)
    html += "window " + String((millis() - leakWindowStart) / 60000UL) + " of " + String(leakWindowMs() / 60000UL) + " min.";
  else
    html += String("waiting (") + leakWaiting + ").";
  html += "</p>";
  return html;
}

static void backToTab(AsyncWebServerRequest *request) { request->redirect("/calibration?tab=feedback"); }

void handleFeedbackUseNucleation(AsyncWebServerRequest *request) {
  uint8_t count = 0;
  const int minutes = nucleationMedian(count);
  if (!nucleationUsable(minutes, count)) {
    request->send(409, "text/plain", "The nucleation estimate is not usable now.");
    return;
  }
  const int old = FMTData.nucleationWindow;
  FMTData.nucleationWindow = minutes;
  const uint32_t saveMark = storageFailureCount();
  writeFMTDataToNIV();
  if (sendIfSaveFailed(request, saveMark)) return;
  char details[96];
  snprintf(details, sizeof(details), "%d -> %d min (median of %u ok estimates)", old, minutes, (unsigned)count);
  calibrationEventAppend("nucleation-from-feedback", details);
  backToTab(request);
}
