#ifndef PRESSURECONTROL_H
#define PRESSURECONTROL_H

#include <Arduino.h>
#include "NucleationEstimate.h"
#include <ESPAsyncWebServer.h>

// Size of the buffer passed to getPressureControlStatus(). Worst case of the
// section (all branches, widest values) is about 3.1 KB; keep a margin.
constexpr size_t PRESSURE_STATUS_SIZE = 4096;

// Schedules one vent (docs/vent.md); the loop opens and closes the valve.
void pressureRelief();
void pressureControl();
struct DissolvedCO2LogData {
  const char *mode;
  const char *criteriaState;
  float calculationPressure;
  float equilibriumMols;
  float gasRate; // gas-phase CO2 rate, g/L/d (NAN = no decision)
};
DissolvedCO2LogData getDissolvedCO2LogData();
// Dissolved-CO2 state (docs/dissolved-co2.md).
void notifyFermentablesAdded();
void resetCO2DissolvedStateForNewBatch();
void scaleDissolvedCO2ForBeerVolume(float volumeBefore, float volumeAfter);
// Dump and Gas windows in the produced-CO2 integral (docs/dissolved-co2.md, section 4).
// Right before taskWindowType changes: samples at once, closing the window
// of a Dump/Gas or counting what came before one.
void co2ProducedTaskChange(byte nextType);
// Total change not counted in the current Dump/Gas window, mol (NAN outside one).
double co2WindowNotCountedSoFarMols();
// Nucleation window estimate (docs/dissolved-co2.md, section 8): line of the gas-phase CO2
// over the CO2 buffer (main loop only), and the dissolved CO2 that the half-life model took
// out during hopping tasks (running total). taskSeen / lastTaskMs: the last sample with a task
// (rest window included); one after the first sample of the buffer spoils the line.
Nucleation::Reference nucleationFitReference(uint32_t nowMs, bool taskSeen, uint32_t lastTaskMs);
double nucleationModelDropMols();
uint8_t getCO2DissolvedState(); // CountersData.co2DissolvedMode values
const char *getCO2DissolvedStateLabel(uint8_t state);
bool setCO2DissolvedStateManually(uint8_t state); // Counters page
void resumeCO2AccountingAfterConditioning();
// Saves the gCO2 window and the 30-min Henry samples (every 10 min and at an OTA start).
void saveCO2Buffers();
char *getPressureControlStatus(char *st);
// Pressure sensor check (docs/alarms.md): checkPressureSensor() in the main loop.
void checkPressureSensor();
bool pressureSensorAlarmActive();
bool pressureSensorNotResponding();   // INA226 absent or not answering
const char *pressureSensorProblem();  // "" when the reading is valid
String describePressureSensor();      // several lines, for the alarm e-mail
// Vent check (docs/alarms.md): two vents in a row with a drop below 0.8 of the expected one.
bool reliefCheckAlarmActive();
String describeReliefCheck();         // several lines, for the alarm e-mail
// Valve stuck open: the pressure still falls after a vent closed.
bool valveStuckOpenAlarmActive();
String describeValveStuckOpen();
// /ventstatus: vent diagnostics (docs/vent.md), out of /getstatus.
String getVentStatusHtml();
void handleVentStatus(AsyncWebServerRequest *request);
// Any calibration routine (sensor zero, venting test, ...).
bool calibrationRoutineActive();
// Opens or closes the valve for a calibration routine (main loop only);
// returns esp_timer_get_time() taken right after the digitalWrite.
int64_t routineValve(bool open);
// The pressure right after closing the valve, in a fermentation vent and in the venting test alike: the
// first acquisition at least this long after closing (the median filter is reset at closing and the reading
// resumes after the solenoid noise window, so both read the median of the conversions from 0.4 to 0.5 s).
// The post-relief exponent measured by the venting test belongs to this instant (docs/vent.md, section 1).
constexpr unsigned long VENT_CLOSE_READING_MS = 500UL;
// nullptr when "Relief once" (Control page) can run; otherwise the reason it cannot.
const char *manualReliefBlockedReason();
bool inTheMiddleOfRelief();
// Three text lines of the calibration panel on the TFT (and the dashboard).
void showCalibrationPanel(const char *line1, const char *line2, const char *line3);
void drawCalibrationStatus();
// Line 0..2 of the calibration panel; empty while the panel is hidden.
const char *getCalibrationDisplayLine(uint8_t index);
// Result of a dump recalculation, for the Task log.
struct DumpRecalcResult {
  float pressureAfterIsoBar; // P2 after the polytropic correction (NAN = not computed)
  float deltaH;              // headspace change applied, L (NAN = not applied)
};
DumpRecalcResult applyDumpWindowHeadspaceRecalc(float headspaceBeforeL, float pressureBeforeBar,
                                                float pressureAfterBar);

