#ifndef FEEDBACK_H
#define FEEDBACK_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

// Calibration Feedback tab (docs/feedback.md): values measured during the batch, read only,
// with a "Use" button for the nucleation window. The polytropic exponent measured after each vent is shown
// next to the one the venting test predicts (phi(P, t)), per pressure band, as a diagnostic only. Nothing is
// applied automatically. Persisted in NVS (pvt_feedback) once per hour, at an OTA start and on a new batch.

// One vent, from processPressure() (Fermenting and the other modes except Conditioning).
struct FeedbackVent {
  uint32_t reliefNumber;   // CountersData.totalReliefCount after the vent
  float pOnGauge;          // bar: P_on extrapolated (measured when there is no rise reference)
  float pAfterGauge;       // bar: settled pressure after the vent (NAN = unknown)
  float gasKelvin;
  bool counted;            // Fermenting, outside task windows, with effect
  bool ratioEvaluated;     // the vent check applied: ratio is meaningful
  float ratio;             // fermenter side / flow
  float apparentHeadspace; // L
};
void feedbackVent(const FeedbackVent &vent);
// Apparent headspace per pressure band: the dump shifts it by its dH, a Liquid task or an addition clears it.
void feedbackHeadspaceShift(float deltaL);
void feedbackHeadspaceClear();
// Polytropic exponent of relief sourceRelief, estimated when the next one opens, with the exponent the venting
// test predicted for that vent (NAN = reserve in use) and its pressure at opening (gauge bar).
void feedbackExponent(float exponent, float rmseBar, uint32_t sourceRelief, float predicted, float pOnGauge);
void processFeedback(); // pressureControl(), main loop
void feedbackResetForNewBatch();
bool readFeedbackFromNIV();
bool writeFeedbackToNIV();
void feedbackFactoryReset(); // RAM only: the namespace is cleared by the caller
String feedbackTabHtml();
void handleFeedbackUseNucleation(AsyncWebServerRequest *request); // POST /calibration/feedback/nucleation

#endif
