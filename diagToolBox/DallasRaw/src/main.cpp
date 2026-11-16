// Minimal Dallas test. OneWire only, no DallasTemperature, no IOTK.
// Commands used: search ROM, 0x44 (convert), 0xBE (read scratchpad), 0xB4 (read power supply).
// Nothing is written to the sensor: no 0x4E, no 0x48, no undocumented codes. The resolution is
// whatever the sensor's EEPROM holds; the temperature is computed from the raw value with the
// resolution's undefined low bits masked, exactly as the datasheet says.

#include <Arduino.h>
#include <OneWire.h>

#ifndef DALLAS_PIN
#define DALLAS_PIN 17
#endif

static OneWire ow(DALLAS_PIN);
static const int MAX_DEV = 8;
static uint8_t roms[MAX_DEV][8];
static int nDev = 0;

static void scan() {
  nDev = 0;
  ow.reset_search();
  uint8_t a[8];
  while (nDev < MAX_DEV && ow.search(a)) {
    if (OneWire::crc8(a, 7) != a[7]) {
      Serial.println("ROM with bad CRC skipped");
      continue;
    }
    memcpy(roms[nDev++], a, 8);
  }
  Serial.printf("Pin %d: %d device(s)\n", DALLAS_PIN, nDev);
  for (int i = 0; i < nDev; ++i) {
    ow.reset();
    ow.select(roms[i]);
    ow.write(0xB4);
    const bool parasite = ow.read_bit() == 0;
    Serial.printf("  [%d] %02X-%02X-%02X-%02X-%02X-%02X-%02X-%02X power=%s\n", i, roms[i][0], roms[i][1],
                  roms[i][2], roms[i][3], roms[i][4], roms[i][5], roms[i][6], roms[i][7],
                  parasite ? "PARASITE" : "external");
  }
}

static bool readScratch(const uint8_t *rom, uint8_t *sp) {
  ow.reset();
  ow.select(rom);
  ow.write(0xBE);
  for (int i = 0; i < 9; ++i) sp[i] = ow.read();
  return OneWire::crc8(sp, 8) == sp[8];
}

// Family A trim (cpetrich/counterfeit_DS18B20): 0x93 returns Trim1, 0x68 returns Trim2. Read only:
// the write codes (0x95, 0x63) are never sent. A3 parts: Trim1 is 0xFF from the factory. The
// offset/curve split below is the A1 encoding (offset 11 bits, ~0.053 C per unit); informative only.
static uint8_t readCode(const uint8_t *rom, uint8_t cmd) {
  ow.reset();
  ow.select(rom);
  ow.write(cmd);
  const uint8_t v = ow.read();
  ow.reset();
  return v;
}

static uint8_t bitInvert(uint8_t a) {
  uint8_t b = 0;
  for (int i = 0; i < 8; ++i) {
    b = (b << 1) | (a & 1);
    a >>= 1;
  }
  return b;
}

static void dumpTrim() {
  for (int i = 0; i < nDev; ++i) {
    const uint8_t t1 = readCode(roms[i], 0x93);
    const uint8_t t2 = readCode(roms[i], 0x68);
    const uint8_t t1b = readCode(roms[i], 0x93);
    const uint8_t t2b = readCode(roms[i], 0x68);
    const uint16_t offset = bitInvert(t1) + ((uint16_t)(t2 & 0x07) << 8);
    Serial.printf("TRIM [%d] %02X-%02X-%02X-%02X-%02X-%02X-%02X-%02X  Trim1(0x93)=%02X Trim2(0x68)=%02X%s"
                  "  A1 encoding: offset=%u curve=%u\n",
                  i, roms[i][0], roms[i][1], roms[i][2], roms[i][3], roms[i][4], roms[i][5], roms[i][6],
                  roms[i][7], t1, t2, (t1 == t1b && t2 == t2b) ? "" : " (second read differs!)", offset, t2 >> 3);
  }
}

static float convertOne(const uint8_t *rom) {
  ow.reset();
  ow.select(rom);
  ow.write(0x44, 1);
  delay(1000);
  ow.depower();
  uint8_t sp[9];
  bool ok = readScratch(rom, sp);
  if (!ok) ok = readScratch(rom, sp);
  if (!ok) return NAN;
  return (int16_t)((sp[1] << 8) | sp[0]) / 16.0;
}

// Volatile trim write (cpetrich set_trim_A: 0x95 Trim1, 0x63 Trim2, no store, no 0x64).
static void writeTrimVolatile(const uint8_t *rom, uint8_t t1, uint8_t t2) {
  ow.reset();
  ow.select(rom);
  ow.write(0x95);
  ow.write(t1);
  ow.reset();
  ow.select(rom);
  ow.write(0x63);
  ow.write(t2);
  ow.reset();
}

// Test for the SideKick bench sensor only: Trim1 FE -> FF in volatile memory, read, restore.
static const uint8_t TEST_ROM[8] = {0x28, 0xD4, 0x0B, 0xDB, 0x00, 0x00, 0x00, 0xE3};

