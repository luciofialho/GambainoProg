#pragma once

#include "AdaptiveTemperature.h"
#include <stddef.h>
#include <string.h>

// Pure persistence policy, shared by the firmware and the host tests.
namespace TemperatureLearning {
// Beer volumes (initial, dumped) are not part of it: a yeast dump or a
// corrected initial volume does not change the response enough to relearn.
// Nor is the target: the estimates are deltas from it. A ramp step keeps them
// and a direct change reduces them in the controller (retargeted).
struct Context {
  float vesselVolume = 0;
  uint32_t batch = 0, mode = 0;
  uint8_t sensor[8] = {};
  float cooling[6] = {}, heaterOn = 0, heaterOff = 0;
  uint32_t heaterEnabled = 0;
};
static_assert(sizeof(Context) == 56, "Temperature context layout changed");
inline uint32_t hashBytes(const void *data, size_t size, uint32_t hash = 2166136261UL) {
  const auto bytes = static_cast<const uint8_t *>(data);
  for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 16777619UL;
  return hash;
}
struct Snapshot {
  uint32_t version = 3, savedAt = 0;   // 3: context without the target
  Context context;
  AdaptiveTemperature::Learned learned;
  uint32_t checksum = 0;
  void seal() { checksum = hashBytes(this, offsetof(Snapshot, checksum)); }
  bool valid() const {
    return version == 3 && checksum == hashBytes(this, offsetof(Snapshot, checksum)) &&
        AdaptiveTemperature::validLearning(learned) &&
        AdaptiveTemperature::hasLearning(learned);
  }
};
static_assert(sizeof(Snapshot) == 92, "Temperature snapshot layout changed");
struct Input {
  Context context;
  uint32_t now = 0, epoch = 0;
  float temperature = 0, target = 0;
  AdaptiveTemperature::State state = AdaptiveTemperature::Idle;
  // suspended: overrides or debug; the checkpoint is neither used nor changed.
  // rampStep: this call's target change came from the slow-target ramp.
  bool allowed = false, suspended = false, sensorValid = false, timedPause = false;
  bool rampStep = false;
};

class Keeper {
 public:
  // Storage supplies read(snapshot, present), write(snapshot) and clear().
  // A read error cannot authorize restoring anything.
  template<class Storage> void update(Storage &storage, AdaptiveTemperature::Controller &c,
                                     const Input &in) {
    if (!loaded_) {
      bool present = false;
      pending_ = storage.read(saved_, present) && saved_.valid();
      disk_ = present; erase_ = present && !pending_; loaded_ = true; bootSince_ = in.now;
    }
    using AdaptiveTemperature::Reset;
    // A direct target change before the boot checkpoint is restored reduces it
    // as the controller reduces its own estimates.
    if (targetSeen_ && in.target != target_ && !in.rampStep) retargeted_ = true;
    target_ = in.target; targetSeen_ = true;
    if (resetRequested_) { c.reset(Reset::Explicit, true); resetRequested_ = false; }
    if (!contextKnown_) { context_ = in.context; contextKnown_ = true; }
    else if (memcmp(&context_, &in.context, sizeof(Context)) != 0) {
      c.reset(Reset::Context, true); context_ = in.context; discard();
    }
    if (!in.allowed) { c.reset(Reset::NotAllowed, true); discard(); }
    if (pending_ && memcmp(&saved_.context, &in.context, sizeof(Context))) {
      c.reset(Reset::Context, true); discard();
    }
    if (!in.sensorValid) {
      stable_ = false;
      if (!faulty_) { faulty_ = true; faultSince_ = in.now; }
      // Dallas initial conversion time at boot; afterwards the legacy hold
      // time. A short fault keeps both the estimates and a pending restore.
      if (seenSensor_ ? in.now - faultSince_ >= AdaptiveTemperature::SensorToleranceMs
                      : in.now - bootSince_ >= 120000) {
        c.reset(Reset::SensorFault, true); discard();
      }
      eraseIfNeeded(storage, in.now);
      return;
    }
    faulty_ = false;
    seenSensor_ = true;
    if (!stable_ || in.now - lastSensorAt_ > 5000 || fabsf(in.temperature - lastTemperature_) > 0.5f) {
      stableSince_ = in.now; stable_ = true;
    }
    lastSensorAt_ = in.now; lastTemperature_ = in.temperature;
    if (!in.allowed || in.suspended) { eraseIfNeeded(storage, in.now); return; }

    if (pending_) {
      // Missing startup NTP says nothing about age. Keep the complete disk
      // checkpoint untouched, including while new observations collect in RAM.
      if (!clockKnown(in.epoch)) return;
      // Prefer new measurements if the startup has already produced learning.
      if (AdaptiveTemperature::hasLearning(c.learned())) pending_ = false;
      else {
        if (in.now - stableSince_ < 10000) return;
        const bool dated = clockKnown(in.epoch) && clockKnown(saved_.savedAt);
        const bool recent = !dated || (in.epoch >= saved_.savedAt && in.epoch - saved_.savedAt <= 86400);
        pending_ = false;
        const auto learned = retargeted_ ? AdaptiveTemperature::retargeted(saved_.learned)
                                         : saved_.learned;
        if (!recent || !c.restore(learned, in.now, in.temperature, in.target,
                                  in.state, !dated, in.timedPause)) discard();
        else { restored_ = true; reduced_ = !dated; }
      }
    }
    if (!eraseIfNeeded(storage, in.now)) return;
    const auto learned = c.learned();
    if (!AdaptiveTemperature::hasLearning(learned)) {
      // An observe() reset (sensor jump/gap etc.) must invalidate the disk too.
      if (disk_) { discard(); eraseIfNeeded(storage, in.now); }
      return;
    }
    if (!AdaptiveTemperature::validLearning(learned)) return;
    const bool changed = !disk_ || memcmp(&saved_.learned, &learned, sizeof(learned)) != 0;
    const bool clockArrived = clockKnown(in.epoch) && !clockKnown(saved_.savedAt);
    const bool refresh = disk_ && in.now - lastSaveAt_ >= 3600000;
    if ((!changed && !clockArrived && !refresh) ||
        (saveAttempted_ && in.now - lastSaveAttempt_ < 60000)) return;
    Snapshot next;
    next.context = in.context; next.learned = learned;
    next.savedAt = clockKnown(in.epoch) ? in.epoch : 0; next.seal();
    saveAttempted_ = true; lastSaveAttempt_ = in.now;
    if (storage.write(next)) { saved_ = next; disk_ = true; lastSaveAt_ = in.now; }
  }

