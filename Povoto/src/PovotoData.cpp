#include <arduino.h>
#include <math.h>
#include <Preferences.h>
#include "PovotoFilesystem.h"
#include "PovotoCommon.h"
#include "PovotoData.h"
#include "PressureControl.h"
#include "AutoSetpoints.h"
#include "PovotoTasks.h"
#include "TemperatureControl.h"
#include "TemperatureLearning.h"
#include "datalog.h"
#include "GraphHistory.h"
#include "Feedback.h"
#include "PovotoMail.h"

// Preferences writes a float or a double as a blob: 3 NVS entries for 4 or 8 bytes. This
// one writes their bits as an integer (1 entry) under the same key and reads either form,
// so the stored values convert at the schema 4 rewrite (docs/NVS-storage.md). The values
// are identical bit for bit.
class PovotoStore : public Preferences {
public:
  size_t putFloat(const char *key, float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return putUInt(key, bits) == sizeof(bits) ? sizeof(float) : 0;
  }
  size_t putDouble(const char *key, double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return putULong64(key, bits) == sizeof(bits) ? sizeof(double) : 0;
  }
  float getFloat(const char *key, float defaultValue = NAN) {
    if (getType(key) != PT_U32) return Preferences::getFloat(key, defaultValue); // blob or missing
    const uint32_t bits = getUInt(key, 0);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
  }
  double getDouble(const char *key, double defaultValue = NAN) {
    if (getType(key) != PT_U64) return Preferences::getDouble(key, defaultValue); // blob or missing
    const uint64_t bits = getULong64(key, 0);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
  }
};

// Largest size of each blob and string in the NVS, as tests/check_storage_schema.py counts
// them for the NVS budget (docs/NVS-storage.md). A change here must be made there too.
static_assert(sizeof(VentModel::Curve) == 20, "ventFlow2/ventFlowRef2: update NVS_ITEM_BYTES");
static_assert(sizeof(VentModel::ExponentFit) == 52, "ventPhi/ventPhiRef: update NVS_ITEM_BYTES");
static_assert(sizeof(FMTData.coolingCycle) == 24, "cooling: update NVS_ITEM_BYTES");
static_assert(sizeof(FMTData.heater) == 9, "heater: update NVS_ITEM_BYTES");
static_assert(sizeof(BatchData.batchName) == 32, "name: update NVS_ITEM_BYTES");
static_assert(sizeof(BatchData.batchDate) == 11, "date: update NVS_ITEM_BYTES");

// Every save of the persisted data reports here (docs/NVS-storage.md). Pages compare the
// failure count before and after their save; /getstatus shows the last failure, which also
// covers the saves made in the background and from the TFT.
static volatile uint32_t storageFailures = 0;
static const char *volatile storageFailureWhat = "";
static volatile uint32_t storageFailureEpoch = 0;
unsigned long int NTPEpoch(); // IOTK_NTP

bool noteStorageWrite(bool saved, const char *what) {
  if (!saved) {
    storageFailureWhat = what;
    storageFailureEpoch = NTPEpoch();
    ++storageFailures;
  }
  return saved;
}

uint32_t storageFailureCount() {
  return storageFailures;
}

size_t storageFailureStatus(char *out, size_t size) {
  if (!out || size == 0) return 0;
  out[0] = '\0';
  if (!storageFailures) return 0;
  char when[24] = "-";
  if (storageFailureEpoch) formatLocalEpochISO(storageFailureEpoch, when, sizeof(when));
  const int n = snprintf(out, size, "<b>Save failures since boot: %lu</b> (last: %s at %s)<br>",
                         (unsigned long)storageFailures, storageFailureWhat, when);
  return n > 0 ? ((size_t)n < size ? (size_t)n : size - 1) : 0;
}

// FMT data

FMTData_t FMTData = {
  .nvsSchemaVersion = 0, // Missing version must trigger the first rewrite.
  .PovotoNum = 0,
  .googleLogEnabled = true,
  .debugMode = true,
  .FMTVolume = 120.0,
  .FMTAltitude = 0.0,
  .dataLogIntervalSeconds = DEFAULT_DATA_LOG_INTERVAL_SECONDS,
  .FMTEffectiveVentingExponent = 1.2900f,
  .ventTargetDropPercent = 6.0f,
  .flowLevelFactor = 1.0f,
  .ventCurve = VentModel::defaultCurve(),
  .ventReferenceCurve = {},
  .ventPhi = {},
  .ventPhiRef = {},
  .pressure0Current = 4.5,
  .pressure1Bar = 0.5,
  .pressure1Current = 8.5,
  .pressure0Celsius = NAN,
  .pressure1Celsius = NAN,
  .pressureDriftSlope = 0.0f,
  .pressureDriftSlopeError = NAN,
  .pressureSensorDisabled = false,
  .maximumPressure = 2.3f,
  .maxSetPointPressure = 2.0f,
  .lastExpTankVolume = 2.0f,
  .nucleationWindow = 30,
  .adaptiveTemperature = false,
  .heater = {true, 0.5f, 2.0f},
  .coolingCycle = {{30.0f, 15.0f}, {20.0f, 10.0f}, {5.0f, 8.0f}},
  .dallasAddress = {},
  .fermenterThermometerOffset = 0.0f
};

UserConfigurationData_t UserConfigurationData = {120, 6350, 10, 10};

float Patm = 1.0f;


// batch data

BatchData_t BatchData = {
  .batchName = {'n','a','m','e','l','e','s','s',0},
  .batchNumber = 0,
  .batchDate = {'0','0','/','0','0','/','0','0','0','0',0},
  .batchOG = 1.050f,
  .initialBeerVolume = 0.0f,
  .startPressure = 0.0f,
  .startTemperature = 0.0f
};

// set points

SetPointData_t SetPointData = {
  .mode = 0,
  .setPointTemp = 18.0,
  .setPointSlowTemp = NOTaTEMP,
  .setPointSlowTempSpeed = 4.0f,
  .setPointPressure = 0.2,
  .setPointSlowPressure = NOTaTEMP,
  .setPointSlowPressureSpeed = 0.5f
};

// control data

ControlData_t ControlData = {
  .temperature = 0.0,
  .pressure = 0.0,
  .chillerSwitch = false,
  .heaterSwitch = false,
  .transferValve = false,
  .chillerOverride = 0,
  .heaterOverride = 0,
  .transferOverride = VALVE_OVERRIDE_AUTO
};

// counters data

CountersData_t CountersData = {
  .totalReliefCount = 0,
  .totalMolsEjected = 0.0,
  .CO2InSolution = 0.0,
  .CO2MolsProducedPerLiter = 0.0,
  .headSpaceVolume = 0.0f,
  .dumpedVolume = 0.0f,
  .dumpCount = 0,
  .totalChillTime = 0,
  .totalHeatTime = 0,
  .co2DissolvedMode = 2, // initial
  .tempState = TEMP_STATE_CHANGING_DIRECT,
  .tempStableSince = 0,
  .pressState = TEMP_STATE_CHANGING_DIRECT,
  .pressStableSince = 0,
  .dailyHs = {{}, NAN}, // [DAILY-HS] empty bins, no held value
  .co2RateHeld = NAN,
  .co2RateHeldAt = 0,
  .co2ArmedAt = 0,
  .co2CorrectionDebt = 0.0,
  .co2TransStart = 0,
  .co2TransDir = CO2_TRANS_UNKNOWN,
  .co2TransHenryRef = NAN,
  .co2TransRate = NAN,
  .co2TransRateAt = 0,
  .co2TransReliefAt = 0,
  .additionDilution = 1.0, // [ADDITIONS] no additions
  .addedExtractPerLiterG = 0.0,
  .addedEthanolPerLiterG = 0.0,
  .addSugarPoolGL = 0.0,
  .addSugarPoolExcessGL = 0.0,
  .addCO2ExcessGL = 0.0,
  .co2AdjustPerLiter = 0.0, // SG readings: none
  .ventFlowPerLiter = 0.0,
  .flowLevelCandidate = NAN,
  .airPartialRef = 0.0f,  // no air tracked
  .beerVolumeRef = NAN    // not fixed
};

AdditionsRecord_t AdditionsRecord = {}; // [ADDITIONS]
SGReadingsRecord_t SGReadingsRecord = {};
VolumeRebaseRecord_t VolumeRebaseRecord = {};

