# IOT_hub

A smartphone-style UI template for the **Waveshare ESP32-S3-Touch-LCD-4** (480×480 touch screen),
built with **ESP-IDF v6.1** and **LVGL 9.5**. Meant as a base for future IoT projects: apps, services
and a state machine are separated so new features can be added without touching the rest.

## Features

- **Home screen** with app icons, **status bar** (clock, WiFi, Bluetooth) and a **quick panel**
  (tap or swipe down on the status bar) with WiFi and Bluetooth toggles
- **Apps**
  - **Gallery**: JPG photos and animated GIFs from flash, swipe to browse
  - **Clock**: clock, stopwatch with laps, countdown timer
  - **Notes**: write notes with the on-screen keyboard, kept across reboots and re-flashing
  - **Weather**: current weather + 3-day forecast ([Open-Meteo](https://open-meteo.com), no API key),
    automatic location (IP based) or city search
  - **Settings**: WiFi setup, firmware update, I2C device scan, memory/storage info, FPS overlay
  - **Games**: a menu of games. First game: **Tani Santuy**, a small farm sim (dig, plant, water,
    harvest, ship, buy seeds and tool upgrades) in the village of Desa Polos: nine screens joined
    at their edges (farm, lane, town crossroads with traffic, alun-alun, beach, village hall,
    river, ranch, mine), with villagers who walk around and talk, animals and cars. Five shops
    can be entered (minimarket, hardware store, pharmacy, warung, farm shop): the shopkeeper talks
    with a big visual-novel style portrait, then sells seeds, tools, meals, jamu or snacks.
    Digging and watering cost stamina; food and jamu give it back. Some villagers challenge you
    to a mini game against a simple bot: tic-tac-toe, ular tangga (snakes and ladders) or catur
    (chess with all the rules and an alpha-beta bot); the first win of the day against each of
    them pays coins. Fast time
    (1 day = 4 minutes) or real time, day/night lighting with lit windows, rain that follows the
    real weather, floating joystick + A button or tap-to-walk. The A button picks the right tool
    by itself (dig, plant, water, pick); the other tools are in a bag button. Progress saved in NVS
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
console (close any serial monitor first):
```
python tools/board.py shot screen.png        # screenshot as PNG
python tools/board.py tap 240 300            # touch the screen
python tools/board.py swipe 80 330 140 330 150 1000   # drag, then hold 1 s
python tools/board.py open Games             # open an app by name
python tools/board.py cmd fps 2000           # frame statistics
python tools/board.py cmd farm state         # game commands (while the game is open)
```
Run `python tools/board.py cmd help` for the full list. The port is COM3 by default (`--port` or
the `BOARD_PORT` environment variable to change it).

### Windows Smart App Control

If Windows blocks `xtensa-esp32s3-elf-objdump.exe` during the build ("An Application Control policy
has blocked this file"), point CMake at the Python stand-in in `tools/`: in `build/CMakeCache.txt` set
`CMAKE_OBJDUMP:FILEPATH=<project>/tools/objdump_h.bat`. It is needed again after `idf.py fullclean`.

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
main/apps/games/        Games menu; one folder per game (farm/: rules, drawing, generated pixel art)
data/gallery/           your photos/GIFs (not in git, see the README there)
tools/                  board.py dev console client, image/icon/pixel-art generators (Python + Pillow)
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

The farm game's ground, trees, fences, buildings, townspeople and cars use the **Tiny Town**,
**Tiny Battle**, **Tiny Dungeon** and **RPG Urban** packs by [Kenney](https://www.kenney.nl) (CC0 / public domain; sheets and license
files in `tools/assets/kenney`). The farmer, crops, animals, icons and shop furniture are drawn in
`tools/make_farm_art.py`, the dialog portraits in `tools/farm_portraits.py`.
