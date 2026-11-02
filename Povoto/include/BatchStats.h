#ifndef BATCH_STATS_H
#define BATCH_STATS_H

#include <Arduino.h>

// Batch statistics as shown on the dashboard (web) and on the STAT tab of the
// TFT graph screen: the same texts in both (docs/web-dashboard.md).
struct BatchStatsTexts {
  char tempMode[8];
  char chillTime[16];   // hh:mm:ss, hours without limit
  char heatTime[16];
  char headspaceVolume[16];
  char dumpedVolume[16];
  char addedVolume[16];
  char dumpCount[12];
  char additionCount[8];
  char reliefCount[12];
  char co2Headspace[2][24];  // mol, g (44.01 g/mol)
  char co2Solution[2][24];
  char co2Vented[2][24];
  char co2Adjust[2][24];     // SG readings (docs/sg-readings.md)
  // Empty without a batch (Off, manual control), as the main screen's ABV.
  char abvFermentation[12];
  char abvAdded[12];
  char abvTotal[12];
};

void batchStatsTexts(BatchStatsTexts &out);

#endif // BATCH_STATS_H
