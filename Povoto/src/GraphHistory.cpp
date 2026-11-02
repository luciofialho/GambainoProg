#include "GraphHistory.h"
#include "PovotoFilesystem.h"

#include <LittleFS.h>
#include <IOTK_NTP.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "PovotoData.h"
#include "PressureControl.h"
#include "PovotoCommon.h"

namespace {
constexpr char HISTORY_FILE[] = "/graph-history.bin";
constexpr char HISTORY_TEMP[] = "/graph-history.tmp";
constexpr char HISTORY_BACKUP[] = "/graph-history.bak";
constexpr uint32_t HISTORY_MAGIC = 0x32484750UL; // PGH2
constexpr uint32_t MIN_VALID_EPOCH = 1577836800UL; // 2020-01-01
constexpr uint32_t MAX_AGE_SECONDS = 62UL * 24UL * 60UL * 60UL;

struct HistoryRecord {
  uint32_t magic;
  uint32_t batchKey;
  GraphHistoryPoint point;
  uint32_t checksum;
};
static_assert(sizeof(GraphHistoryPoint) == 44, "Unexpected graph point layout");
static_assert(sizeof(HistoryRecord) == 56, "Unexpected graph record layout");

// Format before the SG readings (PGH1): converted once at boot.
constexpr uint32_t HISTORY_MAGIC_V1 = 0x31484750UL; // PGH1
struct HistoryRecordV1 {
  uint32_t magic;
  uint32_t batchKey;
  uint32_t epoch;
  float sg, temperature, temperatureSetpoint, pressure, pressureSetpoint, co2Rate, abv;
  uint32_t flags;
  uint32_t checksum;
};
static_assert(sizeof(HistoryRecordV1) == 48, "Unexpected PGH1 record layout");

GraphHistoryPoint *points = nullptr;
SemaphoreHandle_t historyMutex = nullptr;
uint16_t first = 0;
uint16_t count = 0;
uint16_t nextFileSlot = 0;
uint32_t lastEpoch = 0;
uint32_t batchKey = 0;
bool ready = false;

float smoothStep(float value) {
  if (value <= 0.0f) return 0.0f;
  if (value >= 1.0f) return 1.0f;
  return value * value * (3.0f - 2.0f * value);
}

uint32_t fnv1a(const uint8_t *data, size_t length, uint32_t hash = 2166136261UL) {
  for (size_t i = 0; i < length; ++i) hash = (hash ^ data[i]) * 16777619UL;
  return hash;
}

uint32_t currentBatchKey() {
  // Batch date/name may be corrected while a batch is running. A deliberate
  // new-batch operation clears the file even if the number is reused.
  return fnv1a(reinterpret_cast<const uint8_t *>(&BatchData.batchNumber),
               sizeof(BatchData.batchNumber));
}

uint32_t recordChecksum(const HistoryRecord &record) {
  return fnv1a(reinterpret_cast<const uint8_t *>(&record),
               offsetof(HistoryRecord, checksum));
}

int comparePoints(const void *a, const void *b) {
  const uint32_t left = static_cast<const GraphHistoryPoint *>(a)->epoch;
  const uint32_t right = static_cast<const GraphHistoryPoint *>(b)->epoch;
  return (left > right) - (left < right);
}

void appendPoint(const GraphHistoryPoint &point) {
  if (count == GRAPH_HISTORY_CAPACITY) {
    first = (first + 1) % GRAPH_HISTORY_CAPACITY;
    --count;
  }
  points[(first + count) % GRAPH_HISTORY_CAPACITY] = point;
  ++count;
}

void discardExpired(uint32_t now) {
  while (count && now > points[first].epoch &&
         now - points[first].epoch > MAX_AGE_SECONDS) {
    first = (first + 1) % GRAPH_HISTORY_CAPACITY;
    --count;
  }
}

float validTemperature(float value) {
  return isfinite(value) && value != NOTaTEMP && value != 85.0f ? value : NAN;
}

GraphHistoryPoint capturePoint(uint32_t epoch) {
  GraphHistoryPoint point = {};
  point.epoch = epoch;
  point.sg = isfinite(beerSG) && beerSG > 0.8f && beerSG < 1.2f ? beerSG : NAN;
  point.temperature = validTemperature(ControlData.temperature);
  point.temperatureSetpoint = validTemperature(SetPointData.setPointTemp);
  point.pressure = pressureReadingValid() && isfinite(ControlData.pressure)
      ? ControlData.pressure : NAN;
  point.pressureSetpoint = isfinite(SetPointData.setPointPressure) &&
      SetPointData.setPointPressure >= 0.0f ? SetPointData.setPointPressure : NAN;
  point.abv = isfinite(beerABV) && beerABV >= 0.0f && beerABV < 30.0f
      ? beerABV : NAN;
  point.co2Rate = NAN;
  // Exactly the same inclusion rule as Brewfather's bpm field.
  const char *source = getCO2EvolutionSource();
  if (strcmp(source, "held") == 0) point.flags |= GRAPH_RATE_HELD;
  if (strcmp(source, "transition") == 0) point.flags |= GRAPH_RATE_TRANSITION;
  const float rate = getBeerCO2EvolutionGramsPerLiterPerDay();
  if (isfinite(rate) && rate > 0.0f && !co2RateInTransition()) point.co2Rate = rate;
  point.ventFlowPerLiter = float(CountersData.ventFlowPerLiter);
  point.co2AdjustPerLiter = float(CountersData.co2AdjustPerLiter);
  return point;
}

// Replaces the file with these points, in order (slots 0..n-1), through a
// temporary file and a backup, so a power loss keeps one complete history.
bool replaceHistoryFile(const GraphHistoryPoint *source, uint16_t n) {
  File file = povotoDataFS().open(HISTORY_TEMP, "w");
  bool saved = file;
  for (uint16_t i = 0; saved && i < n; ++i) {
    HistoryRecord record = {};
    record.magic = HISTORY_MAGIC;
    record.batchKey = batchKey;
    record.point = source[i];
    record.checksum = recordChecksum(record);
    saved = file.write(reinterpret_cast<const uint8_t *>(&record), sizeof(record)) == sizeof(record);
    if ((i & 63U) == 0U) vTaskDelay(1);
  }
  if (file) {
    file.flush();
    file.close();
  }
  saved = saved && povotoDataFS().exists(HISTORY_TEMP);
  if (saved) {
    File check = povotoDataFS().open(HISTORY_TEMP, "r");
    saved = check && check.size() == size_t(n) * sizeof(HistoryRecord);
    if (check) check.close();
  }
  const bool hadHistory = povotoDataFS().exists(HISTORY_FILE);
  if (saved && povotoDataFS().exists(HISTORY_BACKUP)) saved = povotoDataFS().remove(HISTORY_BACKUP);
  if (saved && hadHistory) saved = povotoDataFS().rename(HISTORY_FILE, HISTORY_BACKUP);
  if (saved) saved = povotoDataFS().rename(HISTORY_TEMP, HISTORY_FILE);
  if (!saved && hadHistory && povotoDataFS().exists(HISTORY_BACKUP) &&
      !povotoDataFS().exists(HISTORY_FILE))
    povotoDataFS().rename(HISTORY_BACKUP, HISTORY_FILE);
  if (saved) {
    if (hadHistory) povotoDataFS().remove(HISTORY_BACKUP);
  } else {
    povotoDataFS().remove(HISTORY_TEMP);
  }
  return saved;
}

// The file starts with a PGH1 record (format before the SG readings).
bool fileIsV1(File &file) {
  uint32_t magic = 0;
  const bool v1 = file.read(reinterpret_cast<uint8_t *>(&magic), sizeof(magic)) == sizeof(magic) &&
                  magic == HISTORY_MAGIC_V1;
  file.seek(0);
  return v1;
}

void loadV1Records(File &file) {
  const size_t slots = file.size() / sizeof(HistoryRecordV1);
  for (size_t slot = 0; slot < slots && slot < GRAPH_HISTORY_CAPACITY; ++slot) {
    HistoryRecordV1 old;
    if (file.read(reinterpret_cast<uint8_t *>(&old), sizeof(old)) != sizeof(old)) break;
    if (old.magic != HISTORY_MAGIC_V1 || old.batchKey != batchKey ||
        old.checksum != fnv1a(reinterpret_cast<const uint8_t *>(&old), offsetof(HistoryRecordV1, checksum)) ||
        old.epoch < MIN_VALID_EPOCH) continue;
    GraphHistoryPoint point = {};
    point.epoch = old.epoch;
    point.sg = old.sg;
    point.temperature = old.temperature;
    point.temperatureSetpoint = old.temperatureSetpoint;
    point.pressure = old.pressure;
    point.pressureSetpoint = old.pressureSetpoint;
    point.co2Rate = old.co2Rate;
    point.abv = old.abv;
    point.flags = old.flags;
    point.ventFlowPerLiter = point.co2AdjustPerLiter = NAN;
    appendPoint(point);
  }
}
} // namespace

