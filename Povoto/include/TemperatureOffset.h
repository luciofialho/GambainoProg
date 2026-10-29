#pragma once

// Half-band of the legacy cooling/heating hysteresis, in C. Separate from
// PovotoCommon.h so the Arduino-independent adaptive controller (and its PC
// bench) uses the same value.
#define FMTOFFSET 0.3
