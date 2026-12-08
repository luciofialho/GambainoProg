#include <Arduino.h>
#include <math.h>
#include <stdlib.h>
#include <PovotoCommon.h>
#include <PovotoData.h>
#include <IOTK.h>
#include <IOTK_Dallas.h>
#include <IOTK_NTP.h>
#include "GambainoCommon.h"
#include "PressureControl.h"
#include "DallasSensors.h"
#include "AdaptiveTemperature.h"
#include "TemperatureControl.h"
#include "TemperatureLearning.h"
#include "IOTK_DallasMgr.h"

static AdaptiveTemperature::Controller adaptiveTemperature;
static float lastChillOn = NAN, lastChillOff = NAN;
static float lastLegacyOn = NAN, lastLegacyOff = NAN;
static bool lastHeatBlocked = false;



// sensor readigs
float dallasTemperature = NOTaTEMP; // invalid until the first reading (never 0 C)
// Environment: its own Dallas when assigned, else the temperature broadcast
// by ESP-NOW: the SideKick's (its own Dallas) before the BrewCore's
// (docs/thermometers.md).
float environmentTemp = NOTaTEMP;
static constexpr unsigned long ENVIRONMENT_TEMP_TIMEOUT_MS = 10UL * 60UL * 1000UL;
// Broadcast environment temperature, one slot per sender kind.
struct ReceivedEnvironmentTemp {
  float value;
  unsigned long millisStamp;
  bool valid;
};
static ReceivedEnvironmentTemp receivedEnvironment[2] = {{NOTaTEMP, 0, false}, {NOTaTEMP, 0, false}};
static constexpr uint8_t ENV_FROM_SIDEKICK = 0;
static constexpr uint8_t ENV_FROM_OTHER = 1; // the BrewCore
static uint8_t environmentReceivedFrom = ENV_FROM_SIDEKICK;
bool  debugTemperatureOverride = false;  // when true, ControlData.temperature is not overwritten by Dallas

static void updateEnvironmentTemperatures() {
  environmentReceivedFrom = receivedEnvironment[ENV_FROM_SIDEKICK].valid ? ENV_FROM_SIDEKICK : ENV_FROM_OTHER;
  const float received = receivedEnvironment[environmentReceivedFrom].valid
      ? receivedEnvironment[environmentReceivedFrom].value : NOTaTEMP;
  environmentTemp = dallasRoleAssigned(DALLAS_ROLE_ENVIRONMENT)
      ? dallasRoleTemperature(DALLAS_ROLE_ENVIRONMENT) : received;
}

const char *environmentTempSource() {
  if (dallasRoleAssigned(DALLAS_ROLE_ENVIRONMENT)) return "Dallas";
  if (!receivedEnvironment[environmentReceivedFrom].valid) return "none received";
  return environmentReceivedFrom == ENV_FROM_SIDEKICK ? "SideKick" : "BrewCore";
}

unsigned long environmentTempAgeMs() {
  if (dallasRoleAssigned(DALLAS_ROLE_ENVIRONMENT)) return 0; // read here, every cycle
  const ReceivedEnvironmentTemp &slot = receivedEnvironment[environmentReceivedFrom];
  return slot.valid ? millis() - slot.millisStamp : ULONG_MAX;
}

// Headspace thermometer when assigned and with a valid reading (held 60 s),
// else the fermenter's. No configuration key: the assignment decides. It never
// controls the temperature (docs/thermometers.md).
static bool headspaceTemperatureValid() {
  if (!dallasRoleAssigned(DALLAS_ROLE_HEADSPACE)) return false;
  const float t = dallasRoleTemperature(DALLAS_ROLE_HEADSPACE);
  return isfinite(t) && t != NOTaTEMP && t != 85.0f;
}

float gasTemperature() {
  return headspaceTemperatureValid() ? dallasRoleTemperature(DALLAS_ROLE_HEADSPACE) : ControlData.temperature;
}

const char *gasTemperatureSource() {
  return headspaceTemperatureValid() ? "headspace" : "liquid";
}

float headspaceTemperature() {
  return headspaceTemperatureValid() ? dallasRoleTemperature(DALLAS_ROLE_HEADSPACE) : NAN;
}

// ESP-NOW callback: stored here, applied by temperatureControl() in the loop.
void setEnvironmentTemperatureFromPacket(const char *payload, bool fromSideKick) {
  ReceivedEnvironmentTemp &slot = receivedEnvironment[fromSideKick ? ENV_FROM_SIDEKICK : ENV_FROM_OTHER];
  char *end = nullptr;
  const float received = payload ? strtof(payload, &end) : NAN;
  if (!payload || end == payload || *end != '\0' ||
      !isfinite(received) || received == NOTaTEMP || received == 85.0f) {
    slot.value = NOTaTEMP;
    slot.valid = false;
    return;
  }
  slot.value = received;
  slot.millisStamp = millis();
  slot.valid = true;
}

// Ambient for the adaptive control's late-valley veto: NAN when unknown or
// stale (received slots expire after ENVIRONMENT_TEMP_TIMEOUT_MS).
static float adaptiveAmbient() {
  const float t = environmentTemp;
  return isfinite(t) && t != NOTaTEMP && t != 85.0f && t != -127.0f ? t : NAN;
}