// =============


// Direct per-field NVS access. Schema changes trigger a startup rewrite.
static bool validCycleMinutes(float value) {
  return isfinite(value) && value >= 0.01f && value <= 1440.0f;
}

static const FMTData_t defaultFMTData = FMTData;
bool readFMTDataFromEEPROM() {
  FMTData = defaultFMTData;
  PovotoStore store;
  if (!store.begin("pvt_settings", true)) return false;
  FMTData.pressure0Current = store.getFloat("p0Current", defaultFMTData.pressure0Current);
  if (!isfinite(FMTData.pressure0Current)) FMTData.pressure0Current = defaultFMTData.pressure0Current;
  FMTData.pressure1Bar = store.getFloat("p1Bar", defaultFMTData.pressure1Bar);
  if (!isfinite(FMTData.pressure1Bar)) FMTData.pressure1Bar = defaultFMTData.pressure1Bar;
  FMTData.pressure1Current = store.getFloat("p1Current", defaultFMTData.pressure1Current);
  if (!isfinite(FMTData.pressure1Current)) FMTData.pressure1Current = defaultFMTData.pressure1Current;
  FMTData.pressure0Celsius = store.getFloat("p0Celsius", NAN);
  if (!isValidPressureCelsius(FMTData.pressure0Celsius)) FMTData.pressure0Celsius = NAN;
  FMTData.pressure1Celsius = store.getFloat("p1Celsius", NAN);
  if (!isValidPressureCelsius(FMTData.pressure1Celsius)) FMTData.pressure1Celsius = NAN;
  FMTData.pressureDriftSlope = store.getFloat("driftSlope", 0.0f);
  if (!isValidPressureDriftSlope(FMTData.pressureDriftSlope)) FMTData.pressureDriftSlope = 0.0f;
  FMTData.pressureDriftSlopeError = store.getFloat("driftSlopeSe", NAN);
  if (!(FMTData.pressureDriftSlopeError >= 0.0f)) FMTData.pressureDriftSlopeError = NAN;
  FMTData.pressureSensorDisabled = store.getBool("pressDisabled", false);
  FMTData.maximumPressure = store.getFloat("maxPressure", defaultFMTData.maximumPressure);
  if (!isValidMaximumPressure(FMTData.maximumPressure)) FMTData.maximumPressure = defaultFMTData.maximumPressure;
  FMTData.maxSetPointPressure = store.getFloat("maxSetPress", defaultFMTData.maxSetPointPressure);
  // A missing key (older firmware) or one at or above the security pressure
  // falls back to the default, kept below the security pressure.
  if (!isValidMaxSetPointPressure(FMTData.maxSetPointPressure, FMTData.maximumPressure))
    FMTData.maxSetPointPressure = min(defaultFMTData.maxSetPointPressure, FMTData.maximumPressure - 0.1f);
  FMTData.lastExpTankVolume = store.getFloat("lastExpTankVol", defaultFMTData.lastExpTankVolume);
  if (!isfinite(FMTData.lastExpTankVolume) || FMTData.lastExpTankVolume <= 0.0f) FMTData.lastExpTankVolume = defaultFMTData.lastExpTankVolume;
  FMTData.nucleationWindow = store.getInt("nucleation", defaultFMTData.nucleationWindow);
  FMTData.nvsSchemaVersion = store.getUInt("schemaVersion", 0);
  FMTData.PovotoNum = store.getUChar("number", defaultFMTData.PovotoNum);
  if (!isValidPovotoNumber(FMTData.PovotoNum)) FMTData.PovotoNum = defaultFMTData.PovotoNum;
  FMTData.googleLogEnabled = store.getBool("gLogOn", defaultFMTData.googleLogEnabled);
  FMTData.debugMode = store.getBool("debugMode", defaultFMTData.debugMode);
  FMTData.adaptiveTemperature = store.getBool("adaptiveTemp", defaultFMTData.adaptiveTemperature);
  FMTData.FMTVolume = store.getFloat("volume", defaultFMTData.FMTVolume);
  if (!isfinite(FMTData.FMTVolume)) FMTData.FMTVolume = defaultFMTData.FMTVolume;
  FMTData.FMTAltitude = store.getFloat("altitude", defaultFMTData.FMTAltitude);
  if (!isfinite(FMTData.FMTAltitude)) FMTData.FMTAltitude = defaultFMTData.FMTAltitude;
  FMTData.dataLogIntervalSeconds = store.getInt("logInterval", defaultFMTData.dataLogIntervalSeconds);
  if (!isValidDataLogIntervalSeconds(FMTData.dataLogIntervalSeconds))
    FMTData.dataLogIntervalSeconds = defaultFMTData.dataLogIntervalSeconds;
  FMTData.FMTEffectiveVentingExponent = store.getFloat("ventExponent", defaultFMTData.FMTEffectiveVentingExponent);
  if (!isfinite(FMTData.FMTEffectiveVentingExponent)) FMTData.FMTEffectiveVentingExponent = defaultFMTData.FMTEffectiveVentingExponent;
  FMTData.ventTargetDropPercent = store.getFloat("ventDrop", defaultFMTData.ventTargetDropPercent);
  if (!isValidVentTargetDrop(FMTData.ventTargetDropPercent)) FMTData.ventTargetDropPercent = defaultFMTData.ventTargetDropPercent;
  FMTData.flowLevelFactor = store.getFloat("flowLevel", defaultFMTData.flowLevelFactor);
  if (!isValidFlowLevelFactor(FMTData.flowLevelFactor)) FMTData.flowLevelFactor = defaultFMTData.flowLevelFactor;
  // A blob of another size or an invalid curve keeps the default (18/09) curve
  // and no reference.
  // Valve + outlet curve (k, beta, no t0): new keys; the cubic curve of the first versions stays in
  // "ventCurve" / "ventRefCurve" for the fallback firmware, and the (k, beta, t0) one of the test versions in
  // "ventFlow" / "ventFlowRef" (32 bytes of the old layout are not read).
  if (store.getBytesLength("ventFlow2") == sizeof(FMTData.ventCurve))
    store.getBytes("ventFlow2", &FMTData.ventCurve, sizeof(FMTData.ventCurve));
  if (!VentModel::validCurve(FMTData.ventCurve)) FMTData.ventCurve = defaultFMTData.ventCurve;
  if (store.getBytesLength("ventFlowRef2") == sizeof(FMTData.ventReferenceCurve))
    store.getBytes("ventFlowRef2", &FMTData.ventReferenceCurve, sizeof(FMTData.ventReferenceCurve));
  if (!VentModel::validCurve(FMTData.ventReferenceCurve)) FMTData.ventReferenceCurve = defaultFMTData.ventReferenceCurve;
  // Post-relief exponent phi(P, t) (docs/vent.md, section 1): a missing key, another size or an invalid fit = none
  // (the reserve ventExponent is used).
  if (store.getBytesLength("ventPhi") == sizeof(FMTData.ventPhi))
    store.getBytes("ventPhi", &FMTData.ventPhi, sizeof(FMTData.ventPhi));
  if (!VentModel::validExponentFit(FMTData.ventPhi)) FMTData.ventPhi = defaultFMTData.ventPhi;
  if (store.getBytesLength("ventPhiRef") == sizeof(FMTData.ventPhiRef))
    store.getBytes("ventPhiRef", &FMTData.ventPhiRef, sizeof(FMTData.ventPhiRef));
  if (!VentModel::validExponentFit(FMTData.ventPhiRef)) FMTData.ventPhiRef = defaultFMTData.ventPhiRef;
  if (store.getBytesLength("cooling") == sizeof(FMTData.coolingCycle))
    store.getBytes("cooling", &FMTData.coolingCycle, sizeof(FMTData.coolingCycle));
  if (!validCoolingCycle(FMTData.coolingCycle))
    memcpy(FMTData.coolingCycle, defaultFMTData.coolingCycle, sizeof(FMTData.coolingCycle));
  uint8_t heaterBytes[sizeof(FMTData.heater)];
  if (store.getBytesLength("heater") == sizeof(heaterBytes) &&
      store.getBytes("heater", heaterBytes, sizeof(heaterBytes)) == sizeof(heaterBytes) &&
      heaterBytes[0] <= 1) {
    memcpy(&FMTData.heater, heaterBytes, sizeof(heaterBytes));
    if (!validCycleMinutes(FMTData.heater.onMinutes) ||
        !validCycleMinutes(FMTData.heater.offMinutes))
      FMTData.heater = defaultFMTData.heater;
  }
  // One 8-byte key per Dallas role: roles can be added or retired without
  // invalidating the others (a missing key or another size = not assigned).
  if (store.getBytesLength("dallasFerm") == 8)
    store.getBytes("dallasFerm", FMTData.dallasAddress[DALLAS_ROLE_FERMENTER], 8);
  if (store.getBytesLength("dallasEnv") == 8)
    store.getBytes("dallasEnv", FMTData.dallasAddress[DALLAS_ROLE_ENVIRONMENT], 8);
  if (store.getBytesLength("dallasHeadspace") == 8)
    store.getBytes("dallasHeadspace", FMTData.dallasAddress[DALLAS_ROLE_HEADSPACE], 8);
  FMTData.fermenterThermometerOffset = store.getFloat("fermOffset", defaultFMTData.fermenterThermometerOffset);
  if (!isValidThermometerOffset(FMTData.fermenterThermometerOffset))
    FMTData.fermenterThermometerOffset = defaultFMTData.fermenterThermometerOffset;
  store.end();
  return true;
}

