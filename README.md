# Open Deck

**Tab5 port:** Open Deck on the M5Stack Tab5 ([details](#m5stack-tab5)).

| | |
|---|---|
| ![Tab5 port: printer overview](docs/images/tab5-printers.jpg) | ![Tab5 port: screensaver](docs/images/tab5-saver.jpg) |

![Open Deck in its 3D-printed case](docs/images/open-deck.jpg)

**3D-printable case on MakerWorld: [Open Deck – a 3D printer dashboard](https://makerworld.com/en/models/3732889-open-deck-a-3d-printer-dashboard)** (assembly: [Case](#case-3d-printed))

**All your 3D printers at a glance on a 7" touchscreen.** Progress, time left, preview image, temperatures, filament, pause and stop, for Bambu Lab, Creality, Prusa and Klipper printers (incl. Snapmaker U1).

Open Deck runs **only in your own network**: no cloud, no account, no Raspberry Pi, no Home Assistant, no internet connection needed. One ESP32 display talks to the printers directly.

Hardware: **Waveshare ESP32-S3-Touch-LCD-7** (800×480 touch, ESP32-S3, 16 MB flash, 8 MB PSRAM). Install it from the browser in two minutes: **https://mateomodar.github.io/Open-Deck/**

**Tab5 port:** Open Deck also runs on the **M5Stack Tab5** (5" 1280×720 touch, ESP32-P4, optional NP-F550 battery): see [M5Stack Tab5](#m5stack-tab5).

![Printer overview](docs/screenshots/printers.png)

| | |
|---|---|
| ![Detail page](docs/screenshots/detail.png) | ![Screensaver clock](docs/screenshots/saver.png) |
| **Detail page:** temperatures, speed, fans, light, pause / stop | **Screensaver** with the status of every printer |
| ![All card states](docs/screenshots/printers-states.png) | ![Filament page](docs/screenshots/filament.png) |
| **Card states:** failed, idle, offline, wrong access code | **Filament:** all AMS slots of a printer |
| ![Look White](docs/screenshots/look-white.png) | ![Look Colorful](docs/screenshots/look-colorful.png) |
| **Look "White"** | **Look "Colorful"** |
| ![Look Prusa](docs/screenshots/look-prusa.png) | ![Own screensaver background](docs/screenshots/saver-photo.png) |
| **Look "Prusa"** | **Own screensaver background** from the SD card |
| ![Printer settings](docs/screenshots/printer-form.png) | |
| **Printer settings:** maker, connection, picture on the card | |

*Screenshots taken directly from the display (`tools/screenshot.py`).*

## Supported printers

| Maker | Models | Connection (local) | Status |
|---|---|---|---|
| **Bambu Lab** | X1 / X1C / X1E, P1P, P1S, P2S, A1, A1 mini, H2D, H2S, H3C | MQTT over TLS; serial number + LAN access code; found automatically | tested (P2S: same protocol as H2D / H2S, not tested on the printer yet) |
| **Creality** | K1 / K1C / K1 Max / K1 SE, K2 / K2 Pro / K2 Plus, Hi, Ender-3 V3 KE / Plus, SparkX i7 (Creality OS) | WebSocket on port 9999, preview over Moonraker (port 7125); only the IP address | tested on SparkX i7 |
| **Prusa** | MK4 / MK4S, MK3.9 / MK3.5, XL, MINI+, Core One (PrusaLink) | PrusaLink HTTP API, user `maker` + password from the printer menu (or an API key) | **beta, untested** |
| **Klipper** | any Klipper printer with Moonraker: Snapmaker U1, Voron, RatRig, Sovol, self-built … | Moonraker HTTP API on port 7125 (or 80); only the IP address, API key only if Moonraker asks for a login | **beta, untested** |

**Prusa owners wanted:** the Prusa support is written from the official PrusaLink API but has not been tested on a printer yet. If you can help, see [docs/prusa-beta-testers.md](docs/prusa-beta-testers.md). The **MK3S / MK3S+** has no network of its own; with a Raspberry Pi and PrusaLink, older PrusaLink versions only offer the older API, which Open Deck does not support yet.

**Klipper and Snapmaker U1 owners wanted:** the Klipper support is written from the standard Moonraker API, which the U1 runs as well. If you can help, see [docs/snapmaker-u1-beta-testers.md](docs/snapmaker-u1-beta-testers.md). Choose **"Klipper / U1"** as the maker. The Snapmaker 2.0 (A150 / A250 / A350), J1 and Artisan use other, undocumented protocols and are not supported.

## Features

**Overview**
- Up to **8 printers** as cards, 4 per row, scroll for more. Hold the 6 dots on a card and drag it to change the order.
- The **card edge color** shows the state: green printing / preparing, yellow paused, red failed, blue finished, white idle, orange wrong access code, no edge offline.
- **Progress ring** with the **preview image** of the model (in color), time left and finish time. The image is cut to the printed parts; parts about as dark (or light) as the card get a soft glow behind them, so black prints stay visible.
- Buttons right on the card: **Resume**, **Dismiss** (finished / failed), **Edit printer** (wrong access code).
- A **drawing of the printer** when it is idle, one per model (Bambu Lab, Creality, Prusa, Snapmaker U1, generic Klipper) or a fun one (Open Deck logo, smiley). Chosen automatically from the model, or by hand.

**Details and control**
- Detail page: nozzle, bed and chamber temperature, fans, print speed (4 steps), light, pause / resume / stop.
- Loaded filament colors; **Filament page** with all AMS slots of a printer.
- **Camera snapshot** for printers with a snapshot camera (Bambu A1 / P1, Creality K1 series, Prusa with a camera on PrusaLink, Klipper webcams that offer a JPEG snapshot).
- **History** of finished and failed prints with **statistics**: number of prints, success rate, print time, per printer.

**Display**
- **4 looks:** Bambu Lab (dark, green), White, Prusa (dark, orange), Colorful.
- **Screensaver clock** when nothing is printing: large seven-segment digits, glowing particles, date, one pill per printer. **Tap the moon** in the top bar to switch the automatic start on or off (dim moon = off; on goes back to the last time chosen in the settings); **hold it** to start the screensaver right away.
- **Brightness** (100–40 %) and **night mode** (darker, or screen off and tap to wake) for a time window.
- Text fields with cursor, tap to place it; names start with a capital letter like on a phone.

**SD card (optional, FAT32)**
- **Own screensaver backgrounds:** put JPG files into `/backgrounds` on the card and pick one (or "Random") in Settings → SD card.
- **Preview images are kept on the card:** after a restart they do not have to be downloaded from the printer again.
- **Automatic backup** of printers and settings (`/opendeck/backup.json`), **Restore** in the settings. If a printer is missing on the display but in the backup, Open Deck asks at start whether to restore it.

**Setup and updates**
- Everything is set up on the touchscreen: WiFi with on-screen keyboard, printers via network search or manual entry.
- **Web installer** for the first install and updates, **firmware updates over WiFi** (OTA).
- **Test mode** in the settings: 8 sample printers that step through every state.

## What you need

- **Waveshare ESP32-S3-Touch-LCD-7** and a USB-C **data** cable (port labelled **UART**), or an **M5Stack Tab5** (see [M5Stack Tab5](#m5stack-tab5)).
- Chrome or Edge on a computer (for the web installer).
- Optional: a microSD card (FAT32) for backgrounds, preview cache and backups.
- Per printer:

  | Maker | You need |
  |---|---|
  | Bambu Lab | serial number and **LAN access code** (printer screen → Settings → Network / WLAN). LAN Only mode is not needed. |
  | Creality | the **IP address** (printer screen → Settings → Network) |
  | Prusa | IP address, PrusaLink user `maker` and the **password** (printer → Settings → Network → PrusaLink) |
  | Klipper / Snapmaker U1 | the **IP address** (the one you open Mainsail / Fluidd with; U1: printer screen → network settings) |

  Printer and display must be in the same network.

## Case (3D printed)

The case is on MakerWorld: **[Open Deck – a 3D printer dashboard](https://makerworld.com/en/models/3732889-open-deck-a-3d-printer-dashboard)**.

**Printed parts:** Front Frame, Front Bezel, PCB Box, Foot Left, Foot Right, Button Boot, Button Reset, Switch Slider.

**Hardware:** 10 × Ruthex M3 × 5.7 heat inserts, 14 × M3 × 8 countersunk screws (ISO 10642 / DIN 7991). No heat inserts? A version without heat inserts will follow on MakerWorld.

**Assembly**

1. Print all parts.
2. **Heat inserts:** press the 10 inserts into the Front Bezel and the two feet with a soldering iron (approx. 220–250 °C). Keep them straight and flush.
3. **Legs:** screw the left and right foot to the Front Frame.
4. **Screen:** place the display into the Front Frame from the front.
5. **Buttons and slider:** put the BOOT and RESET buttons and the switch slider into the PCB Box.
6. **PCB Box:** slide it slowly onto the back of the display until it sits in the correct position. The buttons and slider must line up with the switches on the board.
7. **Test:** press both buttons and move the slider. You should feel each one click. Only then screw the PCB Box in place.
8. **Front:** put the Front Bezel on and screw it in from the back.

## Install

### From the browser (easiest)

1. Open **https://mateomodar.github.io/Open-Deck/** in Chrome or Edge.
2. Connect the display with the **UART** USB-C port, click **Connect & install** and choose the serial port.
3. First install: choose **erase**. Update: leave erase off, WiFi and printers stay.

If no port shows up, install the [CH343 USB driver](https://www.wch-ic.com/downloads/CH343SER_ZIP.html).

### Build it yourself (PlatformIO)

1. Clone this repository and open it in VS Code with PlatformIO (or use PlatformIO Core; Git must be installed).
2. Connect the display to the **UART** port and run `pio run -t upload`.

The first build rebuilds ESP-IDF with display-optimized settings and takes **10–20 minutes**; later builds take under a minute.

For the M5Stack Tab5: `pio run -e tab5 -t upload` (see [M5Stack Tab5](#m5stack-tab5)).

**Windows:** some ESP-IDF paths are very long. If the build fails with path errors, run `setx PLATFORMIO_CORE_DIR C:\pio\core`, open a new terminal and build again. Keep the project out of cloud-synced folders (OneDrive, Nextcloud): `.pio/` gets several GB big.

## M5Stack Tab5

The same interface on the **M5Stack Tab5** (ESP32-P4, 5" 1280×720 IPS, WiFi through the built-in ESP32-C6), drawn 1.5 times larger. Differences to the 7" board:

- **Battery** in the top bar when an NP-F550 is inserted: level, a bolt while charging, a USB symbol when the Tab5 runs without a battery. On USB power the battery is kept at 70–80 % (see [M5Stack Tab5](#m5stack-tab5)).
- **Brightness** dims the backlight itself (the 7" board can only switch it on and off).
- **Main loop watch:** if the main loop stops for 20 s (screen frozen, no answer on USB), the Tab5 restarts by itself; the next start prints what the loop was doing ("Last stop of the main loop: ..."), and the serial command `stall` shows it until power-off. A display transfer whose "done" interrupt does not come within 200 ms is drawn by the CPU instead and counted (`stall`).
- **Whole 16-row bands:** the picture is turned by 90° with the PPA (the P4's 2D unit). On chips before rev 3 the PPA works in 16 × 16 pixel blocks and stops for good on some strips that are 6 or 7 rows high: no "done" interrupt, and no further transfers until a restart. Measured with `ppastress`: such strips crossing a multiple of 16 rows stopped the PPA within 1–52 transfers (12 of 12 tries), inside one 16-row band once in ~25,000; all other heights 1–24 never (~5,400–8,900 transfers each), and no stop in 871,477 transfers of random strips without heights 6 and 7. Without countermeasure this stopped the main loop about once in 200,000 transfers (30-minute screensaver test). Open Deck therefore redraws whole 16-row bands only (strips of 16, 32 or 48 rows); strips of 6 or 7 rows that still come are drawn by the CPU. Should the PPA stop anyway, the CPU turns the picture until the next restart (full-screen redraw 153 ms instead of 52 ms).
- **USB serial port open = slower drawing:** while a program on the computer keeps the Tab5's USB serial port open, the computer asks for data about 100,000 times a second and the Arduino USB driver takes an interrupt each time: ~29 % of the CPU core that runs the interface (measured). The screensaver then runs its main loop ~17 times a second instead of 60–75 with the port closed. Measure speed with the port closed.
- No web installer: build and upload with PlatformIO.
- **Stand**:  Please refer: https://makerworld.com/ja/models/3750539-simple-stand-for-m5stack-tab5-with-np-f550-battery#profileId-4315406 

| | |
|---|---|
| ![Tab5 printer overview](docs/screenshots/tab5-printers.png) | **Printer overview** on the Tab5 (test mode) |
| ![Tab5 detail page](docs/screenshots/tab5-detail.png) | **Detail page** on the Tab5 (test mode) |
| ![Tab5 screensaver](docs/screenshots/tab5-saver.png) | **Screensaver** on the Tab5 (test mode): seven-segment clock, one pill per printer |

**Install**

1. Optional: save the factory firmware first, it is overwritten: `esptool --port <port> read-flash 0 0x1000000 tab5-factory.bin` (16 MB).
2. Connect the Tab5's USB-C port and run `pio run -e tab5 -t upload` (`-e tab5-demo`: test mode with 8 sample printers).

Tested on a Tab5 with an ESP32-P4 **rev v1.0** (board `m5stack-tab5-p4`, build for chips before rev 3) with Bambu Lab X1C and A1 mini, and a Snapmaker U1 (Klipper; status and preview image). The panel type (ILI9881C, ST7121 or ST7123) is detected by M5GFX. Not tested on the Tab5 yet: SD card, camera snapshots, Creality and Prusa printers, other Klipper printers.

**Power:** connect a USB-C power supply directly. Through a USB hub port the Tab5 restarted ("Last reset: brownout") without a battery, and did not charge the battery.

**Battery runtime** on an NP-F550 labelled 2200 mAh (15.8 Wh at 7.2 V). Measured with the serial command `powertest` (battery current from the Tab5's INA226, not calibrated; two Bambu Lab printers connected, not printing). Runtime assumes 80–90 % of the label capacity is usable.

| State | Power | Runtime |
|---|---|---|
| Overview, brightness 100 % | 2.18 W | 5.8–6.5 h |
| Overview, brightness 70 % | 1.42 W | 8.9–10.0 h |
| Overview, brightness 40 % | 1.17 W | 10.9–12.2 h |
| Screensaver, brightness 100 % | 2.30 W | 5.5–6.2 h |
| Screen off (night mode) | 0.78 W | 16.2–18.2 h |

**Charge limit:** on USB power Open Deck keeps the battery between 70 and 80 %. A Li-ion battery loses capacity faster when it is kept full, more so when it is warm (estimate in [Battery University BU-808](https://batteryuniversity.com/article/bu-808-how-to-prolong-lithium-based-batteries): after one year at 25 °C about 96 % of the capacity is left when stored at 40 %, about 80 % when stored full). On its own the Tab5's charger (IP2326) charges to 8.4 V and starts again below 8.0 V, so a Tab5 left on USB keeps its battery at about 80–100 %. Open Deck switches the charger off at 80 % and on again at 70 %. The Tab5 keeps running from USB: its supply does not pass through the charger, and while the charger is off the battery current reads 0 mA (measured on a USB-C port of a Mac). While charging the battery voltage reads high, so every 3 minutes of charging (every minute from 75 %) the charger is switched off for 20 s and the level is read; the top bar keeps the last reading meanwhile. After a long charge the voltage keeps falling for minutes, so a reading of 80 % is taken again after 5 minutes with the charger off before the charge stops (measured: 20 s after the stop the voltage was 41 mV above the settled value, about 3 %; after 5 minutes 8 mV). The levels are estimated from the voltage. Starting at 80 %, the runtime on battery is about 80 % of the table above (calculated).

Without a battery the charger holds about 8.4 V, like a full battery, so Open Deck switches charging off for 80 ms (at most every 30 s) to tell the two apart.

## First start

1. Choose your WiFi and enter the password.
2. **Settings → Add Printer.** Bambu Lab printers in your network are listed right away; Creality, Prusa and Klipper printers are searched too (this takes longer). Tap a printer, or use **Enter manually**: choose the maker, then fill in the fields.
3. Optional in the settings: dashboard name, time zone, screensaver, look, brightness, night mode.

All settings are stored on the display (and on the SD card, if one is inserted).

### Preview image

- **Bambu Lab:** the image is read from the print file on the printer, so the printer must keep the file: printers with SD card / USB stick usually do; for **H2D / H2S** insert a USB stick and enable **"Store sent files on external storage"**.
- **Creality:** read from the G-code over Moonraker (port 7125).
- **Prusa:** the thumbnail from PrusaLink.
- **Klipper / Snapmaker U1:** the slicer's thumbnail from Moonraker (or from the G-code, like Creality).

Without a stored file the card shows ring and time, but no picture.

## SD card

Format the card as **FAT32** and insert it before switching the display on. Open Deck creates these folders:

| Folder / file | Content |
|---|---|
| `/backgrounds/` | your screensaver backgrounds: **JPG** (baseline, not progressive), any size; they are scaled to fill the screen and darkened a little so the clock stays readable |
| `/opendeck/cache/` | preview images of print jobs (the newest 60; "Clear previews" in the settings deletes them) |
| `/opendeck/backup.json` | backup of printers and settings, updated automatically a few seconds after a change |

**The backup file contains your WiFi password and the printers' access codes / passwords in plain text.** Keep the card at home, and don't share the file.

## Updates over WiFi

After the first install the display appears in the network as `open-deck`: `pio run -t upload --upload-port open-deck.local`. To protect updates, set `OTA_PASSWORD` in `src/config.h` before building.

## Troubleshooting

- **Serial log:** connect USB and open a serial monitor at 115200 baud (`pio device monitor`). Every start prints why the display started (power on, crash, watchdog …) and the stored printers.
- **Printer offline:** check the IP address (it can change with DHCP; Bambu Lab printers are followed automatically), and that printer and display are in the same network.
- **"Wrong code":** Bambu access code or PrusaLink password is wrong (Klipper: Moonraker wants a login, enter an API key); tap **Edit printer** on the card.
- **Tab5 log says "Last stop of the main loop":** the main loop watch restarted the Tab5. Please report the whole line (it names what the loop was doing and which task held the shared lock).
- **Tab5 restarts, the log says "Last reset: brownout":** the power supply is too weak (for example a USB hub port); see [M5Stack Tab5](#m5stack-tab5).
- **Camera:** printers that only stream video (Bambu X1 / H2, Creality K2 / SparkX) are not supported; decoding video is too heavy for the display.

## Settings at build time (`src/config.h`)

| Setting | Meaning |
|---|---|
| `OTA_HOSTNAME` | network name for updates |
| `OTA_PASSWORD` | optional update password |
| `DEFAULT_TZ` | time zone at first start: `JST-9` (Japan) in this fork; changeable in the settings |
| `MAX_PRINTERS` | 8 |
| `DEFAULT_APP_NAME` | name in the top bar (changeable in the settings) |
| `DEBUG_MQTT` | 1 = print every printer report to the serial monitor |

The file holds no personal data: WiFi and printers are entered on the touchscreen.

## For developers

### Project layout

| Path | Content |
|---|---|
| `src/board.cpp` | 7" board: RGB panel driver (double frame buffer, bounce buffers), GT911 touch, CH422G IO expander |
| `src/board.h` | board selection, screen size, `S()` (lengths of the 800×480 layout in screen pixels: ×1.5 on the Tab5) |
| `src/board_tab5.cpp` | M5Stack Tab5: display through M5GFX with rotation by the PPA, touch, backlight, battery, charge limit |
| `src/powertest.cpp` | Tab5: power measurement on battery (serial `powertest` / `powerlog`) |
| `src/loop_watch.cpp` | Tab5: restarts the board when the main loop stops, and reports where it stopped |
| `src/net.cpp` | WiFi, Bambu Lab search (SSDP), MQTT over TLS, status parsing, commands |
| `src/creality.cpp` | Creality OS driver (WebSocket) |
| `src/prusa.cpp`, `src/http_util.cpp` | PrusaLink driver; small HTTP client with Digest login |
| `src/moonraker.cpp` | Klipper / Snapmaker U1 driver (Moonraker HTTP API) |
| `src/discover.cpp` | network search for Creality / Prusa / Klipper |
| `src/thumb.cpp` | preview images (Bambu FTPS + 3MF, Creality G-code, PrusaLink, Moonraker), SD cache |
| `src/camera.cpp` | camera snapshots |
| `src/storage.cpp`, `src/backup.cpp`, `src/sdcard.cpp` | settings in NVS flash, SD backup, SD card |
| `src/ui_*.cpp`, `src/saver.cpp`, `src/ui_theme.cpp` | user interface, screensaver, looks |
| `src/printer_art.cpp` | drawn printer pictures and icons |
| `src/serial_cmd.cpp`, `tools/screenshot.py` | USB commands and screenshots (testing, documentation) |
| `web/`, `.github/workflows/build.yml` | web installer; GitHub build and release |
| `include/lv_conf.h`, `platformio.ini` | LVGL and build settings (incl. ESP-IDF tuning) |

### Screenshots and USB commands

With the display on USB (close any serial monitor first):

```
pip install pyserial
python tools/screenshot.py COM8 overview.png
python tools/screenshot.py COM8 detail.png "detail 0"
```

Commands that can run before the picture is taken, or in any serial monitor:
- `tab 0`–`tab 3`, `detail N`, `filament N`, `edit N`, `add`, `name`, `saver`, `close`, `scroll Y`
- `tap X Y` (simulated touch), `mem` (memory and stack)
- test mode: `demo 1|0`, `docs 1` (plain top bar), `hold N` (fixed sample states)
- `thumb N` (preview image as hex lines), `set tz JST-9` (time zone)
- `stall` (main loop watch: display transfer counters, last stop of the main loop), `bench` (10 full-screen redraws: time per redraw)
- Tab5 tests: `xferlose` (ignore the next "transfer done" interrupt: the wait gives up after 200 ms and the CPU draws the strip), `stalltest` (stop the main loop: the watch restarts the Tab5 after 20 s), `ppa 0|1` (rotate with the CPU instead of the PPA), `ppastress S [H [P]]` (S seconds of PPA transfers of random strips, H rows high if given; P: 0 anywhere, 1 crossing a multiple of 16 rows, 2 inside one 16-row band, 3 whole 16-row bands, 4 any height but 6 and 7. The first transfer that does not finish is reported with the 2D-DMA and PPA registers, then the Tab5 restarts: `ppastress 4 6 1` shows the PPA stop within seconds)
- Tab5: `power` (battery voltage, current, level), `charge` (charge limit: state, last level reading; `charge on|off` switches the charger by hand, `charge auto` back to the limit, `charge limit S T` other stop / start levels until restart), `probe` (charging off for 1 s: is a battery there?), `powertest` / `powerlog` (power measurement on battery, ~8 minutes; the last step switches the screen off for 90 s)

On the Tab5 the port is the ESP32-P4's own USB (Serial/JTAG, e.g. `/dev/cu.usbmodem…`); `tools/screenshot.py` keeps DTR high there, because DTR low with RTS falling resets the chip. Its pictures are 1280×720.
- `theme N`, `set bright|nmode|nfrom|nto|sbg …`, `backup`

The full list is at the top of `src/serial_cmd.cpp`. Pictures are stretched to 862×480 because the panel's pixels are not square.

### Releases

Every push to `main` builds the firmware on GitHub and updates the web installer. For a new version: raise `FW_VERSION` in `src/config.h`, commit, push, then create a tag like `v0.3.1` (push it, or create it with **Draft a new release** on GitHub). The tag creates a GitHub release with `firmware.factory.bin` (complete image) and `firmware.bin` (update only). One-time setup: repository **Settings → Pages → Source: GitHub Actions**.

## License

Open Deck is free for **noncommercial use** under the [PolyForm Noncommercial License 1.0.0](LICENSE.md): personal use, hobby projects, research, schools and nonprofit organizations. You may build it, change it and share it, as long as it is not for commercial purposes and the license notice is kept. Selling it, or using it in a commercial product or service, needs separate permission from the author.

Third-party parts keep their own licenses:

- Fonts: Inter, SIL Open Font License 1.1 (`licenses/Inter-OFL.txt`); DSEG7 Classic by keshikan (screensaver clock), SIL Open Font License 1.1 (`licenses/DSEG-OFL.txt`).
- Icons: Google Material Icons, Apache License 2.0 (`licenses/MaterialIcons-Apache-2.0.txt`).
- Libraries (downloaded at build time): LVGL (MIT), ArduinoJson (MIT).
- Web installer: ESP Web Tools (Apache License 2.0), loaded from a CDN.

Open Deck is an independent project and is not affiliated with or endorsed by Bambu Lab, Creality, Prusa Research or Snapmaker. All product names are trademarks of their owners.
