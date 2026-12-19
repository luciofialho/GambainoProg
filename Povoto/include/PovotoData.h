#ifndef POVOTODATA_H
#define POVOTODATA_H

#include <arduino.h>
#include <ESPAsyncWebServer.h>
#include "VentModel.h"
#include "IOTK_DallasMgr.h"

// Fermenter operating modes
#define MODE_OFF                 0
#define MODE_BREWING_TRANSFERING 1
#define MODE_FERMENTING          2
#define MODE_CONDITIONING        3
// Manual control: like Off for the control and the logs (outputs only through
// the overrides of the Control page, no batch), shown as "Manual control".
#define MODE_MANUAL              4
inline bool modeIsOffLike(unsigned mode) { return mode == MODE_OFF || mode == MODE_MANUAL; }

// Helper macros to stringify defines at compile time
#define XSTR(x) #x
#define TOSTR(x) XSTR(x)

constexpr int DEFAULT_DATA_LOG_INTERVAL_SECONDS = 60;
inline bool isValidDataLogIntervalSeconds(int seconds) {
  return seconds == 30 || seconds == 60 || seconds == 120 || seconds == 300 || seconds == 600;
}


struct CoolingCyclePoint_t {
  float onMinutes;
  float offMinutes;
} __attribute__((packed));

struct HeaterCycle_t {
  bool enabled;
  float onMinutes;
  float offMinutes;
} __attribute__((packed));

// Increment to clear/rewrite the active Povoto namespaces after loading them.
// 4 (2026-11-12): floats and doubles stored as integers (1 NVS entry instead of 3).
// 5 (2026-12-05): the rewrite drops the keys no longer read (te-final tag, old vent curves, fermOffset).
constexpr uint32_t PVT_NVS_SCHEMA_VERSION = 5;

struct FMTData_t {
  uint32_t nvsSchemaVersion;
  byte PovotoNum;
  bool googleLogEnabled; // Google Sheets datalog on/off (default on)
  bool debugMode; // bench board: simulated sensors, short timings (default true)
  float FMTVolume;
  float FMTAltitude;
  int dataLogIntervalSeconds;
  float FMTEffectiveVentingExponent;
  // Direct vent (docs/vent.md): drop of the gauge pressure aimed at by each
  // vent. The minimum opening (VENT_MIN_SECONDS) and the safety drop
  // (VENT_SAFETY_DROP_FACTOR x target) are fixed.
  float ventTargetDropPercent;
  // Level of the flow curve converted to CO2, adjusted between batches by the
  // degassed SG (manual P7).
  float flowLevelFactor;
  // Valve flow curve (k, beta) saved from a venting test (air), and the fixed
  // reference curve the tests are compared with (all zero = none).
  VentModel::Curve ventCurve;
  VentModel::Curve ventReferenceCurve;
  // Table of the post-relief exponent phi measured by the venting test (docs/vent.md, section 1), saved with the
  // curve (and the reference); invalid (no nodes) = the reserve FMTEffectiveVentingExponent.
  VentModel::PhiTable ventPhi;
  VentModel::PhiTable ventPhiRef;
  float pressure0Current;
  float pressure1Bar;
  float pressure1Current;
  // Thermal drift of the zero (docs/pressure-sensor-zero.md): ambient temperature at points A and B
  // (NAN = unknown) and the change of the sensor current per degree, uA/C (0 = no compensation). In current,
  // not in mbar: it does not depend on the gain of the line (pressureDriftMbarPerC() gives the mbar).
  float pressure0Celsius;
  float pressure1Celsius;
  float pressureDriftMicroamp;
  // Standard error of that slope, uA/C, saved with it by "Use test zero and slope" (NAN = unknown: typed;
  // the venting test then takes 10% of the slope).
  float pressureDriftMicroampError;
  // Sealed-reference sensor (docs/pressure-sensor-zero.md): the reading follows the atmospheric pressure 1:1
  // (1 mbar per hPa). On: the zero moves by the change of the SideKick Patm from that of point A. Patm of
  // points A and B, hPa (NAN = unknown; point B unknown = that of point A).
  bool pressurePatmCompensation;
  float pressure0Patm;
  float pressure1Patm;
  // Contingency for a failed sensor (docs/pressure-sensor-disabled.md): the INA226 is still read,
  // the pressure is 0 and shown as N/A, no alarm, the CO2 accounting is frozen.
  bool pressureSensorDisabled;
  float maximumPressure;     // security pressure (valve opens above it)
  float maxSetPointPressure;   // highest pressure set point accepted (NVS maxSetPress)
  float lastExpTankVolume;     // last expansion tank volume typed on the fermenter volume routine (NVS lastExpTankVol)
  int   nucleationWindow;
  bool adaptiveTemperature; // Optional anticipatory control; estimates have a separate NVS checkpoint.
  HeaterCycle_t heater;
  CoolingCyclePoint_t coolingCycle[3]; // Fixed rows: 20, 10 and 0 degrees C.
  // ROM address of the Dallas thermometer of each role (DALLAS_ROLE_*),
  // all zeros = not assigned; one NVS key per role (docs/thermometers.md).
  uint8_t dallasAddress[3][8];
  // The fermenter thermometer offset is kept by IOTK_DallasMgr, by ROM (page /dallas).
} __attribute__((packed));

