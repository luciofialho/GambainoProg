#include <Arduino.h>
#include <IOTK_GLog.h>
#include <IOTK.h>
#include "GambainoCommon.h"
#include "PovotoCommon.h"
#include "PovotoData.h"
#include "TemperatureControl.h"
#include "datalog.h"
#include "PressureControl.h"
#include "PovotoTasks.h"
#include <math.h>
#include <IOTK_NTP.h>
#include <WiFi.h>
#include "AtmosphericPressure.h"
#include "DallasSensors.h"
#include "Additions.h"
#include "SGReadings.h"

#define BREWFATHER_SEND_INTERVAL_MS 600000UL  // 10 minutos
#define BREWFATHER_RETRY_INTERVAL_MS 30000UL  // 15 segundos entre tentativas
#define BREWFATHER_PAYLOAD_MAX_BYTES 384      // terminator included, as the SideKick slot

static bool isValidTemp(float value) {
  return isfinite(value) && value != NOTaTEMP && value != 85;
}

static bool isZeroMac(const uint8_t *mac) {
  if (!mac) return true;
  for (int i = 0; i < 6; i++) {
    if (mac[i] != 0) return false;
  }
  return true;
}

static void escapeJsonString(const char *src, char *dst, size_t dstSize) {
  if (!dst || dstSize == 0) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }

  size_t w = 0;
  for (size_t r = 0; src[r] != '\0' && w + 1 < dstSize; r++) {
    char c = src[r];
    if ((c == '"' || c == '\\') && w + 2 < dstSize) {
      dst[w++] = '\\';
      dst[w++] = c;
    } else if ((unsigned char)c < 32) {
      // Skip control chars to keep payload JSON-safe.
    } else {
      dst[w++] = c;
    }
  }
  dst[w] = '\0';
}

static bool buildBrewfatherPayload(char *out, size_t outSize) {
  if (!out || outSize == 0) {
    return false;
  }

  char batchNameEsc[96];
  escapeJsonString(BatchData.batchName, batchNameEsc, sizeof(batchNameEsc));

  const float temp = isValidTemp(ControlData.temperature) ? ControlData.temperature : NAN;
  const float extTemp = isValidTemp(environmentTemp) ? environmentTemp : NAN;
  const float targetTemp = isValidTemp(SetPointData.setPointTemp) ? SetPointData.setPointTemp : NAN;
  const float gravity = (beerSG >= 0.0f && beerSG <= 1.1f) ? beerSG : NAN;
  const float pressure = (!FMTData.pressureSensorDisabled && ControlData.pressure >= 0.0f && ControlData.pressure <= 3.0f)
      ? ControlData.pressure : NAN;
  const float bpm = getBeerCO2EvolutionGramsPerLiterPerDay();

  char tempField[40] = "";
  char extTempField[40] = "";
  char targetTempField[40] = "";
  char gravityField[24];
  char pressureField[24];
  char bpmField[40] = "";

  if (isfinite(temp)) snprintf(tempField, sizeof(tempField), ",\"temp\":%.2f", temp);
  if (isfinite(extTemp)) snprintf(extTempField, sizeof(extTempField), ",\"ext_temp\":%.2f", extTemp);
  if (isfinite(targetTemp))
    snprintf(targetTempField, sizeof(targetTempField), ",\"temp_target\":%.2f", targetTemp);

  if (isnan(gravity)) snprintf(gravityField, sizeof(gravityField), "null");
  else snprintf(gravityField, sizeof(gravityField), "%.5f", gravity);

  if (isnan(pressure)) snprintf(pressureField, sizeof(pressureField), "null");
  else snprintf(pressureField, sizeof(pressureField), "%.3f", pressure);

  // During a pressure/temperature transition the net CO2 released by the beer
  // would draw a false slowdown: only the transition estimate, when shown, is
  // sent (same rule as the graph; docs/gco2-rate.md).
  const float estimate = getCO2TransitionEstimate();
  if (isfinite(bpm) && bpm > 0.0f && !co2RateInTransition())
    snprintf(bpmField, sizeof(bpmField), ",\"bpm\":%.2f", bpm);
  else if (isfinite(estimate))
    snprintf(bpmField, sizeof(bpmField), ",\"bpm\":%.2f", estimate);

  int written = snprintf(
    out,
    outSize,
    "{\"name\":\"%s%d\",\"temp_unit\":\"C\",\"pressure_unit\":\"BAR\"%s%s%s,\"gravity\":%s,\"gravity_unit\":\"G\",\"pressure\":%s%s,\"beer\":\"%s\"}",
    debugging ? "Debfmt" : "Fmt",
    (int)FMTData.PovotoNum,
    tempField,
    extTempField,
    targetTempField,
    gravityField,
    pressureField,
    bpmField,
    batchNameEsc
  );

  return (written > 0 && (size_t)written < outSize);
}

