#ifndef POVOTOPAGES_H
#define POVOTOPAGES_H

void handleUserConfigPage(AsyncWebServerRequest *request);
void handleUserConfigUpdate(AsyncWebServerRequest *request);

// Web interface handlers
void handleMainMenu(AsyncWebServerRequest *request);
void sendWebPageFile(AsyncWebServerRequest *request, const char *path, const char *contentType);
void handleGraphsPage(AsyncWebServerRequest *request);
void handleGraphsMeta(AsyncWebServerRequest *request);
void handleGraphsCSV(AsyncWebServerRequest *request);
void handleGraphsGenerateDemo(AsyncWebServerRequest *request);
void handleDashboardPage(AsyncWebServerRequest *request);
void handleDashboardStatus(AsyncWebServerRequest *request);

void handleFMTDataPage(AsyncWebServerRequest *request);
void handleFMTDataUpdate(AsyncWebServerRequest *request);
void handleFMTDataSave(AsyncWebServerRequest *request);
void handleFMTDataLoad(AsyncWebServerRequest *request);
void handleDallasScan(AsyncWebServerRequest *request);
void handleDallasIdentify(AsyncWebServerRequest *request); // GET result, POST address= start
// Sends an error page and returns true when a save failed since saveMark (storageFailureCount()).
bool sendIfSaveFailed(AsyncWebServerRequest *request, uint32_t saveMark);

void handleCalibrationDataPage(AsyncWebServerRequest *request);
void handleCalibrationCurrentRefresh(AsyncWebServerRequest *request);
void handleCalibrationDataUpdate(AsyncWebServerRequest *request);
void handleSensorZeroStart(AsyncWebServerRequest *request);
void handleSensorZeroAbort(AsyncWebServerRequest *request);
void handleSensorZeroSave(AsyncWebServerRequest *request);
void handleSensorPointBStart(AsyncWebServerRequest *request);
void handleSensorPointBSave(AsyncWebServerRequest *request);
void handleVentingTestStart(AsyncWebServerRequest *request);
void handleVentingTestAbort(AsyncWebServerRequest *request);
void handleVentingTestContinue(AsyncWebServerRequest *request); // POST /calibration/venting/continue: second stage
void handleVentingTestSave(AsyncWebServerRequest *request);
void handleValveCleaningStart(AsyncWebServerRequest *request);
void handleValveCleaningAbort(AsyncWebServerRequest *request);
void handleExpansionTankStart(AsyncWebServerRequest *request);
void handleExpansionTankAbort(AsyncWebServerRequest *request);
void handleExpansionTankSave(AsyncWebServerRequest *request);
void handleLeakHoldStart(AsyncWebServerRequest *request);
void handleLeakHoldAbort(AsyncWebServerRequest *request);
void handleHoldTestStart(AsyncWebServerRequest *request);
void handleHoldTestAbort(AsyncWebServerRequest *request);
void handleZeroDriftStart(AsyncWebServerRequest *request);
void handleZeroDriftStop(AsyncWebServerRequest *request);
void handleZeroDriftSave(AsyncWebServerRequest *request);

void handleBatchDataPage(AsyncWebServerRequest *request);
void handleBatchDataUpdate(AsyncWebServerRequest *request);

void handleCountersDataPage(AsyncWebServerRequest *request);
void handleCountersDataUpdate(AsyncWebServerRequest *request);

void handleSetPointDataPage(AsyncWebServerRequest *request);
void handleSetPointDataUpdate(AsyncWebServerRequest *request);
void handleAutoSetpointUpdate(AsyncWebServerRequest *request);
void handleAutoSetpointReset(AsyncWebServerRequest *request);
void handleAutoSetpointTrigger(AsyncWebServerRequest *request);
void handleAutoSetpointExport(AsyncWebServerRequest *request);
void handleAutoSetpointImport(AsyncWebServerRequest *request);

void handleControlDataPage(AsyncWebServerRequest *request);
void handleControlDataUpdate(AsyncWebServerRequest *request);
void handleControlAuto(AsyncWebServerRequest *request);
void handleControlReliefOnce(AsyncWebServerRequest *request);
void handleDebugParamsPage(AsyncWebServerRequest *request);
void handleDebugParamsUpdate(AsyncWebServerRequest *request);
void handleDebugCloudUpdate(AsyncWebServerRequest *request);

void handleTasksPage(AsyncWebServerRequest *request);
void handleTaskStart(AsyncWebServerRequest *request);
void handleTaskActive(AsyncWebServerRequest *request);
void handleTaskFinish(AsyncWebServerRequest *request);
void handleTaskCancel(AsyncWebServerRequest *request);

#endif
