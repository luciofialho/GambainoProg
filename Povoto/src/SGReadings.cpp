// SG readings (docs/sg-readings.md). A reading starts with the collection of
// the sample (in Fermenting the SG sample task, a Dump): the CO2 state is kept
// at its start. It then waits for the measured, degassed SG; loop() inverts the
// extract model for the produced CO2 that gives it and keeps the difference to
// the integral at the collection as the CO2 adjustment of the batch. The
// flowLevelFactor that would explain it is logged, never applied.
#include <Arduino.h>
#include <math.h>
#include <ESPAsyncWebServer.h>
#include "SGReadings.h"
#include "Additions.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "PovotoTasks.h"
#include "PressureControl.h"
#include "datalog.h"
#include "GraphHistory.h"

// From IOTK_NTP (see Additions.cpp).
unsigned long int NTPEpoch();

static constexpr float SG_MIN = 0.980f;
static constexpr float SG_MAX = 1.200f;
// Below this vented CO2 the candidate factor would amplify the error of the
// reading (about 2.2 g/L, a few SG points).
static constexpr double CANDIDATE_MIN_VENT_FLOW_PER_LITER = 0.05;

float sgAdjustmentMols() {
  return float(CountersData.co2AdjustPerLiter * co2BeerVolume());
}

// Fermenting and Conditioning: a batch with its CO2 balance.
static bool readingsAllowed() {
  return SetPointData.mode == MODE_FERMENTING || SetPointData.mode == MODE_CONDITIONING;
}

// Produced CO2 (mol/L) that gives sg with the other inputs of in; NAN when sg
// is outside what the batch can reach (no fermentation to all the extract
// fermented). The SG falls monotonically with the CO2: bisection.
static double co2PerLiterForSG(FermentationInputs in, float sg, float *sgHigh, float *sgLow) {
  const float oe = equivalentOriginalPlatoOf(in.dilution, in.addedExtractPerLiterG);
  const double extractPerLiterG = 1000.0 * 0.9982 * ApparentPlatoToSG(oe) * oe / 100.0;
  double low = 0.0;
  double high = (extractPerLiterG + in.co2ExcessPerLiterG) * 0.9565 / (2.0665 * 44.0095);
  float at, abv;
  in.co2MolsProducedPerLiter = low;
  estimateFermentation(in, at, abv);
  *sgHigh = at;
  in.co2MolsProducedPerLiter = high;
  estimateFermentation(in, at, abv);
  *sgLow = at;
  if (!(high > 0.0) || !(sg <= *sgHigh) || !(sg >= *sgLow)) return NAN;
  for (uint8_t i = 0; i < 40; ++i) {
    in.co2MolsProducedPerLiter = 0.5 * (low + high);
    estimateFermentation(in, at, abv);
    if (at > sg) low = in.co2MolsProducedPerLiter;
    else high = in.co2MolsProducedPerLiter;
  }
  return 0.5 * (low + high);
}

// ===== Record =====

const SGReadingEntry_t *lastRegisteredSGReading() {
  for (int i = int(SGReadingsRecord.count) - 1; i >= 0; --i) {
    if (SGReadingsRecord.entries[i].state == SG_READING_REGISTERED) return &SGReadingsRecord.entries[i];
  }
  return nullptr;
}

bool sgReadingOpen() {
  return SGReadingsRecord.count &&
         SGReadingsRecord.entries[SGReadingsRecord.count - 1].state != SG_READING_REGISTERED;
}

static SGReadingEntry_t *openEntry() {
  return sgReadingOpen() ? &SGReadingsRecord.entries[SGReadingsRecord.count - 1] : nullptr;
}

static void removeOpenEntry() {
  if (!sgReadingOpen()) return;
  --SGReadingsRecord.count;
  writeSGReadingsRecordToNIV();
}

// ===== Graphs =====