// Thermometer roles on the Dallas bus. Unassigned: the fermenter has no
// reading (never chosen automatically), the environment comes from the
// ESP-NOW broadcast and the gas temperature is the fermenter's (no headspace
// thermometer).
constexpr uint8_t DALLAS_ROLE_FERMENTER = 0;
constexpr uint8_t DALLAS_ROLE_ENVIRONMENT = 1;
constexpr uint8_t DALLAS_ROLE_HEADSPACE = 2; // gas in the headspace (docs/thermometers.md)
constexpr uint8_t DALLAS_ROLE_COUNT = 3;


extern FMTData_t FMTData;

inline bool isValidVentTargetDrop(float percent) { return isfinite(percent) && percent >= 1.0f && percent <= 15.0f; }
// Fixed vent limits: the minimum opening wins over the safety drop (planVent).
constexpr float VENT_MIN_SECONDS = 1.5f;
constexpr float VENT_SAFETY_DROP_FACTOR = 2.0f;
// The pressure sensor (0 to 2 bar) reads reasonably well up to 2.3 bar.
constexpr float MAX_SECURITY_PRESSURE_LIMIT = 2.3f;
constexpr float MAX_SETPOINT_PRESSURE_LIMIT = 2.0f;
inline bool isValidMaximumPressure(float bar) { return isfinite(bar) && bar > 2.0f && bar <= MAX_SECURITY_PRESSURE_LIMIT; }
// The highest pressure set point is below the security pressure and up to 2 bar.
inline bool isValidMaxSetPointPressure(float bar, float securityBar) {
  return isfinite(bar) && bar > 0.0f && bar <= MAX_SETPOINT_PRESSURE_LIMIT && bar < securityBar;
}
// Povoto numbers are 0 (not set yet) to 99 (the cloud ids are site * 100 + number).
inline bool isValidPovotoNumber(int number) { return number >= 0 && number <= 99; }
inline bool isValidFlowLevelFactor(float factor) { return isfinite(factor) && factor >= 0.5f && factor <= 1.5f; }
// Reference temperature of a pressure calibration point (ambient, C).
inline bool isValidPressureCelsius(float celsius) { return isfinite(celsius) && celsius >= -10.0f && celsius <= 50.0f; }
// Thermal drift of the zero, uA/C (FMT1 drifted about -50, i.e. -7.5 mbar/C at 6.7 mA/bar).
inline bool isValidPressureDriftMicroamp(float slope) { return isfinite(slope) && fabsf(slope) <= 500.0f; }
inline bool isValidPressurePatm(float hPa) { return isfinite(hPa) && hPa >= 700.0f && hPa <= 1100.0f; }
// Same limit as IOTK_DallasMgr, which keeps the offset (a backup of any accepted offset restores).
inline bool isValidThermometerOffset(float offset) {
  return isfinite(offset) && fabsf(offset) <= DALLAS_MGR_MAX_OFFSET_C;
}
// Rows 20, 10 and 0 C, each time from 0.01 to 1440 min. The on time cannot
// increase as the temperature drops (it is recalculated during a run); the
// rest time has no order.
inline bool validCoolingCycle(const CoolingCyclePoint_t cycle[3]) {
  for (int i = 0; i < 3; ++i)
    if (!(isfinite(cycle[i].onMinutes) && cycle[i].onMinutes >= 0.01f && cycle[i].onMinutes <= 1440.0f &&
          isfinite(cycle[i].offMinutes) && cycle[i].offMinutes >= 0.01f && cycle[i].offMinutes <= 1440.0f))
      return false;
  return cycle[0].onMinutes >= cycle[1].onMinutes && cycle[1].onMinutes >= cycle[2].onMinutes;
}

