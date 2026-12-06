"""Point the USB upload at the app0 and otadata of partitions.csv.

The espressif32 6.4.0 builder writes the firmware at 0x10000 and the Arduino
boot_app0.bin (initial otadata) at 0xe000, whatever the partition table says.
With the 200 KB NVS table (app0 at 0x40000, otadata at 0x3b000) both would land
inside the NVS. On 2026-12-05 this happened on the bench board during
scripts/migrate_nvs_200k.sh: the bootloader skipped the broken app0 and ran
app1. Run as a post script: it fixes the already built upload command.
"""

Import("env")

with open(env.subst("$PROJECT_DIR/partitions.csv"), encoding="utf-8") as table:
    entries = [
        [field.strip() for field in line.split(",")]
        for line in table
        if line.strip() and not line.lstrip().startswith("#")
    ]

offsets = {entry[2]: entry[3] for entry in entries if len(entry) >= 4}
app_offset = offsets.get("ota_0")
otadata_offset = offsets.get("ota")
if not app_offset or not otadata_offset:
    raise RuntimeError("partitions.csv without ota_0 or otadata; refusing upload")

env.Replace(ESP32_APP_OFFSET=app_offset)
flags = env.get("UPLOADERFLAGS", [])
env.Replace(UPLOADERFLAGS=[otadata_offset if flag == "0xe000" else flag for flag in flags])