// Same limits in the cloud (cloud/src/format.ts).
float sgReadingFactor(float og, float sgMeasured, float sgBefore) {
  if (!isfinite(og) || !isfinite(sgMeasured) || !isfinite(sgBefore)) return 1.0f;
  const float before = og - sgBefore;
  if (before < 0.002f) return 1.0f; // too early: the drop is mostly the error of the reading
  const float factor = (og - sgMeasured) / before;
  return factor >= 0.5f && factor <= 1.5f ? factor : 1.0f;
}

// Volume rebase (docs/volume-rebase.md): the drop from the anchor (the last SG reading before
// it, or the OG) scales as the CO2 produced since then. Same limits as a reading, and the same
// in the cloud (cloud/src/format.ts).
float volumeRebaseFactor(float anchor, float sgBefore, float sgAfter) {
  return sgReadingFactor(anchor, sgAfter, sgBefore);
}

GraphSGCorrection graphSGCorrection() {
  GraphSGCorrection c = {};
  c.og = BatchData.batchOG;
  if (!isfinite(c.og) || c.og <= 0.0f) return c;
  for (uint8_t i = 0; i < SGReadingsRecord.count && i < SG_READINGS_MAX; ++i) {
    const SGReadingEntry_t &entry = SGReadingsRecord.entries[i];
    if (entry.state != SG_READING_REGISTERED) continue;
    c.epoch[c.count] = entry.registeredEpoch;
    c.factor[c.count] = sgReadingFactor(c.og, entry.sgMeasured, entry.sgBefore);
    ++c.count;
  }
  for (uint8_t i = 0; i < VolumeRebaseRecord.count && i < VOLUME_REBASES_MAX; ++i) {
    const VolumeRebaseEntry_t &entry = VolumeRebaseRecord.entries[i];
    const float anchor = entry.anchorEpoch ? entry.anchorSG : c.og;
    const float factor = volumeRebaseFactor(anchor, entry.sgBefore, entry.sgAfter);
    if (!entry.epoch || factor == 1.0f) continue;
    c.rebaseEpoch[c.rebaseCount] = entry.epoch;
    c.rebaseAnchorEpoch[c.rebaseCount] = entry.anchorEpoch;
    c.rebaseAnchorSG[c.rebaseCount] = anchor;
    c.rebaseFactor[c.rebaseCount] = factor;
    ++c.rebaseCount;
  }
  return c;
}

// Each reading rescales the points stored before its SG was typed (they carry
// the previous adjustment, also those between the collection and the typing):
// the points before the first of two readings take both factors, so the line
// has no step. Then each rebase, in order, rescales the drop from its anchor of
// the points between the anchor and the rebase (those before the anchor are
// pinned by the reading).
void graphApplySGCorrection(GraphHistoryPoint &point, const GraphSGCorrection &c) {
  if (point.flags & GRAPH_SYNTHETIC) return;
  float factor = 1.0f;
  for (uint8_t i = 0; i < c.count; ++i) {
    if (point.epoch < c.epoch[i]) factor *= c.factor[i];
  }
  if (factor != 1.0f) {
    if (isfinite(point.sg)) point.sg = c.og - (c.og - point.sg) * factor;
    if (isfinite(point.abv)) point.abv *= factor;
  }
  for (uint8_t i = 0; i < c.rebaseCount; ++i) {
    if (point.epoch >= c.rebaseEpoch[i] || point.epoch < c.rebaseAnchorEpoch[i] || !isfinite(point.sg)) continue;
    const float before = point.sg;
    point.sg = c.rebaseAnchorSG[i] - (c.rebaseAnchorSG[i] - before) * c.rebaseFactor[i];
    if (isfinite(point.abv) && c.og - before > 0.002f) point.abv *= (c.og - point.sg) / (c.og - before);
  }
}

// ===== Actions (loop) =====

enum : uint8_t { ACTION_NONE, ACTION_START, ACTION_COLLECTED, ACTION_CANCEL, ACTION_REGISTER };
static volatile uint8_t pendingAction = ACTION_NONE;
static float pendingSG = NAN;
static bool bootChecked = false;
static char lastMessage[200] = "";

