# Bluetti EB3A Monitor (ESP32 → Telegram)

ESP32 firmware that connects to a **Bluetti EB3A** portable power station over Bluetooth LE, watches its battery level, sends **Telegram notifications** and **automatically turns off the AC output** before the battery is deeply discharged.

## The problem

The Bluetti EB3A is often used as a small UPS or backup supply: a router, a fridge, a NAS or a CCTV camera stays plugged into it for days. During a power outage it quietly drains, and the only way to check its state is the official Bluetti app, which:

- works over **Bluetooth only** (the EB3A has no Wi-Fi), so you have to be next to the station;
- sends **no alerts** when the battery runs low or a charge completes;
- can't **protect the battery**: the station runs down to 0%, which is bad for the cells and means your load dies with no warning.

This project turns a cheap ESP32 board (~$5) into a permanent "bridge" between the station and Telegram:

- 📲 **Remote monitoring.** Check battery level, input/output power and output states from anywhere with `/status`.
- ⚠️ **Discharge alerts.** Messages at configurable levels (25%, 20%, 10% by default).
- 🔌 **Charge alerts.** Messages when the battery reaches 85% / 100% (configurable).
- 🛑 **Deep discharge protection.** At a critical level (5% by default), if the station is **not charging**, the AC output (and optionally DC) is turned off automatically.
- 🎛 **Remote control.** Turn the AC/DC outputs on and off from Telegram.
- 📴 **Connection-loss alerts.** If the station is unreachable for more than 5 minutes (turned off, went to sleep, out of range), you get a message, and another one when the connection returns.
- 📱 **Coexists with the official app.** The station allows only one BLE connection at a time, so `/app` makes the ESP32 release Bluetooth for 10 minutes so you can connect with the Bluetti app.

## How it works

```
┌──────────────┐   BLE (Modbus over GATT)   ┌─────────┐   Wi-Fi / HTTPS   ┌──────────────┐
│ Bluetti EB3A │ ◄────────────────────────► │  ESP32  │ ◄───────────────► │ Telegram Bot │
└──────────────┘                            └─────────┘                   └──────────────┘
```

- The ESP32 scans for a BLE device whose name starts with `EB3A` (or matches a fixed MAC address) and connects to GATT service `FF00`.
- Every `POLL_INTERVAL_MS` (10 s by default) it sends a Modbus "read holding registers" (`0x03`) request for registers 10–49 and parses:

  | Register | Meaning                |
  |----------|------------------------|
  | 36       | DC input power, W      |
  | 37       | AC input power, W      |
  | 38       | AC output power, W     |
  | 39       | DC output power, W     |
  | 43       | Battery level, %       |
  | 48       | AC output state (0/1)  |
  | 49       | DC output state (0/1)  |

- The outputs are switched with Modbus "write single register" (`0x06`): register `3007` for AC and `3008` for DC.
- Telegram is reached through the Bot API with plain long polling (`getUpdates` every 5 s). No server or third-party services are needed.
- The bot **only answers the chat id set in the config**. Messages from anyone else are ignored.
- Thresholds use **hysteresis**, so a level that hovers around a threshold doesn't trigger a flood of messages. On startup, thresholds that are already crossed are marked as fired, so a reboot doesn't re-send old alerts.

## Hardware

- Any **ESP32** board with BLE (tested on a generic `esp32dev` / ESP32-WROOM-32). ESP32-S2 is **not** supported because it has no Bluetooth.
- A USB cable and a 5 V power supply. You can power the ESP32 from the station's own USB port, but then it stops working once the outputs are turned off. A separate supply (or a mains USB adapter) is better.
- A Bluetti **EB3A**. Other Bluetti models of the same generation (AC200M, AC300, EB70...) use a similar protocol but different register maps, so they will need changes in `pollStation()`.
- A **2.4 GHz** Wi-Fi network.

### Station firmware compatibility

> ⚠️ **Tested only on an EB3A running older firmware, where the BLE connection is not encrypted.**

The firmware talks to the station with plain, unencrypted Modbus over BLE. Newer Bluetti firmware versions are reported to add an **encrypted BLE protocol** (a key exchange followed by encrypted frames). This project does **not** implement that encryption, so it is likely **not to work** on an EB3A updated to such firmware. A typical symptom is a successful `[BLE] connected` followed by repeated `[BLE] timeout` or `[BLE] CRC error`.

Recommendations:

- Check your station's firmware version in the Bluetti app before installing.
- If the monitor works for you, think twice before updating the station's firmware.
- If you have tested it on a newer firmware version (working or not), please open an issue with the version number. Pull requests adding support for the encrypted protocol are very welcome.

Place the ESP32 within reliable BLE range of the station (a few meters, ideally line of sight).

## Installation

### 1. Install PlatformIO

