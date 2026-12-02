# NVS storage

Each read...FromEEPROM/write...ToNIV function directly calls Preferences
get/put methods. Each independent value has its own key. There are no field
registration tables or access dispatch functions.

`FMTData.adaptiveTemperature` is the boolean key `adaptiveTemp` in pvt_settings
(default false). JSON backup field: `adaptiveTemperature`; an older backup
keeps the current option. Learned response and center have a separate versioned,
checksummed 96-byte checkpoint in `pvt_temp/learn` (version 2; a version 1,
104-byte record is discarded), outside the Settings JSON
backup. It includes confidence, regulation phase, recovery duration, context
(target, mode, batch identity, vessel volume, sensor ROM and cooling/heating
settings; not the beer volumes)
and local NTP checkpoint time. Trend, active events and millis clocks stay in
RAM. Context changes and control resets invalidate it; factory reset and schema
rewrite explicitly clear it. Saves are limited to once per minute, with hourly
freshness checkpoints; failed invalidations retry every five seconds. Startup
restores once after stable sensor readings, rejects dated records older than
24 hours/future records, and keeps the complete checkpoint pending and untouched
while startup NTP is unavailable (including when new learning collects in RAM).
Once NTP arrives, new learning takes precedence; otherwise the dated checkpoint
is validated and restored. Only a checkpoint originally saved without a valid
timestamp uses drop-only recovery with reduced confidence after NTP arrives.
See docs/adaptive-temperature.md for the full policy.

FMTData.heater contains enabled, onMinutes and offMinutes and is stored as one
blob. FMTData.coolingCycle is also one blob. Counters are individual values;
totalMolsEjected and CO2InSolution use getDouble/putDouble (8 bytes).
CountersData.dailyHs (24-hour headspace average, 24 hourly bins + held value,
244 bytes) is the blob `dailyHs`; a different size or non-finite sums restart
it empty. Besides writeCountersDataToNIV(), writeDailyHeadspaceToNIV() writes
only this key, on a new hour, a rebase (dump) or a clear (liquid, dry/dynamic
hopping). See docs/spec_headspace_24h.md.
CountersData.co2RateHeld / co2RateHeldAt (keys `co2RateHeld`, `co2RateAt`) keep
the last gCO2/L/d from a mature window and its NTP time; see docs/gco2-rate.md.
CountersData.co2DissolvedMode (key `co2Mode`, 0..3; other values read as 2)
and co2ArmedAt (key `co2ArmedAt`) keep the dissolved-CO2 state; see
docs/dissolved-co2.md.
FMTData.co2TransferTime and the supersaturation fields were removed without a
schema change: their keys (`co2TransferTime`, `supersatTauD`, `supersatTauA`,
`co2Supersat`) may stay unused in NVS.
The expansion-tank fields of the te-final tag were removed without a schema
change: their keys (`expTimeA`, `expTimeB`, `targetResidual`, `kCO2`, `kAir`,
`flowCO2Air`, `ventResidualA`..`C`, `reliefVolume`, `dallasExpTank`) stay in
pvt_settings, unused, for a fallback to the tag (docs/sem-te-plano.md, section 1).
A schema rewrite copies them back after clearing the namespace. Never reuse
these keys with another meaning.
Pressure limits (Settings page): `maxPressure` (security pressure, above 2.0 and up to 2.3 bar; an invalid value
falls back to 2.3) and `maxSetPress` (highest pressure set point, default and limit 2.0, always below
`maxPressure`; a missing or invalid value falls back to the default kept below `maxPressure`). `number`
(Povoto number) is 0 to 99; an invalid value falls back to 0. `lastExpTankVol` is the last expansion tank volume typed on the
fermenter volume routine (initial value of its field).
pvt_user: `brightness` (display) and `ledBrightness` (RGB status LED), 1 to 10; a missing or invalid
`ledBrightness` falls back to 10 (full brightness).
Direct vent (docs/vent.md): `ventDrop`, `flowLevel` (floats; `ventMinSec`, `ventSafeDrop` and
`liquidGasMass` are no longer read or written and stay in NVS, unused) and the blobs `ventFlow2` / `ventFlowRef2`
(VentModel::Curve, 20 bytes: k, beta, pMin, pMax, epoch); a blob of another
size or an invalid curve keeps the default curve (fit of the 22/10/2026 tests, after the leak repair) and no reference.
The blobs `ventPhi` / `ventPhiRef` (VentModel::ExponentFit, 52 bytes, 02/12/2026: the post-relief exponent
phi = a + b P + c t of a venting test with its standard errors, rms, P and t ranges, reading delay, count and
date) are saved with the curve and its reference; a missing key, another size or an invalid fit = none (the
reserve `ventExponent` is used).
The blobs `ventCurve` / `ventRefCurve` of the cubic curve (32 bytes) and `ventFlow` / `ventFlowRef` of the (k, beta, t0)
curve (24 bytes) are no longer read or written and stay in NVS, unused, for the fallback firmware.
FMTData.dallasAddress holds the Dallas ROM address of each thermometer role,
one 8-byte blob per role: `dallasFerm` (fermenter), `dallasEnv` (environment),
`dallasHeadspace` (headspace); zeros = not assigned (`dallasExpTank` is kept, unused). A missing key or a
different size reads as not assigned, so roles can be added or retired without
touching the others. FMTData.fermenterThermometerOffset (key `fermOffset`,
float, -6 to 6 C, missing or invalid = 0) is added to the fermenter reading and
zeroed when its ROM changes. See docs/thermometers.md.
CountersData.co2CorrectionDebt (key `co2Debt`, double) keeps the debt of the
produced-CO2 integral across reboots; see docs/gco2-rate.md.
CountersData.co2TransStart / co2TransDir / co2TransHenryRef / co2TransRate /
co2TransRateAt / co2TransReliefAt (keys `co2TrStart`, `co2TrDir`, `co2TrHenry`,
`co2TrRate`, `co2TrRateAt`, `co2TrRelief`) keep the gCO2/L/d transition. A
missing `co2TrStart` reads as 1: a transition starts at the next sample.
See docs/gco2-rate.md.

