// Reference beer volume and its rebase (docs/volume-rebase.md).
//
// The produced CO2 is kept per liter of V_ref (CountersData.CO2MolsProducedPerLiter = N / V_ref).
// V_ref is fixed at the first vent (PressureControl.cpp) and then changes only by dumps, additions
// and rebases; the 24-hour headspace average no longer moves the SG. A rebase sets V_ref to
// FMTVolume minus the mean apparent headspace of a window of vents (the "suggested volume") and
// rescales the whole batch: N stays, the per-liter quantities x V_old / V_new, the dissolved CO2
// (Henry per liter x V_ref) x V_new / V_old. The last registered SG reading stays exact.
#include <Arduino.h>
#include <math.h>
#include <ESPAsyncWebServer.h>
#include "VolumeRebase.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "PovotoTasks.h"
#include "PressureControl.h"
#include "SGReadings.h"
#include "datalog.h"
#include "Additions.h"

// From IOTK_NTP (see Additions.cpp).
unsigned long int NTPEpoch();

// Vents within this time after a task do not enter the window (the gCO2 quiet time).
static constexpr unsigned long REBASE_TASK_QUIET_MS = 80UL * 60000UL;
static constexpr uint8_t SUGGESTION_BINS = 24; // hours: the window is at most the last 24 h

// ===== Suggested volume =====
// Hourly bins with the sums of a least-squares line over the vents (x in hours from the
// first vent of the window): the mean of the hourly means and its standard error by hours,
// as the 24-h average, and the slope over every vent. RAM only: a reboot restarts the window.
struct SuggestionBin {
  uint32_t hourId;
  uint16_t n;
  uint32_t first, last; // epochs of the first and last vent of the hour
  double sx, sy, sxx, sxy, syy, sp;
};
static SuggestionBin bins[SUGGESTION_BINS];
static uint32_t windowOrigin = 0; // epoch of the first vent (0 = empty window)
static float windowSetPoint = NAN;
static float windowLastAir = NAN;

void volumeSuggestionClear(const char *reason) {
  if (windowOrigin) Serial.printf("[VREF] suggested volume: window restarted (%s)\n", reason);
  memset(bins, 0, sizeof(bins));
  windowOrigin = 0;
  windowSetPoint = NAN;
  windowLastAir = NAN;
}

void volumeSuggestionAddVent(float headspace, float pressureGauge, float airFraction) {
  const unsigned long epoch = NTPEpoch();
  if (epoch == 0 || !isfinite(headspace) || !isfinite(pressureGauge)) return;
  const char *restart = nullptr;
  if (SetPointData.mode != MODE_FERMENTING) restart = "not fermenting";
  else if (taskWindowType != 0 || (lastTaskMillis != 0 && millis() - lastTaskMillis < REBASE_TASK_QUIET_MS))
    restart = "task";
  else if (CountersData.pressState != TEMP_STATE_STABLE) restart = "pressure not stable";
  else if (!(airFraction < REBASE_MAX_AIR)) restart = "air in the headspace";
  if (restart) {
    volumeSuggestionClear(restart);
    return;
  }
  const float setPoint = SetPointData.setPointPressure;
  if (windowOrigin && !(fabsf(setPoint - windowSetPoint) < 1e-4f)) volumeSuggestionClear("set point changed");
  if (!windowOrigin) {
    windowOrigin = epoch;
    windowSetPoint = setPoint;
  }
  const uint32_t hourId = epoch / 3600UL;
  SuggestionBin &bin = bins[hourId % SUGGESTION_BINS];
  if (bin.hourId != hourId || bin.n == 0) {
    bin = {};
    bin.hourId = hourId;
    bin.first = epoch;
  }
  const double x = double(epoch - windowOrigin) / 3600.0, y = headspace;
  bin.n++;
  bin.last = epoch;
  bin.sx += x;
  bin.sy += y;
  bin.sxx += x * x;
  bin.sxy += x * y;
  bin.syy += y * y;
  bin.sp += pressureGauge;
  windowLastAir = airFraction;
}