bool writeFMTDataToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_settings", false)) {
    Serial.println("NVS: cannot open pvt_settings");
    return noteStorageWrite(false, "settings");
  }
  bool saved = true;
  saved = (store.putFloat("ventDrop", FMTData.ventTargetDropPercent) == sizeof(float)) && saved;
  saved = (store.putFloat("flowLevel", FMTData.flowLevelFactor) == sizeof(float)) && saved;
  saved = (store.putBytes("ventFlow2", &FMTData.ventCurve, sizeof(FMTData.ventCurve)) == sizeof(FMTData.ventCurve)) && saved;
  saved = (store.putBytes("ventFlowRef2", &FMTData.ventReferenceCurve, sizeof(FMTData.ventReferenceCurve)) ==
           sizeof(FMTData.ventReferenceCurve)) && saved;
  saved = (store.putBytes("ventPhi", &FMTData.ventPhi, sizeof(FMTData.ventPhi)) == sizeof(FMTData.ventPhi)) && saved;
  saved = (store.putBytes("ventPhiRef", &FMTData.ventPhiRef, sizeof(FMTData.ventPhiRef)) == sizeof(FMTData.ventPhiRef)) && saved;
  saved = (store.putUChar("number", FMTData.PovotoNum) == sizeof(FMTData.PovotoNum)) && saved;
  saved = (store.putBool("gLogOn", FMTData.googleLogEnabled) == sizeof(uint8_t)) && saved;
  saved = (store.putBool("debugMode", FMTData.debugMode) == sizeof(uint8_t)) && saved;
  saved = (store.putBool("adaptiveTemp", FMTData.adaptiveTemperature) == sizeof(uint8_t)) && saved;
  saved = (store.putFloat("volume", FMTData.FMTVolume) == sizeof(FMTData.FMTVolume)) && saved;
  saved = (store.putFloat("altitude", FMTData.FMTAltitude) == sizeof(FMTData.FMTAltitude)) && saved;
  saved = (store.putInt("logInterval", FMTData.dataLogIntervalSeconds) == sizeof(FMTData.dataLogIntervalSeconds)) && saved;
  saved = (store.putFloat("ventExponent", FMTData.FMTEffectiveVentingExponent) == sizeof(FMTData.FMTEffectiveVentingExponent)) && saved;
  saved = (store.putBytes("cooling", &FMTData.coolingCycle, sizeof(FMTData.coolingCycle)) == sizeof(FMTData.coolingCycle)) && saved;
  saved = (store.putBytes("heater", &FMTData.heater, sizeof(FMTData.heater)) == sizeof(FMTData.heater)) && saved;
  saved = (store.putBytes("dallasFerm", FMTData.dallasAddress[DALLAS_ROLE_FERMENTER], 8) == 8) && saved;
  saved = (store.putBytes("dallasEnv", FMTData.dallasAddress[DALLAS_ROLE_ENVIRONMENT], 8) == 8) && saved;
  saved = (store.putBytes("dallasHeadspace", FMTData.dallasAddress[DALLAS_ROLE_HEADSPACE], 8) == 8) && saved;
  saved = (store.putFloat("fermOffset", FMTData.fermenterThermometerOffset) ==
           sizeof(FMTData.fermenterThermometerOffset)) && saved;
  saved = (store.putFloat("p0Current", FMTData.pressure0Current) == sizeof(FMTData.pressure0Current)) && saved;
  saved = (store.putFloat("p1Bar", FMTData.pressure1Bar) == sizeof(FMTData.pressure1Bar)) && saved;
  saved = (store.putFloat("p1Current", FMTData.pressure1Current) == sizeof(FMTData.pressure1Current)) && saved;
  saved = (store.putFloat("p0Celsius", FMTData.pressure0Celsius) == sizeof(FMTData.pressure0Celsius)) && saved;
  saved = (store.putFloat("p1Celsius", FMTData.pressure1Celsius) == sizeof(FMTData.pressure1Celsius)) && saved;
  saved = (store.putFloat("driftSlope", FMTData.pressureDriftSlope) == sizeof(FMTData.pressureDriftSlope)) && saved;
  saved = (store.putFloat("driftSlopeSe", FMTData.pressureDriftSlopeError) == sizeof(FMTData.pressureDriftSlopeError)) && saved;
  saved = (store.putBool("pressDisabled", FMTData.pressureSensorDisabled) == sizeof(uint8_t)) && saved;
  saved = (store.putFloat("maxPressure", FMTData.maximumPressure) == sizeof(FMTData.maximumPressure)) && saved;
  saved = (store.putFloat("maxSetPress", FMTData.maxSetPointPressure) == sizeof(FMTData.maxSetPointPressure)) && saved;
  saved = (store.putFloat("lastExpTankVol", FMTData.lastExpTankVolume) == sizeof(FMTData.lastExpTankVolume)) && saved;
  saved = (store.putInt("nucleation", FMTData.nucleationWindow) == sizeof(FMTData.nucleationWindow)) && saved;
  // Write the completion marker only after all settings were saved.
  if (saved)
    saved = store.putUInt("schemaVersion", FMTData.nvsSchemaVersion) == sizeof(FMTData.nvsSchemaVersion);
  store.end();
  if (!saved) Serial.println("NVS: FMTData save incomplete");
  return noteStorageWrite(saved, "settings");
}

static const UserConfigurationData_t defaultUserConfigurationData = UserConfigurationData;
bool readUserConfigurationDataFromEEPROM() {
  UserConfigurationData = defaultUserConfigurationData;
  PovotoStore store;
  if (!store.begin("pvt_user", true)) return false;
  UserConfigurationData.screensaverTime = store.getInt("screensaver", defaultUserConfigurationData.screensaverTime);
  UserConfigurationData.keypadPin = store.getInt("keypadPin", defaultUserConfigurationData.keypadPin);
  UserConfigurationData.displayBrightness = store.getInt("brightness", defaultUserConfigurationData.displayBrightness);
  UserConfigurationData.ledBrightness = store.getInt("ledBrightness", defaultUserConfigurationData.ledBrightness);
  if (UserConfigurationData.ledBrightness < 1 || UserConfigurationData.ledBrightness > 10) UserConfigurationData.ledBrightness = defaultUserConfigurationData.ledBrightness;
  if (UserConfigurationData.screensaverTime < 10) UserConfigurationData.screensaverTime = defaultUserConfigurationData.screensaverTime;
  if (UserConfigurationData.keypadPin < 0 || UserConfigurationData.keypadPin > 9999) UserConfigurationData.keypadPin = defaultUserConfigurationData.keypadPin;
  if (UserConfigurationData.displayBrightness < 1 || UserConfigurationData.displayBrightness > 10) UserConfigurationData.displayBrightness = defaultUserConfigurationData.displayBrightness;
  store.end();
  return true;
}