To add a field, declare it and its default, then add its get/put calls to the
corresponding read/write functions. Keep keys within the NVS 15-character limit.
For any field added to `FMTData_t` or `UserConfigurationData_t`, also update
both `savePovotoSettingsBackup()` and `loadPovotoSettingsBackup()` in
`PovotoSettingsBackup.cpp`. These routines generate
and read the `povoto-settings.json` browser download; the file is not kept in
LittleFS. Import trusts exported values and does not repeat the page
validations. Fields absent from an older backup retain the current value on the
device; fields no longer used by the firmware are ignored. The backup JSON
version is informational and is accepted across versions.
To remove a field, remove its declaration and get/put calls. Increment
PVT_NVS_SCHEMA_VERSION (in PovotoData.h) when obsolete keys should be removed.
Version 0 is reserved for missing/incomplete storage.

At startup all five active namespaces are read into RAM first. If
FMTData.nvsSchemaVersion differs from PVT_NVS_SCHEMA_VERSION, all five active
namespaces are cleared and rewritten using those RAM values. The new version
is persisted in pvt_settings/schemaVersion only after all writes succeed.
Equal versions cause no clear/rewrite. Failed rewrites are retried next boot.
Power loss may leave some fields at defaults; this operation is not atomic.
Peers is not cleared. The old povoto namespace, read by no current code, is
erased at every boot (2026-11-12, to give its entries back to the full NVS).
Wi-Fi settings are stored separately in `iotk_wifi` (library IOTK_WifiConfig:
`ssid`, `pass`, `channel`, `ipfixed`, `ip`, `prefix`, `gw`, `dns1`, `dns2`) and
are not touched by schema rewrites. While `iotk_wifi` has no `ssid`, the network
of the legacy `pvt_wifi` (`ssid`, `password`) is copied into it once; once
`iotk_wifi` has an `ssid`, `pvt_wifi` is erased too (PovotoWifi.cpp), so an
older firmware flashed back needs its Wi-Fi set up again.
Write functions return bool so the rewrite can detect storage failures.

