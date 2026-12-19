#include <Arduino.h>
#include <math.h>
#include "ExpansionTank.h"
#include "PressureWait.h"
#include "PressureControl.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "GambainoCommon.h"
#include "PovotoTasks.h"
#include "VentModel.h"
#include "CalibrationEvents.h"
#include "BuildId.h"
#include "datalog.h"
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

unsigned long int NTPEpoch(); // IOTK_NTP (not #included: see AtmosphericPressure.cpp)

// docs/expansion-tank-volume.md
static constexpr uint8_t TANK_MAX_RELIEFS = 12;
static constexpr float TANK_END_PRESSURE = 0.5f; // the plan goes down to this gauge pressure
static constexpr float TANK_MIN_START_PRESSURE = 0.3f;
static constexpr float TANK_STABLE_SLOPE_BAR_PER_MIN = 0.0003f; // 0.3 mbar/min
static constexpr unsigned long TANK_SLOPE_WINDOW_MS = 120000UL;
static constexpr unsigned long TANK_AVERAGE_MS = 10000UL;
// P2 is logged at these times after the valve opens (pressure, fermenter and ambient temperature)
static constexpr uint8_t TANK_CHECKPOINTS = 6;
static constexpr unsigned long TANK_CHECKPOINT_S[TANK_CHECKPOINTS] = {30, 60, 120, 180, 300, 480};
// P1 is logged at these times after the valve closed (the wait of the fermenter starts then, during the vent of the tank):
// only logged, the calculation uses the P1 at the end of the wait (docs/expansion-tank-volume.md)
static constexpr uint8_t TANK_P1_CHECKPOINTS = 4;
static constexpr unsigned long TANK_P1_CHECKPOINT_S[TANK_P1_CHECKPOINTS] = {60, 120, 180, 300};
// The P1 wait of the first relief counts from the start (the others from the closing of the valve, with at least the
// 3-min vent before): it is longer, the first relief came out 0.3-1 L above the others with the 2-min minimum.
static unsigned long tankWaitMinMs(bool first) { return debugging ? 10000UL : first ? 300000UL : 120000UL; }
// P2 is read at a fixed time after the valve opens; longer waits only accumulate drift. The thermal
// recovery after the opening has a time constant of 45-85 s, plus a slow trend of the gas temperature following the
// room (up to ~0.4 mbar/min, 29/10), so P2 comes from P(t) = P_inf - A exp(-t / tau) + b t fitted to the checkpoints:
// the value at 480 s without the exponential left (docs/expansion-tank-volume.md). The relief is stable if the fit
// exists (a recovery, A > 0), the exponential left at 480 s is at most TANK_OPEN_TAIL_BAR, |b| is at most
// TANK_OPEN_SLOPE_BAR_PER_MIN and the residuals at most TANK_OPEN_RMS_BAR; a falling or erratic curve does not fit and is
// not stable.
static constexpr unsigned long TANK_OPEN_WAIT_MS = 480000UL;
static constexpr float TANK_OPEN_TAIL_BAR = 0.0003f;
static constexpr float TANK_OPEN_SLOPE_BAR_PER_MIN = 0.0005f;
static constexpr float TANK_OPEN_RMS_BAR = 0.001f;
static constexpr float TANK_OPEN_MAX_TAIL_BAR = 0.003f; // a larger tail is not believed: the fit is not used
static constexpr double TANK_FIT_TAU_MAX_S = 150.0;     // longer: confused with the linear trend
// Gas loss: from 60 s after the valve moved (past the dip of the opening and the start of the vent), the pressure only
// recovers or follows the room slowly. A fall of TANK_FALL_BAR below the highest 10-s mean since then aborts the run
// with an alert (13/11, FMT2: 1 bar lost with the valve open).
static constexpr float TANK_FALL_BAR = 0.020f;
static constexpr unsigned long TANK_FALL_AFTER_MS = 60000UL;
static unsigned long tankWaitMaxMs() { return debugging ? 30000UL : 900000UL; }
static unsigned long tankVentMinMs() { return debugging ? 10000UL : 180000UL; }
static constexpr unsigned long TANK_VENT_MAX_MS = 900000UL;

