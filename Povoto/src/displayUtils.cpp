#include "displayUtils.h"
#include <LittleFS.h>
#include <TFT_eSPI.h>  
#include "User_Setup.h"
#include "PovotoCommon.h"
#include "GambainoCommon.h"
#include "Povoto_UI.h"
#include "PovotoGraphScreen.h"
#include "PovotoData.h"
#include "PressureControl.h"
#include "HoldTest.h"
#include "ZeroDrift.h"
#include "PovotoTasks.h"
#include "TemperatureControl.h"
#include "PovotoAlarms.h"
#include "PovotoWifi.h"
#include "Swiss_911_Extra_Compressed_Regular10pt7b.h"
#include "Swiss_911_Extra_Compressed_Regular12pt7b.h"
#include "Swiss_911_Extra_Compressed_Regular16pt7b.h"
#include "Swiss_911_Extra_Compressed_Regular18pt7b.h"
#include <WiFi.h>
#include <qrcode.h> 
#include "IOTK.h"
#include <string.h>
#if defined(ARDUINO_ARCH_ESP32)
#include "esp32-hal-psram.h"
#include "esp_heap_caps.h"
#endif

#define UI_PERF_LOG 0
#define UI_TOUCH_RAW_LOG 0
#define UI_TOUCH_POINT_LOG 0
#ifndef UI_BMP_USE_PSRAM
#define UI_BMP_USE_PSRAM 0
#endif
#ifndef UI_BMP_PROBE_RUNTIME
#define UI_BMP_PROBE_RUNTIME 0
#endif
#define UI_BMP_PSRAM_DIAG 0
#ifndef UI_BMP_CACHE_PSRAM
#define UI_BMP_CACHE_PSRAM 1
#endif
#ifndef UI_BMP_PSRAM_READ_ROWS
#define UI_BMP_PSRAM_READ_ROWS 16
#endif
#ifndef UI_BMP_PSRAM_PUSH_ROWS
#define UI_BMP_PSRAM_PUSH_ROWS 24
#endif
#ifndef UI_BMP_PSRAM_DIRECT_PUSH
#define UI_BMP_PSRAM_DIRECT_PUSH 1
#endif
#ifndef UI_DISPLAY_VALIDATE_SOFT_WAKE
#define UI_DISPLAY_VALIDATE_SOFT_WAKE 0
#endif
#ifndef UI_DISPLAY_SOFT_WAKE_MAX_SLEEP_MS
#define UI_DISPLAY_SOFT_WAKE_MAX_SLEEP_MS 10000UL
#endif



volatile bool touchFlag = false;
volatile unsigned long touchIrqMillis = 0;
static bool touchControllerReady = false;
static bool screenSaverActive = false;
static unsigned long screenSaverEnteredAt = 0;
unsigned long int lastClick = 0;

// Forward declaration — definição completa mais abaixo (após showConfigQRCode)
static bool kbActive = false;

// Batch info screen state
static bool batchInfoActive = false;
static unsigned long batchInfoOpenTime = 0;

// Task UI state
static bool          taskUIActive         = false;
static byte          taskUIScreen         = 0; // 0=seleção, 1=tarefa ativa
static unsigned long taskUIScreenOpenTime = 0; // quando a tela de seleção foi aberta
static unsigned long lastTaskUITimeUpdate = 0; // throttle de atualização do countdown

void IRAM_ATTR touchIRQ() {
  touchIrqMillis = millis();
  touchFlag = true;   // só sinaliza
}

byte DisplayMode = 0; // 0 = normal, 1 = QR Code
unsigned long displayModeChangeTime = 0;

#if defined(ARDUINO_ARCH_ESP32)
#if UI_BMP_USE_PSRAM && UI_BMP_CACHE_PSRAM
static uint16_t *gBmpCacheBuf = nullptr;
static uint16_t gBmpCacheW = 0;
static uint16_t gBmpCacheH = 0;
static char gBmpCacheFile[64] = {0};
#endif
#endif

uint16_t read16(fs::File &f) {
  uint16_t result;
  ((uint8_t *)&result)[0] = f.read(); // LSB
  ((uint8_t *)&result)[1] = f.read(); // MSB
  return result;
}

uint32_t read32(fs::File &f) {
  uint32_t result;
  ((uint8_t *)&result)[0] = f.read(); // LSB
  ((uint8_t *)&result)[1] = f.read();
  ((uint8_t *)&result)[2] = f.read();
  ((uint8_t *)&result)[3] = f.read(); // MSB
  return result;
}