The previous type/version-wrapped records are not migrated. Incompatible or
missing records use defaults. Group blobs are checked for size and valid times.
Namespaces remain pvt_settings, pvt_user, pvt_batch, pvt_setpoint
and pvt_counters. The local Wi-Fi configuration uses iotk_wifi.

`POST /factoryreset` clears every Povoto namespace, including iotk_wifi and pvt_wifi, then
persists the factory defaults for the data namespaces.

Run structural checks with: python tests/check_storage_schema.py

Record files (2026-11-12). The NVS partition has 20 KB: 504 usable 32-byte
entries, of which the system (`phy`, `nvs.net80211`) takes about 140. A full NVS
refuses every changed value, and it was full (seen on FMT1: the thermometer
offset did not persist). The large blocks therefore left the NVS for fixed-size
binary files in `/store` of the data filesystem (`readDataRecord()` /
`writeDataRecord()` in PovotoFilesystem.cpp: written under a temporary name and
renamed; a file of another size reads as missing). Nothing was migrated: what
the older firmware left in the NVS is erased at boot (`eraseLegacyNvs()`), so
the first boot of this version starts with no rules, an empty feedback store
and an empty daily headspace. The filesystems are mounted before
`povotoDataInit()` for this.

| Record | File | Before |
|---|---|---|
| Triggered action rules and trigger times | `/store/autosp.bin` | namespace `pvt_autosp` |
| Feedback store | `/store/feedback.bin` | namespace `pvt_feedback` |
| Daily headspace (24 h) | `/store/dailyhs.bin` | `pvt_counters/dailyHs` |
| Material additions | `/store/additions.bin` | `pvt_counters/additions` |
| SG readings | `/store/sgreadings.bin` | `pvt_counters/sgReadings` |
| Volume rebases (2026-12) | `/store/rebases.bin` | (new) |

Schema 4 (2026-11-12): floats and doubles of the five data namespaces are stored
as integers holding their bits (`putUInt` / `putULong64`, 1 entry) instead of
the Preferences blob (3 entries), through `PovotoStore` in PovotoData.cpp; key
names are unchanged and the values are identical bit for bit. The reader takes
either form, so the schema 3 blobs load and the schema rewrite converts them.
About 45 keys: some 90 entries freed.

Rule (2026-11-12): the NVS keeps numbers and short keys only. A blob or string
larger than a few entries (more than ~64 bytes), or one that grows with use,
goes to a record file in `/store` (`readDataRecord()` / `writeDataRecord()`),
not to the NVS. Costs: a number takes 1 entry; a blob 2 + one per 32 bytes; a
string 1 + one per 32 bytes with its terminator; a namespace 1. Rewriting a
blob needs free room for its new copy before the old one is released.

NVS budget: `python tests/check_storage_schema.py` adds up every key the
Povoto writes (each blob and string at its largest size, declared in
`NVS_ITEM_BYTES` and tied to the code by `static_assert` in PovotoData.cpp),
one entry per namespace, the Wi-Fi/radio/peers allowance measured on FMT1
(185) and the largest item once more for its rewrite, and fails above 400 of
the 504 usable entries (about 80%). A new blob or string key without a size in
`NVS_ITEM_BYTES` also fails.

Save failures (2026-11-12). Every save of the persisted data (the `write*ToNIV()`
functions, the record files and the temperature learning) reports its result to
`noteStorageWrite()` in PovotoData.cpp, which counts failures and keeps the last
one (what and when). The pages that save take `storageFailureCount()` before
saving and answer with an "Applied but NOT saved" page when it moved
(`sendIfSaveFailed()`); the menu shows the last failure, which covers saves made
in the background, from the TFT or applied later by the main loop. `/getstatus`
shows the failure line and the NVS occupancy (`formatNvsStatus()` of
IOTK_ESPAsyncServer, also in the SideKick and BrewCore status pages): entries
used, free beyond the reserve page, and "NVS FULL" when only the reserve is left.