  template<class Storage> bool invalidate(Storage &storage, uint32_t now) {
    // Explicit resets also cancel a not-yet-read boot snapshot.
    loaded_ = true; resetRequested_ = true; discard(); erase_ = true;
    return eraseIfNeeded(storage, now);
  }
  const char *status() const {
    return erase_ ? "invalidating" : pending_ ? "pending restore" :
        restored_ ? (reduced_ ? "restored (drop only)" : "restored") : disk_ ? "saved" : "empty";
  }

 private:
  static bool clockKnown(uint32_t epoch) { return epoch >= 1500000000UL; }
  void discard() { pending_ = restored_ = false; erase_ = erase_ || disk_; }
  template<class Storage> bool eraseIfNeeded(Storage &storage, uint32_t now) {
    if (!erase_) return true;
    if (eraseAttempted_ && now - lastEraseAttempt_ < 5000) return false;
    eraseAttempted_ = true; lastEraseAttempt_ = now;
    if (!storage.clear()) return false;
    disk_ = erase_ = false;
    eraseAttempted_ = false;
    return true;
  }
  Snapshot saved_;
  Context context_;
  bool loaded_ = false, contextKnown_ = false, pending_ = false, disk_ = false, erase_ = false;
  bool resetRequested_ = false, targetSeen_ = false, retargeted_ = false;
  float target_ = 0;
  bool restored_ = false, reduced_ = false;
  bool seenSensor_ = false, stable_ = false, saveAttempted_ = false, eraseAttempted_ = false;
  bool faulty_ = false;
  uint32_t faultSince_ = 0;
  uint32_t bootSince_ = 0, stableSince_ = 0, lastSensorAt_ = 0, lastSaveAt_ = 0;
  uint32_t lastSaveAttempt_ = 0, lastEraseAttempt_ = 0;
  float lastTemperature_ = 0;
};
}  // namespace TemperatureLearning
