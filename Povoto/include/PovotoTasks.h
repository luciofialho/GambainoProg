#ifndef POVOTOTASKS_H
#define POVOTOTASKS_H

#include <Arduino.h>

#define TASK_TIMEOUT_MIN 10

extern byte taskWindowType;
extern unsigned long taskWindowEndTime;
extern unsigned long lastTaskMillis;

void startDumpTask();
void startGasTask();
void startLiquidTask();
void startDryHoppingTask();
void startDynamicHoppingTask();
// SG sample (docs/sg-readings.md): a Dump task named "SG sample"; its end
// leaves the SG reading waiting for the measured SG, its cancel removes it.
void startSGSampleTask();
bool sgSampleTaskActive();

void endDumpTask();
void endGasTask();
void endLiquidTask();
void endDryHoppingTask();
void endDynamicHoppingTask();

void checkTaskExpiration();
// Pressure samples after a task; sends its Task log row after the last one.
void collectTaskLogSamples();
// Ends the task window without its end-of-task processing (Conditioning entry).
void cancelActiveTask();
// Tasks are blocked in Conditioning (docs/conditioning.md).
bool tasksAllowed();
// A task between its start and its end (the rest window after it does not count).
bool isTaskRunning();

#endif // POVOTOTASKS_H
