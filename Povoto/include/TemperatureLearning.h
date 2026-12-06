#pragma once

#include "AdaptiveTemperature.h"

void updateTemperatureLearning(AdaptiveTemperature::Controller &controller,
    bool allowed, bool suspended, bool sensorValid, AdaptiveTemperature::State state,
    bool timedPause, bool rampStep);
bool invalidateTemperatureLearning();
const char *temperatureLearningStorageStatus();