// Task log row "SG": registered (collection to typing) or cancelled.
static void sendReadingLog(const SGReadingEntry_t &entry, const char *outcome) {
  TaskLogData row = {};
  clearTaskLogAdditionFields(row);
  const DissolvedCO2LogData co2 = getDissolvedCO2LogData();
  const bool registered = entry.state == SG_READING_REGISTERED;
  row.task = "SG";
  row.outcome = outcome;
  row.startEpoch = entry.epoch;
  row.endEpoch = registered ? entry.registeredEpoch : NTPEpoch();
  row.durationSeconds = row.endEpoch > row.startEpoch ? float(row.endEpoch - row.startEpoch) : 0.0f;
  row.temperature = ControlData.temperature;
  row.environmentTemperature = environmentTemp;
  row.atmosphericPressure = Patm;
  row.co2Mode = co2.mode;
  row.gasRate = co2.gasRate;
  row.pressureStart = row.pressureEnd = ControlData.pressure;
  row.pressureEndIso = NAN;
  row.headSpaceBefore = row.headSpaceAfter = CountersData.headSpaceVolume;
  row.deltaH = NAN;
  row.co2NotCounted = NAN;
  row.beerVolume = beerVolume;
  row.dumpedVolume = CountersData.dumpedVolume;
  for (uint8_t i = 0; i < TASK_LOG_PRESSURE_SAMPLES; ++i) row.pressureAfter[i] = NAN;
  row.sgMeasured = entry.sgMeasured;
  row.sgBefore = entry.sgBefore;
  row.co2AdjustMols = registered ? entry.adjustPerLiter * entry.beerVolume : NAN;
  row.co2AdjustPrevMols = entry.prevAdjustPerLiter * co2BeerVolume();
  row.flowLevelCandidate = entry.flowLevelCandidate;
  doTaskDataLog(row);
}

// The CO2 state at the start of the collection; in Fermenting the SG sample
// task (a Dump) runs until the sample is collected.
static void startCollection() {
  if (!readingsAllowed()) {
    snprintf(lastMessage, sizeof(lastMessage), "Not started: SG readings only in Fermenting or Conditioning.");
    return;
  }
  if (sgReadingOpen()) return;
  const bool fermenting = SetPointData.mode == MODE_FERMENTING;
  if (fermenting && isTaskRunning()) {
    snprintf(lastMessage, sizeof(lastMessage), "Not started: finish the active task first.");
    return;
  }
  SGReadingEntry_t entry = {};
  entry.epoch = NTPEpoch();
  entry.sgMeasured = NAN;
  entry.sgBefore = beerSG;
  entry.adjustPerLiter = NAN;
  entry.prevAdjustPerLiter = CountersData.co2AdjustPerLiter;
  entry.ventFlowPerLiter = CountersData.ventFlowPerLiter;
  entry.beerVolume = co2BeerVolume();
  entry.flowLevelFactor = FMTData.flowLevelFactor;
  entry.flowLevelCandidate = NAN;
  entry.mode = SetPointData.mode;
  entry.rawPerLiter = CountersData.CO2MolsProducedPerLiter;
  entry.dilution = CountersData.additionDilution;
  entry.registeredEpoch = 0;
  entry.state = SG_READING_COLLECTING;
  if (SGReadingsRecord.count == SG_READINGS_MAX) { // drop the oldest (never the open one)
    memmove(&SGReadingsRecord.entries[0], &SGReadingsRecord.entries[1],
            (SG_READINGS_MAX - 1) * sizeof(SGReadingEntry_t));
    --SGReadingsRecord.count;
  }
  SGReadingsRecord.entries[SGReadingsRecord.count++] = entry;
  writeSGReadingsRecordToNIV();
  if (fermenting) {
    startSGSampleTask();
    if (!sgSampleTaskActive()) {
      removeOpenEntry();
      snprintf(lastMessage, sizeof(lastMessage), "Not started: the SG sample task could not start.");
      return;
    }
  }
  Serial.printf("[SG] collection started: calculated SG %.5f, CO2 %.5f mol/L\n", entry.sgBefore,
                entry.rawPerLiter);
  lastMessage[0] = '\0';
}

