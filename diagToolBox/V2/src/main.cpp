// Gambaino Diagnostic Tool (diagToolBox V2): Dallas tester on an OLED with two buttons.
// - Home screen: live temperature of the selected Dallas, TMP119 reference and the currents of the
//   Dallas supply (INA219, 100 ohm shunt). Left = Scan, right = next Dallas.
// - After a scan: two pages per Dallas, identification and measurements. Left = next Dallas,
//   right = measurements page, then back.
// - Both buttons together: network screen (IP or setup AP).
// Web: /getstatus, /dallas (IOTK_DallasMgr), /scani2c.
// Board: ESP32-WROOM-32E (no PSRAM, GPIO16/17 free).
//
// Conversions: always one sensor at a time (addressed Convert T), in the scan and in the live
// reading. An externally powered sensor answers read slots with 0 while converting and 1 when done
// (datasheet): that gives the conversion time, and the INA219 samples cover only the conversion.
// The INA219 measures the supply of the whole bus: "idle" is the sum of all sensors at rest, and
// "conv-idle" (mean during the conversion minus the idle just before) is what the converting sensor
// adds, independent of the other sensors on the bus.

#include <Arduino.h>
#include <memory>
#include <new>
#include <IOTK.h>
#include <IOTK_ESPAsyncServer.h>
#include <IOTK_WifiConfig.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH1106.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <IOTK_Dallas.h>
#include <IOTK_DallasMgr.h>
#include <Adafruit_INA219.h>
#include <Preferences.h>
#include <IOTK_NTP.h>

#define TIMEZONE -3

#define SCREEN_WIDTH 128 // OLED display width, in pixels
#define SCREEN_HEIGHT 64 // OLED display height, in pixels
#define OLED_ADDRESS 0x3C
#define INA219_I2C 0x40
#define TMP119_FIRST 0x48 // ADD0 pin: 0x48-0x4B
#define TMP119_LAST 0x4B

#define PINSDA 5
#define PINSCL 4

#define PINBTNL 14
#define PINBTNR 27

#define PINDALLAS 16

#define BUTTON_DEBOUNCE_MS 30
#define DALLAS_CONVERSION_MS 800 // 12 bits: 750 ms; fixed wait when the end is not signaled
// Live reading of the selected Dallas: one conversion per cycle. 2 s keeps the self-heating low
// for the comparison with the TMP119.
#define DALLAS_CYCLE_MS 2000
#define DALLAS_TIMEOUT_MS 1000 // no end signal by then: reading taken anyway
#define DALLAS_NO_BUSY_MS 10   // "done" before this: the sensor does not signal (fixed wait)
// INA219 with a 100 ohm shunt (not the 0.1 ohm of the breakout): current = shunt voltage / 100,
// 10 uV steps = 0.1 uA. Config: 32 V bus range, PGA /8 (+-320 mV = 3.2 mA; /1 would saturate at
// 0.4 mA), bus 12 bits, shunt 16 averages (8.5 ms), continuous. The calibration register is not used.
#define INA_SHUNT_OHMS 100.0f
#define INA_CONFIG 0x39E7
#define INA_FULL_MA (319.9f / INA_SHUNT_OHMS)
#define INA_CONV_SAMPLE_MS 10  // the INA219 gives a new result every ~9 ms
#define INA_IDLE_SAMPLE_MS 50
#define SCAN_IDLE_MS 200       // bus at rest measured once in the scan, before the conversions
#define I2C_PROBE_MS 5000  // INA219 / TMP119 plugged in or removed
#define TMP_READ_MS 1000   // TMP119 default: one conversion (8 averages) per second
#define TMP_STALE_MS 5000

// Saved data by ROM (web "Save"): NVS namespace "diagrec", one key per record ("r0".."r47"), only
// the last save of each ROM. Full table: the oldest save is replaced.
#define MAX_RECORDS 48
#define REC_VERSION 2  // v1 (60 bytes, 8-bit reading count) is ignored
#define NAME_LEN 24
#define DRIFT_READINGS 10          // drift = mean of the last 10 live readings (20 s)
#define SAVE_TIMEOUT_MS 60000UL    // a save waiting for readings gives up after this

Adafruit_INA219 ina219(INA219_I2C);
Adafruit_SH1106 oled(-1);

OneWire ds(PINDALLAS);
DallasTemperature dt(&ds);

// Strings shown by the web task (getStatus) and written by the loop task.
SemaphoreHandle_t statusMutex = NULL;

// ---------------------------------------------------------------- I2C sensors
bool inaOk = false;
uint8_t tmpAddr = 0;  // 0: TMP119 not found
uint16_t tmpId = 0;
float tmpTemp = NAN;
unsigned long tmpAt = 0;
uint8_t tmpFails = 0;

static float inaSample() {
  return ina219.getShuntVoltage_mV() / INA_SHUNT_OHMS;  // mA
}

// ---------------------------------------------------------------- one measured conversion
enum ConvEnd : uint8_t {
  CONV_NONE,      // no conversion (no answer to Convert T)
  CONV_SIGNALED,  // end signaled by the sensor: time and current valid
  CONV_PARASITE,  // parasite power: no end signal, current comes through DQ (not measured)
  CONV_NO_BUSY,   // the sensor answered "done" right away: no end signal
  CONV_TIMEOUT    // no end within DALLAS_TIMEOUT_MS
};

struct ConvResult {
  ConvEnd kind;
  float ms;      // conversion time (CONV_SIGNALED)
  float convMa;  // mean during the conversion (CONV_SIGNALED, CONV_TIMEOUT)
  float peakMa;
  float idleMa;  // bus at rest just before the conversion
  float minV;    // lowest VDD during the conversion
};

static ConvResult noConv() {
  return {CONV_NONE, NAN, NAN, NAN, NAN, NAN};
}

// What the converting sensor adds to the bus at rest.
static float netMa(const ConvResult &r) {
  return isfinite(r.convMa) && isfinite(r.idleMa) ? r.convMa - r.idleMa : NAN;
}

struct ConvMeasure {
  bool active, polling;
  ConvEnd kind;
  unsigned long start, lastSample;
  float ms;
  double sum;
  uint16_t n;
  float peak, minV;

  // Addressed Convert T: only this sensor converts.
  bool begin(const uint8_t *rom, bool parasite) {
    active = dt.requestTemperaturesByAddress(rom);
    if (!active) return false;
    start = lastSample = millis();
    polling = !parasite;  // a parasite sensor cannot answer: the line powers it
    kind = polling ? CONV_TIMEOUT : CONV_PARASITE;  // updated by the end signal
    ms = NAN;
    sum = 0;
    n = 0;
    peak = minV = 0;
    return true;
  }

  // Call often (every ~1 ms while polling). True once the reading can be taken.
  bool step() {
    const unsigned long now = millis();
    const unsigned long elapsed = now - start;
    if (polling && ds.read_bit()) {  // read slot: 1 = conversion done
      polling = false;
      if (elapsed < DALLAS_NO_BUSY_MS) {
        kind = CONV_NO_BUSY;
      } else {
        kind = CONV_SIGNALED;
        ms = elapsed;
      }
    }
    if (polling && elapsed >= DALLAS_TIMEOUT_MS) {
      polling = false;
      kind = CONV_TIMEOUT;
    }
    const bool finished = !polling && (kind == CONV_SIGNALED || kind == CONV_TIMEOUT || elapsed >= DALLAS_CONVERSION_MS);
    if (!finished && inaOk && now - lastSample >= INA_CONV_SAMPLE_MS) {  // samples only during the conversion
      lastSample = now;
      const float ma = inaSample();
      const float v = ina219.getBusVoltage_V();
      sum += ma;
      n++;
      if (n == 1 || ma > peak) peak = ma;
      if (n == 1 || v < minV) minV = v;
    }
    if (finished) active = false;
    return finished;
  }

  ConvResult result(float idleMa) const {
    ConvResult r = noConv();
    r.kind = kind;
    r.ms = ms;
    r.idleMa = idleMa;
    const bool samples = inaOk && n;
    // Mean only over a known conversion: not with a fixed wait (it would include the rest after
    // the end) and not in parasite power.
    if (samples && (kind == CONV_SIGNALED || kind == CONV_TIMEOUT)) r.convMa = sum / n;
    if (samples && kind != CONV_PARASITE) r.peakMa = peak;
    if (samples) r.minV = minV;
    return r;
  }
};

// ---------------------------------------------------------------- Dallas scan results
#define MAXDALLAS 40

struct DallasEntry {
  uint8_t rom[8];
  float temp;        // reading of the scan
  bool parasite;     // power read by 0xB4 (thermometers only)
  ConvResult conv;   // conversion of the scan
  char verdict[64];  // family line of identifyDallas() (short form)
  char rating[6];    // short rating for the OLED
};

DallasEntry dallas[MAXDALLAS];
byte NDallas = 0;
byte sel = 0;                // selected Dallas (0-based), the same on both screens
bool dallasMore = false;     // the bus has more than MAXDALLAS devices
uint8_t dallasCrcErrors = 0; // ROMs with a bad CRC in the last scan
String DallasScanResult;     // statusMutex

// ---------------------------------------------------------------- live reading of the selected Dallas
struct LiveReading {
  byte index;              // sensor of temp/res (the selected one when it was read)
  byte convIndex;          // sensor of the running conversion
  unsigned long cycleStart, convEnd;
  ConvMeasure meas;
  ConvResult res;          // last conversion of that sensor
  float temp;              // raw reading, NAN when none
  unsigned long tempAt;
  uint32_t seq;            // incremented on every reading (screen redraw)
  float idleMa;            // bus at rest: mean of the last pause between conversions
  float busV;              // VDD at rest
  double idleSum;
  uint16_t idleN;
  unsigned long lastIdleSample;
};
LiveReading live = {};
String liveStatus;  // statusMutex

// Drift of the selected sensor: Dallas - TMP119 of its last live readings.
struct DriftAcc {
  float diff[DRIFT_READINGS], ref[DRIFT_READINGS];
  uint8_t n, next;
};
DriftAcc drift = {};

// ---------------------------------------------------------------- offset monitor
// Web page /offsets. Always running on the selected thermometer (one sensor calibrated at a time):
// each live reading (one every DALLAS_CYCLE_MS) is a sample of Dallas - TMP119 in a 5 min window.
// The window is stable when the linear trend of the offset is within +-MON_MAX_OFFSET_SLOPE (the
// TMP119 trend is shown only: a slow ambient change moves both sensors and leaves the offset
// steady). Start clears the counted samples and counts the current window too; while counting,
// the samples of stable windows enter the statistics (mean, median, |dev|), those that leave the
// window while it is not stable are discarded. Selecting another sensor restarts the window.
// Median from a histogram in 1/128 C bins: the exact step of the difference (Dallas 1/16 C,
// TMP119 1/128 C), +-8 C around the first counted sample.
#define MON_BIN 128
#define MON_BINS 2048
#define MON_MAX_SAMPLES 65535UL         // uint16 bins: counting stops there (36 h at 2 s)
#define MON_WINDOW_MS 300000UL          // stability window (5 min)
#define MON_WINDOW_MIN_SAMPLES 20
#define MON_RING 160                    // > 5 min at one sample every 2 s
// C/h. One 1/16 C Dallas step inside the window gives up to 1.5 x step / window = 1.1 C/h: above
// the limit only while the step is in the middle third of the window (~1.7 min); the samples of
// that stretch stay pending and count when the window is stable again.
#define MON_MAX_OFFSET_SLOPE 1.0f
#define MON_TREND_MIN_MS 60000UL        // trend shown from 1 min of data
#define MON_MIN_SAMPLES_TO_USE 10
#define MON_CHART_MS 600000UL           // chart of the monitor page (10 min)
#define MON_CHART_RING 320              // > 10 min at one sample every 2 s

