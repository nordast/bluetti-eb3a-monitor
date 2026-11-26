// Bluetti EB3A monitor for ESP32: BLE -> Telegram notifications + deep discharge protection.
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <NimBLEDevice.h>
#include <ArduinoJson.h>
#include "config.h"

// ======================= Bluetti BLE / Modbus =======================
static NimBLEUUID SERVICE_UUID("0000ff00-0000-1000-8000-00805f9b34fb");
static NimBLEUUID WRITE_UUID  ("0000ff02-0000-1000-8000-00805f9b34fb");
static NimBLEUUID NOTIFY_UUID ("0000ff01-0000-1000-8000-00805f9b34fb");

static NimBLEClient* bleClient = nullptr;
static NimBLERemoteCharacteristic* chWrite = nullptr;
static NimBLEAddress* targetAddr = nullptr;
static volatile bool scanDone = false;

static uint8_t rxBuf[256];
static volatile size_t rxLen = 0;
static size_t rxExpected = 0;

struct State {
  bool valid = false;
  int percent = -1;
  int acIn = 0, dcIn = 0, acOut = 0, dcOut = 0;
  bool acOn = false, dcOn = false;
  unsigned long updatedAt = 0;
} st;

static uint16_t modbusCrc(const uint8_t* d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

static void buildCmd(uint8_t* cmd, uint8_t func, uint16_t a, uint16_t b) {
  cmd[0] = 0x01; cmd[1] = func;
  cmd[2] = a >> 8; cmd[3] = a & 0xFF;
  cmd[4] = b >> 8; cmd[5] = b & 0xFF;
  uint16_t crc = modbusCrc(cmd, 6);
  cmd[6] = crc & 0xFF; cmd[7] = crc >> 8;   // CRC is little-endian
}

static void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  size_t n = rxLen;
  if (n + len > sizeof(rxBuf)) return;
  memcpy(rxBuf + n, data, len);
  rxLen = n + len;
}

class ScanCB : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice* dev) override {
    String name = dev->getName().c_str();
    String mac = dev->getAddress().toString().c_str();
    bool match = strlen(BLUETTI_MAC) ? mac.equalsIgnoreCase(BLUETTI_MAC)
                                     : name.startsWith(BLUETTI_NAME_PREFIX);
    if (match) {
      Serial.printf("[BLE] found: %s %s RSSI=%d\n", name.c_str(), mac.c_str(), dev->getRSSI());
      if (!targetAddr) targetAddr = new NimBLEAddress(dev->getAddress());
      NimBLEDevice::getScan()->stop();
    }
  }
};

static bool bleConnect() {
  if (!targetAddr) {
    Serial.println("[BLE] scanning...");
    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(new ScanCB(), false);
    scan->setActiveScan(true);
    scan->start(10, false);
    scan->clearResults();
    if (!targetAddr) { Serial.println("[BLE] station not found"); return false; }
  }
  if (!bleClient) {
    bleClient = NimBLEDevice::createClient();
    bleClient->setConnectTimeout(10);
  }
  if (!bleClient->connect(*targetAddr)) { Serial.println("[BLE] connection failed"); return false; }
  NimBLERemoteService* svc = bleClient->getService(SERVICE_UUID);
  if (!svc) { Serial.println("[BLE] service FF00 not found"); bleClient->disconnect(); return false; }
  chWrite = svc->getCharacteristic(WRITE_UUID);
  NimBLERemoteCharacteristic* chNotify = svc->getCharacteristic(NOTIFY_UUID);
  if (!chWrite || !chNotify || !chNotify->subscribe(true, onNotify, true /* EB3A ignores CCCD writes without response */)) {
    Serial.println("[BLE] required characteristics not found"); bleClient->disconnect(); return false;
  }
  Serial.println("[BLE] connected");
  return true;
}

static bool bleConnected() { return bleClient && bleClient->isConnected() && chWrite; }

// Send a command and wait for a response of the expected length
static bool transact(const uint8_t* cmd, size_t expected, uint32_t timeoutMs = 5000) {
  rxLen = 0; rxExpected = expected;
  if (!chWrite->writeValue(cmd, 8, false)) return false;
  unsigned long t0 = millis();
  while (rxLen < expected && millis() - t0 < timeoutMs) delay(20);
  if (rxLen < expected) { Serial.printf("[BLE] timeout (%u/%u bytes)\n", (unsigned)rxLen, (unsigned)expected); return false; }
  uint16_t crc = modbusCrc(rxBuf, expected - 2);
  if (rxBuf[expected - 2] != (crc & 0xFF) || rxBuf[expected - 1] != (crc >> 8)) {
    Serial.println("[BLE] CRC error"); return false;
  }
  return true;
}

