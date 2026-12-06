"""Compares the keys of two ESP32 NVS images (raw flash dumps of the nvs partition).

Usage: python scripts/nvs_keys.py before.bin after.bin
Prints the key count of each and every key whose type or value differs (blobs and strings
by their bytes). Used by scripts/migrate_nvs_200k.sh; expected differences after a migration:
pvt_health/boot (boot counter) and values the firmware updates on its own.
"""
import struct
import sys

TYPES = {0x01: "u8", 0x11: "i8", 0x02: "u16", 0x12: "i16", 0x04: "u32", 0x14: "i32",
         0x08: "u64", 0x18: "i64", 0x21: "str", 0x41: "blob", 0x42: "blobdata", 0x48: "blobidx"}
FMT = {0x01: "<B", 0x11: "<b", 0x02: "<H", 0x12: "<h", 0x04: "<I", 0x14: "<i", 0x08: "<Q", 0x18: "<q"}


def entries(image):
    pages = []
    for off in range(0, len(image), 4096):
        page = image[off:off + 4096]
        state = struct.unpack("<I", page[0:4])[0]
        if state not in (0xFFFFFFFE, 0xFFFFFFFC):  # active or full
            continue
        seq = struct.unpack("<I", page[4:8])[0]
        pages.append((seq, page))
    for seq, page in sorted(pages):
        bitmap = page[32:64]
        i = 0
        while i < 126:
            st = (bitmap[i // 4] >> ((i % 4) * 2)) & 3
            if st != 2:
                i += 1
                continue
            e = page[64 + i * 32:64 + (i + 1) * 32]
            ns, typ, span, chunk = e[0], e[1], e[2], e[3]
            key = e[8:24].split(b"\0")[0].decode("latin-1")
            data = e[24:32]
            payload = b""
            if typ in (0x21, 0x42, 0x41):
                size = struct.unpack("<H", data[0:2])[0]
                raw = b"".join(page[64 + j * 32:64 + (j + 1) * 32] for j in range(i + 1, i + span))
                payload = raw[:size]
            yield ns, typ, chunk, key, data, payload
            i += max(span, 1)


def dump(path):
    image = open(path, "rb").read()
    names = {}
    items = []
    for ns, typ, chunk, key, data, payload in entries(image):
        if ns == 0:
            names[data[0]] = key
        else:
            items.append((ns, typ, chunk, key, data, payload))
    out = {}
    for ns, typ, chunk, key, data, payload in items:
        name = "%s/%s" % (names.get(ns, "ns%d" % ns), key)
        if typ in FMT:
            value = struct.unpack(FMT[typ], data[:struct.calcsize(FMT[typ])])[0]
        elif typ == 0x48:
            continue  # blob index: the data chunks carry the content
        else:
            value = payload.hex()
            if typ == 0x42:
                name += "#%d" % chunk
        out[name] = (TYPES.get(typ, hex(typ)), value)
    return out


a, b = dump(sys.argv[1]), dump(sys.argv[2])
print("keys: before %d, now %d" % (len(a), len(b)))
for k in sorted(set(a) | set(b)):
    if a.get(k) != b.get(k):
        print("%-36s before=%s now=%s" % (k, str(a.get(k))[:60], str(b.get(k))[:60]))
