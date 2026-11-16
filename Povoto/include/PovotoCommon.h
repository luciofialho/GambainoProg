#include <TFT_eSPI.h>
#include <ProcVar.h>

extern TFT_eSPI tft;

#define PINSDA 8
#define PINSCL 9
#define PINDALLAS 21

#define PINCHILLER 39
#define PINLEDCHILLER 1
#define PINHEATER 40
#define PINLEDHEATER 2
#define PINTRANSFERVALVE 41
#define PINVENTINGLED 42

#define PINBUZZER 47
#define PINLED    48  // Addressable RGB LED built into the ESP32-S3 DevKitC.
// Writes the RGB LED scaled by the LED brightness of the User Configuration page (1..10 of 10).
void statusLedWrite(uint8_t red, uint8_t green, uint8_t blue);

#define PINBTN    14
#define PINATTENTIONLED 13 // front panel LED: alarms (fast) and running tasks (slow)


#define FMTCHILL 0
#define FMTIDLE 1
#define FMTHEAT 2

#include "TemperatureOffset.h"
extern float dallasTemperature;
extern bool  debugTemperatureOverride;
extern float environmentTemp;
extern byte DisplayMode;
extern bool  soundAlarm;
extern volatile uint8_t buzzerBeepRequest; // number of short beeps to play (loop() consumes it)
// Browser tab title of every page: "<name> - <Povoto number>" (PovotoPages.cpp).
String pageTitle(const char *name);
// ESP_AppName = "Povoto - <number>" (title of the library pages, e.g. Connection settings): at boot and when the number changes.
void updateAppName();


