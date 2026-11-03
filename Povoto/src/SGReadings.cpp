// SG readings (docs/sg-readings.md). The operator types a measured, degassed
// SG; loop() inverts the extract model for the produced CO2 that gives it and
// keeps the difference to the integral as the CO2 adjustment of the batch. The
// flowLevelFactor that would explain it is logged, never applied.
#include <Arduino.h>
#include <math.h>
#include <ESPAsyncWebServer.h>
#include "SGReadings.h"
#include "Additions.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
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
  return float(CountersData.co2AdjustPerLiter * beerVolume);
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

// ===== Graphs =====

// Each stored point has the SG of its own integral plus the adjustment then in
// force, a(t). Up to the last reading the candidate replaces that adjustment
// by k · e_L(t), the error of the flow model growing with the vented CO2; the
// two agree at the reading, so the line has no step there. SG and ABV are
// almost linear in the CO2: one slope, at the current state.
// Same limits in the cloud (cloud/src/format.ts).
float sgReadingFactor(float og, float sgMeasured, float sgBefore) {
  if (!isfinite(og) || !isfinite(sgMeasured) || !isfinite(sgBefore)) return 1.0f;
  const float before = og - sgBefore;
  if (before < 0.002f) return 1.0f; // too early: the drop is mostly the error of the reading
  const float factor = (og - sgMeasured) / before;
  return factor >= 0.5f && factor <= 1.5f ? factor : 1.0f;
}

GraphSGCorrection graphSGCorrection() {
  GraphSGCorrection c = {};
  c.og = BatchData.batchOG;
  if (!isfinite(c.og) || c.og <= 0.0f) return c;
  for (uint8_t i = 0; i < SGReadingsRecord.count && i < SG_READINGS_MAX; ++i) {
    const SGReadingEntry_t &entry = SGReadingsRecord.entries[i];
    c.epoch[c.count] = entry.epoch;
    c.factor[c.count] = sgReadingFactor(c.og, entry.sgMeasured, entry.sgBefore);
    ++c.count;
  }
  return c;
}

// Each reading rescales the points stored up to it: the points before the
// first of two readings take both factors, so the line has no step.
void graphApplySGCorrection(GraphHistoryPoint &point, const GraphSGCorrection &c) {
  if (point.flags & GRAPH_SYNTHETIC) return;
  float factor = 1.0f;
  for (uint8_t i = 0; i < c.count; ++i) {
    if (point.epoch <= c.epoch[i]) factor *= c.factor[i];
  }
  if (factor == 1.0f) return;
  if (isfinite(point.sg)) point.sg = c.og - (c.og - point.sg) * factor;
  if (isfinite(point.abv)) point.abv *= factor;
}

// ===== Registration (loop) =====

static volatile bool pending = false;
static float pendingSG = NAN;
static char lastMessage[200] = "";

static void sendReadingLog(const SGReadingEntry_t &entry) {
  TaskLogData row = {};
  clearTaskLogAdditionFields(row);
  const DissolvedCO2LogData co2 = getDissolvedCO2LogData();
  row.task = "SG";
  row.outcome = "registered";
  row.startEpoch = row.endEpoch = entry.epoch;
  row.durationSeconds = 0.0f;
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
  row.co2AdjustMols = entry.adjustPerLiter * entry.beerVolume;
  row.co2AdjustPrevMols = entry.prevAdjustPerLiter * entry.beerVolume;
  row.flowLevelCandidate = entry.flowLevelCandidate;
  doTaskDataLog(row);
}

static void applyReading(float sg) {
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

  SGReadingEntry_t entry = {};
  entry.epoch = NTPEpoch();
  entry.sgMeasured = sg;
  entry.sgBefore = beerSG;
  entry.prevAdjustPerLiter = CountersData.co2AdjustPerLiter;
  CountersData.co2AdjustPerLiter = target - CountersData.CO2MolsProducedPerLiter;
  entry.adjustPerLiter = CountersData.co2AdjustPerLiter;
  entry.ventFlowPerLiter = CountersData.ventFlowPerLiter;
  entry.beerVolume = beerVolume;
  entry.flowLevelFactor = FMTData.flowLevelFactor;
  // The whole adjustment as an error of the flow model: its CO2 scales with the factor.
  const double vented = CountersData.ventFlowPerLiter;
  const double candidate = vented >= CANDIDATE_MIN_VENT_FLOW_PER_LITER
      ? FMTData.flowLevelFactor * (1.0 + CountersData.co2AdjustPerLiter / vented) : NAN;
  CountersData.flowLevelCandidate = candidate > 0.0 ? float(candidate) : NAN;
  entry.flowLevelCandidate = CountersData.flowLevelCandidate;
  entry.mode = SetPointData.mode;
  calculateFermentationState();
  writeCountersDataToNIV();

  if (SGReadingsRecord.count == SG_READINGS_MAX) { // drop the oldest
    memmove(&SGReadingsRecord.entries[0], &SGReadingsRecord.entries[1],
            (SG_READINGS_MAX - 1) * sizeof(SGReadingEntry_t));
    --SGReadingsRecord.count;
  }
  SGReadingsRecord.entries[SGReadingsRecord.count++] = entry;
  writeSGReadingsRecordToNIV();

  Serial.printf("[SG] measured %.4f, calculated %.5f -> %.5f; adjustment %.5f -> %.5f mol/L "
                "(%.3f mol), vented flow %.5f mol/L, factor %.4f, candidate %.4f\n",
                sg, entry.sgBefore, beerSG, entry.prevAdjustPerLiter, entry.adjustPerLiter,
                sgAdjustmentMols(), vented, FMTData.flowLevelFactor, entry.flowLevelCandidate);
  sendReadingLog(entry);
  snprintf(lastMessage, sizeof(lastMessage), "Registered: SG %.4f (calculated %.4f). CO2 adjustment %+.1f g.",
           sg, entry.sgBefore, sgAdjustmentMols() * 44.01f);
}