struct UserConfigurationData_t {
  int screensaverTime;
  int keypadPin;
  int displayBrightness; // 1..10
  int ledBrightness;     // 1..10, the RGB status LED (neopixel)
} __attribute__((packed));
extern UserConfigurationData_t UserConfigurationData;
bool readUserConfigurationDataFromEEPROM();
bool writeUserConfigurationDataToNIV();
extern float Patm;


// Batch data
struct BatchData_t {
  char batchName[32]; 
  uint16_t batchNumber;
  char batchDate[11];
  float batchOG;
  float initialBeerVolume;
  float startPressure;
  float startTemperature;
} __attribute__((packed));

extern BatchData_t BatchData;

// Set points
struct SetPointData_t {
  byte mode;  // MODE_OFF=0, MODE_BREWING_TRANSFERING=1, MODE_FERMENTING=2, MODE_CONDITIONING=3, MODE_MANUAL=4
  float setPointTemp;
  float setPointSlowTemp;
  float setPointSlowTempSpeed;
  float setPointPressure;
  float setPointSlowPressure;
  float setPointSlowPressureSpeed;
} __attribute__((packed));

extern SetPointData_t SetPointData;

// Override of the vent valve (Control page, "Valve"); not saved, a boot returns to Auto.
// Open holds the valve open (at most 10 min); Closed suspends the automatic reliefs, but
// never the one above the maximum security pressure (docs/vent.md).
constexpr byte VALVE_OVERRIDE_AUTO = 0;
constexpr byte VALVE_OVERRIDE_OPEN = 1;
constexpr byte VALVE_OVERRIDE_CLOSED = 2;

// control
struct ControlData_t {
  float temperature;
  float pressure;
  bool chillerSwitch;
  bool heaterSwitch;
  bool transferValve;
  byte chillerOverride;
  byte heaterOverride;
  byte transferOverride; // VALVE_OVERRIDE_*
} __attribute__((packed));

extern ControlData_t ControlData;

// [DAILY-HS] 24-hour headspace average: one bin per hour (hourId = local NTP
// epoch / 3600), each hour weighted equally.
constexpr int DAILY_HS_BINS = 24;
constexpr int DAILY_HS_MIN_HOURS = 18;

struct DailyHeadspaceBin_t {
  uint32_t hourId;
  uint16_t count;
  float sum;     // sum of the headspace measurements of that hour (L)
} __attribute__((packed));

struct DailyHeadspace_t {
  DailyHeadspaceBin_t bins[DAILY_HS_BINS];
  float heldValue; // last valid daily value (NAN = none)
} __attribute__((packed));

