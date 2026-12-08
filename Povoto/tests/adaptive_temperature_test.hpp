#include "../include/AdaptiveTemperature.h"
#include <assert.h>
#include <stdio.h>
#include <initializer_list>

using namespace AdaptiveTemperature;

struct Rig {
  Controller c;
  uint32_t now = 1000;
  float temperature = 13, target = 13;
  State state = Idle;
  bool enabled = true, eligible = true, timed = false, suspended = false, sensor = true;
  bool slow = false, step = false;   // slow target active; target moved by the ramp
  float ambient = NAN;
  void tick(float t) {
    now += 1000; temperature = t;
    c.observe(now, t, target, enabled, eligible, state, timed, suspended, sensor, slow, step, ambient);
  }
  void rampStep(float to) { target = to; step = true; tick(temperature); step = false; }
  void hold(unsigned seconds, float t) { for (unsigned i = 0; i < seconds; ++i) tick(t); }
  void ramp(unsigned seconds, float to) {
    const float from = temperature;
    for (unsigned i = 1; i <= seconds; ++i) tick(from + (to - from) * i / seconds);
  }
  void cycle() {
    hold(30, 13); ramp(300, 13.25f);
    state = Cooling; tick(13.25f); ramp(600, 12.8f);
    state = Idle; tick(12.8f); c.coolingStopped(now, false);
    ramp(480, 12.45f); hold(120, 12.45f); ramp(120, 12.6f); hold(30, 12.6f);
    assert(c.dropSamples() > 0);
    ramp(1800, 13.25f); state = Cooling; tick(13.25f);
  }
};

// FMT1 29-30/11: about 5 min of pure dead time between relay and DS18B20 plus a
// 1.5 min lag (4-7 min in total), the chiller cools 0.12 C/min at full effect;
// heat is the fermentation (+) or ambient (-) rate in C/min.
struct Field {
  Controller c;
  float temperature = 18.25f, heat = .02f, target = 18;
  float effect = 0;
  uint8_t line[300] = {};
  unsigned head = 0;
  uint32_t now = 1000, seed = 12345, offAt = 0, minAt = 0, learnedAt = 0, risenAt = 0;
  float minimum = 99;
  int spikeAt = -1; // seconds after the cut: +2 steps for 30 s
  State state = Idle;
  bool timed = false;
  float rnd() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / float(1 << 24); }
  // Quantized 0.0625 C with dither: one-step flicker near every boundary
  // (0.08 C peak to peak), two steps from about 0.14.
  float dither = .08f;
  float sense() {
    return Controller::Quantum * floorf((temperature + (rnd() - .5f) * dither) / Controller::Quantum + .5f);
  }
  // The firmware's composition (TermperatureControl.cpp, FMTCHILL).
  bool cut() const { return c.cutReached(now, last, target - .3f, target + .3f); }
  float on() const { return c.onThreshold(target + .3f, target - .3f); }
  float off() const { return c.offThreshold(target - .3f, target + .3f); }
  void tick() {
    now += 1000;
    const bool delayed = line[head]; line[head] = state == Cooling; head = (head + 1) % 300;
    effect += (float(delayed) - effect) / 90;
    temperature += (heat - .12f * effect) / 60;
    float t = sense();
    if (offAt && spikeAt >= 0 && now - offAt >= uint32_t(spikeAt) * 1000 &&
        now - offAt < uint32_t(spikeAt + 30) * 1000) t += 2 * Controller::Quantum;
    const uint16_t samples = c.dropSamples();
    c.observe(now, t, target, true, true, state, timed);
    if (c.dropSamples() != samples) learnedAt = now;
    if (offAt && !learnedAt && temperature < minimum) { minimum = temperature; minAt = now; }
    // The true temperature two steps above its minimum: no detector can do better.
    if (offAt && !risenAt && temperature >= minimum + 2 * Controller::Quantum) risenAt = now;
    last = t;
  }
  float last = 0;
  // Starts at the legacy (or adaptive) start; stops at the ChillOff, or after
  // onSeconds when given. Then idles for idleSeconds.
  void pulse(unsigned idleSeconds, unsigned onSeconds = 0) {
    while (last < on()) tick();
    state = Cooling; const uint32_t start = now;
    do tick(); while (onSeconds ? now - start < onSeconds * 1000u : !cut());
    state = Idle; offAt = now; learnedAt = risenAt = 0; minimum = 99; tick();
    c.coolingStopped(now, false);
    for (unsigned i = 0; i < idleSeconds; ++i) tick();
  }
  float minutes(uint32_t at) const { return float(at - offAt) / Controller::Minute; }
};

