#ifndef VENTING_TEST_H
#define VENTING_TEST_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include "VentModel.h"

// Venting test (docs/venting-test.md): the empty fermenter, with air, vented
// through the valve for alternating durations at pressure levels, in two stages
// from ~2.0 bar (the operator pressurizes again between them); the real opening
// time of each release is measured. The fits give the flow curve of the valve and
// its outlet (k, beta), its dispersion and the drift, and the table of the post-relief
// exponent phi: nodes of phi openings (8 s, each after 7 min of settling) at the pressures
// of the fermentation set points. The last 50 tests are kept in the data filesystem with
// their raw releases.

constexpr uint8_t VENTING_LABEL_COUNT = 5;
const char *ventingTestLabelName(uint8_t label); // as-is, muffler-cleaned, ...

struct VentingTestSummary {
  bool available;        // a finished test (the newest of the history)
  uint32_t epoch;
  uint16_t batch;
  uint8_t label;
  bool co2;
  float volume;          // L
  float patm;            // bar
  uint8_t patmSource;    // PATM_SOURCE_*
  float ambientC, fermenterC;
  uint8_t releases;      // used in the fit
  bool fitted;
  VentModel::Curve curve;
  float shapeRmsPercent; // relative residuals of the releases >= 4 s (information)
  float chiSquare;       // reduced chi-square: residuals / expected error of each reading (~1; above 3: shape, settling or drift off)
  float chiSquareWhite;  // the same with the noise of the 10 s means only (the chi-square before 03/11/2026)
  float driftPercent;    // flow of the last minus the first 2-s release of each level, mean
  float driftSePercent;  // its standard error (reading noise of the short releases)
  float vsReference[3];  // flow / reference flow - 1 at 1.8, 1.2, 0.8 bar (NAN = no reference)
  float vsSaved[3];      // the same against the saved curve
  bool phiFitted;        // phi table of the test (docs/venting-test.md, section 8)
  VentModel::PhiTable phi;
  uint8_t skippedExtras; // extra openings left out to keep above the next level
  uint8_t skippedPhi;    // phi openings left out to keep above the next level
  uint8_t stages;        // stages run (1 or 2)
};

// stage2Only: starts at the second stage (15 min settling, then the 1.9 bar node and its levels), for when the
// first one ran in another test.
bool startVentingTest(uint8_t label, bool co2, float volume, bool stage2Only, char *reason, size_t reasonSize);
void abortVentingTest();
// Between the stages: true while the test waits for the operator to pressurize again.
bool ventingTestAwaitingRefill();
// Web task: starts the second stage (pressure at least 0.95 bar); false with the reason otherwise.
bool continueVentingTest(char *reason, size_t reasonSize);
bool ventingTestActive();
// The phi nodes and the measured phi per level and opening of test `index` (HTML; empty when unavailable).
String ventingTestPhiTableHtml(uint8_t index);
// One line: the nodes "P_close:phi" of a phi table, "none" without a valid one.
String phiTableText(const VentModel::PhiTable &t);
void processVentingTest();       // pressureControl(), main loop
String ventingTestProgressText(); // one line, for the page
float ventingTestNodeStart();       // start pressure of a test: the 1.9 bar node's, at most 2.00 (NAN without a curve)
float ventingTestStartStepMargin(); // above the node start by more than this: a step to it first
// index 0 = newest test of the history.
bool getVentingTestSummary(uint8_t index, VentingTestSummary &out);
uint8_t ventingTestHistoryCount();
uint8_t defaultVentingTestLabel(); // after-cleaning-cycle after a cleaning cycle
// Saves the curve of a test of the history as the flow curve or as the reference.
bool saveVentingTestCurve(uint8_t index, bool reference, char *reason, size_t reasonSize);
void handleVentingTestCSV(AsyncWebServerRequest *request); // /calibration/venting.csv?test=N|all

#endif