struct TankRelief {
  uint32_t epoch;
  float p1, p2;                  // gauge, settled
  float fermenterK1, fermenterK2;
  float tankK1, tankK2;            // environment (the tank follows it); NAN -> fermenter
  float patm1, patm2;
  float waitP1, waitP2, ventSeconds;
  bool settled1, settled2;       // false: the wait hit its maximum
  float volume;                  // full mole balance
  float simpleVolume;            // V_E (T_F/T_E) P2 / (P1 - P2)
  float cpP[TANK_CHECKPOINTS];   // checkpoints of the P2 wait: 10-s mean pressure (gauge), NAN if not reached
  float cpTf[TANK_CHECKPOINTS], cpTe[TANK_CHECKPOINTS]; // fermenter and ambient temperature, K
  // Lowest reading while the valve is open (each new acquisition, median-filtered, after the
  // solenoid noise window), when it happened (s after opening) and how many were seen.
  float pMin, tMin;
  uint16_t openSamples;
  // Fit of the checkpoints, NAN without one: P2 (bar, the value at 480 s without the exponential), the exponential left
  // at 480 s (bar), its time constant (s), the linear trend (bar/min) and the rms residual (bar)
  float p2Fit, tail, tau, slope, rms;
  float cp1P[TANK_P1_CHECKPOINTS], cp1Tf[TANK_P1_CHECKPOINTS]; // checkpoints of the P1 wait: 10-s mean pressure (gauge) and fermenter temperature (K)
  float cal0Current, calBCurrent, calBBar; // the pressure line in use at the P1 (zero mA, point B mA and bar): documents what the readings mean
  float calDriftMbar; // zero drift taken off the readings at the P1 by the compensation (0 = none)
};
static void clearCheckpoints(TankRelief &k) {
  for (uint8_t i = 0; i < TANK_CHECKPOINTS; ++i) k.cpP[i] = k.cpTf[i] = k.cpTe[i] = NAN;
  for (uint8_t i = 0; i < TANK_P1_CHECKPOINTS; ++i) k.cp1P[i] = k.cp1Tf[i] = NAN;
}
// The P1 checkpoints of the wait in progress (that of the next relief): copied to its record when the wait ends.
static float waitCpP[TANK_P1_CHECKPOINTS], waitCpTf[TANK_P1_CHECKPOINTS];
static void clearWaitCheckpoints() {
  for (uint8_t i = 0; i < TANK_P1_CHECKPOINTS; ++i) waitCpP[i] = waitCpTf[i] = NAN;
}

enum TankStage : uint8_t { TANK_IDLE, TANK_WAIT_P1, TANK_OPEN, TANK_VENTING };
static TankStage stage = TANK_IDLE;
static PressureWait *wait = nullptr;
static TankRelief reliefs[TANK_MAX_RELIEFS];
static uint8_t reliefCount = 0, reliefTarget = 0; // reliefCount: completed (vented); the next one is being filled
static uint8_t reliefShown = 0;  // reliefs with P1, P2 and volume: one more than reliefCount while the tank vents
static float expansionTankVolume = 0.0f;
static uint32_t runEpoch = 0;   // start of the run (CSV name)
// The page (web task) copies the measured reliefs (reliefShown) while the loop works: the
// counts, the start of a run and the vent time of the last relief change under this lock.
// Nothing is written to flash for the copy.
static portMUX_TYPE reliefLock = portMUX_INITIALIZER_UNLOCKED;
struct TankSnapshot {
  TankRelief r[TANK_MAX_RELIEFS];
  uint8_t count, target;
  float tank;
  uint32_t epoch;
};
static void takeSnapshot(TankSnapshot &out) {
  portENTER_CRITICAL(&reliefLock);
  out.count = reliefShown;
  out.target = reliefTarget;
  out.tank = expansionTankVolume;
  out.epoch = runEpoch;
  memcpy(out.r, reliefs, sizeof(TankRelief) * reliefShown);
  portEXIT_CRITICAL(&reliefLock);
}
static bool reliefStable(const TankRelief &k) { return k.settled1 && k.settled2 && isfinite(k.volume); }
static unsigned long stageMillis = 0, ventWaitMs = 0;
static float simulated = NAN;
static char statusText[96] = "Not run";
// Set by the web handler; the loop aborts (the wait buffer is freed in the loop only).
static volatile bool abortRequested = false;
static volatile float waitSlope = NAN; // bar/min of the last 2 min of the wait, NAN until 5 samples
// Gross gas loss (the run was stopped): shown in red on the Calibration page until the next start (the web task copies it).
static char alertText[200] = "";
static portMUX_TYPE alertLock = portMUX_INITIALIZER_UNLOCKED;
static void setAlert(const char *text) {
  portENTER_CRITICAL(&alertLock);
  snprintf(alertText, sizeof(alertText), "%s", text);
  portEXIT_CRITICAL(&alertLock);
  calibrationEventAppend("fermenter-volume-alert", text);
}
String expansionTankAlertText() {
  char copy[sizeof(alertText)];
  portENTER_CRITICAL(&alertLock);
  memcpy(copy, alertText, sizeof(copy));
  portEXIT_CRITICAL(&alertLock);
  return String(copy);
}
// Highest 10-s mean since TANK_FALL_AFTER_MS of the current wait (reset with it), and the elapsed time of the last
// sample checked.
static float fallMax = NAN;
static uint32_t fallChecked = 0;
static void resetWait(unsigned long now) {
  wait->reset(now);
  fallMax = NAN;
  fallChecked = 0;
}

bool expansionTankActive() { return stage != TANK_IDLE; }

static float environmentKelvin() {
  return isfinite(environmentTemp) && environmentTemp != NOTaTEMP && environmentTemp > -20.0f && environmentTemp < 60.0f
      ? environmentTemp + 273.15f : NAN;
}

static void showProgress(bool force) {
  static unsigned long lastShown = 0;
  const unsigned long now = millis();
  if (!force && now - lastShown < 1000UL) return;
  lastShown = now;
  char line1[48], line2[64], line3[64];
  if (stage != TANK_IDLE) {
    snprintf(line1, sizeof(line1), "Fermenter volume: step %u/%u", reliefCount + 1, reliefTarget);
    snprintf(line2, sizeof(line2), "%s %lus",
             stage == TANK_WAIT_P1 ? "Settling P1" : stage == TANK_OPEN ? "Valve open, equalizing" : "Venting the tank",
             (now - stageMillis) / 1000UL);
    snprintf(line3, sizeof(line3), "P: %.4f bar", ControlData.pressure);
  } else {
    snprintf(line1, sizeof(line1), "Fermenter volume: END");
    snprintf(line2, sizeof(line2), "%s", statusText);
    snprintf(line3, sizeof(line3), "Result on the Calibration page");
  }
  showCalibrationPanel(line1, line2, line3);
}