bool writeUserConfigurationDataToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_user", false)) {
    Serial.println("NVS: cannot open pvt_user");
    return noteStorageWrite(false, "user configuration");
  }
  bool saved = true;
  saved = (store.putInt("screensaver", UserConfigurationData.screensaverTime) == sizeof(UserConfigurationData.screensaverTime)) && saved;
  saved = (store.putInt("keypadPin", UserConfigurationData.keypadPin) == sizeof(UserConfigurationData.keypadPin)) && saved;
  saved = (store.putInt("brightness", UserConfigurationData.displayBrightness) == sizeof(UserConfigurationData.displayBrightness)) && saved;
  saved = (store.putInt("ledBrightness", UserConfigurationData.ledBrightness) == sizeof(UserConfigurationData.ledBrightness)) && saved;
  store.end();
  if (!saved) Serial.println("NVS: UserConfigurationData save incomplete");
  return noteStorageWrite(saved, "user configuration");
}

static const BatchData_t defaultBatchData = BatchData;
bool readBatchDataFromEEPROM() {
  BatchData = defaultBatchData;
  PovotoStore store;
  if (!store.begin("pvt_batch", true)) return false;
  store.getString("name", String(defaultBatchData.batchName)).toCharArray(BatchData.batchName, sizeof(BatchData.batchName));
  BatchData.batchNumber = store.getUShort("number", defaultBatchData.batchNumber);
  store.getString("date", String(defaultBatchData.batchDate)).toCharArray(BatchData.batchDate, sizeof(BatchData.batchDate));
  BatchData.batchOG = store.getFloat("og", defaultBatchData.batchOG);
  if (!isfinite(BatchData.batchOG)) BatchData.batchOG = defaultBatchData.batchOG;
  BatchData.initialBeerVolume = store.getFloat("initialBeerVol", defaultBatchData.initialBeerVolume);
  if (!isfinite(BatchData.initialBeerVolume) || BatchData.initialBeerVolume < 0.0f)
    BatchData.initialBeerVolume = defaultBatchData.initialBeerVolume;
  BatchData.startPressure = store.getFloat("startPressure", defaultBatchData.startPressure);
  if (!isfinite(BatchData.startPressure)) BatchData.startPressure = defaultBatchData.startPressure;
  BatchData.startTemperature = store.getFloat("startTemp", defaultBatchData.startTemperature);
  if (!isfinite(BatchData.startTemperature)) BatchData.startTemperature = defaultBatchData.startTemperature;
  store.end();
  return true;
}

bool writeBatchDataToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_batch", false)) {
    Serial.println("NVS: cannot open pvt_batch");
    return noteStorageWrite(false, "batch");
  }
  bool saved = true;
  saved = (store.putString("name", BatchData.batchName) == strlen(BatchData.batchName)) && saved;
  saved = (store.putUShort("number", BatchData.batchNumber) == sizeof(BatchData.batchNumber)) && saved;
  saved = (store.putString("date", BatchData.batchDate) == strlen(BatchData.batchDate)) && saved;
  saved = (store.putFloat("og", BatchData.batchOG) == sizeof(BatchData.batchOG)) && saved;
  saved = (store.putFloat("initialBeerVol", BatchData.initialBeerVolume) == sizeof(BatchData.initialBeerVolume)) && saved;
  saved = (store.putFloat("startPressure", BatchData.startPressure) == sizeof(BatchData.startPressure)) && saved;
  saved = (store.putFloat("startTemp", BatchData.startTemperature) == sizeof(BatchData.startTemperature)) && saved;
  store.end();
  if (!saved) Serial.println("NVS: BatchData save incomplete");
  return noteStorageWrite(saved, "batch");
}

static const SetPointData_t defaultSetPointData = SetPointData;
bool readSetPointDataFromEEPROM() {
  SetPointData = defaultSetPointData;
  PovotoStore store;
  if (!store.begin("pvt_setpoint", true)) return false;
  SetPointData.mode = store.getUChar("mode", defaultSetPointData.mode);
  SetPointData.setPointTemp = store.getFloat("temperature", defaultSetPointData.setPointTemp);
  if (!isfinite(SetPointData.setPointTemp)) SetPointData.setPointTemp = defaultSetPointData.setPointTemp;
  SetPointData.setPointSlowTemp = store.getFloat("slowTemp", defaultSetPointData.setPointSlowTemp);
  if (!isfinite(SetPointData.setPointSlowTemp)) SetPointData.setPointSlowTemp = defaultSetPointData.setPointSlowTemp;
  SetPointData.setPointSlowTempSpeed = store.getFloat("slowTempSpeed", defaultSetPointData.setPointSlowTempSpeed);
  if (!isfinite(SetPointData.setPointSlowTempSpeed) ||
      SetPointData.setPointSlowTempSpeed < 1.0f || SetPointData.setPointSlowTempSpeed > 8.0f)
    SetPointData.setPointSlowTempSpeed = defaultSetPointData.setPointSlowTempSpeed;
  SetPointData.setPointPressure = store.getFloat("pressure", defaultSetPointData.setPointPressure);
  if (!isfinite(SetPointData.setPointPressure)) SetPointData.setPointPressure = defaultSetPointData.setPointPressure;
  SetPointData.setPointSlowPressure = store.getFloat("slowPressure", defaultSetPointData.setPointSlowPressure);
  if (!isfinite(SetPointData.setPointSlowPressure)) SetPointData.setPointSlowPressure = defaultSetPointData.setPointSlowPressure;
  SetPointData.setPointSlowPressureSpeed = store.getFloat("slowPressSpeed", defaultSetPointData.setPointSlowPressureSpeed);
  if (!isfinite(SetPointData.setPointSlowPressureSpeed) ||
      SetPointData.setPointSlowPressureSpeed < 0.1f || SetPointData.setPointSlowPressureSpeed > 2.0f)
    SetPointData.setPointSlowPressureSpeed = defaultSetPointData.setPointSlowPressureSpeed;
  if (SetPointData.mode > MODE_MANUAL) SetPointData.mode = defaultSetPointData.mode;
  store.end();
  return true;
}

bool writeSetPointDataToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_setpoint", false)) {
    Serial.println("NVS: cannot open pvt_setpoint");
    return noteStorageWrite(false, "set points");
  }
  bool saved = true;
  saved = (store.putUChar("mode", SetPointData.mode) == sizeof(SetPointData.mode)) && saved;
  saved = (store.putFloat("temperature", SetPointData.setPointTemp) == sizeof(SetPointData.setPointTemp)) && saved;
  saved = (store.putFloat("slowTemp", SetPointData.setPointSlowTemp) == sizeof(SetPointData.setPointSlowTemp)) && saved;
  saved = (store.putFloat("slowTempSpeed", SetPointData.setPointSlowTempSpeed) == sizeof(SetPointData.setPointSlowTempSpeed)) && saved;
  saved = (store.putFloat("pressure", SetPointData.setPointPressure) == sizeof(SetPointData.setPointPressure)) && saved;
  saved = (store.putFloat("slowPressure", SetPointData.setPointSlowPressure) == sizeof(SetPointData.setPointSlowPressure)) && saved;
  saved = (store.putFloat("slowPressSpeed", SetPointData.setPointSlowPressureSpeed) == sizeof(SetPointData.setPointSlowPressureSpeed)) && saved;
  store.end();
  if (!saved) Serial.println("NVS: SetPointData save incomplete");
  return noteStorageWrite(saved, "set points");
}

static const CountersData_t defaultCountersData = CountersData;

// [DAILY-HS] The 24-hour headspace block lives in the record file /store/dailyhs.bin
// (PovotoFilesystem.h); until 2026-11 it was the blob pvt_counters/dailyHs, which helped fill
// the NVS (not migrated: erased at boot). Written only when it differs from what the file has.
static const char DAILY_HS_RECORD[] = "dailyhs.bin";
static bool writeDailyHeadspaceRecord(const DailyHeadspace_t &dailyHs) {
  static DailyHeadspace_t written;
  static bool writtenValid = false;
  DataRecordLock lock; // web task and loop: the cache must match the file
  if (writtenValid && memcmp(&written, &dailyHs, sizeof(written)) == 0) return true;
  if (!writeDataRecord(DAILY_HS_RECORD, &dailyHs, sizeof(dailyHs))) {
    Serial.println("Daily headspace: save to the record file failed");
    return false;
  }
  written = dailyHs;
  writtenValid = true;
  return true;
}