// Counters data
struct CountersData_t {
  uint32_t totalReliefCount;
  double totalMolsEjected;
  double CO2InSolution;
  // Integral of net produced CO2, normalized by the beer volume at each event.
  double CO2MolsProducedPerLiter;
  float headSpaceVolume;
  // Beer volume removed through completed manual Dump tasks (L).
  float dumpedVolume;
  // Dump tasks that added to dumpedVolume.
  uint32_t dumpCount;
  long int totalChillTime; // seconds
  long int totalHeatTime;  // seconds
  // Dissolved-CO2 state, restored after reboot (docs/dissolved-co2.md):
  // 0 = half-life, 1 = equilibrium (immediate), 2 = initial, 3 = half-life armed.
  uint8_t co2DissolvedMode;
  // Temperature stability phase (TEMP_STATE_*) and the local NTP epoch
  // (UTC-3) at which it became stable (0 = not yet stable).
  uint8_t tempState;
  uint32_t tempStableSince;
  // Time-at-set-point count of the temperature triggers (docs/triggered-actions.md):
  // TEMP_REACH_* side from which the reading approaches the set point (NONE =
  // not armed: ramp in progress or set point just changed) and the local NTP
  // epoch at which it reached it (0 = not yet).
  uint8_t tempReachDir;
  uint32_t tempReachedAt;
  // Same for pressure (TEMP_STATE_* values). It becomes stable inside the
  // relief cycle of the final target (see PressureControl.cpp).
  uint8_t pressState;
  uint32_t pressStableSince;
  // [DAILY-HS] Hourly bins and held value of the 24-hour headspace average.
  DailyHeadspace_t dailyHs;
  // Last gCO2/L/d from a mature window and its local NTP epoch, reported
  // after a reboot while the new window is short (docs/gco2-rate.md).
  float co2RateHeld;
  uint32_t co2RateHeldAt;
  // Local NTP epoch at which the half-life was armed by added fermentables
  // (0 = not armed, or armed before NTP).
  uint32_t co2ArmedAt;
  // CO2 debt of the produced-CO2 integral (mol): falls of the CO2 total, paid
  // by later rises before they count as production. Survives a reboot.
  double co2CorrectionDebt;
  // gCO2/L/d transition (docs/gco2-rate.md): local NTP epoch of its start
  // (0 = none; 1 = start at the next sample, after the first boot of this
  // firmware or back from Conditioning), direction of the dissolved CO2
  // (CO2_TRANS_*), Henry equilibrium before it (mol), the last stable rate
  // and its epoch (NAN/0 = none), and the epoch of the first relief with the
  // pressure stable (0 = none yet).
  uint32_t co2TransStart;
  uint8_t co2TransDir;
  float co2TransHenryRef;
  float co2TransRate;
  uint32_t co2TransRateAt;
  uint32_t co2TransReliefAt;
  // [ADDITIONS] Material additions (docs/additions.md), per liter of the
  // current mixture: dilution of the original wort (1 = none), added extract
  // and ethanol (g/L), the added sugar still to ferment with its extract-
  // equivalent excess of CO2 (g/L), and the excess already realized (g/L).
  double additionDilution;
  double addedExtractPerLiterG;
  double addedEthanolPerLiterG;
  double addSugarPoolGL;
  double addSugarPoolExcessGL;
  double addCO2ExcessGL;
  // SG readings (docs/sg-readings.md), per liter of the current mixture and
  // diluted by the additions like CO2MolsProducedPerLiter: the CO2 adjustment
  // added to the integral by the last measured SG (mol/L, either sign), the
  // CO2 vented and counted by the flow model (mol/L), and the flowLevelFactor
  // that would explain the adjustment (log only; NAN = none).
  double co2AdjustPerLiter;
  double ventFlowPerLiter;
  float flowLevelCandidate;
  // Air of the filling still in the headspace (docs/vent.md, section 4): its partial pressure
  // at the batch's start temperature (bar abs). Every vent and dump takes the same fraction of
  // every gas; 0 = no air (purged below 0.1%, or not tracked).
  float airPartialRef;
  // Reference beer volume (L, docs/extract.md): the divisor of the per-liter CO2 quantities
  // and the volume of the dissolved CO2. Fixed at the first vent from the typed volume (or
  // at the third from the headspace without one); then changed only by dumps, additions
  // and rebases (docs/volume-rebase.md). NAN = not fixed yet (beerVolume is used).
  float beerVolumeRef;
} __attribute__((packed));

