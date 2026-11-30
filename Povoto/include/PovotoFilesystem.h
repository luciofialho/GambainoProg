#ifndef POVOTO_FILESYSTEM_H
#define POVOTO_FILESYSTEM_H

#include <LittleFS.h>

// The old partition table has only "spiffs". In that case both functions
// return the same filesystem, so one firmware can run on unmigrated devices.
bool povotoFilesystemBegin();
bool povotoHasSeparateDataFS();
fs::LittleFSFS &povotoWebFS();
fs::LittleFSFS &povotoDataFS();

// Fixed-size records kept as files (/store/<name>) of the data filesystem, for blocks too
// large for the 20 KB NVS (docs/NVS-storage.md). A record of another size reads as missing.
bool readDataRecord(const char *name, void *data, size_t size);
bool writeDataRecord(const char *name, const void *data, size_t size);
void removeDataRecord(const char *name);
// The records are written by the web task and the loop: read/write/remove run under one
// recursive lock. A caller that caches what a record holds takes it around the check, the write
// and the cache update (writeDailyHeadspaceRecord).
class DataRecordLock {
public:
  DataRecordLock();
  ~DataRecordLock();
  DataRecordLock(const DataRecordLock &) = delete;
  DataRecordLock &operator=(const DataRecordLock &) = delete;
};
// Erases what an older firmware left in the NVS for a record now kept in a file: one key of
// a namespace, or the whole namespace when key is NULL. Does nothing when it is not there.
void eraseLegacyNvs(const char *nvsNamespace, const char *key);

#endif