bool readCountersDataFromEEPROM() {
  CountersData = defaultCountersData;
  PovotoStore store;
  if (!store.begin("pvt_counters", true)) return false;
  CountersData.totalReliefCount = store.getUInt("reliefCount", defaultCountersData.totalReliefCount);
  CountersData.totalMolsEjected = store.getDouble("molsEjected", defaultCountersData.totalMolsEjected);
  if (!isfinite(CountersData.totalMolsEjected)) CountersData.totalMolsEjected = defaultCountersData.totalMolsEjected;
  CountersData.CO2InSolution = store.getDouble("co2Solution", defaultCountersData.CO2InSolution);
  if (!isfinite(CountersData.CO2InSolution)) CountersData.CO2InSolution = defaultCountersData.CO2InSolution;
  CountersData.CO2MolsProducedPerLiter = store.getDouble("co2MolsPerLiter",
    defaultCountersData.CO2MolsProducedPerLiter);
  if (!isfinite(CountersData.CO2MolsProducedPerLiter) || CountersData.CO2MolsProducedPerLiter < 0.0)
    CountersData.CO2MolsProducedPerLiter = defaultCountersData.CO2MolsProducedPerLiter;
  CountersData.headSpaceVolume = store.getFloat("headSpace", defaultCountersData.headSpaceVolume);
  if (!isfinite(CountersData.headSpaceVolume)) CountersData.headSpaceVolume = defaultCountersData.headSpaceVolume;
  CountersData.dumpedVolume = store.getFloat("dumpedVolume", defaultCountersData.dumpedVolume);
  if (!isfinite(CountersData.dumpedVolume) || CountersData.dumpedVolume < 0.0f)
    CountersData.dumpedVolume = defaultCountersData.dumpedVolume;
  CountersData.dumpCount = store.getUInt("dumpCount", defaultCountersData.dumpCount);
  CountersData.totalChillTime = store.getInt("chillTime", defaultCountersData.totalChillTime);
  CountersData.totalHeatTime = store.getInt("heatTime", defaultCountersData.totalHeatTime);
  CountersData.co2DissolvedMode = store.getUChar("co2Mode", defaultCountersData.co2DissolvedMode);
  if (CountersData.co2DissolvedMode > 3) CountersData.co2DissolvedMode = defaultCountersData.co2DissolvedMode;
  CountersData.tempState = store.getUChar("tempState", defaultCountersData.tempState);
  CountersData.tempStableSince = store.getUInt("tempStableAt", defaultCountersData.tempStableSince);
  // STABLE requires a timestamp and CHANGING_* must not carry one.
  if (CountersData.tempState > TEMP_STATE_UNSTABLE ||
      (CountersData.tempState == TEMP_STATE_STABLE) != (CountersData.tempStableSince != 0)) {
    CountersData.tempState = defaultCountersData.tempState;
    CountersData.tempStableSince = defaultCountersData.tempStableSince;
  }
  CountersData.pressState = store.getUChar("pressState", defaultCountersData.pressState);
  CountersData.pressStableSince = store.getUInt("pressStableAt", defaultCountersData.pressStableSince);
  if (CountersData.pressState > TEMP_STATE_UNSTABLE ||
      (CountersData.pressState == TEMP_STATE_STABLE) != (CountersData.pressStableSince != 0)) {
    CountersData.pressState = defaultCountersData.pressState;
    CountersData.pressStableSince = defaultCountersData.pressStableSince;
  }
  // [DAILY-HS] A record of another size, or with non-finite values, restarts empty.
  eraseLegacyNvs("pvt_counters", "dailyHs");
  bool dailyHsValid = readDataRecord(DAILY_HS_RECORD, &CountersData.dailyHs, sizeof(CountersData.dailyHs));
  for (int i = 0; dailyHsValid && i < DAILY_HS_BINS; i++)
    dailyHsValid = isfinite(CountersData.dailyHs.bins[i].sum);
  if (!dailyHsValid) CountersData.dailyHs = defaultCountersData.dailyHs;
  CountersData.co2RateHeld = store.getFloat("co2RateHeld", defaultCountersData.co2RateHeld);
  CountersData.co2RateHeldAt = store.getUInt("co2RateAt", defaultCountersData.co2RateHeldAt);
  if (!isfinite(CountersData.co2RateHeld) || CountersData.co2RateHeldAt == 0) {
    CountersData.co2RateHeld = defaultCountersData.co2RateHeld;
    CountersData.co2RateHeldAt = defaultCountersData.co2RateHeldAt;
  }
  CountersData.co2ArmedAt = store.getUInt("co2ArmedAt", defaultCountersData.co2ArmedAt);
  CountersData.co2CorrectionDebt = store.getDouble("co2Debt", defaultCountersData.co2CorrectionDebt);
  if (!isfinite(CountersData.co2CorrectionDebt) || CountersData.co2CorrectionDebt < 0.0)
    CountersData.co2CorrectionDebt = defaultCountersData.co2CorrectionDebt;
  // Without the key (first boot of this firmware) a transition starts at the
  // next sample: the state before the boot is unknown.
  CountersData.co2TransStart = store.getUInt("co2TrStart", 1);
  CountersData.co2TransDir = store.getUChar("co2TrDir", defaultCountersData.co2TransDir);
  if (CountersData.co2TransDir > CO2_TRANS_MIXED) CountersData.co2TransDir = CO2_TRANS_UNKNOWN;
  CountersData.co2TransHenryRef = store.getFloat("co2TrHenry", defaultCountersData.co2TransHenryRef);
  CountersData.co2TransRate = store.getFloat("co2TrRate", defaultCountersData.co2TransRate);
  CountersData.co2TransRateAt = store.getUInt("co2TrRateAt", defaultCountersData.co2TransRateAt);
  if (!isfinite(CountersData.co2TransRate) || CountersData.co2TransRateAt == 0) {
    CountersData.co2TransRate = defaultCountersData.co2TransRate;
    CountersData.co2TransRateAt = defaultCountersData.co2TransRateAt;
  }
  CountersData.co2TransReliefAt = store.getUInt("co2TrRelief", defaultCountersData.co2TransReliefAt);
  // [ADDITIONS] Without the keys (first boot of this firmware): no additions.
  CountersData.additionDilution = store.getDouble("addDilution", defaultCountersData.additionDilution);
  if (!isfinite(CountersData.additionDilution) || CountersData.additionDilution <= 0.0 ||
      CountersData.additionDilution > 1.0)
    CountersData.additionDilution = defaultCountersData.additionDilution;
  CountersData.addedExtractPerLiterG = store.getDouble("addExtractGL", defaultCountersData.addedExtractPerLiterG);
  CountersData.addedEthanolPerLiterG = store.getDouble("addEthanolGL", defaultCountersData.addedEthanolPerLiterG);
  CountersData.addSugarPoolGL = store.getDouble("addPoolGL", defaultCountersData.addSugarPoolGL);
  CountersData.addSugarPoolExcessGL = store.getDouble("addPoolExcGL", defaultCountersData.addSugarPoolExcessGL);
  CountersData.addCO2ExcessGL = store.getDouble("addCO2ExcGL", defaultCountersData.addCO2ExcessGL);
  double *const addedValues[] = {&CountersData.addedExtractPerLiterG, &CountersData.addedEthanolPerLiterG,
                                 &CountersData.addSugarPoolGL, &CountersData.addSugarPoolExcessGL,
                                 &CountersData.addCO2ExcessGL};
  for (double *value : addedValues)
    if (!isfinite(*value) || *value < 0.0) *value = 0.0;
  // SG readings: without the keys, no adjustment.
  CountersData.co2AdjustPerLiter = store.getDouble("co2AdjL", defaultCountersData.co2AdjustPerLiter);
  if (!isfinite(CountersData.co2AdjustPerLiter)) CountersData.co2AdjustPerLiter = 0.0;
  CountersData.ventFlowPerLiter = store.getDouble("ventFlowL", defaultCountersData.ventFlowPerLiter);
  if (!isfinite(CountersData.ventFlowPerLiter) || CountersData.ventFlowPerLiter < 0.0)
    CountersData.ventFlowPerLiter = 0.0;
  CountersData.flowLevelCandidate = store.getFloat("flowCand", defaultCountersData.flowLevelCandidate);
  // Air and reference volume: without the keys (a batch started by an older firmware) no air
  // is tracked and V_ref is fixed from the headspace at the next vent.
  CountersData.airPartialRef = store.getFloat("airRef", defaultCountersData.airPartialRef);
  if (!isfinite(CountersData.airPartialRef) || CountersData.airPartialRef < 0.0f || CountersData.airPartialRef > 3.0f)
    CountersData.airPartialRef = 0.0f;
  CountersData.beerVolumeRef = store.getFloat("vRef", defaultCountersData.beerVolumeRef);
  if (!isfinite(CountersData.beerVolumeRef) || CountersData.beerVolumeRef <= 0.0f)
    CountersData.beerVolumeRef = NAN;
  store.end();
  return true;
}

