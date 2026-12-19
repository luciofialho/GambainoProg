#ifndef POVOTO_DATALOG_H
#define POVOTO_DATALOG_H

#include <Arduino.h>

// One last Cold row and Brewfather point after entering Conditioning; after
// them nothing is sent while in Conditioning.
void requestConditioningFinalRecord();

// Pressure after a vent at fixed instants from the valve closing (log only, docs/vent.md, section 9).
constexpr uint8_t RELIEF_POST_VENT_SAMPLES = 11;
constexpr uint16_t RELIEF_POST_VENT_SECONDS[RELIEF_POST_VENT_SAMPLES] = {2, 5, 10, 20, 30, 45, 60, 90, 120, 150, 180};

// Snapshot captured after the post-vent pressure reading and its calculations.
// Keeping this separate from the live globals preserves values that are reset
// when the next vent cycle starts. The sheet keeps its name, Relief.
struct ReliefLogData {
  int povotoNumber;
  unsigned long reliefNumber;
  unsigned long valveOpenedMillis;
  unsigned long pressureReachedTargetMillis;
  unsigned long pressureAfterReliefMillis;
  float temperature;
  float targetPressure;
  float atmosphericPressure;
  const char *atmosphericPressureSource; // "sensor", "sidekick" or "altitude" (docs/atmospheric-pressure.md)
  float environmentTemperature;
  float gasTemperature;            // used for the flow and the headspace moles, C
  const char *gasTemperatureSource; // "headspace" or "liquid" (docs/thermometers.md)
  float effectiveVentingExponent;
  float pressureOnReliefMeasured;
  float currentOnReliefMeasured;
  float pressureReachedTarget;
  float pressureOnReliefExtrapolated;
  float pressureAfterRelief;       // read right after closing (gas still cold)
  float currentAfterRelief;
  float adjustedPressureAfterRelief; // settled, through the exponent
  // Vent (docs/vent.md).
  float ventEstimatedSeconds;      // target drop with the applied headspace
  float ventSafetySeconds;         // safety drop with the smallest plausible headspace
  float ventPlannedSeconds;
  const char *ventLimit;           // "estimate", "minimum" or "safety"
  float ventHeadspaceForTime;      // L
  float ventRealSeconds;           // measured at the digitalWrite of the valve
  float ventMeanPressure;          // log mean of the opening and closing pressures, gauge
  float ventCoolingFactor;
  float ventFlowConstant;          // CO2 (ratio, Z and level included)
  float flowLevelFactor;
  float ventFlowMoles;             // flow model, total moles (CO2 + vapor)
  float ventFermenterSideMoles;    // settled drop x reference headspace / RT
  const char *ventCounted;         // "flow", "fermenter-side" or "none"
  float ventDropPercent;           // settled drop / pressure at opening
  float ventTargetDropPercent;
  float ventVaporFraction;
  float ejectedMolsWithVapor;  // counted moles of the vent, vapor included (ejectedMols is the CO2 only)
  float instantaneousPressureDropFactor;
  float headSpaceVolume;
  float beerVolume;
  float ejectedMols;
  const char *ventHeadspaceStatus;
  double totalMolsEjected;
  float headSpaceCO2Mols;
  double dissolvedCO2Mols;
  double totalCO2Mols;
  float co2AdjustMols;       // SG readings: adjustment x beer volume (not in totalCO2Mols)
  float beerSG;
  unsigned long polytropicSourceReliefNumber;
  uint8_t polytropicSampleCount;
  float polytropicBackExtrapolatedPressure;
  float polytropicFitSlopeBarPerMinute;
  float polytropicFitCurvature;      // bar/min^2
  float polytropicEstimatedExponent;
  float polytropicFitRMSEBar;
  // [DAILY-HS] headSpaceVolume is the applied value; these explain where it came from.
  float headSpaceMeasured;   // this vent's apparent headspace when it fed the average (NAN = not used)
  float headSpaceApparent;   // flow moles / settled drop, always (NAN = not available)
  float headSpaceEMA;        // headspaceFiltered after the update
  float headSpaceDaily;      // 24-hour average (NAN = no hours)
  uint8_t dailyHours;
  const char *dailyState;    // "valid", "hold" or "ema"
  float reliefDropRatio;     // fermenter side / flow model = measured / expected drop (docs/alarms.md)
  const char *reliefCheck;   // "ok", "partial", "no-effect" or "" (not checked)
  float ventAirFraction;     // air of the filling in the vented gas (docs/vent.md, section 4)
  float ventAirMols;         // counted moles x ventAirFraction
  float ventExponentPhi;     // phi(P, t) of the post-relief exponent (NAN with the reserve)
  const char *ventExponentSource; // curve, curve-edge or reserve
  long ventReadingDelayMs;   // reading after closing - closing (ms)
  // Log only (docs/vent.md, section 9): the calibration in use and the recovery after the source vent.
  float fmtVolume;           // FMTData.FMTVolume, L
  float vRef;                // co2BeerVolume(), L
  uint32_t phiTableEpoch;    // FMTData.ventPhi: time of its test or edit (0 = none, the reserve)
  float flowCurveK, flowCurveBeta; // FMTData.ventCurve
  float zeroShiftBar;        // compensated - uncompensated pressure at the P_on current, drift + Patm (NAN = none configured)
  float zeroDriftSlope;      // mbar/C (NAN = no compensation configured)
  float zeroCompTemperature; // Tc of the compensation at P_on, C (NAN = none)
  float zeroCompPatm;        // Patm of the sealed-reference compensation at P_on, hPa (NAN = off)
  // Vent polytropicSourceReliefNumber, at RELIEF_POST_VENT_SECONDS after its closing (NAN = not collected).
  float postVentPressure[RELIEF_POST_VENT_SAMPLES];
  long postVentMaxLateMs;    // largest acquisition - nominal instant of the samples (-1 = no sample)
};