void sgSampleTaskEnded(bool collected) {
  SGReadingEntry_t *entry = openEntry();
  if (!entry) return;
  if (!collected) {
    removeOpenEntry(); // the SG sample row of the Task log says it was cancelled
    snprintf(lastMessage, sizeof(lastMessage), "SG sample cancelled.");
    return;
  }
  if (entry->state != SG_READING_COLLECTING) return;
  entry->state = SG_READING_PENDING;
  writeSGReadingsRecordToNIV();
}

static void markCollected() {
  SGReadingEntry_t *entry = openEntry();
  if (!entry || entry->state != SG_READING_COLLECTING) return;
  if (sgSampleTaskActive()) {
    endDumpTask(); // the Dump accounting, then sgSampleTaskEnded(true)
    return;
  }
  entry->state = SG_READING_PENDING;
  writeSGReadingsRecordToNIV();
}

static void cancelReading() {
  SGReadingEntry_t *entry = openEntry();
  if (!entry) return;
  if (entry->state == SG_READING_COLLECTING && sgSampleTaskActive()) {
    cancelActiveTask(); // the SG sample row, then sgSampleTaskEnded(false)
    return;
  }
  sendReadingLog(*entry, "cancelled");
  removeOpenEntry();
  snprintf(lastMessage, sizeof(lastMessage), "SG reading cancelled.");
}

// The adjustment is the measured CO2 minus the integral at the collection;
// additions since then dilute both (additionDilution).
static void registerReading(float sg) {
  SGReadingEntry_t *entry = openEntry();
  if (!entry || entry->state != SG_READING_PENDING) return;
  if (!readingsAllowed()) {
    snprintf(lastMessage, sizeof(lastMessage), "Not registered: SG readings only in Fermenting or Conditioning.");
    return;
  }
  float sgHigh, sgLow;
  const double target = co2PerLiterForSG(currentFermentationInputs(), sg, &sgHigh, &sgLow);
  if (!isfinite(target)) {
    snprintf(lastMessage, sizeof(lastMessage),
             "Not registered: SG %.4f is outside what this batch can reach (%.4f to %.4f).", sg, sgLow, sgHigh);
    return;
  }
  const double ratio = entry->dilution > 0.0f ? CountersData.additionDilution / entry->dilution : 1.0;
  const double raw = entry->rawPerLiter * ratio;
  const double vented = entry->ventFlowPerLiter * ratio;
  CountersData.co2AdjustPerLiter = target - raw;
  // The whole adjustment as an error of the flow model: its CO2 scales with the factor.
  const double candidate = vented >= CANDIDATE_MIN_VENT_FLOW_PER_LITER
      ? entry->flowLevelFactor * (1.0 + CountersData.co2AdjustPerLiter / vented) : NAN;
  CountersData.flowLevelCandidate = candidate > 0.0 ? float(candidate) : NAN;
  entry->sgMeasured = sg;
  entry->adjustPerLiter = CountersData.co2AdjustPerLiter;
  entry->beerVolume = co2BeerVolume();
  entry->flowLevelCandidate = CountersData.flowLevelCandidate;
  entry->registeredEpoch = NTPEpoch();
  entry->state = SG_READING_REGISTERED;
  calculateFermentationState();
  writeCountersDataToNIV();
  writeSGReadingsRecordToNIV();

  Serial.printf("[SG] measured %.4f, calculated %.5f at the collection -> %.5f; adjustment %.5f -> %.5f mol/L "
                "(%.3f mol), vented flow %.5f mol/L, factor %.4f, candidate %.4f\n",
                sg, entry->sgBefore, beerSG, entry->prevAdjustPerLiter, entry->adjustPerLiter,
                sgAdjustmentMols(), vented, entry->flowLevelFactor, entry->flowLevelCandidate);
  sendReadingLog(*entry, "registered");
  snprintf(lastMessage, sizeof(lastMessage), "Registered: SG %.4f (calculated %.4f). CO2 adjustment %+.1f g.",
           sg, entry->sgBefore, sgAdjustmentMols() * 44.01f);
}