void sgReadingsLoop() {
  if (!pending) return;
  applyReading(pendingSG);
  pending = false;
}

// ===== Pages =====

static const char PAGE_STYLE[] =
  "<style>body{font-family:Arial,sans-serif;margin:20px;background:#f0f0f0}"
  ".container{max-width:700px;margin:0 auto;background:#fff;padding:20px;border-radius:10px;"
  "box-shadow:0 2px 5px rgba(0,0,0,.1)}h1{color:#333;text-align:center}h2{color:#444;font-size:18px}"
  ".form-group{margin-bottom:12px}label{display:block;margin-bottom:4px;color:#666;font-weight:bold}"
  "input{width:100%;padding:8px;border:1px solid #ddd;border-radius:4px;box-sizing:border-box}"
  "button{padding:10px 20px;margin:5px 5px 5px 0;border:none;border-radius:4px;"
  "cursor:pointer;font-size:16px;background:#4CAF50;color:#fff}"
  ".msg{background:#fff3cd;border:1px solid #ffc107;border-radius:6px;padding:10px;margin-bottom:12px}"
  "table{border-collapse:collapse;width:100%;font-size:13px}td,th{border:1px solid #ddd;padding:4px;"
  "text-align:right}th{background:#eee}td.l,th.l{text-align:left}.links{text-align:center;margin-top:16px}"
  "</style>";

static void appendf(String &html, const char *format, ...) {
  char line[300];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  html += line;
}

void handleSGPage(AsyncWebServerRequest *request) {
  const bool busy = pending;
  String html;
  html.reserve(5000);
  html += "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
          "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  if (busy) html += "<meta http-equiv='refresh' content='2'>";
  html += "<title>SG readings</title>";
  html += PAGE_STYLE;
  html += "</head><body><div class='container'><h1>SG readings</h1>";
  if (busy) html += "<div class='msg'>Processing...</div>";
  else if (lastMessage[0]) appendf(html, "<div class='msg'>%s</div>", lastMessage);

  appendf(html, "<p>Calculated SG %.4f. CO2 adjustment %.3f mol (%.1f g).</p>", beerSG, sgAdjustmentMols(),
          sgAdjustmentMols() * 44.01f);
  if (!readingsAllowed()) {
    html += "<p><b>SG readings are registered only in Fermenting or Conditioning.</b></p>";
  } else {
    appendf(html, "<form action='/sg/add' method='POST'><div class='form-group'>"
                  "<label>Measured SG (degassed, 20 &deg;C):</label><input type='number' name='sg' "
                  "step='0.0001' min='%.3f' max='%.3f' required></div>"
                  "<button type='submit'>Register</button></form>", SG_MIN, SG_MAX);
  }

  if (SGReadingsRecord.count > 0) {
    html += "<h2>Record</h2><table><tr><th>#</th><th class='l'>Time</th><th>Measured</th><th>Calculated</th>"
            "<th>Adjustment (g)</th><th>Factor candidate</th></tr>";
    for (uint8_t i = 0; i < SGReadingsRecord.count; ++i) {
      const SGReadingEntry_t &e = SGReadingsRecord.entries[i];
      char when[20] = "-";
      if (e.epoch) formatLocalEpochISO(e.epoch, when, sizeof(when));
      char candidate[12] = "-";
      if (isfinite(e.flowLevelCandidate)) snprintf(candidate, sizeof(candidate), "%.4f", e.flowLevelCandidate);
      appendf(html, "<tr><td>%u</td><td class='l'>%s</td><td>%.4f</td><td>%.4f</td><td>%+.1f</td><td>%s</td></tr>",
              (unsigned)(i + 1), when, e.sgMeasured, e.sgBefore, e.adjustPerLiter * e.beerVolume * 44.01f,
              candidate);
    }
    html += "</table>";
  }
  html += "<div class='links'><a href='/tasks'>Tasks</a> | <a href='/menu'>Menu</a></div></div></body></html>";
  request->send(200, "text/html", html);
}

void handleSGAdd(AsyncWebServerRequest *request) {
  if (pending) {
    request->redirect("/sg");
    return;
  }
  const float sg = request->hasParam("sg", true) ? request->getParam("sg", true)->value().toFloat() : NAN;
  if (!isfinite(sg) || sg < SG_MIN || sg > SG_MAX) {
    snprintf(lastMessage, sizeof(lastMessage), "Not registered: the SG must be from %.3f to %.3f.", SG_MIN, SG_MAX);
    request->redirect("/sg");
    return;
  }
  pendingSG = sg;
  pending = true;
  request->redirect("/sg");
}