// FMT control variables
byte  ChillHeatMode = FMTIDLE;
float lastTarget = -999;
unsigned long int lastTargetChange = 1; // 1 is to avoid imediate target change at startup due to invalid initial value of lastTarget
unsigned long int lastModeChange = 1;
unsigned long int nextModeChange = 1;
bool millisOverflowWindow = false;

byte mode = FMTIDLE;
bool interruptedCooling = false;
bool interruptedHeating = false;

bool chillControl = false;
bool heatControl = false;

unsigned long int holdPressureDueToTemperatureRelays() {
  if (millis()-lastModeChange > 1000L)
    return 0;
  else 
    return (1000L - (millis() - lastModeChange));
}

void resetChillHeatCycle() {
  adaptiveTemperature.reset(AdaptiveTemperature::Reset::Explicit, true);
  invalidateTemperatureLearning();
  mode = FMTIDLE;
  ChillHeatMode = FMTIDLE;
  lastModeChange = 1; // 1 is to avoid immediate mode change at startup due to invalid initial value
  nextModeChange = 1; // 1 is to avoid immediate mode change at startup due to invalid initial value
  interruptedCooling = false;
  interruptedHeating = false;
}

// The rest time of the cycle that just ended is still running (the same test
// as the mode decisions). A pause reads "paused" only while it runs: after it
// the outputs wait for temperature, so it reads IDLE, although a paused
// cooling still resumes at the middle of the band (interruptedCooling).
static bool restPending() {
  return millisOverflowWindow || !MILLISPAST(nextModeChange);
}

char *getTemperatureModeLabel() {
  static char modeIdle[] = "IDLE";
  static char modeChill[] = "CHILL";
  static char modeChillPaused[] = "CHILL (paused)";
  static char modeHeat[] = "HEAT";
  static char modeHeatPaused[] = "HEAT (paused)";

  if (mode == FMTCHILL)
    return modeChill;
  if (mode == FMTHEAT)
    return modeHeat;
  if (interruptedCooling && restPending())
    return modeChillPaused;
  if (interruptedHeating && restPending())
    return modeHeatPaused;
  return modeIdle;
}


// Piecewise linear interpolation in T, through 20, 10 and 0.5 C.
// The displayed 0 C row is anchored at 0.5 C for a continuous lower clamp.
// Each segment stays between its two table values (a quadratic in log(T)
// through the three points dipped below the 0.5 C values between 0.5 and 2 C).
static float coolingCycleMinutes(float temperature, float at20, float at10, float at0) {
  if (!isfinite(temperature) || temperature <= 0.5f) return at0;
  if (temperature >= 20.0f) return at20;
  const float minutes = temperature < 10.0f
    ? at0 + (at10 - at0) * (temperature - 0.5f) / 9.5f
    : at10 + (at20 - at10) * (temperature - 10.0f) / 10.0f;
  return fmaxf(0.01f, fminf(1440.0f, minutes));
}

static unsigned long slowTargetIncrementIntervalMs(float speedPerDay, float increment) {
  if (!isfinite(speedPerDay) || speedPerDay <= 0.0f) return ULONG_MAX;
  const double interval = 86400000.0 * increment / speedPerDay;
  return static_cast<unsigned long>(fmax(1000.0, fmin(interval, double(ULONG_MAX))));
}

// ===== Temperature stability =====
// The final target is the slow target while a ramp is active; ramp steps and
// ramp completion keep it unchanged, so only real set point changes restart
// the cycle, whatever their origin (web page, touch, ESP-NOW, rules).
// STABLE within FMTOFFSET of the target; lost (UNSTABLE) beyond 3*FMTOFFSET.
static bool stabilityTargetKnown = false;
static float stabilityLastTarget = NOTaTEMP;

static float temperatureFinalTarget() {
  return SetPointData.setPointSlowTemp != NOTaTEMP
      ? SetPointData.setPointSlowTemp : SetPointData.setPointTemp;
}

static void resetTemperatureReach();

void markTemperatureSetpointChanged(bool slow) {
  CountersData.tempState = slow ? TEMP_STATE_CHANGING_SLOW : TEMP_STATE_CHANGING_DIRECT;
  CountersData.tempStableSince = 0;
  resetTemperatureReach();
  stabilityLastTarget = temperatureFinalTarget();
  stabilityTargetKnown = true;
  writeTempStabilityToNIV();
}

const char *getTempStateLabel() {
  switch (CountersData.tempState) {
    case TEMP_STATE_STABLE:          return "STABLE";
    case TEMP_STATE_CHANGING_DIRECT: return "CHANGING_DIRECT";
    case TEMP_STATE_CHANGING_SLOW:   return "CHANGING_SLOW";
    case TEMP_STATE_UNSTABLE:        return "UNSTABLE";
    default:                         return "";
  }
}

