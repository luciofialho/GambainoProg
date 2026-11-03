#ifndef SG_READINGS_H
#define SG_READINGS_H

#include <Arduino.h>
#include "PovotoData.h"

class AsyncWebServerRequest;

// SG readings (docs/sg-readings.md): a measured, degassed SG sets the CO2
// adjustment of the batch, added to the produced CO2 the SG is computed from.
// The adjustment x the beer volume (mol).
float sgAdjustmentMols();
// loop(): applies a reading registered by the page.
void sgReadingsLoop();

// Graphs: the drop from the OG is rescaled up to each reading by that
// reading's factor (docs/sg-readings.md, "Gráficos").
struct GraphHistoryPoint;
struct GraphSGCorrection {
  float og;
  uint8_t count;
  uint32_t epoch[SG_READINGS_MAX];   // a point up to this time takes the factor
  float factor[SG_READINGS_MAX];     // (OG - SG measured) / (OG - SG before)
};
// Factor of one reading, or 1 when it cannot be computed.
float sgReadingFactor(float og, float sgMeasured, float sgBefore);
GraphSGCorrection graphSGCorrection();
// Corrected SG and ABV of a stored point (unchanged when not applicable).
void graphApplySGCorrection(GraphHistoryPoint &point, const GraphSGCorrection &correction);

void handleSGPage(AsyncWebServerRequest *request);
void handleSGAdd(AsyncWebServerRequest *request);

#endif // SG_READINGS_H
