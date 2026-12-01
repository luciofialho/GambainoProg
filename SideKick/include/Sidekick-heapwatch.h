#ifndef SIDEKICK_HEAPWATCH_H
#define SIDEKICK_HEAPWATCH_H
#include <stddef.h>

// Failed heap allocations, with the send LogSend was doing at the time
// (cloud, Google, Brewfather, mail), and the least free byte heap seen during
// each send. The byte heap (MALLOC_CAP_8BIT) is what TLS uses; it is ~40 KB
// smaller than ESP.getFreeHeap(), which also counts the IRAM heap.

enum HeapPhase { PHASE_IDLE, PHASE_MAIL, PHASE_GOOGLE, PHASE_BREWFATHER, PHASE_CLOUD, PHASE_COUNT };

void heapWatchBegin();               // setup(), early
void heapWatchPhase(HeapPhase phase); // LogSend, before each send (PHASE_IDLE after)
void appendHeapWatchStatus(char *st, size_t size);

#endif