static void updateTemperatureStability() {
  const float target = temperatureFinalTarget();
  if (!stabilityTargetKnown) {
    // After boot, the state restored from counters refers to this target.
    stabilityLastTarget = target;
    stabilityTargetKnown = true;
  }
  else if (target != stabilityLastTarget) {
    markTemperatureSetpointChanged(SetPointData.setPointSlowTemp != NOTaTEMP);
  }

  if (ControlData.temperature == NOTaTEMP || target == NOTaTEMP) return;
  const float deviation = fabsf(ControlData.temperature - target);
  if (CountersData.tempState == TEMP_STATE_STABLE) {
    // Leaving the tolerance band loses stability; it must be reached again.
    if (deviation > 3 * FMTOFFSET) {
      CountersData.tempState = TEMP_STATE_UNSTABLE;
      CountersData.tempStableSince = 0;
      writeTempStabilityToNIV();
    }
    return;
  }
  if (deviation > FMTOFFSET) return;

  // Stays pending until NTP is valid; the time recorded is when it was stamped.
  static unsigned long lastNTPCheck = 0;
  if (!MILLISDIFF(lastNTPCheck, 1000)) return;
  lastNTPCheck = millis();
  const unsigned long now = NTPEpoch();
  if (now == 0) return;
  CountersData.tempState = TEMP_STATE_STABLE;
  CountersData.tempStableSince = now;
  writeTempStabilityToNIV();
}

// ===== Time at the set point (temperature triggers) =====
// Counted only without a ramp: the reference is the set point. It is armed
// when there is no ramp (a direct change, or the end of a ramp), on the side
// where the reading is at that moment, and the count starts when the reading
// reaches the set point from that side (at once within one thermometer step).
// Only a real set point change (markTemperatureSetpointChanged) stops it: the
// temperature leaving the set point afterwards does not. Before the first NTP
// sync of a boot it stays pending and the time recorded is when it is stamped
// (IOTK_NTP goes on by millis through network outages after a sync).
static constexpr float TEMP_REACH_STEP = 0.0625f; // DS18B20 step
static bool reachPending = false;

static void resetTemperatureReach() {
  CountersData.tempReachDir = TEMP_REACH_NONE;
  CountersData.tempReachedAt = 0;
  reachPending = false;
}

const char *getTempReachLabel() {
  if (CountersData.tempReachedAt != 0) return "reached";
  if (reachPending) return "reached, no NTP";
  if (CountersData.tempReachDir == TEMP_REACH_NONE)
    return SetPointData.setPointSlowTemp != NOTaTEMP ? "ramp" : "not armed";
  return CountersData.tempReachDir == TEMP_REACH_UP ? "rising to set point" : "falling to set point";
}

static void updateTemperatureReach() {
  if (SetPointData.setPointSlowTemp != NOTaTEMP) {
    // A ramp keeps it disarmed (its start already disarmed it).
    if (CountersData.tempReachDir != TEMP_REACH_NONE || reachPending) {
      resetTemperatureReach();
      writeTempStabilityToNIV();
    }
    return;
  }
  if (CountersData.tempReachedAt != 0) return;
  const float setPoint = SetPointData.setPointTemp;
  const float t = ControlData.temperature;
  bool changed = false;
  if (!reachPending && setPoint != NOTaTEMP && t != NOTaTEMP) {
    if (CountersData.tempReachDir == TEMP_REACH_NONE) {
      CountersData.tempReachDir = t < setPoint ? TEMP_REACH_UP : TEMP_REACH_DOWN;
      changed = true;
    }
    const bool reached = fabsf(t - setPoint) < TEMP_REACH_STEP ||
        (CountersData.tempReachDir == TEMP_REACH_UP ? t >= setPoint : t <= setPoint);
    if (reached) reachPending = true;
  }
  if (reachPending) {
    static unsigned long lastNTPCheck = 0;
    if (MILLISDIFF(lastNTPCheck, 1000)) {
      lastNTPCheck = millis();
      const unsigned long now = NTPEpoch();
      if (now != 0) {
        CountersData.tempReachedAt = now;
        reachPending = false;
        changed = true;
      }
    }
  }
  if (changed) writeTempStabilityToNIV();
}

long int fermenterOnOffCycle(float temperature, byte targetMode) {
  long timeUnit = debugging ? 1000L : 60000L; 

  if (SetPointData.mode==MODE_BREWING_TRANSFERING) // brewing/transfering mode
    return 5*timeUnit;
  else if (SetPointData.mode==MODE_FERMENTING || SetPointData.mode==MODE_CONDITIONING ||
           SetPointData.mode==MODE_MANUAL) { // fermenting mode (manual control: same cycles, no logs)
    const long onTime = lround(coolingCycleMinutes(temperature,
      FMTData.coolingCycle[0].onMinutes, FMTData.coolingCycle[1].onMinutes,
      FMTData.coolingCycle[2].onMinutes) * timeUnit);
    const long offTime = lround(coolingCycleMinutes(temperature,
      FMTData.coolingCycle[0].offMinutes, FMTData.coolingCycle[1].offMinutes,
      FMTData.coolingCycle[2].offMinutes) * timeUnit);
    if (targetMode == FMTCHILL)
      return onTime;

    if (targetMode == FMTHEAT)
      return long(FMTData.heater.onMinutes * timeUnit);

    if (mode == FMTHEAT)
      return long(FMTData.heater.offMinutes * timeUnit);

    return offTime;
  }
  else
    return targetMode == FMTCHILL ? 0 : 24*60*60*1000L;
}

// Fermenting or conditioning with a temperature target and no fermenter
// thermometer (not assigned, or no valid reading for 120 s): the control is
// idle. Signalled by PovotoAlarms.cpp (docs/alarms.md). In debug mode it
// follows the considered temperature: 85 or -127 (debug page) trigger it.
static bool thermometerAlarmActive = false;