void drawBmp(const char *filename, int16_t x, int16_t y) {
  const unsigned long perfStart = millis();

  if ((x >= tft.width()) || (y >= tft.height())) return;

  fs::File bmpFS;

  // Open requested file on SD card
  bmpFS = LittleFS.open(filename, "r");
  const unsigned long openDone = millis();

  if (!bmpFS)
  {
    Serial.print("File not found");
    return;
  }

  uint32_t seekOffset;
  uint16_t w, h;

  unsigned long readMsTotal = 0;
  unsigned long convertMsTotal = 0;
  unsigned long pushMsTotal = 0;
  uint16_t chunksRendered = 0;
  uint8_t chunkRowsUsed = 0;
  bool psramAvailable = false;

#if defined(ARDUINO_ARCH_ESP32)
#if UI_BMP_USE_PSRAM && UI_BMP_CACHE_PSRAM
  if (gBmpCacheBuf && strcmp(filename, gBmpCacheFile) == 0) {
    const uint16_t drawW = (uint16_t)min((int32_t)gBmpCacheW, (int32_t)(tft.width() - x));
    const uint16_t drawH = (uint16_t)min((int32_t)gBmpCacheH, (int32_t)(tft.height() - y));
    if (drawW == gBmpCacheW && drawH == gBmpCacheH) {
      const bool oldSwapBytes = tft.getSwapBytes();
      tft.setSwapBytes(true);
#if UI_BMP_PSRAM_DIRECT_PUSH
      if (UI_BMP_PSRAM_DIAG) {
        Serial.printf("[BMP PSRAM] cache hit file=%s size=%ux%u direct-push=1\n", filename, (unsigned)drawW, (unsigned)drawH);
      }
      const unsigned long tPush0 = millis();
      tft.pushImage(x, y, drawW, drawH, gBmpCacheBuf);
      pushMsTotal += millis() - tPush0;
      chunksRendered = 1;
      chunkRowsUsed = (drawH > 255U) ? 255U : (uint8_t)drawH;
      tft.setSwapBytes(oldSwapBytes);
#else
      uint16_t pushRows = UI_BMP_PSRAM_PUSH_ROWS;
      uint16_t *pushBuf = nullptr;
      while (pushRows >= 1) {
        const size_t pushBufBytesTry = (size_t)drawW * pushRows * sizeof(uint16_t);
        pushBuf = (uint16_t *)heap_caps_malloc(pushBufBytesTry, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (pushBuf) {
          break;
        }
        pushRows = (uint16_t)(pushRows / 2);
      }

      if (pushBuf) {
        if (UI_BMP_PSRAM_DIAG) {
          Serial.printf("[BMP PSRAM] cache hit file=%s size=%ux%u pushRows=%u\n", filename, (unsigned)drawW, (unsigned)drawH, (unsigned)pushRows);
        }
        for (uint16_t row = 0; row < drawH; row += pushRows) {
          const uint16_t rowsNow = (uint16_t)min((int32_t)pushRows, (int32_t)(drawH - row));
          const size_t rowsBytes = (size_t)drawW * rowsNow * sizeof(uint16_t);
          memcpy(pushBuf, gBmpCacheBuf + ((size_t)row * drawW), rowsBytes);
          const unsigned long tPush0 = millis();
          tft.pushImage(x, y + row, drawW, rowsNow, pushBuf);
          pushMsTotal += millis() - tPush0;
          chunksRendered++;
          delay(0);
        }
        free(pushBuf);
        chunkRowsUsed = (uint8_t)pushRows;
        tft.setSwapBytes(oldSwapBytes);
        const unsigned long totalMs = millis() - perfStart;
        Serial.print("Loaded in "); Serial.print(totalMs);
        Serial.println(" ms");
        if (UI_PERF_LOG) {
          Serial.printf("[BMP PERF] mode=%s cfg_psram=%u avail_psram=%u open=%lums total=%lums read=%lums conv=%lums push=%lums chunks=%u rows/chunk=%u w=%u h=%u\n",
                        "psram-cache",
                        (unsigned)UI_BMP_USE_PSRAM,
                        1U,
                        0UL,
                        totalMs,
                        readMsTotal,
                        convertMsTotal,
                        pushMsTotal,
                        (unsigned)chunksRendered,
                        (unsigned)chunkRowsUsed,
                        (unsigned)drawW,
                        (unsigned)drawH);
        }
        return;
      }

      if (UI_BMP_PSRAM_DIAG) {
        Serial.println("[BMP PSRAM] cache hit, no internal push buffer; fallback to file path");
      }
      tft.setSwapBytes(oldSwapBytes);
#endif

      const unsigned long totalMs = millis() - perfStart;
      Serial.print("Loaded in "); Serial.print(totalMs);
      Serial.println(" ms");
      if (UI_PERF_LOG) {
        Serial.printf("[BMP PERF] mode=%s cfg_psram=%u avail_psram=%u open=%lums total=%lums read=%lums conv=%lums push=%lums chunks=%u rows/chunk=%u w=%u h=%u\n",
                      "psram-cache",
                      (unsigned)UI_BMP_USE_PSRAM,
                      1U,
                      0UL,
                      totalMs,
                      readMsTotal,
                      convertMsTotal,
                      pushMsTotal,
                      (unsigned)chunksRendered,
                      (unsigned)chunkRowsUsed,
                      (unsigned)drawW,
                      (unsigned)drawH);
      }
      return;
    }
  }
#endif
#endif

  if (read16(bmpFS) == 0x4D42)
  {
    read32(bmpFS);
    read32(bmpFS);
    seekOffset = read32(bmpFS);
    read32(bmpFS);
    w = read32(bmpFS);
    h = read32(bmpFS);

    if ((read16(bmpFS) == 1) && (read16(bmpFS) == 24) && (read32(bmpFS) == 0))
    {
      bool oldSwapBytes = tft.getSwapBytes();
      tft.setSwapBytes(true);
      bmpFS.seek(seekOffset);

      const uint16_t padding = (4 - ((w * 3) & 3)) & 3;
      const size_t rowBytes = (size_t)w * 3U + padding;

      // Garante que nao desenhamos fora da area visivel (ex.: BMP 481x320 em tela 480x320).
      const uint16_t drawW = (uint16_t)min((int32_t)w, (int32_t)(tft.width() - x));
      const uint16_t drawH = (uint16_t)min((int32_t)h, (int32_t)(tft.height() - y));
      if (drawW != w || drawH != h) {
        Serial.printf("BMP clipped: src=%ux%u draw=%ux%u\n", (unsigned)w, (unsigned)h, (unsigned)drawW, (unsigned)drawH);
      }

      bool psramPathUsed = false;

#if defined(ARDUINO_ARCH_ESP32)
#if UI_BMP_USE_PSRAM
      if (UI_BMP_PSRAM_DIAG) {
        Serial.printf("[BMP PSRAM] probe begin cfg=%u draw=%ux%u\n", (unsigned)UI_BMP_USE_PSRAM, (unsigned)drawW, (unsigned)drawH);
      }
#if UI_BMP_PROBE_RUNTIME
      psramAvailable = psramFound();
      if (UI_BMP_PSRAM_DIAG) {
        Serial.printf("[BMP PSRAM] probe end avail=%u\n", (unsigned)psramAvailable);
      }
#else
      // Evita chamada de probe em runtime e tenta usar PSRAM diretamente.
      // Se nao houver SPIRAM disponivel, a alocacao falha e cai no fallback chunk.
      psramAvailable = true;
      if (UI_BMP_PSRAM_DIAG) {
        Serial.println("[BMP PSRAM] probe skipped (UI_BMP_PROBE_RUNTIME=0), assume enabled");
      }
#endif
      // Se houver PSRAM, tenta montar um framebuffer RGB565 completo e fazer um unico pushImage.
      if (psramAvailable) {
        const size_t fbPixels = (size_t)drawW * (size_t)drawH;
        const size_t fbBytes = fbPixels * sizeof(uint16_t);
        if (UI_BMP_PSRAM_DIAG) {
          Serial.printf("[BMP PSRAM] alloc fb=%u bytes\n", (unsigned)fbBytes);
        }
        uint16_t *frameBuf = (uint16_t *)heap_caps_malloc(fbBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        uint16_t readRows = UI_BMP_PSRAM_READ_ROWS;
        uint8_t *rawChunk = nullptr;
        while (readRows >= 1) {
          rawChunk = (uint8_t *)malloc(rowBytes * readRows);
          if (rawChunk) {
            break;
          }
          readRows = (uint16_t)(readRows / 2);
        }
        if (UI_BMP_PSRAM_DIAG) {
          Serial.printf("[BMP PSRAM] alloc done frameBuf=%p rawChunk=%p rowBytes=%u readRows=%u\n", (void*)frameBuf, (void*)rawChunk, (unsigned)rowBytes, (unsigned)readRows);
        }

        if (frameBuf && rawChunk) {
          if (UI_BMP_PSRAM_DIAG) {
            Serial.println("[BMP PSRAM] convert begin");
          }
          bool ok = true;
          for (uint16_t srcBase = 0; srcBase < h; srcBase += readRows) {
            const uint16_t rowsNow = (uint16_t)min((int32_t)readRows, (int32_t)(h - srcBase));
            const size_t bytesToRead = rowBytes * rowsNow;
            const unsigned long tRead0 = millis();
            if (bmpFS.read(rawChunk, bytesToRead) != (int)bytesToRead) {
              ok = false;
              Serial.println("BMP load failed: short read (psram path)");
              break;
            }
            readMsTotal += millis() - tRead0;

            const unsigned long tConv0 = millis();
            for (uint16_t localRow = 0; localRow < rowsNow; localRow++) {
              const uint16_t srcRow = (uint16_t)(srcBase + localRow);
              const uint16_t dstRow = (uint16_t)(h - 1 - srcRow); // BMP positivo: bottom-up
              const uint8_t *bptr = rawChunk + ((size_t)localRow * rowBytes);
              if (dstRow < drawH) {
                uint16_t *tptr = frameBuf + ((size_t)dstRow * drawW);
                for (uint16_t col = 0; col < drawW; col++) {
                  const uint8_t b = *bptr++;
                  const uint8_t g = *bptr++;
                  const uint8_t r = *bptr++;
                  *tptr++ = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
                }
              } else {
                bptr += (size_t)drawW * 3U;
              }

              // Consome bytes restantes da linha de origem quando houver clipping em largura.
              bptr += (size_t)(w - drawW) * 3U;
            }

            if ((srcBase & 0x0F) == 0) {
              delay(0);
            }
            convertMsTotal += millis() - tConv0;
          }

          if (ok) {
            if (UI_BMP_PSRAM_DIAG) {
              Serial.println("[BMP PSRAM] convert end, push begin");
            }
#if UI_BMP_PSRAM_DIRECT_PUSH
            const unsigned long tPush0 = millis();
            tft.pushImage(x, y, drawW, drawH, frameBuf);
            pushMsTotal += millis() - tPush0;
            chunksRendered = 1;
            chunkRowsUsed = (drawH > 255U) ? 255U : (uint8_t)drawH;
            psramPathUsed = true;
            if (UI_BMP_PSRAM_DIAG) {
              Serial.println("[BMP PSRAM] direct push end");
            }

#if defined(ARDUINO_ARCH_ESP32)
#if UI_BMP_USE_PSRAM && UI_BMP_CACHE_PSRAM
            // Mantem framebuffer em PSRAM para reutilizar nas proximas chamadas.
            if (gBmpCacheBuf && gBmpCacheBuf != frameBuf) {
              free(gBmpCacheBuf);
            }
            gBmpCacheBuf = frameBuf;
            gBmpCacheW = drawW;
            gBmpCacheH = drawH;
            strncpy(gBmpCacheFile, filename, sizeof(gBmpCacheFile) - 1);
            gBmpCacheFile[sizeof(gBmpCacheFile) - 1] = '\0';
            frameBuf = nullptr;
            if (UI_BMP_PSRAM_DIAG) {
              Serial.printf("[BMP PSRAM] cache store file=%s size=%ux%u\n", gBmpCacheFile, (unsigned)gBmpCacheW, (unsigned)gBmpCacheH);
            }
#endif
#endif
#else
            // Em alguns ESP32-S3, pushImage direto de PSRAM pode instabilizar (DMA/WDT).
            // Faz copia por faixas para buffer interno antes do push.
            uint16_t pushRows = UI_BMP_PSRAM_PUSH_ROWS;
            uint16_t *pushBuf = nullptr;
            while (pushRows >= 1) {
              const size_t pushBufBytesTry = (size_t)drawW * pushRows * sizeof(uint16_t);
              pushBuf = (uint16_t *)heap_caps_malloc(pushBufBytesTry, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
              if (pushBuf) {
                break;
              }
              pushRows = (uint16_t)(pushRows / 2);
            }
            if (UI_BMP_PSRAM_DIAG) {
              const size_t pushBufBytes = pushRows ? ((size_t)drawW * pushRows * sizeof(uint16_t)) : 0;
              Serial.printf("[BMP PSRAM] pushbuf alloc=%p bytes=%u rows=%u\n", (void*)pushBuf, (unsigned)pushBufBytes, (unsigned)pushRows);
            }

            if (!pushBuf) {
              Serial.println("BMP psram path fallback: no internal push buffer");
            } else {
              for (uint16_t row = 0; row < drawH; row += pushRows) {
                const uint16_t rowsNow = (uint16_t)min((int32_t)pushRows, (int32_t)(drawH - row));
                const size_t rowsBytes = (size_t)drawW * rowsNow * sizeof(uint16_t);
                memcpy(pushBuf, frameBuf + ((size_t)row * drawW), rowsBytes);
                const unsigned long tPush0 = millis();
                tft.pushImage(x, y + row, drawW, rowsNow, pushBuf);
                pushMsTotal += millis() - tPush0;
                chunksRendered++;
                delay(0);
              }
              if (UI_BMP_PSRAM_DIAG) {
                Serial.println("[BMP PSRAM] push end");
              }
              chunkRowsUsed = pushRows;
              psramPathUsed = true;

#if defined(ARDUINO_ARCH_ESP32)
#if UI_BMP_USE_PSRAM && UI_BMP_CACHE_PSRAM
              // Mantem framebuffer em PSRAM para reutilizar nas proximas chamadas.
              if (gBmpCacheBuf && gBmpCacheBuf != frameBuf) {
                free(gBmpCacheBuf);
              }
              gBmpCacheBuf = frameBuf;
              gBmpCacheW = drawW;
              gBmpCacheH = drawH;
              strncpy(gBmpCacheFile, filename, sizeof(gBmpCacheFile) - 1);
              gBmpCacheFile[sizeof(gBmpCacheFile) - 1] = '\0';
              frameBuf = nullptr;
              if (UI_BMP_PSRAM_DIAG) {
                Serial.printf("[BMP PSRAM] cache store file=%s size=%ux%u\n", gBmpCacheFile, (unsigned)gBmpCacheW, (unsigned)gBmpCacheH);
              }
#endif
#endif

              free(pushBuf);
            }
#endif
          }
        }

        if (rawChunk) free(rawChunk);
        if (frameBuf) free(frameBuf);

        if (!psramPathUsed) {
          // Reposiciona para tentar caminho de chunks em seguida.
          bmpFS.seek(seekOffset);
          readMsTotal = 0;
          convertMsTotal = 0;
          pushMsTotal = 0;
        }
      }
      else if (UI_BMP_PSRAM_DIAG) {
        Serial.println("[BMP PSRAM] unavailable, fallback chunk");
      }
#endif
#endif

      if (!psramPathUsed) {

      // Processa em blocos para reduzir chamadas de FS e TFT sem tentar carregar a imagem inteira.
      uint8_t chunkRows = 8;
      uint8_t *rawChunk = nullptr;
      uint16_t *rgbChunk = nullptr;
      while (chunkRows >= 1) {
        const size_t rawChunkBytes = rowBytes * chunkRows;
        const size_t rgbChunkBytes = (size_t)w * chunkRows * sizeof(uint16_t);
        rawChunk = (uint8_t *)malloc(rawChunkBytes);
        rgbChunk = (uint16_t *)malloc(rgbChunkBytes);
        if (rawChunk && rgbChunk) {
          break;
        }
        if (rawChunk) {
          free(rawChunk);
          rawChunk = nullptr;
        }
        if (rgbChunk) {
          free(rgbChunk);
          rgbChunk = nullptr;
        }
        chunkRows--;
      }

      if (!rawChunk || !rgbChunk) {
        if (rawChunk) free(rawChunk);
        if (rgbChunk) free(rgbChunk);
        tft.setSwapBytes(oldSwapBytes);
        Serial.println("BMP load failed: no heap for chunk buffers");
        bmpFS.close();
        return;
      }
      chunkRowsUsed = chunkRows;

      uint16_t rowsRemaining = drawH;
      int16_t drawBottomY = y + drawH - 1;
      while (rowsRemaining > 0) {
        const uint8_t rowsThisChunk = (rowsRemaining > chunkRows) ? chunkRows : (uint8_t)rowsRemaining;
        const size_t bytesToRead = rowBytes * rowsThisChunk;
        const unsigned long tRead0 = millis();
        if (bmpFS.read(rawChunk, bytesToRead) != (int)bytesToRead) {
          Serial.println("BMP load failed: short read");
          break;
        }
        readMsTotal += millis() - tRead0;

        // BMP positivo vem bottom-up; reordena para top-down antes do pushImage em bloco.
        const unsigned long tConv0 = millis();
        for (uint8_t srcRow = 0; srcRow < rowsThisChunk; srcRow++) {
          const uint8_t dstRow = rowsThisChunk - 1 - srcRow;
          const uint8_t *bptr = rawChunk + ((size_t)srcRow * rowBytes);
          uint16_t *tptr = rgbChunk + ((size_t)dstRow * drawW);
          for (uint16_t col = 0; col < drawW; col++) {
            const uint8_t b = *bptr++;
            const uint8_t g = *bptr++;
            const uint8_t r = *bptr++;
            *tptr++ = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
          }
        }
        convertMsTotal += millis() - tConv0;

        const int16_t drawTopY = drawBottomY - rowsThisChunk + 1;
        const unsigned long tPush0 = millis();
        tft.pushImage(x, drawTopY, drawW, rowsThisChunk, rgbChunk);
        pushMsTotal += millis() - tPush0;
        chunksRendered++;
        drawBottomY -= rowsThisChunk;
        rowsRemaining -= rowsThisChunk;
        delay(0);
      }

      free(rawChunk);
      free(rgbChunk);
      }
      tft.setSwapBytes(oldSwapBytes);
      const unsigned long totalMs = millis() - perfStart;
      Serial.print("Loaded in "); Serial.print(totalMs);
      Serial.println(" ms");
      if (UI_PERF_LOG) {
        Serial.printf("[BMP PERF] mode=%s cfg_psram=%u avail_psram=%u open=%lums total=%lums read=%lums conv=%lums push=%lums chunks=%u rows/chunk=%u w=%u h=%u\n",
                      psramPathUsed ? "psram-full" : "chunk",
                      (unsigned)UI_BMP_USE_PSRAM,
                      (unsigned)psramAvailable,
                      (unsigned long)(openDone - perfStart),
                      totalMs,
                      readMsTotal,
                      convertMsTotal,
                      pushMsTotal,
                      (unsigned)chunksRendered,
                      (unsigned)chunkRowsUsed,
                      (unsigned)drawW,
                      (unsigned)drawH);
      }
    }
    else Serial.println("BMP format not recognized.");
  }
  bmpFS.close();
}

bool restoreMainBackgroundRect(int16_t x, int16_t y, int16_t w, int16_t h) {
#if defined(ARDUINO_ARCH_ESP32) && UI_BMP_USE_PSRAM && UI_BMP_CACHE_PSRAM
  if (!gBmpCacheBuf || x < 0 || y < 0 || w <= 0 || h <= 0 ||
      x + w > gBmpCacheW || y + h > gBmpCacheH) {
    return false;
  }

  const bool oldSwapBytes = tft.getSwapBytes();
  tft.setSwapBytes(true);
  for (int16_t row = 0; row < h; ++row) {
    const uint16_t *pixels = gBmpCacheBuf + (size_t)(y + row) * gBmpCacheW + x;
    tft.pushImage(x, y + row, w, 1, (uint16_t *)pixels);
  }
  tft.setSwapBytes(oldSwapBytes);
  return true;
#else
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  return false;
#endif
}


uint8_t rd(uint8_t reg){
  Wire.beginTransmission(FT_ADDR);
  Wire.write(reg);
  Wire.endTransmission(false);
  Wire.requestFrom(FT_ADDR, 1);
  return Wire.available()? Wire.read(): 0xFF;
}

// Keep all backlight paths on PWM, including sleep and display recovery.
static bool backlightOn = true;
static int appliedBacklightDuty = -1;
static void setDisplayBacklight(bool on) {
  backlightOn = on;
  const int level = constrain(UserConfigurationData.displayBrightness, 1, 10);
  const int duty = on ? (level * 255 + 5) / 10 : 0;
  analogWrite(TFT_BL, duty);
  appliedBacklightDuty = duty;
}

static void runDisplayHardwareReset(unsigned long resetLowMs=10,
                                    unsigned long settleMs=120,
                                    bool leaveScreenSaver=true,
                                    bool redrawMain=true) {
  setDisplayBacklight(false);
  digitalWrite(TFT_RST, LOW);
  delay(resetLowMs);
  digitalWrite(TFT_RST, HIGH);
  delay(settleMs);
  tft.init();
  setDisplayBacklight(true);

  if (leaveScreenSaver) {
    screenSaverActive = false;
  }
  if (redrawMain) {
    mainScreen();
  }
  lastClick = millis();
}

void resetDisplayHardware() {
  runDisplayHardwareReset();
}

uint8_t tftRotation() { return debugging ? 1 : 3; }

void initTFT() {
  pinMode(TFT_BL, OUTPUT);
  setDisplayBacklight(true); // Acende a luz de fundo

  // IRQ do touch FT é open-drain em muitos módulos; pull-up evita flutuação.
  pinMode(TOUCH_IRQ, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(TOUCH_IRQ), touchIRQ, FALLING);

  Serial.println("Iniciando TFT ST7796 SPI...");
  tft.init();
  tft.setRotation(tftRotation());
  setDisplayBacklight(true);
  drawBmp("/SplashScreen.bmp", 0, 0);
  delay(3000);
  pinMode(PINBUZZER, OUTPUT);
  digitalWrite(PINBUZZER, HIGH);
  delay(60);
  digitalWrite(PINBUZZER, LOW);
  mainScreen();
  lastClick = millis();
}

void setTouchControllerReady(bool ready) {
  touchControllerReady = ready;
  if (!ready) {
    touchFlag = false;
  }
}

void TFTWaintingWifiConnection() {
  static byte last_color = 0; 
  byte c =  (millis() / 500) % 3;
  if (c != last_color) {
    last_color = c;
    switch (c) {
      case 0:
        tft.fillScreen(TFT_RED);
        break;
      case 1:
        tft.fillScreen(TFT_GREEN);
        break;
      case 2:
        tft.fillScreen(TFT_BLUE);
        break;
    }
  }
}

bool ftRead(uint8_t reg, uint8_t* buf, size_t len) {
  Wire.beginTransmission(FT_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)FT_ADDR, (uint8_t)len) != (uint8_t)len) return false;
  for (size_t i=0;i<len;i++) buf[i] = Wire.read();
  return true;
}

// Tenta acordar o painel sem reinit completo (mais rapido).
static bool tryWakeDisplaySoft() {
  setDisplayBacklight(false);
  tft.writecommand(0x11); // Sleep OUT
  delay(120);             // Datasheet: aguarda saida de sleep
  tft.writecommand(0x29); // Display ON
  delay(20);

#if UI_DISPLAY_VALIDATE_SOFT_WAKE && defined(TFT_MISO) && (TFT_MISO >= 0)
  // Alguns paineis/modulos nao respondem bem a leitura de registrador.
  // Mantemos essa validacao opt-in para evitar falso negativo permanente.
  const uint8_t pwrMode = tft.readcommand8(0x0A);
  const bool looksAlive = (pwrMode != 0x00) && (pwrMode != 0xFF);
  if (!looksAlive) {
    Serial.printf(">>> SCREEN SAVER OFF: soft wake falhou (RDMODE=0x%02X) <<<\n", pwrMode);
    return false;
  }
#endif

  setDisplayBacklight(true);
  return true;
}

static void wakeDisplayHardReset() {
  runDisplayHardwareReset();
}


void screenSaver(bool enable) {
  if (enable) {
    dismissGraphScreenForScreenSaver();
    Serial.println(">>> SCREEN SAVER ON <<<");
    screenSaverEnteredAt = millis();
    // Se o teclado estiver aberto, fecha como CANCEL
    if (kbActive) {
      kbActive = false;
      Serial.println(">>> KB: fechado por screensaver (CANCEL) <<<");
    }
    DisplayMode = 0; // a QR screen closes: the wake draws the main screen
    tft.fillScreen(TFT_BLACK);
    setDisplayBacklight(false);      // Desliga backlight (maior economia!)
    tft.writecommand(0x10);         // Sleep IN (reduz consumo do controlador)
  }
  else {
    Serial.println(">>> SCREEN SAVER OFF <<<");
    const unsigned long sleepElapsed = millis() - screenSaverEnteredAt;
    const bool preferSoftWake = (screenSaverEnteredAt != 0) && (sleepElapsed <= UI_DISPLAY_SOFT_WAKE_MAX_SLEEP_MS);

    if (preferSoftWake) {
      if (UI_PERF_LOG) {
        Serial.printf(">>> SCREEN SAVER OFF: soft wake after %lums <<<\n", sleepElapsed);
      }
      if (!tryWakeDisplaySoft()) {
        wakeDisplayHardReset();
      }
    } else {
      if (UI_PERF_LOG) {
        Serial.printf(">>> SCREEN SAVER OFF: hard reset after %lums <<<\n", sleepElapsed);
      }
      wakeDisplayHardReset();
    }
    screenSaverEnteredAt = 0;
    mainScreen();
  }
}

bool isScreenSaverActive() {
  return screenSaverActive;
}

void forceScreenSaver(bool enable) {
  if (enable != screenSaverActive) {
    screenSaverActive = enable;
    screenSaver(enable);
    if (!enable)
      lastClick = millis(); // reseta timer de screensaver para evitar que ele volte a ligar logo após um toque
  }
}

// URL of a page of this Povoto ("/menu", "/batch"...). False without WiFi.
static bool povotoPageUrl(char* url, size_t size, const char* path) {
  if (WiFi.status() != WL_CONNECTED) return false;
  IPAddress ip = WiFi.localIP();
  snprintf(url, size, "http://%d.%d.%d.%d%s", ip[0], ip[1], ip[2], ip[3], path);
  return true;
}

// QR (version 3) with its white quiet zone; (qrX, qrY) is the top left of the modules. Returns the module side in px.
static int drawUrlQRCode(const char* url, int qrX, int qrY, int scale) {
  QRCode qrcode;
  uint8_t qrcodeData[qrcode_getBufferSize(3)];
  qrcode_initText(&qrcode, qrcodeData, 3, ECC_LOW, url);
  int qrSize = qrcode.size * scale;
  int border = scale * 2;
  tft.fillRect(qrX - border, qrY - border, qrSize + 2*border, qrSize + 2*border, TFT_WHITE);
  for (uint8_t y = 0; y < qrcode.size; y++) {
    for (uint8_t x = 0; x < qrcode.size; x++) {
      uint16_t color = qrcode_getModule(&qrcode, x, y) ? TFT_BLACK : TFT_WHITE;
      tft.fillRect(qrX + x * scale, qrY + y * scale, scale, scale, color);
    }
  }
  return qrSize;
}

// Full-screen QR to a page. Any touch after 2 s, or the screensaver, goes back to the main screen.
static bool showPageQRCode(const char* title, const char* path) {
  char url[100];
  if (!povotoPageUrl(url, sizeof(url), path)) return false;

  Serial.printf(">>> MOSTRANDO QR CODE: %s <<<\n", url);

  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  // tft.width() follows the rotation (landscape 480); TFT_WIDTH is the portrait 320.
  tft.drawString(title, tft.width()/2, 20, 4);

  const int scale = 6; // Cada módulo do QR será 6x6 pixels
  const int qrY = 60;
  // Version 3 is 29 modules wide.
  const int qrSize = drawUrlQRCode(url, (tft.width() - 29 * scale) / 2, qrY, scale);

  tft.setTextDatum(MC_DATUM);
  tft.drawString(url, tft.width()/2, qrY + qrSize + scale * 2 + 20, 2);

  DisplayMode = 1;
  displayModeChangeTime = millis();
  return true;
}

void showConfigQRCode() {
  if (!showPageQRCode("CONFIG QR CODE", "/menu")) return;
  tft.setTextDatum(MC_DATUM);
  tft.drawString("Toque para voltar", tft.width()/2, tft.height() - 20, 2);
}

// ─────────────────────────────────────────────────────────────
// TECLADO NUMÉRICO GENÉRICO
// ─────────────────────────────────────────────────────────────
// Layout (landscape 480×320):
//   Input bar : y =   0 ..  49  (50 px)
//   Row 0 (7,8,9): y =  50 .. 104  (55 px)
//   Row 1 (4,5,6): y = 105 .. 159  (55 px)
//   Row 2 (1,2,3): y = 160 .. 214  (55 px)
//   Row 3 (.,0,DEL):y = 215 .. 269 (55 px)
//   OK / CANCEL  : y = 270 .. 319  (50 px)
//   Colunas: 3 × 160 px = 480 px

#define KB_INPUT_H   50
#define KB_ROW_H     55
#define KB_ROWS       4
#define KB_COL_W    160
#define KB_ROW0_Y    KB_INPUT_H                        // 50
#define KB_BOTTOM_Y  (KB_ROW0_Y + KB_ROWS * KB_ROW_H) // 270
#define KB_BOTTOM_H  (320 - KB_BOTTOM_Y)               // 50
#define KB_DEBOUNCE_MS  350

// kbActive declarado no topo do arquivo (linha 17)
static char  kbBuffer[12];
static int   kbLen          = 0;
static bool  kbHasDot       = false;
static int   kbDecimals     = 1;      // casas decimais permitidas
static float kbMinVal       = 0.0f;
static float kbMaxVal       = 99.9f;
static int   kbMaxIntDigits = 2;      // dígitos inteiros máximos (derivado do maxVal)
static char  kbTitle[32]    = "Value:";
static void (*kbCallback)(float) = nullptr;
static unsigned long kbLastTouchMs = 0;
static bool  kbAllowEmpty   = false;    // permite buffer vazio como resposta válida
static float kbEmptyValue   = 0.0f;     // valor retornado quando buffer vazio
static bool  kbPinTheme     = false;    // usa cores rosa no teclado de PIN

static const char* kbLabels[KB_ROWS][3] = {
  {"7", "8", "9"},
  {"4", "5", "6"},
  {"1", "2", "3"},
  {".",  "0", "DEL"}
};

// Retorna true se o conteúdo atual do buffer é um valor dentro do range
static bool kbValueIsValid() {
  if (kbLen == 0) return kbAllowEmpty;
  float val = atof(kbBuffer);
  return val >= kbMinVal && val <= kbMaxVal;
}

static void updateKbDisplay() {
  uint16_t bg = kbPinTheme ? tft.color565(80, 20, 50) : tft.color565(20, 20, 80);
  tft.fillRect(0, 0, 480, KB_INPUT_H, bg);
  tft.drawRect(0, 0, 480, KB_INPUT_H, TFT_CYAN);
  tft.setTextColor(TFT_WHITE, bg);
  tft.setFreeFont(NULL);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(kbTitle, 8, KB_INPUT_H / 2, 4);
  char show[16];
  snprintf(show, sizeof(show), "%s|", kbBuffer);
  tft.setTextDatum(MR_DATUM);
  tft.drawString(show, 472, KB_INPUT_H / 2, 4);
  tft.setTextDatum(TL_DATUM);

  // Redesenha botão OK: verde = válido, cinza = fora do range
  bool valid = kbValueIsValid();
  uint16_t okBg  = valid ? tft.color565(0, 100, 0)  : tft.color565(50, 50, 50);
  uint16_t okBdr = valid ? tft.color565(0, 220, 0)  : tft.color565(100, 100, 100);
  tft.fillRect(241, KB_BOTTOM_Y + 1, 238, KB_BOTTOM_H - 2, okBg);
  tft.drawRect(240, KB_BOTTOM_Y, 240, KB_BOTTOM_H, okBdr);
  tft.setTextColor(valid ? TFT_WHITE : tft.color565(120, 120, 120), okBg);
  tft.setTextDatum(MC_DATUM);
  tft.drawString("OK", 360, KB_BOTTOM_Y + KB_BOTTOM_H / 2, 4);
  tft.setTextDatum(TL_DATUM);
}

static void drawKeyboard() {
  uint16_t screenBg = kbPinTheme ? tft.color565(50, 15, 30)    : tft.color565(20, 20, 50);
  uint16_t btnBg    = kbPinTheme ? tft.color565(100, 40, 70)   : tft.color565(50, 50, 100);
  uint16_t btnBdr   = kbPinTheme ? tft.color565(200, 100, 150) : tft.color565(120, 120, 200);
  uint16_t delBg    = kbPinTheme ? tft.color565(120, 20, 40)   : tft.color565(80, 40, 40);
  tft.fillScreen(screenBg);
  updateKbDisplay(); // desenha barra de input e botão OK com estado correto

  for (int r = 0; r < KB_ROWS; r++) {
    for (int c = 0; c < 3; c++) {
      int bx = c * KB_COL_W;
      int by = KB_ROW0_Y + r * KB_ROW_H;
      const char* lbl = kbLabels[r][c];
      bool isDel  = (strcmp(lbl, "DEL") == 0);
      bool isDot  = (strcmp(lbl, ".")   == 0);
      bool dotOff = isDot && (kbDecimals == 0);  // ponto desabilitado em modo inteiro
      uint16_t bg = isDel ? delBg : (dotOff ? screenBg : btnBg);
      tft.fillRect(bx + 1, by + 1, KB_COL_W - 2, KB_ROW_H - 2, bg);
      if (!dotOff)
        tft.drawRect(bx, by, KB_COL_W, KB_ROW_H, btnBdr);
      tft.setTextDatum(MC_DATUM);
      tft.setFreeFont(NULL);
      if (isDel) {
        // Desenha seta para esquerda ← em vez de texto DEL
        int cx = bx + KB_COL_W / 2;
        int cy = by + KB_ROW_H / 2;
        tft.fillRect(cx - 6, cy - 5, 24, 10, TFT_WHITE);                         // cabo
        tft.fillTriangle(cx - 22, cy, cx - 4, cy - 14, cx - 4, cy + 14, TFT_WHITE); // ponta
      } else if (isDot && !dotOff) {
        // Círculo branco sólido como ponto decimal
        tft.fillCircle(bx + KB_COL_W / 2, by + KB_ROW_H / 2, 3, TFT_WHITE);
      } else if (!dotOff) {
        tft.setTextColor(TFT_WHITE, bg);
        tft.drawString(lbl, bx + KB_COL_W / 2, by + KB_ROW_H / 2, 4);
      }
    }
  }

  // CANCEL (left 240px)
  tft.fillRect(1, KB_BOTTOM_Y + 1, 238, KB_BOTTOM_H - 2, tft.color565(100, 0, 0));
  tft.drawRect(0, KB_BOTTOM_Y, 240, KB_BOTTOM_H, tft.color565(220, 0, 0));
  tft.setTextColor(TFT_WHITE, tft.color565(100, 0, 0));
  tft.setTextDatum(MC_DATUM);
  tft.drawString("CANCEL", 120, KB_BOTTOM_Y + KB_BOTTOM_H / 2, 4);

  // OK já desenhado por updateKbDisplay()
  tft.setTextDatum(TL_DATUM);
}

bool isTempKeyboardActive() { return kbActive; }

// ─────────────────────────────────────────────────────────────
// CONTROLE DE DESBLOQUEIO POR PIN
// ─────────────────────────────────────────────────────────────
#define PIN_UNLOCK_DURATION_MS  (30UL * 60UL * 1000UL)  // 30 minutos

static unsigned long pinUnlockedAt  = 0;   // 0 = nunca desbloqueado
static bool          pinUnlocked    = false;

// Ponteiro para o teclado que será aberto após o PIN correto
static void (*pendingKeyboardOpen)() = nullptr;

static bool isPinUnlocked() {
  if (!pinUnlocked) return false;
  if (MILLISDIFF(pinUnlockedAt, PIN_UNLOCK_DURATION_MS)) {
    pinUnlocked = false;
    Serial.println(">>> PIN: desbloqueio expirado <<<");
    return false;
  }
  return true;
}

static void openPinKeyboard(void (*afterUnlock)());

// Tenta abrir um teclado: pede PIN primeiro se necessário
static void requestKeyboard(void (*opener)()) {
  if (isPinUnlocked()) {
    opener();
  } else {
    pendingKeyboardOpen = opener;
    openPinKeyboard(opener);
  }
}

// Abre o teclado numérico genérico.
// title    : texto exibido na barra de entrada (max 31 chars)
// initVal  : valor inicial pré-preenchido (usa NOTaTEMP para vazio)
// minVal   : valor mínimo aceito pelo OK
// maxVal   : valor máximo aceito pelo OK
// decimals : número máximo de casas decimais (0 = inteiro)
// callback : chamado com o valor aprovado (não chamado no CANCEL)
void openNumKeyboard(const char* title, float initVal, float minVal, float maxVal,
                     int decimals, bool allowEmpty, float emptyValue, bool pinTheme, void (*callback)(float)) {
  kbDecimals   = decimals;
  kbMinVal     = minVal;
  kbMaxVal     = maxVal;
  kbCallback   = callback;
  kbAllowEmpty = allowEmpty;
  kbEmptyValue = emptyValue;
  kbPinTheme   = pinTheme;
  kbLen        = 0;
  kbHasDot     = false;
  kbBuffer[0]  = '\0';
  strncpy(kbTitle, title, sizeof(kbTitle) - 1);
  kbTitle[sizeof(kbTitle) - 1] = '\0';

  // Calcula quantos dígitos inteiros tem o limite superior (para limitar entrada)
  {
    int n = (int)fabsf(maxVal);
    kbMaxIntDigits = 1;
    while (n >= 10) { n /= 10; kbMaxIntDigits++; }
  }

  // Se initVal coincide com emptyValue, começa com buffer vazio
  if (initVal != emptyValue) {
    char fmt[8];
    snprintf(fmt, sizeof(fmt), "%%.%df", decimals);
    snprintf(kbBuffer, sizeof(kbBuffer), fmt, initVal);
    kbLen    = strlen(kbBuffer);
    kbHasDot = (decimals > 0);
  }
  kbActive  = true;
  drawKeyboard(); // pode levar centenas de ms; o debounce é iniciado APÓS desenhar
  touchFlag     = false;                  // descarta o toque que abriu o teclado
  kbLastTouchMs = millis();              // debounce começa depois da tela estar pronta
}

// Wrapper de conveniência para temperatura target
static void doOpenTempKeyboard() {
  openNumKeyboard("Temp Target:", SetPointData.setPointTemp,
                  0.0f, 24.0f, 1, true, NOTaTEMP, false,
                  [](float val) {
                    SetPointData.setPointTemp = val;
                    writeSetPointDataToNIV();
                    Serial.printf(">>> KB OK: setPointTemp = %.2f <<<\n", val);
                  });
}

// Wrapper de conveniência para slow temperature target
static void doOpenSlowTempKeyboard() {
  openNumKeyboard("Slow Target:", SetPointData.setPointSlowTemp,
                  0.0f, 24.0f, 1, true, NOTaTEMP, false,
                  [](float val) {
                    SetPointData.setPointSlowTemp = val;
                    writeSetPointDataToNIV();
                    Serial.printf(">>> KB OK: setPointSlowTemp = %.2f <<<\n", val);
                  });
}

// Wrapper de conveniência para pressao target
static void doOpenPressureKeyboard() {
  openNumKeyboard("Pressure Target:", SetPointData.setPointPressure,
                  0.0f, 2.0f, 2, false, 0.0f, false,
                  [](float val) {
                    SetPointData.setPointPressure = val;
                    writeSetPointDataToNIV();
                    Serial.printf(">>> KB OK: setPointPressure = %.2f <<<\n", val);
                  });
}

void openTempKeyboard()     { requestKeyboard(doOpenTempKeyboard);     }
void openSlowTempKeyboard() { requestKeyboard(doOpenSlowTempKeyboard); }
void openPressureKeyboard() { requestKeyboard(doOpenPressureKeyboard); }

// Abre o teclado de PIN. após PIN correto, chama afterUnlock().
static void openPinKeyboard(void (*afterUnlock)()) {
  // Usa openNumKeyboard com callback especial
  // O PIN é inteiro, 4 dígitos, range 0-9999
  openNumKeyboard("PIN:", NOTaTEMP, 0.0f, 9999.0f, 0, false, NOTaTEMP, true,
                  [](float val) {
                    int entered = (int)val;
                    if (entered == UserConfigurationData.keypadPin) {
                      pinUnlocked   = true;
                      pinUnlockedAt = millis();
                      Serial.println(">>> PIN: desbloqueado <<<");
                      // Abre o teclado pendente
                      if (pendingKeyboardOpen) {
                        void (*toOpen)() = pendingKeyboardOpen;
                        pendingKeyboardOpen = nullptr;
                        toOpen();
                      }
                    } else {
                      Serial.println(">>> PIN: incorreto <<<");
                      // Mostra mensagem de erro brevemente
                      tft.fillScreen(tft.color565(60, 0, 0));
                      tft.setTextColor(TFT_WHITE, tft.color565(60, 0, 0));
                      tft.setTextDatum(MC_DATUM);
                      tft.setFreeFont(NULL);
                      tft.drawString("PIN incorreto!", 240, 160, 4);
                      delay(1500);
                      mainScreen();
                    }
                  });
}

// Processa um toque no modo teclado. Retorna true quando o teclado fecha (OK ou CANCEL).
static bool handleKeyboardTouch(uint16_t kx, uint16_t ky) {
  // Debounce: ignora toques muito rápidos
  if (!MILLISDIFF(kbLastTouchMs,KB_DEBOUNCE_MS)) return false;
  kbLastTouchMs = millis();

  // --- Linha OK / CANCEL ---
  if (ky >= (uint16_t)KB_BOTTOM_Y) {
    kbActive = false;
    if (kx >= 240) {
      // OK — só executa se valor for válido
      if (kbValueIsValid()) {
        if (kbCallback) {
          if (kbLen == 0 && kbAllowEmpty)
            kbCallback(kbEmptyValue);
          else
            kbCallback(atof(kbBuffer));
        }
      } else {
        Serial.println(">>> KB OK ignorado: valor inválido ou fora do range <<<");
      }
    } else {
      Serial.println(">>> KB CANCEL <<<");
    }
    mainScreen();
    return true;
  }

  // --- Linhas de dígitos ---
  if (ky >= (uint16_t)KB_ROW0_Y && ky < (uint16_t)KB_BOTTOM_Y) {
    int row = (ky - KB_ROW0_Y) / KB_ROW_H;
    int col = kx / KB_COL_W;
    if (row < 0 || row >= KB_ROWS || col < 0 || col > 2) return false;

    const char* lbl = kbLabels[row][col];

    if (strcmp(lbl, "DEL") == 0) {
      if (kbLen > 0) {
        if (kbBuffer[kbLen - 1] == '.') kbHasDot = false;
        kbBuffer[--kbLen] = '\0';
      }
    } else if (strcmp(lbl, ".") == 0) {
      if (kbDecimals > 0 && !kbHasDot && kbLen < (int)(sizeof(kbBuffer) - 1)) {
        if (kbLen == 0) kbBuffer[kbLen++] = '0';
        kbBuffer[kbLen++] = '.';
        kbBuffer[kbLen]   = '\0';
        kbHasDot = true;
      }
    } else {
      // Verifica limite de casas decimais e dígitos inteiros
      bool canAdd = true;
      if (kbHasDot) {
        const char* dot = strchr(kbBuffer, '.');
        if (dot && (int)(kbBuffer + kbLen - dot - 1) >= kbDecimals) canAdd = false;
      } else {
        // Conta dígitos inteiros já digitados
        if (kbLen >= kbMaxIntDigits) canAdd = false;
      }
      if (canAdd && kbLen < (int)(sizeof(kbBuffer) - 1)) {
        kbBuffer[kbLen++] = lbl[0];
        kbBuffer[kbLen]   = '\0';
      }
    }
    updateKbDisplay();
  }
  return false;
}

// ─── Task UI ──────────────────────────────────────────────────────────────────

bool isTaskUIActive() { return taskUIActive; }

static void drawTaskButton(int x, int y, int w, int h, uint16_t color, const char* label) {
  const int r = 10;
  tft.fillRoundRect(x, y, w, h, r, color);
  tft.drawRoundRect(x, y, w, h, r, tft.color565(255, 255, 255)); // white border
  tft.setTextColor(TFT_WHITE, color);
  tft.setTextDatum(MC_DATUM);
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular16pt7b);
  tft.drawString(label, x + w / 2, y + h / 2);
}