VolumeSuggestion getVolumeSuggestion() {
  VolumeSuggestion s = {};
  s.reason = "no vents in the window";
  s.headspaceMean = s.headspaceSE = s.slope = s.slopeSE = s.pressure = s.volume = NAN;
  s.setPoint = windowSetPoint;
  s.airFraction = windowLastAir;
  s.windowHours = NAN;
  const unsigned long epoch = NTPEpoch();
  if (!windowOrigin || epoch == 0) return s;
  const uint32_t hourNow = epoch / 3600UL;
  double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0, sp = 0, means = 0, means2 = 0;
  uint32_t first = UINT32_MAX, last = 0;
  uint8_t hours = 0;
  for (const SuggestionBin &bin : bins) {
    if (bin.n == 0 || bin.hourId > hourNow || bin.hourId + (SUGGESTION_BINS - 1) < hourNow) continue;
    n += bin.n;
    sx += bin.sx; sy += bin.sy; sxx += bin.sxx; sxy += bin.sxy; syy += bin.syy; sp += bin.sp;
    const double m = bin.sy / bin.n;
    means += m;
    means2 += m * m;
    hours++;
    if (bin.first < first) first = bin.first;
    if (bin.last > last) last = bin.last;
  }
  if (n < 3) return s;
  s.available = true;
  s.vents = uint16_t(n);
  s.hours = hours;
  s.windowStart = first;
  s.windowHours = float((last - first) / 3600.0);
  s.pressure = float(sp / n);
  s.headspaceMean = float(means / hours);
  if (hours > 1) {
    const double var = (means2 - means * means / hours) / (hours - 1);
    s.headspaceSE = float(sqrt(fmax(0.0, var) / hours));
  }
  const double sxxc = sxx - sx * sx / n, sxyc = sxy - sx * sy / n;
  if (sxxc > 0.0 && n > 2) {
    const double b = sxyc / sxxc;
    const double rss = fmax(0.0, syy - sy * sy / n - b * sxyc);
    s.slope = float(b);
    s.slopeSE = float(sqrt(rss / (n - 2) / sxxc));
  }
  s.volume = FMTData.FMTVolume - s.headspaceMean;

  if (!beerVolumeRefIsFixed()) s.reason = "the beer volume is not fixed yet";
  else if (!(s.windowHours >= REBASE_MIN_HOURS)) s.reason = "window shorter than 6 h";
  else if (!isfinite(s.slopeSE) || s.slopeSE > REBASE_MAX_SLOPE_SE) s.reason = "slope too uncertain";
  else if (fabsf(s.slope) > REBASE_MAX_SLOPE) s.reason = "headspace still moving";
  else if (fabsf(s.slope) > 1.96f * s.slopeSE) s.reason = "slope not compatible with zero";
  else if (!isfinite(s.headspaceSE) || s.headspaceSE >= REBASE_MAX_MEAN_SE) s.reason = "standard error too high";
  else if (!(s.volume > 0.0f) || !(s.volume < FMTData.FMTVolume)) s.reason = "volume out of range";
  else {
    s.ok = true;
    s.reason = "";
  }
  return s;
}

// ===== Rebase =====

// The last registered SG reading (mutable) and the open one, if any.
static SGReadingEntry_t *lastRegisteredEntry() {
  for (int i = int(SGReadingsRecord.count) - 1; i >= 0; --i)
    if (SGReadingsRecord.entries[i].state == SG_READING_REGISTERED) return &SGReadingsRecord.entries[i];
  return nullptr;
}

static void sendRebaseLog(const VolumeRebaseEntry_t &e) {
  TaskLogData row = {};
  clearTaskLogAdditionFields(row);
  const DissolvedCO2LogData co2 = getDissolvedCO2LogData();
  row.task = "Volume rebase";
  row.outcome = e.origin == VOLUME_REBASE_TYPED ? "typed" : "vent";
  row.startEpoch = e.origin == VOLUME_REBASE_TYPED ? e.epoch : e.windowStart;
  row.endEpoch = e.epoch;
  row.durationSeconds = row.endEpoch > row.startEpoch ? float(row.endEpoch - row.startEpoch) : 0.0f;
  row.temperature = ControlData.temperature;
  row.environmentTemperature = environmentTemp;
  row.atmosphericPressure = Patm;
  row.co2Mode = co2.mode;
  row.gasRate = co2.gasRate;
  row.pressureStart = isfinite(e.pressure) ? e.pressure : ControlData.pressure;
  row.pressureEnd = ControlData.pressure;
  row.pressureEndIso = NAN;
  row.headSpaceBefore = row.headSpaceAfter = CountersData.headSpaceVolume;
  row.deltaH = NAN;
  row.co2NotCounted = NAN;
  row.beerVolume = co2BeerVolume();
  row.dumpedVolume = CountersData.dumpedVolume;
  for (uint8_t i = 0; i < TASK_LOG_PRESSURE_SAMPLES; ++i) row.pressureAfter[i] = NAN;
  row.sgBefore = e.sgBefore;
  row.volumeRefBefore = e.volumeBefore;
  row.volumeRefAfter = e.volumeAfter;
  row.rebaseHeadspace = e.headspaceMean;
  row.rebaseHeadspaceSE = e.headspaceSE;
  row.rebaseSlope = e.slope;
  row.rebaseSlopeSE = e.slopeSE;
  row.rebaseVents = e.origin == VOLUME_REBASE_TYPED ? -1 : int(e.vents);
  row.rebaseSGAfter = e.sgAfter;
  doTaskDataLog(row);
}

