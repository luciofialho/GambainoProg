#include <Arduino.h>
#include <math.h>
#include "PovotoFilesystem.h"
#include "PovotoCommon.h"
#include "PovotoData.h"
#include <IOTK.h>
#include <IOTK_ESPAsyncServer.h> // Before IOTK_NTP.h: keeps NTPClient in the dependency graph.
#include <IOTK_NTP.h>
#include "PressureControl.h"
#include "TemperatureControl.h"
#include "datalog.h"
#include "PovotoMail.h"
#include "AutoSetpoints.h"

// One record file (PovotoFilesystem.h, /store/autosp.bin) with the rules and their trigger
// times; until 2026-11 they were blobs of the NVS namespace pvt_autosp, which filled the NVS
// (not migrated: that namespace is erased at boot). Saving definitions writes the trigger
// times as they are in RAM, so it never re-arms a rule.
static const char RULES_RECORD[] = "autosp.bin";
struct RulesRecord_t {
  AutoSetpointRule_t rules[AUTO_SETPOINT_RULE_COUNT];
  uint32_t triggeredAt[AUTO_SETPOINT_RULE_COUNT];
};

static const AutoSetpointRule_t emptyRule = {"", NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, 0, 0};

// Filled with emptyRule by resetAutoSetpointsToDefaults() when loaded at boot.
static AutoSetpointRule_t autoSetpointRules[AUTO_SETPOINT_RULE_COUNT];
static AutoSetpointStatus_t autoSetpointStatus = {};
static portMUX_TYPE autoSetpointLock = portMUX_INITIALIZER_UNLOCKED;

void getAutoSetpointRules(AutoSetpointRule_t *rules) {
  portENTER_CRITICAL(&autoSetpointLock);
  memcpy(rules, autoSetpointRules, sizeof(autoSetpointRules));
  portEXIT_CRITICAL(&autoSetpointLock);
}

void getAutoSetpointStatus(AutoSetpointStatus_t &status) {
  portENTER_CRITICAL(&autoSetpointLock);
  status = autoSetpointStatus;
  portEXIT_CRITICAL(&autoSetpointLock);
}

void setAutoSetpointRuleName(AutoSetpointRule_t &rule, const String &name) {
  size_t length = 0;
  for (size_t i = 0; i < name.length() && length + 1 < sizeof(rule.name); i++) {
    const unsigned char c = (unsigned char)name[i];
    if (c < 32 || c == 127) continue;
    rule.name[length++] = (char)c;
  }
  // Drop a multi-byte UTF-8 character cut by the size limit.
  size_t start = length;
  while (start > 0 && ((unsigned char)rule.name[start - 1] & 0xC0) == 0x80) start--;
  if (start > 0 && ((unsigned char)rule.name[start - 1] & 0x80)) {
    const unsigned char lead = (unsigned char)rule.name[start - 1];
    const size_t expected = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
    if (length - (start - 1) < expected) length = start - 1;
  }
  rule.name[length] = '\0';
}

bool autoSetpointRuleHasTrigger(const AutoSetpointRule_t &rule) {
  return !isnan(rule.stableHours) || !isnan(rule.pressureStableHours) ||
         !isnan(rule.sgBelow) || !isnan(rule.co2RateBelow);
}

bool autoSetpointRuleIsEmpty(const AutoSetpointRule_t &rule) {
  return !autoSetpointRuleHasTrigger(rule) &&
         isnan(rule.pressure) && isnan(rule.pressureSlow) &&
         isnan(rule.temperature) && isnan(rule.temperatureSlow);
}

// value * 10^decimals as an integer, so rounded values compare exactly.
static long scaledValue(float value, int decimals) {
  double scale = 1.0;
  for (int i = 0; i < decimals; i++) scale *= 10.0;
  return lround((double)value * scale);
}

static float roundedValue(float value, int decimals) {
  if (!isfinite(value)) return value;
  double scale = 1.0;
  for (int i = 0; i < decimals; i++) scale *= 10.0;
  return (float)((double)scaledValue(value, decimals) / scale);
}

// A NAN measurement never meets a criterion.
static bool roundedAtLeast(float measured, float limit, int decimals) {
  return isfinite(measured) && scaledValue(measured, decimals) >= scaledValue(limit, decimals);
}

