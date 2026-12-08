#pragma once

#include <stdint.h>
#include <math.h>
#include "TemperatureOffset.h"

// Independent of Arduino: the exact controller is exercised by the host bench.
// Temperatures in C, trend in C/min; all clocks are wrap-safe uint32_t millis.
namespace AdaptiveTemperature {
enum State : uint8_t { Idle, Cooling, Heating };
inline float bound(float x, float lo, float hi) { return fmaxf(lo, fminf(hi, x)); }

// Invalid readings tolerated before the estimates are discarded: the legacy
// control holds the last temperature for the same 60 s.
constexpr uint32_t SensorToleranceMs = 60000;
// Shorter faults (relay switching noise) are skipped: the observations go on
// with the last valid reading. Longer ones interrupt them.
constexpr uint32_t SensorGlitchMs = 5000;

// Why learned estimates were discarded (Reset) or only the observations in
// progress (Break, estimates kept). Diagnostics for /temperaturestatus.
enum class Reset : uint8_t { None, Target, Disabled, NotAllowed, SensorFault, Context, Explicit };
enum class Break : uint8_t { None, Sensor, Gap, Jump, Suspended };
inline const char *resetName(Reset r) {
  switch (r) {
    case Reset::Target: return "target change (drop kept)";
    case Reset::Disabled: return "option disabled";
    case Reset::NotAllowed: return "mode, ramp or no target";
    case Reset::SensorFault: return "sensor fault over 60 s";
    case Reset::Context: return "batch or settings change";
    case Reset::Explicit: return "batch or cycle reset";
    default: return "-";
  }
}
inline const char *breakName(Break b) {
  switch (b) {
    case Break::Sensor: return "invalid sensor reading";
    case Break::Gap: return "control gap over 5 s";
    case Break::Jump: return "jump over 0.5 C";
    case Break::Suspended: return "override or debug";
    default: return "-";
  }
}
struct Events {
  uint16_t resets = 0, breaks = 0;
  Reset lastReset = Reset::None;
  Break lastBreak = Break::None;
  uint32_t resetAt = 0, breakAt = 0;   // millis
  uint16_t lateLearned = 0, lateRefused = 0; // valleys after EarlyValleyMs
};

// Largest drop after a cut accepted as chiller inertia (C). The plant has
// 4-7 min of dead time between relay and thermometer: the field saw 0.37-0.69.
constexpr float MaxDrop = 1.2f;
// A valley confirmed within EarlyValleyMs of the cut teaches the drop. Up to
// LateValleyMs it teaches only if the pulse began from a natural rise (the
// temperature rose at least two steps from the idle minimum to the start: net
// heat was positive) and the ambient, when known, never fell below the beer
// during the coast (veto only). Field FMT1 07/12/2026: valleys 36-99 min.
constexpr uint32_t EarlyValleyMs = 30u * 60000u;
constexpr uint32_t LateValleyMs = 120u * 60000u;

// Outcome of the last coast after a cut (diagnostics: log and status).
enum class Valley : uint8_t { None, Coasting, Learned, LateLearned, LateNoRise, LateAmbient, Timeout, Interrupted };
inline const char *valleyName(Valley v) {
  switch (v) {
    case Valley::Coasting: return "coasting";
    case Valley::Learned: return "learned";
    case Valley::LateLearned: return "late learned";
    case Valley::LateNoRise: return "late, no rise";
    case Valley::LateAmbient: return "late, ambient";
    case Valley::Timeout: return "timeout";
    case Valley::Interrupted: return "interrupted";
    default: return "";
  }
}

// Only established estimates cross a reboot; no relay state or millis clocks.
struct Learned {
  float drop = 0, rise = 0, center = 0;
  uint32_t recoveryMs = 0;
  uint16_t dropSamples = 0;
  uint8_t riseSamples = 0, risePositive = 0, regulated = 0;
  uint8_t reserved[3] = {};
};
static_assert(sizeof(Learned) == 24, "Learned storage layout changed");

inline bool hasLearning(const Learned &v) {
  return v.dropSamples || v.riseSamples || v.center != 0;
}
inline bool validLearning(const Learned &v) {
  return isfinite(v.drop) && v.drop >= 0 && v.drop <= MaxDrop &&
      isfinite(v.rise) && v.rise >= 0 && v.rise <= 0.15f &&
      isfinite(v.center) && fabsf(v.center) <= 0.2f &&
      (v.recoveryMs == 0 || (v.recoveryMs >= 120000 && v.recoveryMs <= 3480000)) &&
      v.regulated <= 1 && v.risePositive <= 3 && v.risePositive <= v.riseSamples &&
      (v.dropSamples || v.drop == 0) && (v.riseSamples || v.rise == 0) &&
      (v.regulated || (v.center == 0 && v.riseSamples == 0)) &&
      !v.reserved[0] && !v.reserved[1] && !v.reserved[2];
}
// A direct target change. The estimates are deltas from the target: the drop
// (and its recovery time) carries over as a single observation, so the next
// response at the new target weighs half. Center (heat load against the
// ambient) and rise belong to the old target; the approach starts over.
inline Learned retargeted(Learned v) {
  v.center = v.rise = 0; v.riseSamples = v.risePositive = v.regulated = 0;
  if (v.dropSamples) v.dropSamples = 1;
  else v.recoveryMs = 0;
  return v;
}

class Controller {
 public:
  static constexpr float Quantum = 0.0625f;
  static constexpr float Band = FMTOFFSET;
  static constexpr uint32_t Minute = 60000;

