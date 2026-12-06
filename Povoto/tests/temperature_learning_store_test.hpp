#include "../include/TemperatureLearningStore.h"
#include <assert.h>
#include <stdio.h>
#include <limits>

using namespace AdaptiveTemperature;
using namespace TemperatureLearning;

struct MemoryStorage {
  Snapshot saved;
  bool present = false, failWrite = false, failClear = false, failRead = false;
  unsigned reads = 0, writes = 0, clears = 0;
  bool read(Snapshot &out, bool &exists) {
    ++reads; exists = present; out = saved; return present && !failRead;
  }
  bool write(const Snapshot &value) {
    ++writes;
    if (failWrite) return false;
    saved = value; present = true; return true;
  }
  bool clear() {
    ++clears;
    if (failClear) return false;
    present = false; return true;
  }
};

struct Rig {
  Keeper keeper;
  MemoryStorage storage;
  Controller c;
  Input in;
  bool slow = false;
  Rig() {
    in.allowed = in.sensorValid = true; in.temperature = 12.5f;
    in.target = 13; in.context.mode = 2; in.context.batch = 42;
    in.context.vesselVolume = 200;
    in.context.sensor[0] = 0x28; in.context.cooling[0] = 15;
    in.epoch = 1700000000;
    storage.present = true; storage.saved.context = in.context;
    auto &v = storage.saved.learned;
    v.drop = .22f; v.rise = .08f; v.center = .03f; v.recoveryMs = 600000;
    v.dropSamples = 4; v.riseSamples = 3; v.risePositive = 2; v.regulated = 1;
    storage.saved.savedAt = in.epoch - 60; storage.saved.seal();
    assert(storage.saved.valid());
  }
  void tick(uint32_t step = 1000) {
    in.now += step;
    if (in.epoch) in.epoch += step / 1000;
    c.observe(in.now, in.temperature, in.target, in.allowed, in.allowed,
              in.state, in.timedPause, in.suspended, in.sensorValid, slow, in.rampStep);
    keeper.update(storage, c, in);
  }
  // A target change by the ramp (step) or a direct one.
  void retarget(float target, bool step) {
    in.target = target; in.rampStep = step; tick(); in.rampStep = false;
  }
  void hold(unsigned seconds) { for (unsigned i = 0; i < seconds; ++i) tick(); }
};

