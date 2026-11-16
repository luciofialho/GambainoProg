#!/bin/sh
# One-time USB migration of a Povoto to the 200 KB NVS table (partitions.csv, 2026-11-15).
# Usage (Git Bash, from the Povoto folder):  sh scripts/migrate_nvs_200k.sh COM6
#
# 1. Backs up the current 20 KB NVS (0x9000-0xe000) to backups/nvs-<port>-<date>.bin.
# 2. Erases only 0xe000-0x40000 (old otadata + start of the old app0): those pages become
#    empty NVS pages. The existing NVS pages at 0x9000 are not touched, so settings and
#    calibrations are kept.
# 3. Normal USB upload: bootloader, new partition table, otadata at 0x3b000, app0 at 0x40000.
# The web (spiffs) and persist partitions do not move and are not written.
# Check the board's state first (/getstatus): the board reboots.
set -e
PORT="$1"
if [ -z "$PORT" ]; then echo "usage: sh scripts/migrate_nvs_200k.sh <COM port>"; exit 1; fi
PIO="$HOME/.platformio/penv/Scripts/platformio.exe"
PY="$HOME/.platformio/penv/Scripts/python.exe"
ESPTOOL="$HOME/.platformio/packages/tool-esptoolpy/esptool.py"
mkdir -p backups
BACKUP="backups/nvs-$PORT-$(date +%Y%m%d-%H%M%S).bin"
"$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" read_flash 0x9000 0x5000 "$BACKUP"
echo "NVS backup: $BACKUP"
"$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" erase_region 0xe000 0x32000
"$PIO" run -e Povoto -t upload --upload-port "$PORT"
echo "Done. Check /getstatus: 'NVS: ... of ~6170 entries' and the calibrations."