// Read registers 10..49 (40 total): battery level, power readings, output states
static bool pollStation() {
  const uint16_t START = 10, COUNT = 40;
  uint8_t cmd[8]; buildCmd(cmd, 0x03, START, COUNT);
  if (!transact(cmd, 2 * COUNT + 5)) return false;
  auto reg = [&](int r) -> uint16_t { int o = 3 + 2 * (r - START); return (rxBuf[o] << 8) | rxBuf[o + 1]; };
  st.dcIn = reg(36); st.acIn = reg(37); st.acOut = reg(38); st.dcOut = reg(39);
  st.percent = reg(43); st.acOn = reg(48) != 0; st.dcOn = reg(49) != 0;
  st.valid = true; st.updatedAt = millis();
  Serial.printf("[EB3A] %d%%  AC in %dW, DC in %dW, AC out %dW (%s), DC out %dW (%s)\n",
                st.percent, st.acIn, st.dcIn, st.acOut, st.acOn ? "on" : "off", st.dcOut, st.dcOn ? "on" : "off");
  return true;
}

static bool setOutput(bool ac, bool on) {
  if (!bleConnected()) return false;
  uint8_t cmd[8]; buildCmd(cmd, 0x06, ac ? 3007 : 3008, on ? 1 : 0);
  bool ok = transact(cmd, 8);
  Serial.printf("[EB3A] %s -> %s: %s\n", ac ? "AC" : "DC", on ? "on" : "off", ok ? "OK" : "FAIL");
  return ok;
}

// ======================= Wi-Fi / Telegram =======================
static String urlEncode(const String& s) {
  String o; char h[4];
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else { snprintf(h, sizeof(h), "%%%02X", c); o += h; }
  }
  return o;
}

static void wifiEnsure() {
  if (WiFi.status() == WL_CONNECTED) return;
  static unsigned long lastTry = 0;
  if (lastTry && millis() - lastTry < 15000) return;
  lastTry = millis();
  Serial.printf("[WiFi] connecting to %s...\n", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) delay(200);
  if (WiFi.status() == WL_CONNECTED) Serial.printf("[WiFi] OK, IP %s\n", WiFi.localIP().toString().c_str());
}

static bool httpGet(const String& url, String* body = nullptr) {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http; int code;
  if (url.startsWith("https")) {
    WiFiClientSecure cli; cli.setInsecure();
    http.begin(cli, url); http.setTimeout(8000);
    code = http.GET();
    if (body && code == 200) *body = http.getString();
  } else {
    WiFiClient cli;
    http.begin(cli, url); http.setTimeout(5000);
    code = http.GET();
    if (body && code == 200) *body = http.getString();
  }
  http.end();
  return code == 200;
}

static const String TG_API = String("https://api.telegram.org/bot") + TG_BOT_TOKEN;

static bool tgSend(const String& text) {
  Serial.println("[TG] " + text);
  for (int i = 0; i < 3; i++) {
    if (httpGet(TG_API + "/sendMessage?chat_id=" + TG_CHAT_ID + "&text=" + urlEncode(text))) return true;
    delay(2000);
  }
  return false;
}

static String statusText() {
  if (!st.valid) return "No data from the station";
  char b[256];
  snprintf(b, sizeof(b),
           "🔋 EB3A: %d%%\nInput: AC %d W, DC %d W\nOutput: AC %d W (%s), DC %d W (%s)\nBLE: %s",
           st.percent, st.acIn, st.dcIn, st.acOut, st.acOn ? "on" : "off", st.dcOut,
           st.dcOn ? "on" : "off", bleConnected() ? "connected" : "disconnected");
  return b;
}

// ======================= Threshold logic =======================
static const int NDIS = sizeof(DISCHARGE_ALERTS) / sizeof(int);
static const int NCHG = sizeof(CHARGE_ALERTS) / sizeof(int);
static bool disFired[NDIS], chgFired[NCHG];
static bool acCutFired = false, thresholdsInit = false;
static unsigned long blePausedUntil = 0;

