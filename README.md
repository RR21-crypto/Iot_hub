# IoT Hub (Anna Hub)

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

### Updating over WiFi (Signed OTA)

1. Bump `PROJECT_VER` in the top-level `CMakeLists.txt` and build the firmware.
2. Sign `anna_display.bin` with your offline ECDSA P-256 private key:
   ```
   python tools/sign_ota.py build/anna_display.bin anna_display.aota --key /path/to/anna_ota_priv.pem
   ```
3. Open the address shown in **Settings > Update firmware** (e.g. `http://192.168.1.x/`) from a
   computer on the same network.
4. Choose the signed `.aota` package, type the 4-digit code from the screen and press **Upload**.

The board verifies the board ID, SHA-256, and ECDSA P-256 signature before switching boot slots,
and rolls back automatically if the new firmware fails health checks. Signed `.aota` packages can
also be installed from `/sdcard/anna/firmware/`.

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

## Flash layout (16 MB)

| Partition | Size | Content |
|---|---|---|
| `nvs` | 64 KB | WiFi, settings, BLE bonds, calibration |
| `ota_0` / `ota_1` | 4 MB each | firmware (two A/B slots for signed OTA + rollback) |
| `assets` | 4 MB | LittleFS for built-in wallpapers, icons, and fallback assets |
| `user` | 3.75 MB | LittleFS for notes and active profiles (protected against silent wipe) |
| `coredump` | 128 KB | ELF crash core dump storage |

## Notes

- **MicroSD (V3.0):** supported via 1-bit SDMMC (`CLK=GPIO2`, `CMD=GPIO1`, `D0=GPIO4`; `EXIO4/P3`
  left pulled high) after display init locks ST7701 SPI commands. FAT32 cards only; gallery photos
  are read from `/sdcard/anna/gallery/` when mounted.
- The ESP32-S3 has Bluetooth Low Energy only (no Classic Bluetooth / file sharing to phones).
- Backlight on V3.0 is on/off only (`EXIO2/P1`); the onboard buzzer (`EXIO6/P5`) is muted by default.
- If WiFi works but the board cannot be reached from a laptop, check that both are on the same
  access point (some WiFi extenders isolate clients).

## Licenses

The Waveshare BSP in `components/esp32_s3_touch_lcd_4` keeps its own license (see the LICENSE file
in that folder). ESP-IDF, LVGL and the managed components are under their respective licenses.