Triggered action rules (internally "automatic set points", AutoSetpoints.cpp):
one record with the eight rules (NAN = empty field) and their trigger times
(local NTP epoch, 0 = not triggered). Saving definitions writes the trigger
times as they are in RAM, so it never re-arms a rule. Stored rules that fail
validation are dropped on load, with their trigger time; a record whose size
differs (older `AutoSetpointRule_t` layout) is dropped whole. Starting a new
batch clears all trigger times. The record is rewritten with the namespaces on
schema change and factory reset, and is not part of `povoto-settings.json`
(rules have their own XML export).

The cloud keeps "Accept cloud edits" in `pvt_cloud` (`edits`, default true,
CloudSync.cpp; User Configuration page). The cloud log keeps its synthetic-log setting
in `pvt_cloud` (CloudLog.cpp):
`synth` (bool) and `synthStart` (local epoch of profile day 0). It is a
debug-only setting, outside the schema rewrite, factory reset and
`povoto-settings.json`. See docs/cloud-log.md.

Schema 2 merges calibration fields into FMTData/pvt_settings. The retired
pvt_calib namespace is cleared on schema change, with no migration. The
pressure conversion is a straight line through points A and B; the keys `p2Bar` and `p2Current` of the former third
point are no longer read or written and stay in NVS, unused.
The zero drift compensation adds `p0Celsius` and `p1Celsius` (reference
temperatures of points A and B, NAN = unknown) and `driftSlope` (mbar/C, 0 =
off); missing keys read as unknown and off (docs/pressure-sensor-zero.md).
`FMTData.pressureSensorDisabled` is the boolean key `pressDisabled` (default
false; docs/pressure-sensor-disabled.md). It is not in the JSON backup: a
restore keeps the current state.

Material additions (docs/additions.md) add doubles to pvt_counters: `addDilution`
(1 = none), `addExtractGL`, `addEthanolGL`, `addPoolGL`, `addPoolExcGL` and
`addCO2ExcGL` (missing keys read as no additions). The list of additions (one
83-byte `AdditionEntry_t` per addition, up to 16) is the record file
`/store/additions.bin` (the whole `AdditionsRecord_t`, 1329 bytes; another size
or a count above 16 reads as empty), written only when an addition is
registered or undone and emptied at a new batch and at a factory reset. Until
2026-11-12 it was the blob `additions` of pvt_counters (up to 44 NVS entries),
erased at boot without migration. The former `addedPlato`
key of pvt_batch is no longer read or written.

Air and reference volume (docs/vent.md section 4, docs/volume-rebase.md, 2026-12-02) add to
pvt_counters the floats `airRef` (partial pressure of the air of the filling at the batch's start
temperature, bar abs; missing = 0, no air tracked) and `vRef` (reference beer volume, L; missing or not
positive = NAN, fixed at the next vent). The volume rebases are the record file `/store/rebases.bin` (the
whole `VolumeRebaseRecord_t`, up to 8 entries; another size or a count above 8 reads as empty), written at
each rebase and emptied at a new batch. `co2MolsPerLiter` keeps its meaning for the fallback: the produced
CO2 per liter, now of `vRef`.

SG readings (docs/sg-readings.md) add to pvt_counters the doubles `co2AdjL`
(CO2 adjustment, mol/L, either sign) and `ventFlowL` (flow-model CO2 vented,
mol/L), the float `flowCand` (flowLevelFactor candidate, NAN = none; missing
keys read as no adjustment). The readings (one 50-byte `SGReadingEntry_t` per
reading, up to 16) are the record file `/store/sgreadings.bin` (the whole
`SGReadingsRecord_t`; another size or a count above 16 reads as empty), written
at each step of a reading and emptied at a new batch and at a factory reset.
Until 2026-11-12 they were the blob `sgReadings` of pvt_counters (up to 27 NVS
entries), erased at boot without migration.
`CountersData.correctionPlato` was removed (it never entered a calculation):
its key `correctPlato` is no longer read or written and stays in NVS, unused.

External health monitoring uses the separate namespace `pvt_health`: `boot`
(uint32) is incremented once per startup and is never reset by ordinary mode
or batch changes. SideKick and BrewCore keep their own monitoring snapshots in
`sk_health` and `pvt_attention`; see [sidekick-health.md](sidekick-health.md).
Erasing this boot counter requires reconciling the SideKick record before reuse.
