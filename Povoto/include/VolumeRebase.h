#ifndef VOLUME_REBASE_H
#define VOLUME_REBASE_H

#include <Arduino.h>

class AsyncWebServerRequest;

// Reference beer volume V_ref and its manual rebase (docs/volume-rebase.md). The suggested volume
// is FMTVolume minus the mean apparent headspace of the vents of a window at a stable pressure,
// without tasks and without air; the rebase sets V_ref to it and rescales the batch's CO2 per liter.

// Criteria of the suggested volume.
constexpr float REBASE_MIN_HOURS = 6.0f;      // first to last vent of the window
constexpr float REBASE_MAX_SLOPE = 0.03f;     // L/h, and the 95% interval must contain zero
constexpr float REBASE_MAX_SLOPE_SE = 0.05f;  // L/h
constexpr float REBASE_MAX_MEAN_SE = 0.3f;    // L, from the hourly means
constexpr float REBASE_MAX_AIR = 0.01f;       // air fraction of the vents
constexpr float REBASE_FLOW_ERROR = 0.03f;    // the flow error of the sensitivity shown on the page

struct VolumeSuggestion {
  bool available;        // a window with at least 3 vents
  bool ok;               // every criterion met: the rebase can be applied
  const char *reason;    // the first criterion not met ("" when ok)
  float headspaceMean;   // mean of the hourly means (L)
  float headspaceSE;     // standard error of that mean (L), NAN with one hour
  float slope;           // least squares over the vents (L/h)
  float slopeSE;
  float pressure;        // mean gauge pressure of the vents (bar)
  float setPoint;        // pressure set point of the window (bar)
  float airFraction;     // of the last vent
  float windowHours;     // first to last vent
  uint32_t windowStart;  // epoch of the first vent
  uint16_t vents;
  uint8_t hours;         // hours with vents
  float volume;          // FMTVolume - headspaceMean
};

// The window restarts (dump, task, addition, set point change, new batch, ...).
void volumeSuggestionClear(const char *reason);
// A vent that fed the 24-h headspace average (PressureControl.cpp): its apparent headspace, the
// pressure at opening (gauge) and its air fraction. Vents out of the conditions restart the window.
void volumeSuggestionAddVent(float headspace, float pressureGauge, float airFraction);
VolumeSuggestion getVolumeSuggestion();

// Batch page: the typed initial beer volume changed after V_ref was fixed; V_ref moves by the same
// amount in the next loop (a rebase of origin "typed").
void volumeRebaseTyped(float oldInitialL, float newInitialL);
// loop(): applies the rebase asked by a page.
void volumeRebaseLoop();

// One line of /getstatus.
String volumeRebaseStatusLine();
void handleVolumePage(AsyncWebServerRequest *request);
// POST /volume/rebase: applies the suggested volume when every criterion is met.
void handleVolumeRebase(AsyncWebServerRequest *request);

#endif // VOLUME_REBASE_H
