#ifndef GambainoWiFi_h
#define GambainoWiFi_h

// Non-blocking Wi-Fi manager for BrewCore and SideKick (replaces setupWiFi()).
//
// - SSID/password live in NVS (namespace "gmb_wifi"), configured at /wifi.
// - Without a station connection for GAMBAINOWIFI_AP_FALLBACK_MS, a setup AP
//   "<apName>-XXXX" (captive portal) is opened; the station keeps retrying the
//   configured network in the background and the AP closes once it connects.
// - The same AsyncWebServer serves the AP, so the device UI stays reachable at
//   http://192.168.4.1/ while the AP is up (contingency operation).
// - No network is built into the code: while NVS has no credentials the setup AP
//   opens right away.

#include <Arduino.h>

#define GAMBAINOWIFI_ATTEMPT_MS        15000UL   // time given to each station connection attempt
#define GAMBAINOWIFI_AP_FALLBACK_MS    60000UL   // offline this long -> open the setup AP
#define GAMBAINOWIFI_AP_RETRY_MS       30000UL   // AP mode: interval between station attempts
#define GAMBAINOWIFI_AP_CLOSE_GRACE_MS 120000UL  // reconnected: max wait for AP clients to leave
#define GAMBAINOWIFI_AP_FORCED_MS      600000UL  // AP opened on request stays at least this long

// Starts the Wi-Fi stack, web server/OTA (ESPSetupServerOnly) and the /wifi routes.
// apPassword: nullptr or "" for an open AP, otherwise at least 8 characters.
// uiPath: when not null, the setup page links to the device UI (BrewCore contingency).
void gambainoWiFiBegin(const char *apName, const char *apPassword, const char *uiPath = nullptr);

// Call from loop(). Never blocks.
void gambainoWiFiProcess();

// Safe from any task (web handlers, command interpreters): executed by gambainoWiFiProcess().
void gambainoWiFiReconnect();
void gambainoWiFiStartAP();

bool gambainoWiFiConnected();
bool gambainoWiFiApActive();
// True when NVS holds an SSID (the station has a network to try).
bool gambainoWiFiConfigured();

// Appends an HTML status block (for /getstatus), with the link to the settings page.
void gambainoWiFiStatus(char *st, size_t maxLen);

// Extra text field on the Connection settings page (/wifi), stored by the app.
// Both callbacks run in the web server task.
struct GambainoSettingsField {
  const char *name;                              // form field name
  const char *label;
  size_t maxLen;
  void (*getValue)(char *buf, size_t size);      // current value, for the page
  bool (*setValue)(const char *value);           // validates and stores; false rejects the value
  bool secret;   // password input, value never shown (getValue only tells if it is set); blank keeps it
};
#define GAMBAINOWIFI_MAX_SETTINGS_FIELDS 6
void gambainoWiFiAddSettingsField(const GambainoSettingsField &field);

#endif
