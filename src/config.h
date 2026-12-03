#pragma once
// =====================================================================
//  Open Deck - build settings
//  No personal data here: WiFi and printers are entered on the touchscreen.
// =====================================================================

#define FW_VERSION    "0.3.1"

// Firmware update over WiFi: the display shows up in the Arduino IDE under
// Tools -> Port as a network port with this name.
#define OTA_HOSTNAME  "open-deck"
#define OTA_PASSWORD  ""          // optional: set a password to protect updates over WiFi

#define NTP_SERVER    "pool.ntp.org"
#define DEFAULT_TZ    "JST-9"   // Japan; changeable in Settings (Central Europe: "CET-1CEST,M3.5.0,M10.5.0/3")

#define MAX_PRINTERS  8

#define DEFAULT_APP_NAME "Print Farm"   // changeable in Settings

// 1 = print every received printer report to the serial monitor (debugging)
#define DEBUG_MQTT    0