bool writeCountersDataToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_counters", false)) {
    Serial.println("NVS: cannot open pvt_counters");
    return noteStorageWrite(false, "counters");
  }
  bool saved = true;
  saved = (store.putUInt("reliefCount", CountersData.totalReliefCount) == sizeof(CountersData.totalReliefCount)) && saved;
  saved = (store.putDouble("molsEjected", CountersData.totalMolsEjected) == sizeof(CountersData.totalMolsEjected)) && saved;
  saved = (store.putDouble("co2Solution", CountersData.CO2InSolution) == sizeof(CountersData.CO2InSolution)) && saved;
  saved = (store.putDouble("co2MolsPerLiter", CountersData.CO2MolsProducedPerLiter) ==
    sizeof(CountersData.CO2MolsProducedPerLiter)) && saved;
  saved = (store.putFloat("headSpace", CountersData.headSpaceVolume) == sizeof(CountersData.headSpaceVolume)) && saved;
  saved = (store.putFloat("dumpedVolume", CountersData.dumpedVolume) == sizeof(CountersData.dumpedVolume)) && saved;
  saved = (store.putUInt("dumpCount", CountersData.dumpCount) == sizeof(CountersData.dumpCount)) && saved;
  saved = (store.putInt("chillTime", CountersData.totalChillTime) == sizeof(CountersData.totalChillTime)) && saved;
  saved = (store.putInt("heatTime", CountersData.totalHeatTime) == sizeof(CountersData.totalHeatTime)) && saved;
  saved = (store.putUChar("co2Mode", CountersData.co2DissolvedMode) == sizeof(CountersData.co2DissolvedMode)) && saved;
  saved = (store.putUChar("tempState", CountersData.tempState) == sizeof(CountersData.tempState)) && saved;
  saved = (store.putUInt("tempStableAt", CountersData.tempStableSince) == sizeof(CountersData.tempStableSince)) && saved;
  saved = (store.putUChar("pressState", CountersData.pressState) == sizeof(CountersData.pressState)) && saved;
  saved = (store.putUInt("pressStableAt", CountersData.pressStableSince) == sizeof(CountersData.pressStableSince)) && saved;
  saved = writeDailyHeadspaceRecord(CountersData.dailyHs) && saved; // [DAILY-HS] record file, not the NVS
  saved = (store.putFloat("co2RateHeld", CountersData.co2RateHeld) == sizeof(CountersData.co2RateHeld)) && saved;
  saved = (store.putUInt("co2RateAt", CountersData.co2RateHeldAt) == sizeof(CountersData.co2RateHeldAt)) && saved;
  saved = (store.putUInt("co2ArmedAt", CountersData.co2ArmedAt) == sizeof(CountersData.co2ArmedAt)) && saved;
  saved = (store.putDouble("co2Debt", CountersData.co2CorrectionDebt) == sizeof(CountersData.co2CorrectionDebt)) && saved;
  saved = (store.putUInt("co2TrStart", CountersData.co2TransStart) == sizeof(CountersData.co2TransStart)) && saved;
  saved = (store.putUChar("co2TrDir", CountersData.co2TransDir) == sizeof(CountersData.co2TransDir)) && saved;
  saved = (store.putFloat("co2TrHenry", CountersData.co2TransHenryRef) == sizeof(CountersData.co2TransHenryRef)) && saved;
  saved = (store.putFloat("co2TrRate", CountersData.co2TransRate) == sizeof(CountersData.co2TransRate)) && saved;
  saved = (store.putUInt("co2TrRateAt", CountersData.co2TransRateAt) == sizeof(CountersData.co2TransRateAt)) && saved;
  saved = (store.putUInt("co2TrRelief", CountersData.co2TransReliefAt) == sizeof(CountersData.co2TransReliefAt)) && saved;
  // [ADDITIONS]
  saved = (store.putDouble("addDilution", CountersData.additionDilution) == sizeof(CountersData.additionDilution)) && saved;
  saved = (store.putDouble("addExtractGL", CountersData.addedExtractPerLiterG) == sizeof(CountersData.addedExtractPerLiterG)) && saved;
  saved = (store.putDouble("addEthanolGL", CountersData.addedEthanolPerLiterG) == sizeof(CountersData.addedEthanolPerLiterG)) && saved;
  saved = (store.putDouble("addPoolGL", CountersData.addSugarPoolGL) == sizeof(CountersData.addSugarPoolGL)) && saved;
  saved = (store.putDouble("addPoolExcGL", CountersData.addSugarPoolExcessGL) == sizeof(CountersData.addSugarPoolExcessGL)) && saved;
  saved = (store.putDouble("addCO2ExcGL", CountersData.addCO2ExcessGL) == sizeof(CountersData.addCO2ExcessGL)) && saved;
  saved = (store.putDouble("co2AdjL", CountersData.co2AdjustPerLiter) == sizeof(CountersData.co2AdjustPerLiter)) && saved;
  saved = (store.putDouble("ventFlowL", CountersData.ventFlowPerLiter) == sizeof(CountersData.ventFlowPerLiter)) && saved;
  saved = (store.putFloat("flowCand", CountersData.flowLevelCandidate) == sizeof(CountersData.flowLevelCandidate)) && saved;
  saved = (store.putFloat("airRef", CountersData.airPartialRef) == sizeof(CountersData.airPartialRef)) && saved;
  saved = (store.putFloat("vRef", CountersData.beerVolumeRef) == sizeof(CountersData.beerVolumeRef)) && saved;
  store.end();
  if (!saved) Serial.println("NVS: CountersData save incomplete");
  return noteStorageWrite(saved, "counters");
}

// [ADDITIONS] and SG readings: record files /store/additions.bin and /store/sgreadings.bin
// (PovotoFilesystem.h) holding the whole record; until 2026-11 they were the blobs
// pvt_counters/additions and pvt_counters/sgReadings, which could take 71 NVS entries in a
// full batch (not migrated: erased at boot). Both are cleared at a new batch.
static const char ADDITIONS_RECORD[] = "additions.bin";
static const char SG_READINGS_RECORD[] = "sgreadings.bin";

// A record of another size or with an impossible count starts empty.
bool readAdditionsRecordFromNIV() {
  AdditionsRecord = {};
  eraseLegacyNvs("pvt_counters", "additions");
  if (!readDataRecord(ADDITIONS_RECORD, &AdditionsRecord, sizeof(AdditionsRecord)) ||
      AdditionsRecord.count > ADDITIONS_MAX) {
    AdditionsRecord = {};
    return true;
  }
  for (uint8_t i = 0; i < AdditionsRecord.count; ++i)
    AdditionsRecord.entries[i].note[ADDITION_NOTE_SIZE - 1] = '\0';
  return true;
}

bool writeAdditionsRecordToNIV() {
  const bool saved = writeDataRecord(ADDITIONS_RECORD, &AdditionsRecord, sizeof(AdditionsRecord));
  if (!saved) Serial.println("Additions: save to the record file failed");
  return noteStorageWrite(saved, "additions");
}

bool readSGReadingsRecordFromNIV() {
  SGReadingsRecord = {};
  eraseLegacyNvs("pvt_counters", "sgReadings");
  if (!readDataRecord(SG_READINGS_RECORD, &SGReadingsRecord, sizeof(SGReadingsRecord)) ||
      SGReadingsRecord.count > SG_READINGS_MAX)
    SGReadingsRecord = {};
  return true;
}

bool writeSGReadingsRecordToNIV() {
  const bool saved = writeDataRecord(SG_READINGS_RECORD, &SGReadingsRecord, sizeof(SGReadingsRecord));
  if (!saved) Serial.println("SG readings: save to the record file failed");
  return noteStorageWrite(saved, "SG readings");
}