String expansionTankStatusText() {
  if (stage == TANK_IDLE) return String(statusText);
  char text[200];
  const unsigned long elapsed = (millis() - stageMillis) / 1000UL;
  char duration[40]; // the vent has a planned duration; the waits end when the pressure is stable
  if (stage == TANK_VENTING) snprintf(duration, sizeof(duration), "for %lu s (elapsed: %lu s)", ventWaitMs / 1000UL, elapsed);
  else if (stage == TANK_OPEN && !debugging)
    snprintf(duration, sizeof(duration), "for %lu s (P2 read at %lu s)", elapsed, TANK_OPEN_WAIT_MS / 1000UL);
  else snprintf(duration, sizeof(duration), "for %lu s", elapsed);
  int n = snprintf(text, sizeof(text), "Running: step %u of %u (planned), %s %s, pressure %.4f bar", reliefCount + 1,
                   reliefTarget,
                   stage == TANK_WAIT_P1 ? "waiting for a stable P1" : stage == TANK_OPEN ? "valve open, waiting for P2"
                                                                                       : "venting the tank",
                   duration, ControlData.pressure);
  if (stage != TANK_VENTING && (stage != TANK_OPEN || debugging) && n > 0 && n < (int)sizeof(text)) {
    const float slope = waitSlope; // bar/min, the last 2 min
    if (isfinite(slope))
      snprintf(text + n, sizeof(text) - n, ", slope %+.2f mbar/min (limit %.2f)", slope * 1000.0f,
               TANK_STABLE_SLOPE_BAR_PER_MIN * 1000.0f);
  }
  return String(text);
}

static void finish(const char *outcome) {
  routineValve(false);
  stage = TANK_IDLE;
  delete wait;
  wait = nullptr;
  const ExpansionTankResult r = getExpansionTankResult();
  if (r.available) {
    snprintf(statusText, sizeof(statusText), "%s: %.2f L (sd %.2f L, %u of %u reliefs used)", outcome, r.mean, r.sd, r.reliefs,
             r.total);
    char details[160];
    snprintf(details, sizeof(details), "tank %.3f L, %u of %u reliefs used: %.3f L (sd %.3f; simple formula %.3f)%s", expansionTankVolume,
             r.reliefs, r.total, r.mean, r.sd, r.simpleMean, strcmp(outcome, "Completed") ? " (aborted)" : "");
    calibrationEventAppend("fermenter-volume", details);
  } else {
    snprintf(statusText, sizeof(statusText), "%s without a usable relief", outcome);
  }
  showProgress(true);
}

// Web task: only requests it; processExpansionTank() aborts in the main loop.
void abortExpansionTank() {
  if (stage != TANK_IDLE) abortRequested = true;
}

// f = V_F / (V_F + V_E) is the pressure ratio of each relief (the absolute ratio
// is approximated by the gauge one): n = ceil(ln(0.5 / P) / ln f), from 1 to 12.
uint8_t expansionTankPlannedReliefs(float startPressure, float tankVolume) {
  if (!(startPressure > TANK_END_PRESSURE) || !(tankVolume > 0.0f) || !(FMTData.FMTVolume > 0.0f)) return 1;
  const double f = FMTData.FMTVolume / (FMTData.FMTVolume + (double)tankVolume);
  const double n = ceil(log(TANK_END_PRESSURE / startPressure) / log(f));
  return (uint8_t)constrain((int)n, 1, (int)TANK_MAX_RELIEFS);
}

bool startExpansionTank(float volume, char *reason, size_t reasonSize) {
  const char *blocked = nullptr;
  if (SetPointData.mode != MODE_OFF) blocked = "Mode must be OFF";
  else if (taskWindowType != 0 || calibrationRoutineActive() || inTheMiddleOfRelief()) blocked = "Process in progress";
  else if (FMTData.pressureSensorDisabled) blocked = "Pressure sensor disabled";
  else if (!isfinite(ControlData.pressure) || ControlData.pressure < TANK_MIN_START_PRESSURE)
    blocked = "Insufficient pressure (min 0.3 bar)";
  else if (!(volume > 0.5f && volume < 500.0f)) blocked = "Invalid expansion tank volume";
  if (!blocked && !wait) {
    wait = new (std::nothrow) PressureWait;
    if (!wait) blocked = "Out of memory";
  }
  if (blocked) {
    snprintf(reason, reasonSize, "%s", blocked);
    return false;
  }
  portENTER_CRITICAL(&reliefLock);
  expansionTankVolume = volume;
  reliefTarget = expansionTankPlannedReliefs(ControlData.pressure, volume);
  reliefCount = 0;
  reliefShown = 0;
  runEpoch = NTPEpoch();
  portEXIT_CRITICAL(&reliefLock);
  if (FMTData.lastExpTankVolume != volume) { // the next run starts with it
    FMTData.lastExpTankVolume = volume;
    writeFMTDataToNIV();
  }
  routineValve(false); // de-energized: the tank vents through R
  waitSlope = NAN;
  simulated = ControlData.pressure;
  portENTER_CRITICAL(&alertLock);
  alertText[0] = '\0';
  portEXIT_CRITICAL(&alertLock);
  resetWait(millis());
  clearWaitCheckpoints();
  stageMillis = millis();
  abortRequested = false;
  stage = TANK_WAIT_P1;
  snprintf(statusText, sizeof(statusText), "Running");
  showProgress(true);
  return true;
}