  // Discards the estimates; counted in events() when there was learning.
  void reset(Reset reason, bool keepRecovery = false) {
    Events events = events_;
    if (reason != Reset::None && hasLearning(learned())) {
      if (events.resets < 65535) ++events.resets;
      events.lastReset = reason; events.resetAt = now_;
    }
    const bool known = targetKnown_;
    const float target = target_;
    const State state = state_;
    const bool guard = keepRecovery && guard_;
    const uint32_t guardSince = guardSince_;
    const uint32_t guardDuration = guardDuration_;
    const bool faulty = faulty_, suspended = suspended_, ramp = ramp_;
    const uint32_t faultSince = faultSince_, now = now_;
    *this = Controller();
    targetKnown_ = known; target_ = target; state_ = state;
    guard_ = guard; guardSince_ = guardSince; guardDuration_ = guardDuration;
    faulty_ = faulty; faultSince_ = faultSince; suspended_ = suspended;
    events_ = events; now_ = now; ramp_ = ramp;
  }

  // eligible: mode and a target. suspended: overrides or debug, estimates kept
  // but not used. sensorValid: Dallas reading of this call. ramp: a slow target
  // is active; rampStep: this call's target change came from the ramp itself.
  // ambient: environment temperature, NAN when unknown or stale.
  void observe(uint32_t now, float temperature, float target, bool enabled,
               bool eligible, State state, bool timedPause, bool suspended = false,
               bool sensorValid = true, bool ramp = false, bool rampStep = false,
               float ambient = NAN) {
    now_ = now; ramp_ = ramp;
    if (!enabled) {
      // An unchecked Settings option is a complete bypass, including pending
      // recovery gates. It may not affect the legacy controller.
      reset(Reset::Disabled); state_ = state; return;
    }
    if (!isfinite(target)) {
      reset(Reset::NotAllowed, true); available_ = false; state_ = state; return;
    }
    if (!targetKnown_) { targetKnown_ = true; target_ = target; }
    else if (target != target_) {
      // The thresholds are deltas from the target: a ramp step only moves the
      // reference. Any other change keeps the drop, with reduced confidence.
      if (rampStep) target_ = target;
      else retarget(target, state);
    }
    if (!eligible) {
      reset(Reset::NotAllowed, true);
      state_ = state; available_ = false; return;
    }
    if (suspended) {
      // Overrides and debug (possibly artificial temperatures): nothing is
      // observed or applied, and no recovery gate outlives the intervention.
      if (!suspended_) { interrupt(Break::Suspended); guard_ = false; suspended_ = true; }
      state_ = state; return;
    }
    suspended_ = false;
    if (!sensorValid || !isfinite(temperature)) {
      // A glitch is skipped (a relay change uses the last valid reading); a
      // longer fault interrupts the observations in progress, and the legacy
      // hold time without a valid reading discards the estimates.
      if (!faulty_) { faulty_ = true; faultSince_ = now; }
      if (now - faultSince_ >= SensorToleranceMs) reset(Reset::SensorFault, true);
      else if (now - faultSince_ >= SensorGlitchMs) interrupt(Break::Sensor);
      else if (tracking_ && !paused_) {
        if (state != state_) {
          transition(now, lastTemperature_, state, timedPause);
          clearTrend(now, lastTemperature_);
        }
        lastSample_ = now;
      }
      state_ = state; return;
    }
    faulty_ = false;
    available_ = true;
    // Approach pauses can teach residual drop before regulation is reached.
    // A pulse already on when entering this band may teach only at a timed stop.
    if (!tracking_) {
      state_ = state;
      ready_ = fabsf(temperature - target) <= Band;
      if (ready_ || (temperature >= target && temperature <= target + 2.5f)) {
        tracking_ = true; lastSample_ = now; lastTemperature_ = temperature;
        pulseObserved_ = state == Cooling;
        approachPulse_ = pulseObserved_;
        lastTimedPause_ = timedPause;
        clearTrend(now, temperature);
      }
      return;
    }
    if (paused_) { resume(now, temperature, state, timedPause); return; }
    const uint32_t elapsed = now - lastSample_;
    if (elapsed > 5000 || fabsf(temperature - lastTemperature_) > 0.5f) {
      interrupt(elapsed > 5000 ? Break::Gap : Break::Jump);
      resume(now, temperature, state, timedPause); return;
    }
    if (fabsf(temperature - target) <= Band) ready_ = true;
    if (state != state_) {
      transition(now, temperature, state, timedPause);
      state_ = state;
      clearTrend(now, temperature);
    }
    if (elapsed < 1000) return;
    if (cycle_) {
      integral_ += double(0.5f * (lastTemperature_ + temperature)) * elapsed;
      duration_ += elapsed;
      // A mean against a moving target measures the ramp's lag, not a
      // regulation offset: the center is applied but frozen in a ramp.
      if (state == Heating || ramp_) cycleValid_ = false;
      if (duration_ > 24 * 60 * Minute) cycle_ = false;
    }
    lastSample_ = now; lastTemperature_ = temperature;
    if (binCount_ < 16) bin_[binCount_++] = temperature;
    if (now - binSince_ < 15000) return;
    float sorted[16];
    for (uint8_t i = 0; i < binCount_; ++i) {
      sorted[i] = bin_[i];
      for (uint8_t j = i; j && sorted[j] < sorted[j - 1]; --j) {
        const float v = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = v;
      }
    }
    if (!binCount_) return;
    const float filtered = binCount_ & 1 ? sorted[binCount_ / 2]
        : 0.5f * (sorted[binCount_ / 2 - 1] + sorted[binCount_ / 2]);
    binCount_ = 0; binSince_ = now;
    filtered_ = filtered; filteredAt_ = now; filteredKnown_ = true;
    addTrend(now, filtered);
    if (state == Idle && (!idleMinKnown_ || filtered < idleMin_)) { idleMin_ = filtered; idleMinKnown_ = true; }
    // Peak and valley need two thermometer steps: one-step flicker of the
    // medians is not a turn.
    if (peakPending_) {
      if (filtered > peak_) { peak_ = filtered; peakConfirm_ = 0; }
      if (filtered <= peak_ - 2 * Quantum + 0.001f) ++peakConfirm_;
      else peakConfirm_ = 0;
      if (peakConfirm_ >= 2) {
        const float rise = bound(peak_ - onTemperature_, 0, 0.15f);
        rise_ += bound(0.5f * (rise - rise_), -Quantum, Quantum);
        if (riseSamples_ < 255) ++riseSamples_;
        risePositive_ = rise >= Quantum - 0.001f ? uint8_t(risePositive_ < 3 ? risePositive_ + 1 : 3) : 0;
        peakPending_ = false;
      }
    }
    if (coast_) {
      if (isfinite(ambient) && ambient < filtered) coastAmbientBelow_ = true;
      if (filtered < valley_) { valley_ = filtered; valleySince_ = now; valleyConfirm_ = 0; }
      if (filtered >= valley_ + 2 * Quantum - 0.001f) ++valleyConfirm_;
      else valleyConfirm_ = 0;
      // Three medians in a row two steps above the valley and a rising trend
      // (9 medians over 2 min). A 30 s two-step flicker gives at most two high
      // medians and, at the end of the window, can tilt the trend up during a
      // slow fall. No fixed delay after the cut: fermentation heat may turn
      // early, cold ambient may never turn.
      const uint32_t sinceCut = now - offSince_;
      if (valleyConfirm_ >= 3 && trendKnown_ && velocity_ > 0) {
        // A late valley may be a sustained environmental fall, not inertia:
        // it teaches only with the evidence of positive net heat.
        const bool early = sinceCut < EarlyValleyMs;
        if (early || (coastRise_ && !coastAmbientBelow_)) {
          learnDrop(offTemperature_ - valley_);
          recoveryMs_ = uint32_t(bound(float(sinceCut), float(2 * Minute), float(58 * Minute)));
          valleyOutcome_ = early ? Valley::Learned : Valley::LateLearned;
          if (!early && events_.lateLearned < 65535) ++events_.lateLearned;
        } else {
          valleyOutcome_ = coastRise_ ? Valley::LateAmbient : Valley::LateNoRise;
          if (events_.lateRefused < 65535) ++events_.lateRefused;
        }
        coast_ = false;
      } else if (sinceCut >= LateValleyMs) {
        coast_ = false;
        valleyOutcome_ = Valley::Timeout;
      }
    }
    if (peakPending_ && now - onSince_ > 30 * Minute) peakPending_ = false;
  }