void sgReadingsLoop() {
  if (!bootChecked) {
    // The SG sample task does not survive a reboot: the sample is taken as
    // collected and the reading waits for its SG.
    bootChecked = true;
    SGReadingEntry_t *entry = openEntry();
    if (entry && entry->state == SG_READING_COLLECTING) {
      entry->state = SG_READING_PENDING;
      writeSGReadingsRecordToNIV();
    }
  }
  const uint8_t action = pendingAction;
  if (action == ACTION_NONE) return;
  if (action == ACTION_START) startCollection();
  else if (action == ACTION_COLLECTED) markCollected();
  else if (action == ACTION_CANCEL) cancelReading();
  else if (action == ACTION_REGISTER) registerReading(pendingSG);
  pendingAction = ACTION_NONE;
}

// ===== Pages =====

static const char PAGE_STYLE[] =
  "<style>body{font-family:Arial,sans-serif;margin:20px;background:#f0f0f0}"
  ".container{max-width:700px;margin:0 auto;background:#fff;padding:20px;border-radius:10px;"
  "box-shadow:0 2px 5px rgba(0,0,0,.1)}h1{color:#333;text-align:center}h2{color:#444;font-size:18px}"
  ".form-group{margin-bottom:12px}label{display:block;margin-bottom:4px;color:#666;font-weight:bold}"
  "input{width:100%;padding:8px;border:1px solid #ddd;border-radius:4px;box-sizing:border-box}"
  "button{padding:10px 20px;margin:5px 5px 5px 0;border:none;border-radius:4px;"
  "cursor:pointer;font-size:16px;background:#4CAF50;color:#fff}button.cancel{background:#888}"
  ".msg{background:#fff3cd;border:1px solid #ffc107;border-radius:6px;padding:10px;margin-bottom:12px}"
  "table{border-collapse:collapse;width:100%;font-size:13px}td,th{border:1px solid #ddd;padding:4px;"
  "text-align:right}th{background:#eee}td.l,th.l{text-align:left}tr.open td{background:#fff3cd}"
  ".links{text-align:center;margin-top:16px}</style>";

static void appendf(String &html, const char *format, ...) {
  char line[300];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  html += line;
}

static void actionButton(String &html, const char *action, const char *label, bool cancel) {
  appendf(html, "<form action='/sg/action' method='POST' style='display:inline'>"
                "<input type='hidden' name='action' value='%s'><button type='submit'%s>%s</button></form>",
          action, cancel ? " class='cancel'" : "", label);
}