#define TEMP_STATE_STABLE          0
#define TEMP_STATE_CHANGING_DIRECT 1
#define TEMP_STATE_CHANGING_SLOW   2
// Was stable, then left the tolerance band; becomes STABLE again with a new time.
#define TEMP_STATE_UNSTABLE        3

// CountersData.tempReachDir
#define TEMP_REACH_NONE 0
#define TEMP_REACH_UP   1  // reading below the set point: reached at >= set point
#define TEMP_REACH_DOWN 2  // reading above the set point: reached at <= set point

// CountersData.co2TransDir: how the dissolved CO2 moves in a transition.
#define CO2_TRANS_UNKNOWN   0
#define CO2_TRANS_ABSORBING 1 // pressure up or cooling: net release <= production
#define CO2_TRANS_RELEASING 2 // pressure down or warming: net release >= production
#define CO2_TRANS_MIXED     3 // both in the same transition

extern CountersData_t CountersData;

// [ADDITIONS] Record of the batch's additions (record file /store/additions.bin,
// the whole struct), written only when an addition is
// registered or undone. The undo inverts the entry's own numbers.
constexpr uint8_t ADDITIONS_MAX = 16;
constexpr size_t ADDITION_NOTE_SIZE = 24;
struct AdditionEntry_t {
  uint32_t epoch;        // local NTP epoch (0 = no NTP)
  float volumeBefore;    // V (L)
  float volumeAdded;     // Va (L)
  float extractG;        // S (g)
  float ethanolG;        // g
  float abv;             // % v/v of the material
  float co2Factor;       // CO2 yield relative to Balling's
  float oeEq;            // equivalent original extract right after (P)
  float sgAfter;         // beerSG right after
  // Typed by the operator (NAN = not given):
  float massKg;
  float brix;            // syrup or fruit
  float sg;              // gravity of a liquid, as SG
  float sugarsKg;        // sugars of a tincture, extract of Other
  uint32_t reliefCount;  // totalReliefCount at the registration
  uint8_t material;      // ADDITION_* (Additions.h)
  uint8_t volumeTyped;   // 1 = Va typed, 0 = estimated from the mass
  uint8_t headspaceShifted; // 1 = the applied headspace was reduced by Va
  char note[ADDITION_NOTE_SIZE];
} __attribute__((packed));
struct AdditionsRecord_t {
  uint8_t count;
  AdditionEntry_t entries[ADDITIONS_MAX];
};
extern AdditionsRecord_t AdditionsRecord;
bool readAdditionsRecordFromNIV();
bool writeAdditionsRecordToNIV();

// SG readings of the batch (record file /store/sgreadings.bin, the whole
// struct), written at each step; the oldest is dropped when full. Only the last
// entry can be open (collecting or pending): docs/sg-readings.md.
constexpr uint8_t SG_READINGS_MAX = 16;
enum : uint8_t {
  SG_READING_REGISTERED = 0,
  SG_READING_COLLECTING = 1, // sample being taken (in Fermenting, the SG sample task)
  SG_READING_PENDING = 2,    // sample taken, waiting for the measured SG
};
struct SGReadingEntry_t {
  uint32_t epoch;          // start of the collection, local NTP epoch (0 = no NTP)
  float sgMeasured;        // degassed, 20/20; NAN while open
  float sgBefore;          // beerSG at the collection (with the previous adjustment)
  float adjustPerLiter;    // co2AdjustPerLiter after (mol/L)
  float prevAdjustPerLiter; // at the collection
  float ventFlowPerLiter;  // mol/L at the collection
  float beerVolume;        // L at the registration
  float flowLevelFactor;   // configured at the collection
  float flowLevelCandidate; // NAN = none
  uint8_t mode;            // SetPointData.mode at the collection
  float rawPerLiter;       // CO2MolsProducedPerLiter at the collection
  float dilution;          // additionDilution at the collection
  uint32_t registeredEpoch; // when the SG was typed (the adjustment changed); 0 while open
  uint8_t state;           // SG_READING_*
} __attribute__((packed));
struct SGReadingsRecord_t {
  uint8_t count;
  SGReadingEntry_t entries[SG_READINGS_MAX];
};
extern SGReadingsRecord_t SGReadingsRecord;
bool readSGReadingsRecordFromNIV();
bool writeSGReadingsRecordToNIV();