// V_ref -> newVolume. With k = V_old / V_new: N stays, so every per-liter quantity of the CO2 is
// x k, except the dissolved CO2, which is Henry per liter (c_new = k c + (1 - k) d, d the dissolved
// per liter now); the dissolved CO2 in mol x 1/k. The last registered SG reading keeps its SG: its
// adjustment takes the difference. The other per-liter quantities of the additions keep the
// volumes of their time (approximation, docs/volume-rebase.md).
static bool applyRebase(float newVolume, VolumeRebaseEntry_t e, char *message, size_t size) {
  if (SetPointData.mode != MODE_FERMENTING && SetPointData.mode != MODE_CONDITIONING) {
    snprintf(message, size, "Not applied: a rebase only in Fermenting or Conditioning.");
    return false;
  }
  if (!beerVolumeRefIsFixed()) {
    snprintf(message, size, "Not applied: the beer volume is not fixed yet (first vent).");
    return false;
  }
  if (!isfinite(newVolume) || !(newVolume > 0.0f) || !(newVolume < FMTData.FMTVolume)) {
    snprintf(message, size, "Not applied: %.2f L is not a beer volume for this fermenter.", newVolume);
    return false;
  }
  const float oldVolume = CountersData.beerVolumeRef;
  const double k = double(oldVolume) / newVolume;
  const double d = CountersData.CO2InSolution / oldVolume;
  e.epoch = NTPEpoch();
  e.volumeBefore = oldVolume;
  e.volumeAfter = newVolume;
  e.flowLevelFactor = FMTData.flowLevelFactor;
  e.fmtVolume = FMTData.FMTVolume;
  e.sgBefore = beerSG;
  const SGReadingEntry_t *anchor = lastRegisteredSGReading();
  e.anchorSG = anchor ? anchor->sgMeasured : BatchData.batchOG;
  e.anchorEpoch = anchor ? anchor->epoch : 0;

  CountersData.CO2MolsProducedPerLiter = fmax(0.0, k * CountersData.CO2MolsProducedPerLiter + (1.0 - k) * d);
  CountersData.ventFlowPerLiter *= k;
  // SG readings: the CO2 at the collection under the new volume; the adjustment of the last
  // registered reading keeps its SG (if nobody edited it on the Counters page since).
  SGReadingEntry_t *reading = lastRegisteredEntry();
  if (reading && fabs(CountersData.co2AdjustPerLiter - reading->adjustPerLiter) < 1e-6) {
    const double ratio = reading->dilution > 0.0f ? CountersData.additionDilution / reading->dilution : 1.0;
    const double raw = reading->rawPerLiter * ratio;
    const double rawNew = k * raw + (1.0 - k) * d;
    CountersData.co2AdjustPerLiter += raw - rawNew;
    reading->adjustPerLiter = float(CountersData.co2AdjustPerLiter);
  }
  for (uint8_t i = 0; i < SGReadingsRecord.count; ++i) {
    SGReadingEntry_t &entry = SGReadingsRecord.entries[i];
    entry.rawPerLiter = float(k * entry.rawPerLiter + (1.0 - k) * d * (entry.dilution > 0.0f
        ? entry.dilution / CountersData.additionDilution : 1.0));
    entry.ventFlowPerLiter = float(entry.ventFlowPerLiter * k);
  }
  CountersData.beerVolumeRef = newVolume;
  scaleDissolvedCO2ForReferenceVolume(1.0 / k);
  calculateFermentationState();
  e.sgAfter = beerSG;

  if (VolumeRebaseRecord.count == VOLUME_REBASES_MAX) {
    memmove(&VolumeRebaseRecord.entries[0], &VolumeRebaseRecord.entries[1],
            (VOLUME_REBASES_MAX - 1) * sizeof(VolumeRebaseEntry_t));
    --VolumeRebaseRecord.count;
  }
  VolumeRebaseRecord.entries[VolumeRebaseRecord.count++] = e;
  writeCountersDataToNIV();
  writeSGReadingsRecordToNIV();
  writeVolumeRebaseRecordToNIV();
  Serial.printf("[VREF] rebase (%s): %.3f -> %.3f L, SG %.5f -> %.5f, headspace %.3f +- %.3f L, slope %+.4f +- %.4f L/h\n",
                e.origin == VOLUME_REBASE_TYPED ? "typed" : "vent", oldVolume, newVolume, e.sgBefore, e.sgAfter,
                e.headspaceMean, e.headspaceSE, e.slope, e.slopeSE);
  sendRebaseLog(e);
  snprintf(message, size, "Rebased: %.2f -> %.2f L, SG %.4f -> %.4f.", oldVolume, newVolume, e.sgBefore, e.sgAfter);
  return true;
}