static bool roundedAtMost(float measured, float limit, int decimals) {
  return isfinite(measured) && scaledValue(measured, decimals) <= scaledValue(limit, decimals);
}

void roundAutoSetpointRule(AutoSetpointRule_t &rule) {
  // Packed struct: fields by value only.
  rule.stableHours = roundedValue(rule.stableHours, AUTO_SETPOINT_HOURS_DECIMALS);
  rule.pressureStableHours = roundedValue(rule.pressureStableHours, AUTO_SETPOINT_HOURS_DECIMALS);
  rule.sgBelow = roundedValue(rule.sgBelow, AUTO_SETPOINT_SG_DECIMALS);
  rule.co2RateBelow = roundedValue(rule.co2RateBelow, AUTO_SETPOINT_CO2_DECIMALS);
  rule.pressure = roundedValue(rule.pressure, AUTO_SETPOINT_PRESSURE_DECIMALS);
  rule.pressureSlow = roundedValue(rule.pressureSlow, AUTO_SETPOINT_PRESSURE_DECIMALS);
  rule.temperature = roundedValue(rule.temperature, AUTO_SETPOINT_TEMPERATURE_DECIMALS);
  rule.temperatureSlow = roundedValue(rule.temperatureSlow, AUTO_SETPOINT_TEMPERATURE_DECIMALS);
}

static bool inRangeOrEmpty(float value, float minimum, float maximum) {
  return isnan(value) || (isfinite(value) && value >= minimum && value <= maximum);
}

String validateAutoSetpointRule(const AutoSetpointRule_t &rule, bool enforceSetPointLimit) {
  if (rule.manualOnly > 1)
    return "invalid 'manual only' flag.";
  if (rule.requiresPrevious > 1)
    return "invalid 'requires previous rule' flag.";
  if (autoSetpointRuleIsEmpty(rule)) return "";
  if (!rule.manualOnly && !autoSetpointRuleHasTrigger(rule))
    return "at least one trigger is required.";
  if (!inRangeOrEmpty(rule.stableHours, 1.0f, 360.0f))
    return "temperature stable hours must be from 1 to 360.";
  if (!inRangeOrEmpty(rule.pressureStableHours, 1.0f, 360.0f))
    return "pressure stable hours must be from 1 to 360.";
  if (!inRangeOrEmpty(rule.sgBelow, 0.990f, 1.200f))
    return "SG must be from 0.990 to 1.200.";
  if (!inRangeOrEmpty(rule.co2RateBelow, 0.5f, 20.0f))
    return "gCO2/L/d must be from 0.5 to 20.";
  if (!inRangeOrEmpty(rule.pressure, 0.0f, AUTO_SETPOINT_MAX_PRESSURE) ||
      !inRangeOrEmpty(rule.pressureSlow, 0.0f, AUTO_SETPOINT_MAX_PRESSURE))
    return "pressure set points must be from 0 to 2 bar.";
  if (enforceSetPointLimit &&
      (!inRangeOrEmpty(rule.pressure, 0.0f, FMTData.maxSetPointPressure) ||
       !inRangeOrEmpty(rule.pressureSlow, 0.0f, FMTData.maxSetPointPressure)))
    return "pressure set points must not exceed the Maximum pressure setpoint (" + String(FMTData.maxSetPointPressure, 2) + " bar).";
  if (!inRangeOrEmpty(rule.temperature, 0.0f, AUTO_SETPOINT_MAX_TEMPERATURE) ||
      !inRangeOrEmpty(rule.temperatureSlow, 0.0f, AUTO_SETPOINT_MAX_TEMPERATURE))
    return "temperature set points must be from 0 to 42 C.";
  return "";
}

// The given rules with the trigger times in RAM.
static bool writeRules(const AutoSetpointRule_t *rules) {
  static RulesRecord_t record; // 1 KB: not on the stack
  bool saved;
  {
    DataRecordLock lock; // the static record is shared by the web task and the loop
    memset(&record, 0, sizeof(record));
    memcpy(record.rules, rules, sizeof(record.rules));
    portENTER_CRITICAL(&autoSetpointLock);
    for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++) record.triggeredAt[i] = autoSetpointStatus.triggeredAt[i];
    portEXIT_CRITICAL(&autoSetpointLock);
    saved = writeDataRecord(RULES_RECORD, &record, sizeof(record));
  }
  if (!saved) Serial.println("Rules: save to the record file failed");
  return noteStorageWrite(saved, "rules");
}