struct MonSample {
  uint32_t t;         // millis
  int16_t diff, ref;  // x MON_BIN (exact)
};

struct MonState {
  // Window of the selected sensor (always running).
  bool hasSensor;
  uint8_t rom[8];
  MonSample ring[MON_RING];               // oldest at ringHead
  uint16_t ringHead, ringCount, pending;  // pending: newest samples of the window not counted yet
  uint32_t total;                         // samples since the sensor was selected
  float last, lastTemp;                   // last offset and Dallas reading
  float slopeOffset, slopeTmp;            // C/h over the window, NAN before MON_TREND_MIN_MS
  bool stable, everStable;
  uint32_t firstAt, stateSince;
  // Chart: the last MON_CHART_MS of the selected sensor.
  MonSample chart[MON_CHART_RING];        // oldest at chartHead
  uint16_t chartHead, chartCount;
  // Counted samples (since Start).
  bool counting, started;
  uint32_t startAt, stopAt, countFrom, lastCountedAt;
  uint16_t hist[MON_BINS];
  int32_t base;                           // diff * MON_BIN of hist[0]
  uint32_t n, below, above, discarded;
  float minAbs, maxAbs;                   // smallest and largest deviation |Dallas - TMP119|
  double sum, sumRef;
};
MonState mon;
enum MonCmd { MON_NONE, MON_START, MON_STOP, MON_USE };
MonCmd monCmd = MON_NONE;
uint8_t monCmdRom[8];
String monMessage;
SemaphoreHandle_t monMutex = NULL;  // everything above (written by the loop, read by the web)

// Caller holds monMutex (all mon* helpers).
static void monClearCounts() {
  memset(mon.hist, 0, sizeof(mon.hist));
  mon.n = mon.below = mon.above = mon.discarded = 0;
  mon.minAbs = mon.maxAbs = 0;
  mon.sum = mon.sumRef = 0;
  mon.countFrom = mon.lastCountedAt = 0;
}

static void monSelect(const uint8_t *rom, uint32_t now) {
  mon.hasSensor = true;
  memcpy(mon.rom, rom, 8);
  mon.ringHead = mon.ringCount = mon.pending = 0;
  mon.chartHead = mon.chartCount = 0;
  mon.total = 0;
  mon.last = mon.lastTemp = mon.slopeOffset = mon.slopeTmp = NAN;
  mon.stable = mon.everStable = false;
  mon.firstAt = mon.stateSince = now;
  monClearCounts();
  if (mon.counting) mon.startAt = now;
}

// Reference time of the counting: now, or when it stopped.
static uint32_t monNow() {
  return mon.counting ? millis() : mon.stopAt;
}

static void monCount(const MonSample &s) {
  const float diff = (float)s.diff / MON_BIN;
  if (mon.n == 0) {
    mon.base = s.diff - MON_BINS / 2;
    mon.countFrom = s.t;
  }
  const float dev = fabsf(diff);
  if (mon.n == 0 || dev < mon.minAbs) mon.minAbs = dev;
  if (mon.n == 0 || dev > mon.maxAbs) mon.maxAbs = dev;
  mon.sum += diff;
  mon.sumRef += (float)s.ref / MON_BIN;
  mon.n++;
  mon.lastCountedAt = s.t;
  const int32_t b = s.diff - mon.base;
  if (b < 0) mon.below++;
  else if (b >= MON_BINS) mon.above++;
  else mon.hist[b]++;
}

// Loop task: one live reading of the selected sensor.
static void monAdd(const uint8_t *rom, float diff, float ref) {
  xSemaphoreTake(monMutex, portMAX_DELAY);
  const uint32_t now = millis();
  if (!mon.hasSensor || memcmp(mon.rom, rom, 8) != 0) monSelect(rom, now);
  mon.total++;
  mon.last = diff;
  mon.lastTemp = diff + ref;

  // Window: samples older than MON_WINDOW_MS leave it; uncounted ones are discarded.
  while (mon.ringCount && (now - mon.ring[mon.ringHead].t > MON_WINDOW_MS || mon.ringCount >= MON_RING)) {
    mon.ringHead = (mon.ringHead + 1) % MON_RING;
    mon.ringCount--;
    if (mon.pending > mon.ringCount) {
      mon.pending = mon.ringCount;
      if (mon.counting) mon.discarded++;
    }
  }
  MonSample &s = mon.ring[(mon.ringHead + mon.ringCount) % MON_RING];
  s.t = now;
  s.diff = (int16_t)lroundf(diff * MON_BIN);
  s.ref = (int16_t)lroundf(ref * MON_BIN);
  mon.ringCount++;
  mon.pending++;
  while (mon.chartCount && (now - mon.chart[mon.chartHead].t > MON_CHART_MS || mon.chartCount >= MON_CHART_RING)) {
    mon.chartHead = (mon.chartHead + 1) % MON_CHART_RING;
    mon.chartCount--;
  }
  mon.chart[(mon.chartHead + mon.chartCount) % MON_CHART_RING] = s;
  mon.chartCount++;

  // Linear trends over the window (x in hours from now).
  double sx = 0, sxx = 0, sd = 0, sxd = 0, sr = 0, sxr = 0;
  for (uint16_t k = 0; k < mon.ringCount; ++k) {
    const MonSample &w = mon.ring[(mon.ringHead + k) % MON_RING];
    const double x = -(double)(now - w.t) / 3600000.0;
    const double d = (double)w.diff / MON_BIN, r = (double)w.ref / MON_BIN;
    sx += x;
    sxx += x * x;
    sd += d;
    sxd += x * d;
    sr += r;
    sxr += x * r;
  }
  const double cnt = mon.ringCount;
  const double den = cnt * sxx - sx * sx;
  const uint32_t span = now - mon.ring[mon.ringHead].t;
  const bool trend = span >= MON_TREND_MIN_MS && den > 0;
  mon.slopeOffset = trend ? (cnt * sxd - sx * sd) / den : NAN;
  mon.slopeTmp = trend ? (cnt * sxr - sx * sr) / den : NAN;
  const bool full = span >= MON_WINDOW_MS * 95 / 100 && mon.ringCount >= MON_WINDOW_MIN_SAMPLES;
  const bool stable = full && fabsf(mon.slopeOffset) <= MON_MAX_OFFSET_SLOPE;
  if (stable && !mon.stable) mon.stateSince = mon.ring[mon.ringHead].t;  // the whole window is stable
  else if (!stable && mon.stable) mon.stateSince = now;
  mon.stable = stable;
  if (stable) mon.everStable = true;

  if (stable && mon.counting && mon.pending) {
    for (uint16_t k = mon.ringCount - mon.pending; k < mon.ringCount; ++k) monCount(mon.ring[(mon.ringHead + k) % MON_RING]);
    mon.pending = 0;
    if (mon.n >= MON_MAX_SAMPLES) {
      mon.counting = false;
      mon.stopAt = now;
      monMessage = "Stopped: " + String(MON_MAX_SAMPLES) + " samples counted";
    }
  }
  xSemaphoreGive(monMutex);
}

// Value of the counted sample of 0-based rank (sorted), NAN outside the histogram.
static float monRankValue(uint32_t rank) {
  if (rank < mon.below) return NAN;
  rank -= mon.below;
  for (int b = 0; b < MON_BINS; ++b) {
    if (rank < mon.hist[b]) return (float)(mon.base + b) / MON_BIN;
    rank -= mon.hist[b];
  }
  return NAN;
}

static float monMedian() {
  if (!mon.n) return NAN;
  return (monRankValue((mon.n - 1) / 2) + monRankValue(mon.n / 2)) / 2;
}

// ---------------------------------------------------------------- saved records
#define REC_FLAG_DRIFT 0x01     // drift and reference temperature valid
#define REC_FLAG_CURRENTS 0x02  // saved with a single device on the bus: conversion and currents
#define REC_FLAG_MEDIAN 0x04    // drift = median of the offset monitor (else mean of DRIFT_READINGS readings)

struct SavedRecord {
  uint8_t version;
  uint8_t flags;
  uint8_t convKind;  // ConvEnd
  uint8_t reserved;
  uint8_t rom[8];
  char name[NAME_LEN];
  uint32_t epoch;         // local time of the save, 0 = unknown (no NTP yet)
  uint32_t driftN;        // readings behind the drift
  uint32_t driftSeconds;  // time span of those readings (offset monitor), 0 for the 10-reading mean
  float drift;            // Dallas - TMP119 (C): mean, or median with REC_FLAG_MEDIAN
  float refC;             // mean TMP119 temperature of those readings
  float convMs, convMa, idleMa;
};
static_assert(sizeof(SavedRecord) == 68, "SavedRecord layout");

SavedRecord records[MAX_RECORDS];
bool recUsed[MAX_RECORDS];
SemaphoreHandle_t recMutex = NULL;  // records, pending save, save message

struct PendingSave {
  bool active;
  uint8_t rom[8];
  char name[NAME_LEN];
  unsigned long since;
};
PendingSave pending = {};
String saveMessage;

// ---------------------------------------------------------------- buttons
struct Button {
  uint8_t pin;
  bool stable;       // debounced state (true = pressed)
  bool lastRaw;
  unsigned long changedAt;
};

Button buttonL = {PINBTNL, false, false, 0};
Button buttonR = {PINBTNR, false, false, 0};

static void debounce(Button &b) {
  const bool raw = !digitalRead(b.pin);
  const unsigned long now = millis();
  if (raw != b.lastRaw) {
    b.lastRaw = raw;
    b.changedAt = now;
  }
  if (raw != b.stable && now - b.changedAt >= BUTTON_DEBOUNCE_MS) b.stable = raw;
}

enum Gesture { G_NONE, G_LEFT, G_RIGHT, G_BOTH };

// A gesture ends when both buttons are released: the two pressed at any moment of it = G_BOTH.
static Gesture readGesture() {
  static bool active = false, sawL = false, sawR = false;
  debounce(buttonL);
  debounce(buttonR);
  if (buttonL.stable || buttonR.stable) {
    active = true;
    sawL |= buttonL.stable;
    sawR |= buttonR.stable;
    return G_NONE;
  }
  if (!active) return G_NONE;
  const Gesture g = sawL && sawR ? G_BOTH : sawL ? G_LEFT : G_RIGHT;
  active = sawL = sawR = false;
  return g;
}

// Wi-Fi, OTA and the trim watch keep running. The trim watch uses the 1-Wire bus, so it waits
// while a conversion is running.
static void serviceTasks(bool busFree) {
  iotkWifiProcess();
  handle_IOTK();
  if (busFree) dallasMgrProcess();
}

