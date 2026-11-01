// [ADDITIONS] Material additions (docs/additions.md, spec docs/spec_adicoes.md).
// The page validates and queues a request; loop() applies it, so the
// per-liter state is never changed while the CO2 integral is being updated.
#include <Arduino.h>
#include <math.h>
#include <ESPAsyncWebServer.h>
#include "Additions.h"
#include "PovotoData.h"
#include "PovotoCommon.h"
#include "PressureControl.h"
#include "datalog.h"

// From IOTK_NTP. Not #included: this file is among the first ones the
// PlatformIO LDF scans (see AtmosphericPressure.cpp).
unsigned long int NTPEpoch();

static constexpr float ETHANOL_DENSITY_G_ML = 0.78924f; // 20 C (OIML)
static constexpr float WATER_DENSITY_KG_L = 0.9982f;    // 20 C, as in calculateFermentationState()
static constexpr float MAX_ADDITION_ABV = 96.0f;
static constexpr unsigned long LIQUID_TASK_VALID_MS = 24UL * 3600UL * 1000UL;

// CO2 per g of extract: Balling (2.0665 g extract -> 0.9565 g CO2) and Pasteur
// (1860: 100 g sucrose -> 49.4 g CO2; 100 g sucrose = 105.26 g hexose).
static constexpr float BALLING_CO2_PER_EXTRACT = 0.9565f / 2.0665f;
static constexpr float SUCROSE_CO2_PER_G = 0.494f;
static constexpr float GLUCOSE_CO2_PER_G = SUCROSE_CO2_PER_G / 1.0526f;

struct AdditionTypeInfo {
  const char *label;
  const char *logName;
  float extractFraction; // y (NAN = typed by the operator)
  float litersPerKg;     // dissolved volume (NAN = Va required)
  float co2Factor;       // CO2 yield relative to Balling's
};

// Dissolved volumes from the partial specific volumes at infinite dilution:
// sucrose and glucose 0.62 L/kg; the monohydrate is 90.9% glucose + 9.1% water;
// DME (maltose 0.61 L/kg, 3% water); honey (82% sugars, 18% water).
static const AdditionTypeInfo ADDITION_TYPES[ADDITION_TYPE_COUNT] = {
  {"Sucrose", "sucrose", 1.00f, 0.62f, SUCROSE_CO2_PER_G / BALLING_CO2_PER_EXTRACT},
  {"Dextrose monohydrate", "dextrose", 0.909f, 0.65f, GLUCOSE_CO2_PER_G / BALLING_CO2_PER_EXTRACT},
  {"Honey", "honey", 0.80f, 0.69f, GLUCOSE_CO2_PER_G / BALLING_CO2_PER_EXTRACT},
  {"DME", "DME", 0.97f, 0.62f, 1.0f},
  {"Other / wort", "other", NAN, NAN, 1.0f},
};

// ===== Calculation =====

float waterEthanolSG(float massFraction) {
  // OIML R 22 (1975), density at 20 C (kg/m3) as a polynomial of the mass
  // fraction; checked against its Table I in tests/additions_bench.py.
  static const double A[12] = {
    998.20123, -192.9769495, 389.1238958, -1668.103923, 13522.15441, -88292.78388,
    306287.4042, -613838.1234, 747017.2998, -547846.1354, 223446.0334, -39032.85426};
  if (!isfinite(massFraction)) return 1.0f;
  const double w = massFraction < 0.0f ? 0.0 : massFraction > 1.0f ? 1.0 : massFraction;
  double density = 0.0;
  for (int i = 11; i >= 0; --i) density = density * w + A[i];
  return (float)(density / A[0]);
}

// g of extract in a liter of wort of p degrees Plato (as calculateFermentationState()).
static float extractPerLiterG(float plato) {
  return 1000.0f * (ApparentPlatoToSG(plato) * WATER_DENSITY_KG_L) * plato / 100.0f;
}

float equivalentOriginalPlato() {
  const float oe0 = SGToApparentPlato(BatchData.batchOG);
  if (CountersData.additionDilution == 1.0 && CountersData.addedExtractPerLiterG == 0.0) return oe0;
  const float extract = (float)(extractPerLiterG(oe0) * CountersData.additionDilution +
                                CountersData.addedExtractPerLiterG);
  // Fixed point: SG(P) depends weakly on P (contraction ~0.04).
  float plato = oe0;
  for (int i = 0; i < 8; ++i)
    plato = 100.0f * extract / (1000.0f * ApparentPlatoToSG(plato) * WATER_DENSITY_KG_L);
  if (!isfinite(plato) || plato < 0.0f || plato > 60.0f) return oe0;
  return plato;
}

