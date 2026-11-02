#include "BatchStats.h"

#include "Additions.h"
#include "PovotoCommon.h"
#include "PovotoData.h"
#include "PressureControl.h"
#include "SGReadings.h"
#include "TemperatureControl.h"

static void duration(char *out, size_t size, long seconds) {
  if (seconds < 0) seconds = 0;
  snprintf(out, size, "%ld:%02ld:%02ld", seconds / 3600, (seconds / 60) % 60, seconds % 60);
}

static void molsAndGrams(char (&out)[2][24], double mols) {
  snprintf(out[0], sizeof(out[0]), "%.3f", mols);
  snprintf(out[1], sizeof(out[1]), "%.1f", mols * 44.01);
}

void batchStatsTexts(BatchStatsTexts &out) {
  snprintf(out.tempMode, sizeof(out.tempMode), "%s",
           ChillHeatMode == FMTCHILL ? "Chill" : ChillHeatMode == FMTHEAT ? "Heat" : "Idle");
  duration(out.chillTime, sizeof(out.chillTime), CountersData.totalChillTime);
  duration(out.heatTime, sizeof(out.heatTime), CountersData.totalHeatTime);
  snprintf(out.headspaceVolume, sizeof(out.headspaceVolume), "%.2f", CountersData.headSpaceVolume);
  snprintf(out.dumpedVolume, sizeof(out.dumpedVolume), "%.2f", CountersData.dumpedVolume);
  snprintf(out.addedVolume, sizeof(out.addedVolume), "%.2f", additionsVolumeL());
  snprintf(out.dumpCount, sizeof(out.dumpCount), "%lu", (unsigned long)CountersData.dumpCount);
  snprintf(out.additionCount, sizeof(out.additionCount), "%u", (unsigned)additionsTotals().count);
  snprintf(out.reliefCount, sizeof(out.reliefCount), "%lu", (unsigned long)CountersData.totalReliefCount);
  molsAndGrams(out.co2Headspace, headSpaceCO2Mols);
  molsAndGrams(out.co2Solution, CountersData.CO2InSolution);
  molsAndGrams(out.co2Vented, CountersData.totalMolsEjected);
  molsAndGrams(out.co2Adjust, sgAdjustmentMols());
  // ABV of the fermentation, of the additions and the total (the main screen's).
  out.abvFermentation[0] = out.abvAdded[0] = out.abvTotal[0] = '\0';
  if (modeIsOffLike(SetPointData.mode)) return;
  float sg, abv, addedAbv;
  estimateFermentation(currentFermentationInputs(), sg, abv, &addedAbv);
  snprintf(out.abvFermentation, sizeof(out.abvFermentation), "%.2f", beerABV - addedAbv);
  snprintf(out.abvAdded, sizeof(out.abvAdded), "%.2f", addedAbv);
  snprintf(out.abvTotal, sizeof(out.abvTotal), "%.2f", beerABV);
}