// ---------------------------------------------------------------- helpers
static bool isThermometerFamily(uint8_t family) {
  return family == 0x28 || family == 0x10 || family == 0x22; // DS18B20, DS18S20, DS1822
}

static bool validTemperature(float t) {
  return isfinite(t) && t > -127 && t < 85; // -127: no answer; 85: power-up value
}

static String romText(const uint8_t *rom) {
  char buf[24];
  snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X%02X%02X",
           rom[0], rom[1], rom[2], rom[3], rom[4], rom[5], rom[6], rom[7]);
  return String(buf);
}

static bool selectedIsThermometer() {
  return sel < NDallas && isThermometerFamily(dallas[sel].rom[0]);
}

// Live values belong to the selected sensor and are recent.
static bool liveFresh() {
  return selectedIsThermometer() && live.index == sel && isfinite(live.temp) &&
         millis() - live.tempAt < 3 * DALLAS_CYCLE_MS;
}

static bool tmpFresh() {
  return tmpAddr && isfinite(tmpTemp) && millis() - tmpAt < TMP_STALE_MS;
}

// mA from 1 mA up, uA below; "> 3.2 mA" when the shunt input is saturated.
static String formatCurrent(float ma) {
  if (!isfinite(ma)) return "N/D";
  if (ma >= INA_FULL_MA) return "> " + String(INA_FULL_MA, 1) + " mA";
  if (fabsf(ma) >= 1.0f) return String(ma, 3) + " mA";
  const float ua = ma * 1000.0f;
  return String(ua, fabsf(ua) >= 100.0f ? 0 : 1) + " uA";
}

static String formatVolts(float v) {
  return isfinite(v) ? String(v, 3) + " V" : String("N/D");
}

// ---------------------------------------------------------------- texts of a conversion
// OLED: conversion time.
static String convTimeText(const ConvResult &r) {
  switch (r.kind) {
    case CONV_SIGNALED: return String((long)r.ms) + " ms";
    case CONV_PARASITE: return "n/a";  // the header says Parasite
    case CONV_NO_BUSY: return "no end signal";
    case CONV_TIMEOUT: return "> " + String(DALLAS_TIMEOUT_MS) + " ms";
    default: return "--";
  }
}

// OLED: what the conversion adds to the bus at rest (peak when saturated).
static String convNetText(const ConvResult &r) {
  if (!inaOk) return "N/D";
  if (r.kind == CONV_NONE) return "--";
  if (r.kind == CONV_PARASITE || r.kind == CONV_NO_BUSY) return "n/a";
  if (r.peakMa >= INA_FULL_MA) return formatCurrent(r.peakMa);
  return formatCurrent(netMa(r));
}

// Web and Serial. The scan subtracts the bus at rest measured before its conversions; the live
// cycle subtracts the mean between its conversions (LIVE_IDLE).
#define LIVE_IDLE "the idle between conversions"
static String convWebText(const ConvResult &r, const char *idleName = "the bus at rest") {
  String st;
  switch (r.kind) {
    case CONV_NONE: return "no conversion (no answer)";
    case CONV_SIGNALED: st = "conversion " + String((long)r.ms) + " ms"; break;
    case CONV_PARASITE: st = "parasite power: conversion time and current not measurable (fixed 800 ms wait)"; break;
    case CONV_NO_BUSY: st = "the sensor does not signal the end of the conversion (fixed 800 ms wait)"; break;
    case CONV_TIMEOUT: st = "no end signal within " + String(DALLAS_TIMEOUT_MS) + " ms"; break;
  }
  if (isfinite(r.convMa))
    st += ", " + formatCurrent(r.convMa) + " during it (peak " + formatCurrent(r.peakMa) + "), " + formatCurrent(netMa(r)) +
          " above " + idleName + " (" + formatCurrent(r.idleMa) + ")";
  else if (isfinite(r.peakMa))
    st += ", peak " + formatCurrent(r.peakMa);
  if (isfinite(r.minV)) st += "; lowest VDD " + formatVolts(r.minV);
  return st;
}

// ---------------------------------------------------------------- OLED helpers
void displayBtnL(String txt) {
  oled.setTextSize(1);
  int16_t x, y;
  uint16_t w, h;
  oled.getTextBounds(txt, 0, 0, &x, &y, &w, &h);
  oled.setCursor(0, SCREEN_HEIGHT - h);
  oled.print(txt);
}

void displayBtnR(String txt) {
  oled.setTextSize(1);
  int16_t x, y;
  uint16_t w, h;
  oled.getTextBounds(txt, 0, 0, &x, &y, &w, &h);
  oled.setCursor(SCREEN_WIDTH - w, SCREEN_HEIGHT - h);
  oled.print(txt);
}

static void printRight(const char *txt, int16_t y) {
  int16_t x0, y0;
  uint16_t w, h;
  oled.getTextBounds(String(txt), 0, 0, &x0, &y0, &w, &h);
  oled.setCursor(SCREEN_WIDTH - w, y);
  oled.print(txt);
}

// Word-wrapped text in size 1 (21 columns), at most maxLines lines from y, 9 pixels apart.
static void printWrapped(const char *text, int16_t y, uint8_t maxLines) {
  const size_t cols = SCREEN_WIDTH / 6;
  const char *p = text;
  for (uint8_t line = 0; line < maxLines && *p; ++line) {
    while (*p == ' ') ++p;
    size_t take = strlen(p);
    if (take > cols) {
      size_t space = cols;
      while (space > 0 && p[space] != ' ') --space;
      take = space > 0 ? space : cols;
    }
    oled.setCursor(0, y + line * 9);
    for (size_t i = 0; i < take; ++i) oled.write(p[i]);
    p += take;
  }
}

// n of m: sensor being converted (0: listing the bus).
void scanDallasOLedMsg(byte n, byte m) {
  oled.clearDisplay();
  oled.setCursor(0, 0);
  oled.setTextColor(WHITE);
  oled.setTextSize(2);
  oled.println("Scanning");
  if (n) {
    oled.print(n);
    oled.print("/");
    oled.print(m);
  }
  oled.display();
}

// ---------------------------------------------------------------- status texts for the web
static void updateLiveStatus() {
  String st;
  if (selectedIsThermometer()) {
    st = "Selected Dallas " + String(sel + 1) + "/" + String(NDallas) + " (" + romText(dallas[sel].rom) + "): " +
         (liveFresh() && validTemperature(live.temp) ? String(live.temp, 2) + " C" : String("N/D"));
    if (liveFresh()) st += "; " + convWebText(live.res, LIVE_IDLE);
    st += "<br>";
  } else if (NDallas) {
    st = "Selected device " + String(sel + 1) + "/" + String(NDallas) + " is not a thermometer<br>";
  }
  xSemaphoreTake(statusMutex, portMAX_DELAY);
  liveStatus = st;
  xSemaphoreGive(statusMutex);
}

// ---------------------------------------------------------------- Dallas scan
// Verdict (second line) and short rating from the identifyDallas() text.
static void fillFromIdentify(DallasEntry &e, const String &text) {
  e.verdict[0] = '\0';
  const int firstBreak = text.indexOf('\n');
  if (firstBreak >= 0) {
    int end = text.indexOf('\n', firstBreak + 1);
    if (end < 0) end = text.length();
    strlcpy(e.verdict, text.substring(firstBreak + 1, end).c_str(), sizeof(e.verdict));
  }
  // Short forms of the long lines, for 2 lines of the OLED (the web keeps the full text).
  if (strncmp(e.verdict, "Family A1, consistent", 21) == 0)
    strlcpy(e.verdict, "Family A1, genuine Maxim/Analog", sizeof(e.verdict));
  else if (strstr(e.verdict, "inconclusive"))
    strlcpy(e.verdict, e.verdict[0] == 'F' ? "Family A, inconclusive: scan again" : "Clone, inconclusive: scan again",
            sizeof(e.verdict));
  else if (strncmp(e.verdict, "Could not read", 14) == 0)
    strlcpy(e.verdict, "Scratchpad CRC error: scan again", sizeof(e.verdict));
  const int at = text.indexOf("Rating: ");
  if (at < 0)                                     strcpy(e.rating, "ERR");
  else if (text.startsWith("Genuine", at + 8))    strcpy(e.rating, "ORIG");
  else if (text.startsWith("Fair", at + 8))       strcpy(e.rating, "FAIR");
  else if (text.startsWith("Unreliable", at + 8)) strcpy(e.rating, "BAD");
  else                                            strcpy(e.rating, "?");
}

static void driftReset() {
  drift.n = drift.next = 0;
}

static void driftAdd(float diff, float ref) {
  drift.diff[drift.next] = diff;
  drift.ref[drift.next] = ref;
  drift.next = (drift.next + 1) % DRIFT_READINGS;
  if (drift.n < DRIFT_READINGS) drift.n++;
}

static float driftMean(const float *values) {
  float sum = 0;
  for (uint8_t i = 0; i < drift.n; ++i) sum += values[i];
  return drift.n ? sum / drift.n : NAN;
}

// A running conversion is left to finish (and discarded): the trim watch waits for it.
static void resetLive() {
  live.temp = NAN;
  live.res = noConv();
  live.cycleStart = millis() - DALLAS_CYCLE_MS;  // next cycle right away
  live.seq++;  // screens show the new selection
  driftReset();
}

// Mean current of the bus at rest over ms (NAN without the INA219).
static float measureIdle(unsigned long ms) {
  if (!inaOk) return NAN;
  double sum = 0;
  uint16_t n = 0;
  const unsigned long start = millis();
  unsigned long last = start;
  while (millis() - start < ms) {
    serviceTasks(false);
    if (millis() - last >= INA_CONV_SAMPLE_MS) {
      last = millis();
      sum += inaSample();
      n++;
    }
    delay(1);
  }
  return n ? sum / n : NAN;
}

