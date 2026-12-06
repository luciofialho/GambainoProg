#!/bin/sh
# One-time USB migration of a Povoto to the 200 KB NVS table (partitions.csv, 2026-11-15).
# Usage (Git Bash, from the Povoto folder):  sh scripts/migrate_nvs_200k.sh <COM port> <board IP>
#   e.g.  sh scripts/migrate_nvs_200k.sh COM6 192.168.13.180
#
# Before touching the board it checks: scripts/app_offset.py in platformio.ini, the board in Off
# (/setpoint), the USB board is the one at that IP (same MAC), and the board still has the old
# 20 KB table. It builds first, so the board is only written after a good build.
# 1. Backups: settings JSON (/fmtsettings/save), the 20 KB NVS (0x9000-0xe000) and the partition table.
# 2. Erases only 0xe000-0x40000 (old otadata + start of the old app0): those pages become
#    empty NVS pages. The NVS pages at 0x9000 are not touched, so settings and calibrations stay.
# 3. Normal USB upload: bootloader, new table, otadata at 0x3b000, app0 at 0x40000. Those offsets
#    come from scripts/app_offset.py: without it the builder writes 0xe000 and 0x10000, inside the
#    new NVS (bench, 2026-12-05). The upload log is checked for the right offsets.
# 4. After the boot: /getstatus must show "of 6174 entries", the settings JSON must be identical,
#    and the NVS read back must have the same keys (scripts/nvs_keys.py).
# The web (spiffs) and persist partitions do not move and are not written.
# Done on the bench 2026-12-05 (138 keys kept; only the boot counter and co2Debt changed).
set -e
PORT="$1"
IP="$2"
if [ -z "$PORT" ] || [ -z "$IP" ]; then
  echo "usage: sh scripts/migrate_nvs_200k.sh <COM port> <board IP>"; exit 1
fi
PIO="$HOME/.platformio/penv/Scripts/platformio.exe"
PY="$HOME/.platformio/penv/Scripts/python.exe"
ESPTOOL="$HOME/.platformio/packages/tool-esptoolpy/esptool.py"
STAMP="$(date +%Y%m%d-%H%M%S)"
mkdir -p backups
fail() { echo; echo "STOP: $*"; exit 1; }

# ---- Checks (nothing written yet) ----
grep -q "post:scripts/app_offset.py" platformio.ini || fail "scripts/app_offset.py is not in platformio.ini"
MODE=$(curl -s -m 15 "http://$IP/setpoint" | grep -oE "<option value='[0-9]+' selected>[^<]*" | sed "s/.*>//" || true)
[ "$MODE" = "Off" ] || fail "the board at $IP is in mode '$MODE' (must be Off; read on /setpoint)"
curl -s -m 15 "http://$IP/fmtsettings/save" -o "backups/settings-$PORT-$STAMP.json"
[ -s "backups/settings-$PORT-$STAMP.json" ] || fail "could not save the settings JSON from $IP"
UPTIME_BEFORE=$(curl -s -m 15 "http://$IP/getstatus" | grep -oE "uptime: [^)]*" || true)
USB_MAC=$("$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" read_mac 2>&1 | grep -m1 -oiE "([0-9a-f]{2}:){5}[0-9a-f]{2}" || true)
[ -n "$USB_MAC" ] || fail "no ESP32-S3 answered on $PORT"
# esptool reset the USB board: the board at $IP must have rebooted too (same board).
sleep 8
UPTIME_AFTER=$(curl -s -m 10 --retry 10 --retry-delay 3 --retry-all-errors "http://$IP/getstatus" | grep -oE "uptime: [^)]*" || true)
echo "USB $PORT: MAC $USB_MAC; $IP uptime before '$UPTIME_BEFORE', after '$UPTIME_AFTER'"
case "$UPTIME_AFTER" in
  "uptime: 0 d 00:00:"*) ;;
  *) fail "the board at $IP did not reboot with the one on $PORT: not the same board?" ;;
esac
"$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" read_flash 0x8000 0xc00 "backups/partitions-$PORT-$STAMP.bin"
NVS_SIZE=$("$PY" -I -c "
import struct, sys
d = open(sys.argv[1], 'rb').read()
for i in range(0, len(d), 32):
    e = d[i:i + 32]
    if e[:2] != bytes([0xaa, 0x50]): break
    if e[12:28].rstrip(bytes(1)) == b'nvs': print(hex(struct.unpack('<I', e[8:12])[0]))
" "backups/partitions-$PORT-$STAMP.bin")
[ "$NVS_SIZE" = "0x5000" ] || fail "the board's nvs partition is $NVS_SIZE, not the old 0x5000: already migrated?"

# ---- Build before writing anything ----
"$PIO" run -e Povoto

# ---- Migration ----
BACKUP="backups/nvs-$PORT-$STAMP.bin"
"$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" read_flash 0x9000 0x5000 "$BACKUP"
echo "NVS backup: $BACKUP"
"$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" erase_region 0xe000 0x32000
LOG="backups/upload-$PORT-$STAMP.log"
"$PIO" run -e Povoto -t upload --upload-port "$PORT" 2>&1 | tee "$LOG"
if ! grep -q "at 0x0003b000" "$LOG" || ! grep -q "at 0x00040000" "$LOG" || grep -q "at 0x00010000" "$LOG"; then
  fail "the upload did not write otadata at 0x3b000 and app0 at 0x40000 (see $LOG). Do not power-cycle
  repeatedly; the NVS backup is $BACKUP. Fix the offsets and upload again."
fi

# ---- Checks after the boot ----
sleep 15
NVS_LINE=$(curl -s -m 10 --retry 20 --retry-delay 5 --retry-all-errors "http://$IP/getstatus" | grep -oE "NVS: [^<]*" || true)
echo "$NVS_LINE"
case "$NVS_LINE" in *"of 6174 entries"*) ;; *) fail "/getstatus does not show the 200 KB NVS" ;; esac
sleep 10
curl -s -m 15 "http://$IP/fmtsettings/save" -o "backups/settings-$PORT-$STAMP-after.json"
if diff "backups/settings-$PORT-$STAMP.json" "backups/settings-$PORT-$STAMP-after.json"; then
  echo "Settings JSON identical."
else
  echo "WARNING: settings JSON differs (above). A fermenterThermometerOffset of 0 right after the boot is"
  echo "the Dallas manager not loaded yet: compare again a minute later."
fi
"$PY" "$ESPTOOL" --chip esp32s3 --port "$PORT" read_flash 0x9000 0x32000 "backups/nvs200-$PORT-$STAMP.bin"
"$PY" -I scripts/nvs_keys.py "$BACKUP" "backups/nvs200-$PORT-$STAMP.bin"
echo "Done. Expected differences: pvt_health/boot and values the firmware updates by itself."