  float onThreshold(float legacyUpper, float legacyLower) const {
    if (!active()) return legacyUpper;
    // Never postpone a legacy start, and keep two thermometer steps of separation.
    return fminf(legacyUpper, fmaxf(legacyLower + 2 * Quantum,
                                 target_ + centerShift(legacyUpper, legacyLower) + Band - appliedRise()));
  }
  float offThreshold(float legacyLower, float legacyUpper) const {
    if (!active()) return legacyLower;
    const float upper = onThreshold(legacyUpper, legacyLower) - 2 * Quantum;
    return fmaxf(legacyLower, fminf(upper,
        target_ + centerShift(legacyUpper, legacyLower) - Band + drop_));
  }
  // Cooling stop. The legacy cut stays on the reading; the adaptive one uses
  // the 15 s median (the anchor of the learned drop): near the ceiling it is
  // only two steps under the start, the amplitude of the DS18B20 flicker, and
  // a reading would end a pulse in seconds while the dead time holds the
  // thermometer still. Without a recent median, the reading.
  bool cutReached(uint32_t now, float temperature, float legacyLower, float legacyUpper) const {
    if (temperature <= legacyLower || !active()) return temperature <= legacyLower;
    return anchor(now, temperature) <= offThreshold(legacyLower, legacyUpper);
  }
  void coolingStopped(uint32_t now, bool anticipated) {
    if ((!active() || !ready_) && !anticipated) return;
    guard_ = true; guardSince_ = now;
    guardDuration_ = uint32_t(bound(float(recoveryMs_ + 2 * Minute), float(20 * Minute), float(60 * Minute)));
  }
  bool allowHeat(uint32_t now, float temperature, float target) const {
    // 3 * Band: the legacy heat restart right after cooling.
    if (!guard_ || target != target_ || now - guardSince_ >= 60 * Minute ||
        temperature < target - 3 * Band) return true;
    const uint32_t elapsed = now - guardSince_;
    if (elapsed < guardDuration_) return false;
    if (active() && coast_ && elapsed < 30 * Minute) return false;
    // A warming recovery can proceed naturally for up to an hour; severe or
    // persistent cold is allowed to heat. Unknown/negative trend is not warming.
    return !(trendKnown_ && velocity_ > 0 && temperature >= target - 2 * Band);
  }
  bool active() const { return available_ && tracking_ && !paused_; }
  // Interrupted (sensor fault, override, debug): estimates kept, legacy limits.
  bool paused() const { return tracking_ && paused_; }
  const Events &events() const { return events_; }
  bool learning() const { return active() && (!ready_ || !dropSamples_); }
  float drop() const { return drop_; }
  float rise() const { return rise_; }
  float center() const { return center_; }
  float velocity() const { return velocity_; }
  bool trendKnown() const { return trendKnown_; }
  uint16_t dropSamples() const { return dropSamples_; }
  Valley valley() const { return valleyOutcome_; }
  uint8_t riseSamples() const { return riseSamples_; }