void doScanDallas() {
  scanDallasOLedMsg(0, 0);
  resetLive();
  live.meas.active = live.meas.polling = false;  // the scan conversions replace a running one
  dt.begin();  // sensors plugged in after boot, parasite power
  dt.setWaitForConversion(false);

  // The list is built here and copied to dallas[] at the end, under statusMutex: the web pages
  // never see a half-built list.
  static DallasEntry found[MAXDALLAS];
  byte count = 0;
  bool more = false;
  uint8_t crcErrors = 0;

  // 1. ROMs on the bus.
  uint8_t rom[8];
  ds.reset_search();
  while (ds.search(rom)) {
    if (OneWire::crc8(rom, 7) != rom[7]) {
      if (crcErrors < 255) crcErrors++;
      continue;
    }
    if (count >= MAXDALLAS) {
      more = true;
      break;
    }
    memcpy(found[count++].rom, rom, 8);
  }

  // 2. Bus at rest, then one measured conversion per sensor: never two together (each conversion
  // also drops VDD on the 100 ohm shunt).
  const float idleMa = measureIdle(SCAN_IDLE_MS);
  String result;
  if (isfinite(idleMa)) result = "Bus at rest: " + formatCurrent(idleMa) + "<br>";
  ConvMeasure m = {};
  for (byte i = 0; i < count; ++i) {
    DallasEntry &e = found[i];
    memcpy(rom, e.rom, 8);
    e.parasite = false;
    e.conv = noConv();
    String text;
    if (isThermometerFamily(rom[0])) {
      scanDallasOLedMsg(i + 1, count);
      e.parasite = dt.readPowerSupply(rom);
      e.temp = DEVICE_DISCONNECTED_C;
      if (m.begin(rom, e.parasite)) {
        while (!m.step()) {
          serviceTasks(false);
          delay(1);
        }
        e.temp = dt.getTempC(rom);
        e.conv = m.result(idleMa);
      }
      // Read only (identifyDallas): nothing is written to the sensor.
      text = rom[0] == 0x28 ? identifyDallas(&ds, rom) : "Thermometer " + romText(rom) + "\nNot a DS18B20.";
      fillFromIdentify(e, text);
      if (rom[0] != 0x28) strcpy(e.rating, "-");
      Serial.printf("[SCAN] %d/%d %s\n%s\nTemperature %.4f C, power %s; %s\n", i + 1, count, romText(rom).c_str(),
                    text.c_str(), e.temp, e.parasite ? "parasite" : "external", convWebText(e.conv).c_str());
    } else {
      e.temp = DEVICE_DISCONNECTED_C;
      char line[48];
      snprintf(line, sizeof(line), "Not a thermometer (family %02X).", rom[0]);
      strlcpy(e.verdict, line, sizeof(e.verdict));
      strcpy(e.rating, "-");
      text = "Device " + romText(rom) + "\n" + line;
    }
    text.replace("\n", "<br>&nbsp;&nbsp;");
    result += String(i + 1) + " --> " + text;
    if (isThermometerFamily(rom[0]))
      result += "<br>&nbsp;&nbsp;Temperature: " + (validTemperature(e.temp) ? String(e.temp, 2) + " C" : String("invalid")) +
                "; power: " + (e.parasite ? "parasite" : "external") + "<br>&nbsp;&nbsp;" + convWebText(e.conv);
    result += "<br>";
  }
  if (more) result += "More than " + String(MAXDALLAS) + " devices on the bus: only the first ones listed.<br>";
  if (crcErrors) result += String(crcErrors) + " ROM(s) with a CRC error (bus problem?).<br>";
  if (!count && !crcErrors) result = "No 1-Wire device found.<br>";

  xSemaphoreTake(statusMutex, portMAX_DELAY);
  memcpy(dallas, found, count * sizeof(DallasEntry));
  NDallas = count;
  sel = 0;
  dallasMore = more;
  dallasCrcErrors = crcErrors;
  DallasScanResult = result;
  xSemaphoreGive(statusMutex);
  resetLive();
  updateLiveStatus();

  dallasMgrRequestRescan();  // the trim watch sees the sensors just plugged in
}

// ---------------------------------------------------------------- live reading
// Sensors converted in a cycle: the selected one. -1: end of the cycle.
static int liveNextIndex(int after) {
  return after < 0 && selectedIsThermometer() ? sel : -1;
}

static void liveFinish(byte i, float t, const ConvResult &res, unsigned long at) {
  const uint8_t *rom = dallas[i].rom;
  if (i != sel) return;  // the selection changed meanwhile
  if (validTemperature(t) && tmpFresh()) monAdd(rom, t - tmpTemp, tmpTemp);
  live.index = i;
  live.temp = t;
  live.tempAt = at;
  live.res = res;
  if (validTemperature(t) && tmpFresh()) driftAdd(t - tmpTemp, tmpTemp);
  Serial.printf("[LIVE] %d/%d %s T=%.4f C TMP=%.4f C; %s\n", i + 1, NDallas, romText(rom).c_str(), t,
                tmpFresh() ? tmpTemp : NAN, convWebText(res, LIVE_IDLE).c_str());
  live.seq++;
  updateLiveStatus();
}

// Starts the next conversion of the cycle after sensor `after` (-1: first).
static void liveStartFrom(int after) {
  for (int i = liveNextIndex(after); i >= 0; i = liveNextIndex(i)) {
    live.convIndex = i;
    if (live.meas.begin(dallas[i].rom, dallas[i].parasite)) return;
    liveFinish(i, DEVICE_DISCONNECTED_C, noConv(), millis());  // no answer
  }
}

static void liveProcess() {
  const unsigned long now = millis();
  if (live.meas.active) {
    if (!live.meas.step()) return;
    live.convEnd = millis();
    const byte i = live.convIndex;
    if (i >= NDallas) return;
    const uint8_t *rom = dallas[i].rom;
    const float t = dt.getTempC(rom);
    float corrected = t;
    dallasMgrCorrect(rom, corrected);  // feeds the /dallas page and its power-up (85 C) check; raw value shown
    liveFinish(i, t, live.meas.result(live.idleMa), live.convEnd);
    liveStartFrom(i);  // next sensor of the cycle
    return;
  }

  // Bus at rest: from 100 ms after a conversion to the start of the next one.
  if (inaOk && now - live.lastIdleSample >= INA_IDLE_SAMPLE_MS && now - live.convEnd >= 100) {
    live.lastIdleSample = now;
    live.idleSum += inaSample();
    live.idleN++;
  }
  if (now - live.cycleStart < DALLAS_CYCLE_MS) return;
  live.cycleStart = now;
  live.idleMa = inaOk && live.idleN ? live.idleSum / live.idleN : NAN;
  live.busV = inaOk ? ina219.getBusVoltage_V() : NAN;
  live.idleSum = 0;
  live.idleN = 0;
  liveStartFrom(-1);
}

// ---------------------------------------------------------------- TMP119 (registers of the TMP117 family)
static bool tmpRead16(uint8_t addr, uint8_t reg, uint16_t &value) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)2) != 2) return false;
  value = (uint16_t)Wire.read() << 8;
  value |= Wire.read();
  return true;
}

static void tmpProbe() {
  for (uint8_t a = TMP119_FIRST; a <= TMP119_LAST; ++a) {
    if (a == INA219_I2C) continue;
    Wire.beginTransmission(a);  // address ACK first: no read errors on the Serial for empty addresses
    if (Wire.endTransmission() != 0) continue;
    uint16_t id;
    if (tmpRead16(a, 0x0F, id) && (id & 0x0FFF) == 0x0117) {  // device ID: 0x117 (TMP117/TMP119)
      tmpAddr = a;
      tmpId = id;
      tmpFails = 0;
      Serial.printf("TMP119 at 0x%02X (ID 0x%04X)\n", a, id);
      return;
    }
  }
}

static void i2cSensorsProcess() {
  static unsigned long lastProbe = 0, lastTmpRead = 0;
  const unsigned long now = millis();
  if (lastProbe == 0 || now - lastProbe >= I2C_PROBE_MS) {
    lastProbe = now;
    Wire.beginTransmission(INA219_I2C);
    const bool inaPresent = Wire.endTransmission() == 0;
    if (inaPresent && !inaOk) {
      inaOk = ina219.begin();
      if (inaOk) {
        Wire.beginTransmission(INA219_I2C);  // configuration register (see INA_CONFIG)
        Wire.write(0x00);
        Wire.write(INA_CONFIG >> 8);
        Wire.write(INA_CONFIG & 0xFF);
        inaOk = Wire.endTransmission() == 0;
        Serial.println(inaOk ? "INA219 found" : "INA219 configuration failed");
      }
    } else if (!inaPresent && inaOk) {
      inaOk = false;
      live.idleMa = live.busV = NAN;
      live.res = noConv();
      Serial.println("INA219 lost");
    }
    if (!tmpAddr) tmpProbe();
  }
  if (tmpAddr && now - lastTmpRead >= TMP_READ_MS) {
    lastTmpRead = now;
    uint16_t raw;
    if (tmpRead16(tmpAddr, 0x00, raw)) {
      tmpFails = 0;
      if (raw != 0x8000) {  // 0x8000 (-256 C): no conversion yet
        tmpTemp = (int16_t)raw * 0.0078125f;
        tmpAt = now;
      }
    } else if (++tmpFails >= 3) {
      Serial.printf("TMP119 at 0x%02X lost\n", tmpAddr);
      tmpAddr = 0;
      tmpTemp = NAN;
    }
  }
}

// ---------------------------------------------------------------- saved records
static void recordKey(char *key, size_t size, int i) {
  snprintf(key, size, "r%d", i);
}

static void loadRecords() {
  Preferences prefs;
  if (!prefs.begin("diagrec", false)) return;
  int n = 0;
  for (int i = 0; i < MAX_RECORDS; ++i) {
    char key[8];
    recordKey(key, sizeof(key), i);
    recUsed[i] = false;
    if (!prefs.isKey(key) || prefs.getBytesLength(key) != sizeof(SavedRecord)) continue;
    prefs.getBytes(key, &records[i], sizeof(SavedRecord));
    recUsed[i] = records[i].version == REC_VERSION;  // other formats are ignored
    if (recUsed[i]) n++;
  }
  prefs.end();
  Serial.printf("[REC] %d saved record(s)\n", n);
}

// Index of the ROM's record, -1 if none (caller holds recMutex).
static int findRecord(const uint8_t *rom) {
  for (int i = 0; i < MAX_RECORDS; ++i)
    if (recUsed[i] && memcmp(records[i].rom, rom, 8) == 0) return i;
  return -1;
}

static bool findRecordCopy(const uint8_t *rom, SavedRecord &out) {
  xSemaphoreTake(recMutex, portMAX_DELAY);
  const int i = findRecord(rom);
  if (i >= 0) out = records[i];
  xSemaphoreGive(recMutex);
  return i >= 0;
}

// Replaces the ROM's record (no history); a new ROM takes a free slot or the oldest save.
static bool storeRecord(const SavedRecord &r) {
  xSemaphoreTake(recMutex, portMAX_DELAY);
  int slot = findRecord(r.rom);
  for (int i = 0; slot < 0 && i < MAX_RECORDS; ++i)
    if (!recUsed[i]) slot = i;
  if (slot < 0) {
    slot = 0;
    for (int i = 1; i < MAX_RECORDS; ++i)
      if (records[i].epoch < records[slot].epoch) slot = i;
  }
  records[slot] = r;
  recUsed[slot] = true;
  // NVS written under recMutex: a delete of the same ROM cannot interleave.
  Preferences prefs;
  char key[8];
  recordKey(key, sizeof(key), slot);
  const bool ok = prefs.begin("diagrec", false) && prefs.putBytes(key, &r, sizeof(r)) == sizeof(r);
  prefs.end();
  xSemaphoreGive(recMutex);
  return ok;
}

// Deletes the ROM's record (web task).
enum DeleteResult { DEL_OK, DEL_NOT_FOUND, DEL_NVS_ERROR };
static DeleteResult deleteRecord(const uint8_t *rom) {
  xSemaphoreTake(recMutex, portMAX_DELAY);
  DeleteResult res = DEL_OK;
  const int slot = findRecord(rom);
  if (slot < 0) res = DEL_NOT_FOUND;
  else {
    recUsed[slot] = false;
    Preferences prefs;
    char key[8];
    recordKey(key, sizeof(key), slot);
    if (!prefs.begin("diagrec", false) || !prefs.remove(key)) res = DEL_NVS_ERROR;
    prefs.end();
  }
  xSemaphoreGive(recMutex);
  return res;
}

