#ifndef SG_READINGS_H
#define SG_READINGS_H

#include <Arduino.h>

class AsyncWebServerRequest;

// SG readings (docs/sg-readings.md): a measured, degassed SG sets the CO2
// adjustment of the batch, added to the produced CO2 the SG is computed from.
// The adjustment x the beer volume (mol).
float sgAdjustmentMols();
// loop(): applies a reading registered by the page.
void sgReadingsLoop();

// Graphs: the SG and ABV lines are rescaled up to the last reading by the
// flowLevelFactor candidate (docs/sg-readings.md, "Gráficos").
struct GraphHistoryPoint;
struct GraphSGCorrection {
  bool active;
  uint32_t untilEpoch;   // the last reading; later points are as stored
  float scale;           // candidate / configured factor - 1
  float sgPerMol;        // dSG/dP at the current state (per mol/L)
  float abvPerMol;       // dABV/dP
};
GraphSGCorrection graphSGCorrection();
// Corrected SG and ABV of a stored point (unchanged when not applicable).
void graphApplySGCorrection(GraphHistoryPoint &point, const GraphSGCorrection &correction);

void handleSGPage(AsyncWebServerRequest *request);
void handleSGAdd(AsyncWebServerRequest *request);

#endif // SG_READINGS_H