// P1: stable when at least the minimum wait (2 min, 5 min on the first relief) has passed and |slope of the last 2 min|
// is below the limit (0.3 mbar/min); at the maximum the wait ends anyway (settled = false).
static bool waitDone(bool &settled) {
  const uint32_t last = wait->lastSampleElapsed();
  settled = false;
  if (wait->count == 0 || last < tankWaitMinMs(reliefCount == 0)) return false;
  const float slope = wait->slopePerMinute(TANK_SLOPE_WINDOW_MS);
  settled = isfinite(slope) && fabsf(slope) < TANK_STABLE_SLOPE_BAR_PER_MIN;
  // Bench boards: the short wait cannot meet the 120-s slope criterion; the simulated
  // pressure has settled by its end (tau 3 s), so it counts as stable.
  if (debugging && last >= tankWaitMaxMs()) settled = true;
  return settled || last >= tankWaitMaxMs();
}

// Solves the 3x3 system m x = v (Cramer); false when singular.
static bool solve3(const double m[3][3], const double v[3], double x[3]) {
  auto det = [](const double a[3][3]) {
    return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
           a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
  };
  const double d = det(m);
  if (!(fabs(d) > 1e-12)) return false;
  for (uint8_t c = 0; c < 3; ++c) {
    double t[3][3];
    for (uint8_t i = 0; i < 3; ++i)
      for (uint8_t j = 0; j < 3; ++j) t[i][j] = j == c ? v[i] : m[i][j];
    x[c] = det(t) / d;
  }
  return true;
}

// P(t) = P_inf - A exp(-t / tau) + b t fitted to the checkpoints (least squares for P_inf, A and b at each tau of a grid
// of 20-150 s, the best tau kept). Only the checkpoints more than TANK_FIT_AFTER_MIN_S after the lowest pressure enter:
// before it the pressure is still falling (FMT2 13/11: minimum at 29-34 s, the 30-s checkpoint below the 60-s one, and
// with it no relief was stable). False when a checkpoint is missing, fewer than 4 are left, or the fit is not a recovery
// (A <= 0, or the exponential left at the last checkpoint above the limit): a falling or erratic curve.
static constexpr float TANK_FIT_AFTER_MIN_S = 15.0f;
static bool fitOpenAsymptote(TankRelief &k) {
  k.p2Fit = k.tail = k.tau = k.slope = k.rms = NAN;
  for (uint8_t i = 0; i < TANK_CHECKPOINTS; ++i)
    if (!isfinite(k.cpP[i])) return false;
  uint8_t first = 0;
  while (first < TANK_CHECKPOINTS && isfinite(k.tMin) && TANK_CHECKPOINT_S[first] <= k.tMin + TANK_FIT_AFTER_MIN_S) ++first;
  const uint8_t used = TANK_CHECKPOINTS - first;
  if (used < 4) return false;
  const double ref = k.cpP[TANK_CHECKPOINTS - 1];
  const double tLast = (double)TANK_CHECKPOINT_S[TANK_CHECKPOINTS - 1];
  double bestSse = INFINITY, best[3] = {NAN, NAN, NAN}, bestTau = NAN;
  for (double tau = 20.0; tau <= TANK_FIT_TAU_MAX_S; tau += 5.0) {
    double m[3][3] = {}, v[3] = {}, x[3];
    for (uint8_t i = first; i < TANK_CHECKPOINTS; ++i) {
      // mbar around the last checkpoint; basis 1, exp(-t/tau), t in minutes
      const double f[3] = {1.0, exp(-(double)TANK_CHECKPOINT_S[i] / tau), TANK_CHECKPOINT_S[i] / 60.0};
      const double y = (k.cpP[i] - ref) * 1000.0;
      for (uint8_t r = 0; r < 3; ++r) {
        v[r] += f[r] * y;
        for (uint8_t c = 0; c < 3; ++c) m[r][c] += f[r] * f[c];
      }
    }
    if (!solve3(m, v, x) || !(x[1] < 0.0)) continue; // x[1] = -A
    double sse = 0;
    for (uint8_t i = first; i < TANK_CHECKPOINTS; ++i) {
      const double r = (k.cpP[i] - ref) * 1000.0 -
                       (x[0] + x[1] * exp(-(double)TANK_CHECKPOINT_S[i] / tau) + x[2] * TANK_CHECKPOINT_S[i] / 60.0);
      sse += r * r;
    }
    if (sse < bestSse) {
      bestSse = sse;
      bestTau = tau;
      for (uint8_t c = 0; c < 3; ++c) best[c] = x[c];
    }
  }
  if (!isfinite(bestSse)) return false;
  const float tail = float(-best[1] * exp(-tLast / bestTau) / 1000.0); // the exponential left at the last checkpoint
  if (!(tail <= TANK_OPEN_MAX_TAIL_BAR)) return false;
  k.tail = tail;
  k.tau = (float)bestTau;
  k.slope = float(best[2] / 1000.0);
  k.rms = float(sqrt(bestSse / (used - 3)) / 1000.0);
  k.p2Fit = float(ref + (best[0] + best[2] * tLast / 60.0) / 1000.0);
  return true;
}

