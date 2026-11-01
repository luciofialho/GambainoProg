// [ADDITIONS] Material additions (docs/additions.md, spec docs/spec_adicoes.md).
// The operator picks the material, types its quantities, sees a preview and
// confirms; loop() applies it, so the per-liter state is never changed while
// the CO2 integral is being updated.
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
static constexpr float WATER_L_PER_KG = 1.0f / WATER_DENSITY_KG_L;
static constexpr float SUGAR_L_PER_KG = 0.62f;           // dissolved solids of syrups and fruit
static constexpr float MAX_ADDITION_ABV = 96.0f;
static constexpr float MAX_ADDITION_MASS_KG = 1000.0f;
static constexpr float MAX_DENSITY_DEVIATION = 0.15f;    // beyond it, mass or volume was mistyped
static constexpr unsigned long LIQUID_TASK_VALID_MS = 24UL * 3600UL * 1000UL;

// CO2 per g of extract: Balling (2.0665 g extract -> 0.9565 g CO2) and Pasteur
// (1860: 100 g sucrose -> 49.4 g CO2; 100 g sucrose = 105.26 g hexose).
static constexpr float BALLING_CO2_PER_EXTRACT = 0.9565f / 2.0665f;
static constexpr float SUCROSE_CO2_PER_G = 0.494f;
static constexpr float GLUCOSE_CO2_PER_G = SUCROSE_CO2_PER_G / 1.0526f;
static constexpr float SUCROSE_FACTOR = SUCROSE_CO2_PER_G / BALLING_CO2_PER_EXTRACT;
static constexpr float HEXOSE_FACTOR = GLUCOSE_CO2_PER_G / BALLING_CO2_PER_EXTRACT;

// Fields of the form.
static constexpr uint8_t F_MASS = 1, F_BRIX = 2, F_VOLUME = 4, F_SG = 8, F_ABV = 16, F_SUGARS = 32;
static constexpr uint8_t F_EXTRACT = 64; // Other: None / SG / P / kg of extract, then one value

struct MaterialInfo {
  const char *label;
  const char *logName;
  uint8_t required;      // F_*
  uint8_t optional;      // F_*
  float extractFraction; // y of a material by mass alone
  float litersPerKg;     // its dissolved volume
  float defaultBrix;     // NAN = none
  float co2Factor;       // CO2 yield relative to Balling's
  float tolerance;       // mass/volume against the expected density, before a warning
  const char *note;
};

// Dissolved volumes from the partial specific volumes at infinite dilution:
// sucrose and glucose 0.62 L/kg; dextrose monohydrate 90.9% glucose + 9.1%
// water; DME maltose 0.61 L/kg + 3% water; honey 82% sugars + 18% water;
// lactose monohydrate 0.63 L/kg (Sargent et al. 2004, 225-226 cm3/mol at
// 25 C) and 95% lactose; maltodextrin up to 6% water, volume as glucose.
static const MaterialInfo MATERIALS[ADDITION_MATERIAL_COUNT] = {
  {"Sucrose / candi sugar (solid)", "sucrose", F_MASS, 0, 1.00f, 0.62f, NAN, SUCROSE_FACTOR, 0.0f, nullptr},
  {"Dextrose (monohydrate)", "dextrose", F_MASS, 0, 0.909f, 0.65f, NAN, HEXOSE_FACTOR, 0.0f, nullptr},
  {"Dry malt extract (DME)", "DME", F_MASS, 0, 0.97f, 0.62f, NAN, 1.0f, 0.0f, nullptr},
  {"Lactose", "lactose", F_MASS, 0, 0.95f, 0.63f, NAN, 1.0f, 0.0f,
   "Lactose does not ferment: it stays in the beer."},
  {"Maltodextrin", "maltodextrin", F_MASS, 0, 0.95f, 0.62f, NAN, 1.0f, 0.0f,
   "Maltodextrin barely ferments: it stays in the beer."},
  {"Honey", "honey", F_MASS, F_VOLUME, 0.80f, 0.69f, NAN, HEXOSE_FACTOR, 0.05f, nullptr},
  {"Candi syrup", "candi-syrup", F_MASS | F_BRIX, F_VOLUME, NAN, NAN, 79.0f, HEXOSE_FACTOR, 0.05f, nullptr},
  {"Liquid malt extract (LME)", "LME", F_MASS | F_BRIX, F_VOLUME, NAN, NAN, 80.0f, 1.0f, 0.05f, nullptr},
  {"Maple syrup", "maple-syrup", F_MASS | F_BRIX, F_VOLUME, NAN, NAN, 67.0f, SUCROSE_FACTOR, 0.05f, nullptr},
  {"Other syrup", "syrup", F_MASS | F_BRIX, F_VOLUME, NAN, NAN, NAN, 1.0f, 0.05f, nullptr},
  {"Fruit (whole, puree, concentrate)", "fruit", F_MASS | F_BRIX, F_VOLUME, NAN, NAN, NAN, HEXOSE_FACTOR, 0.10f,
   nullptr},
  {"Wort", "wort", F_VOLUME | F_SG, F_MASS, NAN, NAN, NAN, 1.0f, 0.05f, nullptr},
  {"Juice or other fermentable liquid", "juice", F_VOLUME | F_SG, F_MASS, NAN, NAN, NAN, HEXOSE_FACTOR, 0.05f,
   nullptr},
  {"Tincture or spirit", "tincture", F_VOLUME | F_ABV, F_SUGARS | F_MASS, NAN, NAN, NAN, 1.0f, 0.05f, nullptr},
  {"Beer, wine or cider", "blend", F_VOLUME | F_SG | F_ABV, F_MASS, NAN, NAN, NAN, 1.0f, 0.05f, nullptr},
  {"Water", "water", F_VOLUME, F_MASS, NAN, NAN, NAN, 1.0f, 0.05f, nullptr},
  {"Other", "other", F_VOLUME, F_EXTRACT | F_ABV, NAN, NAN, NAN, 1.0f, 0.05f, nullptr},
};