Either the [PlatformIO IDE extension for VS Code](https://platformio.org/install/ide?install=vscode), or the CLI:

```bash
python3 -m venv .venv
source .venv/bin/activate
pip install platformio
```

### 2. Clone the repository

```bash
git clone https://github.com/nordast/bluetti-eb3a-monitor.git
cd bluetti-eb3a-monitor
```

### 3. Create a Telegram bot

1. Open [@BotFather](https://t.me/BotFather) in Telegram, send `/newbot` and follow the prompts.
2. Copy the **bot token** (looks like `123456789:AAH...`).
3. Find your **chat id**: send any message to [@userinfobot](https://t.me/userinfobot). It replies with your numeric id.
4. Open a chat with your new bot and press **Start**. A bot can't message you until you do this.
5. Optional: set the command menu in @BotFather with `/setcommands`:

   ```
   status - Station status
   ac_on - Turn AC output on
   ac_off - Turn AC output off
   dc_on - Turn DC output on
   dc_off - Turn DC output off
   app - Release Bluetooth for 10 minutes for the Bluetti app
   ```

### 4. Configure

```bash
cp include/config.example.h include/config.h
```

Edit `include/config.h`:

| Setting               | Description                                                                 | Default        |
|-----------------------|-----------------------------------------------------------------------------|----------------|
| `WIFI_SSID`           | Wi-Fi network name (2.4 GHz)                                                | —              |
| `WIFI_PASSWORD`       | Wi-Fi password                                                              | —              |
| `TG_BOT_TOKEN`        | Bot token from @BotFather                                                   | —              |
| `TG_CHAT_ID`          | Your Telegram chat id. Only this chat can control the station.              | —              |
| `BLUETTI_NAME_PREFIX` | BLE name prefix used to find the station                                    | `"EB3A"`       |
| `BLUETTI_MAC`         | Exact MAC address of the station, if you have several (`""` = search by name) | `""`         |
| `POLL_INTERVAL_MS`    | How often to read data from the station, ms                                 | `10000`        |
| `DISCHARGE_ALERTS[]`  | Battery levels that trigger a discharge alert, in descending order          | `{25, 20, 10}` |
| `AC_OFF_PERCENT`      | Level at which AC is turned off automatically (only if not charging)       | `5`            |
| `ALSO_DC_OFF`         | Also turn off the DC (USB / 12 V) output at that level                      | `false`        |
| `CHARGE_ALERTS[]`     | Battery levels that trigger a charge alert, in ascending order             | `{85, 100}`    |
| `HYSTERESIS`          | How many % the level must move back before a threshold re-arms             | `3`            |

> ⚠️ `include/config.h` contains your secrets and is listed in `.gitignore`. Never commit it. The build output in `.pio/` also contains them, because they are compiled into the firmware, and is ignored too.

### 5. Build and flash

Connect the ESP32 over USB and run:

```bash
pio run -t upload      # build and flash
pio device monitor     # serial log at 115200 baud
```

If the upload fails to start, hold the **BOOT** button on the board while "Connecting..." is shown.

When it boots you should see something like:

```
=== Bluetti EB3A monitor ===
[WiFi] connecting to MyHomeWiFi...
[WiFi] OK, IP 192.168.1.42
[BLE] scanning...
[BLE] found: EB3A2235000012345 aa:bb:cc:dd:ee:ff RSSI=-61
[BLE] connected
[EB3A] 87%  AC in 0W, DC in 0W, AC out 34W (on), DC out 0W (off)
```

and Telegram receives **"✅ Monitor started"** with the current status.

## Telegram commands

| Command              | Action                                                        |
|----------------------|---------------------------------------------------------------|
| `/status`, `/start`  | Current battery level, input/output power, output states      |
| `/ac_on`, `/ac_off`  | Turn the AC (inverter) output on / off                        |
| `/dc_on`, `/dc_off`  | Turn the DC (USB / 12 V) output on / off                      |
| `/app`               | Disconnect from the station for 10 minutes so the official Bluetti app can connect |
| anything else        | Show the list of commands                                     |

Example status message:

```
🔋 EB3A: 64%
Input: AC 0 W, DC 0 W
Output: AC 41 W (on), DC 0 W (off)
BLE: connected
```

## Troubleshooting

- **`[BLE] station not found`**: make sure the station is on (press any button to wake it), the Bluetti app is not connected (it holds the only BLE slot), and the ESP32 is close enough. Check the station's actual BLE name with any BLE scanner app (e.g. nRF Connect) and adjust `BLUETTI_NAME_PREFIX` or set `BLUETTI_MAC`.
- **`[BLE] timeout` / `CRC error`**: usually a weak signal, so move the ESP32 closer. If it happens on *every* request, the station probably runs newer firmware with an encrypted BLE protocol, which isn't supported (see [Station firmware compatibility](#station-firmware-compatibility)).
- **No Telegram messages**: check the token and chat id, make sure you pressed **Start** in the bot chat, and make sure the network is 2.4 GHz.
- **The bot doesn't react to commands**: the bot only accepts commands from `TG_CHAT_ID`. Check the serial log for `message from unknown chat id`.
- **The station turns itself off**: the EB3A powers down when idle with no load. That isn't something this firmware can prevent, and you will get a "No connection to the station" alert after 5 minutes.

## Security notes

- The firmware uses `WiFiClientSecure::setInsecure()`, so the connection to `api.telegram.org` is encrypted but the server certificate **is not verified**. This keeps the firmware simple and avoids certificate expiry problems, but someone who controls your network could intercept the bot token. If that matters to you, pin the Telegram root CA with `setCACert()`.
- Anyone with the bot token can send messages *as* the bot, but commands are accepted only from `TG_CHAT_ID`.

## Disclaimer

This project isn't affiliated with or endorsed by BLUETTI. The BLE protocol was reverse-engineered by the community and may change in future firmware updates. Use at your own risk: switching outputs remotely can cut power to connected equipment.

## Acknowledgements

- [warhammerkid/bluetti_mqtt](https://github.com/warhammerkid/bluetti_mqtt) and the community, for documenting the Bluetti BLE/Modbus protocol.
- [NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino) and [ArduinoJson](https://arduinojson.org/).

## License

MIT — see [LICENSE](LICENSE).