static String formatEpoch(uint32_t epoch) {
  if (!epoch) return "date unknown";
  unsigned long day;
  int8_t dow, h, m, s, dd, mo;
  int16_t y;
  convertFromEpoch(epoch, day, dow, h, m, s, dd, mo, y);
  char buf[20];
  snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d", y, mo, dd, h, m);
  return String(buf);
}

static String formatDrift(float d) {
  if (!isfinite(d)) return "N/D";
  char buf[16];
  snprintf(buf, sizeof(buf), "%+.3f C", d);
  return String(buf);
}

static void finishPending(const String &message) {
  xSemaphoreTake(recMutex, portMAX_DELAY);
  pending.active = false;
  saveMessage = message;
  xSemaphoreGive(recMutex);
  Serial.printf("[REC] %s\n", message.c_str());
}

// A save asked by the web: selects the sensor, waits for DRIFT_READINGS live readings (drift),
// then stores the record. Loop task (bus and selection).
static void recordsProcess() {
  xSemaphoreTake(recMutex, portMAX_DELAY);
  const PendingSave p = pending;
  xSemaphoreGive(recMutex);
  if (!p.active) return;

  int idx = -1;
  for (int i = 0; i < NDallas; ++i)
    if (memcmp(dallas[i].rom, p.rom, 8) == 0 && isThermometerFamily(dallas[i].rom[0])) idx = i;
  const String romName = romText(p.rom);
  if (idx < 0) {
    finishPending(romName + " is not on the bus (scan again): not saved");
    return;
  }
  if (sel != idx) {  // the drift needs live readings of this sensor
    sel = idx;
    resetLive();
    updateLiveStatus();
    return;
  }
  const bool timedOut = millis() - p.since >= SAVE_TIMEOUT_MS;
  if (!liveFresh()) {
    if (timedOut) finishPending(romName + ": no reading in " + String(SAVE_TIMEOUT_MS / 1000) + " s, not saved");
    return;
  }
  if (tmpFresh() && drift.n < DRIFT_READINGS && !timedOut) return;  // collecting
  if (tmpFresh() && drift.n == 0) {
    finishPending(romName + ": no valid Dallas reading for the drift, not saved");
    return;
  }

  SavedRecord r = {};
  r.version = REC_VERSION;
  memcpy(r.rom, p.rom, 8);
  strlcpy(r.name, p.name, sizeof(r.name));
  r.epoch = NTPEpoch();  // 0 before the first NTP sync
  r.drift = r.refC = r.convMs = r.convMa = r.idleMa = NAN;
  r.convKind = CONV_NONE;
  if (drift.n) {
    r.flags |= REC_FLAG_DRIFT;
    r.driftN = drift.n;
    r.drift = driftMean(drift.diff);
    r.refC = driftMean(drift.ref);
  }
  if (NDallas == 1) {  // a single device: the currents are this sensor's
    r.flags |= REC_FLAG_CURRENTS;
    r.convKind = live.res.kind;
    r.convMs = live.res.ms;
    r.convMa = live.res.convMa;
    r.idleMa = live.res.idleMa;
  }
  const bool ok = storeRecord(r);
  finishPending(ok ? romName + " saved" + (r.name[0] ? String(" as \"") + r.name + "\"" : String("")) +
                         ", drift " + formatDrift(r.drift) + (drift.n ? " (" + String(drift.n) + " readings)" : String(""))
                   : romName + ": NVS write failed");
}