bool fermenterThermometerAlarmActive() {
  return thermometerAlarmActive;
}

// Alarm e-mail (PovotoAlarms.cpp).
String describeFermenterThermometer() {
  char id[DALLAS_ADDRESS_TEXT_SIZE];
  formatDallasAddress(FMTData.dallasAddress[DALLAS_ROLE_FERMENTER], id, sizeof(id));
  char text[256];
  snprintf(text, sizeof(text),
           "Fermenter thermometer: %s%s\nDallas reading: %.2f C (offset %+.2f C included)\nConsidered temperature: %.2f C (target %.2f C)\n"
           "Temperature control: idle while the thermometer is missing\n",
           id[0] ? id : "NOT ASSIGNED",
           id[0] && !dallasOnBus(FMTData.dallasAddress[DALLAS_ROLE_FERMENTER]) ? " (not found in last scan)" : "",
           dallasTemperature, dallasMgrOffset(FMTData.dallasAddress[DALLAS_ROLE_FERMENTER]), ControlData.temperature, SetPointData.setPointTemp);
  return String(text);
}

static void fermenterThermometerAlarm() {
  static constexpr unsigned long INVALID_TOLERANCE_MS = 120000UL;
  // A flag, not a 0 sentinel: "now | 1" can be now + 1, and now - (now + 1)
  // wraps to ULONG_MAX, which fired the alarm on the first invalid reading.
  static bool invalid = false;
  static unsigned long invalidSince = 0;
  const unsigned long now = millis();
  // Debug mode: only the considered temperature counts (the debug page value
  // or the fake 18 C), so the alarm is tested by setting 85 or -127 there.
  const float t = debugging ? ControlData.temperature : dallasTemperature;
  const bool valid = isfinite(t) && t != NOTaTEMP && t != 85;
  if (valid) invalid = false;
  else if (!invalid) {
    invalid = true;
    invalidSince = now;
  }
  const bool missing = (!debugging && !dallasRoleAssigned(DALLAS_ROLE_FERMENTER)) ||
      (invalid && now - invalidSince >= INVALID_TOLERANCE_MS);
  const bool controlling = (SetPointData.mode == MODE_FERMENTING || SetPointData.mode == MODE_CONDITIONING ||
                            SetPointData.mode == MODE_MANUAL) &&
      SetPointData.setPointTemp != NOTaTEMP;
  thermometerAlarmActive = controlling && missing;
}