static void checkThresholds() {
  if (!st.valid) return;
  int p = st.percent;
  int in = st.acIn + st.dcIn, out = st.acOut + st.dcOut;
  bool charging = in > out;

  // On the first reading, mark already-crossed thresholds as "fired" to avoid spamming
  if (!thresholdsInit) {
    for (int i = 0; i < NDIS; i++) disFired[i] = p <= DISCHARGE_ALERTS[i];
    for (int i = 0; i < NCHG; i++) chgFired[i] = p >= CHARGE_ALERTS[i];
    thresholdsInit = true;
    tgSend("✅ Monitor started\n" + statusText());
  }

  // Discharge: only one message for the lowest threshold crossed
  for (int i = NDIS - 1; i >= 0; i--) {
    if (!disFired[i] && p <= DISCHARGE_ALERTS[i]) {
      for (int j = 0; j <= i; j++) disFired[j] = true;
      tgSend("⚠️ Station battery dropped to " + String(p) + "%\n" + statusText());
      break;
    }
  }
  for (int i = 0; i < NDIS; i++) if (disFired[i] && p >= DISCHARGE_ALERTS[i] + HYSTERESIS) disFired[i] = false;

  // Protection: turn off AC at the critical level if the station is not charging
  if (p <= AC_OFF_PERCENT && !charging && (st.acOn || (ALSO_DC_OFF && st.dcOn)) && !acCutFired) {
    bool ok = !st.acOn || setOutput(true, false);
    if (ALSO_DC_OFF && st.dcOn) ok = setOutput(false, false) && ok;
    acCutFired = ok;
    tgSend(String(ok ? "🛑 " : "❌ Failed! ") + "Battery at " + p + "% — turning off AC output" +
           (ALSO_DC_OFF ? " and DC" : ""));
  }
  if (acCutFired && p >= AC_OFF_PERCENT + HYSTERESIS) acCutFired = false;

  // Charge
  for (int i = NCHG - 1; i >= 0; i--) {
    if (!chgFired[i] && p >= CHARGE_ALERTS[i]) {
      for (int j = 0; j <= i; j++) chgFired[j] = true;
      tgSend("🔌 Station charged to " + String(p) + "%");
      break;
    }
  }
  for (int i = 0; i < NCHG; i++) if (chgFired[i] && p <= CHARGE_ALERTS[i] - HYSTERESIS) chgFired[i] = false;
}

// ======================= Telegram commands =======================
static long tgOffset = 0;

static void handleCommand(String cmd) {
  cmd.trim();
  int at = cmd.indexOf('@'); if (at > 0) cmd = cmd.substring(0, at);
  if (cmd == "/status" || cmd == "/start") tgSend(statusText());
  else if (cmd == "/ac_on")  tgSend(setOutput(true, true)   ? "AC turned on"  : "Error (no connection?)");
  else if (cmd == "/ac_off") tgSend(setOutput(true, false)  ? "AC turned off" : "Error (no connection?)");
  else if (cmd == "/dc_on")  tgSend(setOutput(false, true)  ? "DC turned on"  : "Error (no connection?)");
  else if (cmd == "/dc_off") tgSend(setOutput(false, false) ? "DC turned off" : "Error (no connection?)");
  else if (cmd == "/app") {
    // The station accepts only one BLE connection at a time: release it for the Bluetti app
    blePausedUntil = millis() + 10UL * 60 * 1000;
    if (bleConnected()) bleClient->disconnect();
    tgSend("Bluetooth released for 10 minutes — you can connect from the Bluetti app now");
  } else tgSend("Commands:\n/status\n/ac_on /ac_off\n/dc_on /dc_off\n/app — release BLE for 10 min for the Bluetti app");
}

static void tgPoll() {
  String body;
  if (!httpGet(TG_API + "/getUpdates?timeout=0&limit=5&offset=" + String(tgOffset), &body)) return;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return;
  for (JsonObject u : doc["result"].as<JsonArray>()) {
    tgOffset = u["update_id"].as<long>() + 1;
    String chat = u["message"]["chat"]["id"].as<String>();
    if (chat != TG_CHAT_ID) {  // only listen to the owner
      Serial.printf("[TG] message from unknown chat id %s — ignoring\n", chat.c_str());
      continue;
    }
    handleCommand(u["message"]["text"].as<String>());
  }
}

// ======================= main =======================
static unsigned long lastPoll = 0, lastTg = 0, lostSince = 0;
static bool lostNotified = false;

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Bluetti EB3A monitor ===");
  wifiEnsure();
  NimBLEDevice::init("");
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
}

void loop() {
  wifiEnsure();

  bool paused = millis() < blePausedUntil;
  if (!paused && !bleConnected()) {
    if (!bleConnect()) {
      if (!lostSince) lostSince = millis();
      // The station may have gone to sleep or been turned off — notify once after 5 minutes
      if (!lostNotified && millis() - lostSince > 5UL * 60 * 1000) {
        lostNotified = tgSend("📴 No connection to the station for more than 5 minutes" +
                              String(st.valid ? "\nLast battery level: " + String(st.percent) + "%" : ""));
      }
      delay(5000);
    }
  }

  if (bleConnected() && millis() - lastPoll > POLL_INTERVAL_MS) {
    lastPoll = millis();
    if (pollStation()) {
      if (lostNotified) tgSend("📶 Connection to the station restored\n" + statusText());
      lostSince = 0; lostNotified = false;
      checkThresholds();
    }
  }

  if (millis() - lastTg > 5000) { lastTg = millis(); tgPoll(); }
  delay(50);
}