void showTaskSelectionScreen() {
  taskUIActive      = true;
  taskUIScreen      = 0;
  taskUIScreenOpenTime = millis();
  tft.fillScreen(TFT_BLACK);

  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular18pt7b);
  tft.drawString("SELECT TASK TO START", 240, 22);

  // Row 1: Dump — full width
  drawTaskButton(5,   45,  470, 58, tft.color565(180,  40,  40),  "Dump");
  // Row 2: Gas | Addition
  drawTaskButton(5,   115, 230, 58, tft.color565( 40,  80, 180),  "Gas");
  drawTaskButton(245, 115, 230, 58, tft.color565( 40, 160, 180),  "Addition");
  // Row 3: Dry Hopping | Dynamic Hopping
  drawTaskButton(5,   185, 230, 58, tft.color565( 40, 150,  60),  "Dry Hopping");
  drawTaskButton(245, 185, 230, 58, tft.color565(140,  60, 160),  "Dynamic Hopping");
  // Cancel
  drawTaskButton(130, 258, 220, 52, tft.color565( 80,  80,  80),  "Cancel");
}

void showActiveTaskScreen() {
  taskUIActive = true;
  taskUIScreen = 1;
  tft.fillScreen(TFT_BLACK);

  static const char* const taskNames[] = {"", "Dump", "Gas", "Addition", "Dry Hopping", "Dynamic Hopping"};
  const char* name = sgSampleTaskActive() ? "SG sample"
      : (taskWindowType >= 1 && taskWindowType <= 5) ? taskNames[taskWindowType] : "?";

  tft.setTextColor(tft.color565(180, 180, 180), TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular18pt7b);
  char title[48];
  snprintf(title, sizeof(title), "on going task: %s", name);
  tft.drawString(title, 240, 22);

  unsigned long remaining = (taskWindowEndTime>millis()) ? (taskWindowEndTime - millis()) / 1000UL : 0;
  char timeStr[40];
  snprintf(timeStr, sizeof(timeStr), "%lu min %02lu s remaining", remaining / 60, remaining % 60);
  tft.fillRect(0, 50, 480, 38, TFT_BLACK);
  tft.setTextColor(tft.color565(130, 130, 130), TFT_BLACK);
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular10pt7b);
  tft.drawString(timeStr, 240, 68);
  lastTaskUITimeUpdate = millis();

  drawTaskButton(30,  115, 420, 85, tft.color565( 40, 140,  60),  "Task completed");
  drawTaskButton(130, 225, 220, 55, tft.color565( 80,  80,  80),  "Cancel");
}