  Learned learned() const {
    Learned v;
    v.drop = drop_; v.rise = rise_; v.center = center_;
    v.recoveryMs = recoveryMs_; v.dropSamples = dropSamples_;
    v.riseSamples = riseSamples_; v.risePositive = risePositive_; v.regulated = ready_;
    return v;
  }
  bool restore(const Learned &saved, uint32_t now, float temperature, float target,
               State state, bool reduced = false, bool timedPause = false) {
    if (!validLearning(saved) || !hasLearning(saved) || !isfinite(target) ||
        !isfinite(temperature) || fabsf(temperature - target) > 2.5f ||
        (!saved.regulated && temperature < target - Band)) return false;
    Learned v = saved;
    if (reduced) {
      // Unknown outage duration: keep only a provisional drop, with one sample.
      v.rise = v.center = 0; v.riseSamples = v.risePositive = 0; v.recoveryMs = 0;
      v.dropSamples = saved.dropSamples ? 1 : 0;
      if (!hasLearning(v)) return false;
    }
    const Events events = events_;
    *this = Controller();
    events_ = events; now_ = now;
    targetKnown_ = available_ = tracking_ = true; target_ = target;
    ready_ = v.regulated; state_ = state;
    lastTimedPause_ = timedPause;
    drop_ = v.drop; rise_ = v.rise; center_ = v.center; recoveryMs_ = v.recoveryMs;
    dropSamples_ = v.dropSamples; riseSamples_ = v.riseSamples; risePositive_ = v.risePositive;
    lastSample_ = now; lastTemperature_ = temperature;
    clearTrend(now, temperature);
    return true;
  }