struct MaterialGroup {
  const char *title;
  uint8_t first, last;
};
static const MaterialGroup MATERIAL_GROUPS[] = {
  {"Sugars (mass)", ADDITION_SUCROSE, ADDITION_HONEY},
  {"Syrups and fruit (mass and Brix)", ADDITION_CANDI_SYRUP, ADDITION_FRUIT},
  {"Liquids (volume)", ADDITION_WORT, ADDITION_WATER},
  {"Anything else", ADDITION_OTHER, ADDITION_OTHER},
};

static const MaterialInfo &material(uint8_t id) {
  return MATERIALS[id < ADDITION_MATERIAL_COUNT ? id : ADDITION_OTHER];
}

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

float equivalentOriginalPlatoOf(double dilution, double addedExtractPerLiterG) {
  const float oe0 = SGToApparentPlato(BatchData.batchOG);
  if (dilution == 1.0 && addedExtractPerLiterG == 0.0) return oe0;
  const float extract = (float)(extractPerLiterG(oe0) * dilution + addedExtractPerLiterG);
  // Fixed point: SG(P) depends weakly on P (contraction ~0.04).
  float plato = oe0;
  for (int i = 0; i < 8; ++i)
    plato = 100.0f * extract / (1000.0f * ApparentPlatoToSG(plato) * WATER_DENSITY_KG_L);
  if (!isfinite(plato) || plato < 0.0f || plato > 60.0f) return oe0;
  return plato;
}