// [DAILY-HS] 24-hour headspace average (docs/spec_headspace_24h.md).
struct DailyHeadspaceLogData {
  float ema;        // headspaceFiltered
  float daily;      // mean of the hourly means (NAN = no hours)
  uint8_t hours;    // hours of the last 24 with samples
  const char *state; // "valid", "hold" or "ema"
};
DailyHeadspaceLogData getDailyHeadspaceLogData(); // re-evaluates when NTP is valid
// Shifts the stored hours (and the held value) by deltaL; persists.
void rebaseDailyHeadspace(float deltaL, const char *reason);
// Empties the hours and the held value, speeds up the EMA; persists.
void clearDailyHeadspace(const char *reason);
// [ADDITIONS] Moves the applied headspace and the EMA by deltaL (not persisted
// here); false when the result is not a valid headspace.
bool shiftHeadspaceForAddition(float deltaL);
// beerSG and beerABV from the CO2 produced and the additions.
void calculateFermentationState();
// [ADDITIONS] The per-liter state the SG depends on (CountersData fields).
struct FermentationInputs {
  double dilution;              // additionDilution
  double addedExtractPerLiterG;
  double addedEthanolPerLiterG;
  double co2MolsProducedPerLiter;
  double co2ExcessPerLiterG;    // addCO2ExcessGL
};
FermentationInputs currentFermentationInputs();
// Pure: SG and ABV of a state (calculateFermentationState() with the current one).
// addedAbv: the part of abv from the ethanol added by the additions.
void estimateFermentation(const FermentationInputs &in, float &sg, float &abv, float *addedAbv = nullptr);
// New batch: empties the hours and the cached result; not persisted.
void resetDailyHeadspaceTracking();

void requestDerivedStateRestoreFromCounters();
void resetHeadspaceFilterTracking();
void resetCO2MolsProducedPerLiterTracking();
float CO2Mass(float mols=-1);
float getTotalCO2Mols();
// g CO2/L/day; presentation clamps negative evolution to zero.
float getBeerCO2EvolutionGramsPerLiterPerDay();
// Rate for the automatic rules: NAN unless the window has 30 min, and in a
// transition unless the beer releases CO2 (docs/triggered-actions.md).
float getRuleCO2EvolutionGramsPerLiterPerDay();
// After a pressure/temperature change, until the rate settles (docs/gco2-rate.md).
bool co2RateInTransition();
// In a transition: the last stable gCO2/L/d and its local NTP epoch (NAN/0 = none).
float getCO2TransitionStableRate(uint32_t *epoch);
// Signed; after a reboot, the saved rate while the new window is short
// (docs/gco2-rate.md). Automatic rules use beerCO2EvolutionGramsPerLiterPerDay.
float getReportedCO2EvolutionGramsPerLiterPerDay();
const char *getCO2EvolutionSource(); // "calculated", "held" or "transition"
// Transition estimate (docs/gco2-rate.md): midpoint of the gas-phase rate and
// gas + dissolved, NAN when not shown. Display, graph and Cold log only.
float getCO2TransitionEstimate();
float getCO2GasDissolvedRate(); // gas + dissolved g/L/d over the window, NAN without
float CO2DissolvedMols(float pressureBar, float sg, float temperatureC, float volumeL);
// Air of the filling in the headspace (docs/vent.md, section 4): its partial pressure now (bar abs,
// 0 = none) and its fraction of the absolute pressure at a gauge pressure.
float headspaceAirPartialPressure();
float headspaceAirFraction(float pressureGauge);
// Gas task and Valve Open: the whole headspace gas went from before to after (gauge); a fall
// takes the same fraction of the air, a rise is CO2 added.
void headspaceAirPressureChange(float beforeGauge, float afterGauge, const char *reason);
// New batch: the air from the start pressure and temperature; V_ref not fixed.
void resetAirAndVolumeForNewBatch();
// Reference beer volume (docs/volume-rebase.md): V_ref once fixed, beerVolume before. The divisor
// of the per-liter CO2 quantities and the volume of the dissolved CO2.
float co2BeerVolume();
bool beerVolumeRefIsFixed();
// [ADDITIONS] Registered addition (+Va) or undo (-Va).
void beerVolumeRefAdd(float deltaL);
// Dump: V_ref falls by beerBefore - beerAfter (from the headspace recalculation); the dissolved
// CO2 follows the volume.
void applyDumpToBeerVolume(float beerBefore, float beerAfter);
// Rebase: the dissolved CO2 (Henry per liter x V_ref), its Henry samples and the baselines x ratio,
// so the produced CO2 does not step.
void scaleDissolvedCO2ForReferenceVolume(double ratio);
boolean inPressureNoiseWindow();
// "gCO2 [x.x/(L.d)]" in Fermenting, "g CO2" otherwise (TFT and dashboards).
void getCO2RateLabel(char *out, size_t outSize);
// TBLV in seconds: the longer of the last interval between vents and the time since the last one.
float getTimeBetweenVentsSeconds();
float SGToApparentPlato(float sg);
float ApparentPlatoToSG(float apparentPlato);
float SGToRealPlato(float sg);
// Balling's attenuation quotient q(OE) = 1.220 + 0.001 * OE (docs/extract.md).
float attenuationQuotient(float originalPlato);