// P2: fixed wait (bench boards keep the short slope wait of the simulation). Stable: the fit exists, with a small
// exponential left, a slow trend and small residuals. Only a gross gas loss raises the alert (gasLossDetected).
static bool openWaitDone(TankRelief &k, bool &settled) {
  if (debugging) return waitDone(settled);
  settled = false;
  if (wait->count == 0 || wait->lastSampleElapsed() < TANK_OPEN_WAIT_MS) return false;
  if (fitOpenAsymptote(k))
    settled = k.tail <= TANK_OPEN_TAIL_BAR && fabsf(k.slope) <= TANK_OPEN_SLOPE_BAR_PER_MIN && k.rms <= TANK_OPEN_RMS_BAR;
  return true;
}

// A fall of TANK_FALL_BAR below the highest 10-s mean since TANK_FALL_AFTER_MS of the current wait: gas lost. Checked
// once per new sample; true (and the text) when the run must stop.
static bool gasLossDetected(char *text, size_t size) {
  const uint32_t e = wait->lastSampleElapsed();
  if (debugging || e < TANK_FALL_AFTER_MS + TANK_AVERAGE_MS || e == fallChecked) return false;
  fallChecked = e;
  const float m = wait->mean(TANK_AVERAGE_MS);
  if (!isfinite(m)) return false;
  if (!isfinite(fallMax) || m > fallMax) fallMax = m;
  if (fallMax - m < TANK_FALL_BAR) return false;
  snprintf(text, size, "Relief %u: pressure fell %.0f mbar %s (%.3f to %.3f bar, %lu s): gas loss%s. Run stopped.",
           reliefCount + 1, (fallMax - m) * 1000.0f,
           stage == TANK_OPEN ? "with the valve open" : "with the fermenter closed", fallMax, m, (unsigned long)(e / 1000UL),
           stage == TANK_OPEN ? " on the tank side (tank, fittings, port R or valve)" : " in the fermenter");
  return true;
}

// Full mole balance (ideal air): the fermenter loses what the tank gains.
static void computeRelief(TankRelief &k) {
  const float fermenterK2 = k.fermenterK2;
  const float tankK1 = isfinite(k.tankK1) ? k.tankK1 : k.fermenterK1;
  const float tankK2 = isfinite(k.tankK2) ? k.tankK2 : fermenterK2;
  const double fermenterLoss = (k.p1 + k.patm1) / k.fermenterK1 - (k.p2 + k.patm2) / fermenterK2;
  const double tankGain = (k.p2 + k.patm2) / tankK2 - k.patm1 / tankK1;
  k.volume = fermenterLoss > 0.0 ? float(expansionTankVolume * tankGain / fermenterLoss) : NAN;
  k.simpleVolume = k.p1 > k.p2 ? expansionTankVolume * (fermenterK2 / tankK2) * k.p2 / (k.p1 - k.p2) : NAN;
}