void additionsCreditCO2(double co2MolsPerLiter) {
  const double pool = CountersData.addSugarPoolGL + CountersData.addSugarPoolExcessGL;
  if (!(co2MolsPerLiter > 0.0) || !(CountersData.addSugarPoolGL > 0.0) || !(pool > 0.0)) return;
  const double ballingExtract = 44.0095 * co2MolsPerLiter * 2.0665 / 0.9565;
  const double fraction = fmin(ballingExtract, pool) / pool;
  CountersData.addCO2ExcessGL += CountersData.addSugarPoolExcessGL * fraction;
  CountersData.addSugarPoolGL *= 1.0 - fraction;
  CountersData.addSugarPoolExcessGL *= 1.0 - fraction;
  if (CountersData.addSugarPoolGL < 1e-9) {
    CountersData.addSugarPoolGL = 0.0;
    CountersData.addSugarPoolExcessGL = 0.0;
  }
}

AdditionsTotals additionsTotals() {
  AdditionsTotals totals = {AdditionsRecord.count, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  for (uint8_t i = 0; i < AdditionsRecord.count; ++i) {
    totals.volumeL += AdditionsRecord.entries[i].volumeAdded;
    totals.extractG += AdditionsRecord.entries[i].extractG;
    totals.ethanolG += AdditionsRecord.entries[i].ethanolG;
  }
  totals.oeEq = equivalentOriginalPlato();
  totals.addedPlato = totals.oeEq - SGToApparentPlato(BatchData.batchOG);
  return totals;
}

// ===== Beer volume before the addition =====

static float liquidStartBeerVolumeL = NAN;
static unsigned long liquidStartMillis = 0;
static uint32_t liquidStartReliefCount = 0;

void additionsLiquidTaskStarted() {
  liquidStartBeerVolumeL = beerVolume;
  liquidStartMillis = millis();
  liquidStartReliefCount = CountersData.totalReliefCount;
}

static bool liquidTaskRecent() {
  return isfinite(liquidStartBeerVolumeL) && liquidStartBeerVolumeL > 0.0f &&
         millis() - liquidStartMillis < LIQUID_TASK_VALID_MS;
}

static float volumeBeforeAddition() {
  return liquidTaskRecent() ? liquidStartBeerVolumeL : beerVolume;
}

// ===== Requests from the page =====

struct AdditionRequest {
  float volumeAdded;     // L, NAN = from the mass
  float massG;
  float extractFraction; // Other (mass form)
  float liquidSG;        // liquid form
  float abv;
  uint8_t form;
  uint8_t type;
  char note[ADDITION_NOTE_SIZE];
};

static constexpr uint8_t ACTION_NONE = 0, ACTION_ADD = 1, ACTION_UNDO = 2;
static AdditionRequest pendingRequest;
static volatile uint8_t pendingAction = ACTION_NONE;
static char lastMessage[200] = "";

static void sendAdditionLog(const AdditionEntry_t &entry, const char *outcome, float headspaceBefore) {
  TaskLogData row = {};
  clearTaskLogAdditionFields(row);
  const DissolvedCO2LogData co2 = getDissolvedCO2LogData();
  row.task = "Addition";
  row.outcome = outcome;
  row.startEpoch = row.endEpoch = NTPEpoch();
  row.durationSeconds = 0.0f;
  row.temperature = ControlData.temperature;
  row.environmentTemperature = environmentTemp;
  row.atmosphericPressure = Patm;
  row.co2Mode = co2.mode;
  row.gasRate = co2.gasRate;
  row.pressureStart = row.pressureEnd = ControlData.pressure;
  row.pressureEndIso = NAN;
  row.headSpaceBefore = headspaceBefore;
  row.headSpaceAfter = CountersData.headSpaceVolume;
  row.deltaH = NAN;
  row.beerVolume = beerVolume;
  row.dumpedVolume = CountersData.dumpedVolume;
  for (uint8_t i = 0; i < TASK_LOG_PRESSURE_SAMPLES; ++i) row.pressureAfter[i] = NAN;
  row.addVolumeBefore = entry.volumeBefore;
  row.addVolume = entry.volumeAdded;
  row.addExtractG = entry.extractG;
  row.addEthanolG = entry.ethanolG;
  row.addABV = entry.abv;
  row.addForm = entry.form == ADDITION_FORM_LIQUID ? "liquid" : "mass";
  row.addType = ADDITION_TYPES[entry.type < ADDITION_TYPE_COUNT ? entry.type : ADDITION_TYPE_OTHER].logName;
  row.addCO2Factor = entry.co2Factor;
  row.addOEeq = equivalentOriginalPlato();
  row.addSGAfter = beerSG;
  row.addHeadspaceShift = entry.headspaceShifted;
  row.addNote = entry.note;
  doTaskDataLog(row);
}

static void applyAddition(const AdditionRequest &request) {
  if (SetPointData.mode != MODE_FERMENTING) {
    snprintf(lastMessage, sizeof(lastMessage), "Not registered: additions only in Fermenting.");
    return;
  }
  if (AdditionsRecord.count >= ADDITIONS_MAX) {
    snprintf(lastMessage, sizeof(lastMessage), "Not registered: the record is full (%u additions).",
             (unsigned)ADDITIONS_MAX);
    return;
  }
  const bool fromLiquidTask = liquidTaskRecent();
  const float volumeBefore = volumeBeforeAddition();
  if (!isfinite(volumeBefore) || volumeBefore <= 0.0f) {
    snprintf(lastMessage, sizeof(lastMessage), "Not registered: the beer volume is unknown.");
    return;
  }
  const uint8_t type = request.type < ADDITION_TYPE_COUNT ? request.type : ADDITION_TYPE_OTHER;
  const AdditionTypeInfo &info = ADDITION_TYPES[type];
  float volumeAdded = request.volumeAdded;
  if (!isfinite(volumeAdded))
    volumeAdded = isfinite(info.litersPerKg) ? request.massG / 1000.0f * info.litersPerKg : 0.0f;
  if (volumeBefore + volumeAdded > FMTData.FMTVolume) {
    snprintf(lastMessage, sizeof(lastMessage),
             "Not registered: %.2f + %.2f L is more than the fermenter (%.2f L).",
             volumeBefore, volumeAdded, FMTData.FMTVolume);
    return;
  }
  const float ethanolG = volumeAdded * 1000.0f * request.abv / 100.0f * ETHANOL_DENSITY_G_ML;
  float extractG = 0.0f;
  if (request.form == ADDITION_FORM_MASS) {
    extractG = request.massG * (type == ADDITION_TYPE_OTHER ? request.extractFraction : info.extractFraction);
  } else {
    // A reading with alcohol: Tabarie's principle gives the gravity of the extract alone.
    float sg = request.liquidSG;
    if (ethanolG > 0.0f)
      sg -= waterEthanolSG(ethanolG / (volumeAdded * 1000.0f * sg * WATER_DENSITY_KG_L)) - 1.0f;
    extractG = volumeAdded * 1000.0f * sg * WATER_DENSITY_KG_L * SGToApparentPlato(sg) / 100.0f;
  }
  if (!isfinite(extractG) || extractG < 0.0f) extractG = 0.0f;
  if (extractG <= 0.0f && ethanolG <= 0.0f && volumeAdded <= 0.0f) {
    snprintf(lastMessage, sizeof(lastMessage), "Not registered: nothing was added.");
    return;
  }
  const float co2Factor = extractG > 0.0f ? info.co2Factor : 1.0f;

  // Mass balance per liter of the mixture (docs/additions.md, section 4).
  const double total = (double)volumeBefore + volumeAdded;
  const double f = volumeBefore / total;
  CountersData.additionDilution *= f;
  CountersData.addedExtractPerLiterG = CountersData.addedExtractPerLiterG * f + extractG / total;
  CountersData.addedEthanolPerLiterG = CountersData.addedEthanolPerLiterG * f + ethanolG / total;
  CountersData.CO2MolsProducedPerLiter *= f;
  CountersData.addSugarPoolGL *= f;
  CountersData.addSugarPoolExcessGL *= f;
  CountersData.addCO2ExcessGL *= f;
  if (extractG > 0.0f && co2Factor != 1.0f) {
    CountersData.addSugarPoolGL += extractG / total;
    CountersData.addSugarPoolExcessGL += extractG * (co2Factor - 1.0f) / total;
  }

  // Headspace: provisional H - Va before any relief measured the new volume.
  const float headspaceBefore = CountersData.headSpaceVolume;
  bool headspaceShifted = false;
  if (fromLiquidTask) {
    if (volumeAdded > 0.0f && CountersData.totalReliefCount == liquidStartReliefCount)
      headspaceShifted = shiftHeadspaceForAddition(-volumeAdded);
    liquidStartBeerVolumeL = volumeBefore + volumeAdded; // a second addition in the same task
  } else {
    clearDailyHeadspace("addition"); // the EMA reconverges, as after a Liquid task
  }
  if (extractG > 0.0f) notifyFermentablesAdded();
  calculateFermentationState();

  AdditionEntry_t &entry = AdditionsRecord.entries[AdditionsRecord.count];
  entry = {};
  entry.epoch = NTPEpoch();
  entry.volumeBefore = volumeBefore;
  entry.volumeAdded = volumeAdded;
  entry.extractG = extractG;
  entry.ethanolG = ethanolG;
  entry.abv = request.abv;
  entry.co2Factor = co2Factor;
  entry.oeEq = equivalentOriginalPlato();
  entry.sgAfter = beerSG;
  entry.reliefCount = CountersData.totalReliefCount;
  entry.form = request.form;
  entry.type = type;
  entry.headspaceShifted = headspaceShifted ? 1 : 0;
  memcpy(entry.note, request.note, sizeof(entry.note));
  entry.note[ADDITION_NOTE_SIZE - 1] = '\0';
  AdditionsRecord.count++;
  writeCountersDataToNIV();
  writeAdditionsRecordToNIV();

  Serial.printf("[ADDITIONS] registered: V %.3f L (%s), Va %.3f L, extract %.1f g (%s, %s, CO2 factor %.3f), "
                "ethanol %.1f g (ABV %.1f%%), f %.6f, D %.6f, A %.3f g/L, X %.3f g/L, pool %.3f/%.3f g/L, "
                "Q %.3f g/L, OE eq %.3f P, SG %.5f, headspace %s\n",
                volumeBefore, fromLiquidTask ? "liquid task" : "current", volumeAdded, extractG,
                info.logName, request.form == ADDITION_FORM_LIQUID ? "liquid" : "mass", co2Factor,
                ethanolG, request.abv, f, CountersData.additionDilution, CountersData.addedExtractPerLiterG,
                CountersData.addedEthanolPerLiterG, CountersData.addSugarPoolGL,
                CountersData.addSugarPoolExcessGL, CountersData.addCO2ExcessGL, entry.oeEq, beerSG,
                headspaceShifted ? "shifted" : "kept");
  sendAdditionLog(entry, "registered", headspaceBefore);
  snprintf(lastMessage, sizeof(lastMessage),
           "Registered: %.2f L, %.0f g of extract, %.0f g of ethanol. Equivalent OE %.3f P, SG %.4f.",
           volumeAdded, extractG, ethanolG, entry.oeEq, beerSG);
}

static void undoLastAddition() {
  if (AdditionsRecord.count == 0) {
    snprintf(lastMessage, sizeof(lastMessage), "Nothing to undo.");
    return;
  }
  const AdditionEntry_t entry = AdditionsRecord.entries[AdditionsRecord.count - 1];
  const double total = (double)entry.volumeBefore + entry.volumeAdded;
  const double f = entry.volumeBefore / total;
  CountersData.additionDilution /= f;
  CountersData.addedExtractPerLiterG = fmax(0.0, CountersData.addedExtractPerLiterG - entry.extractG / total) / f;
  CountersData.addedEthanolPerLiterG = fmax(0.0, CountersData.addedEthanolPerLiterG - entry.ethanolG / total) / f;
  CountersData.CO2MolsProducedPerLiter /= f;
  if (entry.extractG > 0.0f && entry.co2Factor != 1.0f) {
    CountersData.addSugarPoolGL = fmax(0.0, CountersData.addSugarPoolGL - entry.extractG / total);
    CountersData.addSugarPoolExcessGL = fmax(0.0, CountersData.addSugarPoolExcessGL -
                                                 entry.extractG * (entry.co2Factor - 1.0f) / total);
  }
  CountersData.addSugarPoolGL /= f;
  CountersData.addSugarPoolExcessGL /= f;
  CountersData.addCO2ExcessGL /= f;
  AdditionsRecord.count--;
  if (AdditionsRecord.count == 0) { // exactly no additions
    CountersData.additionDilution = 1.0;
    CountersData.addedExtractPerLiterG = 0.0;
    CountersData.addedEthanolPerLiterG = 0.0;
    CountersData.addSugarPoolGL = 0.0;
    CountersData.addSugarPoolExcessGL = 0.0;
    CountersData.addCO2ExcessGL = 0.0;
  } else if (CountersData.additionDilution > 1.0) {
    CountersData.additionDilution = 1.0;
  }

  const float headspaceBefore = CountersData.headSpaceVolume;
  bool headspaceRestored = false;
  if (entry.headspaceShifted && CountersData.totalReliefCount == entry.reliefCount)
    headspaceRestored = shiftHeadspaceForAddition(entry.volumeAdded);
  calculateFermentationState();
  writeCountersDataToNIV();
  writeAdditionsRecordToNIV();

  Serial.printf("[ADDITIONS] undone: Va %.3f L, extract %.1f g, ethanol %.1f g; D %.6f, A %.3f g/L, "
                "X %.3f g/L, Q %.3f g/L, OE eq %.3f P, SG %.5f, headspace %s\n",
                entry.volumeAdded, entry.extractG, entry.ethanolG, CountersData.additionDilution,
                CountersData.addedExtractPerLiterG, CountersData.addedEthanolPerLiterG,
                CountersData.addCO2ExcessGL, equivalentOriginalPlato(), beerSG,
                headspaceRestored ? "restored" : "kept");
  AdditionEntry_t logged = entry;
  logged.headspaceShifted = headspaceRestored ? 1 : 0;
  sendAdditionLog(logged, "undone", headspaceBefore);
  snprintf(lastMessage, sizeof(lastMessage), "Last addition undone (%.2f L, %.0f g of extract). SG %.4f.",
           entry.volumeAdded, entry.extractG, beerSG);
}

void additionsLoop() {
  const uint8_t action = pendingAction;
  if (action == ACTION_NONE) return;
  if (action == ACTION_ADD) applyAddition(pendingRequest);
  else if (action == ACTION_UNDO) undoLastAddition();
  pendingAction = ACTION_NONE;
}

// ===== Pages =====

static const char PAGE_STYLE[] =
  "<style>body{font-family:Arial,sans-serif;margin:20px;background:#f0f0f0}"
  ".container{max-width:700px;margin:0 auto;background:#fff;padding:20px;border-radius:10px;"
  "box-shadow:0 2px 5px rgba(0,0,0,.1)}h1{color:#333;text-align:center}h2{color:#444;font-size:18px}"
  ".form-group{margin-bottom:12px}label{display:block;margin-bottom:4px;color:#666;font-weight:bold}"
  "input,select{width:100%;padding:8px;border:1px solid #ddd;border-radius:4px;box-sizing:border-box}"
  "input[type=radio]{width:auto}button{padding:10px 20px;margin:5px 0;border:none;border-radius:4px;"
  "cursor:pointer;font-size:16px;background:#4CAF50;color:#fff}.undo{background:#c62828}"
  ".msg{background:#fff3cd;border:1px solid #ffc107;border-radius:6px;padding:10px;margin-bottom:12px}"
  "fieldset{border:1px solid #ddd;border-radius:6px;margin-bottom:12px}"
  "table{border-collapse:collapse;width:100%;font-size:13px}td,th{border:1px solid #ddd;padding:4px;"
  "text-align:right}th{background:#eee}td.l{text-align:left}.links{text-align:center;margin-top:16px}"
  "</style>";

static void appendf(String &html, const char *format, ...) {
  char line[320];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  html += line;
}

void handleAdditionsPage(AsyncWebServerRequest *request) {
  const bool pending = pendingAction != ACTION_NONE;
  String html;
  html.reserve(9000);
  html += "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
          "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  if (pending) html += "<meta http-equiv='refresh' content='2'>";
  html += "<title>Additions</title>";
  html += PAGE_STYLE;
  html += "</head><body><div class='container'><h1>Additions</h1>";
  if (pending) html += "<div class='msg'>Processing...</div>";
  else if (lastMessage[0]) appendf(html, "<div class='msg'>%s</div>", lastMessage);

  const AdditionsTotals totals = additionsTotals();
  appendf(html, "<p>%u additions: %.2f L, %.0f g of extract, %.0f g of ethanol.<br>"
                "Equivalent OE %.3f &deg;P (%+.3f &deg;P). SG %.4f, ABV %.2f%%.</p>",
          (unsigned)totals.count, totals.volumeL, totals.extractG, totals.ethanolG,
          totals.oeEq, totals.addedPlato, beerSG, beerABV);
  if (totals.count > 0) {
    const AdditionEntry_t &last = AdditionsRecord.entries[totals.count - 1];
    appendf(html, "<p>Beer volume now %.2f L (last addition: %.2f + %.2f L).</p>",
            beerVolume, last.volumeBefore, last.volumeAdded);
  }

  if (SetPointData.mode != MODE_FERMENTING) {
    html += "<p><b>Additions are registered only in Fermenting.</b></p>";
  } else {
    appendf(html, "<p>Beer volume before the addition: <b>%.2f L</b> (%s).<br>"
                  "Start a Liquid addition task, add, finish the task, then register here.</p>",
            volumeBeforeAddition(), liquidTaskRecent() ? "start of the Liquid task" : "current");
    html += "<form action='/additions/add' method='POST'>"
            "<div class='form-group'><label>Volume added (L, empty = from the mass):</label>"
            "<input type='number' name='va' step='any' min='0'></div>"
            "<div class='form-group'><label>Alcohol of the material (% ABV):</label>"
            "<input type='number' name='abv' step='any' min='0' max='96' value='0'></div>"
            "<div class='form-group'><label>Type:</label><select name='type'>";
    for (uint8_t i = 0; i < ADDITION_TYPE_COUNT; ++i)
      appendf(html, "<option value='%u'>%s</option>", (unsigned)i, ADDITION_TYPES[i].label);
    html += "</select></div>"
            "<fieldset><legend><label><input type='radio' name='form' value='mass' checked> Mass</label></legend>"
            "<div class='form-group'><label>Mass (g):</label><input type='number' name='mass' step='any' min='0'></div>"
            "<div class='form-group'><label>Extract fraction (Other only, 0-1):</label>"
            "<input type='number' name='y' step='any' min='0' max='1'></div></fieldset>"
            "<fieldset><legend><label><input type='radio' name='form' value='liquid'> Liquid with gravity</label></legend>"
            "<div class='form-group'><label>Gravity of the liquid:</label><input type='number' name='gravity' step='any'></div>"
            "<div class='form-group'><select name='unit'><option value='sg'>SG</option>"
            "<option value='plato'>&deg;P / &deg;Brix</option></select></div></fieldset>"
            "<div class='form-group'><label>Note:</label><input type='text' name='note' maxlength='23'></div>"
            "<button type='submit'>Register</button></form>";
  }

  if (totals.count > 0) {
    html += "<h2>Record</h2><table><tr><th>#</th><th>Time</th><th>V (L)</th><th>Va (L)</th>"
            "<th>Extract (g)</th><th>Ethanol (g)</th><th>Type</th><th>OE eq</th><th>SG after</th>"
            "<th>Note</th></tr>";
    for (uint8_t i = 0; i < totals.count; ++i) {
      const AdditionEntry_t &e = AdditionsRecord.entries[i];
      char when[20] = "-";
      if (e.epoch) formatLocalEpochISO(e.epoch, when, sizeof(when));
      appendf(html, "<tr><td>%u</td><td class='l'>%s</td><td>%.2f</td><td>%.3f</td><td>%.0f</td><td>%.0f</td>"
                    "<td class='l'>%s%s</td><td>%.3f</td><td>%.4f</td><td class='l'>%s</td></tr>",
              (unsigned)(i + 1), when, e.volumeBefore, e.volumeAdded, e.extractG, e.ethanolG,
              ADDITION_TYPES[e.type < ADDITION_TYPE_COUNT ? e.type : ADDITION_TYPE_OTHER].logName,
              e.form == ADDITION_FORM_LIQUID ? " (liquid)" : "", e.oeEq, e.sgAfter, e.note);
    }
    html += "</table><form action='/additions/undo' method='POST' "
            "onsubmit=\"return confirm('Undo the last addition?')\">"
            "<button type='submit' class='undo'>Undo last addition</button></form>";
  }
  html += "<div class='links'><a href='/batch'>Batch</a> | <a href='/tasks'>Tasks</a> | "
          "<a href='/menu'>Menu</a></div></div></body></html>";
  request->send(200, "text/html", html);
}

static bool readFloatParam(AsyncWebServerRequest *request, const char *name, float &value) {
  if (!request->hasParam(name, true)) return false;
  String text = request->getParam(name, true)->value();
  text.trim();
  if (text.length() == 0) return false;
  value = text.toFloat();
  return true;
}

static void sendError(AsyncWebServerRequest *request, const char *message) {
  String html = "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
                "<meta name='viewport' content='width=device-width, initial-scale=1'><title>Additions</title>";
  html += PAGE_STYLE;
  html += "</head><body><div class='container'><h1>Additions</h1><div class='msg'>";
  html += message;
  html += "</div><div class='links'><a href='/additions'>Back</a></div></div></body></html>";
  request->send(400, "text/html", html);
}

void handleAdditionsAdd(AsyncWebServerRequest *request) {
  if (pendingAction != ACTION_NONE) {
    sendError(request, "The previous request is still being processed.");
    return;
  }
  AdditionRequest rq = {};
  rq.volumeAdded = NAN;
  rq.extractFraction = NAN;
  rq.liquidSG = NAN;
  float value = 0.0f;
  if (readFloatParam(request, "va", value)) {
    if (!isfinite(value) || value < 0.0f) { sendError(request, "Invalid volume."); return; }
    rq.volumeAdded = value;
  }
  rq.abv = 0.0f;
  if (readFloatParam(request, "abv", value)) {
    if (!isfinite(value) || value < 0.0f || value > MAX_ADDITION_ABV) {
      sendError(request, "The alcohol must be between 0 and 96% ABV.");
      return;
    }
    rq.abv = value;
  }
  rq.type = ADDITION_TYPE_OTHER;
  if (request->hasParam("type", true)) {
    const long type = request->getParam("type", true)->value().toInt();
    if (type >= 0 && type < ADDITION_TYPE_COUNT) rq.type = (uint8_t)type;
  }
  rq.form = request->hasParam("form", true) && request->getParam("form", true)->value() == "liquid"
              ? ADDITION_FORM_LIQUID : ADDITION_FORM_MASS;
  if (rq.form == ADDITION_FORM_MASS) {
    rq.massG = 0.0f;
    if (readFloatParam(request, "mass", value)) {
      if (!isfinite(value) || value < 0.0f) { sendError(request, "Invalid mass."); return; }
      rq.massG = value;
    }
    if (rq.type == ADDITION_TYPE_OTHER) {
      if (rq.massG > 0.0f && (!readFloatParam(request, "y", value) || !isfinite(value) ||
                              value <= 0.0f || value > 1.0f)) {
        sendError(request, "Other: give the extract fraction (0-1).");
        return;
      }
      rq.extractFraction = rq.massG > 0.0f ? value : 0.0f;
      if (!isfinite(rq.volumeAdded)) { sendError(request, "Other: give the volume added."); return; }
    }
    if (!isfinite(rq.volumeAdded) && rq.massG <= 0.0f) rq.volumeAdded = 0.0f;
  } else {
    if (!isfinite(rq.volumeAdded) || rq.volumeAdded <= 0.0f) {
      sendError(request, "Liquid: give the volume added.");
      return;
    }
    if (!readFloatParam(request, "gravity", value) || !isfinite(value)) {
      sendError(request, "Liquid: give its gravity.");
      return;
    }
    const bool plato = request->hasParam("unit", true) && request->getParam("unit", true)->value() == "plato";
    if (plato ? (value < 0.0f || value > 80.0f) : (value < 0.98f || value > 1.5f)) {
      sendError(request, "Gravity out of range (SG 0.980-1.500, or 0-80 P).");
      return;
    }
    rq.liquidSG = plato ? ApparentPlatoToSG(value) : value;
  }
  if (request->hasParam("note", true)) {
    const String note = request->getParam("note", true)->value();
    size_t n = 0;
    for (size_t i = 0; i < note.length() && n < ADDITION_NOTE_SIZE - 1; ++i) {
      char c = note[i];
      if (c < 32 || c > 126 || c == '"' || c == '\'' || c == '\\' || c == '<' || c == '>' || c == '&') c = ' ';
      rq.note[n++] = c;
    }
    rq.note[n] = '\0';
  }
  pendingRequest = rq;
  pendingAction = ACTION_ADD;
  request->redirect("/additions");
}

void handleAdditionsUndo(AsyncWebServerRequest *request) {
  if (pendingAction != ACTION_NONE) {
    sendError(request, "The previous request is still being processed.");
    return;
  }
  pendingAction = ACTION_UNDO;
  request->redirect("/additions");
}