static void handleTaskTouch(uint16_t x, uint16_t y) {
  if (taskUIScreen == 0) {
    // Seleção de tarefa (aberta antes de um ensaio de calibração começar: fecha sem iniciar)
    if (calibrationRoutineActive()) {
      taskUIActive = false; mainScreen(); return;
    }
    if (y >= 45 && y <= 103 && x >= 5 && x <= 475) {
      startDumpTask(); showActiveTaskScreen(); return;
    }
    if (y >= 115 && y <= 173 && x >= 5   && x <= 235) {
      startGasTask(); showActiveTaskScreen(); return;
    }
    if (y >= 115 && y <= 173 && x >= 245 && x <= 475) {
      startLiquidTask(); showActiveTaskScreen(); return;
    }
    if (y >= 185 && y <= 243 && x >= 5   && x <= 235) {
      startDryHoppingTask(); showActiveTaskScreen(); return;
    }
    if (y >= 185 && y <= 243 && x >= 245 && x <= 475) {
      startDynamicHoppingTask(); showActiveTaskScreen(); return;
    }
    if (y >= 258 && y <= 310 && x >= 130 && x <= 350) {
      taskUIActive = false; mainScreen(); return;
    }
  } else {
    // Tarefa ativa: concluir ou cancelar
    if (y >= 115 && y <= 200 && x >= 30 && x <= 450) {
      const bool wasAddition = taskWindowType == 3;
      const bool wasSGSample = sgSampleTaskActive();
      switch (taskWindowType) {
        case 1: endDumpTask();          break;
        case 2: endGasTask();           break;
        case 3: endLiquidTask();        break;
        case 4: endDryHoppingTask();    break;
        case 5: endDynamicHoppingTask(); break;
        default: break;
      }
      taskUIActive = false;
      // Addition and SG sample: QR to the page where it is registered (the web goes there too).
      if (wasAddition ? !showPageQRCode("REGISTER ADDITION", "/additions")
          : !wasSGSample || !showPageQRCode("REGISTER SG", "/sg")) mainScreen();
      return;
    }
    if (y >= 225 && y <= 280 && x >= 130 && x <= 350) {
      cancelActiveTask(); // same path as the web Cancel (Task log row included)
      taskUIActive = false; mainScreen(); return;
    }
  }
}