// The trigger time is already in RAM (the callers set it first): the record is rewritten.
static bool writeTrigger(int index, uint32_t triggeredAt) {
  (void)index;
  (void)triggeredAt;
  AutoSetpointRule_t rules[AUTO_SETPOINT_RULE_COUNT];
  getAutoSetpointRules(rules);
  return writeRules(rules);
}

bool saveAutoSetpointRules(const AutoSetpointRule_t *rules) {
  AutoSetpointRule_t snapshot[AUTO_SETPOINT_RULE_COUNT];
  portENTER_CRITICAL(&autoSetpointLock);
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++) {
    if (autoSetpointStatus.triggeredAt[i] == 0)
      autoSetpointRules[i] = rules[i];
  }
  memcpy(snapshot, autoSetpointRules, sizeof(snapshot));
  portEXIT_CRITICAL(&autoSetpointLock);
  return writeRules(snapshot);
}

bool importAutoSetpointRules(const AutoSetpointRule_t *rules) {
  portENTER_CRITICAL(&autoSetpointLock);
  memcpy(autoSetpointRules, rules, sizeof(autoSetpointRules));
  autoSetpointStatus = {};
  portEXIT_CRITICAL(&autoSetpointLock);
  return writeAutoSetpointsToNIV();
}

bool resetAutoSetpointTrigger(int index) {
  if (index < 0 || index >= AUTO_SETPOINT_RULE_COUNT) return false;
  portENTER_CRITICAL(&autoSetpointLock);
  autoSetpointStatus.triggeredAt[index] = 0;
  portEXIT_CRITICAL(&autoSetpointLock);
  return writeTrigger(index, 0);
}

bool resetAllAutoSetpointTriggers() {
  bool saved = true;
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++)
    saved = resetAutoSetpointTrigger(i) && saved;
  return saved;
}

bool readAutoSetpointsFromEEPROM() {
  resetAutoSetpointsToDefaults();
  eraseLegacyNvs("pvt_autosp", NULL);
  // A record of another size (older rule layout) reads as missing: rules and times dropped.
  static RulesRecord_t record;
  if (!readDataRecord(RULES_RECORD, &record, sizeof(record))) return false;
  AutoSetpointRule_t rules[AUTO_SETPOINT_RULE_COUNT];
  AutoSetpointStatus_t status = {};
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++) {
    rules[i] = record.rules[i];
    rules[i].name[sizeof(rules[i].name) - 1] = '\0';
    status.triggeredAt[i] = record.triggeredAt[i];
    // An invalid stored rule is dropped rather than risk an unexpected action, and it must
    // not stay locked by its trigger time.
    if (validateAutoSetpointRule(rules[i]).length() != 0) {
      rules[i] = emptyRule;
      status.triggeredAt[i] = 0;
    }
  }

  portENTER_CRITICAL(&autoSetpointLock);
  memcpy(autoSetpointRules, rules, sizeof(autoSetpointRules));
  autoSetpointStatus = status;
  portEXIT_CRITICAL(&autoSetpointLock);
  return true;
}

bool writeAutoSetpointsToNIV() {
  AutoSetpointRule_t rules[AUTO_SETPOINT_RULE_COUNT];
  getAutoSetpointRules(rules);
  return writeRules(rules); // with the trigger times in RAM
}

void resetAutoSetpointsToDefaults() {
  portENTER_CRITICAL(&autoSetpointLock);
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++)
    autoSetpointRules[i] = emptyRule;
  autoSetpointStatus = {};
  portEXIT_CRITICAL(&autoSetpointLock);
}

// ===== Evaluation =====

static constexpr unsigned long AUTO_SETPOINT_EVALUATION_MS = 10000UL;
// A gCO2/L/d criterion must hold without interruption for this long.
static constexpr unsigned long AUTO_SETPOINT_CO2_PERSIST_MS = 20UL * 60UL * 1000UL;
// millis() since the gCO2 criterion of each rule holds (0 = not holding).
static unsigned long co2CriterionSince[AUTO_SETPOINT_RULE_COUNT] = {};

static void resetCO2CriterionPersistence() {
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++) co2CriterionSince[i] = 0;
}