 private:
  void retarget(float target, State state) {
    const Learned kept = retargeted(learned());
    reset(Reset::Target);
    targetKnown_ = true; target_ = target; state_ = state;
    drop_ = kept.drop; dropSamples_ = kept.dropSamples; recoveryMs_ = kept.recoveryMs;
  }
  // Drops the observations in progress (peak, valley, cycle mean, trend) and
  // the pulse being followed; the estimates stay. resume() re-anchors.
  void interrupt(Break reason) {
    if (!tracking_) return;
    if (!paused_) {
      if (events_.breaks < 65535) ++events_.breaks;
      events_.lastBreak = reason; events_.breakAt = now_;
    }
    paused_ = true;
    if (coast_) valleyOutcome_ = Valley::Interrupted;
    idleMinKnown_ = pulseRise_ = false;
    peakPending_ = coast_ = cycle_ = cycleValid_ = false;
    pulseObserved_ = approachPulse_ = onKnown_ = filteredKnown_ = false;
    binCount_ = trendCount_ = 0; trendKnown_ = false; velocity_ = 0;
  }
  void resume(uint32_t now, float temperature, State state, bool timedPause) {
    // A pulse already on was not seen starting: it teaches nothing.
    paused_ = false; state_ = state; lastTimedPause_ = timedPause;
    lastSample_ = now; lastTemperature_ = temperature;
    clearTrend(now, temperature);
  }
  void learnDrop(float value) {
    // A large drift/intervention is not a valid cycle observation.
    if (value < -Quantum || value > MaxDrop) return;
    value = fmaxf(0, value);
    // First sample adopted, then the plain mean up to three samples (drop_ is
    // already the mean of the previous ones: no accumulator), then a 0.5
    // moving average with a limited step.
    if (dropSamples_ < 3) drop_ += (value - drop_) / float(dropSamples_ + 1);
    else drop_ += bound(0.5f * (value - drop_), -0.25f, 0.25f);
    drop_ = bound(drop_, 0, MaxDrop);
    if (dropSamples_ < 65535) ++dropSamples_;
  }
  void interruptCoast(uint32_t now) {
    // The observed drop is only a lower bound if another action interrupts it.
    // It can increase the estimate, never teach a smaller complete response.
    const float partial = offTemperature_ - valley_;
    if (coast_ && now - offSince_ <= 15 * Minute && partial > drop_) learnDrop(partial);
    if (coast_) valleyOutcome_ = Valley::Interrupted;
    coast_ = false;
  }
  float appliedRise() const { return riseSamples_ >= 3 && risePositive_ >= 2 ? rise_ : 0; }
  // The center moves both thresholds together: where one would cross its
  // legacy limit the shift stops, so the center never narrows the band.
  float centerShift(float legacyUpper, float legacyLower) const {
    if (center_ > 0) return fminf(center_, fmaxf(0, legacyUpper - (target_ + Band - appliedRise())));
    return fmaxf(center_, fminf(0, legacyLower - (target_ - Band + drop_)));
  }
  // Median of the last 15 s: a single reading may sit on a flicker step.
  float anchor(uint32_t now, float temperature) const {
    return filteredKnown_ && now - filteredAt_ <= 30000 ? filtered_ : temperature;
  }
  void transition(uint32_t now, float temperature, State next, bool timedPause) {
    const float level = anchor(now, temperature);
    if (state_ == Cooling) {
      // Do not treat a timeout/restart as a complete demand for center/rise.
      lastTimedPause_ = timedPause;
      const bool approachPause = next == Idle && timedPause &&
          temperature >= target_ && temperature <= target_ + 2.5f;
      // A pulse under a minute (relay blip) teaches neither rise nor drop.
      const bool brief = onKnown_ && now - onSince_ < Minute;
      if (brief) peakPending_ = false;
      if (next == Idle && pulseObserved_ && !brief && (!approachPulse_ || approachPause)) {
        coast_ = true; offTemperature_ = valley_ = level;
        offSince_ = valleySince_ = now; valleyConfirm_ = 0;
        coastRise_ = pulseRise_; coastAmbientBelow_ = false;
        valleyOutcome_ = Valley::Coasting;
      }
      pulseObserved_ = onKnown_ = false;
      // The idle minimum of the next pulse starts at the cut.
      idleMin_ = level; idleMinKnown_ = next == Idle;
    }
    if (next == Heating) {
      interruptCoast(now); peakPending_ = false; cycleValid_ = false;
      idleMinKnown_ = false;
    }
    if (next == Cooling) {
      // Net heat was positive if the temperature rose by itself to the start.
      // Resuming after a timed pause keeps the evidence of the same demand.
      if (!(state_ == Idle && lastTimedPause_))
        pulseRise_ = state_ == Idle && idleMinKnown_ && level >= idleMin_ + 2 * Quantum - 0.001f;
      idleMinKnown_ = false;
      interruptCoast(now);
      const bool fresh = ready_ && !lastTimedPause_;
      if (fresh) {
        if (cycle_ && cycleValid_ && !ramp_ && duration_ >= 10 * Minute) {
          const float error = target_ - float(integral_ / duration_);
          center_ = bound(center_ + bound(0.25f * error, -0.05f, 0.05f), -0.2f, 0.2f);
        }
        cycle_ = cycleValid_ = true; integral_ = 0; duration_ = 0;
      }
      peakPending_ = fresh; peakConfirm_ = 0;
      peak_ = onTemperature_ = level; onSince_ = now; onKnown_ = true;
      pulseObserved_ = true; approachPulse_ = !ready_; lastTimedPause_ = false;
    }
    if (state_ == Heating && next == Idle) cycleValid_ = false;
  }
  void clearTrend(uint32_t now, float temperature) {
    trendCount_ = binCount_ = 0; trendKnown_ = false; velocity_ = 0;
    binSince_ = now; addTrend(now, temperature);
  }
  void addTrend(uint32_t now, float temperature) {
    if (trendCount_ == 9) {
      for (uint8_t i = 1; i < 9; ++i) { times_[i - 1] = times_[i]; values_[i - 1] = values_[i]; }
      --trendCount_;
    }
    times_[trendCount_] = now; values_[trendCount_++] = temperature;
    trendKnown_ = false;
    if (trendCount_ < 9 || now - times_[0] < 120000) return;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (uint8_t i = 0; i < trendCount_; ++i) {
      const double x = -double(uint32_t(now - times_[i])) / Minute;
      sx += x; sy += values_[i]; sxx += x * x; sxy += x * values_[i];
    }
    const double denominator = trendCount_ * sxx - sx * sx;
    if (denominator <= 0) return;
    velocity_ = float((trendCount_ * sxy - sx * sy) / denominator);
    const float first = (values_[0] + values_[1] + values_[2]) / 3;
    const float last = (values_[6] + values_[7] + values_[8]) / 3;
    const float span = float(uint32_t(now - times_[0])) / Minute;
    trendKnown_ = fabsf(velocity_) * span >= Quantum &&
                  fabsf(last - first) >= Quantum * 0.5f && velocity_ * (last - first) > 0;
  }