GraphHistoryPoint graphCapturePoint(uint32_t epoch) {
  return capturePoint(epoch);
}

bool graphHistoryBegin() {
  if (ready) return true;
  if (!psramFound()) {
    Serial.println("[GRAPH] PSRAM unavailable; history disabled");
    return false;
  }
  points = static_cast<GraphHistoryPoint *>(heap_caps_malloc(
      sizeof(GraphHistoryPoint) * GRAPH_HISTORY_CAPACITY,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  historyMutex = xSemaphoreCreateMutex();
  if (!points || !historyMutex) {
    if (points) heap_caps_free(points);
    if (historyMutex) vSemaphoreDelete(historyMutex);
    points = nullptr;
    historyMutex = nullptr;
    Serial.println("[GRAPH] Cannot allocate history in PSRAM");
    return false;
  }

  batchKey = currentBatchKey();
  // If power failed between moving the old file aside and publishing the
  // generated history, restore the old file. A completed replacement wins.
  if (!povotoDataFS().exists(HISTORY_FILE) && povotoDataFS().exists(HISTORY_BACKUP))
    povotoDataFS().rename(HISTORY_BACKUP, HISTORY_FILE);
  if (povotoDataFS().exists(HISTORY_FILE) && povotoDataFS().exists(HISTORY_BACKUP))
    povotoDataFS().remove(HISTORY_BACKUP);
  if (povotoDataFS().exists(HISTORY_TEMP)) povotoDataFS().remove(HISTORY_TEMP);
  File file = povotoDataFS().open(HISTORY_FILE, "r");
  uint32_t newestEpoch = 0;
  bool convertV1 = false;
  if (file && fileIsV1(file)) {
    loadV1Records(file);
    file.close();
    convertV1 = true;
  } else if (file) {
    const size_t storedSlots = file.size() / sizeof(HistoryRecord);
    const size_t fileSlots = storedSlots < GRAPH_HISTORY_CAPACITY
        ? storedSlots : GRAPH_HISTORY_CAPACITY;
    for (size_t slot = 0; slot < fileSlots; ++slot) {
      HistoryRecord record;
      if (file.read(reinterpret_cast<uint8_t *>(&record), sizeof(record)) != sizeof(record)) break;
      if (record.magic != HISTORY_MAGIC || record.batchKey != batchKey ||
          record.checksum != recordChecksum(record) ||
          record.point.epoch < MIN_VALID_EPOCH) continue;
      appendPoint(record.point);
      if (record.point.epoch >= newestEpoch) {
        newestEpoch = record.point.epoch;
        nextFileSlot = (slot + 1) % GRAPH_HISTORY_CAPACITY;
      }
    }
    file.close();
  }
  if (count) {
    // Disk slots are circular; the public view is always chronological.
    qsort(points, count, sizeof(GraphHistoryPoint), comparePoints);
    first = 0;
    lastEpoch = points[count - 1].epoch;
    const uint32_t now = NTPEpoch();
    if (now >= MIN_VALID_EPOCH) discardExpired(now);
  }
  if (convertV1) {
    // Chronological from slot 0; without the SG-reading fields (NAN).
    const bool converted = replaceHistoryFile(points + first, count);
    nextFileSlot = converted ? count % GRAPH_HISTORY_CAPACITY : 0;
    Serial.printf("[GRAPH] PGH1 history %s to PGH2 (%u points)\n", converted ? "converted" : "NOT converted",
                  count);
    // Never append PGH2 records to PGH1 slots: the old points stay in PSRAM
    // until the next boot, and new samples start a new file.
    if (!converted) povotoDataFS().remove(HISTORY_FILE);
  }
  ready = true;
  Serial.printf("[GRAPH] restored %u points, PSRAM %u bytes, LittleFS %u/%u bytes\n",
                count, unsigned(sizeof(GraphHistoryPoint) * GRAPH_HISTORY_CAPACITY),
                unsigned(povotoDataFS().usedBytes()), unsigned(povotoDataFS().totalBytes()));
  return true;
}

void graphHistorySampleIfDue() {
  if (!ready || SetPointData.mode != MODE_FERMENTING) return;
  const uint32_t epoch = NTPEpoch();
  if (epoch < MIN_VALID_EPOCH || xSemaphoreTake(historyMutex, 0) != pdTRUE) return;
  if (currentBatchKey() != batchKey) {
    xSemaphoreGive(historyMutex);
    graphHistoryResetForNewBatch();
    return;
  }
  if (lastEpoch && epoch / GRAPH_HISTORY_INTERVAL_SECONDS <=
                       lastEpoch / GRAPH_HISTORY_INTERVAL_SECONDS) {
    xSemaphoreGive(historyMutex);
    return;
  }
  // Do not create a new, incomplete file over a recoverable pre-demo backup.
  if (!povotoDataFS().exists(HISTORY_FILE) && povotoDataFS().exists(HISTORY_BACKUP) &&
      !povotoDataFS().rename(HISTORY_BACKUP, HISTORY_FILE)) {
    xSemaphoreGive(historyMutex);
    return;
  }

  HistoryRecord record = {};
  record.magic = HISTORY_MAGIC;
  record.batchKey = batchKey;
  record.point = capturePoint(epoch);
  record.checksum = recordChecksum(record);
  File file = povotoDataFS().open(HISTORY_FILE, povotoDataFS().exists(HISTORY_FILE) ? "r+" : "w+");
  bool saved = file && file.seek(size_t(nextFileSlot) * sizeof(record)) &&
               file.write(reinterpret_cast<const uint8_t *>(&record), sizeof(record)) == sizeof(record);
  if (file) {
    file.flush();
    file.close();
  }
  if (saved) {
    appendPoint(record.point);
    discardExpired(epoch);
    lastEpoch = epoch;
    nextFileSlot = (nextFileSlot + 1) % GRAPH_HISTORY_CAPACITY;
  } else {
    static uint32_t lastWarning = 0;
    if (millis() - lastWarning > 60000UL) {
      Serial.println("[GRAPH] LittleFS write failed; sample will be retried");
      lastWarning = millis();
    }
  }
  xSemaphoreGive(historyMutex);
}

void graphHistoryResetForNewBatch() {
  if (!ready || xSemaphoreTake(historyMutex, portMAX_DELAY) != pdTRUE) return;
  first = count = nextFileSlot = 0;
  lastEpoch = 0;
  batchKey = currentBatchKey();
  if (!povotoDataFS().remove(HISTORY_FILE) && povotoDataFS().exists(HISTORY_FILE))
    Serial.println("[GRAPH] Could not remove previous batch history");
  povotoDataFS().remove(HISTORY_TEMP);
  povotoDataFS().remove(HISTORY_BACKUP);
  xSemaphoreGive(historyMutex);
}

uint16_t graphHistoryCount() {
  if (!ready || xSemaphoreTake(historyMutex, portMAX_DELAY) != pdTRUE) return 0;
  const uint32_t now = NTPEpoch();
  if (now >= MIN_VALID_EPOCH) discardExpired(now);
  const uint16_t result = count;
  xSemaphoreGive(historyMutex);
  return result;
}

bool graphHistoryGetPoint(uint16_t chronologicalIndex, GraphHistoryPoint &point) {
  if (!ready || xSemaphoreTake(historyMutex, portMAX_DELAY) != pdTRUE) return false;
  const uint32_t now = NTPEpoch();
  if (now >= MIN_VALID_EPOCH) discardExpired(now);
  const bool exists = chronologicalIndex < count;
  if (exists) point = points[(first + chronologicalIndex) % GRAPH_HISTORY_CAPACITY];
  xSemaphoreGive(historyMutex);
  return exists;
}

uint16_t graphHistoryCopyPoints(GraphHistoryPoint *destination, uint16_t capacity) {
  if (!ready || !destination || capacity == 0 ||
      xSemaphoreTake(historyMutex, portMAX_DELAY) != pdTRUE) return 0;
  const uint32_t now = NTPEpoch();
  if (now >= MIN_VALID_EPOCH) discardExpired(now);
  const uint16_t copied = count < capacity ? count : capacity;
  for (uint16_t i = 0; i < copied; ++i)
    destination[i] = points[(first + i) % GRAPH_HISTORY_CAPACITY];
  xSemaphoreGive(historyMutex);
  return copied;
}

// The cloud check (cloud/scripts/synthetic.mjs) repeats these formulas: keep
// both in step.
void graphSyntheticPoint(float day, GraphHistoryPoint &point) {
  constexpr float PI2 = 6.28318530718f;
  const float dailyPhase = PI2 * day;
  point = {};
  point.flags = GRAPH_SYNTHETIC;
  point.ventFlowPerLiter = point.co2AdjustPerLiter = NAN; // no SG-reading correction

  // Slow start, vigorous fermentation, then a progressively flatter tail.
  point.sg = GRAPH_SYNTHETIC_OG - 0.004f * smoothStep((day - 0.3f) / 1.6f)
                - 0.032f * smoothStep((day - 1.3f) / 8.8f)
                - 0.007f * smoothStep((day - 7.0f) / 7.0f);
  point.abv = 100.0f * (105.0f * (GRAPH_SYNTHETIC_OG - point.sg) / (100.0f - point.sg)
                        * (point.sg / 0.79f));

  // A raised temperature target near the end, with circadian and control
  // oscillations that make actual temperature visually distinguishable.
  point.temperatureSetpoint = day < 8.0f ? 19.0f : (day < 12.5f ? 20.0f : 21.0f);
  point.temperature = 19.0f + 1.0f * smoothStep((day - 8.0f) / 0.6f)
                      + 1.0f * smoothStep((day - 12.5f) / 0.6f)
                      + 0.14f * sinf(dailyPhase - 0.5f)
                      + 0.06f * sinf(PI2 * day * 5.0f);

  // Gradual spunding rise and a late pressure-target step as in the example.
  point.pressureSetpoint = 0.20f + 0.90f * smoothStep((day - 0.7f) / 7.8f)
                           + 0.55f * smoothStep((day - 13.25f) / 0.35f);
  point.pressure = point.pressureSetpoint
                   - 0.08f * expf(-day / 1.0f)
                   + 0.035f * sinf(PI2 * day * 1.7f);

  // Positive rate: one broad active-fermentation maximum and a small tail.
  const float mainPeak = (day - 4.5f) / 2.8f;
  const float tailPeak = (day - 9.0f) / 1.6f;
  point.co2Rate = 0.35f + 12.0f * expf(-0.5f * mainPeak * mainPeak)
                  + 1.2f * expf(-0.5f * tailPeak * tailPeak);
  // Mirror Brewfather's omission during temperature/pressure transitions.
  if ((day >= 8.0f && day < 8.7f) ||
      (day >= 12.5f && day < 13.2f) ||
      (day >= 13.25f && day < 13.7f)) {
    point.co2Rate = NAN;
    point.flags |= GRAPH_RATE_TRANSITION;
  }
}

bool graphHistoryGenerateDemo14Days() {
  if (!ready) return false;
  const uint32_t now = NTPEpoch();
  if (now < MIN_VALID_EPOCH) return false;
  if (xSemaphoreTake(historyMutex, portMAX_DELAY) != pdTRUE) return false;
  GraphHistoryPoint *generated = static_cast<GraphHistoryPoint *>(heap_caps_malloc(
      sizeof(GraphHistoryPoint) * GRAPH_HISTORY_DEMO_POINTS,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!generated) {
    xSemaphoreGive(historyMutex);
    return false;
  }

  const uint32_t firstEpoch = now - 14UL * 24UL * 60UL * 60UL;
  for (uint16_t i = 0; i < GRAPH_HISTORY_DEMO_POINTS; ++i) {
    GraphHistoryPoint &point = generated[i];
    graphSyntheticPoint(float(i) / 96.0f, point);
    point.epoch = firstEpoch + uint32_t(i) * GRAPH_HISTORY_INTERVAL_SECONDS;
  }

  // Write a complete replacement before touching the current history.
  const bool saved = replaceHistoryFile(generated, GRAPH_HISTORY_DEMO_POINTS);
  if (saved) {
    memcpy(points, generated, sizeof(GraphHistoryPoint) * GRAPH_HISTORY_DEMO_POINTS);
    first = 0;
    count = GRAPH_HISTORY_DEMO_POINTS;
    lastEpoch = generated[GRAPH_HISTORY_DEMO_POINTS - 1].epoch;
    nextFileSlot = GRAPH_HISTORY_DEMO_POINTS;
  } else {
    Serial.println("[GRAPH] Demo generation failed; original history kept");
  }
  heap_caps_free(generated);
  xSemaphoreGive(historyMutex);
  return saved;
}
