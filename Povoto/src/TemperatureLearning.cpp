#include <Arduino.h>
#include <Preferences.h>
#include "PovotoData.h"
#include "TemperatureLearning.h"
#include "TemperatureLearningStore.h"

unsigned long int NTPEpoch(); // Do not include IOTK_NTP in files scanned first by LDF.

namespace {
struct Storage {
  bool read(TemperatureLearning::Snapshot &snapshot, bool &present) {
    Preferences nvs;
    if (!nvs.begin("pvt_temp", true)) { present = true; return false; }
    present = nvs.isKey("learn");
    const bool ok = present && nvs.getBytesLength("learn") == sizeof(snapshot) &&
        nvs.getBytes("learn", &snapshot, sizeof(snapshot)) == sizeof(snapshot);
    nvs.end();
    return ok;
  }
  bool write(const TemperatureLearning::Snapshot &snapshot) {
    Preferences nvs;
    if (!nvs.begin("pvt_temp", false)) return noteStorageWrite(false, "temperature learning");
    const bool ok = nvs.putBytes("learn", &snapshot, sizeof(snapshot)) == sizeof(snapshot);
    nvs.end();
    if (!ok) Serial.println("Temperature learning: NVS save failed");
    return noteStorageWrite(ok, "temperature learning");
  }
  bool clear() {
    Preferences nvs;
    if (!nvs.begin("pvt_temp", false)) return false;
    const bool ok = !nvs.isKey("learn") || nvs.remove("learn");
    nvs.end();
    if (!ok) Serial.println("Temperature learning: NVS clear failed");
    return ok;
  }
} storage;
TemperatureLearning::Keeper keeper;
}

void updateTemperatureLearning(AdaptiveTemperature::Controller &controller,
    bool allowed, bool suspended, bool sensorValid, AdaptiveTemperature::State state,
    bool timedPause, bool rampStep) {
  TemperatureLearning::Input in;
  in.now = millis(); in.epoch = NTPEpoch();
  in.temperature = ControlData.temperature; in.state = state;
  in.allowed = allowed; in.suspended = suspended; in.sensorValid = sensorValid;
  in.timedPause = timedPause; in.rampStep = rampStep;
  in.target = SetPointData.setPointTemp;
  auto &context = in.context;
  context.mode = SetPointData.mode;
  context.vesselVolume = FMTData.FMTVolume;
  context.batch = TemperatureLearning::hashBytes(&BatchData.batchNumber, sizeof(BatchData.batchNumber));
  context.batch = TemperatureLearning::hashBytes(BatchData.batchDate, sizeof(BatchData.batchDate), context.batch);
  context.batch = TemperatureLearning::hashBytes(BatchData.batchName, sizeof(BatchData.batchName), context.batch);
  memcpy(context.sensor, FMTData.dallasAddress[DALLAS_ROLE_FERMENTER], sizeof(context.sensor));
  for (unsigned i = 0; i < 3; ++i) {
    context.cooling[2 * i] = FMTData.coolingCycle[i].onMinutes;
    context.cooling[2 * i + 1] = FMTData.coolingCycle[i].offMinutes;
  }
  context.heaterOn = FMTData.heater.onMinutes; context.heaterOff = FMTData.heater.offMinutes;
  context.heaterEnabled = FMTData.heater.enabled;
  keeper.update(storage, controller, in);
}

bool invalidateTemperatureLearning() { return keeper.invalidate(storage, millis()); }
const char *temperatureLearningStorageStatus() { return keeper.status(); }
