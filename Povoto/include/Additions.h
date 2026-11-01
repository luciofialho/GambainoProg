#ifndef ADDITIONS_H
#define ADDITIONS_H

#include <Arduino.h>

class AsyncWebServerRequest;

// [ADDITIONS] Material additions: what entered the fermenter (volume, extract,
// ethanol) and the mass balance of the batch (docs/additions.md).
// Materials (AdditionEntry_t.material; the numbers are stored, append only).
constexpr uint8_t ADDITION_SUCROSE = 0;      // also candi sugar (solid)
constexpr uint8_t ADDITION_DEXTROSE = 1;     // monohydrate
constexpr uint8_t ADDITION_DME = 2;
constexpr uint8_t ADDITION_LACTOSE = 3;      // monohydrate; does not ferment
constexpr uint8_t ADDITION_MALTODEXTRIN = 4;
constexpr uint8_t ADDITION_HONEY = 5;
constexpr uint8_t ADDITION_CANDI_SYRUP = 6;
constexpr uint8_t ADDITION_LME = 7;
constexpr uint8_t ADDITION_MAPLE_SYRUP = 8;
constexpr uint8_t ADDITION_SYRUP = 9;        // other syrup
constexpr uint8_t ADDITION_FRUIT = 10;       // whole, puree, concentrate
constexpr uint8_t ADDITION_WORT = 11;
constexpr uint8_t ADDITION_JUICE = 12;       // juice or other fermentable liquid
constexpr uint8_t ADDITION_TINCTURE = 13;    // tincture or spirit
constexpr uint8_t ADDITION_BLEND = 14;       // beer, wine or cider
constexpr uint8_t ADDITION_WATER = 15;
constexpr uint8_t ADDITION_OTHER = 16;
constexpr uint8_t ADDITION_MATERIAL_COUNT = 17;

// Specific gravity 20/20 of water-ethanol with ethanol mass fraction w (OIML R 22).
float waterEthanolSG(float massFraction);
// Original extract (P) of a mixture: E = E0(OG) * D + A inverted.
float equivalentOriginalPlatoOf(double dilution, double addedExtractPerLiterG);
// The same for the current state.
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
void handleAdditionsPreview(AsyncWebServerRequest *request);
void handleAdditionsAdd(AsyncWebServerRequest *request);
void handleAdditionsUndo(AsyncWebServerRequest *request);

#endif // ADDITIONS_H