// Each value is NAN when it cannot be used; a criterion on a NAN value is
// never met.
static AutoSetpointMeasurements readAutoSetpointMeasurements(uint32_t now) {
  AutoSetpointMeasurements m;
  const bool stable = CountersData.tempState == TEMP_STATE_STABLE &&
                      CountersData.tempStableSince != 0 &&
                      now >= CountersData.tempStableSince &&
                      ControlData.temperature != NOTaTEMP;
  m.stableHours = stable ? float(now - CountersData.tempStableSince) / 3600.0f : NAN;
  const bool pressureStable = CountersData.pressState == TEMP_STATE_STABLE &&
                              CountersData.pressStableSince != 0 &&
                              now >= CountersData.pressStableSince &&
                              pressureReadingValid();
  m.pressureStableHours = pressureStable ? float(now - CountersData.pressStableSince) / 3600.0f : NAN;
  m.sg = (isfinite(beerSG) && beerSG > 0.980f && beerSG < 1.200f) ? beerSG : NAN;
  // Only a positive calculated rate over a 30-min window (never the value
  // held from before a reboot).
  m.co2Rate = getRuleCO2EvolutionGramsPerLiterPerDay();
  return m;
}

// Measurements rounded to the dashboard decimals: hours >=, SG <=, gCO2/L/d <=.
static bool co2CriterionHolds(const AutoSetpointRule_t &rule, float co2Rate) {
  return !isnan(rule.co2RateBelow) && roundedAtMost(co2Rate, rule.co2RateBelow, AUTO_SETPOINT_CO2_DECIMALS);
}

static bool autoSetpointCriteriaMet(const AutoSetpointRule_t &rule, const AutoSetpointMeasurements &m) {
  if (!isnan(rule.stableHours) &&
      !roundedAtLeast(m.stableHours, rule.stableHours, AUTO_SETPOINT_HOURS_DECIMALS)) return false;
  if (!isnan(rule.pressureStableHours) &&
      !roundedAtLeast(m.pressureStableHours, rule.pressureStableHours, AUTO_SETPOINT_HOURS_DECIMALS)) return false;
  if (!isnan(rule.sgBelow) && !roundedAtMost(m.sg, rule.sgBelow, AUTO_SETPOINT_SG_DECIMALS)) return false;
  if (!isnan(rule.co2RateBelow) && !co2CriterionHolds(rule, m.co2Rate)) return false;
  return true;
}

static bool autoSetpointRuleMet(int index, const AutoSetpointRule_t &rule, const AutoSetpointMeasurements &m) {
  if (rule.manualOnly) return false;
  if (!autoSetpointRuleHasTrigger(rule)) return false;
  if (!isnan(rule.co2RateBelow) &&
      (co2CriterionSince[index] == 0 || millis() - co2CriterionSince[index] < AUTO_SETPOINT_CO2_PERSIST_MS))
    return false;
  return autoSetpointCriteriaMet(rule, m);
}

// Same meaning as the set point page: a direct value alone cancels a ramp in
// progress; a slow value ramps from the (possibly new) direct value.
// Returns the notes for the log and the e-mail (pressures cut to the Maximum
// pressure setpoint, which may have been lowered after the rule was saved).
static String applyAutoSetpointActions(const AutoSetpointRule_t &rule) {
  bool changed = false;
  String notes;
  const float limit = FMTData.maxSetPointPressure;
  float pressure = rule.pressure, pressureSlow = rule.pressureSlow;
  if (!isnan(pressure) && pressure > limit) {
    notes += "pressure set point " + String(pressure, 2) + " bar limited to " + String(limit, 2) +
             " bar (Maximum pressure setpoint)\n";
    pressure = limit;
  }
  if (!isnan(pressureSlow) && pressureSlow > limit) {
    notes += "pressure slow set point " + String(pressureSlow, 2) + " bar limited to " + String(limit, 2) +
             " bar (Maximum pressure setpoint)\n";
    pressureSlow = limit;
  }
  if (!isnan(rule.temperature) || !isnan(rule.temperatureSlow)) {
    if (!isnan(rule.temperature)) SetPointData.setPointTemp = rule.temperature;
    SetPointData.setPointSlowTemp = isnan(rule.temperatureSlow) ? NOTaTEMP : rule.temperatureSlow;
    // Restart stability even when the value is unchanged.
    markTemperatureSetpointChanged(SetPointData.setPointSlowTemp != NOTaTEMP);
    changed = true;
  }
  if (!isnan(pressure) || !isnan(pressureSlow)) {
    if (!isnan(pressure)) SetPointData.setPointPressure = pressure;
    SetPointData.setPointSlowPressure = isnan(pressureSlow) ? NOTaTEMP : pressureSlow;
    // Restart stability even when the value is unchanged.
    markPressureSetpointChanged(SetPointData.setPointSlowPressure != NOTaTEMP);
    changed = true;
  }
  if (changed) writeSetPointDataToNIV();
  return notes;
}