void processExpansionTank() {
  if (stage == TANK_IDLE) return;
  if (abortRequested) {
    abortRequested = false;
    finish("Aborted");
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
    finish(reason);
    return;
  }
  const unsigned long now = millis();
  TankRelief &k = reliefs[reliefCount];
  if (debugging) { // bench boards: equalization with the FMT volume, tau 3 s
    if (stage == TANK_OPEN) {
      const float equal = (k.p1 + Patm) * FMTData.FMTVolume / (FMTData.FMTVolume + expansionTankVolume) +
                          Patm * expansionTankVolume / (FMTData.FMTVolume + expansionTankVolume) - Patm;
      simulated = equal + (k.p1 - equal) * expf(-(float)(now - stageMillis) / 3000.0f);
    }
    ControlData.pressure = simulated + random(-2, 3) * 0.00005f;
  }
  wait->sample(now, ControlData.pressure, debugging ? 0 : pressureAcquisitionMillis(), 1000);
  waitSlope = wait->slopePerMinute(TANK_SLOPE_WINDOW_MS); // for the status text (the web task never touches `wait`)
  if (stage == TANK_VENTING || stage == TANK_WAIT_P1) { // the wait of the fermenter, closed, for the next P1
    const uint32_t waited = wait->lastSampleElapsed();
    for (uint8_t i = 0; i < TANK_P1_CHECKPOINTS; ++i)
      if (!isfinite(waitCpP[i]) && waited >= TANK_P1_CHECKPOINT_S[i] * 1000UL) {
        waitCpP[i] = wait->mean(TANK_AVERAGE_MS);
        waitCpTf[i] = ControlData.temperature + 273.15f;
      }
  }
  if (stage == TANK_OPEN) { // k is not shown to the web task until its P2 is final
    static unsigned long lastOpenAcquisition = 0;
    if (k.openSamples == 0) lastOpenAcquisition = 0;
    const unsigned long acquired = debugging ? now : pressureAcquisitionMillis();
    if (acquired != lastOpenAcquisition && (long)(acquired - stageMillis) >= 0) {
      lastOpenAcquisition = acquired;
      if (k.openSamples < UINT16_MAX) ++k.openSamples;
      if (!isfinite(k.pMin) || ControlData.pressure < k.pMin) {
        k.pMin = ControlData.pressure;
        k.tMin = (acquired - stageMillis) / 1000.0f;
      }
    }
    const uint32_t elapsed = wait->lastSampleElapsed();
    for (uint8_t i = 0; i < TANK_CHECKPOINTS; ++i)
      if (!isfinite(k.cpP[i]) && elapsed >= TANK_CHECKPOINT_S[i] * 1000UL) {
        k.cpP[i] = wait->mean(TANK_AVERAGE_MS);
        k.cpTf[i] = ControlData.temperature + 273.15f;
        k.cpTe[i] = environmentKelvin();
      }
  }
  char lossText[200];
  if (gasLossDetected(lossText, sizeof(lossText))) {
    if (stage == TANK_OPEN) { // the relief goes to the table and the CSV (its checkpoints so far), not stable
      k.p2 = wait->mean(TANK_AVERAGE_MS);
      k.fermenterK2 = ControlData.temperature + 273.15f;
      k.tankK2 = environmentKelvin();
      k.patm2 = Patm;
      k.settled2 = false;
      k.waitP2 = wait->lastSampleElapsed() / 1000.0f;
      k.ventSeconds = NAN;
      computeRelief(k);
      portENTER_CRITICAL(&reliefLock);
      ++reliefCount;
      reliefShown = reliefCount;
      portEXIT_CRITICAL(&reliefLock);
    }
    Serial.printf("[EXPTANK] %s\n", lossText);
    setAlert(lossText);
    finish("Aborted (gas loss)");
    return;
  }
  bool settled = false;
  if (stage == TANK_WAIT_P1 && waitDone(settled)) {
    k = {};
    clearCheckpoints(k);
    for (uint8_t i = 0; i < TANK_P1_CHECKPOINTS; ++i) {
      k.cp1P[i] = waitCpP[i];
      k.cp1Tf[i] = waitCpTf[i];
    }
    k.pMin = k.tMin = NAN;
    k.cal0Current = FMTData.pressure0Current;
    k.calBCurrent = FMTData.pressure1Current;
    k.calBBar = FMTData.pressure1Bar;
    const float driftCelsius = pressureCompensationCelsius();
    const float patmNow = pressureCompensationPatm();
    k.calDriftMbar = (pressureCompensationConfigured() && isfinite(driftCelsius)
        ? pressureDriftMbarPerC() * (driftCelsius - FMTData.pressure0Celsius) : 0.0f) +
        (pressurePatmCompensationConfigured() && isfinite(patmNow) ? patmNow - FMTData.pressure0Patm : 0.0f);
    k.p2Fit = k.tail = k.tau = k.slope = k.rms = NAN;
    k.epoch = NTPEpoch();
    k.p1 = wait->mean(TANK_AVERAGE_MS);
    k.fermenterK1 = ControlData.temperature + 273.15f;
    k.tankK1 = environmentKelvin();
    k.patm1 = Patm;
    k.settled1 = settled;
    k.waitP1 = wait->lastSampleElapsed() / 1000.0f;
    routineValve(true); // fermenter -> tank
    resetWait(now);
    stageMillis = now;
    stage = TANK_OPEN;
    showProgress(true);
  } else if (stage == TANK_OPEN && openWaitDone(k, settled)) {
    k.p2 = isfinite(k.p2Fit) ? k.p2Fit : wait->mean(TANK_AVERAGE_MS);
    k.fermenterK2 = ControlData.temperature + 273.15f;
    k.tankK2 = environmentKelvin();
    k.patm2 = Patm;
    k.settled2 = settled;
    k.waitP2 = wait->lastSampleElapsed() / 1000.0f;
    computeRelief(k);
    portENTER_CRITICAL(&reliefLock);
    k.ventSeconds = NAN; // filled when the vent ends; the relief is already usable
    reliefShown = reliefCount + 1;
    portEXIT_CRITICAL(&reliefLock);
    Serial.printf("[EXPTANK] relief %u: P1 %.5f P2 %.5f bar, V_F %.3f L (simple %.3f)\n", reliefCount + 1, k.p1, k.p2,
                  k.volume, k.simpleVolume);
    routineValve(false); // the tank vents through R
    if (reliefCount + 1 >= reliefTarget || ControlData.pressure < TANK_MIN_START_PRESSURE * 0.5f) {
      // The last relief: no other follows, so the run ends with the valve de-energized (the tank vents by itself)
      // instead of waiting for the vent; its vent_s stays empty.
      portENTER_CRITICAL(&reliefLock);
      ++reliefCount;
      portEXIT_CRITICAL(&reliefLock);
      finish("Completed");
      return;
    }
    // A complete vent: about six time constants of the tank through the valve
    // (current curve with air), 3-15 min.
    const double tau = VentModel::tauRef(FMTData.ventCurve, k.p2, Patm) * expansionTankVolume / VentModel::V_REF;
    ventWaitMs = (unsigned long)fmin((double)TANK_VENT_MAX_MS, fmax((double)tankVentMinMs(), 6000.0 * tau));
    if (debugging) ventWaitMs = tankVentMinMs();
    resetWait(now);
    clearWaitCheckpoints();
    stageMillis = now;
    stage = TANK_VENTING;
    showProgress(true);
  } else if (stage == TANK_VENTING && now - stageMillis >= ventWaitMs) {
    portENTER_CRITICAL(&reliefLock);
    k.ventSeconds = (now - stageMillis) / 1000.0f;
    ++reliefCount;
    portEXIT_CRITICAL(&reliefLock);
    if (reliefCount >= reliefTarget || ControlData.pressure < TANK_MIN_START_PRESSURE * 0.5f) {
      finish("Completed");
      return;
    }
    // The fermenter was closed during the tank vent: its wait continues.
    stageMillis = now;
    stage = TANK_WAIT_P1;
    showProgress(true);
  }
  if (stage != TANK_IDLE) showProgress(false);
}