void updateTaskUIIfActive() {
  if (!taskUIActive || taskUIScreen != 1) return;
  // Se a tarefa expirou (checkTaskExpiration já zerou o tipo), fecha a UI
  if (taskWindowType == 0) {
    taskUIActive = false;
    mainScreen();
    return;
  }
  if (!MILLISDIFF(lastTaskUITimeUpdate, 1000)) return;
  lastTaskUITimeUpdate = millis();

  unsigned long remaining = (taskWindowEndTime > millis()) ? (taskWindowEndTime - millis()) / 1000UL : 0;
  char timeStr[40];
  snprintf(timeStr, sizeof(timeStr), "%lu min %02lu s remaining", remaining / 60, remaining % 60);
  tft.fillRect(0, 50, 480, 38, TFT_BLACK);
  tft.setTextColor(tft.color565(130, 130, 130), TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular10pt7b);
  tft.drawString(timeStr, 240, 68);
}

// ─── Batch Info Screen ───────────────────────────────────────────────────────

bool isBatchInfoActive() { return batchInfoActive; }

static const char* modeLabel(byte mode) {
  switch (mode) {
    case MODE_OFF:                 return "Off";
    case MODE_BREWING_TRANSFERING: return "Brewing/Transfering";
    case MODE_FERMENTING:          return "Fermenting";
    case MODE_CONDITIONING:        return "Conditioning";
    case MODE_MANUAL:              return "Manual control";
    default:                       return "Unknown";
  }
}

