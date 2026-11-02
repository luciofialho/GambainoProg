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

void handleSGPage(AsyncWebServerRequest *request);
void handleSGAdd(AsyncWebServerRequest *request);

#endif // SG_READINGS_H