static ExpansionTankResult resultFrom(const TankSnapshot &snap) {
  ExpansionTankResult r = {};
  // Mean and deviation weighted by (P1 - P2)^2: the pressure noise gives each relief an error of 1/(P1 - P2),
  // so the last reliefs (small drops) weigh little instead of being dropped by hand.
  double sw = 0.0, swv = 0.0, sws = 0.0, sw2 = 0.0, maxW = 0.0;
  float low = INFINITY, high = -INFINITY;
  uint8_t n = 0;
  for (uint8_t i = 0; i < snap.count; ++i) {
    if (!reliefStable(snap.r[i])) continue; // unstable steps stay out of the mean and the deviation
    const double drop = (double)snap.r[i].p1 - snap.r[i].p2, w = drop * drop;
    low = fminf(low, snap.r[i].volume);
    high = fmaxf(high, snap.r[i].volume);
    sw += w;
    swv += w * snap.r[i].volume;
    sws += w * snap.r[i].simpleVolume;
    sw2 += w * w;
    maxW = fmax(maxW, w);
    ++n;
  }
  const double mean = sw > 0.0 ? swv / sw : NAN;
  double spread = 0.0;
  for (uint8_t i = 0; i < snap.count; ++i) {
    if (!reliefStable(snap.r[i])) continue;
    const double drop = (double)snap.r[i].p1 - snap.r[i].p2, d = snap.r[i].volume - mean;
    spread += drop * drop * d * d;
  }
  const double denominator = sw - sw2 / sw; // unbiased for reliability weights
  r.available = n > 0 && sw > 0.0;
  r.tankVolume = snap.tank;
  r.reliefs = n;
  r.total = snap.count;
  r.planned = snap.target;
  r.mean = float(mean);
  r.sd = n > 1 && denominator > 0.0 ? float(sqrt(fmax(0.0, spread / denominator))) : NAN;
  r.simpleMean = sw > 0.0 ? float(sws / sw) : NAN;
  r.maxWeight = sw > 0.0 ? float(maxW / sw) : NAN;
  r.minVolume = n ? low : NAN;
  r.maxVolume = n ? high : NAN;
  r.fmtVolume = FMTData.FMTVolume;
  r.canSave = stage == TANK_IDLE && n >= 2;
  return r;
}

ExpansionTankResult getExpansionTankResult() {
  TankSnapshot snap;
  takeSnapshot(snap);
  return resultFrom(snap);
}

bool saveExpansionTankAsFmtVolume(char *reason, size_t reasonSize) {
  const ExpansionTankResult r = getExpansionTankResult();
  if (stage != TANK_IDLE) {
    snprintf(reason, reasonSize, "The routine is still running");
    return false;
  }
  if (r.reliefs < 2 || !isfinite(r.mean) || !(r.mean > 1.0f)) {
    snprintf(reason, reasonSize, "At least 2 stable reliefs are needed");
    return false;
  }
  const float previous = FMTData.FMTVolume;
  FMTData.FMTVolume = r.mean;
  if (!writeFMTDataToNIV()) {
    FMTData.FMTVolume = previous;
    snprintf(reason, reasonSize, "Could not save to NVS");
    return false;
  }
  char details[160];
  snprintf(details, sizeof(details), "FMT volume %.2f -> %.2f L (sd %.2f L, %u of %u reliefs used, tank %.3f L)", previous,
           r.mean, r.sd, r.reliefs, r.total, r.tankVolume);
  calibrationEventAppend("fmt-volume-saved", details);
  return true;
}

// Sum of the weights (P1 - P2)^2 of the stable reliefs.
static double stableWeightSum(const TankSnapshot &snap) {
  double sum = 0.0;
  for (uint8_t i = 0; i < snap.count; ++i)
    if (reliefStable(snap.r[i])) sum += ((double)snap.r[i].p1 - snap.r[i].p2) * ((double)snap.r[i].p1 - snap.r[i].p2);
  return sum;
}

String expansionTankRowsHtml() {
  TankSnapshot snap;
  takeSnapshot(snap);
  const double weightSum = stableWeightSum(snap);
  String rows;
  for (uint8_t i = 0; i < snap.count; ++i) {
    const TankRelief &k = snap.r[i];
    rows += "<tr><td>" + String(i + 1) + "</td><td>" + String(k.p1, 4) + "</td><td>" + String(k.p2, 4) + "</td><td>" +
      String(k.fermenterK1 - 273.15f, 2) + " / " + String(k.fermenterK2 - 273.15f, 2) + "</td><td>" +
      (isfinite(k.tankK2) ? String(k.tankK2 - 273.15f, 2) : String("n/a")) + "</td><td>" + String(k.volume, 3) + "</td><td>" +
      String(k.simpleVolume, 3) + "</td><td>" +
      (reliefStable(k) && weightSum > 0.0 ? String(100.0 * ((double)k.p1 - k.p2) * ((double)k.p1 - k.p2) / weightSum, 1) + "%" : String("0")) +
      "</td><td>" + (reliefStable(k) ? "yes" : "<b>no</b> (excluded)") + "</td></tr>";
  }
  return rows;
}