// Draws one line in the 16pt font, or 10pt when it is wider than maxW.
static void drawFittedString(const char* text, int x, int y, int maxW) {
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular16pt7b);
  if (tft.textWidth(text) > maxW) tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular10pt7b);
  tft.drawString(text, x, y);
}

// Any touch after 2 s closes it, like the QR screens; the screensaver closes it too.
static void showBatchInfoScreen() {
  batchInfoActive = true;
  batchInfoOpenTime = millis();
  tft.fillScreen(TFT_BLACK);

  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(MC_DATUM);
  tft.setFreeFont(&Swiss_911_Extra_Compressed_Regular18pt7b);
  tft.drawString("BATCH INFO", 240, 22);

  // With WiFi: text on the left, QR to the /batch page on the right.
  char url[100];
  const bool withQr = povotoPageUrl(url, sizeof(url), "/batch");
  const int textX = withQr ? 135 : 240;
  const int textMaxW = withQr ? 255 : 470;

  char buf[64];
  tft.setTextColor(tft.color565(200, 200, 255), TFT_BLACK);
  snprintf(buf, sizeof(buf), "Batch:  %04d", BatchData.batchNumber);
  drawFittedString(buf, textX, 110, textMaxW);

  tft.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  drawFittedString(BatchData.batchName, textX, 160, textMaxW);

  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  snprintf(buf, sizeof(buf), "Mode: %s", modeLabel(SetPointData.mode));
  drawFittedString(buf, textX, 210, textMaxW);

  if (withQr) drawUrlQRCode(url, 282, 75, 6); // 174 px + 12 px quiet zone: x 270..468, y 63..261
}