static String formatDuration(unsigned long s) {
  char buf[16];
  snprintf(buf, sizeof(buf), "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
  return String(buf);
}

// Commands of the /offsets page, run by the loop task (records, live readings).
static void monitorProcess() {
  xSemaphoreTake(monMutex, portMAX_DELAY);
  const MonCmd cmd = monCmd;
  uint8_t rom[8];
  memcpy(rom, monCmdRom, 8);
  monCmd = MON_NONE;
  if (cmd == MON_START) {
    monClearCounts();
    mon.counting = mon.started = true;
    mon.startAt = millis();
    mon.pending = mon.ringCount;  // the current window counts too, once it is stable
    monMessage = "";
  } else if (cmd == MON_STOP && mon.counting) {
    mon.counting = false;
    mon.stopAt = millis();
  }
  const bool same = mon.hasSensor && memcmp(mon.rom, rom, 8) == 0;
  const float median = same ? monMedian() : NAN;
  const uint32_t n = same ? mon.n : 0;
  const float ref = n ? mon.sumRef / n : NAN;
  const uint32_t countedS = n ? (mon.lastCountedAt - mon.countFrom) / 1000 : 0;
  xSemaphoreGive(monMutex);
  if (cmd != MON_USE) return;

  const String romName = romText(rom);
  String message;
  if (!same) {
    message = romName + " is no longer the monitored sensor, not saved";
  } else if (n < MON_MIN_SAMPLES_TO_USE || !isfinite(median)) {
    message = romName + ": no stable samples counted yet, not saved";
  } else {
    SavedRecord r;
    if (!findRecordCopy(rom, r)) {  // new record: no name, no currents
      r = {};
      memcpy(r.rom, rom, 8);
      r.convKind = CONV_NONE;
      r.convMs = r.convMa = r.idleMa = NAN;
    }
    r.version = REC_VERSION;
    r.flags |= REC_FLAG_DRIFT | REC_FLAG_MEDIAN;
    r.drift = median;
    r.refC = ref;
    r.driftN = n;
    r.driftSeconds = countedS;  // from the first to the last counted sample
    r.epoch = NTPEpoch();
    const bool selected = sel < NDallas && memcmp(dallas[sel].rom, rom, 8) == 0;
    if (NDallas == 1 && selected && liveFresh()) {  // a single device: the currents are this sensor's
      r.flags |= REC_FLAG_CURRENTS;
      r.convKind = live.res.kind;
      r.convMs = live.res.ms;
      r.convMa = live.res.convMa;
      r.idleMa = live.res.idleMa;
    }
    message = storeRecord(r) ? romName + ": median " + formatDrift(median) + " saved as the offset (" + String(n) + " samples)"
                             : romName + ": NVS write failed";
  }
  Serial.printf("[MON] %s\n", message.c_str());
  xSemaphoreTake(monMutex, portMAX_DELAY);
  monMessage = message;
  xSemaphoreGive(monMutex);
}

// ---------------------------------------------------------------- screens
enum Screen { SCREEN_HOME, SCREEN_DETAIL, SCREEN_END, SCREEN_NET };
Screen screen = SCREEN_HOME;
Screen screenBeforeNet = SCREEN_HOME;

// Bus at rest (all sensors).
static String idleCurrentText() {
  return inaOk ? formatCurrent(live.idleMa) : String("N/D");
}

static void drawHome() {
  oled.clearDisplay();
  oled.setTextColor(WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print("Dallas (");
  oled.print(NDallas ? sel + 1 : 0);
  oled.print("/");
  oled.print(NDallas);
  oled.print("): ");
  oled.print(liveFresh() && validTemperature(live.temp) ? String(live.temp, 2) : String("N/D"));
  oled.setCursor(0, 12);
  oled.print("TMP: ");
  oled.print(tmpFresh() ? String(tmpTemp, 2) : String("N/D"));
  oled.setCursor(0, 24);
  oled.print("I conv-idle: ");
  oled.print(liveFresh() ? convNetText(live.res) : String("--"));
  oled.setCursor(0, 36);
  oled.print("I idle: ");
  oled.print(idleCurrentText());
  displayBtnL("Scan");
  if (NDallas > 1) displayBtnR("Prox >>");
  oled.display();
}

// Presentation of the selected Dallas: page 0 = identification, page 1 = measurements.
byte detailPage = 0;

static void drawDetailHeader(const DallasEntry &e) {
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print("Dallas ");
  oled.print(sel + 1);
  oled.print("/");
  oled.print(NDallas);
  if (dallasMore) oled.print("+");
  if (isThermometerFamily(e.rom[0])) printRight(e.parasite ? "Parasite" : "External", 0);
}

static void drawDetail() {
  oled.clearDisplay();
  oled.setTextColor(WHITE);
  if (NDallas == 0) {
    oled.setTextSize(2);
    oled.setCursor(0, 0);
    if (dallasCrcErrors) {
      oled.println("CRC error");
      oled.println(" on bus");
    } else {
      oled.println("No Dallas");
      oled.println(" found");
    }
    displayBtnR("<< Voltar");
    oled.display();
    return;
  }

  const DallasEntry &e = dallas[sel];
  const bool thermometer = isThermometerFamily(e.rom[0]);
  drawDetailHeader(e);

  if (detailPage == 0) {
    oled.setCursor(0, 11);
    oled.print(romText(e.rom));
    printWrapped(e.verdict, 22, 2);  // rows 22 and 31 (2 lines, see fillFromIdentify)
    oled.setTextSize(2);
    oled.setCursor(0, 40);
    oled.print(e.rating);
    displayBtnR("Medidas >>");
  } else {
    if (thermometer) {
      // Live reading when there is one, otherwise the scan.
      const bool fresh = liveFresh();
      const float t = fresh ? live.temp : e.temp;
      const ConvResult &r = fresh ? live.res : e.conv;
      oled.setCursor(0, 11);
      oled.print("Temp:   ");
      oled.print(validTemperature(t) ? String(t, 2) + " C" : String("FAULT"));
      oled.setCursor(0, 21);
      oled.print("Conv:   ");
      oled.print(convTimeText(r));
      oled.setCursor(0, 31);
      oled.print("I conv-idle: ");
      oled.print(convNetText(r));
    } else {
      oled.setCursor(0, 11);
      oled.print("Not a thermometer");
    }
    oled.setCursor(0, 41);
    oled.print("I idle: ");
    oled.print(idleCurrentText());
    displayBtnR("<< Identificacao");
  }
  displayBtnL("Prox");  // after the last one: the "Fim" screen
  oled.display();
}

// After "Prox" on the last Dallas.
static void drawEnd() {
  oled.clearDisplay();
  oled.setTextColor(WHITE);
  oled.setTextSize(2);
  oled.setCursor(46, 16);
  oled.print("Fim");
  displayBtnL("Primeiro");
  displayBtnR("Voltar");
  oled.display();
}

static void drawNet() {
  static IotkWifiInfo info;
  iotkWifiGetInfo(info);
  oled.clearDisplay();
  oled.setTextColor(WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  if (info.station == IotkWifiStation::Connected || info.station == IotkWifiStation::RouterSilent) {
    oled.println(info.ssid);
    oled.print("IP: ");
    oled.println(info.ip);
    oled.print("RSSI: ");
    oled.println(info.rssi);
    if (info.station == IotkWifiStation::RouterSilent) oled.println("router silent");
  } else if (info.station == IotkWifiStation::Unconfigured) {
    oled.println("Wi-Fi not configured");
  } else {
    oled.println("conectando...");
    oled.println(info.ssid);
  }
  if (info.apActive) {
    oled.setCursor(0, 32);
    oled.print("AP: ");
    oled.println(info.apSsid);
    oled.print("IP: ");
    oled.println(info.apIp);
  }
  displayBtnR("<< Voltar");
  oled.display();
}

static void nextDallas() {
  if (NDallas < 2) return;
  sel = (sel + 1) % NDallas;
  resetLive();
  updateLiveStatus();
}

static void screenProcess() {
  static bool redraw = true;
  static uint32_t drawnSeq = 0;
  static unsigned long lastDraw = 0;

  const Gesture g = readGesture();
  if (g == G_BOTH && screen != SCREEN_NET) {
    screenBeforeNet = screen;
    screen = SCREEN_NET;
    redraw = true;
  } else if (g != G_NONE) {
    switch (screen) {
      case SCREEN_HOME:
        if (g == G_LEFT) {
          doScanDallas();
          screen = SCREEN_DETAIL;
          detailPage = 0;
        } else if (g == G_RIGHT) {
          nextDallas();
        }
        break;
      case SCREEN_DETAIL:
        if (!NDallas) {
          if (g == G_RIGHT) screen = SCREEN_HOME;  // "No Dallas found"
        } else if (g == G_LEFT) {  // next, same page; after the last one: "Fim"
          if (sel + 1 < NDallas) nextDallas();
          else screen = SCREEN_END;
        } else if (g == G_RIGHT) {
          detailPage = detailPage == 0 ? 1 : 0;  // identification <-> measurements
        }
        break;
      case SCREEN_END:
        if (g == G_LEFT) {  // first Dallas, same page
          if (sel != 0) {
            sel = 0;
            resetLive();
            updateLiveStatus();
          }
          screen = SCREEN_DETAIL;
        } else if (g == G_RIGHT) {
          screen = SCREEN_HOME;
        }
        break;
      case SCREEN_NET:
        screen = screenBeforeNet;  // any button
        break;
    }
    redraw = true;
  }

  const unsigned long now = millis();
  if (!redraw && live.seq != drawnSeq) redraw = screen != SCREEN_NET;
  if (!redraw && screen != SCREEN_DETAIL && now - lastDraw >= 1000) redraw = true;  // TMP, Wi-Fi
  if (!redraw) return;
  redraw = false;
  drawnSeq = live.seq;
  lastDraw = now;
  switch (screen) {
    case SCREEN_HOME: drawHome(); break;
    case SCREEN_DETAIL: drawDetail(); break;
    case SCREEN_END: drawEnd(); break;
    case SCREEN_NET: drawNet(); break;
  }
}

// ---------------------------------------------------------------- web
String getStatus() {
  String st = "<br>";
  char wifiBlock[512] = "";
  iotkWifiStatus(wifiBlock, sizeof(wifiBlock));
  st += wifiBlock;
  st += "<br><a href='/sensors'>Sensors on the bus (save)</a> &nbsp; <a href='/offsets'>Offset monitor</a> &nbsp; "
        "<a href='/records'>Saved data</a> &nbsp; "
        "<a href='/dallas'>Dallas trim watch</a> &nbsp; <a href='/scani2c'>I2C scan</a><br><br>";

  xSemaphoreTake(statusMutex, portMAX_DELAY);
  st += liveStatus;
  const String scan = DallasScanResult;
  xSemaphoreGive(statusMutex);

  st += "TMP119: ";
  if (!tmpAddr) st += "not found";
  else {
    char head[40];
    snprintf(head, sizeof(head), "0x%02X (ID 0x%04X), ", tmpAddr, tmpId);
    st += head;
    st += tmpFresh() ? String(tmpTemp, 3) + " C" : String("no reading");
  }
  st += "<br>INA219: ";
  if (!inaOk) st += "not found";
  else st += "idle between conversions " + formatCurrent(live.idleMa) + ", VDD " + formatVolts(live.busV);
  st += "<br>";

  st += scan.length() ? "<br>Last Dallas scan:<br>" + scan : String("<br>No Dallas scan yet.<br>");
  char problems[256];
  if (dallasMgrProblems(problems, sizeof(problems))) st += String("<br>") + problems;

  st += "<br>";
  for (byte ad = 1; ad <= 127; ad++) {
    Wire.beginTransmission(ad);
    byte error = Wire.endTransmission();
    if (error == 0) {
      char buf[10];
      sprintf(buf, "0x%02X", ad);
      st += "I2C device at " + String(buf);
      if (ad == OLED_ADDRESS) st += " (OLED)";
      else if (ad == INA219_I2C) st += " (INA219)";
      else if (ad == tmpAddr) st += " (TMP119)";
      st += "<br>";
    } else if (error == 4)
      st += "Unknown error at address " + String(ad) + "<br>";
  }

  st += "<br>";
  return st;
}

static String htmlEscape(const char *s) {
  String out;
  for (; *s; ++s) {
    switch (*s) {
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '&': out += "&amp;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out += *s;
    }
  }
  return out;
}

static bool parseRom(const String &hex, uint8_t *rom) {
  if (hex.length() != 16) return false;
  for (int i = 0; i < 8; ++i) {
    const char byteText[3] = {hex[2 * i], hex[2 * i + 1], 0};
    char *end;
    const long v = strtol(byteText, &end, 16);
    if (*end) return false;
    rom[i] = (uint8_t)v;
  }
  return true;
}

static const char PAGE_HEAD[] =
    "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width'>"
    "<style>body{font-family:sans-serif;margin:12px}td,th{padding:3px 8px;text-align:left;border-bottom:1px solid #ddd}"
    "table{border-collapse:collapse}.m{font-family:monospace}</style>";

static String savedConvText(const SavedRecord &r) {
  if (!(r.flags & REC_FLAG_CURRENTS)) return "";
  ConvResult c = noConv();
  c.kind = (ConvEnd)r.convKind;
  c.ms = r.convMs;
  c.convMa = r.convMa;
  c.idleMa = r.idleMa;
  return convWebText(c, LIVE_IDLE);
}

// How the saved drift was obtained.
static String driftSourceText(const SavedRecord &r) {
  if (r.flags & REC_FLAG_MEDIAN)
    return "median of " + String(r.driftN) + " samples over " + formatDuration(r.driftSeconds);
  return "mean of " + String(r.driftN) + " readings";
}

static String savedText(const SavedRecord &r) {
  String st = (r.name[0] ? "\"" + htmlEscape(r.name) + "\"" : String("(no name)")) + ", " + formatEpoch(r.epoch) + "; drift ";
  if (r.flags & REC_FLAG_DRIFT)
    st += formatDrift(r.drift) + " at " + String(r.refC, 2) + " C (" + driftSourceText(r) + ")";
  else
    st += "N/D (no TMP119)";
  if (r.flags & REC_FLAG_CURRENTS) st += "; " + savedConvText(r);
  return st;
}

// Sensors of the last scan, live/scan measurements, last saved data and the Save form.
void handleSensorsPage(AsyncWebServerRequest *request) {
  DallasEntry *list = (DallasEntry *)malloc(sizeof(DallasEntry) * MAXDALLAS);
  if (!list) {
    request->send(503, "text/plain", "Out of memory");
    return;
  }
  xSemaphoreTake(statusMutex, portMAX_DELAY);
  const byte n = NDallas;
  const byte selected = sel;
  memcpy(list, dallas, n * sizeof(DallasEntry));
  xSemaphoreGive(statusMutex);
  xSemaphoreTake(recMutex, portMAX_DELAY);
  const bool busy = pending.active;
  const String message = saveMessage;
  xSemaphoreGive(recMutex);

  String page = PAGE_HEAD;
  if (busy) page += "<meta http-equiv='refresh' content='3'>";
  page += "<title>Sensors</title></head><body><h3>Sensors on the bus</h3>"
          "<a href='/getstatus'>Status</a> &nbsp; <a href='/offsets'>Offset monitor</a> &nbsp; <a href='/records'>Saved data</a><br><br>";
  if (message.length()) page += "<b>" + htmlEscape(message.c_str()) + (busy ? " - collecting readings..." : "") + "</b><br><br>";
  page += "Drift = Dallas - TMP119, mean of " + String(DRIFT_READINGS) + " readings (" +
          String(DRIFT_READINGS * DALLAS_CYCLE_MS / 1000) + " s). Currents are saved only with a single device on the bus.<br><br>";
  if (!n) page += "No 1-Wire device in the last scan.<br>";
  for (byte i = 0; i < n; ++i) {
    const DallasEntry &e = list[i];
    const String rom = romText(e.rom);
    page += "<b>" + String(i + 1) + ". <span class='m'>" + rom + "</span></b> " + htmlEscape(e.verdict) + " (" + e.rating + ")<br>";
    if (isThermometerFamily(e.rom[0])) {
      const bool fresh = i == selected && liveFresh();
      const float t = fresh ? live.temp : e.temp;
      page += "&nbsp;&nbsp;Now: " + (validTemperature(t) ? String(t, 2) + " C" : String("invalid")) + (fresh ? " (live)" : " (scan)") +
              ", power " + (e.parasite ? "parasite" : "external") + "; scan: " + convWebText(e.conv) + "<br>";
      SavedRecord r;
      const bool has = findRecordCopy(e.rom, r);
      page += "&nbsp;&nbsp;Saved: " + (has ? savedText(r) : String("nothing")) + "<br>";
      page += "<form method='post' action='/sensors/save'>&nbsp;&nbsp;<input type='hidden' name='rom' value='" + rom +
              "'>Name <input name='name' maxlength='" + String(NAME_LEN - 1) + "' size='" + String(NAME_LEN) +
              "' pattern='[ -~]*' title='ASCII only (no accents)' value='" + (has ? htmlEscape(r.name) : String("")) +
              "'> <button" + (busy ? " disabled" : "") + ">Save</button></form>";
    }
    page += "<br>";
  }
  free(list);
  page += "</body></html>";
  request->send(200, "text/html; charset=utf-8", page);
}

// POST rom + name: the loop task selects the sensor, collects the drift readings and saves.
void handleSaveRecord(AsyncWebServerRequest *request) {
  uint8_t rom[8];
  if (!request->hasParam("rom", true) || !parseRom(request->getParam("rom", true)->value(), rom)) {
    request->send(400, "text/plain", "rom required");
    return;
  }
  String name = request->hasParam("name", true) ? request->getParam("name", true)->value() : String("");
  name.trim();
  char clean[NAME_LEN];
  size_t k = 0;
  for (size_t i = 0; i < name.length() && k < NAME_LEN - 1; ++i)
    if (name[i] >= 32 && name[i] < 127) clean[k++] = name[i];  // ASCII (the OLED font)
  clean[k] = '\0';

  xSemaphoreTake(recMutex, portMAX_DELAY);
  if (pending.active) {
    xSemaphoreGive(recMutex);
    request->send(409, "text/plain", "A save is already running");
    return;
  }
  pending.active = true;
  memcpy(pending.rom, rom, 8);
  strlcpy(pending.name, clean, sizeof(pending.name));
  pending.since = millis();
  saveMessage = "Saving " + romText(rom);
  xSemaphoreGive(recMutex);
  request->redirect("/sensors");
}

// All saved records, newest first.
void handleRecordsPage(AsyncWebServerRequest *request) {
  SavedRecord *list = (SavedRecord *)malloc(sizeof(SavedRecord) * MAX_RECORDS);
  if (!list) {
    request->send(503, "text/plain", "Out of memory");
    return;
  }
  int n = 0;
  xSemaphoreTake(recMutex, portMAX_DELAY);
  for (int i = 0; i < MAX_RECORDS; ++i)
    if (recUsed[i]) list[n++] = records[i];
  xSemaphoreGive(recMutex);
  for (int i = 1; i < n; ++i)  // newest first
    for (int j = i; j > 0 && list[j].epoch > list[j - 1].epoch; --j) {
      const SavedRecord tmp = list[j];
      list[j] = list[j - 1];
      list[j - 1] = tmp;
    }
  uint8_t onBus[MAXDALLAS][8];
  xSemaphoreTake(statusMutex, portMAX_DELAY);
  const byte nBus = NDallas;
  for (byte i = 0; i < nBus; ++i) memcpy(onBus[i], dallas[i].rom, 8);
  xSemaphoreGive(statusMutex);

  String page = PAGE_HEAD;
  page += "<title>Saved data</title></head><body><h3>Saved data (" + String(n) + " of " + String(MAX_RECORDS) + ")</h3>"
          "<a href='/getstatus'>Status</a> &nbsp; <a href='/sensors'>Sensors on the bus</a> &nbsp; <a href='/offsets'>Offset monitor</a><br><br>"
          "<table><tr><th>ROM</th><th>Name</th><th>Saved</th><th>Drift (Dallas - TMP)</th><th>Ref.</th><th>From</th>"
          "<th>Conversion</th><th>I conv</th><th>I idle</th><th>On bus</th><th></th></tr>";
  for (int i = 0; i < n; ++i) {
    const SavedRecord &r = list[i];
    bool present = false;
    for (byte b = 0; b < nBus && !present; ++b) present = memcmp(onBus[b], r.rom, 8) == 0;
    const bool hasDrift = r.flags & REC_FLAG_DRIFT, hasConv = r.flags & REC_FLAG_CURRENTS;
    ConvResult c = noConv();
    c.kind = (ConvEnd)r.convKind;
    c.ms = r.convMs;
    page += "<tr><td class='m'>" + romText(r.rom) + "</td><td>" + htmlEscape(r.name) + "</td><td>" + formatEpoch(r.epoch) +
            "</td><td>" + (hasDrift ? formatDrift(r.drift) : String("N/D")) + "</td><td>" +
            (hasDrift ? String(r.refC, 2) + " C" : String("")) + "</td><td>" + (hasDrift ? driftSourceText(r) : String("")) +
            "</td><td>" + (hasConv ? convTimeText(c) : String("")) + "</td><td>" + (hasConv ? formatCurrent(r.convMa) : String("")) +
            "</td><td>" + (hasConv ? formatCurrent(r.idleMa) : String("")) + "</td><td>" + (present ? "yes" : "") +
            "</td><td><form method='post' action='/records/delete' style='margin:0' onsubmit=\"return confirm('Delete " +
            romText(r.rom) + "?')\"><input type='hidden' name='rom' value='" + romText(r.rom) +
            "'><button>Delete</button></form></td></tr>";
  }
  free(list);
  page += "</table></body></html>";
  request->send(200, "text/html; charset=utf-8", page);
}

// POST rom: deletes the ROM's saved data.
void handleDeleteRecord(AsyncWebServerRequest *request) {
  uint8_t rom[8];
  if (!request->hasParam("rom", true) || !parseRom(request->getParam("rom", true)->value(), rom)) {
    request->send(400, "text/plain", "rom required");
    return;
  }
  switch (deleteRecord(rom)) {
    case DEL_OK: request->redirect("/records"); break;
    case DEL_NOT_FOUND: request->redirect("/records"); break;  // already gone (page reloaded)
    case DEL_NVS_ERROR: request->send(500, "text/plain", "Could not delete from the permanent memory"); break;
  }
}

// ---------------------------------------------------------------- offset monitor page
static String offsetText(float d) {
  if (!isfinite(d)) return "N/D";
  char buf[12];
  snprintf(buf, sizeof(buf), "%+.3f", d);
  return String(buf);
}

static String trendText(float slope) {
  if (!isfinite(slope)) return "--";
  char buf[12];
  snprintf(buf, sizeof(buf), "%+.2f", slope);
  return String(buf);
}

static String monRowHtml(const char *label, const String &value) {
  return String("<tr><th>") + label + "</th><td>" + value + "</td></tr>";
}

// Line chart of the Dallas and the TMP119 over the last MON_CHART_MS (samples oldest first, t <= now).
static String monChartSvg(const MonSample *s, uint16_t n, uint32_t now) {
  const float W = 640, H = 240, L = 52, R = 10, T = 22, B = 24;
  const float pw = W - L - R, ph = H - T - B;
  int32_t lo = INT32_MAX, hi = INT32_MIN;  // x MON_BIN
  for (uint16_t k = 0; k < n; ++k) {
    const int32_t d = (int32_t)s[k].diff + s[k].ref, r = s[k].ref;
    lo = min(lo, min(d, r));
    hi = max(hi, max(d, r));
  }
  float yLo = (float)lo / MON_BIN, yHi = (float)hi / MON_BIN;
  const float minSpan = 0.25f;  // a few Dallas steps: keeps one step from filling the chart
  if (yHi - yLo < minSpan) {
    const float mid = (yHi + yLo) / 2;
    yLo = mid - minSpan / 2;
    yHi = mid + minSpan / 2;
  }
  static const float steps[] = {0.05f, 0.1f, 0.2f, 0.25f, 0.5f, 1, 2, 5, 10, 20, 50};
  float step = 50;
  for (float st : steps)
    if ((yHi - yLo) / st <= 6) {
      step = st;
      break;
    }
  yLo = floorf(yLo / step) * step;
  yHi = ceilf(yHi / step) * step;
  const int dec = step >= 1 ? 0 : (lroundf(step * 10) * 10 == lroundf(step * 100) ? 1 : 2);
  char buf[96];
  auto xOf = [&](uint32_t t) { return L + pw * (1.0f - (float)(now - t) / MON_CHART_MS); };
  auto yOf = [&](float v) { return T + ph * (yHi - v) / (yHi - yLo); };

  String svg;
  svg.reserve(1500 + n * 24);
  svg += "<svg viewBox='0 0 640 240' style='width:100%;max-width:640px;font:11px sans-serif'>";
  const float x5 = L + pw * (1.0f - (float)MON_WINDOW_MS / MON_CHART_MS);  // trend window
  snprintf(buf, sizeof(buf), "<rect x='%.1f' y='%.0f' width='%.1f' height='%.0f' fill='#eef3f8'/>", x5, T, W - R - x5, ph);
  svg += buf;
  const int nTicks = lroundf((yHi - yLo) / step);
  for (int i = 0; i <= nTicks; ++i) {
    const float v = yLo + i * step, y = yOf(v);
    snprintf(buf, sizeof(buf), "<line x1='%.0f' x2='%.0f' y1='%.1f' y2='%.1f' stroke='#ddd'/>", L, W - R, y, y);
    svg += buf;
    snprintf(buf, sizeof(buf), "<text x='%.0f' y='%.1f' text-anchor='end'>%.*f</text>", L - 4, y + 4, dec, v);
    svg += buf;
  }
  for (int m = 10; m >= 0; m -= 2) {
    const float x = L + pw * (1.0f - m / 10.0f);
    snprintf(buf, sizeof(buf), "<line x1='%.1f' x2='%.1f' y1='%.0f' y2='%.0f' stroke='#eee'/>", x, x, T, T + ph);
    svg += buf;
    snprintf(buf, sizeof(buf), "<text x='%.1f' y='%.0f' text-anchor='middle'>%s</text>", x, H - 8, m ? (String("-") + m + " min").c_str() : "now");
    svg += buf;
  }
  for (int series = 0; series < 2; ++series) {
    svg += "<path fill='none' stroke-width='1.5' stroke='";
    svg += series ? "#c62828" : "#1565c0";
    svg += "' d='";
    for (uint16_t k = 0; k < n; ++k) {
      const int32_t v = series ? s[k].ref : (int32_t)s[k].diff + s[k].ref;
      const bool gap = k == 0 || s[k].t - s[k - 1].t > 3 * DALLAS_CYCLE_MS;  // missed readings: no line across
      snprintf(buf, sizeof(buf), "%c%.1f %.1f", gap ? 'M' : 'L', xOf(s[k].t), yOf((float)v / MON_BIN));
      svg += buf;
    }
    svg += "'/>";
  }
  snprintf(buf, sizeof(buf), "<rect x='%.0f' y='%.0f' width='%.0f' height='%.0f' fill='none' stroke='#999'/>", L, T, pw, ph);
  svg += buf;
  svg += "<text x='52' y='14'><tspan fill='#1565c0'>&#9644; Dallas</tspan> &#160; <tspan fill='#c62828'>&#9644; TMP119</tspan>"
         " &#160; <tspan fill='#777'>shaded: trend window</tspan></text></svg>";
  return svg;
}

void handleOffsetsPage(AsyncWebServerRequest *request) {
  struct {
    bool hasSensor, stable, everStable, counting, started;
    uint8_t rom[8];
    uint16_t ringCount, pending;
    uint32_t total, n, discarded, windowS, stateS, sinceSelectS, elapsedS, settledS;
    float last, lastTemp, slopeOffset, slopeTmp, minAbs, maxAbs, mean, median;
  } m;
  std::unique_ptr<MonSample[]> chart(new (std::nothrow) MonSample[MON_CHART_RING]);  // heap: the web task stack is small
  uint16_t chartN = 0;
  xSemaphoreTake(monMutex, portMAX_DELAY);
  const uint32_t now = millis(), refNow = monNow();
  if (chart) {
    chartN = mon.chartCount;
    for (uint16_t k = 0; k < chartN; ++k) chart[k] = mon.chart[(mon.chartHead + k) % MON_CHART_RING];
  }
  m.hasSensor = mon.hasSensor;
  m.stable = mon.stable;
  m.everStable = mon.everStable;
  m.counting = mon.counting;
  m.started = mon.started;
  memcpy(m.rom, mon.rom, 8);
  m.ringCount = mon.ringCount;
  m.pending = mon.pending;
  m.total = mon.total;
  m.n = mon.n;
  m.discarded = mon.discarded;
  m.windowS = mon.ringCount ? (now - mon.ring[mon.ringHead].t) / 1000 : 0;
  m.stateS = (now - mon.stateSince) / 1000;
  m.sinceSelectS = (now - mon.firstAt) / 1000;
  m.elapsedS = mon.started ? (refNow - mon.startAt) / 1000 : 0;
  m.settledS = mon.n && (int32_t)(mon.countFrom - mon.startAt) > 0 ? (mon.countFrom - mon.startAt) / 1000 : 0;
  m.last = mon.last;
  m.lastTemp = mon.lastTemp;
  m.slopeOffset = mon.slopeOffset;
  m.slopeTmp = mon.slopeTmp;
  m.minAbs = mon.n ? mon.minAbs : NAN;
  m.maxAbs = mon.n ? mon.maxAbs : NAN;
  m.mean = mon.n ? mon.sum / mon.n : NAN;
  m.median = monMedian();
  const String message = monMessage;
  const bool cmdQueued = monCmd != MON_NONE;
  xSemaphoreGive(monMutex);
  xSemaphoreTake(statusMutex, portMAX_DELAY);
  const byte nBus = NDallas, selected = sel;
  byte nThermo = 0;
  for (byte i = 0; i < nBus; ++i)
    if (isThermometerFamily(dallas[i].rom[0])) nThermo++;
  const bool monitoredIsSelected = m.hasSensor && selected < nBus && memcmp(dallas[selected].rom, m.rom, 8) == 0;
  xSemaphoreGive(statusMutex);

  String page = PAGE_HEAD;
  page += String("<meta http-equiv='refresh' content='") + (cmdQueued ? "1" : "5") +
          "'><title>Offset monitor</title></head><body><h3>Offset monitor (Dallas - TMP119, C)</h3>"
          "<a href='/getstatus'>Status</a> &nbsp; <a href='/sensors'>Sensors on the bus</a> &nbsp; <a href='/records'>Saved data</a><br><br>";
  page += "Selected thermometer, one reading every " + String(DALLAS_CYCLE_MS / 1000) + " s. Stable: offset trend over the last " +
          String(MON_WINDOW_MS / 60000) + " min within +-" + String(MON_MAX_OFFSET_SLOPE, 1) +
          " C/h. Start clears the counted samples; only samples of stable windows count (the current window included).<br>";
  if (nThermo > 1) page += String(nThermo) + " thermometers on the bus: the selected one is monitored (Prox on the screen).<br>";
  page += "<br>";
  if (cmdQueued) page += "Working...<br><br>";
  else if (message.length()) page += htmlEscape(message.c_str()) + "<br><br>";

  if (!m.hasSensor || !monitoredIsSelected) {
    page += "Waiting for a reading of the selected thermometer (TMP119 " +
            String(tmpFresh() ? "ok" : "not found") + ").</body></html>";
    request->send(200, "text/html; charset=utf-8", page);
    return;
  }
  SavedRecord rec;
  const bool has = findRecordCopy(m.rom, rec);
  const String rom = romText(m.rom);
  String state;
  if (m.stable) state = "<b>stable</b> for " + formatDuration(m.stateS);
  else if (m.everStable) state = "<b>unstable</b> for " + formatDuration(m.stateS);
  else if (m.windowS * 1000 < MON_WINDOW_MS * 95 / 100) state = "filling the window " + formatDuration(m.windowS) + " of " + formatDuration(MON_WINDOW_MS / 1000);
  else state = "<b>settling</b> " + formatDuration(m.sinceSelectS);
  String counting = m.counting ? "running, " + formatDuration(m.elapsedS) : m.started ? "stopped at " + formatDuration(m.elapsedS) : String("not started");
  String samples = String(m.n);
  if (m.discarded) samples += " (" + String(m.discarded) + " discarded)";
  if (m.counting && m.pending) samples += ", " + String(m.pending) + " waiting for a stable window";
  String median = offsetText(m.median);
  if (m.n && !isfinite(m.median)) median = "out of range";

  page += "<table>";
  page += monRowHtml("Thermometer", "<span class='m'>" + rom + "</span>" + (has && rec.name[0] ? " &quot;" + htmlEscape(rec.name) + "&quot;" : String("")));
  page += monRowHtml("Dallas", isfinite(m.lastTemp) ? String(m.lastTemp, 4) + " C" : String("N/D"));
  page += monRowHtml("TMP119", tmpFresh() ? String(tmpTemp, 3) + " C" : String("N/D"));
  page += monRowHtml("Offset now", offsetText(m.last));
  page += monRowHtml("State", state);
  page += monRowHtml("Offset trend (C/h)", trendText(m.slopeOffset));
  page += monRowHtml("TMP trend (C/h)", trendText(m.slopeTmp));
  page += monRowHtml("Counting", counting);
  page += monRowHtml("Settled after", m.n ? formatDuration(m.settledS) : String("--"));
  page += monRowHtml("Samples counted", samples);
  page += monRowHtml("Smallest |dev|", isfinite(m.minAbs) ? String(m.minAbs, 3) : String("N/D"));
  page += monRowHtml("Largest |dev|", isfinite(m.maxAbs) ? String(m.maxAbs, 3) : String("N/D"));
  page += monRowHtml("Mean", offsetText(m.mean));
  page += monRowHtml("Median", "<b>" + median + "</b>");
  page += monRowHtml("Saved offset", has && (rec.flags & REC_FLAG_DRIFT) ? offsetText(rec.drift) + " (" + formatEpoch(rec.epoch) + ")" : String("none"));
  page += "</table><br>";
  if (m.counting)
    page += "<form method='post' action='/offsets/stop' style='display:inline'><button>Stop</button></form> "
            "<form method='post' action='/offsets/start' style='display:inline'><button>Restart (clears)</button></form> ";
  else
    page += String("<form method='post' action='/offsets/start' style='display:inline'><button>Start") +
            (m.started ? " (clears)" : "") + "</button></form> ";
  if (isfinite(m.median) && m.n >= MON_MIN_SAMPLES_TO_USE)
    page += "<form method='post' action='/offsets/use' style='display:inline' onsubmit=\"return confirm('Save " + offsetText(m.median) +
            " C as the offset of " + rom + "?')\"><input type='hidden' name='rom' value='" + rom +
            "'><button>Use median as offset</button></form>";
  if (chartN >= 2) {
    page += "<br><br>";
    page += monChartSvg(chart.get(), chartN, now);
  }
  page += "</body></html>";
  request->send(200, "text/html; charset=utf-8", page);
}

static void monCommand(AsyncWebServerRequest *request, MonCmd cmd) {
  uint8_t rom[8] = {};
  if (cmd == MON_USE && (!request->hasParam("rom", true) || !parseRom(request->getParam("rom", true)->value(), rom))) {
    request->send(400, "text/plain", "rom required");
    return;
  }
  xSemaphoreTake(monMutex, portMAX_DELAY);
  monCmd = cmd;
  memcpy(monCmdRom, rom, 8);
  xSemaphoreGive(monMutex);
  request->redirect("/offsets");
}

void handleScanI2c(AsyncWebServerRequest *request) {
  String scanResult = "<html><body>I2C devices:<br><br>";

  for (byte i = 1; i < 127; i++) {
    Wire.beginTransmission(i);
    byte error = Wire.endTransmission();
    if (error == 0) {
      Wire.requestFrom((uint8_t)i, (uint8_t)1); // one byte from the device
      if (Wire.available()) {
        byte valor = Wire.read();
        scanResult += "address 0x";
        scanResult += String(i, HEX);
        scanResult += " - Value: 0x";
        scanResult += String(valor, HEX);
        scanResult += " <form method='post' action='/seti2c'><input type='hidden' name='addr' value='";
        scanResult += String(i, HEX);
        scanResult += "'><input type='text' name='value' placeholder='New value'>&nbsp;<input type='submit' value='Enviar'></form><br>";
      }
    }
  }

  scanResult += "</body></html>";
  request->send(200, "text/html", scanResult);
}

// POST only: a reload or a prefetch of the page does not write to the device.
void handleSetI2c(AsyncWebServerRequest *request) {
  if (!request->hasParam("addr", true) || !request->hasParam("value", true)) {
    request->send(400, "text/plain", "addr and value required");
    return;
  }
  byte novoValor = (byte)strtol(request->getParam("value", true)->value().c_str(), NULL, 16);
  byte dispositivoI2C = (byte)strtol(request->getParam("addr", true)->value().c_str(), NULL, 16);

  Wire.beginTransmission(dispositivoI2C);
  Wire.write(novoValor);
  Wire.endTransmission();

  request->redirect("/scani2c");
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Led_Builtin = 0;
  strlcpy(ESP_AppName, "Gambaino Diagnostic Tool", sizeof(ESP_AppName));
  Serial.begin(115200);
  delay(30);
  Serial.println();
  Serial.println("Starting Gambaino Diagnostic Tool");

  statusMutex = xSemaphoreCreateMutex();
  recMutex = xSemaphoreCreateMutex();
  monMutex = xSemaphoreCreateMutex();
  live.temp = live.idleMa = live.busV = NAN;
  live.res = noConv();
  loadRecords();
  NTPBegin(TIMEZONE);  // before Wi-Fi: no NTP sync with timezone 0

  Wire.begin(PINSDA, PINSCL);

  pinMode(PINBTNL, INPUT_PULLUP);
  pinMode(PINBTNR, INPUT_PULLUP);

  // initialize OLED display with address 0x3C for 128x64
  oled.begin(SH1106_SWITCHCAPVCC, OLED_ADDRESS, false);  // no reset pin
  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setTextColor(WHITE);
  oled.setCursor(0, 10);
  oled.println("TRICORDER");
  oled.display();

  // Wi-Fi from NVS (page /wifi); with no network configured the setup AP "DiagTool-XXXX" opens.
  IotkWifiConfig wifiConfig;  // open AP
  wifiConfig.apName = "DiagTool";
  iotkWifiBegin(wifiConfig);
  setStatusSource(getStatus);
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) { request->redirect("/getstatus"); });
  server.on("/scani2c", HTTP_GET, handleScanI2c);
  server.on("/seti2c", HTTP_POST, handleSetI2c);
  server.on("/sensors/save", HTTP_POST, handleSaveRecord);  // before "/sensors" (prefix match)
  server.on("/sensors", HTTP_GET, handleSensorsPage);
  server.on("/offsets/start", HTTP_POST, [](AsyncWebServerRequest *r) { monCommand(r, MON_START); });
  server.on("/offsets/stop", HTTP_POST, [](AsyncWebServerRequest *r) { monCommand(r, MON_STOP); });
  server.on("/offsets/use", HTTP_POST, [](AsyncWebServerRequest *r) { monCommand(r, MON_USE); });
  server.on("/offsets", HTTP_GET, handleOffsetsPage);  // after the "/offsets/..." routes (prefix match)
  server.on("/records/delete", HTTP_POST, handleDeleteRecord);  // before "/records" (prefix match)
  server.on("/records", HTTP_GET, handleRecordsPage);
  dallasMgrWeb(server);  // /dallas: sensors and trim watch

  // No setResolution(): it would store the configuration in the sensor EEPROM (0x48) when it
  // differs. Without an end signal the wait is the one of a 12-bit conversion, enough for any.
  dt.setWaitForConversion(false);
  dt.begin();

  dallasMgrAddBus(&ds, "Diag");
  dallasMgrBegin();

  i2cSensorsProcess();
  doScanDallas();  // home screen starts with the sensors already on the bus
}

void loop() {
  serviceTasks(!live.meas.active);
  i2cSensorsProcess();
  liveProcess();
  recordsProcess();
  monitorProcess();
  screenProcess();
  delay(live.meas.polling ? 1 : 5);  // end of the conversion within ~1-2 ms
}



// sensor de linha de termometro
// entrar sem wifi e conectar sob demanda, na que tiver na hora.