void handleExpansionTankCSV(AsyncWebServerRequest *request) {
  // The finished reliefs of a run in progress are exported as they are, from a
  // copy taken under the lock (no flash writes); every relief, with its stability marks.
  const bool running = expansionTankActive();
  TankSnapshot snap;
  takeSnapshot(snap);
  const double weightSum = stableWeightSum(snap);
  String csv = "relief;date_time;tank_L;P1_bar;P2_bar;T_ferm1_C;T_ferm2_C;T_tank1_C;T_tank2_C;patm1_bar;patm2_bar;"
               "wait_P1_s;wait_P2_s;vent_s;settled_P1;settled_P2;V_fermenter_L;V_simple_L";
  // P2 wait checkpoints: pressure, fermenter and ambient temperature at 30, 60, 120, 180, 300 and 480 s after opening
  for (uint8_t c = 0; c < TANK_CHECKPOINTS; ++c) csv += ";P2_" + String(TANK_CHECKPOINT_S[c]) + "s_bar";
  for (uint8_t c = 0; c < TANK_CHECKPOINTS; ++c) csv += ";Tferm_" + String(TANK_CHECKPOINT_S[c]) + "s_C";
  for (uint8_t c = 0; c < TANK_CHECKPOINTS; ++c) csv += ";Tenv_" + String(TANK_CHECKPOINT_S[c]) + "s_C";
  csv += ";Pmin_open_bar;t_Pmin_s;open_samples;P2_tail_mbar;P2_tau_s";
  // P1 wait checkpoints: pressure and fermenter temperature at 60, 120, 180 and 300 s after the valve closed
  for (uint8_t c = 0; c < TANK_P1_CHECKPOINTS; ++c) csv += ";P1_" + String(TANK_P1_CHECKPOINT_S[c]) + "s_bar";
  for (uint8_t c = 0; c < TANK_P1_CHECKPOINTS; ++c) csv += ";Tferm_P1_" + String(TANK_P1_CHECKPOINT_S[c]) + "s_C";
  // weight: share of (P1 - P2)^2 among the stable reliefs (0 = not in the mean); drift_mbar: calDriftMbar;
  // P2_slope / P2_rms: linear trend and rms residual of the fit of the P2 checkpoints
  csv += ";p0_mA;pB_mA;pB_bar;weight;drift_mbar;P2_slope_mbar_min;P2_rms_mbar;build\n";
  auto add = [&csv](float v, int d) {
    if (isfinite(v)) {
      String t(v, (unsigned int)d);
      t.replace(".", ",");
      csv += t;
    }
    csv += ';';
  };
  for (uint8_t i = 0; i < snap.count; ++i) {
    const TankRelief &k = snap.r[i];
    char when[20];
    formatLocalEpochISO(k.epoch, when, sizeof(when));
    csv += String(i + 1) + ';' + when + ';';
    add(snap.tank, 3); add(k.p1, 6); add(k.p2, 6);
    add(k.fermenterK1 - 273.15f, 2); add(k.fermenterK2 - 273.15f, 2);
    add(k.tankK1 - 273.15f, 2); add(k.tankK2 - 273.15f, 2);
    add(k.patm1, 5); add(k.patm2, 5);
    add(k.waitP1, 0); add(k.waitP2, 0); add(k.ventSeconds, 0);
    csv += String(k.settled1 ? "yes" : "no") + ';' + (k.settled2 ? "yes" : "no") + ';';
    add(k.volume, 4);
    add(k.simpleVolume, 4);
    for (uint8_t c = 0; c < TANK_CHECKPOINTS; ++c) add(k.cpP[c], 6);
    for (uint8_t c = 0; c < TANK_CHECKPOINTS; ++c) add(k.cpTf[c] - 273.15f, 2);
    for (uint8_t c = 0; c < TANK_CHECKPOINTS; ++c) add(k.cpTe[c] - 273.15f, 2);
    add(k.pMin, 6); add(k.tMin, 2); add((float)k.openSamples, 0);
    add(k.tail * 1000.0f, 2); add(k.tau, 0);
    for (uint8_t c = 0; c < TANK_P1_CHECKPOINTS; ++c) add(k.cp1P[c], 6);
    for (uint8_t c = 0; c < TANK_P1_CHECKPOINTS; ++c) add(k.cp1Tf[c] - 273.15f, 2);
    add(k.cal0Current, 4); add(k.calBCurrent, 4); add(k.calBBar, 4);
    add(reliefStable(k) && weightSum > 0.0 ? float(((double)k.p1 - k.p2) * ((double)k.p1 - k.p2) / weightSum) : 0.0f, 4);
    add(k.calDriftMbar, 2);
    add(k.slope * 1000.0f, 2); add(k.rms * 1000.0f, 2);
    csv += BUILD_ID;
    csv += '\n';
  }
  AsyncWebServerResponse *response = request->beginResponse(200, "text/csv", csv);
  response->addHeader("Content-Disposition",
                      "attachment; filename=\"" + calibrationFileName("FermenterVolume", snap.epoch, running) + "\"");
  request->send(response);
}