// Same format as GLogAddTimeStamp (local time); empty when epoch is 0.
void formatLocalEpochISO(uint32_t epoch, char *out, size_t outSize) {
  if (epoch == 0) {
    out[0] = '\0';
    return;
  }
  unsigned long day;
  int8_t dayOfWeek, hours, minutes, seconds, dayOfMonth, month;
  int16_t year;
  convertFromEpoch(epoch, day, dayOfWeek, hours, minutes, seconds, dayOfMonth, month, year);
  snprintf(out, outSize, "%04d-%02d-%02dT%02d:%02d:%02d",
           year, month, dayOfMonth, hours, minutes, seconds);
}

const char *taskWindowTypeToText(byte type) {
  switch (type) {
    case 1: return "Dump";
    case 2: return "Gas";
    case 3: return "Addition";
    case 4: return "Dry Hopping";
    case 5: return "Dynamic Hopping";
    default: return "";
  }
}

static bool conditioningFinalColdPending = false;       // RAM only
static bool conditioningFinalBrewfatherPending = false;

void requestConditioningFinalRecord() {
  conditioningFinalColdPending = true;
  conditioningFinalBrewfatherPending = true;
}

void maybeSendBrewfatherLog() {
  static unsigned long lastSuccessfulSend = 0;
  static unsigned long lastAttemptTime = 0;

  if (modeIsOffLike(SetPointData.mode)) {
    return;
  }
  const bool finalPoint = SetPointData.mode == MODE_CONDITIONING;
  if (finalPoint && !conditioningFinalBrewfatherPending) {
    return;
  }
  if (BatchData.batchNumber == 0) {
    return;
  }
  if (isZeroMac(peerSideKick.mac)) {
    return;
  }

  unsigned long now = millis();
  
  // Se teve sucesso, aguarda 10 minutos para próximo envio (o ponto final não espera)
  if (!finalPoint && lastSuccessfulSend != 0 && (now - lastSuccessfulSend) < BREWFATHER_SEND_INTERVAL_MS) {
    return;
  }
  
  // Se falhou ou está em retry, aguarda 15 segundos entre tentativas
  if (lastAttemptTime != 0 && (now - lastAttemptTime) < BREWFATHER_RETRY_INTERVAL_MS) {
    return;
  }

  lastAttemptTime = now;  // Registra tentativa antes de enviar

  // The SideKick keeps Brewfather payloads of up to 383 bytes and drops longer
  // ones (BREWFATHER_PAYLOAD_MAX in SideKick/src/Sidekick-log.cpp); the longest
  // built here is ~290 (31-character batch name, all escaped).
  char payload[BREWFATHER_PAYLOAD_MAX_BYTES];
  if (!buildBrewfatherPayload(payload, sizeof(payload))) {
    Serial.printf("[BREWFATHER] Payload longer than %u bytes: not sent\n",
                  (unsigned)(BREWFATHER_PAYLOAD_MAX_BYTES - 1));
    return;
  }

  esp_err_t err = sendEspNow(peerSideKick.mac, 0, false, (uint8_t)BREWFATHERLOGPACKET, payload);
  if (err != ESP_OK) {
    Serial.printf("[BREWFATHER] ESP-NOW send failed: %d\n", (int)err);
    return;
  }
  
  // Atualiza lastSuccessfulSend apenas após envio bem-sucedido
  lastSuccessfulSend = now;
  if (finalPoint) conditioningFinalBrewfatherPending = false;
}

// Logs start only once WiFi and NTP have been up since the boot: before that
// ESP-NOW may be on a channel other than the SideKick's and the time stamp
// would be 1970 (batch 160: the Cold header, sent ~10 s after the boot, was
// lost at every boot from 29/09 on).
static bool logLinkReady() {
  static bool ready = false;
  if (!ready) ready = WiFi.status() == WL_CONNECTED && NTPEpoch() != 0;
  return ready;
}

// Sends a header prepared with GLogBegin/GLogAddData. It counts as written
// once the SideKick acknowledged all its chunks; otherwise it is sent again
// with the next row. After LOG_HEADER_MAX_ATTEMPTS it counts as written, so a
// link that never confirms does not repeat it before every row.
static constexpr unsigned long LOG_HEADER_ACK_TIMEOUT_MS = 300;
static constexpr uint8_t LOG_HEADER_MAX_ATTEMPTS = 5;
static bool sendLogHeader(const char *sheet, uint8_t &attempts) {
  GLogSend();
  const GLogDelivery delivery = GLogWaitDelivery(LOG_HEADER_ACK_TIMEOUT_MS);
  if (delivery == GLOG_DELIVERY_OK) {
    attempts = 0;
    return true;
  }
  ++attempts;
  Serial.printf("[LOG] %s header not acknowledged (%s), attempt %u/%u\n", sheet,
                delivery == GLOG_DELIVERY_FAILED ? "failed" : "timeout",
                (unsigned)attempts, (unsigned)LOG_HEADER_MAX_ATTEMPTS);
  if (attempts < LOG_HEADER_MAX_ATTEMPTS) return false;
  attempts = 0;
  return true;
}