void temperatureControl() {
  static unsigned long int lastRun = 0;
  if (!(MILLISDIFF(lastRun,100))) 
    return;
  lastRun = millis();

  for (ReceivedEnvironmentTemp &slot : receivedEnvironment) {
    if (slot.valid && (unsigned long)(lastRun - slot.millisStamp) >= ENVIRONMENT_TEMP_TIMEOUT_MS) {
      slot.value = NOTaTEMP;
      slot.valid = false;
    }
  }
  dallasSensorsProcess();
  updateEnvironmentTemperatures();

  
  byte newMode = FMTIDLE;  
  bool needsToWriteNIV = false;

  static unsigned long int lastNoTemp = 0;

  if (dallasTemperature == NOTaTEMP || dallasTemperature == 85) {
    if (debugging) {
      if (!debugTemperatureOverride)
        ControlData.temperature = 18;
    }
    else {
      if (lastNoTemp == 0)
        lastNoTemp = millis();
      else if (MILLISDIFF(lastNoTemp,60000L) || millis()<60000L)  // time to ignore invalid temperature
        ControlData.temperature = NOTaTEMP;
    }
  }
  else {
    if (!debugTemperatureOverride)
      ControlData.temperature = dallasTemperature; // offset added by IOTK_DallasMgr
    lastNoTemp = 0;
  }

  if (SetPointData.setPointTemp == 85)
    SetPointData.setPointTemp = NOTaTEMP;
  if (SetPointData.setPointSlowTemp == 85)
    SetPointData.setPointSlowTemp = NOTaTEMP;

  fermenterThermometerAlarm();

  static float lastSlowTarget = NOTaTEMP;
  if (SetPointData.setPointSlowTemp != lastSlowTarget) {
    // A new slow target may be sent together with a new current target.
    // Treat that pair as a new transition instead of a manual cancellation.
    lastTarget = SetPointData.setPointTemp;
    lastTargetChange = 0;
  }
  else if (lastTarget != -999 && SetPointData.setPointTemp != lastTarget && SetPointData.setPointSlowTemp != NOTaTEMP) {
      // A direct target change cancels the transition in progress.
      SetPointData.setPointSlowTemp = NOTaTEMP; // reset slowTarget 
      lastModeChange = 0;
      needsToWriteNIV = true;
  }


  // Process slow target changes. rampStep tells the adaptive control that the
  // target moved by the ramp (estimates kept), not by a direct change.
  bool rampStep = false;
  if (SetPointData.setPointSlowTemp != NOTaTEMP) {
    if (lastTargetChange==0)
      lastTargetChange = millis();
    else {
      if (MILLISDIFF(lastTargetChange,
                      slowTargetIncrementIntervalMs(SetPointData.setPointSlowTempSpeed, 0.1f))) {
        if (SetPointData.setPointSlowTemp<SetPointData.setPointTemp) {
          if (SetPointData.setPointSlowTemp < SetPointData.setPointTemp-0.1)
            SetPointData.setPointTemp = SetPointData.setPointTemp-0.1;
          else {
            SetPointData.setPointTemp = SetPointData.setPointSlowTemp;
            SetPointData.setPointSlowTemp = NOTaTEMP;
          }
          lastTargetChange = millis();
          rampStep = true;
        }
        else if (SetPointData.setPointSlowTemp > SetPointData.setPointTemp) {
          if (SetPointData.setPointSlowTemp > SetPointData.setPointTemp+0.1)
            SetPointData.setPointTemp = SetPointData.setPointTemp + 0.1;
          else {
            SetPointData.setPointTemp = SetPointData.setPointSlowTemp;
            SetPointData.setPointSlowTemp = NOTaTEMP;
          }
          lastTargetChange = millis();
          rampStep = true;
        }

        needsToWriteNIV = true;
      }
    }
  }
  else
    lastTargetChange = 0;

  lastTarget = SetPointData.setPointTemp;
  lastSlowTarget = SetPointData.setPointSlowTemp;

  // After slow-target processing, so a direct change that cancels a ramp is
  // seen with its final value.
  updateTemperatureStability();
  updateTemperatureReach();


  // Ramps included: the learned deltas follow the moving target.
  const bool adaptiveAllowed =
      (SetPointData.mode == MODE_FERMENTING || SetPointData.mode == MODE_CONDITIONING ||
       SetPointData.mode == MODE_MANUAL) && SetPointData.setPointTemp != NOTaTEMP;
  // Overrides and debug suspend the adaptive control; the estimates are kept.
  const bool adaptiveSuspended = debugging || debugTemperatureOverride ||
      ControlData.chillerOverride != 0 || ControlData.heaterOverride != 0;
  const bool adaptiveSensorValid = isfinite(dallasTemperature) && dallasTemperature != NOTaTEMP &&
      dallasTemperature != 85 && dallasTemperature != -127;
  const auto relayState = digitalRead(PINHEATER) ? AdaptiveTemperature::Heating :
      digitalRead(PINCHILLER) ? AdaptiveTemperature::Cooling : AdaptiveTemperature::Idle;
  adaptiveTemperature.observe(millis(), ControlData.temperature, SetPointData.setPointTemp,
      FMTData.adaptiveTemperature, adaptiveAllowed, relayState, interruptedCooling,
      adaptiveSuspended, adaptiveSensorValid, SetPointData.setPointSlowTemp != NOTaTEMP, rampStep,
      adaptiveAmbient());
  updateTemperatureLearning(adaptiveTemperature, FMTData.adaptiveTemperature && adaptiveAllowed,
      adaptiveSuspended, adaptiveSensorValid, relayState, interruptedCooling, rampStep);
  bool anticipatedStop = false;
  lastChillOn = lastChillOff = lastLegacyOn = lastLegacyOff = NAN;
  lastHeatBlocked = false;
  newMode = mode;

  if (ControlData.temperature == NOTaTEMP || SetPointData.setPointTemp == NOTaTEMP) {
    newMode = FMTIDLE;
    interruptedCooling = false;
    interruptedHeating = false;
  }
  else {
    // Symmetric band at every target (it used to cut at the target up to 6 C,
    // a rough allowance for the inertia the adaptive control now learns).
    float minTarget = SetPointData.setPointTemp - FMTOFFSET;
    float maxTarget = SetPointData.setPointTemp + FMTOFFSET;
    if ((mode==FMTCHILL) && millis()-lastModeChange > 5*60000L && ControlData.temperature > 8) /*** constantes ****/
      minTarget += 0.1; // reduce histeresis 


    // in slow temperature target transictions, accept twice the offset to postpone action
    if (SetPointData.setPointSlowTemp != NOTaTEMP && ControlData.temperature < SetPointData.setPointSlowTemp)
      maxTarget += FMTOFFSET; 
    if (SetPointData.setPointSlowTemp != NOTaTEMP && ControlData.temperature > SetPointData.setPointSlowTemp)
      minTarget -= FMTOFFSET;
    
    const float adaptiveUpper = FMTData.adaptiveTemperature
        ? adaptiveTemperature.onThreshold(maxTarget, minTarget) : maxTarget;
    const float adaptiveLower = FMTData.adaptiveTemperature
        ? adaptiveTemperature.offThreshold(minTarget, maxTarget) : minTarget;
    lastChillOn = adaptiveUpper; lastChillOff = adaptiveLower;
    lastLegacyOn = maxTarget; lastLegacyOff = minTarget;
    switch (mode) {
      case FMTIDLE: {
        // A paused cooling resumes only above the middle of the band in use: a
        // temperature already settled near the cut waits for a normal start
        // (no relay blip from one-step flicker, no start just to reach the cut).
        if (ControlData.temperature > adaptiveUpper  ||
            (ControlData.temperature > 0.5f * (adaptiveUpper + adaptiveLower) && interruptedCooling)) {
          if (!millisOverflowWindow && MILLISPAST(nextModeChange)) {
            newMode = FMTCHILL;
          }
        }
        // Avoid switching rapidly from cooling to heating: after a short idle
        // period require a 3*OFFSET drop. Relax this linearly to 2*OFFSET over
        // twenty minutes of idle time: the valley after a cut at target-OFFSET
        // goes below target-OFFSET.
        constexpr unsigned long shortIdleMs = 5UL * 60000UL;
        constexpr unsigned long longIdleMs = 20UL * 60000UL;
        const unsigned long idleElapsedMs = millis() - lastModeChange;
        float heatRestartAlpha = 2.0f;
        if (idleElapsedMs <= shortIdleMs) {
          heatRestartAlpha = 3.0f;
        } else if (idleElapsedMs < longIdleMs) {
          const float progress = float(idleElapsedMs - shortIdleMs) /
              float(longIdleMs - shortIdleMs);
          heatRestartAlpha = 3.0f - progress;
        }
        const float heatRestartThreshold = SetPointData.setPointTemp -
            heatRestartAlpha * FMTOFFSET;
        const bool heatRequested = newMode != FMTCHILL && FMTData.heater.enabled &&
            ControlData.temperature < heatRestartThreshold &&
            (lastModeChange == 0 || (!millisOverflowWindow && MILLISPAST(nextModeChange)));
        const bool heatAllowed = !FMTData.adaptiveTemperature ||
            adaptiveTemperature.allowHeat(millis(), ControlData.temperature, SetPointData.setPointTemp);
        lastHeatBlocked = heatRequested && !heatAllowed;
        if (heatRequested && heatAllowed) newMode = FMTHEAT;
      break;
      }

      case FMTCHILL: 
        if (FMTData.adaptiveTemperature
                ? adaptiveTemperature.cutReached(millis(), ControlData.temperature, minTarget, maxTarget)
                : ControlData.temperature <= adaptiveLower) {
          anticipatedStop = ControlData.temperature > minTarget;
          newMode = FMTIDLE;
          interruptedCooling = false;
        }
        // On time recalculated at the current temperature: a run that cools
        // into the colder rows ends with their shorter limit.
        else if (millis() - lastModeChange >=
                 (unsigned long)fermenterOnOffCycle(ControlData.temperature, FMTCHILL)) {
          newMode = FMTIDLE;
          interruptedCooling = true;
        }
        break;

      case FMTHEAT:
        if (ControlData.temperature >= SetPointData.setPointTemp) {
          newMode = FMTIDLE;
          interruptedHeating = false;
        }
        else if (!millisOverflowWindow && MILLISPAST(nextModeChange)) {
          newMode = FMTIDLE;
          interruptedHeating = true;
        }
        break;
    }
  }
    
  if (!FMTData.heater.enabled) {
    if (newMode == FMTHEAT) newMode = FMTIDLE;
    interruptedHeating = false;
  }

  if (newMode != mode) {
    if (mode == FMTCHILL && newMode == FMTIDLE)
      adaptiveTemperature.coolingStopped(millis(), anticipatedStop);
    ;Serial.print(millis()); Serial.print(": Mode change from "); Serial.print(mode==FMTIDLE ? "IDLE" : (mode==FMTCHILL ? "CHILL" : "HEAT")); Serial.print(" to "); Serial.println(newMode==FMTIDLE ? "IDLE" : (newMode==FMTCHILL ? "CHILL" : "HEAT"));
    if (newMode == FMTCHILL || newMode == FMTHEAT) {
      interruptedCooling = false;
      interruptedHeating = false;
    }

    lastModeChange = millis();
    // Calculate the rest time while mode still identifies the cycle just ended.
    nextModeChange = millis() + fermenterOnOffCycle(ControlData.temperature,newMode);
    mode = newMode;
    if (nextModeChange < lastModeChange)  // overflow in millis()
      millisOverflowWindow = true;
    else
      millisOverflowWindow = false;
  }

  if (mode == FMTIDLE) {
    if (interruptedCooling && restPending())
      ChillHeatMode = FMTCHILL;
    else if (interruptedHeating && restPending())
      ChillHeatMode = FMTHEAT;
    else
      ChillHeatMode = FMTIDLE;
  }
  else {
    ChillHeatMode = mode;
  }

  // interval control
  byte actualMode = newMode;
  long int actualMaxTime;
  long int offsetTime;

  switch (actualMode) {    
    case FMTCHILL:
      chillControl = millis()>30000; // only if it's been more than 30s since povoto is on, to avoid stressing chiller during maintenance
      heatControl = false;
    break;

    case FMTHEAT:
      chillControl = false;
      heatControl = true;
      break;
  
    case FMTIDLE:
    default:
      chillControl = false;
      heatControl = false;
      break;
  }

  if (needsToWriteNIV) {
    writeSetPointDataToNIV();
  }

  if (ControlData.chillerOverride == 1)
    chillControl = true;
  else if (ControlData.chillerOverride == 2)
    chillControl = false;
  else if (SetPointData.mode == MODE_OFF)
    chillControl = false; 
  if (ControlData.heaterOverride == 1)
    heatControl = true;
  else if (ControlData.heaterOverride == 2)
    heatControl = false;
  else if (SetPointData.mode == MODE_OFF)
    heatControl = false; 

  if (!FMTData.heater.enabled) {
    heatControl = false;
    // Disable immediately, even during the pressure-noise window.
    digitalWrite(PINHEATER, LOW);
    digitalWrite(PINLEDHEATER, LOW);
  }

  updateCountersTimes(chillControl, heatControl);

  
  if (!inPressureNoiseWindow()) {
    digitalWrite(PINCHILLER, chillControl);
    digitalWrite(PINHEATER, heatControl);

    // The blink means a cycle waiting for its rest time. In OFF the outputs are
    // forced off and nothing waits, so the blink is suppressed (the cycle state
    // is untouched).
    const bool blinkAllowed = SetPointData.mode != MODE_OFF && restPending();
    if (chillControl)
      digitalWrite(PINLEDCHILLER, HIGH);
    else if (interruptedCooling && blinkAllowed)
      digitalWrite(PINLEDCHILLER, (millis() % 500) < 50);
    else
      digitalWrite(PINLEDCHILLER, LOW);

    if (heatControl)
      digitalWrite(PINLEDHEATER, HIGH);
    else if (interruptedHeating && blinkAllowed)
      digitalWrite(PINLEDHEATER, (millis() % 500) < 50);
    else
      digitalWrite(PINLEDHEATER, LOW);
  }
}