extern float beerVolume;
extern float beerSG;
extern float beerABV;
extern float sgPointGenerationTime;
extern bool pressureSensorUnstable;
extern bool pressureSensorConnected;
extern bool debugPressureOverride;
// Connected sensor (or debugging), not disabled (docs/pressure-sensor-disabled.md), and a finite reading.
bool pressureReadingValid();
// Acquisition time (millis) of the latest filtered pressure/current.
unsigned long pressureAcquisitionMillis();
float convertCurrentToPressure(float current);          // clipped at zero
float convertCurrentToPressureUnclipped(float current); // negative below the zero current
// Compensation of the zero (docs/pressure-sensor-zero.md): the line of points A and B moved to the
// ambient temperature celsius (thermal drift) and to the atmospheric pressure patmHpa (sealed reference);
// NAN leaves that part as stored. The two functions above use pressureCompensationCelsius() and
// pressureCompensationPatm().
float convertCurrentToPressureAt(float current, float celsius, float patmHpa);
// The slope and the reference temperatures of points A and B are set.
bool pressureCompensationConfigured();
// Ambient temperature of the compensation: the last valid reading, held 10 min; NAN = none.
float pressureCompensationCelsius();
// Age of the reading behind pressureCompensationCelsius() (a SideKick packet comes every 60 s); ULONG_MAX = none.
unsigned long pressureCompensationAgeMs();
// Change of a calibration current from fromCelsius to toCelsius, mA (0 without compensation).
float pressureThermalShiftMilliamp(float fromCelsius, float toCelsius);
// Sealed reference: the checkbox is on and point A has its Patm.
bool pressurePatmCompensationConfigured();
// Patm of the compensation, hPa: the last SideKick (measured) value, held without limit (its age below);
// NAN = none measured since the boot (no Patm compensation then).
float pressureCompensationPatm();
unsigned long pressureCompensationPatmAgeMs(); // ULONG_MAX = none
// Change of a calibration current from fromHpa to toHpa, mA (0 without the Patm compensation). A point
// without its Patm (NAN) takes that of point A.
float pressurePatmShiftMilliamp(float fromHpa, float toHpa);
// Gain of the line, mbar/mA: point B moved to the temperature (and Patm) of point A. NAN = invalid line.
float pressureLineMbarPerMilliamp();
// The stored drift (uA/C) in mbar/C at the gain of the stored line: NAN when the line is not valid
// (0 without a slope). Display, logs and the venting test; the compensation itself works in mA.
float pressureDriftMbarPerC();
// Same scale for the standard error of the slope (NAN = unknown).
float pressureDriftErrorMbarPerC();
void markPressureSetpointChanged(bool slow);
const char *getPressStateLabel();
extern float currentReading;
extern float headSpaceCO2Mols;
// Signed rate over up to 71 samples; averages each end from nine samples onward.
// Zero until five samples are collected; sampling starts after two minutes uptime.
extern float beerCO2EvolutionGramsPerLiterPerDay;

#endif // PRESSURECONTROL_H