// Google Sheets logging is off, or has no folder yet.
static bool googleLogActive() { return FMTData.googleLogEnabled && datalogFolderNameInUse[0]; }

// A new folder is a new spreadsheet location: its sheets need their header.
static bool folderChanged(char (&seen)[20]) {
  if (!strcmp(seen, datalogFolderNameInUse)) return false;
  strlcpy(seen, datalogFolderNameInUse, sizeof(seen));
  return true;
}

void doDataLog() {
  if (!googleLogActive() || !logLinkReady()) {
    return;
  }

  static bool headerWritten = false;
  static uint8_t headerAttempts = 0;
  static int lastBatchNum = -1;
  static char lastFolder[20] = "";

  if (BatchData.batchNumber == 0) {
    headerWritten = false;
    return;
  }

  if (modeIsOffLike(SetPointData.mode)) {
    return;
  }
  if (SetPointData.mode == MODE_CONDITIONING && !conditioningFinalColdPending) {
    return;
  }

  int batchNum = (int)BatchData.batchNumber;
  if (batchNum != lastBatchNum) {
    lastBatchNum = batchNum;
    headerWritten = false;
    headerAttempts = 0;
  }
  if (folderChanged(lastFolder)) { headerWritten = false; headerAttempts = 0; }
  char batchStr[6]; // All uint16_t batch numbers plus the terminator.
  snprintf(batchStr, sizeof(batchStr), "%03d", batchNum);

  if (!headerWritten) {
    GLogBegin(datalogFolderNameInUse, batchStr, "Cold");
    GLogAddTimeStamp();
    GLogAddData("FMT");
    GLogAddData("ReliefCount");
    GLogAddData("Temperature");
    GLogAddData("TempTarget");
    GLogAddData("Pressure");
    GLogAddData("PressureTarget");
    GLogAddData("gCO2/L/d");
    GLogAddData("HeadSpaceVolume");
    GLogAddData("BeerVolume");
    GLogAddData("DumpedVolume");
    GLogAddData("SG");
    GLogAddData("ABV");
    GLogAddData("HeadSpaceCO2Mols");
    GLogAddData("CO2MolsSol");
    GLogAddData("CO2MolSolIfEq");
    GLogAddData("CO2MolsEjected");
    GLogAddData("CO2MolsAdjust"); // SG readings: adjustment x beer volume
    GLogAddData("TemperatureMode");
    GLogAddData("TempState");
    GLogAddData("TempStableSince");
    GLogAddData("PressState");
    GLogAddData("PressStableSince");
    GLogAddData("taskWindowType");
    GLogAddData("ChillTime(h)");
    GLogAddData("HeatTime(h)");
    GLogAddData("DissolvedCO2Mode");
    GLogAddData("DissolvedCO2CalculationPressure");
    GLogAddData("DissolvedCO2MolsAtEquilibrium");
    GLogAddData("DissolvedCO2CriteriaState");
    GLogAddData("OperatingMode");
    GLogAddData("AtmosphericPressure");
    GLogAddData("AtmosphericPressureSource"); // sidekick or altitude
    GLogAddData("EnvironmentTemperature");
    // [DAILY-HS] 24-hour headspace average. The tasks (dump included) have
    // their own log, Task.
    GLogAddData("HeadSpaceEMA");
    GLogAddData("HeadSpaceDaily");
    GLogAddData("DailyHours");
    GLogAddData("DailyState");
    GLogAddData("gCO2Source"); // "calculated", "held" (after a reboot) or "transition"
    GLogAddData("GasCO2Rate"); // gas-phase g/L/d of the dissolved-CO2 state (empty = no decision)
    GLogAddData("HeadspaceTemperature");     // headspace Dallas (empty: none or no reading)
    GLogAddData("HystState");      // adaptive hysteresis (docs/adaptive-temperature.md)
    GLogAddData("HystDrop");
    GLogAddData("HystRise");
    GLogAddData("HystCenter");
    GLogAddData("HystChillOn");
    GLogAddData("HystChillOff");
    GLogAddData("HystLegacyOn");
    GLogAddData("HystLegacyOff");
    GLogAddData("HystDropSamples");
    GLogAddData("HystRiseSamples");
    GLogAddData("DallasFaults");   // fermenter thermometer faults since boot
    GLogAddData("AddedVolume");    // material additions in the batch (docs/additions.md)
    GLogAddData("gCO2GasDis");     // gas + dissolved g/L/d (equilibrium only; docs/gco2-rate.md)
    GLogAddData("gCO2Estimate");   // transition estimate shown (empty = not shown)
    GLogAddData("AirPartialPressure"); // air of the filling in the headspace, bar abs (docs/vent.md, section 4)
    GLogAddData("VRef");               // reference beer volume, L (docs/volume-rebase.md)
    GLogAddData("CO2ProducedMols");    // produced CO2 per liter x V_ref, mol (without the SG adjustment)
    GLogAddData("TempReachedSince");   // temperature at the set point since (triggers; docs/triggered-actions.md)
    GLogAddData("HystValley");         // last coast after a cut (docs/adaptive-temperature.md)

    headerWritten = sendLogHeader("Cold", headerAttempts);
  }
  // The row follows its header in the same call.
  {
    GLogBegin(datalogFolderNameInUse, batchStr, "Cold");
    GLogAddTimeStamp();
    GLogAddData(FMTData.PovotoNum);
    GLogAddData(CountersData.totalReliefCount,0);
    GLogAddData(ControlData.temperature, 2);
    GLogAddData(SetPointData.setPointTemp, 2);
    GLogAddData(FMTData.pressureSensorDisabled ? NAN : ControlData.pressure, 6); // blank while disabled
    GLogAddData(SetPointData.setPointPressure, 6);
    GLogAddData(getReportedCO2EvolutionGramsPerLiterPerDay(), 3); // source in gCO2Source
    GLogAddData(CountersData.headSpaceVolume, 3);
    GLogAddData(beerVolume, 3);
    GLogAddData(CountersData.dumpedVolume, 3);
    GLogAddData(beerSG,5);
    GLogAddData(beerABV,2);
    GLogAddData(headSpaceCO2Mols,3);
    GLogAddData(CountersData.CO2InSolution,3);
    GLogAddData(CO2DissolvedMols(ControlData.pressure, beerSG, ControlData.temperature, co2BeerVolume()),3);
    GLogAddData(CountersData.totalMolsEjected,3);
    GLogAddData(sgAdjustmentMols(), 3);
    GLogAddData(getTemperatureModeLabel());
    GLogAddData(getTempStateLabel());
    char tempStableSinceText[20];
    formatLocalEpochISO(CountersData.tempStableSince, tempStableSinceText, sizeof(tempStableSinceText));
    GLogAddData(tempStableSinceText);
    GLogAddData(getPressStateLabel());
    char pressStableSinceText[20];
    formatLocalEpochISO(CountersData.pressStableSince, pressStableSinceText, sizeof(pressStableSinceText));
    GLogAddData(pressStableSinceText);
    GLogAddData(taskWindowTypeToText(taskWindowType));
    GLogAddData(CountersData.totalChillTime/3600.,2);
    GLogAddData(CountersData.totalHeatTime /3600.,2);
    const DissolvedCO2LogData co2 = getDissolvedCO2LogData();
    GLogAddData(co2.mode);
    GLogAddData(co2.calculationPressure, 6);
    GLogAddData(co2.equilibriumMols, 6);
    GLogAddData(co2.criteriaState);
    GLogAddData((int)SetPointData.mode);
    GLogAddData(Patm, 6);
    GLogAddData(atmosphericPressureSourceLabel());
    GLogAddData(isValidTemp(environmentTemp) ? environmentTemp : NAN, 2);
    // [DAILY-HS]
    const DailyHeadspaceLogData dailyHs = getDailyHeadspaceLogData();
    GLogAddData(dailyHs.ema, 3);
    GLogAddData(dailyHs.daily, 3);
    GLogAddData((int)dailyHs.hours);
    GLogAddData(dailyHs.state);
    GLogAddData(getCO2EvolutionSource());
    GLogAddData(co2.gasRate, 3);
    GLogAddData(headspaceTemperature(), 2);
    const TemperatureControlLogData tempControl = getTemperatureControlLogData();
    GLogAddData(tempControl.state);
    GLogAddData(tempControl.drop, 3);
    GLogAddData(tempControl.rise, 3);
    GLogAddData(tempControl.center, 3);
    GLogAddData(tempControl.chillOn, 3);
    GLogAddData(tempControl.chillOff, 3);
    GLogAddData(tempControl.legacyOn, 3);
    GLogAddData(tempControl.legacyOff, 3);
    GLogAddData(tempControl.dropSamples);
    GLogAddData(tempControl.riseSamples);
    GLogAddData((unsigned long)dallasFaultCount());
    GLogAddData(additionsVolumeL(), 3);
    GLogAddData(getCO2GasDissolvedRate(), 3);
    GLogAddData(getCO2TransitionEstimate(), 3);
    GLogAddData(headspaceAirPartialPressure(), 4);
    GLogAddData(co2BeerVolume(), 3);
    GLogAddData(float(CountersData.CO2MolsProducedPerLiter * co2BeerVolume()), 3);
    char tempReachedSinceText[20];
    formatLocalEpochISO(CountersData.tempReachedAt, tempReachedSinceText, sizeof(tempReachedSinceText));
    GLogAddData(tempReachedSinceText);
    GLogAddData(tempControl.valley);
    GLogSend();
    if (SetPointData.mode == MODE_CONDITIONING) conditioningFinalColdPending = false;
  }
}