static void appendValue(String &text, const char *label, float value, int decimals, const char *unit) {
  if (isnan(value)) return;
  if (text.length()) text += ", ";
  text += label;
  text += String(value, decimals);
  text += unit;
}

String describeAutoSetpointFiring(const AutoSetpointFiring_t &firing) {
  char when[20];
  formatLocalEpochISO(firing.triggeredAt, when, sizeof(when));
  const AutoSetpointRule_t &r = firing.rule;
  const AutoSetpointMeasurements &m = firing.measured;

  String criteria;
  if (firing.manuallyTriggered) {
    criteria += "Triggered manually; measurement criteria were not evaluated.\n";
  } else {
    // The rounded values that were compared.
    const int hd = AUTO_SETPOINT_HOURS_DECIMALS, sd = AUTO_SETPOINT_SG_DECIMALS, cd = AUTO_SETPOINT_CO2_DECIMALS;
    if (!isnan(r.stableHours))
      criteria += "temperature stable >= " + String(roundedValue(r.stableHours, hd), hd) + " h (measured " +
                  String(roundedValue(m.stableHours, hd), hd) + " h)\n";
    if (!isnan(r.pressureStableHours))
      criteria += "pressure stable >= " + String(roundedValue(r.pressureStableHours, hd), hd) + " h (measured " +
                  String(roundedValue(m.pressureStableHours, hd), hd) + " h)\n";
    if (!isnan(r.sgBelow))
      criteria += "SG <= " + String(roundedValue(r.sgBelow, sd), sd) + " (measured " +
                  String(roundedValue(m.sg, sd), sd) + ")\n";
    if (!isnan(r.co2RateBelow))
      criteria += "gCO2/L/d <= " + String(roundedValue(r.co2RateBelow, cd), cd) + " for 20 min (measured " +
                  String(roundedValue(m.co2Rate, cd), cd) + ")\n";
  }
  if (r.requiresPrevious && firing.index > 0)
    criteria += "rule " + String(firing.index) + " already triggered\n";

  String actions;
  appendValue(actions, "temperature set point ", r.temperature, AUTO_SETPOINT_TEMPERATURE_DECIMALS, " C");
  appendValue(actions, "temperature slow set point ", r.temperatureSlow, AUTO_SETPOINT_TEMPERATURE_DECIMALS, " C");
  appendValue(actions, "pressure set point ", r.pressure, AUTO_SETPOINT_PRESSURE_DECIMALS, " bar");
  appendValue(actions, "pressure slow set point ", r.pressureSlow, AUTO_SETPOINT_PRESSURE_DECIMALS, " bar");
  if (!actions.length()) actions = "none (notification only)";

  return "Povoto " + String((int)FMTData.PovotoNum) + ", batch " + String((int)BatchData.batchNumber) +
         " (" + String(BatchData.batchName) + ")\n" +
         "Triggered action rule " + String(firing.index + 1) +
         (r.name[0] ? " - " + String(r.name) : String("")) +
         " triggered at " + String(when) + "\n\n" +
         "Criteria:\n" + criteria + "\nActions applied: " + actions + "\n";
}