  bool targetKnown_ = false, available_ = false, tracking_ = false, ready_ = false;
  bool paused_ = false, suspended_ = false, faulty_ = false, ramp_ = false;
  uint32_t faultSince_ = 0, now_ = 0;
  Events events_;
  float target_ = 0, lastTemperature_ = 0;
  State state_ = Idle;
  uint32_t lastSample_ = 0, binSince_ = 0;
  float bin_[16] = {}, values_[9] = {};
  uint32_t times_[9] = {};
  uint8_t binCount_ = 0, trendCount_ = 0;
  float velocity_ = 0;
  bool trendKnown_ = false;
  float drop_ = 0, rise_ = 0, center_ = 0;
  uint16_t dropSamples_ = 0;
  uint8_t riseSamples_ = 0, risePositive_ = 0;
  bool peakPending_ = false, pulseObserved_ = false, approachPulse_ = false, lastTimedPause_ = false;
  float peak_ = 0, onTemperature_ = 0;
  uint8_t peakConfirm_ = 0;
  uint32_t onSince_ = 0;
  bool onKnown_ = false, filteredKnown_ = false;
  float filtered_ = 0;
  uint32_t filteredAt_ = 0;
  bool coast_ = false;
  // Late-valley evidence: idle minimum before a pulse, natural rise of the
  // pulse and of the coast, ambient below the beer during the coast.
  bool idleMinKnown_ = false, pulseRise_ = false, coastRise_ = false, coastAmbientBelow_ = false;
  float idleMin_ = 0;
  Valley valleyOutcome_ = Valley::None;
  float offTemperature_ = 0, valley_ = 0;
  uint8_t valleyConfirm_ = 0;
  uint32_t offSince_ = 0, valleySince_ = 0, recoveryMs_ = 0;
  bool cycle_ = false, cycleValid_ = false;
  double integral_ = 0;
  uint32_t duration_ = 0;
  bool guard_ = false;
  uint32_t guardSince_ = 0, guardDuration_ = 0;
};
}  // namespace AdaptiveTemperature