void doReliefDataLog(const ReliefLogData &data) {
  if (!googleLogActive() || BatchData.batchNumber == 0 ||
      SetPointData.mode == MODE_CONDITIONING || !logLinkReady()) {
    return;
  }

  static bool headerWritten = false;
  static uint8_t headerAttempts = 0;
  static int lastBatchNum = -1;
  // A relief is identified by the instant at which its valve was opened.
  // processPressure(true) is expected to run once, but retaining this small
  // guard prevents a repeated scheduling event from producing a second row.
  static bool lastReliefLogged = false;
  static int lastReliefBatchNum = -1;
  static char lastFolder[20] = "";
  static unsigned long lastReliefValveOpenedMillis = 0;
  const int batchNum = (int)BatchData.batchNumber;

  if (lastReliefLogged &&
      lastReliefBatchNum == batchNum &&
      lastReliefValveOpenedMillis == data.valveOpenedMillis) {
    return;
  }

  lastReliefLogged = true;
  lastReliefBatchNum = batchNum;
  lastReliefValveOpenedMillis = data.valveOpenedMillis;

  if (batchNum != lastBatchNum) {
    lastBatchNum = batchNum;
    headerWritten = false;
    headerAttempts = 0;
  }
  if (folderChanged(lastFolder)) { headerWritten = false; headerAttempts = 0; }

  char batchStr[6]; // All uint16_t batch numbers plus the terminator.
  snprintf(batchStr, sizeof(batchStr), "%03d", batchNum);

  if (!headerWritten) {
    // Bytes of the header as IOTK_GLog builds it, against the packet limit (MAXPACKETSIZE): the JSON
    // of GLogBegin, the quoted time stamp, each name quoted after a comma and the closing "]}".
    size_t headerBytes = strlen("{\"folderName\":\"\",\"spreadsheetName\":\"\",\"sheetName\":\"\",\"values\":[") +
                         strlen(datalogFolderNameInUse) + strlen(batchStr) + strlen("Relief") +
                         strlen("\"2026-12-06T00:00:00\"") + strlen("]}");
    auto column = [&headerBytes](const char *name) {
      GLogAddData(name);
      headerBytes += strlen(name) + 3;
    };
    GLogBegin(datalogFolderNameInUse, batchStr, "Relief");
    GLogAddTimeStamp();
    column("FMT");
    column("ReliefNumber");
    column("ValveOpenedMillis");
    column("Temperature");
    column("PressureTarget");
    column("AtmosphericPressure");
    column("AtmosphericPressureSource");
    column("EnvironmentTemperature");
    column("GasTemperature");        // flow and headspace moles (docs/vent.md)
    column("GasTemperatureSource");  // headspace or liquid
    column("EffectiveVentingExponent");
    column("PressureOnReliefMeasured");
    column("CurrentOnReliefMeasured");
    column("PressureReachedTarget");
    column("PressureReachedTargetMillis");
    column("PressureOnReliefExtrapolated");
    column("PressureAfterRelief");
    column("PressureAfterReliefMillis");
    column("CurrentAfterRelief");
    column("AdjustedPressureAfterRelief");
    column("VentEstimatedSeconds");
    column("VentSafetySeconds");
    column("VentPlannedSeconds");
    column("VentLimit");             // estimate, minimum or safety
    column("VentHeadspaceForTime");
    column("VentRealSeconds");
    column("VentMeanPressure");
    column("VentCoolingFactor");
    column("VentFlowConstant");
    column("FlowLevelFactor");
    column("VentFlowMols");
    column("VentFermenterSideMols"); // settled drop x reference headspace / RT
    column("VentCounted");           // flow, fermenter-side or none
    column("VentDropPercent");
    column("VentTargetDropPercent");
    column("VentVaporFraction");
    column("EjectedMolsWithVaporAtLog");
    column("InstantPressureDropFactor");
    column("HeadSpaceVolume");
    column("BeerVolume");
    column("EjectedMolsAtLog");
    column("TotalEjectedMols");
    column("HeadSpaceCO2Mols");
    column("DissolvedCO2Mols");
    column("TotalCO2Mols");
    column("CO2AdjustMols"); // SG readings, not in TotalCO2Mols
    column("BeerSG");
    column("GasHeadspaceUpdateStatus");
    column("PolytropicEstimatedExponent");
    column("PolytropicSampleCount");
    column("PolytropicFitRMSEBar");
    column("PolytropicBackExtrapolatedPressure"); // parabola at the post-relief reading (bar)
    column("PolytropicFitSlopeBarPerMinute");
    column("PolytropicFitCurvature");             // bar/min^2
    // [DAILY-HS] HeadSpaceVolume above is the applied value.
    column("HeadSpaceMeasured");     // apparent headspace that fed the 24-hour average
    column("HeadSpaceApparent");     // flow moles / settled drop (passive dirt monitor)
    column("HeadSpaceEMA");
    column("HeadSpaceDaily");
    column("DailyHours");
    column("DailyState");
    column("ReliefDropRatio"); // fermenter side / flow model (docs/alarms.md)
    column("ReliefCheck");     // ok, partial, no-effect or empty (not checked)
    column("VentAirFraction"); // air of the filling in the vented gas (docs/vent.md, section 4)
    column("VentAirMols");     // counted moles x VentAirFraction (not CO2)
    column("VentExponentPhi");    // EffectiveVentingExponent = 1 + (gamma - 1) phi (docs/vent.md, section 1)
    column("VentExponentSource"); // table, table-edge (held at the first or the last node) or reserve
    column("VentReadingDelayMs"); // reading after closing (VENT_CLOSE_READING_MS)
    // Log only (docs/vent.md, section 9), from here on.
    column("PolytropicSourceRelief"); // the vent of the Polytropic* and PostVent* columns (the previous one)
    column("FMTVolume");
    column("VRef");
    column("PhiTableEpoch"); // the phi table in use (its test or edit), empty = the reserve
    column("FlowCurveK");
    column("FlowCurveBeta");
    column("ZeroShiftBar");        // zero compensation at the P_on current, bar
    column("ZeroDriftSlope");      // mbar/C
    column("ZeroCompTemperature"); // Tc at P_on
    column("ZeroCompPatm");        // Patm (hPa) of the sealed-reference compensation at P_on
    for (uint8_t i = 0; i < RELIEF_POST_VENT_SAMPLES; ++i) {
      char name[20];
      snprintf(name, sizeof(name), "PostVentP_%us", (unsigned)RELIEF_POST_VENT_SECONDS[i]);
      column(name);
    }
    column("PostVentMaxLateMs");
    Serial.printf("[LOG] Relief header: %u bytes of %u (%d free)\n", (unsigned)headerBytes,
                  (unsigned)MAXPACKETSIZE, (int)MAXPACKETSIZE - (int)headerBytes);
    headerWritten = sendLogHeader("Relief", headerAttempts);
  }

  // Send the data row separately so the first vent is logged as well.
  GLogBegin(datalogFolderNameInUse, batchStr, "Relief");
  GLogAddTimeStamp();
  GLogAddData(data.povotoNumber);
  GLogAddData(data.reliefNumber);
  GLogAddData(data.valveOpenedMillis);
  GLogAddData(data.temperature, 2);
  GLogAddData(data.targetPressure, 6);
  GLogAddData(data.atmosphericPressure, 6);
  GLogAddData(data.atmosphericPressureSource ? data.atmosphericPressureSource : "");
  GLogAddData(isValidTemp(data.environmentTemperature) ? data.environmentTemperature : NAN, 2);
  GLogAddData(data.gasTemperature, 2);
  GLogAddData(data.gasTemperatureSource ? data.gasTemperatureSource : "");
  GLogAddData(data.effectiveVentingExponent, 4);
  GLogAddData(data.pressureOnReliefMeasured, 6);
  GLogAddData(data.currentOnReliefMeasured, 3);
  GLogAddData(data.pressureReachedTarget, 6);
  GLogAddData(data.pressureReachedTargetMillis);
  GLogAddData(data.pressureOnReliefExtrapolated, 6);
  GLogAddData(data.pressureAfterRelief, 6);
  GLogAddData(data.pressureAfterReliefMillis);
  GLogAddData(data.currentAfterRelief, 3);
  GLogAddData(data.adjustedPressureAfterRelief, 6);
  GLogAddData(data.ventEstimatedSeconds, 3);
  GLogAddData(data.ventSafetySeconds, 3);
  GLogAddData(data.ventPlannedSeconds, 3);
  GLogAddData(data.ventLimit ? data.ventLimit : "");
  GLogAddData(data.ventHeadspaceForTime, 3);
  GLogAddData(data.ventRealSeconds, 4);
  GLogAddData(data.ventMeanPressure, 6);
  GLogAddData(data.ventCoolingFactor, 6);
  GLogAddData(data.ventFlowConstant, 6);
  GLogAddData(data.flowLevelFactor, 4);
  GLogAddData(data.ventFlowMoles, 6);
  GLogAddData(data.ventFermenterSideMoles, 6);
  GLogAddData(data.ventCounted ? data.ventCounted : "");
  GLogAddData(data.ventDropPercent, 3);
  GLogAddData(data.ventTargetDropPercent, 2);
  GLogAddData(data.ventVaporFraction, 5);
  GLogAddData(data.ejectedMolsWithVapor, 6);
  GLogAddData(data.instantaneousPressureDropFactor, 6);
  GLogAddData(data.headSpaceVolume, 3);
  GLogAddData(data.beerVolume, 3);
  GLogAddData(data.ejectedMols, 6);
  GLogAddData((float)data.totalMolsEjected, 6);
  GLogAddData(data.headSpaceCO2Mols, 6);
  GLogAddData((float)data.dissolvedCO2Mols, 6);
  GLogAddData((float)data.totalCO2Mols, 6);
  GLogAddData(data.co2AdjustMols, 6);
  GLogAddData(data.beerSG, 5);
  GLogAddData(data.ventHeadspaceStatus ? data.ventHeadspaceStatus : "");
  GLogAddData(data.polytropicEstimatedExponent, 6);
  GLogAddData(data.polytropicSampleCount);
  GLogAddData(data.polytropicFitRMSEBar, 6);
  GLogAddData(data.polytropicBackExtrapolatedPressure, 6);
  GLogAddData(data.polytropicFitSlopeBarPerMinute, 6);
  GLogAddData(data.polytropicFitCurvature, 7);
  // [DAILY-HS]
  GLogAddData(data.headSpaceMeasured, 3);
  GLogAddData(data.headSpaceApparent, 3);
  GLogAddData(data.headSpaceEMA, 3);
  GLogAddData(data.headSpaceDaily, 3);
  GLogAddData((int)data.dailyHours);
  GLogAddData(data.dailyState ? data.dailyState : "");
  GLogAddData(data.reliefDropRatio, 3);
  GLogAddData(data.reliefCheck ? data.reliefCheck : "");
  GLogAddData(data.ventAirFraction, 5);
  GLogAddData(data.ventAirMols, 5);
  GLogAddData(data.ventExponentPhi, 4);
  GLogAddData(data.ventExponentSource ? data.ventExponentSource : "");
  GLogAddData((int)data.ventReadingDelayMs);
  // Log only (docs/vent.md, section 9).
  if (data.polytropicSourceReliefNumber) GLogAddData(data.polytropicSourceReliefNumber);
  else GLogAddData("");
  GLogAddData(data.fmtVolume, 3);
  GLogAddData(data.vRef, 3);
  if (data.phiTableEpoch) GLogAddData((unsigned long)data.phiTableEpoch);
  else GLogAddData("");
  GLogAddData(data.flowCurveK, 3);
  GLogAddData(data.flowCurveBeta, 4);
  GLogAddData(data.zeroShiftBar, 6);
  GLogAddData(data.zeroDriftSlope, 4);
  GLogAddData(data.zeroCompTemperature, 2);
  GLogAddData(data.zeroCompPatm, 2);
  for (uint8_t i = 0; i < RELIEF_POST_VENT_SAMPLES; ++i) GLogAddData(data.postVentPressure[i], 6);
  if (data.postVentMaxLateMs >= 0) GLogAddData(data.postVentMaxLateMs);
  else GLogAddData("");
  GLogSend();
}