enum : uint8_t { REBASE_NONE, REBASE_VENT, REBASE_TYPED };
static volatile uint8_t pendingRebase = REBASE_NONE;
static float pendingTypedDelta = 0.0f;
static char lastMessage[160] = "";

// A correction of the typed volume moves V_ref by the same amount; a volume typed only after V_ref
// was fixed from the headspace sets it (less dumps, plus additions).
void volumeRebaseTyped(float oldInitialL, float newInitialL) {
  if (!isfinite(oldInitialL) || !isfinite(newInitialL) || oldInitialL == newInitialL || !(newInitialL > 0.0f)) return;
  if (!beerVolumeRefIsFixed()) return; // not fixed yet: the typed volume is taken at the first vent
  if (oldInitialL > 0.0f) pendingTypedDelta += newInitialL - oldInitialL;
  else pendingTypedDelta = newInitialL - CountersData.dumpedVolume + additionsVolumeL() - CountersData.beerVolumeRef;
  pendingRebase = REBASE_TYPED;
}

void volumeRebaseLoop() {
  const uint8_t action = pendingRebase;
  if (action == REBASE_NONE) return;
  VolumeRebaseEntry_t e = {};
  e.headspaceMean = e.headspaceSE = e.slope = e.slopeSE = e.pressure = e.setPoint = e.windowHours = NAN;
  e.airFraction = headspaceAirFraction(ControlData.pressure);
  if (action == REBASE_TYPED) {
    e.origin = VOLUME_REBASE_TYPED;
    applyRebase(CountersData.beerVolumeRef + pendingTypedDelta, e, lastMessage, sizeof(lastMessage));
    pendingTypedDelta = 0.0f;
  } else {
    const VolumeSuggestion s = getVolumeSuggestion();
    if (!s.ok) {
      snprintf(lastMessage, sizeof(lastMessage), "Not applied: %s.", s.reason);
    } else {
      e.origin = VOLUME_REBASE_VENT;
      e.headspaceMean = s.headspaceMean;
      e.headspaceSE = s.headspaceSE;
      e.slope = s.slope;
      e.slopeSE = s.slopeSE;
      e.pressure = s.pressure;
      e.setPoint = s.setPoint;
      e.airFraction = s.airFraction;
      e.windowStart = s.windowStart;
      e.windowHours = s.windowHours;
      e.vents = s.vents;
      e.hours = s.hours;
      applyRebase(s.volume, e, lastMessage, sizeof(lastMessage));
    }
  }
  pendingRebase = REBASE_NONE;
}

// ===== Status and page =====

// Where V_ref came from: the last rebase, or how it was fixed.
static const char *volumeOrigin() {
  if (!beerVolumeRefIsFixed()) return "not fixed yet";
  if (VolumeRebaseRecord.count)
    return VolumeRebaseRecord.entries[VolumeRebaseRecord.count - 1].origin == VOLUME_REBASE_TYPED
        ? "typed (rebase)" : "from the vents";
  return BatchData.initialBeerVolume > 0.0f ? "typed" : "from the headspace";
}

