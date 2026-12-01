#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include "Sidekick-heapwatch.h"

namespace {
const char *const PHASE_NAMES[PHASE_COUNT] = {"other", "mail", "Google", "Brewfather", "cloud"};

portMUX_TYPE watchMux = portMUX_INITIALIZER_UNLOCKED;
volatile HeapPhase phase = PHASE_IDLE;
// Under watchMux.
unsigned long failures[PHASE_COUNT] = {};
size_t lastFailSize = 0;
uint32_t lastFailCaps = 0;
char lastFailTask[16] = "";
HeapPhase lastFailPhase = PHASE_IDLE;
unsigned long lastFailMs = 0;

// The heap API only keeps the least free since boot. When it went down during
// a send, that send set the new low: kept per send (SIZE_MAX = never set it).
size_t phaseLow[PHASE_COUNT];
size_t minAtPhaseStart = SIZE_MAX;

// Any task, inside the allocator: keep it short, no allocation, no printing.
void onAllocFailed(size_t size, uint32_t caps, const char *) {
  const char *task = pcTaskGetTaskName(nullptr);
  portENTER_CRITICAL_SAFE(&watchMux);
  const HeapPhase current = phase;
  ++failures[current];
  lastFailSize = size;
  lastFailCaps = caps;
  strlcpy(lastFailTask, task ? task : "?", sizeof(lastFailTask));
  lastFailPhase = current;
  lastFailMs = millis() | 1UL;
  portEXIT_CRITICAL_SAFE(&watchMux);
}

void closePhase() {
  const size_t low = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
  portENTER_CRITICAL(&watchMux);
  if (low < minAtPhaseStart && low < phaseLow[phase]) phaseLow[phase] = low;
  minAtPhaseStart = low;
  portEXIT_CRITICAL(&watchMux);
}
} // namespace

void heapWatchBegin() {
  for (int i = 0; i < PHASE_COUNT; ++i) phaseLow[i] = SIZE_MAX;
  minAtPhaseStart = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
  heap_caps_register_failed_alloc_callback(onAllocFailed);
}

void heapWatchPhase(HeapPhase next) {
  if (next >= PHASE_COUNT) next = PHASE_IDLE;
  closePhase();
  phase = next;
}

void appendHeapWatchStatus(char *st, size_t size) {
  char line[200];
  unsigned long counts[PHASE_COUNT];
  size_t lows[PHASE_COUNT];
  char task[sizeof(lastFailTask)];
  portENTER_CRITICAL(&watchMux);
  memcpy(counts, failures, sizeof(counts));
  memcpy(lows, phaseLow, sizeof(lows));
  const size_t failSize = lastFailSize;
  const uint32_t failCaps = lastFailCaps;
  strlcpy(task, lastFailTask, sizeof(task));
  const HeapPhase failPhase = lastFailPhase;
  const unsigned long failMs = lastFailMs;
  portEXIT_CRITICAL(&watchMux);

  strlcpy(line, "Byte heap low point by send:", sizeof(line));
  for (int i = 0; i < PHASE_COUNT; ++i) {
    const size_t used = strlen(line);
    if (lows[i] == SIZE_MAX) snprintf(line + used, sizeof(line) - used, " %s -", PHASE_NAMES[i]);
    else snprintf(line + used, sizeof(line) - used, " %s %u", PHASE_NAMES[i], (unsigned)lows[i]);
  }
  strlcat(line, "<br>", sizeof(line));
  strlcat(st, line, size);

  unsigned long total = 0;
  for (int i = 0; i < PHASE_COUNT; ++i) total += counts[i];
  if (!total) {
    strlcat(st, "Failed allocations: none<br>", size);
    return;
  }
  strlcpy(line, "Failed allocations:", sizeof(line));
  for (int i = 0; i < PHASE_COUNT; ++i) {
    const size_t used = strlen(line);
    snprintf(line + used, sizeof(line) - used, " %s %lu", PHASE_NAMES[i], counts[i]);
  }
  strlcat(line, "<br>", sizeof(line));
  strlcat(st, line, size);
  snprintf(line, sizeof(line), "&nbsp;&nbsp;last: %u bytes (caps 0x%X), task %s, during %s, %lu s ago<br>",
           (unsigned)failSize, (unsigned)failCaps, task, PHASE_NAMES[failPhase], (millis() - failMs) / 1000UL);
  strlcat(st, line, size);
}