void doTaskDataLog(const TaskLogData &data) {
  if (!googleLogActive() || BatchData.batchNumber == 0 || !logLinkReady()) return;

  static bool headerWritten = false;
  static uint8_t headerAttempts = 0;
  static int lastBatchNum = -1;
  const int batchNum = (int)BatchData.batchNumber;
  if (batchNum != lastBatchNum) { lastBatchNum = batchNum; headerWritten = false; headerAttempts = 0; }
  static char lastFolder[20] = "";
  if (folderChanged(lastFolder)) { headerWritten = false; headerAttempts = 0; }

  char batchStr[6];
  snprintf(batchStr, sizeof(batchStr), "%03d", batchNum);

  if (!headerWritten) {
    GLogBegin(datalogFolderNameInUse, batchStr, "Task");
    GLogAddTimeStamp();
    GLogAddData("FMT");
    GLogAddData("Task");
    GLogAddData("Outcome");
    GLogAddData("Start");
    GLogAddData("End");
    GLogAddData("DurationSeconds");
    GLogAddData("Temperature");
    GLogAddData("EnvironmentTemperature");
    GLogAddData("AtmosphericPressure");
    GLogAddData("DissolvedCO2Mode");
    GLogAddData("GasCO2Rate");
    GLogAddData("PressureStart");
    GLogAddData("PressureEnd");
    GLogAddData("PressureEndIso"); // Dump: P2 after the polytropic correction (used for dH)
    GLogAddData("HeadSpaceBefore");
    GLogAddData("HeadSpaceAfter");
    GLogAddData("DeltaH");
    GLogAddData("BeerVolume");
    GLogAddData("DumpedVolume");
    GLogAddData("Pressure+1min");
    GLogAddData("Pressure+3min");
    GLogAddData("Pressure+5min");
    GLogAddData("Pressure+10min");
    // [ADDITIONS]
    GLogAddData("AddVolumeBefore");
    GLogAddData("AddVolume");
    GLogAddData("AddVolumeSource");
    GLogAddData("AddMaterial");
    GLogAddData("AddMassKg");
    GLogAddData("AddBrix");
    GLogAddData("AddSG");
    GLogAddData("AddSugarsKg");
    GLogAddData("AddABV");
    GLogAddData("AddExtractG");
    GLogAddData("AddEthanolG");
    GLogAddData("AddCO2Factor");
    GLogAddData("AddOEeq");
    GLogAddData("AddSGAfter");
    GLogAddData("AddHeadspaceShift");
    GLogAddData("AddDescription");
    GLogAddData("CO2NotCounted"); // Dump/Gas: mol not counted as production
    // SG readings (docs/sg-readings.md)
    GLogAddData("SGMeasured");
    GLogAddData("SGBefore");
    GLogAddData("CO2AdjustMols");
    GLogAddData("CO2AdjustPrevMols");
    GLogAddData("FlowLevelFactorCandidate");
    // Volume rebase rows (docs/volume-rebase.md)
    GLogAddData("VolumeRefBefore");
    GLogAddData("VolumeRefAfter");
    GLogAddData("RebaseHeadspace");
    GLogAddData("RebaseHeadspaceSE");
    GLogAddData("RebaseSlope");
    GLogAddData("RebaseSlopeSE");
    GLogAddData("RebaseVents");
    GLogAddData("RebaseSGAfter");
    // Pressure fall inside the task (Dump, Gas): logging only
    GLogAddData("DropStartToEndSeconds");
    GLogAddData("DropEndToEndSeconds");
    GLogAddData("PressureMin");
    headerWritten = sendLogHeader("Task", headerAttempts);
  }

  char startText[20];
  char endText[20];
  formatLocalEpochISO(data.startEpoch, startText, sizeof(startText));
  formatLocalEpochISO(data.endEpoch, endText, sizeof(endText));

  // The row follows its header in the same call.
  GLogBegin(datalogFolderNameInUse, batchStr, "Task");
  GLogAddTimeStamp();
  GLogAddData(FMTData.PovotoNum);
  GLogAddData(data.task);
  GLogAddData(data.outcome);
  GLogAddData(startText);
  GLogAddData(endText);
  GLogAddData(data.durationSeconds, 0);
  GLogAddData(data.temperature, 2);
  GLogAddData(isValidTemp(data.environmentTemperature) ? data.environmentTemperature : NAN, 2);
  GLogAddData(data.atmosphericPressure, 6);
  GLogAddData(data.co2Mode);
  GLogAddData(data.gasRate, 3);
  GLogAddData(data.pressureStart, 6);
  GLogAddData(data.pressureEnd, 6);
  GLogAddData(data.pressureEndIso, 6);
  GLogAddData(data.headSpaceBefore, 3);
  GLogAddData(data.headSpaceAfter, 3);
  GLogAddData(data.deltaH, 3);
  GLogAddData(data.beerVolume, 3);
  GLogAddData(data.dumpedVolume, 3);
  GLogAddData(data.pressureAfter[0], 6);
  GLogAddData(data.pressureAfter[1], 6);
  GLogAddData(data.pressureAfter[2], 6);
  GLogAddData(data.pressureAfter[3], 6);
  // [ADDITIONS]
  GLogAddData(data.addVolumeBefore, 3);
  GLogAddData(data.addVolume, 3);
  GLogAddData(data.addVolumeSource);
  GLogAddData(data.addMaterial);
  GLogAddData(data.addMassKg, 3);
  GLogAddData(data.addBrix, 1);
  GLogAddData(data.addSG, 4);
  GLogAddData(data.addSugarsKg, 3);
  GLogAddData(data.addABV, 2);
  GLogAddData(data.addExtractG, 1);
  GLogAddData(data.addEthanolG, 1);
  GLogAddData(data.addCO2Factor, 3);
  GLogAddData(data.addOEeq, 3);
  GLogAddData(data.addSGAfter, 5);
  if (data.addHeadspaceShift >= 0) GLogAddData(data.addHeadspaceShift);
  else GLogAddData("");
  GLogAddData(data.addNote);
  GLogAddData(data.co2NotCounted, 3);
  GLogAddData(data.sgMeasured, 4);
  GLogAddData(data.sgBefore, 5);
  GLogAddData(data.co2AdjustMols, 3);
  GLogAddData(data.co2AdjustPrevMols, 3);
  GLogAddData(data.flowLevelCandidate, 4);
  GLogAddData(data.volumeRefBefore, 3);
  GLogAddData(data.volumeRefAfter, 3);
  GLogAddData(data.rebaseHeadspace, 3);
  GLogAddData(data.rebaseHeadspaceSE, 3);
  GLogAddData(data.rebaseSlope, 4);
  GLogAddData(data.rebaseSlopeSE, 4);
  if (data.rebaseVents >= 0) GLogAddData(data.rebaseVents);
  else GLogAddData("");
  GLogAddData(data.rebaseSGAfter, 5);
  GLogAddData(data.dropStartToEndSeconds, 1);
  GLogAddData(data.dropEndToEndSeconds, 1);
  GLogAddData(data.pressureMin, 6);
  GLogSend();
}