String volumeRebaseStatusLine() {
  const VolumeSuggestion s = getVolumeSuggestion();
  char line[220];
  snprintf(line, sizeof(line), "Beer volume (V_ref): %.2f L, %s; air in the headspace %.2f%%; suggested %s",
           co2BeerVolume(), volumeOrigin(), 100.0f * headspaceAirFraction(ControlData.pressure),
           s.available ? (s.ok ? String(s.volume, 2).c_str() : s.reason) : "no window");
  return String(line);
}

static void appendf(String &html, const char *format, ...) {
  char line[400];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  html += line;
}

static void appendEpoch(String &html, uint32_t epoch) {
  char when[20] = "-";
  if (epoch) formatLocalEpochISO(epoch, when, sizeof(when));
  html += when;
}

static void criterion(String &html, const char *name, bool met, const char *value) {
  appendf(html, "<tr><td class='l'>%s</td><td>%s</td><td>%s</td></tr>", name, value, met ? "ok" : "no");
}

// A flow error eps moves a volume from the vents by -eps Vh and the CO2 per liter by about
// (1 + eps) V / (V - eps Vh) - 1 (docs/volume-rebase.md); the SG drop moves alike.
static void appendSensitivity(String &html, float headspace) {
  const float v = co2BeerVolume();
  if (!(headspace > 0.0f) || !(v > 0.0f)) return;
  const float eps = REBASE_FLOW_ERROR;
  const float dv = eps * headspace;
  const float co2 = (1.0f + eps) * v / (v - dv) - 1.0f;
  const float points = (BatchData.batchOG - beerSG) * co2 * 1000.0f;
  appendf(html, "<p class='note'>Volume from the vents: a %.0f%% flow error moves it by %.1f L and the CO2 per "
                "liter by %.1f%% (%.1f SG points now).</p>",
          eps * 100.0f, dv, co2 * 100.0f, isfinite(points) && points > 0.0f ? points : 0.0f);
}

