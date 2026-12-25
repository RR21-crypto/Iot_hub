# WiFi Motion Sensing on an ESP32-S3 (no camera, no PIR sensor)

The board notices movement near it by listening to its own WiFi signal. The only hardware is
the **Waveshare ESP32-S3-Touch-LCD-4** and a normal router. This branch adds the **Motion** app to
the [IoT Hub base](https://github.com/RR21-crypto/Iot_hub).

| | |
|---|---|
| <img src="docs/screenshots/motion_clear.png" width="320" alt="Motion app: no motion"> | <img src="docs/screenshots/motion_detected.jpg" width="320" alt="The board showing MOTION DETECTED"> |
| Still (screenshot) | A hand waving next to the board (photo) |

## Try it

You need the board (revision **V3.0**), a 2.4 GHz WiFi network and
[ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/).

1. Get this branch, build and flash:
   ```
   git clone -b add_wifi_sense https://github.com/RR21-crypto/Iot_hub.git
   cd Iot_hub
   idf.py build flash monitor
   ```
2. On the board: **Settings > WiFi > Scan**, pick your network.
3. Open **Motion** and press **Calibrate**. Leave the room within 10 seconds and stay out for 10 more
   while the board learns what the still room looks like.
4. Come back and move between the board and the router. The banner turns red.

If it reacts too little, somebody probably moved during the calibration (the limit is then too
high): calibrate again. Calibrate again too after moving the board or the router.

## How it works

1. The board pings the router about 50 times per second.
2. For every reply the WiFi chip reports the **CSI** (Channel State Information): how strongly each
   of the 64 subcarriers arrived. Walls, furniture and people all shape this pattern.
3. Each pattern is divided by its own average, because the receiver changes its gain all the time.
4. The **level** is how much the pattern varied during the last second (average standard deviation
   of the subcarriers, in percent). Still room: low and flat. Somebody moves: it jumps.
5. Calibration measures the still room and puts the **limit** above it: the largest of
   mean + 4 standard deviations, 1.2 x the highest level seen, and 1 %.
6. Three levels in a row above the limit (0.3 s) = motion. 1.5 s well below it = clear.

The code is in `main/services/sense_svc.c` (measuring) and `main/apps/sense/sense_app.c` (screen).
`python tools/board.py cmd sense` prints the current values while the app is open.

## What it cannot do

- It detects **movement**, not people as such: a pet or a fan can trigger it too.
- It cannot tell who or where somebody is, and somebody sitting perfectly still is not seen.
- Tested so far by waving a hand near the board; range across a room is not measured yet.
- Results depend on the room and on where the router is. It is an experiment, not a security alarm.
- It measures only while the Motion app is open.

---

# The base: IoT Hub (Anna Hub)

A smartphone-style UI base for the **Waveshare ESP32-S3-Touch-LCD-4** (480×480 touch screen),
built with **ESP-IDF v6.1** and **LVGL 9.5**. It is meant as the starting point for IoT projects:
apps, background services and an event-driven state machine are kept apart, so a new project only
adds its own apps and services and gets WiFi, time, OTA updates, Bluetooth and a USB test console
for free.

**Built on this base:** [Tani Santuy](https://github.com/RR21-crypto/tani-santuy-esp32), a
pixel-art farm life game with a village, shops, villagers and mini games running at 30+ fps.

## Use it as a base

1. Press **Use this template** on GitHub (or clone it) and rename the project in the top-level
   `CMakeLists.txt`.
2. Keep the services you need (`main/services/`), remove the sample apps you don't need from
   `main/core/app_registry.c` and `main/CMakeLists.txt`.
3. Add your own apps (see [Adding an app](#adding-an-app)) and services (a task that does the slow
   work and posts an event to the state machine with `app_sm_post()`).

## Features

- **Home screen** with app icons, **status bar** (clock, WiFi, Bluetooth) and a **quick panel**
  (tap or swipe down on the status bar) with WiFi and Bluetooth toggles
- **Apps**
  - **Gallery**: JPG photos and animated GIFs from flash, swipe to browse
  - **Clock**: clock, stopwatch with laps, countdown timer
  - **Notes**: write notes with the on-screen keyboard, kept across reboots and re-flashing
  - **Weather**: current weather + 3-day forecast ([Open-Meteo](https://open-meteo.com), no API key),
    automatic location (IP based) or city search
  - **Motion**: movement detection with WiFi signals (see above)
  - **Settings**: WiFi setup, firmware update, I2C device scan, memory/storage info, FPS overlay
- **WiFi** setup on the screen; time synced over NTP and kept in the on-board RTC (PCF85063)
- **Firmware update over WiFi (OTA)** from a web browser, protected by a 4-digit code shown on
  the screen, with automatic rollback if the new firmware does not start
- **Bluetooth Low Energy**: the board shows up as "Anna Hub"; read its info or send text to the
  screen from a phone (e.g. with nRF Connect)

## Hardware

- Waveshare ESP32-S3-Touch-LCD-4, **board revision V3.0** (TCA9554 IO expander at I2C 0x20).
  V4.0 boards use a different IO expander and need Waveshare's newer BSP.
- ESP32-S3 with 16 MB flash and 8 MB octal PSRAM
- ST7701 480×480 RGB panel, GT911 touch, PCF85063 RTC

## Build and flash

1. Install [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/).
2. Build and flash with a USB cable (the first flash must be by cable):
   ```
   idf.py set-target esp32s3
   idf.py build flash monitor
   ```
3. On the board: **Settings > WiFi > Scan**, pick your network and enter the password (2.4 GHz only).

### Updating over WiFi

1. Bump `PROJECT_VER` in the top-level `CMakeLists.txt` and run `idf.py build`.
2. Open the address shown in **Settings > Firmware update** (e.g. `http://192.168.1.x/`) from a
   computer on the same network.
3. Choose `build/anna_display.bin`, type the 4-digit code from the screen and press **Upload**.

OTA updates the program only. Gallery pictures are written by a cable flash.

### Dev console (testing from a computer)

With the board on USB, `tools/board.py` takes screenshots and taps the screen through the USB serial
console (close any serial monitor first), so apps can be tested by scripts:
```
python tools/board.py shot screen.png        # screenshot as PNG
python tools/board.py tap 240 300            # touch the screen
python tools/board.py swipe 80 330 140 330 150 1000   # drag, then hold 1 s
python tools/board.py open Clock             # open an app by name
python tools/board.py cmd mem                # memory use
```
Run `python tools/board.py cmd help` for the full list. Apps can add their own commands with
`dev_console_register()`. The port is COM3 by default (`--port` or the `BOARD_PORT` environment
variable to change it).

## Project layout

```
main/
  main.c, main.h        boot sequence and app-wide settings (time zone, default weather city...)
  core/                 app_sm: event-driven, table-based state machine; app_registry: list of apps
  ui/                   theme, status bar, quick panel, home screen, toasts
  apps/<name>/          one folder per app
  services/             storage, time, WiFi, OTA, weather, Bluetooth (each runs on its own,
                        reports to the state machine with app_sm_post())
  i2c/, rtc/, assets/   I2C scanner, RTC helpers, generated weather icons
components/
  esp32_s3_touch_lcd_4/ Waveshare BSP 1.1.0 (V3.0 board), patched for ESP-IDF v6
  pcf85063/             RTC driver
data/gallery/           your photos/GIFs (not in git, see the README there)
tools/                  image conversion and icon generation scripts (Python + Pillow)
```

### Adding an app

1. Create `main/apps/<name>/<name>_app.c/.h` defining a `const app_desc_t <name>_app`
   (name, icon, `create`, and optionally `destroy`, `on_tick`, `on_event`).
2. Add it to the `apps[]` table in `main/core/app_registry.c`.
3. Add the `.c` file to `main/CMakeLists.txt`.

App callbacks run with the display lock held, so they can use LVGL directly. Long work (network,
sensors) belongs in a service task that posts an event when it is done.

## Flash layout

| Partition | Size | Content |
|---|---|---|
| ota_0 / ota_1 | 3 MB each | firmware (two slots for OTA) |
| gallery | 6 MB | SPIFFS image built from `data/gallery` |
| user | ~4 MB | SPIFFS for notes, never overwritten by flashing |

## Notes

- The SD card slot cannot be used: its pins are shared with the LCD in this BSP.
- The ESP32-S3 has Bluetooth Low Energy only (no Classic Bluetooth / file sharing to phones).
- If WiFi works but the board cannot be reached from a laptop, check that both are on the same
  access point (some WiFi extenders isolate clients).

## Licenses

The Waveshare BSP in `components/esp32_s3_touch_lcd_4` keeps its own license (see the LICENSE file
in that folder). ESP-IDF, LVGL and the managed components are under their respective licenses.