TemperatureControlLogData getTemperatureControlLogData() {
  const bool enabled = FMTData.adaptiveTemperature;
  const bool debug = debugging || debugTemperatureOverride;
  const bool active = enabled && !debug && adaptiveTemperature.active();
  const char *state = !enabled ? "disabled" : debug ? "debug" :
      adaptiveTemperature.paused() ? "paused" : !active ? "waiting" :
      adaptiveTemperature.learning() ? "learning" : "regulating";
  static char stateText[32]; // the Cold log is the only caller
  snprintf(stateText, sizeof(stateText), "%s%s", state,
           enabled && !debug && lastHeatBlocked ? ", heat blocked" : "");
  return {
    stateText,
    active && adaptiveTemperature.dropSamples() ? adaptiveTemperature.drop() : NAN,
    active && adaptiveTemperature.riseSamples() ? adaptiveTemperature.rise() : NAN,
    active ? adaptiveTemperature.center() : NAN,
    lastChillOn, lastChillOff, lastLegacyOn, lastLegacyOff,
    active ? int(adaptiveTemperature.dropSamples()) : 0,
    active ? int(adaptiveTemperature.riseSamples()) : 0,
    AdaptiveTemperature::valleyName(adaptiveTemperature.valley())
  };
}

// "never" or the age of a millis stamp, for the reset/interruption lines.
static const char *eventAge(char *out, size_t size, unsigned count, uint32_t at) {
  if (!count) return "never";
  const unsigned long seconds = (millis() - at) / 1000UL;
  if (seconds < 120) snprintf(out, size, "%lu s ago", seconds);
  else if (seconds < 7200) snprintf(out, size, "%lu min ago", seconds / 60);
  else snprintf(out, size, "%lu h ago", seconds / 3600);
  return out;
}

