// Copy this file to include/config.h and fill in your own values.
// include/config.h is listed in .gitignore and must never be committed.
#pragma once

// ---------- Wi-Fi (2.4 GHz only, ESP32 does not support 5 GHz) ----------
#define WIFI_SSID      "MyHomeWiFi"
#define WIFI_PASSWORD  "password"

// ---------- Telegram ----------
// Bot token from @BotFather and your chat id (to find it, message @userinfobot)
#define TG_BOT_TOKEN   "123456789:AAAA..."
#define TG_CHAT_ID     "123456789"

// ---------- Bluetti ----------
// BLE name prefix of the station. EB3A advertises itself as "EB3A" + serial number.
#define BLUETTI_NAME_PREFIX "EB3A"
// Exact MAC address, useful if you have several stations ("" = search by name)
#define BLUETTI_MAC ""

// How often to poll the station, ms
#define POLL_INTERVAL_MS 10000

// ---------- Thresholds ----------
// Discharge notifications (descending order)
static const int DISCHARGE_ALERTS[] = {25, 20, 10};
// Turn off the AC output at this level (if the station is not charging)
#define AC_OFF_PERCENT 5
// Also turn off the DC output (USB/12V)
#define ALSO_DC_OFF false
// Charge notifications (ascending order)
static const int CHARGE_ALERTS[] = {85, 100};
// Hysteresis: a threshold is re-armed once the level moves N% back in the opposite direction
#define HYSTERESIS 3