float equivalentOriginalPlato() {
  return equivalentOriginalPlatoOf(CountersData.additionDilution, CountersData.addedExtractPerLiterG);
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

float additionsVolumeL() {
  float volume = 0.0f;
  for (uint8_t i = 0; i < AdditionsRecord.count; ++i) volume += AdditionsRecord.entries[i].volumeAdded;
  return volume;
}

// Volume per kg of a solution of b Brix (dissolved solids + water).
static float syrupLitersPerKg(float brix) {
  return brix / 100.0f * SUGAR_L_PER_KG + (1.0f - brix / 100.0f) * WATER_L_PER_KG;
}

// Density (kg/L) of a tincture: water-ethanol (OIML) plus its sugars.
static float tinctureDensity(float volumeL, float ethanolKg, float sugarsKg) {
  const float alcoholicL = volumeL - sugarsKg * SUGAR_L_PER_KG;
  if (!(alcoholicL > 0.0f)) return NAN;
  float density = WATER_DENSITY_KG_L;
  for (int i = 0; i < 6; ++i)
    density = waterEthanolSG(ethanolKg / (density * alcoholicL)) * WATER_DENSITY_KG_L;
  return (density * alcoholicL + sugarsKg) / volumeL;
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

// ===== What the operator typed, and what it adds =====

struct AdditionPlan {
  uint8_t material;
  float massKg, brix, sg, sugarsKg, abv; // typed (NAN = not given)
  float volumeAdded;                     // Va (L)
  bool volumeTyped;
  float extractG, ethanolG, co2Factor;
  float expectedDensity, densityRatio;   // NAN = no check
  bool densityWarning;
  char note[ADDITION_NOTE_SIZE];
};

static bool readFloatParam(AsyncWebServerRequest *request, const char *name, float &value) {
  if (!request->hasParam(name, true)) return false;
  String text = request->getParam(name, true)->value();
  text.trim();
  if (text.length() == 0) return false;
  value = text.toFloat();
  return true;
}

// Description typed on the first page (param "note"), carried by the next
// forms; quotes and <>&\ become spaces.
static void readDescription(AsyncWebServerRequest *request, bool post, char (&out)[ADDITION_NOTE_SIZE]) {
  out[0] = '\0';
  if (!request->hasParam("note", post)) return;
  const String note = request->getParam("note", post)->value();
  size_t n = 0;
  for (size_t i = 0; i < note.length() && n < ADDITION_NOTE_SIZE - 1; ++i) {
    char c = note[i];
    if (c < 32 || c > 126 || c == '"' || c == '\'' || c == '\\' || c == '<' || c == '>' || c == '&') c = ' ';
    out[n++] = c;
  }
  out[n] = '\0';
}

// Reads the form of /additions?m=N and computes the addition; false with the
// reason in error. Used by the preview and again by the confirmation.
static bool buildPlan(AsyncWebServerRequest *request, AdditionPlan &plan, char *error, size_t errorSize) {
  plan = {};
  plan.massKg = plan.brix = plan.sg = plan.sugarsKg = plan.abv = NAN;
  plan.expectedDensity = plan.densityRatio = NAN;
  long id = -1;
  if (request->hasParam("m", true)) id = request->getParam("m", true)->value().toInt();
  if (id < 0 || id >= ADDITION_MATERIAL_COUNT) {
    snprintf(error, errorSize, "Unknown material.");
    return false;
  }
  plan.material = (uint8_t)id;
  const MaterialInfo &info = MATERIALS[id];
  const uint8_t allowed = info.required | info.optional;
  float value = 0.0f, volumeTyped = NAN;

  if ((allowed & F_MASS) && readFloatParam(request, "mass", value)) {
    if (!(value > 0.0f && value <= MAX_ADDITION_MASS_KG)) {
      snprintf(error, errorSize, "Invalid mass (kg).");
      return false;
    }
    plan.massKg = value;
  }
  if ((allowed & F_BRIX) && readFloatParam(request, "brix", value)) {
    if (!(value > 0.0f && value <= 90.0f)) {
      snprintf(error, errorSize, "Brix must be between 0 and 90.");
      return false;
    }
    plan.brix = value;
  }
  if ((allowed & F_VOLUME) && readFloatParam(request, "va", value)) {
    if (!(value > 0.0f && value <= FMTData.FMTVolume)) {
      snprintf(error, errorSize, "Invalid volume (L).");
      return false;
    }
    volumeTyped = value;
  }
  if ((allowed & F_SG) && readFloatParam(request, "gravity", value)) {
    const bool plato = request->hasParam("unit", true) && request->getParam("unit", true)->value() == "plato";
    if (!isfinite(value) || (plato ? (value < 0.0f || value > 80.0f) : (value < 0.98f || value > 1.5f))) {
      snprintf(error, errorSize, "Gravity out of range (SG 0.980-1.500, or 0-80 P).");
      return false;
    }
    plan.sg = plato ? ApparentPlatoToSG(value) : value;
  }
  if ((allowed & F_ABV) && readFloatParam(request, "abv", value)) {
    if (!(value >= 0.0f && value <= MAX_ADDITION_ABV)) {
      snprintf(error, errorSize, "The alcohol must be between 0 and 96%% ABV.");
      return false;
    }
    plan.abv = value;
  }
  if ((allowed & F_SUGARS) && readFloatParam(request, "sugars", value)) {
    if (!(value >= 0.0f && value <= MAX_ADDITION_MASS_KG)) {
      snprintf(error, errorSize, "Invalid sugars / extract (kg).");
      return false;
    }
    plan.sugarsKg = value;
  }
  if (allowed & F_EXTRACT) {
    const String kind = request->hasParam("ext", true) ? request->getParam("ext", true)->value() : String("none");
    if (kind != "none") {
      if (!readFloatParam(request, "extval", value) || !isfinite(value)) {
        snprintf(error, errorSize, "Give the value of the extract.");
        return false;
      }
      if (kind == "kg") {
        if (!(value >= 0.0f && value <= MAX_ADDITION_MASS_KG)) {
          snprintf(error, errorSize, "Invalid extract (kg).");
          return false;
        }
        plan.sugarsKg = value;
      } else {
        const bool plato = kind == "plato";
        if (plato ? (value < 0.0f || value > 80.0f) : (value < 0.98f || value > 1.5f)) {
          snprintf(error, errorSize, "Gravity out of range (SG 0.980-1.500, or 0-80 P).");
          return false;
        }
        plan.sg = plato ? ApparentPlatoToSG(value) : value;
      }
    }
  }

  const struct { uint8_t flag; bool given; const char *name; } fields[] = {
    {F_MASS, isfinite(plan.massKg), "mass"}, {F_BRIX, isfinite(plan.brix), "Brix"},
    {F_VOLUME, isfinite(volumeTyped), "volume"}, {F_SG, isfinite(plan.sg), "gravity"},
    {F_ABV, isfinite(plan.abv), "alcohol"}};
  for (const auto &field : fields) {
    if ((info.required & field.flag) && !field.given) {
      snprintf(error, errorSize, "Give the %s.", field.name);
      return false;
    }
  }
  if ((info.required & F_ABV) && !(plan.abv > 0.0f)) {
    snprintf(error, errorSize, "Give the alcohol (%% ABV).");
    return false;
  }

  // Volume: typed (measured) or dissolved volume from the mass.
  float volumeFromMass = NAN;
  if (info.required & F_BRIX) {
    volumeFromMass = plan.massKg * syrupLitersPerKg(plan.brix);
    plan.extractG = plan.massKg * 1000.0f * plan.brix / 100.0f;
    plan.expectedDensity = 1.0f / syrupLitersPerKg(plan.brix);
  } else if (info.required & F_MASS) {
    volumeFromMass = plan.massKg * info.litersPerKg;
    plan.extractG = plan.massKg * 1000.0f * info.extractFraction;
    plan.expectedDensity = 1.0f / info.litersPerKg;
  }
  plan.volumeTyped = isfinite(volumeTyped);
  plan.volumeAdded = plan.volumeTyped ? volumeTyped : volumeFromMass;
  if (!(plan.volumeAdded > 0.0f)) {
    snprintf(error, errorSize, "Give the volume.");
    return false;
  }

  if (plan.abv > 0.0f)
    plan.ethanolG = plan.volumeAdded * 1000.0f * plan.abv / 100.0f * ETHANOL_DENSITY_G_ML;
  if (isfinite(plan.sg)) {
    // A reading with alcohol: Tabarie's principle gives the gravity of the extract alone.
    float sg = plan.sg;
    if (plan.ethanolG > 0.0f)
      sg -= waterEthanolSG(plan.ethanolG / (plan.volumeAdded * 1000.0f * sg * WATER_DENSITY_KG_L)) - 1.0f;
    plan.extractG = plan.volumeAdded * 1000.0f * sg * WATER_DENSITY_KG_L * SGToApparentPlato(sg) / 100.0f;
    plan.expectedDensity = plan.sg * WATER_DENSITY_KG_L;
  }
  if (isfinite(plan.sugarsKg)) plan.extractG = plan.sugarsKg * 1000.0f;
  if (plan.material == ADDITION_WATER) plan.expectedDensity = WATER_DENSITY_KG_L;
  if (plan.material == ADDITION_TINCTURE)
    plan.expectedDensity = tinctureDensity(plan.volumeAdded, plan.ethanolG / 1000.0f,
                                           isfinite(plan.sugarsKg) ? plan.sugarsKg : 0.0f);
  if (!isfinite(plan.extractG) || plan.extractG < 0.0f) plan.extractG = 0.0f;
  plan.co2Factor = plan.extractG > 0.0f ? info.co2Factor : 1.0f;

  // Mass against volume, when both were typed.
  if (isfinite(plan.massKg) && plan.volumeTyped && isfinite(plan.expectedDensity) && plan.expectedDensity > 0.0f) {
    const float measured = plan.massKg / plan.volumeAdded;
    plan.densityRatio = measured / plan.expectedDensity;
    const float deviation = fabsf(plan.densityRatio - 1.0f);
    if (deviation > MAX_DENSITY_DEVIATION) {
      snprintf(error, errorSize,
               "Mass and volume do not match: %.3f kg/L, expected about %.3f kg/L. Check the numbers.",
               measured, plan.expectedDensity);
      return false;
    }
    plan.densityWarning = deviation > info.tolerance;
  }

  readDescription(request, true, plan.note);
  return true;
}

// The per-liter state after adding Va, S and ethanol to V liters.
static FermentationInputs inputsAfter(const FermentationInputs &now, double volumeBefore, const AdditionPlan &plan) {
  const double total = volumeBefore + plan.volumeAdded;
  const double f = volumeBefore / total;
  FermentationInputs after = now;
  after.dilution *= f;
  after.addedExtractPerLiterG = now.addedExtractPerLiterG * f + plan.extractG / total;
  after.addedEthanolPerLiterG = now.addedEthanolPerLiterG * f + plan.ethanolG / total;
  after.co2MolsProducedPerLiter *= f;
  after.co2ExcessPerLiterG *= f;
  return after;
}

// ===== Registration and undo (loop) =====

static constexpr uint8_t ACTION_NONE = 0, ACTION_ADD = 1, ACTION_UNDO = 2;
static AdditionPlan pendingPlan;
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
  row.addVolumeSource = entry.volumeTyped ? "typed" : "mass";
  row.addMaterial = material(entry.material).logName;
  row.addMassKg = entry.massKg;
  row.addBrix = entry.brix;
  row.addSG = entry.sg;
  row.addSugarsKg = entry.sugarsKg;
  row.addABV = entry.abv;
  row.addExtractG = entry.extractG;
  row.addEthanolG = entry.ethanolG;
  row.addCO2Factor = entry.co2Factor;
  row.addDensityRatio = entry.densityRatio;
  row.addOEeq = equivalentOriginalPlato();
  row.addSGAfter = beerSG;
  row.addHeadspaceShift = entry.headspaceShifted;
  row.addNote = entry.note;
  doTaskDataLog(row);
}

static void applyAddition(const AdditionPlan &plan) {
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
  const float volumeAdded = plan.volumeAdded;
  if (volumeBefore + volumeAdded > FMTData.FMTVolume) {
    snprintf(lastMessage, sizeof(lastMessage),
             "Not registered: %.3f + %.3f L is more than the fermenter (%.3f L).",
             volumeBefore, volumeAdded, FMTData.FMTVolume);
    return;
  }
  const float extractG = plan.extractG;
  const float ethanolG = plan.ethanolG;
  const float co2Factor = plan.co2Factor;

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
  entry.abv = plan.abv;
  entry.co2Factor = co2Factor;
  entry.oeEq = equivalentOriginalPlato();
  entry.sgAfter = beerSG;
  entry.massKg = plan.massKg;
  entry.brix = plan.brix;
  entry.sg = plan.sg;
  entry.sugarsKg = plan.sugarsKg;
  entry.densityRatio = plan.densityRatio;
  entry.reliefCount = CountersData.totalReliefCount;
  entry.material = plan.material;
  entry.volumeTyped = plan.volumeTyped ? 1 : 0;
  entry.headspaceShifted = headspaceShifted ? 1 : 0;
  memcpy(entry.note, plan.note, sizeof(entry.note));
  entry.note[ADDITION_NOTE_SIZE - 1] = '\0';
  AdditionsRecord.count++;
  writeCountersDataToNIV();
  writeAdditionsRecordToNIV();

  Serial.printf("[ADDITIONS] registered: %s, V %.3f L (%s), Va %.3f L (%s), extract %.1f g (CO2 factor %.3f), "
                "ethanol %.1f g, f %.6f, D %.6f, A %.3f g/L, X %.3f g/L, pool %.3f/%.3f g/L, "
                "Q %.3f g/L, OE eq %.3f P, SG %.5f, headspace %s\n",
                material(plan.material).logName, volumeBefore, fromLiquidTask ? "liquid task" : "current",
                volumeAdded, plan.volumeTyped ? "typed" : "mass", extractG, co2Factor, ethanolG, f,
                CountersData.additionDilution, CountersData.addedExtractPerLiterG,
                CountersData.addedEthanolPerLiterG, CountersData.addSugarPoolGL,
                CountersData.addSugarPoolExcessGL, CountersData.addCO2ExcessGL, entry.oeEq, beerSG,
                headspaceShifted ? "shifted" : "kept");
  sendAdditionLog(entry, "registered", headspaceBefore);
  snprintf(lastMessage, sizeof(lastMessage),
           "Registered: %s, %.3f L, %.3f kg of extract, %.3f kg of ethanol. Equivalent OE %.3f P, SG %.4f.",
           material(plan.material).label, volumeAdded, extractG / 1000.0f, ethanolG / 1000.0f, entry.oeEq,
           beerSG);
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

  Serial.printf("[ADDITIONS] undone: %s, Va %.3f L, extract %.1f g, ethanol %.1f g; D %.6f, A %.3f g/L, "
                "X %.3f g/L, Q %.3f g/L, OE eq %.3f P, SG %.5f, headspace %s\n",
                material(entry.material).logName, entry.volumeAdded, entry.extractG, entry.ethanolG,
                CountersData.additionDilution, CountersData.addedExtractPerLiterG,
                CountersData.addedEthanolPerLiterG, CountersData.addCO2ExcessGL, equivalentOriginalPlato(),
                beerSG, headspaceRestored ? "restored" : "kept");
  AdditionEntry_t logged = entry;
  logged.headspaceShifted = headspaceRestored ? 1 : 0;
  sendAdditionLog(logged, "undone", headspaceBefore);
  snprintf(lastMessage, sizeof(lastMessage), "Last addition undone (%s, %.3f L). SG %.4f.",
           material(entry.material).label, entry.volumeAdded, beerSG);
}

void additionsLoop() {
  const uint8_t action = pendingAction;
  if (action == ACTION_NONE) return;
  if (action == ACTION_ADD) applyAddition(pendingPlan);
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
  "button{padding:10px 20px;margin:5px 5px 5px 0;border:none;border-radius:4px;"
  "cursor:pointer;font-size:16px;background:#4CAF50;color:#fff}.undo{background:#c62828}.back{background:#888}"
  ".msg{background:#fff3cd;border:1px solid #ffc107;border-radius:6px;padding:10px;margin-bottom:12px}"
  ".mats button{display:block;width:100%;text-align:left;padding:10px;margin:6px 0;background:#eef3fb;"
  "border:1px solid #c9d6ea;border-radius:6px;color:#234}.mats button:hover{background:#dde8f7}"
  "table{border-collapse:collapse;width:100%;font-size:13px}td,th{border:1px solid #ddd;padding:4px;"
  "text-align:right}th{background:#eee}td.l,th.l{text-align:left}.links{text-align:center;margin-top:16px}"
  "</style>";

static void appendf(String &html, const char *format, ...) {
  char line[400];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  html += line;
}

static void pageBegin(String &html, bool refresh) {
  html.reserve(9000);
  html += "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
          "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  if (refresh) html += "<meta http-equiv='refresh' content='2'>";
  html += "<title>Additions</title>";
  html += PAGE_STYLE;
  html += "</head><body><div class='container'><h1>Additions</h1>";
}

static void pageEnd(String &html) {
  html += "<div class='links'><a href='/additions'>Additions</a> | <a href='/batch'>Batch</a> | "
          "<a href='/tasks'>Tasks</a> | <a href='/menu'>Menu</a></div></div></body></html>";
}

static void appendVolumeBefore(String &html) {
  appendf(html, "<p>Beer volume before the addition: <b>%.3f L</b> (%s).</p>", volumeBeforeAddition(),
          liquidTaskRecent() ? "start of the Liquid task" : "current; start a Liquid task before adding");
}

static void appendNumberInput(String &html, const char *label, const char *name, float value, bool required) {
  char text[16] = "";
  if (isfinite(value)) snprintf(text, sizeof(text), "%g", value);
  appendf(html, "<div class='form-group'><label>%s</label><input type='number' name='%s' step='any' "
                "min='0' value='%s'%s></div>", label, name, text, required ? " required" : "");
}

// Form of one material.
static void appendMaterialForm(String &html, uint8_t id, const char *description) {
  const MaterialInfo &info = MATERIALS[id];
  const uint8_t all = info.required | info.optional;
  appendf(html, "<h2>%s</h2>", info.label);
  if (description[0]) appendf(html, "<p>Description: %s</p>", description);
  appendVolumeBefore(html);
  if (info.note) appendf(html, "<p>%s</p>", info.note);
  appendf(html, "<form action='/additions/preview' method='POST'><input type='hidden' name='m' value='%u'>"
                "<input type='hidden' name='note' value='%s'>", (unsigned)id, description);
  if (all & F_MASS)
    appendNumberInput(html, (info.required & F_MASS) ? "Mass (kg):" : "Mass (kg, optional):",
                      "mass", NAN, info.required & F_MASS);
  if (all & F_BRIX)
    appendNumberInput(html, "Brix (label or refractometer):", "brix", info.defaultBrix, true);
  if (all & F_VOLUME)
    appendNumberInput(html, (info.required & F_VOLUME) ? "Volume (L):" : "Volume (L, optional):", "va", NAN,
                      info.required & F_VOLUME);
  if (all & F_SG)
    html += "<div class='form-group'><label>Gravity:</label><select name='unit'><option value='sg'>SG</option>"
            "<option value='plato'>&deg;P / &deg;Brix</option></select></div>"
            "<div class='form-group'><input type='number' name='gravity' step='any' required></div>";
  if (all & F_EXTRACT) // the value field shows once a unit is chosen
    html += "<div class='form-group'><label>Extract:</label><select name='ext' onchange=\"var v=this.value;"
            "document.getElementById('xv').style.display=v=='none'?'none':'';"
            "document.getElementById('xl').textContent={sg:'SG:',plato:'\u00b0P / \u00b0Brix:',"
            "kg:'kg of extract:'}[v]||'';\"><option value='none'>None</option><option value='sg'>SG</option>"
            "<option value='plato'>&deg;P / &deg;Brix</option><option value='kg'>kg</option></select></div>"
            "<div class='form-group' id='xv' style='display:none'><label id='xl'></label>"
            "<input type='number' name='extval' step='any' min='0'></div>";
  if (all & F_ABV)
    appendNumberInput(html, (info.required & F_ABV) ? "Alcohol (% ABV):" : "Alcohol (% ABV, optional):", "abv",
                      NAN, info.required & F_ABV);
  if (all & F_SUGARS)
    appendNumberInput(html, "Sugars (kg, optional):", "sugars", NAN, false);
  html += "<button type='submit'>Preview</button></form>";
  // Back to the choice of the material, keeping the description.
  appendf(html, "<form action='/additions' method='GET'><input type='hidden' name='note' value='%s'>"
                "<button type='submit' class='back'>Back</button></form>", description);
}

void handleAdditionsPage(AsyncWebServerRequest *request) {
  const bool pending = pendingAction != ACTION_NONE;
  const bool fermenting = SetPointData.mode == MODE_FERMENTING;
  String html;
  pageBegin(html, pending);
  if (pending) html += "<div class='msg'>Processing...</div>";

  long id = -1;
  if (request->hasParam("m")) id = request->getParam("m")->value().toInt();
  char description[ADDITION_NOTE_SIZE];
  readDescription(request, false, description);
  if (!pending && fermenting && id >= 0 && id < ADDITION_MATERIAL_COUNT) {
    appendMaterialForm(html, (uint8_t)id, description);
    pageEnd(html);
    request->send(200, "text/html", html);
    return;
  }
  if (!pending && lastMessage[0]) appendf(html, "<div class='msg'>%s</div>", lastMessage);

  const AdditionsTotals totals = additionsTotals();
  appendf(html, "<p>%u additions: %.3f L, %.3f kg of extract, %.3f kg of ethanol.<br>"
                "Equivalent OE %.3f &deg;P (%+.3f &deg;P). SG %.4f, ABV %.2f%%.</p>",
          (unsigned)totals.count, totals.volumeL, totals.extractG / 1000.0f, totals.ethanolG / 1000.0f,
          totals.oeEq, totals.addedPlato, beerSG, beerABV);

  if (!fermenting) {
    html += "<p><b>Additions are registered only in Fermenting.</b></p>";
  } else {
    appendVolumeBefore(html);
    html += "<h2>What are you adding?</h2><form action='/additions' method='GET' class='mats'>"
            "<div class='form-group'><label>Description:</label>"
            "<input type='text' name='note' maxlength='23' value='";
    html += description;
    html += "'></div>";
    for (const MaterialGroup &group : MATERIAL_GROUPS) {
      appendf(html, "<p><b>%s</b></p>", group.title);
      for (uint8_t i = group.first; i <= group.last; ++i)
        appendf(html, "<button type='submit' name='m' value='%u'>%s</button>", (unsigned)i, MATERIALS[i].label);
    }
    html += "</form>";
  }

  if (totals.count > 0) {
    html += "<h2>Record</h2><table><tr><th>#</th><th class='l'>Time</th><th class='l'>Material</th>"
            "<th>V (L)</th><th>Va (L)</th><th>Extract (kg)</th><th>Ethanol (kg)</th><th>OE eq</th>"
            "<th>SG after</th><th class='l'>Description</th></tr>";
    for (uint8_t i = 0; i < totals.count; ++i) {
      const AdditionEntry_t &e = AdditionsRecord.entries[i];
      char when[20] = "-";
      if (e.epoch) formatLocalEpochISO(e.epoch, when, sizeof(when));
      appendf(html, "<tr><td>%u</td><td class='l'>%s</td><td class='l'>%s</td><td>%.3f</td><td>%.3f%s</td>"
                    "<td>%.3f</td><td>%.3f</td><td>%.3f</td><td>%.4f</td><td class='l'>%s</td></tr>",
              (unsigned)(i + 1), when, material(e.material).label, e.volumeBefore, e.volumeAdded,
              e.volumeTyped ? "" : " (est.)", e.extractG / 1000.0f, e.ethanolG / 1000.0f, e.oeEq, e.sgAfter,
              e.note);
    }
    html += "</table><form action='/additions/undo' method='POST' "
            "onsubmit=\"return confirm('Undo the last addition?')\">"
            "<button type='submit' class='undo'>Undo last addition</button></form>";
  }
  pageEnd(html);
  request->send(200, "text/html", html);
}

static void sendError(AsyncWebServerRequest *request, const char *message) {
  String html;
  pageBegin(html, false);
  appendf(html, "<div class='msg'>%s</div>", message);
  html += "<button type='button' class='back' onclick='history.back()'>Back</button>";
  pageEnd(html);
  request->send(400, "text/html", html);
}

static void appendHidden(String &html, const char *name, float value, const char *format) {
  if (!isfinite(value)) return;
  char text[24];
  snprintf(text, sizeof(text), format, value);
  appendf(html, "<input type='hidden' name='%s' value='%s'>", name, text);
}

void handleAdditionsPreview(AsyncWebServerRequest *request) {
  if (SetPointData.mode != MODE_FERMENTING) {
    sendError(request, "Additions are registered only in Fermenting.");
    return;
  }
  AdditionPlan plan;
  char error[160];
  if (!buildPlan(request, plan, error, sizeof(error))) {
    sendError(request, error);
    return;
  }
  const MaterialInfo &info = MATERIALS[plan.material];
  const float volumeBefore = volumeBeforeAddition();
  if (!(volumeBefore > 0.0f)) {
    sendError(request, "The beer volume is unknown.");
    return;
  }
  if (volumeBefore + plan.volumeAdded > FMTData.FMTVolume) {
    char text[160];
    snprintf(text, sizeof(text), "%.3f + %.3f L is more than the fermenter (%.3f L).", volumeBefore,
             plan.volumeAdded, FMTData.FMTVolume);
    sendError(request, text);
    return;
  }
  const FermentationInputs now = currentFermentationInputs();
  const FermentationInputs after = inputsAfter(now, volumeBefore, plan);
  float sgBefore, abvBefore, sgAfter, abvAfter;
  estimateFermentation(now, sgBefore, abvBefore);
  estimateFermentation(after, sgAfter, abvAfter);

  String html;
  pageBegin(html, false);
  appendf(html, "<h2>Preview: %s</h2><table>", info.label);
  if (isfinite(plan.massKg)) appendf(html, "<tr><td class='l'>Mass</td><td>%.3f kg</td></tr>", plan.massKg);
  if (isfinite(plan.brix)) appendf(html, "<tr><td class='l'>Brix</td><td>%.1f</td></tr>", plan.brix);
  if (isfinite(plan.sg)) appendf(html, "<tr><td class='l'>Gravity</td><td>%.4f</td></tr>", plan.sg);
  if (isfinite(plan.abv)) appendf(html, "<tr><td class='l'>Alcohol</td><td>%.1f%% ABV</td></tr>", plan.abv);
  if (isfinite(plan.sugarsKg))
    appendf(html, "<tr><td class='l'>%s</td><td>%.3f kg</td></tr>",
            plan.material == ADDITION_TINCTURE ? "Sugars" : "Extract", plan.sugarsKg);
  appendf(html, "<tr><td class='l'>Volume added</td><td>%.3f L (%s)</td></tr>", plan.volumeAdded,
          plan.volumeTyped ? "typed" : "estimated from the mass");
  if (isfinite(plan.densityRatio))
    appendf(html, "<tr><td class='l'>Mass / volume</td><td>%.3f kg/L (expected %.3f)</td></tr>",
            plan.massKg / plan.volumeAdded, plan.expectedDensity);
  appendf(html, "<tr><td class='l'>Extract added</td><td>%.3f kg</td></tr>"
                "<tr><td class='l'>Ethanol added</td><td>%.3f kg</td></tr>",
          plan.extractG / 1000.0f, plan.ethanolG / 1000.0f);
  appendf(html, "<tr><td class='l'>Beer volume</td><td>%.3f &rarr; %.3f L</td></tr>"
                "<tr><td class='l'>Equivalent OE</td><td>%.3f &rarr; %.3f &deg;P</td></tr>",
          volumeBefore, volumeBefore + plan.volumeAdded,
          equivalentOriginalPlatoOf(now.dilution, now.addedExtractPerLiterG),
          equivalentOriginalPlatoOf(after.dilution, after.addedExtractPerLiterG));
  appendf(html, "<tr><td class='l'>SG</td><td>%.4f &rarr; %.4f</td></tr>"
                "<tr><td class='l'>ABV</td><td>%.2f &rarr; %.2f%%</td></tr></table>",
          sgBefore, sgAfter, abvBefore, abvAfter);
  if (plan.densityWarning)
    appendf(html, "<div class='msg'>Mass and volume differ by %.0f%% from the expected density: "
                  "check them before confirming.</div>", fabsf(plan.densityRatio - 1.0f) * 100.0f);
  if (info.note) appendf(html, "<p>%s</p>", info.note);
  if (plan.note[0]) appendf(html, "<p>Description: %s</p>", plan.note);

  appendf(html, "<form action='/additions/add' method='POST'><input type='hidden' name='m' value='%u'>",
          (unsigned)plan.material);
  appendHidden(html, "mass", plan.massKg, "%.4f");
  appendHidden(html, "brix", plan.brix, "%.3f");
  if (plan.volumeTyped) appendHidden(html, "va", plan.volumeAdded, "%.4f");
  if (info.optional & F_EXTRACT) {
    if (isfinite(plan.sg)) html += "<input type='hidden' name='ext' value='sg'>";
    else if (isfinite(plan.sugarsKg)) html += "<input type='hidden' name='ext' value='kg'>";
    appendHidden(html, "extval", isfinite(plan.sg) ? plan.sg : plan.sugarsKg, "%.5f");
  } else {
    appendHidden(html, "gravity", plan.sg, "%.5f");
    appendHidden(html, "sugars", plan.sugarsKg, "%.4f");
  }
  appendHidden(html, "abv", plan.abv, "%.3f");
  appendf(html, "<input type='hidden' name='note' value='%s'>", plan.note);
  html += "<button type='submit'>Confirm</button>"
          "<button type='button' class='back' onclick='history.back()'>Back</button></form>";
  pageEnd(html);
  request->send(200, "text/html", html);
}

void handleAdditionsAdd(AsyncWebServerRequest *request) {
  if (pendingAction != ACTION_NONE) {
    sendError(request, "The previous request is still being processed.");
    return;
  }
  AdditionPlan plan;
  char error[160];
  if (!buildPlan(request, plan, error, sizeof(error))) {
    sendError(request, error);
    return;
  }
  pendingPlan = plan;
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
