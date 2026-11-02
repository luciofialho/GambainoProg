# Historical graph data (model and persistence)

This phase implements storage, CSV validation, and the first browser chart.
Firmware and LittleFS uploads remain separate operations.

- A sample is taken at most once per 15-minute local-NTP-epoch slot only while
  the mode is Fermenting. No synthetic points are inserted after
  a reboot, clock outage, or power outage.
- Each point holds local epoch, SG, temperature, temperature setpoint,
  pressure, pressure setpoint, gCO2/L/d, ABV, rate-quality flags, and the SG
  readings' vented flow CO2 and CO2 adjustment (mol/L, docs/sg-readings.md;
  NAN in converted and synthetic points). The SG and ABV lines are corrected
  by the SG readings when read (CSV, TFT), never in the file. Invalid
  values are `NAN`; the graph API should serialize them as JSON `null`.
  The rate follows Brewfather's `bpm` inclusion criterion exactly: positive,
  finite and outside a pressure/temperature transition. The flags distinguish
  held and transition values.
- PSRAM contains a chronological circular buffer of 5,952 points (62 days at
  96 points/day). A getter copies one point under a mutex. Expired points are
  discarded by epoch on sampling or reading.
- LittleFS stores fixed 56-byte records (format PGH2) in `/graph-history.bin`. Each record
  includes a format magic, batch-number key, the 44-byte point, and a checksum. One
  slot is overwritten for each new point once the file reaches 5,952 slots:
  maximum file size is 333,312 bytes (PSRAM buffer 261,888 bytes). A partly written or corrupt record is
  skipped during restore; other records remain available. The file is scanned
  and sorted into PSRAM when booting. A file of the previous format (PGH1,
  48-byte records, first record's magic) is converted once at boot: its valid
  points of the current batch are rewritten in order as PGH2 through the
  temporary file and backup, without the SG-reading fields. If the conversion
  fails (LittleFS full: it needs room for both files; watch boards still on the
  shared legacy filesystem), the old file is removed and its points stay in
  PSRAM until the next boot.
- Starting a new batch or restoring factory defaults clears the graph file and
  PSRAM buffer. A batch-date/name correction does not clear history. The
  existing LittleFS mount no longer automatically formats on failure, to
  protect persisted history and UI assets.
- The boot log reports restored point count, reserved PSRAM, and LittleFS
  used/total bytes. The board's actual free LittleFS space should be checked
  before relying on the full 62-day capacity.
- `/getstatus` reports web and data LittleFS used/total/free separately (or
  marks them shared on the legacy layout), PSRAM usage, and point count.
- `/graphs` serves `data/www/graphs.html` from LittleFS. `data/www/graphs.js`
  reads the existing `/graphs/data.csv`, removes duplicate timestamps left by
  old exports, and draws Evolution (SG, temperature, pressure, gCO2/L/d, four
  compact independent axes), Temperature (measured and target temperature,
  one °C axis), Pressure (measured and target pressure, one bar axis), or
  Attenuation (SG and horizontal dotted OG on one axis, ABV on the other) using
  a locally bundled uPlot 1.6.32. OG comes from `BatchData.batchOG` through
  the small `/graphs/meta.json` endpoint rather than being inferred from SG
  (it also lists the batch's SG readings, `readings: [[epoch, SG], ...]`,
  drawn as points on Attenuation);
  if metadata is unavailable, the SG/ABV lines remain visible and OG is marked
  unavailable. The synthetic demo uses its own fixed initial SG of 1.054, so
  its starting SG may differ slightly from the batch's configured OG line.
  Units appear in the legend, not in the
  compact axis labels; the date legend caption, chart subtitles, and successful
  observation count are omitted. Export CSV sits at the bottom of the graph
  selector column. Null values and missing
  times are bridged visually, without writing interpolated observations to
  the stored history. In Evolution, points with flag 2 (gCO2/L/d transition)
  are shaded in grey with a "transition" label, so the rate line across them
  reads as a bridge and not as a measurement; each band runs to the next point,
  or one sample interval (15 min) past the last flagged point when the next is
  missing or more than two intervals away. Drag-selection zooms; the range selector and bright
  time slider provide zoom and horizontal navigation. The time axis puts ticks
  only at round local times (5 min up to 14 days), at least 80 px apart, with
  the time over the date (the date alone for daily steps). With the tab
  visible, the CSV is reloaded every 5 min (and on return to the tab); the
  zoom is kept, and a view showing everything or the end follows the new
  points. The HTML, JS, CSS, and uPlot assets in
  `data/www` must be uploaded to LittleFS for the page to load.
  During development the same `data/www/graphs.html` can be opened directly
  from the PC filesystem. Its JS/CSS paths are relative; in `file://` mode the
  page fetches CSV from the test device at `192.168.13.180`. The Export CSV
  link also points directly to this device in `file://` mode. There is no local
  file picker. The CSV endpoint alone sends
  `Access-Control-Allow-Origin: *` to permit this read-only preview; any website
  able to reach the device can read that CSV. On the device, `/graphs` redirects
  to `/graphs/` and the page fetches `/graphs/data.csv` automatically.
- `/graphs` retains one CSV download at `/graphs/data.csv`. The Debug Params page
  alone can replace the current series with 1,345 synthetic points spanning
  exactly from 14 days ago through now, from smooth piecewise SG decline,
  temperature cycles and target steps, a spunding pressure rise, and a CO2-rate
  peak, with gaps in the rate during simulated setpoint transitions. The
  replacement is persisted in LittleFS and copied into the same
  PSRAM buffer. It overwrites the prior graph history after explicit browser
  confirmation; a temporary file and backup protect against an incomplete
  replacement. Subsequent Fermenting observations append to this same series.
  CSV uses semicolons between columns and commas for decimal values. It leaves
  invalid values blank and includes local epoch, local ISO date/time,
  and quality flags (including synthetic-origin points). These flags are
  metadata, not post-processing: 1 = rate held after reboot, 2 = transition
  (rate blank), 4 = synthetic. Each row is a snapshot, not a 15-minute average.
  `SG` and `ABV_percent` are the corrected values; `SGStored`, `ABVStored`,
  `VentFlow_mol_L` and `CO2Adjust_mol_L` close each row (docs/sg-readings.md).
  CSV export copies the series once to a temporary PSRAM snapshot and streams
  full HTTP chunks from it; it does not lock the live history or call NTP for
  every exported row.
- The home page uses compact vector logos converted from the supplied Povoto
  and Brewtal SVGs and served from firmware; no LittleFS asset upload is needed.
- Povotos require an ESP32-S3 with 16 MB flash and 8 MB PSRAM (N16R8);
  `platformio.ini` builds for 16 MB. `partitions.csv`: two OTA firmware slots
  of 3 MB (`app0` `0x10000`, `app1` `0x310000`, `0x300000` each; the firmware
  used 1.50 MB in October 2026), `spiffs` (web assets, `0x610000` +
  `0x400000` = 4 MB), `persist` (graph history and CO2 buffers, `0xa10000` +
  `0x5e0000` = 6,160,384 B) and the coredump at `0xff0000`. The previous
  layout (default 8 MB table: 3.19 MB slots and one shared `0x180000`
  filesystem at `0x670000`) is still on boards not yet migrated.
  Firmware detects whether `persist` exists in the *device's* partition table:
  old devices continue using their single shared LittleFS; migrated devices
  use separate mounts. No failed mount formats existing data. A fully erased
  new `persist` partition is formatted once on first boot.
- ElegantOTA filesystem upload selects the first `spiffs` partition, which is
  intentionally the web partition. PlatformIO normally selects the last one;
  `scripts/webfs_partition.py` redirects its `buildfs`/`uploadfs` image size
  and USB write offset to the web partition. The `data/` directory must contain
  only deployable assets, never a live copy of a persistence file.
- Migration is **not** a normal firmware OTA: every board is written once
  over USB, preferably between batches. NVS (settings, calibration, batch,
  rules, counters) is kept because the flash is not fully erased. The graph
  history and the CO2 buffers are lost: there is no backup route, and the
  buffers would be older than their 10-minute freshness limit anyway. Export
  the graph CSV first if the history matters.
  1. Erase the new `persist` region, so the first boot formats it (old
     filesystem bytes there would only fail to mount):
     `pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32s3 --port COMx erase_region 0xa10000 0x5e0000`
  2. `pio run -e Povoto -t upload`: bootloader, new table, firmware in
     `app0` and the OTA data pointing to it.
  3. `pio run -e Povoto -t uploadfs`: web image at `0x610000`.
  4. Check `/getstatus`: web and data LittleFS reported separately, with the
     new sizes.
  Do not erase the whole flash (NVS). Do not use `uploadfs` with this table
  on a board still on the old layout: it would write the web image over the
  middle of the old shared filesystem. After the migration, firmware and web
  updates go back to OTA.

The Evolution chart loads its observations through the existing chunked CSV
endpoint rather than embedding history in the HTML page.