static void handleBatchInfoTouch(uint16_t x, uint16_t y) {
  if (!MILLISDIFF(batchInfoOpenTime, 2000)) return; // the touch that opened it
  batchInfoActive = false;
  mainScreen();
}

// ─────────────────────────────────────────────────────────────────────────────

void processTouch() {
  // Apply web changes on the display task, without waking the screensaver.
  const int duty = backlightOn ? (constrain(UserConfigurationData.displayBrightness, 1, 10) * 255 + 5) / 10 : 0;
  if (duty != appliedBacklightDuty) setDisplayBacklight(backlightOn);
  uint16_t x, y;
  uint16_t raw_x, raw_y;

  // Tests and an active alarm keep the screen awake. The leak hold test lasts hours (up to 48 h): the screensaver works.
  const bool testKeepsAwake = calibrationRoutineActive() && !holdTestActive() && !zeroDriftActive();
  if (testKeepsAwake || activePovotoAlarm() != ALARM_NONE) {
    lastClick = millis();
    if (screenSaverActive) {
      forceScreenSaver(false);
    }
  }
  
  if (!touchFlag) {
    unsigned long ssTimeout = (unsigned long)UserConfigurationData.screensaverTime * 1000UL;
    if (!screenSaverActive && !testKeepsAwake && !taskUIActive && (MILLISDIFF(lastClick, ssTimeout))) {
      forceScreenSaver(true);
    }
    // Sai da tela de seleção de tarefa se ficar idle por mais que o timeout do screensaver
    if (taskUIActive && taskUIScreen == 0 && (MILLISDIFF(taskUIScreenOpenTime, ssTimeout))) {
      taskUIActive = false;
      forceScreenSaver(true);
    }
    if (batchInfoActive && (MILLISDIFF(lastClick, ssTimeout))) {
      batchInfoActive = false;
      forceScreenSaver(true);
    }
  }
  else {
    const unsigned long touchProcessStart = millis();
    if (UI_PERF_LOG && touchIrqMillis != 0) {
      Serial.printf("[TOUCH PERF] irq->process=%lums\n", (unsigned long)(touchProcessStart - touchIrqMillis));
    }
    lastClick = millis();
    touchFlag = false;
    //Serial.println(">>> TOUCH IRQ DETECTED <<<");

    if (!touchControllerReady) {
      return;
    }

    if (screenSaverActive) {
      forceScreenSaver(false);
      return;
    }

    if (DisplayMode==1) {
      // Se estiver mostrando QR code, volta para tela principal (os 2 s seguram o toque que abriu o QR)
      if (MILLISDIFF(displayModeChangeTime, 2000)) {
        DisplayMode = 0;
        mainScreen();
      }
      return;
    }

    uint8_t status;
    if (ftRead(0x02, &status, 1)) {

      uint8_t touches = status & 0x0F;  // 0..5
      if (touches == 0 || touches > 5) {
        povotoWiFiNotifyTouchReleased();
        notifyGraphScreenTouchReleased();
        return;
      }

      // Cada ponto tem 6 bytes a partir de 0x03
      uint8_t buf[6 * 5];
      size_t need = 6 * touches;
      if (!ftRead(0x03, buf, need)) return;

      // Detecta toques simultâneos nos cantos
      bool topLeft = false;
      bool bottomRight = false;
      
      for (uint8_t i = 0; i < touches; i++) {
        uint8_t* p = &buf[i * 6];
        uint16_t y = ((p[0] & 0x0F) << 8) | p[1]; // XH(3:0) + XL
        uint16_t x = ((p[2] & 0x0F) << 8) | p[3]; // YH(3:0) + YL
        uint8_t  id = p[4] & 0x0F;               // ID do toque (0..4)
        uint8_t  area = p[5];                    // tamanho/força (se usado)   
        if (y >= TFT_WIDTH) y = TFT_WIDTH - 1;
        if (x >= TFT_HEIGHT) x = TFT_HEIGHT - 1;
        x = TFT_HEIGHT - x; // Inverte eixo X para coordenadas da tela
        // Y mantido sem inversao
        if (tftRotation() == 1) { // display turned 180 degrees (debug mode): both axes flip
          x = TFT_HEIGHT - x;
          y = TFT_WIDTH - y;
        }
        if (UI_TOUCH_RAW_LOG) {
          Serial.printf("RAW: %02X %02X %02X %02X %02X %02X  |  ",
                        p[0], p[1], p[2], p[3], p[4], p[5]);
          Serial.printf("Touch #%u: ID=%u X=%u Y=%u Area=%u\n", i, id, x, y, area);
        }
        if (UI_TOUCH_POINT_LOG && i == 0) {
          uint16_t rawY = ((p[0] & 0x0F) << 8) | p[1];
          uint16_t rawX = ((p[2] & 0x0F) << 8) | p[3];
          Serial.printf("[TOUCH PT] raw=(%u,%u) mapped=(%u,%u) id=%u n=%u\n",
                        rawX, rawY, x, y, id, touches);
        }

        // === TECLADO NUMÉRICO: consome o toque e ignora lógica de cantos ===
        if (kbActive) {
          if (i == 0) handleKeyboardTouch(x, y);
          continue;
        }

        if (povotoWiFiHandleTouch(x, y)) {
          return;
        }

        // Graph screen consumes touch before the main-screen controls.
        if (isGraphScreenActive()) {
          if (i == 0 && touches == 1) handleGraphScreenTouch(x, y);
          return;
        }

        if (povotoWiFiHandleStatusTouch(x, y)) {
          return;
        }

        // === BATCH INFO SCREEN: consome o toque quando está ativa ===
        if (batchInfoActive) {
          if (i == 0) handleBatchInfoTouch(x, y);
          continue;
        }

        // === TASK UI: consome o toque quando a UI de tarefas está ativa ===
        if (taskUIActive) {
          if (i == 0) handleTaskTouch(x, y);
          continue;
        }

        // Zona de toque: número do batch (x=50..130, y=5..45) → abre batch info screen
        if (touches == 1 && x >= 45 && x <= 160 && y >= 0 && y <= 50) {
          //Serial.println(">>> TOUCH: abrindo batch info screen <<<");
          if (UI_PERF_LOG) Serial.printf("[TOUCH PERF] batchInfo trigger=%lums\n", (unsigned long)(millis() - touchProcessStart));
          showBatchInfoScreen();
          return;
        }

        // Zona de toque: lado esquerdo da tela → abre UI de tarefas
        // (não durante um ensaio de calibração, que aborta se uma tarefa começar:
        // o toque é ignorado)
        if (touches == 1 && x < 80) {
          //Serial.println(">>> TOUCH: abrindo UI de tarefas <<<");
          if (UI_PERF_LOG) Serial.printf("[TOUCH PERF] taskUI trigger=%lums\n", (unsigned long)(millis() - touchProcessStart));
          if (calibrationRoutineActive()) {
            // nada
          } else if (taskWindowType != 0) {
            showActiveTaskScreen();
          } else if (tasksAllowed()) {
            showTaskSelectionScreen();
          }
          return;
        }

        // Verifica toque no canto superior esquerdo
        if (x < 50 && y < 50) {
          topLeft = true;
        }
        
        // Verifica toque no canto inferior direito
        if (x > TFT_HEIGHT - 50 && y > TFT_WIDTH - 50) {
          bottomRight = true;
        }

        if (x <10 && y<10) {
          digitalWrite(TFT_RST,LOW);
          delay(100);
          digitalWrite(TFT_RST,HIGH);
          //Serial.println(">>> RESET DISPLAY <<<");
          delay(100);
          tft.init();
        }

        // Measured temperature number (not the target fields).
        if (touches == 1 && x >= 125 && x <= 220 && y >= 88 && y <= 148) {
          showGraphScreen();
          return;
        }

        // Batch name, beer volume and pressure open their respective graphs.
        if (touches == 1 && x >= 235 && x <= 470 && y <= 55) {
          showGraphScreen(GraphScreenView::Evolution);
          return;
        }
        if (touches == 1 && x >= 125 && x <= 220 && y >= 162 && y <= 219) {
          showGraphScreen(GraphScreenView::Attenuation);
          return;
        }
        if (touches == 1 && x >= 125 && x <= 220 && y >= 235 && y <= 301) {
          showGraphScreen(GraphScreenView::Pressure);
          return;
        }

        // Zona de toque: label "Target" da temperatura (~screen x=270..430, y=88..122)
        if (touches == 1 && x >= 260 && x <= 430 && y >= 85 && y <= 125) {
          //Serial.println(">>> TOUCH: abrindo teclado de temperatura target <<<");
          if (UI_PERF_LOG) Serial.printf("[TOUCH PERF] tempKeyboard trigger=%lums\n", (unsigned long)(millis() - touchProcessStart));
          openTempKeyboard();
          return;
        }

        // Zona de toque: label "Slow target" da temperatura (~screen x=270..430, y=126..165)
        if (touches == 1 && x >= 260 && x <= 430 && y >= 126 && y <= 165) {
          //Serial.println(">>> TOUCH: abrindo teclado de slow temperature target <<<");
          if (UI_PERF_LOG) Serial.printf("[TOUCH PERF] slowTempKeyboard trigger=%lums\n", (unsigned long)(millis() - touchProcessStart));
          openSlowTempKeyboard();
          return;
        }

        // Zona de toque: label "Target" da pressão (~screen x=270..430, y=230..262)
        if (touches == 1 && x >= 260 && x <= 430 && y >= 230 && y <= 262) {
          //Serial.println(">>> TOUCH: abrindo teclado de pressao target <<<");
          if (UI_PERF_LOG) Serial.printf("[TOUCH PERF] pressureKeyboard trigger=%lums\n", (unsigned long)(millis() - touchProcessStart));
          openPressureKeyboard();
          return;
        }

      }
      
      // Se ambos os cantos foram tocados simultaneamente, mostra QR code
      if (!kbActive && topLeft && bottomRight && touches >= 2) {
        showConfigQRCode();
        delay(100); // Debounce
      }
    }       
  }

  }