static AutoSetpointManualTriggerResult fireAutoSetpointRule(
    int index, uint32_t now, const AutoSetpointMeasurements &measured, bool manuallyTriggered) {
  AutoSetpointRule_t rule;
  AutoSetpointManualTriggerResult result = AutoSetpointManualTriggerResult::Triggered;
  portENTER_CRITICAL(&autoSetpointLock);
  if (autoSetpointStatus.triggeredAt[index] != 0)
    result = AutoSetpointManualTriggerResult::AlreadyTriggered;
  else if (index > 0 && autoSetpointRules[index].requiresPrevious &&
           autoSetpointStatus.triggeredAt[index - 1] == 0)
    result = AutoSetpointManualTriggerResult::PreviousNotTriggered;
  else if (!manuallyTriggered && !autoSetpointRuleMet(index, autoSetpointRules[index], measured))
    result = AutoSetpointManualTriggerResult::InvalidRule;
  else {
    rule = autoSetpointRules[index];
    autoSetpointStatus.triggeredAt[index] = now;
  }
  portEXIT_CRITICAL(&autoSetpointLock);
  if (result != AutoSetpointManualTriggerResult::Triggered) return result;

  // Persist before applying. A failed write must not execute the actions.
  if (!writeTrigger(index, now)) {
    portENTER_CRITICAL(&autoSetpointLock);
    if (autoSetpointStatus.triggeredAt[index] == now)
      autoSetpointStatus.triggeredAt[index] = 0;
    portEXIT_CRITICAL(&autoSetpointLock);
    return AutoSetpointManualTriggerResult::StorageError;
  }

  const String limitNotes = applyAutoSetpointActions(rule);

  const AutoSetpointFiring_t firing = {index, now, rule, measured, manuallyTriggered};
  String report = describeAutoSetpointFiring(firing);
  if (limitNotes.length()) report += "\nLimited:\n" + limitNotes;
  Serial.print("[AUTOSP] ");
  Serial.println(report);

  char subject[160]; // Fits the longest name (AUTO_SETPOINT_NAME_SIZE).
  snprintf(subject, sizeof(subject), "[POVOTO %d] Triggered action rule %d triggered%s%s",
           (int)FMTData.PovotoNum, index + 1, rule.name[0] ? ": " : "", rule.name);
  queuePovotoMail(subject, report);
  return AutoSetpointManualTriggerResult::Triggered;
}

AutoSetpointManualTriggerResult triggerAutoSetpointRuleNow(int index) {
  if (index < 0 || index >= AUTO_SETPOINT_RULE_COUNT)
    return AutoSetpointManualTriggerResult::InvalidRule;
  const uint32_t now = NTPEpoch();
  if (now == 0) return AutoSetpointManualTriggerResult::NoClock;
  return fireAutoSetpointRule(index, now, readAutoSetpointMeasurements(now), true);
}

void evaluateAutoSetpoints() {
  static unsigned long lastEvaluation = 0;
  if (!MILLISDIFF(lastEvaluation, AUTO_SETPOINT_EVALUATION_MS)) return;
  lastEvaluation = millis();
  if (SetPointData.mode != MODE_FERMENTING) {
    resetCO2CriterionPersistence();
    return;
  }

  AutoSetpointRule_t rules[AUTO_SETPOINT_RULE_COUNT];
  AutoSetpointStatus_t status;
  getAutoSetpointRules(rules);
  getAutoSetpointStatus(status);

  bool pending = false;
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++)
    pending = pending || (status.triggeredAt[i] == 0 && !rules[i].manualOnly &&
                          autoSetpointRuleHasTrigger(rules[i]));
  if (!pending) {
    resetCO2CriterionPersistence();
    return;
  }

  const uint32_t now = NTPEpoch();
  if (now == 0) { // No valid time: nothing fires.
    resetCO2CriterionPersistence();
    return;
  }
  const AutoSetpointMeasurements measured = readAutoSetpointMeasurements(now);

  // gCO2 criterion: any evaluation without a usable rate, or with the rounded
  // rate above the limit, restarts the 20 minutes.
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++) {
    const bool holds = co2CriterionHolds(rules[i], measured.co2Rate);
    if (!holds) co2CriterionSince[i] = 0;
    else if (co2CriterionSince[i] == 0) co2CriterionSince[i] = millis() ? millis() : 1;
  }

  // In index order, at most one rule per evaluation, so a rule that changes
  // the temperature restarts stability before the next rule is checked.
  for (int i = 0; i < AUTO_SETPOINT_RULE_COUNT; i++) {
    if (status.triggeredAt[i] != 0) continue;
    if (i > 0 && rules[i].requiresPrevious && status.triggeredAt[i - 1] == 0) continue;
    if (!autoSetpointRuleMet(i, rules[i], measured)) continue;
    if (fireAutoSetpointRule(i, now, measured, false) == AutoSetpointManualTriggerResult::Triggered)
      return;
  }
}
