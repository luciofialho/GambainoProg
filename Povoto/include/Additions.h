#ifndef ADDITIONS_H
#define ADDITIONS_H

#include <Arduino.h>

class AsyncWebServerRequest;

// [ADDITIONS] Material additions: what entered the fermenter (volume, extract,
// ethanol) and the mass balance of the batch (docs/additions.md).
constexpr uint8_t ADDITION_FORM_MASS = 0;   // mass + type
constexpr uint8_t ADDITION_FORM_LIQUID = 1; // liquid with its gravity
constexpr uint8_t ADDITION_FORM_VOLUME = 2; // volume only, no extract (water, spirit)
constexpr uint8_t ADDITION_TYPE_SUCROSE = 0;
constexpr uint8_t ADDITION_TYPE_DEXTROSE = 1; // monohydrate
constexpr uint8_t ADDITION_TYPE_HONEY = 2;
constexpr uint8_t ADDITION_TYPE_DME = 3;
constexpr uint8_t ADDITION_TYPE_OTHER = 4;    // water, wort, juice, spirit...
constexpr uint8_t ADDITION_TYPE_COUNT = 5;

// Specific gravity 20/20 of water-ethanol with ethanol mass fraction w (OIML R 22).
float waterEthanolSG(float massFraction);
// Original extract (P) of the current mixture: E = E0(OG) * D + A inverted.
float equivalentOriginalPlato();
// CO2 credited to the produced-CO2 integral (mol per liter): the added sugar ferments first.
void additionsCreditCO2(double co2MolsPerLiter);
// startLiquidTask(): the beer volume before the addition.
void additionsLiquidTaskStarted();
// loop(): applies a registration or an undo requested by the page.
void additionsLoop();

struct AdditionsTotals {
  uint8_t count;
  float volumeL;
  float extractG;
  float ethanolG;
  float oeEq;        // P
  float addedPlato;  // OE_eq - OE(OG)
};
AdditionsTotals additionsTotals();
// Volume added in the batch (L), as dumpedVolume for the Dump tasks.
float additionsVolumeL();

void handleAdditionsPage(AsyncWebServerRequest *request);
void handleAdditionsAdd(AsyncWebServerRequest *request);
void handleAdditionsUndo(AsyncWebServerRequest *request);

#endif // ADDITIONS_H