void getAdaptiveTemperatureStatus(char *out, size_t size) {
  const AdaptiveTemperature::Events &events = adaptiveTemperature.events();
  char resetAge[16], breakAge[16];
  snprintf(out, size,
      "Adaptive hysteresis control: %s\nState: %s\nLearning storage: %s\n"
      "Learned residual drop: %.3f C (%u observations)\n"
      "Learned startup rise: %.3f C (%u observations)\n"
      "Center correction: %.3f C\nTrend: %s (%.4f C/min)\n"
      "Learning discarded: %u times (last: %s, %s)\n"
      "Observations interrupted, estimates kept: %u times (last: %s, %s)\n"
      "Last valley: %s; late valleys (after %u min): %u learned, %u refused\n"
      "A direct target change keeps only the drop. Existing cooling cutoffs and rest times remain limits.\n",
      FMTData.adaptiveTemperature ? "enabled" : "disabled",
      debugging || debugTemperatureOverride ? "suspended (debug)" :
          adaptiveTemperature.paused() ? "paused (estimates kept)" :
          adaptiveTemperature.active() ? (adaptiveTemperature.learning() ? "learning" : "regulating") : "waiting",
      temperatureLearningStorageStatus(),
      adaptiveTemperature.drop(), unsigned(adaptiveTemperature.dropSamples()),
      adaptiveTemperature.rise(), unsigned(adaptiveTemperature.riseSamples()), adaptiveTemperature.center(),
      adaptiveTemperature.trendKnown() ? "confirmed" : "unknown", adaptiveTemperature.velocity(),
      unsigned(events.resets), AdaptiveTemperature::resetName(events.lastReset),
      eventAge(resetAge, sizeof(resetAge), events.resets, events.resetAt),
      unsigned(events.breaks), AdaptiveTemperature::breakName(events.lastBreak),
      eventAge(breakAge, sizeof(breakAge), events.breaks, events.breakAt),
      adaptiveTemperature.valley() == AdaptiveTemperature::Valley::None ? "-"
          : AdaptiveTemperature::valleyName(adaptiveTemperature.valley()),
      unsigned(AdaptiveTemperature::EarlyValleyMs / 60000u),
      unsigned(events.lateLearned), unsigned(events.lateRefused));
}

