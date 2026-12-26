# IoT Hub (Anna Hub v2)

A smartphone-style OS & UI template for the **Waveshare ESP32-S3-Touch-LCD-4** (480×480 touch screen),
built with **ESP-IDF v6.1** and **LVGL 9.5**. Apps, background services, and an event-driven state
machine are separated into clean one-way components, so new projects can drop in self-registering apps
and get Ridge UI, WiFi, BLE HID, MQTT, signed OTA updates, MicroSD support, and a USB test console out
of the box.

**Built on this base:** [Tani Santuy](https://github.com/RR21-crypto/tani-santuy-esp32), a
pixel-art farm life game with a village, shops, villagers and mini games running at 30+ fps.

## Use it as a base

1. Press **Use this template** on GitHub (or clone it) and rename the project in the top-level
   `CMakeLists.txt`.
2. Switch the built-in apps you don't need off in `idf.py menuconfig` (`CONFIG_ANNA_APP_*`), or delete
   their `components/app_<name>/` folder. Nothing else has to change.
3. Add your own apps (see [Adding an app](#adding-an-app)) and services (a worker task that posts
   events via `hub_events_post()`).

## Features (v2.0.0.0)

### Ridge UI & System Navigation
- **Paged Home Launcher & Dock:** baked frosted-glass Ridge wallpaper with **Day / Night / Auto
  (18:00–06:00)** themes, automatic multi-page grid with page dots, and Android-style long-press on
  any icon to remove apps from Home (protected system apps: `Settings`, `Store`).
- **Control Center Curtain:** swipe down from the status bar for WiFi, Bluetooth, MicroSD, Screen Off,
  Sound, and Night tiles. Long-press tiles for expanded detail popups with quick jump to Settings.
- **60 fps Recent Apps Carousel:** swipe up from the bottom and hold to switch apps horizontally or
  swipe up to dismiss cards, with automatic privacy redaction for WiFi password entry.
- **Fast On-Screen Keyboard:** Gboard-style layout with key-press popups, zero-rebuild Shift/Caps,
  and tight dirty-rect invalidation.

### Built-in Apps
- **Stream Deck:** wireless 3×2 glass deck with **BLE HID Keyboard + Consumer Media** shortcuts
  (persistent bonding), stateful **MQTT** IoT toggles with live amber active glow, live PC telemetry
  strip (CPU sparkline, RAM & temperature bars via `tools/pc_monitor.py`), built-in `Work`/`Media`/`Dev`
  profiles, custom JSON profiles (`/sdcard/anna/deck.json` or `/user/deck.json`), and in-app Setup.
- **Store (2-Tier):**
  - *Packs (Tier 1):* curated Stream Deck profile packs + `/sdcard/anna/packs/*.json` discovery with
    atomic writes and PSA Crypto **SHA-256** verification.
  - *Apps:* manage Home app visibility (`Remove` / `Restore`, persisted in NVS).
  - *Editions (Tier 2):* scan and install signed `.aota` firmware editions from `/sdcard/anna/firmware/`
    plus WiFi browser OTA status and PIN.
- **Files:** folder & file explorer for **MicroSD (`/sdcard`)**, internal **`/user`**, and read-only
  **`/assets`** — opens JPG/GIF images (PSRAM-backed under SD I/O leases), previews text/JSON files,
  installs `.aota` editions, and deletes files on writable volumes with confirmation.
- **Gallery:** photo grid (`.jpg`/`.jpeg`) and animated `.gif` viewer preferring `/sdcard/anna/gallery/`
  when mounted and falling back to `/assets`.
- **Clock:** digital clock, stopwatch with laps, and countdown timer with optional buzzer alert.
- **Weather:** current weather + 3-day forecast ([Open-Meteo](https://open-meteo.com), no API key)
  with automatic IP location or city search.
- **Notes:** create and edit persistent notes stored in `/user` LittleFS.
- **Settings:** categorized pages for WiFi, Appearance & Sound, Storage & MicroSD, Firmware Update,
  and Diagnostics (I2C scan, memory, FPS/CPU overlay).

### Platform & Security
- **Signed OTA Updates (`.aota`):** ECDSA P-256 signature + SHA-256 + board ID verification over WiFi
  browser upload (4-digit PIN with lockout) or offline MicroSD install, backed by dual 4 MB A/B slots
  and automatic boot health rollback.
- **WiFi + RTC:** on-screen 2.4 GHz WiFi setup, NTP sync to onboard PCF85063 RTC, and unified
  BLE/WiFi coexistence.
- **BLE Peripheral + HID:** advertises as `Anna Hub` (HID Keyboard/Media + custom info/toast GATT),
  fully reclaiming ~38 KB internal RAM when turned off.

## Hardware

- Waveshare ESP32-S3-Touch-LCD-4, **board revision V3.0** (TCA9554 IO expander at I2C `0x20`).
  V4.0 boards use a different IO expander and need Waveshare's newer BSP.
- ESP32-S3 N16R8: 16 MB Flash, 8 MB Octal PSRAM
- ST7701 480×480 RGB565 LCD, GT911 capacitive touch, PCF85063 RTC, 1-bit MicroSD slot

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

### Updating over WiFi or MicroSD (Signed `.aota`)

1. Bump `PROJECT_VER` in `CMakeLists.txt` and build the firmware.
2. Sign `anna_display.bin` with your offline ECDSA P-256 private key:
   ```
   python tools/sign_ota.py build/anna_display.bin anna_display.aota --key /path/to/anna_ota_priv.pem
   ```
3. Either:
   - **WiFi:** open the address shown in **Settings > Update** or **Store > Editions**
     (e.g. `http://192.168.1.x/`), enter the 4-digit PIN, and upload the `.aota` file, or
   - **MicroSD:** copy the `.aota` file to `/sdcard/anna/firmware/` and tap **Install** in **Store**
     or **Files**.

The board verifies the board ID, SHA-256, and ECDSA P-256 signature before switching boot slots,
and rolls back automatically if the new firmware fails boot health checks.

### Dev console (testing from a computer)

With the board on USB, `tools/board.py` captures screenshots and drives touch/commands over USB
Serial/JTAG (close any serial monitor first):
```
python tools/board.py shot screen.png                 # save screenshot as PNG
python tools/board.py tap 240 300                     # touch the screen
python tools/board.py swipe 400 240 80 240 200        # swipe gesture
python tools/board.py open "Stream Deck"              # open an app by name
python tools/board.py cmd mem                         # check internal RAM & PSRAM
```
Run `python tools/board.py cmd help` for all commands (`store`, `bt`, `mqtt`, `sd`, `ota`, `look`,
etc.). Apps and services register commands via `hub_cmd_register()`. Default port is `COM3`
(override with `--port` or `BOARD_PORT`).

## Project layout

```
main/                   main.c: boot sequence only
components/
  hub_core/             hub_events, app_sm state machine, app_registry, hub_cmd, hub_config.h
  hub_services/         storage, sd_svc, wifi_svc, time_svc, ota_svc + ota_health, weather_svc,
                        bt_svc (BLE HID + GATT), mqtt_svc, store_svc, net_worker
  hub_ui/               Ridge engine, Day/Night/Auto palette, statusbar, quick_panel, launcher,
                        recents carousel, keyboard, motion, sound
  hub_dev/              USB dev console and performance probes
  app_deck/             Wireless Stream Deck app
  app_store/            2-Tier Store & Home app manager
  app_files/            MicroSD / internal File Explorer
  app_watch/            Clock, stopwatch, timer
  app_weather/          Weather & 3-day forecast
  app_gallery/          Photo grid & GIF viewer
  app_notes/            Persistent notes
  app_settings/         System settings & diagnostics
  esp32_s3_touch_lcd_4/ Waveshare BSP 1.1.0 (V3.0 board), patched for ESP-IDF v6
  pcf85063/             RTC driver
data/gallery/           optional local photos/GIFs (not tracked in git)
tools/                  Ridge asset generator, OTA signer, PC telemetry publisher, board CLI
```

Dependencies only point one way: `app_*` → `hub_ui` → `hub_services` → `hub_core`.

### Adding an app

Create one folder, `components/app_<name>/`, with three files. No existing file has to be edited.

1. `Kconfig` with a `config ANNA_APP_<NAME>` switch.
2. `CMakeLists.txt`: copy from `components/app_notes/CMakeLists.txt` and update the names. Keep
   `WHOLE_ARCHIVE` so the linker retains the self-registration constructor.
3. `<name>_app.c`:
   ```c
   #include "app_registry.h"

   static void create(lv_obj_t *parent)
   {
       lv_obj_t *label = lv_label_create(parent);
       lv_label_set_text(label, "Hello");
       lv_obj_center(label);
   }

   static const app_desc_t hello_app = {
       .name = "Hello", .icon = LV_SYMBOL_OK, .color = 0x00897B, .order = 5, .create = create,
   };
   HUB_REGISTER_APP(hello_app);
   ```

`destroy`, `on_back`, `on_tick`, `on_event`, and `HUB_APP_ICON` are optional. App callbacks run with
the display lock held, so they may call LVGL directly; blocking I/O belongs in a service task.

## Flash layout (16 MB)

| Partition | Size | Content |
|---|---|---|
| `nvs` | 64 KB | WiFi, settings, BLE bonds, hidden apps, MQTT config |
| `ota_0` / `ota_1` | 4 MB each | Dual A/B firmware slots for signed OTA + automatic rollback |
| `assets` | 4 MB | LittleFS for built-in fallback assets |
| `user` | 3.75 MB | LittleFS for notes, installed packs, and active Stream Deck profiles |
| `coredump` | 128 KB | ELF crash core dump storage |

## Notes

- **MicroSD (V3.0):** 1-bit SDMMC (`CLK=GPIO2`, `CMD=GPIO1`, `D0=GPIO4`; `EXIO4/P3` left pulled high)
  initialized after ST7701 display init locks SPI commands. **FAT32** cards only.
- **Bluetooth:** ESP32-S3 supports Bluetooth Low Energy (BLE) only (no Classic Bluetooth).
- **Backlight & Buzzer (V3.0):** backlight is on/off only (`EXIO2/P1`, no PWM); onboard buzzer
  (`EXIO6/P5`) is muted by default and toggled in Control Center / Settings.
- **WiFi reachability:** if the board connects to WiFi but cannot be reached from a laptop, make sure
  both are on the same access point (some extenders enable client isolation).

## Licenses

The Waveshare BSP in `components/esp32_s3_touch_lcd_4` retains its own license (see `LICENSE` in that
folder). ESP-IDF, LVGL, Inter font, and managed components are under their respective licenses.
