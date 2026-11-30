#include "PovotoFilesystem.h"

#include <esp_partition.h>
#include <nvs.h>

namespace {
fs::LittleFSFS persistentFS;
bool separateDataFS = false;

bool partitionIsBlank(const esp_partition_t *partition) {
  uint8_t block[256];
  for (size_t offset = 0; offset < partition->size; offset += sizeof(block)) {
    const size_t length = partition->size - offset < sizeof(block)
                              ? partition->size - offset : sizeof(block);
    if (esp_partition_read(partition, offset, block, length) != ESP_OK) return false;
    for (size_t i = 0; i < length; ++i) {
      if (block[i] != 0xff) return false;
    }
  }
  return true;
}
}

static bool mountFilesystems() {
  const esp_partition_t *dataPartition = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "persist");
  separateDataFS = dataPartition != nullptr;

  // Never format on mount failure: an interrupted update or damaged partition
  // must not silently erase live fermentation history.
  if (!LittleFS.begin(false, "/webfs", 10, "spiffs")) return false;
  if (separateDataFS && !persistentFS.begin(false, "/persistfs", 10, "persist")) {
    // Only a fully erased partition may be initialized automatically. Never
    // format an existing filesystem merely because a mount failed.
    if (!partitionIsBlank(dataPartition) ||
        !persistentFS.begin(true, "/persistfs", 10, "persist")) {
      LittleFS.end();
      return false;
    }
  }
  return true;
}

// Mounts once; later calls return the same result (setup() mounts before the data is
// loaded and checks again where it reports the filesystem).
bool povotoFilesystemBegin() {
  static bool tried = false, mounted = false;
  if (!tried) {
    tried = true;
    mounted = mountFilesystems();
  }
  return mounted;
}

// Records: fixed-size binary files in /store of the data filesystem. The file is written
// under a temporary name and renamed, so a power loss leaves the old record or the new one.
static const char RECORD_DIRECTORY[] = "/store";

static SemaphoreHandle_t recordMutex() {
  static StaticSemaphore_t storage;
  static SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutexStatic(&storage);
  return mutex;
}

DataRecordLock::DataRecordLock() {
  xSemaphoreTakeRecursive(recordMutex(), portMAX_DELAY);
}

DataRecordLock::~DataRecordLock() {
  xSemaphoreGiveRecursive(recordMutex());
}

bool readDataRecord(const char *name, void *data, size_t size) {
  DataRecordLock lock;
  if (!povotoFilesystemBegin()) return false;
  char path[40];
  snprintf(path, sizeof(path), "%s/%s", RECORD_DIRECTORY, name);
  fs::LittleFSFS &files = povotoDataFS();
  if (!files.exists(path)) return false;
  File file = files.open(path, "r");
  if (!file) return false;
  const bool read = file.size() == size && file.read(static_cast<uint8_t *>(data), size) == size;
  file.close();
  return read;
}

bool writeDataRecord(const char *name, const void *data, size_t size) {
  DataRecordLock lock;
  if (!povotoFilesystemBegin()) return false;
  char path[40], temporary[44];
  snprintf(path, sizeof(path), "%s/%s", RECORD_DIRECTORY, name);
  snprintf(temporary, sizeof(temporary), "%s.tmp", path);
  fs::LittleFSFS &files = povotoDataFS();
  if (!files.exists(RECORD_DIRECTORY) && !files.mkdir(RECORD_DIRECTORY)) return false;
  File file = files.open(temporary, "w");
  if (!file) return false;
  const bool written = file.write(static_cast<const uint8_t *>(data), size) == size;
  file.close();
  if (!written) {
    files.remove(temporary);
    return false;
  }
  return files.rename(temporary, path);
}

void removeDataRecord(const char *name) {
  DataRecordLock lock;
  if (!povotoFilesystemBegin()) return;
  char path[40];
  snprintf(path, sizeof(path), "%s/%s", RECORD_DIRECTORY, name);
  fs::LittleFSFS &files = povotoDataFS();
  if (files.exists(path)) files.remove(path);
}

void eraseLegacyNvs(const char *nvsNamespace, const char *key) {
  nvs_handle_t handle;
  // Read-only first: opening for writing would create a namespace that is not there.
  if (nvs_open(nvsNamespace, NVS_READONLY, &handle) != ESP_OK) return;
  nvs_close(handle);
  if (nvs_open(nvsNamespace, NVS_READWRITE, &handle) != ESP_OK) return;
  const esp_err_t erased = key ? nvs_erase_key(handle, key) : nvs_erase_all(handle);
  if (erased == ESP_OK) {
    nvs_commit(handle);
    Serial.printf("NVS: erased %s%s%s (now kept in a file)\n", nvsNamespace, key ? "/" : "", key ? key : "");
  }
  nvs_close(handle);
}

bool povotoHasSeparateDataFS() { return separateDataFS; }

fs::LittleFSFS &povotoWebFS() { return LittleFS; }

fs::LittleFSFS &povotoDataFS() {
  return separateDataFS ? persistentFS : LittleFS;
}