void handleVolumePage(AsyncWebServerRequest *request) {
  const bool busy = pendingRebase != REBASE_NONE;
  const VolumeSuggestion s = getVolumeSuggestion();
  String html;
  html.reserve(7000);
  html += "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
          "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  if (busy) html += "<meta http-equiv='refresh' content='2'>";
  html += "<title>" + pageTitle("Beer volume") + "</title>";
  html += "<style>body{font-family:Arial,sans-serif;margin:20px;background:#f0f0f0}"
          ".container{max-width:700px;margin:0 auto;background:#fff;padding:20px;border-radius:10px;"
          "box-shadow:0 2px 5px rgba(0,0,0,.1)}h1{color:#333;text-align:center}h2{color:#444;font-size:18px}"
          "button{padding:10px 20px;margin:5px 0;border:none;border-radius:4px;cursor:pointer;font-size:16px;"
          "background:#4CAF50;color:#fff}button:disabled{background:#aaa}"
          ".msg{background:#fff3cd;border:1px solid #ffc107;border-radius:6px;padding:10px;margin-bottom:12px}"
          "table{border-collapse:collapse;width:100%;font-size:13px;margin-bottom:10px}td,th{border:1px solid #ddd;"
          "padding:4px;text-align:right}th{background:#eee}td.l,th.l{text-align:left}"
          ".note{font-size:13px;color:#666}.links{text-align:center;margin-top:16px}</style>";
  html += "</head><body><div class='container'><h1>Beer volume</h1>";
  if (busy) html += "<div class='msg'>Processing...</div>";
  else if (lastMessage[0]) appendf(html, "<div class='msg'>%s</div>", lastMessage);

  appendf(html, "<p><b>%.2f L</b> (%s). Air in the headspace: %.2f%%.</p>", co2BeerVolume(), volumeOrigin(),
          100.0f * headspaceAirFraction(ControlData.pressure));
  appendSensitivity(html, s.available ? s.headspaceMean : CountersData.headSpaceVolume);

  html += "<h2>Suggested volume</h2>";
  if (!s.available) {
    html += "<p class='note'>No window yet: stable pressure, no task and no air in the headspace.</p>";
  } else {
    html += "<table><tr><th class='l'>Window</th><th>Value</th><th>Criterion</th></tr>";
    char value[64];
    String start;
    appendEpoch(start, s.windowStart);
    snprintf(value, sizeof(value), "%s, %u vents, %u h", start.c_str(), (unsigned)s.vents, (unsigned)s.hours);
    html += "<tr><td class='l'>Start</td><td>" + String(value) + "</td><td></td></tr>";
    snprintf(value, sizeof(value), "%.1f h", s.windowHours);
    criterion(html, "Length (min 6 h)", s.windowHours >= REBASE_MIN_HOURS, value);
    snprintf(value, sizeof(value), "%.3f bar (set point %.2f)", s.pressure, s.setPoint);
    html += "<tr><td class='l'>Pressure</td><td>" + String(value) + "</td><td></td></tr>";
    snprintf(value, sizeof(value), "%.2f%%", 100.0f * s.airFraction);
    criterion(html, "Air (below 1%)", s.airFraction < REBASE_MAX_AIR, value);
    snprintf(value, sizeof(value), "%+.3f &plusmn; %.3f L/h", s.slope, s.slopeSE);
    criterion(html, "Slope (|b| &le; 0.03, SE &le; 0.05, interval with 0)",
              isfinite(s.slope) && fabsf(s.slope) <= REBASE_MAX_SLOPE && s.slopeSE <= REBASE_MAX_SLOPE_SE &&
              fabsf(s.slope) <= 1.96f * s.slopeSE, value);
    snprintf(value, sizeof(value), "%.2f &plusmn; %.2f L", s.headspaceMean, s.headspaceSE);
    criterion(html, "Apparent headspace (SE &lt; 0.3 L)", isfinite(s.headspaceSE) && s.headspaceSE < REBASE_MAX_MEAN_SE,
              value);
    html += "</table>";
    appendf(html, "<p>Suggested beer volume: <b>%.2f L</b> (fermenter %.2f L less the headspace), from the vents.</p>",
            s.volume, FMTData.FMTVolume);
    if (s.ok && !busy) {
      appendf(html, "<form action='/volume/rebase' method='POST' onsubmit=\"return confirm('Rebase the beer volume "
                    "to %.2f L and recompute the SG of the batch?')\"><button type='submit'>Rebase to %.2f L</button>"
                    "</form>", s.volume, s.volume);
    } else {
      appendf(html, "<p class='note'>Rebase not available: %s.</p>", s.ok ? "processing" : s.reason);
    }
  }

  if (VolumeRebaseRecord.count) {
    html += "<h2>Rebases</h2><table><tr><th class='l'>When</th><th class='l'>Origin</th><th>Volume (L)</th>"
            "<th>Headspace (L)</th><th>Slope (L/h)</th><th>Pressure</th><th>Flow factor</th><th>SG</th></tr>";
    for (uint8_t i = 0; i < VolumeRebaseRecord.count; ++i) {
      const VolumeRebaseEntry_t &e = VolumeRebaseRecord.entries[i];
      html += "<tr><td class='l'>";
      appendEpoch(html, e.epoch);
      appendf(html, "</td><td class='l'>%s</td><td>%.2f &rarr; %.2f</td>", e.origin == VOLUME_REBASE_TYPED ? "typed" : "vents",
              e.volumeBefore, e.volumeAfter);
      if (e.origin == VOLUME_REBASE_TYPED) html += "<td>-</td><td>-</td><td>-</td>";
      else appendf(html, "<td>%.2f &plusmn; %.2f</td><td>%+.3f</td><td>%.3f</td>", e.headspaceMean, e.headspaceSE,
                   e.slope, e.pressure);
      appendf(html, "<td>%.4f</td><td>%.4f &rarr; %.4f</td></tr>", e.flowLevelFactor, e.sgBefore, e.sgAfter);
    }
    html += "</table>";
  }
  html += "<div class='links'><a href='/batch'>Batch</a> | <a href='/menu'>Menu</a></div></div></body></html>";
  request->send(200, "text/html", html);
}

void handleVolumeRebase(AsyncWebServerRequest *request) {
  if (pendingRebase == REBASE_NONE) {
    lastMessage[0] = '\0';
    pendingRebase = REBASE_VENT;
  }
  request->redirect("/volume");
}