// One row of the Task log per finished or cancelled task, sent after the
// pressure samples that follow it (or earlier, when a new task starts).
constexpr uint8_t TASK_LOG_PRESSURE_SAMPLES = 4; // +1, +3, +5 and +10 min
struct TaskLogData {
  const char *task;       // "Dump", "Gas", ...
  const char *outcome;    // "finished", "timeout" or "cancelled"
  uint32_t startEpoch;    // local NTP epoch, 0 = no NTP
  uint32_t endEpoch;
  float durationSeconds;
  float temperature;      // beer, at the end
  float environmentTemperature;
  float atmosphericPressure;
  const char *co2Mode;    // dissolved-CO2 state at the end
  float gasRate;          // g/L/d, NAN = no decision
  float pressureStart;    // P1
  float pressureEnd;      // P2 as read
  float pressureEndIso;   // Dump: P2 after the polytropic correction
  float headSpaceBefore;
  float headSpaceAfter;
  float deltaH;           // Dump: headspace change applied (NAN = not applied)
  float beerVolume;       // after the task
  float dumpedVolume;     // batch total
  float pressureAfter[TASK_LOG_PRESSURE_SAMPLES]; // NAN = not collected
  // [ADDITIONS] Only in the "Addition" rows; NAN / "" in the other tasks.
  float addVolumeBefore;  // V (L)
  float addVolume;        // Va (L)
  const char *addVolumeSource; // "typed" / "mass"
  const char *addMaterial;     // log name of the material (Additions.cpp)
  float addMassKg;        // typed values (NAN = not given)
  float addBrix;
  float addSG;
  float addSugarsKg;
  float addABV;
  float addExtractG;      // S (g)
  float addEthanolG;
  float addCO2Factor;
  float addOEeq;          // equivalent original extract after it (P)
  float addSGAfter;
  int addHeadspaceShift;  // 1 = applied headspace reduced by Va, 0 = not, -1 = not an addition
  const char *addNote;
  // Dump and Gas: total change not counted as production up to the end of the
  // task, mol (docs/dissolved-co2.md, section 4); NAN in the other tasks.
  float co2NotCounted;
  // SG readings (docs/sg-readings.md): only in the "SG" rows; NAN in the others.
  float sgMeasured;
  float sgBefore;          // calculated SG just before the reading
  float co2AdjustMols;     // new adjustment x beer volume
  float co2AdjustPrevMols; // previous adjustment x beer volume
  float flowLevelCandidate; // NAN = none
  // Volume rebase (docs/volume-rebase.md): only in the "Volume rebase" rows; NAN / -1 in the others.
  float volumeRefBefore;   // V_ref (L)
  float volumeRefAfter;
  float rebaseHeadspace;   // mean apparent headspace of the window (L)
  float rebaseHeadspaceSE;
  float rebaseSlope;       // L/h
  float rebaseSlopeSE;
  int rebaseVents;
  float rebaseSGAfter;     // SG right after (SGBefore: right before)
  // Pressure fall inside the task window (Dump, Gas; logging only, for the polytropic exponent of a slow
  // fall): seconds from its start (first reading TASK_DROP_START_BAR below PressureStart) and from its end
  // (last new minimum, by more than TASK_DROP_MIN_STEP_BAR) to the end of the task, and the minimum. NAN
  // without a fall and in the rows that are not tasks.
  float dropStartToEndSeconds;
  float dropEndToEndSeconds;
  float pressureMin;
};

// [ADDITIONS] Empty addition columns of a task row (and the SG reading ones).
inline void clearTaskLogAdditionFields(TaskLogData &data) {
  data.addVolumeBefore = data.addVolume = data.addExtractG = data.addEthanolG = NAN;
  data.addMassKg = data.addBrix = data.addSG = data.addSugarsKg = NAN;
  data.addABV = data.addCO2Factor = data.addOEeq = data.addSGAfter = NAN;
  data.addVolumeSource = data.addMaterial = data.addNote = "";
  data.addHeadspaceShift = -1;
  data.sgMeasured = data.sgBefore = data.co2AdjustMols = data.co2AdjustPrevMols = NAN;
  data.flowLevelCandidate = NAN;
  data.volumeRefBefore = data.volumeRefAfter = data.rebaseHeadspace = data.rebaseHeadspaceSE = NAN;
  data.rebaseSlope = data.rebaseSlopeSE = data.rebaseSGAfter = NAN;
  data.rebaseVents = -1;
  data.dropStartToEndSeconds = data.dropEndToEndSeconds = data.pressureMin = NAN;
}

void doDataLog();
void doReliefDataLog(const ReliefLogData &data);
void doTaskDataLog(const TaskLogData &data);
const char *taskWindowTypeToText(byte type); // "Dump", "Gas", ... ("" = none)
void maybeSendBrewfatherLog();
void formatLocalEpochISO(uint32_t epoch, char *out, size_t outSize);

#endif  // POVOTO_DATALOG_H
