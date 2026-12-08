"""Verify that every persisted field has direct read and write calls."""
import re
from pathlib import Path

root = Path(__file__).resolve().parents[1]
header = (root / "include/PovotoData.h").read_text(encoding="utf-8")
source = (root / "src/PovotoData.cpp").read_text(encoding="utf-8")
for group in ["FMTData", "UserConfigurationData", "BatchData",
              "SetPointData", "CountersData"]:
    body = re.search(r"struct " + group + r"_t \{(.*?)\}", header, re.S)[1]
    body = re.sub(r"//[^\n]*", "", body)  # comments are not members
    members = set(re.findall(r"\w+\s+(\w+)(?:\[\d+\])*;", body))
    read = re.search(r"bool read" + group + r"FromEEPROM\(\) \{(.*?)\n\}", source, re.S)[1]
    write = re.search(r"bool write" + group + r"ToNIV\(\) \{(.*?)\n\}", source, re.S)[1]
    for member in members:
        assert group + "." + member in read, (group, member, "missing read")
        assert group + "." + member in write, (group, member, "missing write")
    get_keys = set(re.findall(r'store\.get\w+\("([^"]+)"', read))
    put_keys = re.findall(r'store\.put\w+\("([^"]+)"', write)
    assert get_keys == set(put_keys), (group, get_keys, put_keys)
    assert len(put_keys) == len(set(put_keys))
    assert all(len(key) <= 15 for key in put_keys)
assert 'store.putDouble("molsEjected"' in source
assert 'store.putDouble("co2Solution"' in source
assert "store.clear()" in source
assert "StoredField" not in source
assert "cleanupObsolete" not in source
print("Direct storage checks passed: read/write coverage, keys, doubles and schema storage.")

# NVS budget (docs/NVS-storage.md). The partition has 630 entries of 32 bytes; one page
# (126) stays empty for the NVS itself, so 504 are usable. A number takes 1 entry; a blob
# 2 + ceil(bytes/32); a string 1 + ceil((length + 1)/32). Each namespace takes 1 more.
# Rewriting a blob needs room for its new copy before the old one is freed, so the largest
# item is counted twice. Floats and doubles are integers in PovotoData.cpp (PovotoStore)
# and blobs elsewhere.
USABLE = 504
LIMIT = 400  # about 80%: room left for fields added later and for the Wi-Fi keys growing
# Wi-Fi and radio (nvs.net80211, phy, dhcp_state), the Wi-Fi library (iotk_wifi) and the
# ESP-NOW peers (Peers), with their namespace entries, as measured on FMT1 on 2026-11-12.
OUTSIDE_POVOTO = 185
# Largest size of every blob and string key, tied to the code by static_assert in
# PovotoData.cpp (TemperatureLearningStore.h for "learn"). A new blob or string key
# must be added here; large blocks belong in record files (/store), not in the NVS.
NVS_ITEM_BYTES = {
    "ventFlow2": 20, "ventFlowRef2": 20, "ventPhi": 85, "ventPhiRef": 85, "cooling": 24, "heater": 9,
    "dallasFerm": 8, "dallasEnv": 8, "dallasHeadspace": 8, "dallasExpTank": 8,
    "name": 32, "date": 11, "learn": 96,
}
blob_like = {"putBytes": "blob", "putString": "string"}
items = {}
namespaces = set()
for path in sorted((root / "src").glob("*.cpp")):
    text = path.read_text(encoding="utf-8")
    namespaces.update(re.findall(r'\.begin\("(pvt_\w+)"', text))
    for method, key in re.findall(r'\.(put\w+)\("([^"]+)"', text):
        if method in blob_like:
            assert key in NVS_ITEM_BYTES, (path.name, key, "blob or string without a size in NVS_ITEM_BYTES")
            size = NVS_ITEM_BYTES[key]
            entries = 2 + -(-size // 32) if method == "putBytes" else 1 + -(-(size + 1) // 32)
        elif method in ("putFloat", "putDouble") and path.name != "PovotoData.cpp":
            entries = 2 + 1  # Preferences stores them as a blob of 4 or 8 bytes
        else:
            entries = 1
        items[(path.name, key)] = max(entries, items.get((path.name, key), 0))
povoto = sum(items.values()) + len(namespaces)
largest = max(items.values())
total = povoto + OUTSIDE_POVOTO + largest
print("NVS budget: %d entries of Povoto keys (%d keys, %d namespaces), %d outside, %d for the "
      "largest rewrite: %d of %d usable (limit %d)" % (povoto, len(items), len(namespaces),
      OUTSIDE_POVOTO, largest, total, USABLE, LIMIT))
assert total <= LIMIT, "NVS budget exceeded: move a block to a record file (docs/NVS-storage.md)"