void handleSGPage(AsyncWebServerRequest *request) {
  const bool busy = pendingAction != ACTION_NONE;
  const SGReadingEntry_t *open = sgReadingOpen() ? &SGReadingsRecord.entries[SGReadingsRecord.count - 1] : nullptr;
  String html;
  html.reserve(6000);
  html += "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
          "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  if (busy) html += "<meta http-equiv='refresh' content='2'>";
  html += "<title>" + pageTitle("SG reading") + "</title>";
  html += PAGE_STYLE;
  html += "</head><body><div class='container'><h1>SG reading</h1>";
  if (busy) html += "<div class='msg'>Processing...</div>";
  else if (lastMessage[0]) appendf(html, "<div class='msg'>%s</div>", lastMessage);

  appendf(html, "<p>Calculated SG %.4f. CO2 adjustment %.3f mol (%.1f g).</p>", beerSG, sgAdjustmentMols(),
          sgAdjustmentMols() * 44.01f);
  if (busy) {
  } else if (open && open->state == SG_READING_COLLECTING) {
    html += "<p><b>Collecting the sample.</b></p>";
    actionButton(html, "collected", "Sample collected", false);
    actionButton(html, "cancel", "Cancel measurement", true);
  } else if (open) {
    appendf(html, "<form action='/sg/action' method='POST'><input type='hidden' name='action' value='register'>"
                  "<div class='form-group'><label>Measured SG (degassed, 20 &deg;C):</label>"
                  "<input type='number' name='sg' step='0.0001' min='%.3f' max='%.3f' required></div>"
                  "<button type='submit'>Register</button></form>", SG_MIN, SG_MAX);
    actionButton(html, "cancel", "Cancel measurement", true);
  } else if (readingsAllowed()) {
    actionButton(html, "start", "Start sample collection", false);
  } else {
    html += "<p><b>SG readings are registered only in Fermenting or Conditioning.</b></p>";
  }

  if (SGReadingsRecord.count > 0) {
    // Calculated: the SG shown at the collection (with the previous adjustment);
    // Change: this reading's step; Adjustment: the total after it.
    html += "<h2>Record</h2><table><tr><th>#</th><th class='l'>Collected</th><th>Measured</th><th>Calculated</th>"
            "<th>Change (g)</th><th>Adjustment (g)</th><th>Factor candidate</th></tr>";
    for (uint8_t i = 0; i < SGReadingsRecord.count; ++i) {
      const SGReadingEntry_t &e = SGReadingsRecord.entries[i];
      char when[20] = "-";
      if (e.epoch) formatLocalEpochISO(e.epoch, when, sizeof(when));
      if (e.state != SG_READING_REGISTERED) {
        appendf(html, "<tr class='open'><td>%u</td><td class='l'>%s</td><td>%s</td><td>%.4f</td><td>-</td>"
                      "<td>-</td><td>-</td></tr>",
                (unsigned)(i + 1), when, e.state == SG_READING_COLLECTING ? "collecting" : "pending", e.sgBefore);
        continue;
      }
      char candidate[12] = "-";
      if (isfinite(e.flowLevelCandidate)) snprintf(candidate, sizeof(candidate), "%.4f", e.flowLevelCandidate);
      appendf(html, "<tr><td>%u</td><td class='l'>%s</td><td>%.4f</td><td>%.4f</td><td>%+.1f</td><td>%+.1f</td>"
                    "<td>%s</td></tr>",
              (unsigned)(i + 1), when, e.sgMeasured, e.sgBefore,
              (e.adjustPerLiter - e.prevAdjustPerLiter) * e.beerVolume * 44.01f,
              e.adjustPerLiter * e.beerVolume * 44.01f, candidate);
    }
    html += "</table>";
    appendf(html, "<p style='font-size:13px;color:#666'>Factor candidate: needs %.1f g/L of CO2 vented by the "
                  "flow model (now %.1f g/L).</p>",
            CANDIDATE_MIN_VENT_FLOW_PER_LITER * 44.01, CountersData.ventFlowPerLiter * 44.01);
  }
  html += "<div class='links'><a href='/tasks'>Tasks</a> | <a href='/menu'>Menu</a></div></div></body></html>";
  request->send(200, "text/html", html);
}

void handleSGAction(AsyncWebServerRequest *request) {
  if (pendingAction != ACTION_NONE) {
    request->redirect("/sg");
    return;
  }
  const String action = request->hasParam("action", true) ? request->getParam("action", true)->value() : String();
  lastMessage[0] = '\0';
  if (action == "start") pendingAction = ACTION_START;
  else if (action == "collected") pendingAction = ACTION_COLLECTED;
  else if (action == "cancel") pendingAction = ACTION_CANCEL;
  else if (action == "register") {
    const float sg = request->hasParam("sg", true) ? request->getParam("sg", true)->value().toFloat() : NAN;
    if (!isfinite(sg) || sg < SG_MIN || sg > SG_MAX) {
      snprintf(lastMessage, sizeof(lastMessage), "Not registered: the SG must be from %.3f to %.3f.", SG_MIN, SG_MAX);
    } else {
      pendingSG = sg;
      pendingAction = ACTION_REGISTER;
    }
  }
  request->redirect("/sg");
}
