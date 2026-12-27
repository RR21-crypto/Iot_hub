# IoT Hub (Anna Hub v2)

A smartphone-class OS & UI template for the **Waveshare ESP32-S3-Touch-LCD-4** (480×480 touch screen,
**no GPU**), built with **ESP-IDF v6.1** and **LVGL 9.5**. Apps, background services, and an
event-driven state machine are separated into clean one-way components, so new projects can drop in
self-registering apps and get Ridge frosted-glass UI, split pull-down Notification Shade & Control
Center, 60 fps Recent Apps, WiFi, BLE HID, MQTT, signed `.aota` OTA updates, MicroSD support, and a
USB test console out of the box.

**Built on this base:** [Tani Santuy](https://github.com/RR21-crypto/tani-santuy-esp32), a
pixel-art farm life game with a village, shops, villagers, and mini games (tic-tac-toe, ular tangga,
chess) running as a self-contained modular app (`components/app_games/`) at 30+ fps.

| | | |
|---|---|---|
| ![Home Day](docs/screenshots/home_day.png) | ![Home Night](docs/screenshots/home_night.png) | ![Drag-and-Drop Edit Mode](docs/screenshots/home_edit_dock.png) |
| Ridge frosted-glass Home (Day) | Night look (Day / Night / Auto) | Drag-and-drop Home & Dock editor |
| ![Notification Shade](docs/screenshots/notif_shade.png) | ![Control Center](docs/screenshots/control_center.png) | ![60 fps Recent Apps](docs/screenshots/recents.png) |
| Split pull-down Notification Shade | Control Center (WiFi, BLE, MicroSD) | 60 fps PSRAM Recent Apps carousel |
| ![Stream Deck](docs/screenshots/stream_deck.png) | ![Store Editions](docs/screenshots/store_editions.png) | ![Files MicroSD](docs/screenshots/files_sd.png) |
| Wireless Stream Deck (BLE + MQTT + PC stats) | 2-Tier Store & ECDSA signed OTA | Files explorer on 32 GB MicroSD |

## Use it as a base

1. Press **Use this template** on GitHub (or clone it) and rename the project in the top-level
   `CMakeLists.txt`.
2. Switch the built-in apps you don't need off in `idf.py menuconfig` (`CONFIG_ANNA_APP_*`), or delete
   their `components/app_<name>/` folder. Nothing else has to change.
3. Add your own apps (see [Adding an app](#adding-an-app)) and services (a worker task that posts
   events via `hub_events_post()`).

## Features (v2.2.0.0)

### Ridge UI & System Navigation
- **Baked Frosted-Glass Launcher & Drag-and-Drop Dock:** synchronous fast Ridge baking (zero
  flat-square flash), **Day / Night / Auto (18:00–06:00)** themes, direct 40 px horizontal page
  swipe, and long-press **Edit Mode** with floating drag ghost & NVS layout persistence (Settings
  stays protected in Dock).
- **Split Pull-Down Notification Shade & Control Center:**
  - **Top-left swipe down:** **Notification Shade** with a 12-item PSRAM history ring buffer,
    timestamps, unread status bar dot, tap to open the app, dismiss one or Clear All, and strip-only
    curtain animation.
  - **Top-right swipe down:** **Control Center** with WiFi, Bluetooth, MicroSD, Screen Off, Sound,
    and Night tiles (long-press tiles for expanded detail sheets with Settings jump).
- **HTTP & BLE Notification Bridge:** `POST /notify?title=...` with the `X-Anna-Pin` header (built-in web sender
  on `http://<ip>/`) and incoming BLE GATT messages pop in the Dynamic Island with a beep and record
  in the Notification Shade.
- **60 fps Recent Apps Carousel:** swipe up from the bottom and hold to switch apps horizontally
  (`~2.9 ms/frame` pre-rendered PSRAM cards) or swipe up to dismiss, with automatic privacy redaction
  for WiFi password entry.
- **Auto Screen Off & Game Mode Gestures:** configurable inactivity sleep (`Never / 1m / 5m / 15m`,
  persisted in NVS, tap to wake) and `gestures_set_game_mode(true)` for fullscreen games to prevent
  accidental bottom/side exits.
- **Fast On-Screen Keyboard:** Gboard-style layout with key-press popups, zero-rebuild Shift/Caps,
  tight dirty-rect invalidation, two-thumb typing, and edge gestures that never type a letter.

### Built-in Apps
- **Stream Deck:** wireless 3×2 glass deck with **BLE HID Keyboard + Consumer Media** shortcuts
  (persistent bonding), stateful **MQTT** IoT toggles with live amber active glow, live PC telemetry
  strip (CPU sparkline, RAM & temperature bars via `tools/pc_monitor.py`), long-press **Key Editor**
  (20 built-in presets), **Profile Manager** (up to 6 custom profiles, Rename, Delete, Export to and
  Import from SD, Reset Defaults), and in-app Setup.
- **Store (2-Tier):**
  - *Packs (Tier 1):* curated Stream Deck profile packs (added next to your own profiles) +
    `/sdcard/anna/packs/*.json` discovery with
    atomic writes and PSA Crypto **SHA-256** verification.
  - *Apps:* manage Home app visibility (`Hide` / `Restore`, persisted in NVS).
  - *Editions (Tier 2):* scan and install signed `.aota` firmware editions from `/sdcard/anna/firmware/`
    plus WiFi browser OTA status and PIN.
- **Files:** folder & file explorer for **MicroSD (`/sdcard`)**, internal **`/user`**, and read-only
  **`/assets`** — instant pre-decoded RGB565 JPEG & GIF viewer under SD I/O leases, text/JSON
  preview, `.aota` install, one-tap MicroSD Mount, and delete with confirmation.
- **Gallery:** fast pre-decoded RGB565 PSRAM photo grid (`.jpg`/`.jpeg`) and animated `.gif` viewer
  with direct horizontal swipe, preferring `/sdcard/anna/gallery/` and falling back to `/assets`.
- **Clock:** digital clock, stopwatch with laps, and countdown timer with optional buzzer alert.
- **Weather:** current weather + 3-day forecast ([Open-Meteo](https://open-meteo.com), no API key)
  with automatic IP location or city search.
- **Notes:** create and edit persistent notes stored in `/user` LittleFS.
- **Settings:** categorized pages for WiFi, Bluetooth (pairing window, paired devices), Date and time
  (time zone from the Weather city, or manual GMT-12 to GMT+14), Display & Sound (Appearance, Auto Screen Off, Sound,
  FPS/CPU overlay), Firmware Update, Storage & MicroSD, and Diagnostics (I2C scan, memory).

### Platform, Memory & Security
- **Measured Footprint (Waveshare ESP32-S3-Touch-LCD-4 V3.0):**
  - Firmware binary: **2.54 MB** in dual **4 MB** OTA slots (**39% free**).
  - Internal RAM: **~65.5 KB free** idle (`31.7 KB` largest DMA block), **~27.8 KB free** with
    **WiFi + BLE HID + 32 GB MicroSD @ 20 MHz** all active simultaneously, **0 B leak** on exit.
  - PSRAM: **~3.3 MB free** of 8 MB Octal PSRAM.
- **Signed OTA Updates & WiFi MicroSD Upload:** ECDSA P-256 signature + SHA-256 + board ID
  verification over WiFi browser upload (`POST /update`, 4-digit PIN with lockout) or offline MicroSD
  install, backed by automatic boot health rollback, plus multi-file WiFi MicroSD upload
  (`POST /sd-upload`) and remote notifications (`POST /notify`) on `http://<ip>/`.
- **WiFi + RTC + BLE Peripheral & HID:** 2.4 GHz WiFi setup (a wrong password goes back to
  the last working network), NTP sync to PCF85063 RTC, and NimBLE
  `Anna Hub` HID Keyboard/Media + Info/Message GATT (fully frees ~38 KB internal RAM when turned off).

## Hardware

- Waveshare ESP32-S3-Touch-LCD-4, **board revision V3.0** (TCA9554 IO expander at I2C `0x20`;
  backlight is hardware on/off via EXIO2). V4.0 boards use a different IO expander and need
  Waveshare's newer BSP.
- ESP32-S3 N16R8: 16 MB Flash, 8 MB Octal PSRAM
- ST7701 480×480 RGB565 LCD, GT911 capacitive touch, PCF85063 RTC, 1-bit MicroSD slot (20 MHz)

## Build and flash

1. Install [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/).
2. Build and flash over USB (first flash must be by cable):
   ```
   idf.py set-target esp32s3
   idf.py build flash monitor
   ```
   `sdkconfig` is generated from `sdkconfig.defaults` and is not tracked in git. Delete your local
   `sdkconfig` after pulling changes to `sdkconfig.defaults`.
3. On the board: **Settings > WiFi > Scan**, pick your 2.4 GHz network, and enter the password.

### Stream Deck PC Monitor (optional)

Publish live PC CPU, RAM, and temperature telemetry to `anna/pc/stats` over your MQTT broker:
```
pip install paho-mqtt psutil
python tools/pc_monitor.py --broker 192.168.1.x
```
Then set the same broker URI in **Stream Deck > Setup** (`mqtt://192.168.1.x:1883`).

### WiFi Browser Tools (OTA, MicroSD Upload, Notifications)

Open the address shown in **Settings > Update** or **Store > Editions** (e.g. `http://192.168.1.x/`)
from a phone or PC on the same network and enter the 4-digit PIN:
- **Send Notification:** pushes a message straight to the Dynamic Island and Notification Shade
  (also callable via `POST /notify?title=Phone` with the header `X-Anna-Pin: PIN`).
- **Upload to MicroSD:** uploads photos (`gallery`), Stream Deck packs (`packs`), or signed firmware
  editions (`firmware`) over WiFi without removing the MicroSD card.
- **Signed Firmware Update (`.aota`):** sign `build/anna_display.bin` with your offline ECDSA P-256
  key and upload over WiFi or copy to `/sdcard/anna/firmware/`:
  ```
  python tools/sign_ota.py build/anna_display.bin anna_display.aota --key /path/to/anna_ota_priv.pem
  ```

### Dev console (testing from a computer)

With the board on USB, `tools/board.py` captures screenshots and drives touch/commands over USB
Serial/JTAG (close any serial monitor first):
```
python tools/board.py shot screen.png                 # save screenshot as PNG
python tools/board.py tap 240 300                     # touch the screen
python tools/board.py swipe 100 10 100 280 200        # open Notification Shade
python tools/board.py swipe 380 10 380 280 200        # open Control Center
python tools/board.py open "Stream Deck"              # open an app by name
python tools/board.py cmd mem                         # check internal RAM & PSRAM
```
Run `python tools/board.py cmd help` for the full command list.

## Project layout

```
main/                        startup only (main.c, Kconfig.projbuild)
components/
  hub_core/                  navigation state machine, app registry, HUB_EVENTS bus, console dispatch
  hub_services/              WiFi, NTP/RTC, Weather, NimBLE BLE HID, MQTT, MicroSD, signed OTA, Store
  hub_ui/                    Ridge theme, launcher, status bar, island, Control Center, Notification Shade,
                             Recent Apps, keyboard, gestures, animations, PSRAM allocator
  hub_dev/                   USB serial console (screenshots, virtual touch, frame benchmarks)
  app_deck/                  Wireless Stream Deck (BLE HID + MQTT + Key Editor + Profile Manager)
  app_store/                 2-Tier Store (SHA-256 packs, Home app manager, signed .aota editions)
  app_files/                 MicroSD / /user / /assets explorer & fast RGB565 image viewer
  app_watch/                 Clock, stopwatch, and timer
  app_weather/               Current weather and 3-day forecast
  app_gallery/               Fast RGB565 photo & GIF viewer
  app_notes/                 Persistent notes editor
  app_settings/              Categorized system settings
  esp32_s3_touch_lcd_4/      Waveshare V3.0 board support package
  pcf85063/                  onboard RTC driver
tools/                       signing, asset generators, PC monitor, USB test harness
docs/screenshots/            real 480x480 hardware captures
```

Each layer depends only downward (`app_* -> hub_ui -> hub_services -> hub_core`).

## Adding an app

Create `components/app_<name>/` with three files — no edits to `main/`, `hub_core/`, `hub_services/`,
or `hub_ui/` are required:

1. `Kconfig` with `config ANNA_APP_<NAME>` (`bool`, `default y`).
2. `CMakeLists.txt` registering the sources with `WHOLE_ARCHIVE` (and `REQUIRES` outside `if(CONFIG_...)`).
3. `<name>_app.c` defining `static const app_desc_t` and calling `HUB_REGISTER_APP(<name>_app);`.

All app callbacks (`create`, `destroy`, `on_back`, `on_tick`, `on_event`) run with the display lock
held. `destroy()` must free any non-LVGL memory (PSRAM buffers, timers, cancelled async callbacks).