int main() {
  {
    Rig r; r.hold(10); assert(!r.c.active());
    r.tick(); assert(r.c.active() && !r.c.learning());
    assert(r.c.drop() == .22f && r.c.rise() == .08f && r.c.center() == .03f);
    assert(r.c.dropSamples() == 4 && r.c.riseSamples() == 3);
    assert(r.c.offThreshold(12.7f, 13.3f) >= 12.7f);
    assert(r.c.onThreshold(13.3f, 12.7f) < 13.3f);
    assert(!r.c.trendKnown() && r.c.allowHeat(r.in.now, 12.5f, 13));
    assert(r.storage.reads == 1 && !strcmp(r.keeper.status(), "restored"));
    r.in.temperature = 12.6f; r.hold(120);
    assert(r.c.dropSamples() == 4 && r.c.center() == .03f); // No inherited valley/cycle.
  }
  {
    Rig r; r.storage.saved.learned.regulated = 0;
    r.storage.saved.learned.rise = r.storage.saved.learned.center = 0;
    r.storage.saved.learned.riseSamples = r.storage.saved.learned.risePositive = 0;
    r.storage.saved.seal(); r.in.temperature = 14;
    r.hold(11);
    assert(r.c.active() && r.c.learning() && r.c.dropSamples() == 4);
    assert(r.c.riseSamples() == 0 && r.c.center() == 0);
  }
  {
    Rig r; const Snapshot original = r.storage.saved;
    r.in.epoch = 0; r.hold(7200);
    assert(r.c.dropSamples() == 0 && r.c.riseSamples() == 0 && r.c.center() == 0);
    assert(!strcmp(r.keeper.status(), "pending restore"));
    assert(r.storage.reads == 1 && r.storage.writes == 0 && r.storage.clears == 0);
    assert(!memcmp(&original, &r.storage.saved, sizeof(original)));
    r.in.epoch = 1700007200; r.tick();
    assert(r.c.dropSamples() == 4 && r.c.riseSamples() == 3 && r.c.center() == .03f);
    assert(!strcmp(r.keeper.status(), "restored"));
  }
  {
    Rig r; r.storage.saved.savedAt -= 86400; r.storage.saved.seal();
    const Snapshot original = r.storage.saved;
    r.in.epoch = 0; r.hold(120);
    assert(!memcmp(&original, &r.storage.saved, sizeof(original)) && r.storage.clears == 0);
    r.in.epoch = 1700000120; r.tick();
    assert(!r.storage.present && r.c.dropSamples() == 0); // Age rejection waits for NTP.
  }
  {
    Rig r; const Snapshot original = r.storage.saved;
    r.in.epoch = 0; r.hold(120);
    auto fresh = original.learned; fresh.drop = .3f; fresh.dropSamples = 5;
    assert(r.c.restore(fresh, r.in.now, r.in.temperature, r.in.target, Idle));
    r.hold(3600);
    assert(r.c.dropSamples() == 5 && r.storage.writes == 0 && r.storage.clears == 0);
    assert(!memcmp(&original, &r.storage.saved, sizeof(original)));
    r.in.epoch = 1700003720; r.tick();
    assert(r.c.dropSamples() == 5 && r.c.drop() == .3f);
    assert(r.storage.writes == 1 && r.storage.saved.learned.dropSamples == 5);
  }
  {
    Rig r; r.storage.saved.savedAt = 0; r.storage.saved.seal();
    r.in.epoch = 0; r.hold(120);
    assert(r.c.dropSamples() == 0 && r.storage.writes == 0);
    r.in.epoch = 1700000120; r.tick();
    assert(r.c.dropSamples() == 1 && r.c.center() == 0); // Undated saved records remain a separate case.
  }
  {
    Rig r; r.in.epoch = 0; r.hold(120); ++r.in.context.batch; r.tick();
    assert(!r.storage.present); // Context invalidation must not wait for NTP.
  }
  {
    // A direct target change while the checkpoint waits for NTP reduces it as
    // the controller reduces its own estimates.
    Rig r; r.in.epoch = 0; r.hold(120); r.retarget(12.8f, false);
    assert(r.storage.present && !strcmp(r.keeper.status(), "pending restore"));
    r.in.epoch = 1700000200; r.tick();
    assert(r.c.dropSamples() == 1 && r.c.drop() == .22f && r.c.center() == 0);
    assert(r.c.riseSamples() == 0 && r.c.learning());
    assert(r.storage.writes == 1 && r.storage.saved.learned.dropSamples == 1);
  }
  {
    // Ramp steps (target and slow target in NVS) keep it whole.
    Rig r; r.slow = true; r.in.epoch = 0; r.hold(120);
    r.retarget(12.9f, true); r.hold(30); r.retarget(12.8f, true);
    r.in.epoch = 1700000200; r.tick();
    assert(r.c.dropSamples() == 4 && r.c.center() == .03f && r.c.riseSamples() == 3);
    assert(!strcmp(r.keeper.status(), "restored"));
  }
  {
    // After the restore: a ramp step changes nothing stored; a direct change
    // rewrites the reduced estimates.
    Rig r; r.hold(11); assert(r.c.dropSamples() == 4);
    r.slow = true; r.retarget(12.9f, true); r.hold(30);
    assert(r.storage.present && r.storage.writes == 0 && r.storage.clears == 0);
    assert(r.c.dropSamples() == 4 && r.c.center() == .03f);
    r.slow = false; r.retarget(12.5f, false);
    assert(r.storage.present && r.storage.writes == 1 && r.storage.clears == 0);
    assert(r.storage.saved.learned.dropSamples == 1 && r.storage.saved.learned.center == 0);
    assert(r.storage.saved.valid());
  }
  {
    Rig r; r.in.epoch = 0; r.hold(120); r.in.sensorValid = false; r.tick();
    assert(r.storage.present); // A short fault keeps the pending checkpoint.
    r.hold(60); assert(!r.storage.present); // A long one does not wait for NTP either.
  }
  {
    Rig r; r.storage.saved.savedAt = 0; r.storage.saved.seal(); r.hold(11);
    assert(r.c.dropSamples() == 1 && r.c.center() == 0);
  }
  {
    Rig r; r.storage.saved.savedAt -= 86400; r.storage.saved.seal(); r.hold(11);
    assert(!r.storage.present && r.c.dropSamples() == 0);
    assert(r.storage.clears == 1);
  }
  {
    Rig r; r.storage.saved.savedAt += 3600; r.storage.saved.seal(); r.hold(11);
    assert(!r.storage.present && r.c.dropSamples() == 0); // Clock moved backwards.
  }
  {
    Rig r; r.storage.saved.learned.drop = .3f; // Corruption without resealing.
    r.hold(11); assert(r.c.dropSamples() == 0 && !r.storage.present);
  }
  {
    Rig r; r.storage.saved.version = 1; r.storage.saved.seal(); r.hold(11);
    assert(r.c.dropSamples() == 0 && !r.storage.present);
  }
  {
    Rig r; r.storage.saved.learned.drop = std::numeric_limits<float>::quiet_NaN();
    r.storage.saved.seal(); r.hold(11);
    assert(r.c.dropSamples() == 0 && !r.storage.present);
  }
  for (unsigned field = 1; field < 7; ++field) {
    Rig r; r.hold(11); assert(r.c.dropSamples() == 4);
    if (field == 1) ++r.in.context.batch;
    if (field == 2) ++r.in.context.sensor[0];
    if (field == 3) r.in.context.cooling[0] = 20;
    if (field == 4) r.in.context.heaterEnabled = 1;
    if (field == 5) r.in.context.vesselVolume = 150;
    if (field == 6) ++r.in.context.mode;
    r.tick(); assert(!r.storage.present && r.c.dropSamples() == 0);
  }
  {
    Rig r; r.in.temperature = 12.8f; r.in.target = 8; r.tick();
    r.in.target = 13; r.hold(11);
    // No full resurrection on return to the target: the change reduced it.
    assert(r.c.dropSamples() == 1 && r.c.center() == 0 && r.c.riseSamples() == 0);
  }
  {
    Rig r; r.in.sensorValid = false; r.hold(5);
    assert(r.storage.present); // Dallas conversion grace at boot.
    r.in.sensorValid = true; r.hold(11); assert(r.c.dropSamples() == 4);
    r.in.sensorValid = false; r.hold(30); // Short fault: kept, legacy limits meanwhile.
    assert(r.storage.present && r.c.dropSamples() == 4 && !r.c.active());
    r.in.sensorValid = true; r.tick(); assert(r.c.active() && r.c.dropSamples() == 4);
    r.in.sensorValid = false; r.hold(61);
    assert(!r.storage.present && r.c.dropSamples() == 0);
    assert(r.c.events().lastReset == Reset::SensorFault);
    r.in.sensorValid = true; r.hold(11); assert(r.c.dropSamples() == 0);
    assert(r.storage.reads == 1);
  }
  {
    Rig r; r.in.sensorValid = false; r.hold(122);
    assert(!r.storage.present); // Missing sensor cannot preserve a boot candidate forever.
  }
  {
    Rig r; r.hold(11); r.tick(6000);
    assert(r.storage.present && r.c.dropSamples() == 4); // Long loop gap keeps the estimates.
    assert(r.c.events().lastBreak == Break::Gap);
  }
  {
    Rig r; r.hold(11); r.in.temperature = 15; r.tick();
    assert(r.storage.present && r.c.dropSamples() == 4); // So does a sudden jump.
    assert(r.c.events().lastBreak == Break::Jump);
  }
  {
    Rig r; r.in.allowed = false; r.tick(); r.in.allowed = true; r.hold(11);
    assert(!r.storage.present && r.c.dropSamples() == 0); // Off/disabled bypass.
  }
  {
    Rig r; r.hold(11);
    r.in.suspended = true; r.in.temperature = 18; r.hold(600); // Override or debug.
    assert(r.storage.present && r.storage.writes == 0 && r.storage.clears == 0);
    assert(r.c.dropSamples() == 4 && !r.c.active());
    r.in.suspended = false; r.in.temperature = 12.5f; r.hold(2);
    assert(r.c.active() && r.c.dropSamples() == 4 && r.c.events().resets == 0);
  }
  {
    Rig r; r.in.suspended = true; r.hold(30);
    assert(!strcmp(r.keeper.status(), "pending restore") && r.c.dropSamples() == 0);
    r.in.suspended = false; r.hold(1); // Restored only after the suspension.
    assert(r.c.active() && r.c.dropSamples() == 4);
  }
  {
    Rig r; assert(r.keeper.invalidate(r.storage, 0)); r.hold(11);
    assert(r.storage.reads == 0 && !r.storage.present && r.c.dropSamples() == 0);
  }
  {
    Rig r; r.hold(11); assert(r.keeper.invalidate(r.storage, r.in.now));
    r.tick(); assert(r.c.dropSamples() == 0 && !r.storage.present); // Explicit reset clears RAM too.
  }
  {
    Rig r; r.storage.failClear = true; r.in.allowed = false; r.hold(4);
    assert(r.storage.clears == 1 && r.storage.present);
    r.storage.failClear = false; r.hold(3);
    assert(r.storage.clears == 2 && !r.storage.present);
  }
  {
    Rig r; r.storage.present = false; r.storage.failWrite = true;
    const auto learned = r.storage.saved.learned;
    assert(r.c.restore(learned, 0, 12.5f, 13, Idle));
    r.tick(); assert(r.storage.writes == 1 && !r.storage.present);
    r.hold(59); assert(r.storage.writes == 1);
    r.storage.failWrite = false; r.tick();
    assert(r.storage.writes == 2 && r.storage.present && r.storage.saved.valid());
    r.hold(60); assert(r.storage.writes == 2); // No write on every reading.
    r.hold(3540); assert(r.storage.writes == 3); // Hourly freshness checkpoint.
  }
  {
    Rig r; r.storage.failRead = true; r.hold(11);
    assert(r.storage.reads == 1 && !r.storage.present && r.c.dropSamples() == 0);
  }
  {
    Rig r; r.in.now = UINT32_MAX - 5000; r.hold(11);
    assert(r.c.dropSamples() == 4); // Startup timers survive millis rollover.
  }
  {
    Rig r; r.in.temperature = 13; r.in.timedPause = true; r.hold(11);
    assert(r.c.riseSamples() == 3);
    r.in.timedPause = false; r.in.state = Cooling; r.tick();
    r.in.temperature = 12.9f; r.hold(120);
    assert(r.c.riseSamples() == 3); // Recovery in a live pause must not turn its restart into a fresh demand.
  }
  {
    Rig r; r.storage.present = false;
    auto learned = r.storage.saved.learned;
    assert(r.c.restore(learned, 0, 12.5f, 13, Idle)); r.tick();
    assert(r.storage.writes == 1 && r.storage.saved.learned.dropSamples == 4);
    learned.drop = .3f; ++learned.dropSamples;
    assert(r.c.restore(learned, r.in.now, 12.5f, 13, Idle)); r.hold(59);
    assert(r.storage.writes == 1 && r.storage.saved.learned.dropSamples == 4);
    r.tick(); assert(r.storage.writes == 2 && r.storage.saved.learned.dropSamples == 5);
    assert(r.storage.saved.valid()); // One complete replacement, never a mixed generation.
  }
  {
    Rig r; Controller restored;
    assert(restored.restore(r.storage.saved.learned, 1000, 12.5f, 13, Cooling));
    restored.observe(2000, 12.5f, 13, true, true, Idle, false);
    for (uint32_t t = 3000; t <= 123000; t += 1000)
      restored.observe(t, t < 63000 ? 12.3f : 12.5f, 13, true, true, Idle, false);
    assert(restored.dropSamples() == 4 && restored.riseSamples() == 3);
    assert(restored.center() == .03f); // Neither an old pulse nor a partial mean survives.
  }
  puts("Temperature learning storage: restore, validation, invalidation, retries and rollover passed.");
}