// Volume rebases (docs/volume-rebase.md): record file /store/rebases.bin; another size or an
// impossible count starts empty. Cleared at a new batch.
static const char VOLUME_REBASES_RECORD[] = "rebases.bin";

bool readVolumeRebaseRecordFromNIV() {
  VolumeRebaseRecord = {};
  if (!readDataRecord(VOLUME_REBASES_RECORD, &VolumeRebaseRecord, sizeof(VolumeRebaseRecord)) ||
      VolumeRebaseRecord.count > VOLUME_REBASES_MAX)
    VolumeRebaseRecord = {};
  return true;
}

bool writeVolumeRebaseRecordToNIV() {
  const bool saved = writeDataRecord(VOLUME_REBASES_RECORD, &VolumeRebaseRecord, sizeof(VolumeRebaseRecord));
  if (!saved) Serial.println("Volume rebases: save to the record file failed");
  return noteStorageWrite(saved, "volume rebases");
}

// Only the stability fields, written on state transitions.
bool writeTempStabilityToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_counters", false)) {
    Serial.println("NVS: cannot open pvt_counters");
    return noteStorageWrite(false, "temperature stability");
  }
  bool saved = store.putUChar("tempState", CountersData.tempState) == sizeof(CountersData.tempState);
  saved = (store.putUInt("tempStableAt", CountersData.tempStableSince) == sizeof(CountersData.tempStableSince)) && saved;
  store.end();
  if (!saved) Serial.println("NVS: temperature stability save incomplete");
  return noteStorageWrite(saved, "temperature stability");
}

bool writePressureStabilityToNIV() {
  PovotoStore store;
  if (!store.begin("pvt_counters", false)) {
    Serial.println("NVS: cannot open pvt_counters");
    return noteStorageWrite(false, "pressure stability");
  }
  bool saved = store.putUChar("pressState", CountersData.pressState) == sizeof(CountersData.pressState);
  saved = (store.putUInt("pressStableAt", CountersData.pressStableSince) == sizeof(CountersData.pressStableSince)) && saved;
  store.end();
  if (!saved) Serial.println("NVS: pressure stability save incomplete");
  return noteStorageWrite(saved, "pressure stability");
}

// [DAILY-HS] Only the 24-hour headspace blob: on a new hour, rebase and clear.
bool writeDailyHeadspaceToNIV() {
  return noteStorageWrite(writeDailyHeadspaceRecord(CountersData.dailyHs), "daily headspace");
}

// [DAILY-HS]
void resetDailyHeadspace() {
  CountersData.dailyHs = defaultCountersData.dailyHs;
}

static bool clearPovotoNamespace(const char *name) {
  PovotoStore store;
  if (!store.begin(name, false)) {
    Serial.printf("NVS: cannot open %s for clearing\n", name);
    return false;
  }
  const bool cleared = store.clear();
  store.end();
  if (!cleared) Serial.printf("NVS: failed to clear %s\n", name);
  return cleared;
}

bool resetPovotoDataToFactoryDefaults() {
  // Keep all in-memory data and all active Povoto namespaces in sync.
  FMTData = defaultFMTData;
  FMTData.nvsSchemaVersion = PVT_NVS_SCHEMA_VERSION;
  UserConfigurationData = defaultUserConfigurationData;
  BatchData = defaultBatchData;
  SetPointData = defaultSetPointData;
  CountersData = defaultCountersData;
  AdditionsRecord = {}; // [ADDITIONS] record file, rewritten below
  SGReadingsRecord = {}; // the same
  resetAutoSetpointsToDefaults();

  bool saved = clearPovotoNamespace("pvt_settings");
  saved = clearPovotoNamespace("pvt_user") && saved;
  saved = clearPovotoNamespace("pvt_batch") && saved;
  saved = clearPovotoNamespace("pvt_setpoint") && saved;
  saved = clearPovotoNamespace("pvt_calib") && saved; // Retired namespace.
  saved = clearPovotoNamespace("pvt_counters") && saved;
  eraseLegacyNvs("pvt_autosp", NULL);   // the rules live in a record file, rewritten below
  eraseLegacyNvs("pvt_wifi", NULL);     // legacy; not opened for writing, which would create it again
  saved = clearPovotoNamespace("iotk_wifi") && saved;  // IOTK_WifiConfig
  povotoMailFactoryReset();             // mail recipients: a field of the same /wifi page
  eraseLegacyNvs("pvt_feedback", NULL); // the feedback store too
  saved = invalidateTemperatureLearning() && saved;
  feedbackFactoryReset();
  saved = writeFeedbackToNIV() && saved;

  saved = writeFMTDataToNIV() && saved;
  saved = writeUserConfigurationDataToNIV() && saved;
  saved = writeBatchDataToNIV() && saved;
  saved = writeSetPointDataToNIV() && saved;
  saved = writeCountersDataToNIV() && saved;
  saved = writeAdditionsRecordToNIV() && saved; // record files: emptied here, not by a namespace clear
  saved = writeSGReadingsRecordToNIV() && saved;
  saved = writeAutoSetpointsToNIV() && saved;
  updatePatmFromFMTAltitude();
  requestDerivedStateRestoreFromCounters();
  graphHistoryResetForNewBatch();

  if (saved) Serial.println("NVS: factory defaults restored");
  else Serial.println("NVS: factory reset incomplete");
  return saved;
}

// Keys of the te-final tag (expansion tank) that this firmware no longer uses.
// They are kept in pvt_settings so that a fallback to the tag finds its
// calibration (docs/sem-te-plano.md, section 1): a schema rewrite clears the
// namespace, so they are copied back after it.
static const char *const LEGACY_FLOAT_KEYS[] = {
  "expTimeA", "expTimeB", "targetResidual", "kCO2", "kAir", "flowCO2Air",
  "ventResidualA", "ventResidualB", "ventResidualC", "reliefVolume"};
static constexpr size_t LEGACY_FLOAT_COUNT = sizeof(LEGACY_FLOAT_KEYS) / sizeof(LEGACY_FLOAT_KEYS[0]);
struct LegacySettings {
  bool hasFloat[LEGACY_FLOAT_COUNT];
  float value[LEGACY_FLOAT_COUNT];
  bool hasExpTank;
  uint8_t expTank[8];
};

static void readLegacySettings(LegacySettings &legacy) {
  legacy = {};
  PovotoStore store;
  if (!store.begin("pvt_settings", true)) return;
  for (size_t i = 0; i < LEGACY_FLOAT_COUNT; ++i) {
    legacy.hasFloat[i] = store.isKey(LEGACY_FLOAT_KEYS[i]);
    if (legacy.hasFloat[i]) legacy.value[i] = store.getFloat(LEGACY_FLOAT_KEYS[i], 0.0f);
  }
  legacy.hasExpTank = store.getBytesLength("dallasExpTank") == 8 &&
      store.getBytes("dallasExpTank", legacy.expTank, 8) == 8;
  store.end();
}

static bool writeLegacySettings(const LegacySettings &legacy) {
  PovotoStore store;
  if (!store.begin("pvt_settings", false)) return false;
  bool saved = true;
  for (size_t i = 0; i < LEGACY_FLOAT_COUNT; ++i)
    if (legacy.hasFloat[i])
      saved = (store.putFloat(LEGACY_FLOAT_KEYS[i], legacy.value[i]) == sizeof(float)) && saved;
  if (legacy.hasExpTank) saved = (store.putBytes("dallasExpTank", legacy.expTank, 8) == 8) && saved;
  store.end();
  return saved;
}