static void trimTest() {
  int idx = -1;
  for (int i = 0; i < nDev; ++i)
    if (memcmp(roms[i], TEST_ROM, 8) == 0) idx = i;
  if (idx < 0) {
    Serial.println("TEST aborted: sensor 28-D4-0B-DB-00-00-00-E3 not on the bus");
    return;
  }
  const uint8_t *rom = roms[idx];
  const uint8_t t1 = readCode(rom, 0x93), t2 = readCode(rom, 0x68);
  Serial.printf("TEST original Trim1=%02X Trim2=%02X\n", t1, t2);
  if (t1 != 0xFE || readCode(rom, 0x93) != t1 || readCode(rom, 0x68) != t2) {
    Serial.println("TEST aborted: trim not FE or unstable reads");
    return;
  }
  for (int k = 0; k < 2; ++k) Serial.printf("TEST before   T=%8.4f C\n", convertOne(rom));
  writeTrimVolatile(rom, 0xFF, t2);
  Serial.printf("TEST written FF/%02X, read back Trim1=%02X Trim2=%02X\n", t2, readCode(rom, 0x93), readCode(rom, 0x68));
  for (int k = 0; k < 5; ++k) Serial.printf("TEST Trim1=FF T=%8.4f C\n", convertOne(rom));
  writeTrimVolatile(rom, t1, t2);
  Serial.printf("TEST restored, read back Trim1=%02X Trim2=%02X\n", readCode(rom, 0x93), readCode(rom, 0x68));
  for (int k = 0; k < 3; ++k) Serial.printf("TEST restored T=%8.4f C\n", convertOne(rom));
  Serial.println("TEST done");
}

// Permanent fix (Maxim AN247 sequence: 0x95 TRIM1, 0x63 TRIM2, 0x94 copy to EEPROM, 0x64 reload).
// Only for the SideKick bench sensor, only from FE/61 to FF/61.
static void trimStore() {
  int idx = -1;
  for (int i = 0; i < nDev; ++i)
    if (memcmp(roms[i], TEST_ROM, 8) == 0) idx = i;
  if (idx < 0) {
    Serial.println("STORE aborted: sensor 28-D4-0B-DB-00-00-00-E3 not on the bus");
    return;
  }
  const uint8_t *rom = roms[idx];
  const uint8_t t1 = readCode(rom, 0x93), t2 = readCode(rom, 0x68);
  Serial.printf("STORE original Trim1=%02X Trim2=%02X\n", t1, t2);
  if (t1 != 0xFE || t2 != 0x61 || readCode(rom, 0x93) != t1 || readCode(rom, 0x68) != t2) {
    Serial.println("STORE aborted: trim not FE/61 or unstable reads");
    return;
  }
  writeTrimVolatile(rom, 0xFF, 0x61);
  const uint8_t r1 = readCode(rom, 0x93), r2 = readCode(rom, 0x68);
  Serial.printf("STORE volatile read back Trim1=%02X Trim2=%02X\n", r1, r2);
  if (r1 != 0xFF || r2 != 0x61) {
    writeTrimVolatile(rom, t1, t2);
    Serial.println("STORE aborted: volatile write did not read back FF/61 (original restored)");
    return;
  }
  ow.reset();
  ow.select(rom);
  ow.write(0x94, 1);  // copy trim to EEPROM; keep the line driven high during the write
  delay(20);
  ow.depower();
  ow.reset();
  ow.select(rom);
  ow.write(0x64);     // reload from EEPROM
  delay(20);
  ow.reset();
  Serial.printf("STORE after 0x94/0x64 Trim1=%02X Trim2=%02X\n", readCode(rom, 0x93), readCode(rom, 0x68));
  uint8_t sp[9];
  const bool ok = readScratch(rom, sp);
  Serial.printf("STORE scratchpad %s %02X %02X %02X %02X %02X %02X %02X %02X %02X\n", ok ? "ok " : "CRC", sp[0], sp[1],
                sp[2], sp[3], sp[4], sp[5], sp[6], sp[7], sp[8]);
  for (int k = 0; k < 3; ++k) Serial.printf("STORE T=%8.4f C\n", convertOne(rom));
  Serial.println("STORE done: power-cycle the sensor and check the TRIM line at boot");
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\nDallasRaw: read-only test (0x44 / 0xBE / 0xB4; trim read 0x93 / 0x68)");
  scan();
  dumpTrim();
  Serial.println("Send 't' to read the trim again, 's' to rescan.");
}

void loop() {
  static uint32_t n = 0;
  while (Serial.available()) {
    const char c = Serial.read();
    if (c == 't') dumpTrim();
    if (c == 'W') trimTest();
    if (c == 'P') trimStore();
    if (c == 's') {
      scan();
      dumpTrim();
    }
  }
  if (nDev == 0) {
    delay(3000);
    scan();
    return;
  }
  // Convert all (skip ROM), strong pull-up kept in case of parasite power; 12-bit worst case 750 ms.
  ow.reset();
  ow.skip();
  ow.write(0x44, 1);
  delay(1000);
  ow.depower();

  for (int i = 0; i < nDev; ++i) {
    uint8_t sp[9];
    bool ok = readScratch(roms[i], sp);
    if (!ok) ok = readScratch(roms[i], sp);
    const int16_t raw = (int16_t)((sp[1] << 8) | sp[0]);
    const int bits = 9 + ((sp[4] >> 5) & 0x03);
    const int16_t masked = raw & ~((1 << (12 - bits)) - 1);
    Serial.printf("%6lu [%d] %s raw=%04X (%6d) %2d bit  T=%8.4f C   sp=%02X %02X %02X %02X %02X %02X %02X %02X %02X\n",
                  (unsigned long)n, i, ok ? "ok " : "CRC", (uint16_t)raw, raw, bits, masked / 16.0, sp[0], sp[1], sp[2],
                  sp[3], sp[4], sp[5], sp[6], sp[7], sp[8]);
  }
  ++n;
  delay(1000);
}