int main() {
  {
    // 04:16-like: on at 18.3, off at the ChillOff (17.7), about 0.65 C more
    // after the cut. The old 0.6 limit discarded this sample.
    Field f; f.pulse(35 * 60);
    assert(f.c.dropSamples() == 1 && f.c.drop() > .6f && f.c.drop() <= MaxDrop);
    assert(f.learnedAt && f.learnedAt > f.minAt && f.minutes(f.learnedAt) < 30);
    // With the field estimate (0.2 from two samples) the new cycle moves it by
    // more than the old 0.1 step.
    Learned v; v.drop = .2f; v.dropSamples = 2; v.regulated = 1;
    Field g; assert(g.c.restore(v, g.now, 18.25f, 18, Idle));
    g.pulse(35 * 60);
    assert(g.c.dropSamples() == 3 && g.c.drop() > .3f);
  }
  for (float heat : {-.02f, -.01f, -.005f, .02f}) {
    // Two-step flicker for 30 s, anywhere in the fall, never confirms a valley:
    // with a sustained ambient fall nothing is learned, and with fermentation
    // heat the valley is confirmed only after the true minimum.
    for (int spike = 60; spike <= 1500; spike += 60) {
      Field f; f.heat = heat; f.spikeAt = spike;
      if (heat < 0) f.temperature = 18.31f;
      f.pulse(35 * 60);
      if (heat < 0) assert(f.c.dropSamples() == 0);
      else assert(f.c.dropSamples() == 1 && f.learnedAt > f.minAt);
    }
  }
  for (float heat : {.02f, .05f}) {
    // A real rise right after the valley confirms in a few minutes (two steps
    // at 0.02 C/min take about 6 min by themselves): within 3 min of the true
    // temperature being two steps up. No fixed delay after the cut.
    Field f; f.heat = heat; f.pulse(35 * 60);
    assert(f.c.dropSamples() == 1 && f.risenAt && f.learnedAt > f.minAt);
    assert(f.minutes(f.learnedAt) - f.minutes(f.risenAt) < 3);
  }
  {
    // A sustained ambient fall for 30 min: timeout, nothing learned, and the
    // ended coast teaches nothing later either.
    Field f; f.heat = -.02f; f.temperature = 18.31f; f.pulse(45 * 60);
    assert(f.c.dropSamples() == 0 && f.c.drop() == 0);
    f.heat = .1f; for (unsigned i = 0; i < 600; ++i) f.tick();
    assert(f.c.dropSamples() == 0);
  }
  {
    // Convergence: 13-minute pulses, about 0.6-0.7 C after each cut.
    Field f; float first = 0;
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
      f.pulse(30 * 60, 13 * 60);
      assert(f.c.dropSamples() == cycle + 1);
      if (!cycle) first = f.c.drop();
      while (f.last < f.target) f.tick();
    }
    assert(first > .55f && fabsf(f.c.drop() - first) < .1f);
    // The ChillOff stops at the ceiling: two steps under the start.
    assert(fabsf(f.off() - (f.on() - 2 * Controller::Quantum)) < 1e-4f && f.off() > f.target - .3f);
  }
  {
    // The adaptive cut reads the 15 s median; the legacy cut, the reading.
    Learned v; v.drop = .6f; v.dropSamples = 4; v.regulated = 1;
    Field f; assert(f.c.restore(v, f.now, 18.25f, 18, Idle));
    for (unsigned i = 0; i < 30; ++i) { f.now += 1000; f.c.observe(f.now, 18.25f, 18, true, true, Idle, false); }
    const float off = f.off();
    assert(fabsf(off - 18.175f) < 1e-4f); // Ceiling: two steps under the start.
    assert(!f.c.cutReached(f.now, 18.125f, 17.7f, 18.3f));  // Flicker under a 18.25 median.
    assert(f.c.cutReached(f.now, 17.6875f, 17.7f, 18.3f));  // Legacy cut never waits.
    for (unsigned i = 0; i < 16; ++i) { f.now += 1000; f.c.observe(f.now, 18.125f, 18, true, true, Idle, false); }
    assert(f.c.cutReached(f.now, 18.25f, 17.7f, 18.3f));    // Median under the cut.
    Controller idle; // Not active: legacy limits on the reading.
    assert(!idle.cutReached(f.now, 17.75f, 17.7f, 18.3f) && idle.cutReached(f.now, 17.7f, 17.7f, 18.3f));
  }
  for (float dither : {.08f, .14f, .2f}) {
    // Closed loop at the ceiling (FMT1 30/11: plateau after the cut, heat
    // 0.005 C/min; then fermentation 0.02): with the start two steps above the
    // cut, flicker of the reading may not end pulses before the dead time.
    for (float heat : {.005f, .02f}) {
      Field f; f.dither = dither; f.heat = heat;
      unsigned pulses = 0, brief = 0;
      for (unsigned cycle = 0; cycle < 12; ++cycle) {
        while (f.last <= f.on()) f.tick();
        f.state = Cooling; const uint32_t start = f.now;
        do f.tick(); while (!f.cut());
        if (cycle >= 3) { ++pulses; if (f.now - start < 2 * Controller::Minute) ++brief; }
        f.state = Idle; f.tick(); f.c.coolingStopped(f.now, false);
        for (unsigned i = 0; i < 5 * 60; ++i) f.tick(); // Legacy rest.
      }
      assert(fabsf(f.off() - (f.on() - 2 * Controller::Quantum)) < 1e-4f);
      // Beyond two steps of flicker the start itself (reading over 18.3) comes
      // at a true temperature barely above the cut: some short pulses remain
      // (on the reading: 34 of 38 in the exploration, and short ones from one step).
      assert(pulses == 9 && brief <= (dither > .15f ? 5u : 0u));
    }
  }
  {
    // Checkpoints from the previous version stay valid; only drops between
    // 0.6 and MaxDrop became valid.
    Learned v; v.drop = .22f; v.rise = .08f; v.center = .03f; v.recoveryMs = 600000;
    v.dropSamples = 4; v.riseSamples = 3; v.risePositive = 2; v.regulated = 1;
    for (float drop : {0.f, .22f, .6f}) {
      v.drop = drop; v.dropSamples = drop ? 4 : 0;
      assert(validLearning(v));
      Controller c; assert(c.restore(v, 1000, 18, 18, Idle) && c.drop() == drop);
    }
    v.drop = .9f; assert(validLearning(v));
    v.drop = MaxDrop + .01f; assert(!validLearning(v));
    // A reduced restore keeps one sample: the next one averages with it.
    v.drop = .2f; v.dropSamples = 4;
    Field f; assert(f.c.restore(v, f.now, 18.25f, 18, Idle, true) && f.c.dropSamples() == 1);
    f.pulse(35 * 60);
    assert(f.c.dropSamples() == 2 && f.c.drop() > .3f && f.c.drop() < .55f);
  }
  {
    // Capture a timed stop even when cooling was already on at band entry.
    Rig r; r.state = Cooling; r.tick(16); r.ramp(120, 15.5f);
    assert(r.c.active()); // Exactly target + 2.5 C is eligible.
    r.hold(30, 15.5f); r.state = Idle; r.timed = true; r.tick(15.5f);
    r.c.coolingStopped(r.now, false);
    assert(r.c.allowHeat(r.now, 12.6f, 13)); // Observation alone adds no recovery gate.
    r.ramp(180, 15.2f); r.hold(60, 15.2f); r.ramp(120, 15.35f); r.hold(30, 15.35f);
    assert(r.c.dropSamples() == 1 && r.c.drop() > 0);
    assert(r.c.learning()); // A provisional drop is not yet a regulation cycle.
    assert(r.c.riseSamples() == 0 && r.c.center() == 0);
    assert(r.c.offThreshold(12.7f, 13.3f) > 12.7f);
    assert(r.c.offThreshold(12.8f, 13.3f) >= 12.8f);
    assert(r.c.onThreshold(13.3f, 12.8f) == 13.3f);
    // An incomplete second pause cannot teach a smaller drop.
    r.state = Cooling; r.timed = false; r.tick(15.35f); r.ramp(180, 15.0f);
    r.state = Idle; r.timed = true; r.tick(15.0f); r.ramp(60, 14.95f);
    const float learned = r.c.drop();
    r.state = Cooling; r.timed = false; r.tick(14.95f);
    assert(r.c.drop() == learned && r.c.riseSamples() == 0 && r.c.center() == 0);
    // Crossing the regulation band does not train the approach pulse's tail.
    r.ramp(600, 12.8f); r.state = Idle; r.tick(12.8f);
    r.ramp(180, 12.6f); r.hold(60, 12.6f); r.ramp(120, 12.75f);
    assert(r.c.drop() == learned && r.c.riseSamples() == 0 && r.c.center() == 0);
    // A new regulation demand starts rise/center learning normally.
    r.ramp(300, 13.25f); r.state = Cooling; r.tick(13.25f);
    r.ramp(120, 13.0f);
    assert(r.c.riseSamples() == 1 && r.c.center() == 0);
    r.target = 8; r.tick(13.0f);
    // A direct change keeps the drop as one sample; rise and center are dropped.
    assert(!r.c.active() && r.c.dropSamples() == 1 && r.c.drop() == learned);
    assert(r.c.riseSamples() == 0 && r.c.center() == 0);
  }
  {
    Rig r; r.state = Cooling; r.tick(15); r.hold(30, 15);
    r.state = Idle; r.timed = true; r.tick(15); r.ramp(90, 14.75f);
    r.state = Cooling; r.timed = false; r.tick(14.75f);
    assert(r.c.dropSamples() == 1 && r.c.drop() > 0); // Partial drop can raise the estimate.
    assert(r.c.riseSamples() == 0 && r.c.center() == 0);
    r.suspended = true; r.tick(14.75f);
    assert(!r.c.active() && r.c.paused() && r.c.dropSamples() == 1); // Debug/override keeps it.
    r.suspended = false; r.tick(14.75f);
    assert(r.c.active() && r.c.dropSamples() == 1);
    r.eligible = false; r.tick(14.75f);
    assert(!r.c.active() && r.c.dropSamples() == 0);
    assert(r.c.events().resets == 1 && r.c.events().lastReset == Reset::NotAllowed);
  }
  {
    // Merely being idle in the wider band does not supply a cooling event.
    Rig r; r.tick(15); r.ramp(180, 14.7f); r.ramp(120, 14.85f);
    assert(r.c.dropSamples() == 0 && r.c.riseSamples() == 0 && r.c.center() == 0);
    r.state = Cooling; r.tick(14.85f); r.ramp(120, 14.7f);
    r.state = Idle; r.timed = false; r.tick(14.7f); // Ordinary idle, not a timed pause.
    r.ramp(180, 14.4f); r.hold(60, 14.4f); r.ramp(120, 14.55f);
    assert(r.c.dropSamples() == 0 && r.c.riseSamples() == 0 && r.c.center() == 0);
  }
  {
    Rig r; r.state = Cooling; r.tick(15.5625f); r.hold(30, 15.5625f);
    assert(!r.c.active()); // Outside the approach band.
    r.state = Idle; r.timed = true; r.tick(15.5625f);
    r.ramp(180, 15.3f); r.ramp(120, 15.45f);
    assert(r.c.dropSamples() == 0); // Entering during a pause cannot reconstruct its stop.
  }
  {
    // A pulse observed in-band cannot train an out-of-band timed stop.
    Rig r; r.state = Cooling; r.tick(15.4f); r.ramp(180, 15.6f);
    r.state = Idle; r.timed = true; r.tick(15.6f);
    r.ramp(180, 15.3f); r.hold(60, 15.3f); r.ramp(120, 15.45f);
    assert(r.c.dropSamples() == 0 && r.c.riseSamples() == 0 && r.c.center() == 0);
  }
  {
    // Starting below the target's regulation band does not enable approach learning.
    Rig r; r.state = Cooling; r.tick(12); r.hold(30, 12);
    assert(!r.c.active());
  }
  {
    Rig r; r.cycle();
    // The first complete sample is adopted: cut at 12.8, valley 12.45.
    assert(r.c.active() && r.c.dropSamples() == 1 && fabsf(r.c.drop() - .35f) < .07f);
    assert(r.c.center() > 0); // Time spent below target shifts the center up.
    // This is the firmware's composition: lower cut is never moved down,
    // upper start is never postponed, and every legacy stop remains a stop.
    for (float lo : {12.7f, 12.8f, 13.0f}) {
      const float cut = r.c.offThreshold(lo, 13.3f);
      const float on = r.c.onThreshold(13.3f, lo);
      assert(cut >= lo && cut <= on - 2 * Controller::Quantum + .0001f);
      assert(on <= 13.3f);
      for (float t = 12; t < 14; t += .001f)
        if (t <= lo) assert(t <= cut);
    }
    assert(r.c.offThreshold(12.7f, 13.3f) > 12.7f);
    const float drop = r.c.drop();
    r.target = 8; r.tick(13.25f);
    assert(!r.c.active() && r.c.drop() == drop && r.c.rise() == 0 && r.c.center() == 0);
    assert(r.c.events().lastReset == Reset::Target);
    assert(r.c.onThreshold(8.3f, 7.7f) == 8.3f);
    assert(r.c.offThreshold(7.7f, 8.3f) == 7.7f);
    r.ramp(900, 8.2f); assert(r.c.active());
    assert(r.c.dropSamples() == 1 && r.c.drop() == drop); // Approach did not train an old-target pulse.
    // The kept drop anticipates the cut on arrival, from the new target.
    assert(fabsf(r.c.offThreshold(7.7f, 8.3f) - fminf(7.7f + drop, 8.3f - 2 * Controller::Quantum)) < 1e-4f);
  }
  {
    Rig r; r.cycle(); r.eligible = false; r.hold(300, 13);
    assert(!r.c.active() && r.c.drop() == 0 && r.c.center() == 0);
    r.eligible = true; r.tick(13);
    assert(r.c.dropSamples() == 0);
    r.enabled = false; r.tick(13);
    assert(r.c.offThreshold(12.8f, 13.3f) == 12.8f);
    assert(r.c.onThreshold(13.3f, 12.8f) == 13.3f);
  }
  {
    Rig r; r.hold(30, 13);
    for (unsigned i = 0; i < 300; ++i) r.tick(13 + ((i & 1) ? .0625f : 0));
    assert(!r.c.trendKnown()); // Adjacent-step flicker is not confirmed warming.
    r.ramp(180, 13.5f);
    assert(r.c.trendKnown() && r.c.velocity() > 0);
    r.state = Heating; r.tick(13.5f);
    assert(!r.c.trendKnown()); // Window never straddles a relay transition.
    r.ramp(180, 13.2f);
    assert(r.c.trendKnown() && r.c.velocity() < 0); // Cold ambient can dominate heat.
  }
  {
    Rig r; r.hold(30, 13); r.state = Cooling; r.tick(13);
    r.ramp(120, 12.9f); r.state = Idle; r.tick(12.9f);
    r.c.coolingStopped(r.now, true);
    const uint32_t stopped = r.now;
    r.ramp(90, 12.65f);
    r.state = Heating; r.tick(12.65f);
    assert(r.c.drop() > 0); // Interrupted observation supplies only a lower bound.
    const float partial = r.c.drop();
    r.hold(120, 12.65f); assert(r.c.drop() == partial); // Heat is not learned as recovery.
    assert(!r.c.allowHeat(stopped + 10 * Controller::Minute, 12.6f, 13));
    assert(r.c.allowHeat(stopped + 10 * Controller::Minute, 12.0f, 13));
    r.enabled = false; r.tick(12.65f);
    assert(r.c.allowHeat(stopped + 10 * Controller::Minute, 12.6f, 13));
    assert(r.c.onThreshold(13.3f, 12.8f) == 13.3f);
    assert(r.c.offThreshold(12.8f, 13.3f) == 12.8f);
    r.tick(NAN); // Even a missing sensor cannot retain a gate while disabled.
    assert(r.c.allowHeat(stopped + 10 * Controller::Minute, 12.6f, 13));
    assert(r.c.allowHeat(stopped + 61 * Controller::Minute, 12.6f, 13));
  }
  {
    Rig r; r.hold(30, 13); r.state = Cooling; r.tick(13);
    r.hold(120, 13); r.state = Idle; r.timed = true; r.tick(13);
    r.ramp(90, 12.8f); r.state = Cooling; r.timed = false; r.tick(12.8f);
    assert(r.c.drop() > 0 && r.c.riseSamples() == 1);
    r.hold(120, 12.8f);
    assert(r.c.riseSamples() == 1); // A restart does not contaminate startup-rise learning.
    assert(r.c.center() == 0); // A timed pulse is not a complete thermal cycle.
  }
  {
    Rig r; r.cycle();
    const float drop = r.c.drop();
    const uint16_t samples = r.c.dropSamples();
    r.tick(20); // A jump interrupts the observations in progress, not the estimates.
    assert(r.c.active() && r.c.drop() == drop && r.c.events().breaks == 1);
    assert(r.c.events().lastBreak == Break::Jump);
    r.tick(13.25f); assert(r.c.events().breaks == 2);
    r.now += 6000; r.tick(13.25f); // Control loop gap.
    assert(r.c.events().lastBreak == Break::Gap && r.c.dropSamples() == samples);
    r.sensor = false; r.hold(59, 13.25f); // Short fault: legacy limits, estimates kept.
    assert(!r.c.active() && r.c.paused() && r.c.dropSamples() == samples);
    r.sensor = true; r.tick(13.25f);
    assert(r.c.active() && r.c.dropSamples() == samples && r.c.events().resets == 0);
    r.sensor = false; r.hold(61, 13.25f); // The legacy hold time discards them.
    assert(!r.c.active() && r.c.dropSamples() == 0);
    assert(r.c.events().resets == 1 && r.c.events().lastReset == Reset::SensorFault);
    r.sensor = true; r.tick(NAN); assert(!r.c.active());
  }
  {
    // An interruption drops the valley in progress: no drop from a broken coast.
    Rig r; r.hold(30, 13); r.state = Cooling; r.tick(13);
    r.hold(120, 13); r.state = Idle; r.tick(13); r.c.coolingStopped(r.now, false);
    r.ramp(60, 12.9f); r.now += 6000; r.tick(12.9f);
    r.ramp(120, 12.8f); r.hold(60, 12.8f); r.ramp(120, 12.95f);
    assert(r.c.dropSamples() == 0 && r.c.events().lastBreak == Break::Gap);
  }
  {
    Rig r; r.hold(30, 13);
    // Repeated sustained post-start rise is needed to advance a start.
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
      r.ramp(180, 13.2f); r.state = Cooling; r.tick(13.2f);
      r.ramp(60, 13.2625f); r.hold(45, 13.2625f);
      r.ramp(60, 13.1375f); r.hold(45, 13.1375f);
      r.state = Idle; r.tick(13.1375f); r.hold(60, 13.1375f);
    }
    assert(r.c.riseSamples() == 3 && r.c.rise() > .03f);
    assert(r.c.onThreshold(13.3f, 12.7f) < 13.3f);
    assert(r.c.offThreshold(12.8f, 13.3f) >= 12.8f);
  }
  {
    Rig r; r.now = UINT32_MAX - 30000; r.hold(30, 13); r.ramp(180, 13.25f);
    assert(r.c.trendKnown() && r.c.velocity() > 0); // Clock rollover.
  }
  {
    Rig r; r.cycle(); r.c.coolingStopped(r.now, true);
    const uint16_t drops = r.c.dropSamples();
    const uint8_t rises = r.c.riseSamples();
    const float center = r.c.center();
    assert(r.c.drop() > 0 && !r.c.allowHeat(r.now, 12.6f, 13));
    r.suspended = true; r.tick(13);
    assert(!r.c.active() && r.c.paused() && r.c.dropSamples() == drops && r.c.center() == center);
    assert(r.c.allowHeat(r.now, 12.6f, 13)); // Debug/override clears an old recovery gate.
    assert(r.c.onThreshold(13.3f, 12.7f) == 13.3f);
    assert(r.c.offThreshold(12.8f, 13.3f) == 12.8f);
    for (unsigned i = 0; i < 10; ++i) { // Artificial temperatures teach nothing.
      r.state = i & 1 ? Cooling : Idle; r.hold(30, i & 1 ? 12.5f : 13.5f);
    }
    assert(r.c.dropSamples() == drops && r.c.riseSamples() == rises && r.c.center() == center);
    r.suspended = false; r.tick(13);
    assert(r.c.active() && r.c.dropSamples() == drops && r.c.riseSamples() == rises);
    assert(r.c.events().resets == 0 && r.c.events().lastBreak == Break::Suspended);
  }
  for (unsigned fault : {3u, 6u}) {
    // Field 29/10: invalid Dallas reading as the relay stops for a pause.
    Rig r; r.state = Cooling; r.tick(15); r.ramp(120, 14.8f); r.hold(30, 14.8f);
    r.sensor = false; r.state = Idle; r.timed = true; r.hold(fault, 14.8f);
    r.sensor = true; r.ramp(180, 14.55f); r.hold(60, 14.55f); r.ramp(120, 14.7f); r.hold(30, 14.7f);
    if (fault < 5) {
      // A glitch is skipped: the stop is seen with the last valid reading.
      assert(r.c.dropSamples() == 1 && r.c.drop() > 0 && r.c.events().breaks == 0);
    } else {
      assert(r.c.dropSamples() == 0 && r.c.events().lastBreak == Break::Sensor);
    }
  }
  {
    // Field 29/10: start on the upper flicker step, medians on the lower one.
    Rig r; r.hold(30, 13);
    for (unsigned i = 0; i < 60; ++i) r.tick(i % 3 ? 13.25f : 13.3125f);
    r.state = Cooling; r.tick(13.3125f);
    for (unsigned i = 0; i < 40; ++i) r.tick(i % 3 ? 13.25f : 13.3125f);
    assert(r.c.riseSamples() == 0); // Flicker is not the startup peak.
    r.ramp(30, 13.375f); r.hold(60, 13.375f); r.ramp(300, 13.0f);
    assert(r.c.riseSamples() == 1 && r.c.rise() > .03f);
  }
  {
    // Field 29/10: a relay blip (pulse under a minute) teaches nothing.
    Rig r; r.hold(30, 13);
    r.state = Cooling; r.tick(13.0625f); r.state = Idle; r.tick(13);
    r.hold(60, 13); r.ramp(120, 12.9f); r.hold(60, 12.9f); r.ramp(120, 13.1f);
    assert(r.c.dropSamples() == 0 && r.c.riseSamples() == 0);
  }
  {
    // The center never narrows the band where a legacy limit stops one side.
    Learned v; v.drop = .05f; v.dropSamples = 3; v.regulated = 1;
    for (float center : {-.1f, .1f}) {
      v.center = center;
      Controller c; assert(c.restore(v, 1000, 6, 6, Idle));
      // Field 29/10 (cut at the target): the start may not drop alone.
      const float on = c.onThreshold(6.3f, 6.0f), off = c.offThreshold(6.0f, 6.3f);
      assert(fabsf(on - 6.3f) < 1e-5f && fabsf(off - 6.0f) < 1e-5f);
      // Symmetric band: the shift goes as far as both sides can follow.
      const float on2 = c.onThreshold(6.3f, 5.7f), off2 = c.offThreshold(5.7f, 6.3f);
      if (center < 0) assert(fabsf(on2 - 6.25f) < 1e-5f && fabsf(off2 - 5.7f) < 1e-5f);
      else assert(fabsf(on2 - 6.3f) < 1e-5f && fabsf(off2 - 5.75f) < 1e-5f);
    }
  }
  {
    // Slow ramp (06/12: 21 C, about 5 C/day down): the estimates are deltas
    // from the target and follow it step by step.
    Rig r; r.cycle(); r.cycle();
    const float drop = r.c.drop(), center = r.c.center();
    const uint16_t drops = r.c.dropSamples();
    const uint8_t rises = r.c.riseSamples();
    const float off = r.c.offThreshold(12.7f, 13.3f) - 13, on = r.c.onThreshold(13.3f, 12.7f) - 13;
    r.state = Idle; r.tick(13.1f); r.c.coolingStopped(r.now, true);
    r.slow = true;
    for (float t = 12.9f; t > 12.45f; t -= .1f) { r.rampStep(t); r.hold(60, r.temperature); }
    const float target = r.target;
    assert(r.c.active() && r.c.events().resets == 0);
    assert(r.c.drop() == drop && r.c.center() == center && r.c.dropSamples() == drops);
    assert(r.c.riseSamples() == rises);
    assert(fabsf(r.c.offThreshold(target - .3f, target + .3f) - target - off) < 1e-4f);
    assert(fabsf(r.c.onThreshold(target + .3f, target - .3f) - target - on) < 1e-4f);
    // The legacy cut widened by the descent does not pull the adaptive one down.
    assert(fabsf(r.c.offThreshold(target - .6f, target + .3f) - target - off) < 1e-4f);
    // The recovery gate follows the moving target instead of ending at a step.
    assert(!r.c.allowHeat(r.now, target - .4f, target));
    // The ramp's end is its last step: nothing is discarded.
    r.slow = false; r.rampStep(target - .05f);
    assert(r.c.active() && r.c.dropSamples() == drops && r.c.center() == center);
    // A direct change cancelling a ramp reduces the estimates.
    r.slow = true; r.tick(r.temperature); r.slow = false; r.target = 12; r.tick(r.temperature);
    assert(r.c.dropSamples() == 1 && r.c.drop() == drop && r.c.center() == 0 && r.c.riseSamples() == 0);
    assert(r.c.events().resets == 1 && r.c.events().lastReset == Reset::Target);
  }
  {
    // In a ramp the center is applied but frozen; drop and rise keep learning.
    Rig r; r.cycle(); r.cycle();
    const float center = r.c.center();
    const uint16_t drops = r.c.dropSamples();
    assert(center > 0);
    r.slow = true;
    for (unsigned i = 0; i < 3; ++i) r.cycle();
    assert(r.c.center() == center && r.c.dropSamples() == drops + 3);
    // After the ramp the cycle that included ramp time is not counted; the
    // next complete one corrects the center again.
    r.slow = false; r.cycle();
    assert(r.c.center() == center);
    r.cycle();
    assert(r.c.center() != center);
  }
  {
    // After a direct change the next observed drop weighs half.
    Learned v; v.drop = .6f; v.dropSamples = 20; v.center = .1f; v.regulated = 1;
    v.rise = .05f; v.riseSamples = 5; v.risePositive = 3; v.recoveryMs = 600000;
    const Learned k = retargeted(v);
    assert(validLearning(k) && k.drop == .6f && k.dropSamples == 1 && k.recoveryMs == 600000);
    assert(k.center == 0 && k.rise == 0 && k.riseSamples == 0 && k.risePositive == 0 && !k.regulated);
    Learned none; none.recoveryMs = 600000;
    assert(!hasLearning(retargeted(none)) && retargeted(none).recoveryMs == 0);
    Field f; f.target = 18.5f;
    f.c.observe(f.now, 18.25f, 18.5f, true, true, Idle, false);
    assert(f.c.restore(v, f.now, 18.25f, 18.5f, Idle));
    f.target = 18; f.now += 1000; f.c.observe(f.now, 18.25f, 18, true, true, Idle, false);
    assert(f.c.dropSamples() == 1 && f.c.drop() == .6f && f.c.center() == 0);
    f.temperature = 18.25f; f.pulse(35 * 60);
    assert(f.c.dropSamples() == 2);
  }
  {
    // Late valleys (FMT1 07/12/2026: 36-99 min after the cut). After the cut
    // at 12.8 the beer falls slowly to 12.2 for 40 min, then rises: the valley
    // is confirmed about 45 min after the cut.
    auto late = [](bool naturalRise, float ambient, bool timedPause) {
      Rig r;
      if (naturalRise) { r.hold(30, 13); r.ramp(300, 13.25f); }  // idle minimum 13.0
      else r.hold(330, 13.25f);                                   // no rise to the start
      r.ambient = ambient;
      r.state = Cooling; r.tick(13.25f);
      if (timedPause) {
        r.ramp(300, 13.05f);
        r.timed = true; r.state = Idle; r.tick(13.05f); r.hold(120, 13.05f);
        r.state = Cooling; r.tick(13.05f); r.timed = false;
      }
      r.ramp(600, 12.8f);
      r.state = Idle; r.tick(12.8f);
      r.ramp(2400, 12.2f); r.hold(120, 12.2f); r.ramp(300, 12.45f); r.hold(300, 12.45f);
      return r;
    };
    Rig a = late(true, NAN, false);   // no ambient: the natural rise decides
    assert(a.c.dropSamples() == 1 && fabsf(a.c.drop() - .6f) < .05f);
    assert(a.c.valley() == Valley::LateLearned && a.c.events().lateLearned == 1);
    Rig b = late(false, NAN, false);  // no evidence of positive net heat
    assert(b.c.dropSamples() == 0 && b.c.valley() == Valley::LateNoRise && b.c.events().lateRefused == 1);
    Rig c = late(true, 12.0f, false); // ambient below the beer: veto
    assert(c.c.dropSamples() == 0 && c.c.valley() == Valley::LateAmbient);
    Rig d = late(true, 20.0f, false); // ambient above: no veto
    assert(d.c.dropSamples() == 1 && d.c.valley() == Valley::LateLearned);
    Rig e = late(true, NAN, true);    // a timed pause keeps the rise of its demand
    // (the pause itself already teaches its partial drop, ~0: two samples)
    assert(e.c.dropSamples() == 2 && e.c.valley() == Valley::LateLearned && e.c.events().lateLearned == 1);

    // An early valley needs no evidence: no rise and the ambient below.
    Rig f; f.hold(330, 13.25f); f.ambient = 12.0f;
    f.state = Cooling; f.tick(13.25f); f.ramp(600, 12.8f);
    f.state = Idle; f.tick(12.8f);
    f.ramp(480, 12.45f); f.hold(120, 12.45f); f.ramp(300, 12.7f); f.hold(60, 12.7f);
    assert(f.c.dropSamples() == 1 && f.c.valley() == Valley::Learned && f.c.events().lateRefused == 0);

    // No valley within 120 min: timeout, nothing learned, and nothing later.
    Rig g; g.hold(30, 13); g.ramp(300, 13.25f);
    g.state = Cooling; g.tick(13.25f); g.ramp(600, 12.8f);
    g.state = Idle; g.tick(12.8f); g.ramp(125 * 60, 11.9f);
    assert(g.c.valley() == Valley::Timeout);
    g.ramp(300, 12.2f); g.hold(300, 12.2f);
    assert(g.c.dropSamples() == 0);
  }
  puts("Adaptive temperature: cutoffs, learning, noise, state changes, ramps, recovery and rollover passed.");
}