// Rebases of the reference beer volume (record file /store/rebases.bin, the whole struct;
// docs/volume-rebase.md). Each one keeps its origin, so V_ref can be recomputed later
// (Vh x F_new / F_old) without measuring again. The oldest is dropped when full.
constexpr uint8_t VOLUME_REBASES_MAX = 8;
enum : uint8_t {
  VOLUME_REBASE_VENT = 0,  // FMTVolume - the mean apparent headspace of the vents (page button)
  VOLUME_REBASE_TYPED = 1, // the initial beer volume edited on the batch page
};
struct VolumeRebaseEntry_t {
  uint32_t epoch;          // local NTP epoch of the rebase (0 = no NTP)
  uint8_t origin;          // VOLUME_REBASE_*
  float volumeBefore;      // V_ref (L)
  float volumeAfter;
  // Origin of a vent rebase (NAN/0 for a typed one):
  float headspaceMean;     // mean of the hourly means of the apparent headspace (L)
  float headspaceSE;       // standard error of that mean, by hours (L)
  float slope;             // least squares over the vents (L/h)
  float slopeSE;
  float pressure;          // mean gauge pressure of the vents (bar)
  float setPoint;          // pressure set point (bar)
  float airFraction;       // air in the headspace at the rebase
  uint32_t windowStart;    // epoch of the first vent of the window
  float windowHours;       // first to last vent
  uint16_t vents;
  uint8_t hours;           // hours with vents
  float flowLevelFactor;   // in force: V_ref = FMTVolume - Vh x F_new / F_old
  float fmtVolume;
  // SG of the batch right before and after, and the anchor of the graph correction (the last
  // registered SG reading before the rebase: SG measured and collection epoch; OG and 0 without).
  float sgBefore;
  float sgAfter;
  float anchorSG;
  uint32_t anchorEpoch;
} __attribute__((packed));
struct VolumeRebaseRecord_t {
  uint8_t count;
  VolumeRebaseEntry_t entries[VOLUME_REBASES_MAX];
};
extern VolumeRebaseRecord_t VolumeRebaseRecord;
bool readVolumeRebaseRecordFromNIV();
bool writeVolumeRebaseRecordToNIV();

// Function prototypes
void povotoDataInit();
bool resetPovotoDataToFactoryDefaults();

bool readFMTDataFromEEPROM();
bool writeFMTDataToNIV();

// Save results of the persisted data (NVS and record files). noteStorageWrite() returns
// `saved`; a page compares storageFailureCount() before and after its save to report a
// failure; storageFailureStatus() is the /getstatus line (empty with no failure).
bool noteStorageWrite(bool saved, const char *what);
uint32_t storageFailureCount();
size_t storageFailureStatus(char *out, size_t size);


bool readBatchDataFromEEPROM();
bool writeBatchDataToNIV();

bool readSetPointDataFromEEPROM();
bool writeSetPointDataToNIV();

// Re-selects the atmospheric pressure source (altitude changed); AtmosphericPressure.cpp.
void updatePatmFromFMTAltitude();

void resetCountersForNewBatch();
// Conditioning: the fermenter becomes a plain refrigerator (docs/conditioning.md).
void enterConditioning();
void resumeFermentingFromConditioning();
bool readCountersDataFromEEPROM();
bool writeCountersDataToNIV();
bool writeTempStabilityToNIV();
bool writePressureStabilityToNIV();
bool writeDailyHeadspaceToNIV(); // [DAILY-HS]
void resetDailyHeadspace();      // [DAILY-HS] all bins empty, no held value
void maybePersistCountersData();
void updateCountersTimes(bool chillOn, bool heatOn);


#endif // POVOTODATA_H