char *getTemperatureControlStatus(char *st) {
  const float chillerOnMinutes = coolingCycleMinutes(
    ControlData.temperature,
    FMTData.coolingCycle[0].onMinutes, FMTData.coolingCycle[1].onMinutes,
    FMTData.coolingCycle[2].onMinutes);
  const float chillerOffMinutes = coolingCycleMinutes(
    ControlData.temperature,
    FMTData.coolingCycle[0].offMinutes, FMTData.coolingCycle[1].offMinutes,
    FMTData.coolingCycle[2].offMinutes);

  const char *dallasPowerMode = Dallas.isParasitePowerMode()
      ? "parasitic"
      : "non-parasitic";

  char buf[2048];  
    sprintf(buf, "<br>-------TEMPERATURE CONTROL<br>Dallas sensor: %s<br>Dallas power mode: %s<br>Temperature: %.2f C (offset %+.2f C)<br>Environment Temp: %.2f C (%s)<br>Target temp: %.2f C<br>Mode: %s<br>Chill: %s<br>Resume at band middle: %s<br>Heat: %s<br>Interrupted heating: %s<br>Total chill time: %ld s<br>Total heat time: %ld s<br>",
          (dallasTemperature == NOTaTEMP || dallasTemperature == 85) ? "NOT DETECTED" : "OK",
          dallasPowerMode,
          ControlData.temperature, dallasMgrOffset(FMTData.dallasAddress[DALLAS_ROLE_FERMENTER]),
          environmentTemp, environmentTempSource(),
          SetPointData.setPointTemp,
          getTemperatureModeLabel(),
          chillControl ? "ON" : "OFF",
          interruptedCooling ? "YES" : "NO",
          heatControl ? "ON" : "OFF",
          interruptedHeating ? "YES" : "NO",
          CountersData.totalChillTime,
          CountersData.totalHeatTime);
  strnncat(st,buf,2048);

  // Each Dallas role, then the sensors of the last scan without a role
  // (docs/thermometers.md).
  static const char *const roleNames[DALLAS_ROLE_COUNT] = {"fermenter", "environment", "headspace"};
  static const char *const unassignedNotes[DALLAS_ROLE_COUNT] = {
    "temperature control idle", "using the ESP-NOW broadcast", "gas = fermenter"};
  char id[DALLAS_ADDRESS_TEXT_SIZE];
  for (uint8_t r = 0; r < DALLAS_ROLE_COUNT; ++r) {
    if (!dallasRoleAssigned(r)) {
      snprintf(buf, sizeof(buf), "Dallas %s: not assigned (%s)<br>", roleNames[r], unassignedNotes[r]);
    } else {
      const float t = dallasRoleTemperature(r);
      const bool valid = isfinite(t) && t != NOTaTEMP && t != 85.0f;
      formatDallasAddress(FMTData.dallasAddress[r], id, sizeof(id));
      snprintf(buf, sizeof(buf), "Dallas %s: %s %s %.2f C%s<br>", roleNames[r], id,
               valid ? "OK" : "NO READING", t,
               dallasOnBus(FMTData.dallasAddress[r]) ? "" : " (not found in last scan)");
    }
    strnncat(st, buf, 2048);
  }
  snprintf(buf, sizeof(buf), "Gas temperature: %.2f C (%s); fermenter thermometer alarm: %s<br>",
           gasTemperature(), gasTemperatureSource(), thermometerAlarmActive ? "ACTIVE" : "off");
  strnncat(st, buf, 2048);
  dallasFaultStatus(buf, sizeof(buf));
  strnncat(st, buf, 2048);
  DallasScanEntry scan[DALLAS_SCAN_MAX];
  const uint8_t scanned = getDallasScan(scan, DALLAS_SCAN_MAX);
  snprintf(buf, sizeof(buf), "Dallas bus: %u sensor(s) in last scan<br>", scanned);
  strnncat(st, buf, 2048);
  for (uint8_t i = 0; i < scanned; ++i) {
    bool hasRole = false;
    for (uint8_t r = 0; r < DALLAS_ROLE_COUNT; ++r)
      hasRole = hasRole || memcmp(FMTData.dallasAddress[r], scan[i].address, 8) == 0;
    if (hasRole) continue;
    formatDallasAddress(scan[i].address, id, sizeof(id));
    snprintf(buf, sizeof(buf), "Dallas no role: %s %.2f C (last scan)<br>", id, scan[i].temperature);
    strnncat(st, buf, 2048);
  }

  snprintf(buf, sizeof(buf),
           "Calculated cycle times at %.2f C: Chiller on: %.2f min; Chiller off: %.2f min; Heater on: %.2f min; Heater off: %.2f min<br>",
           ControlData.temperature, chillerOnMinutes, chillerOffMinutes,
           FMTData.heater.onMinutes, FMTData.heater.offMinutes);
  strnncat(st, buf, 2048);

  //ionclua todas as variáveis declaradas no // FMT control variables
  sprintf(buf, "Last Target: %.2f C<br>Last Target Change: %lu<br>Last Mode Change: %lu (%ld sec. ago)<br>Next Mode Change: %lu (in %ld sec.)<br>",
          lastTarget,
          lastTargetChange, 
          lastModeChange, (long int) (millis() - lastModeChange)/1000,
          nextModeChange, (long int) (nextModeChange- millis())/1000);
  strnncat(st,buf,2048);
  return st;
}