// All data must already be loaded in RAM. Peers, Wi-Fi and other namespaces
// are outside this operation. Interrupted rewrites may lose unsaved values.
static void rewriteNVSIfSchemaChanged() {
  if (FMTData.nvsSchemaVersion == PVT_NVS_SCHEMA_VERSION) return;
  Serial.printf("NVS: rewriting schema %lu -> %lu\n",
    (unsigned long)FMTData.nvsSchemaVersion, (unsigned long)PVT_NVS_SCHEMA_VERSION);
  FMTData.nvsSchemaVersion = 0; // Keep retrying until the entire rewrite succeeds.
  LegacySettings legacy;
  readLegacySettings(legacy);
  bool saved = clearPovotoNamespace("pvt_settings");
  saved = writeLegacySettings(legacy) && saved;
  saved = clearPovotoNamespace("pvt_user") && saved;
  saved = clearPovotoNamespace("pvt_batch") && saved;
  saved = clearPovotoNamespace("pvt_setpoint") && saved;
  saved = clearPovotoNamespace("pvt_calib") && saved; // Retired namespace.
  saved = clearPovotoNamespace("pvt_counters") && saved;
  eraseLegacyNvs("pvt_autosp", NULL); // the rules live in a record file, rewritten below
  saved = invalidateTemperatureLearning() && saved;

  saved = writeFMTDataToNIV() && saved;
  saved = writeUserConfigurationDataToNIV() && saved;
  saved = writeBatchDataToNIV() && saved;
  saved = writeSetPointDataToNIV() && saved;
  saved = writeCountersDataToNIV() && saved;
  saved = writeAdditionsRecordToNIV() && saved; // [ADDITIONS]
  saved = writeSGReadingsRecordToNIV() && saved;
  saved = writeAutoSetpointsToNIV() && saved;
  if (saved) {
    FMTData.nvsSchemaVersion = PVT_NVS_SCHEMA_VERSION;
    saved = writeFMTDataToNIV();
  }
  if (!saved) {
    FMTData.nvsSchemaVersion = 0;
    Serial.println("NVS: schema rewrite incomplete; retry on next boot");
  } else {
    Serial.println("NVS: schema rewrite complete");
  }
}

void povotoDataInit() {
  // The namespace of the storage before the pvt_* ones, read by no current code: erased to
  // give its entries back to the NVS (docs/NVS-storage.md).
  eraseLegacyNvs("povoto", NULL);

  if (!readFMTDataFromEEPROM())
    Serial.println("FMT data load failed, using defaults");

  if (!readUserConfigurationDataFromEEPROM())
    Serial.println("User configuration load failed, using defaults");


  if (!readBatchDataFromEEPROM())
    Serial.println("Batch data load failed, using defaults");

  if (!readSetPointDataFromEEPROM())
    Serial.println("Set point data load failed, using defaults");

  if (!readCountersDataFromEEPROM())
    Serial.println("Counters data load failed, using defaults");
  else
    requestDerivedStateRestoreFromCounters();
  if (!readAdditionsRecordFromNIV()) // [ADDITIONS]
    Serial.println("Additions record load failed, using an empty record");
  if (!readSGReadingsRecordFromNIV())
    Serial.println("SG readings record load failed, using an empty record");
  if (!readVolumeRebaseRecordFromNIV())
    Serial.println("Volume rebases record load failed, using an empty record");
  if (!readFeedbackFromNIV())
    Serial.println("Feedback data load failed, using defaults");

  if (!readAutoSetpointsFromEEPROM())
    Serial.println("Auto set point load failed, using defaults");

  rewriteNVSIfSchemaChanged();
  updatePatmFromFMTAltitude();
}

void resetCountersForNewBatch() {
  // Start pressure/temperature of the batch: taken here, so the page and TRANSFEREND both record them.
  // An invalid reading leaves 0 (the value can be fixed on the batch page).
  BatchData.startPressure = isfinite(ControlData.pressure) ? ControlData.pressure : 0.0f;
  BatchData.startTemperature = (isfinite(ControlData.temperature) && ControlData.temperature != NOTaTEMP)
                               ? ControlData.temperature : 0.0f;
  writeBatchDataToNIV();
  invalidateTemperatureLearning();
  graphHistoryResetForNewBatch();
  //zera totalbubblecount 
  CountersData.totalReliefCount = 0;
  CountersData.totalMolsEjected = 0.0;
  CountersData.CO2InSolution = 0.0;
  CountersData.CO2MolsProducedPerLiter = 0.0;
  CountersData.headSpaceVolume = 0.0f;
  CountersData.dumpedVolume = 0.0f;
  CountersData.dumpCount = 0;
  CountersData.totalChillTime = 0;
  CountersData.totalHeatTime = 0;
  CountersData.co2DissolvedMode = 2; // initial
  CountersData.co2ArmedAt = 0;
  resetDailyHeadspaceTracking(); // [DAILY-HS] persisted by writeCountersDataToNIV() below
  CountersData.co2RateHeld = NAN; // the previous batch's rate must not be reported
  CountersData.co2RateHeldAt = 0;
  // [ADDITIONS] The new batch starts without additions.
  CountersData.additionDilution = 1.0;
  CountersData.addedExtractPerLiterG = 0.0;
  CountersData.addedEthanolPerLiterG = 0.0;
  CountersData.addSugarPoolGL = 0.0;
  CountersData.addSugarPoolExcessGL = 0.0;
  CountersData.addCO2ExcessGL = 0.0;
  AdditionsRecord = {};
  writeAdditionsRecordToNIV();
  // SG readings: the new batch starts without adjustment.
  CountersData.co2AdjustPerLiter = 0.0;
  CountersData.ventFlowPerLiter = 0.0;
  CountersData.flowLevelCandidate = NAN;
  SGReadingsRecord = {};
  writeSGReadingsRecordToNIV();
  // Air of the filling and reference volume (docs/vent.md section 4, docs/volume-rebase.md).
  VolumeRebaseRecord = {};
  writeVolumeRebaseRecordToNIV();
  resetAirAndVolumeForNewBatch();

  resetHeadspaceFilterTracking();
  resetCO2MolsProducedPerLiterTracking();
  resetCO2DissolvedStateForNewBatch();

  writeCountersDataToNIV();
  feedbackResetForNewBatch();
  resetAllAutoSetpointTriggers();
}

// The CO2 balance, SG and ABV stay as they are now; only the temperature is
// controlled. Normal reliefs stop (pressure target 0); the safety relief at
// maximumPressure stays. One last Cold row and Brewfather point are sent.
void enterConditioning() {
  cancelActiveTask();
  SetPointData.mode = MODE_CONDITIONING;
  SetPointData.setPointPressure = 0.0f;
  SetPointData.setPointSlowPressure = NOTaTEMP;
  writeSetPointDataToNIV();
  resetChillHeatCycle();
  writeCountersDataToNIV();
  requestConditioningFinalRecord();
}

// Back from Conditioning the batch continues (no counter reset); the CO2
// accounting restarts its references. The pressure target stays 0 until set.
void resumeFermentingFromConditioning() {
  SetPointData.mode = MODE_FERMENTING;
  resumeCO2AccountingAfterConditioning();
}

void maybePersistCountersData() {
  static long int lastSavedTotalTime = -1;
  static uint32_t lastSavedReliefCount = 0;

  if (lastSavedTotalTime < 0) {
    lastSavedTotalTime = CountersData.totalChillTime + CountersData.totalHeatTime;
    lastSavedReliefCount = CountersData.totalReliefCount;
    return;
  }

  long int totalTime = CountersData.totalChillTime + CountersData.totalHeatTime;
  if ((totalTime - lastSavedTotalTime) >= 900 ||
      (CountersData.totalReliefCount - lastSavedReliefCount) >= 5) {
    writeCountersDataToNIV();
    lastSavedTotalTime = totalTime;
    lastSavedReliefCount = CountersData.totalReliefCount;
  }
}

void updateCountersTimes(bool chillOn, bool heatOn) {
  static unsigned long int lastCountersUpdate = 0;
  static unsigned long int chillMsRemainder = 0;
  static unsigned long int heatMsRemainder = 0;

  if (lastCountersUpdate == 0) {
    lastCountersUpdate = millis();
    return;
  }

  unsigned long int now = millis();
  unsigned long int delta = now - lastCountersUpdate;
  lastCountersUpdate = now;

  if (chillOn) {
    chillMsRemainder += delta;
    if (chillMsRemainder >= 1000) {
      CountersData.totalChillTime += (long int)(chillMsRemainder / 1000);
      chillMsRemainder = chillMsRemainder % 1000;
    }
  }

  if (heatOn) {
    heatMsRemainder += delta;
    if (heatMsRemainder >= 1000) {
      CountersData.totalHeatTime += (long int)(heatMsRemainder / 1000);
      heatMsRemainder = heatMsRemainder % 1000;
    }
  }
}
