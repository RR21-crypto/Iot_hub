# Tani Santuy (ESP32-S3 pixel-art farm game)

A relaxed farm life game that runs on a **Waveshare ESP32-S3-Touch-LCD-4** (480×480 touch screen,
no GPU). You farm in the village of Desa Polos, walk through a town with traffic, enter shops,
talk to villagers and challenge them to tic-tac-toe, ular tangga (snakes and ladders) or chess.
Written in C with **ESP-IDF v6.1** and **LVGL 9.5**, and it keeps **30+ fps**.

The game is an app inside **Anna Hub**, the smartphone-style firmware from my
[IoT Hub base](https://github.com/RR21-crypto/Iot_hub) (home screen, WiFi, clock, weather, OTA
updates, Bluetooth). The Hub was built first as a reusable base. This game is the first big project
built on it.

<p align="center">
  <a href="https://github.com/RR21-crypto/tani-santuy-esp32/releases/download/v1.8.0/tani-santuy-demo.mp4">
    <img src="docs/demo_poster.jpg" width="360" alt="Demo video: Tani Santuy running on the board">
  </a>
  <br><sub>Demo video (53 s), recorded on the real board</sub>
</p>

| | | |
|---|---|---|
| ![Farm in the rain](docs/screenshots/farm_rain.png) | ![Town crossroads](docs/screenshots/town.png) | ![Town at night](docs/screenshots/town_night.png) |
| Kebun Mbah: the rain follows the real weather | Pusat Kota: cars stop for people | Night: lit windows and street lamps |
| ![Alun-alun](docs/screenshots/alun.png) | ![Warung](docs/screenshots/warung.png) | ![Chess](docs/screenshots/chess.png) |
| Alun-alun with villagers | Shops with visual-novel portraits | Chess against Mbah Wiryo |

## The game

- **Farming:** dig, plant, water and harvest four crops, then ship them for coins. Buy seeds and
  bigger tools (3×3 hoe and watering can). The A button picks the right tool by itself.
- **A village to walk around:** nine screens joined at their edges: farm, a lane with houses for
  sale, a town crossroads with cars and traffic lights, the alun-alun, beach, village hall,
  river, ranch and an old mine. Villagers walk around and talk, and there are animals.
- **Shops you can enter:** minimarket, hardware store, pharmacy, warung and farm shop. The
  shopkeeper greets you with a large visual-novel style portrait, then sells seeds, tools, meals,
  jamu or snacks.
- **Stamina:** digging and watering make you tired. Food and jamu give stamina back, and it fills
  up again each new day.
- **Mini games against villagers:**
  - **Tic-tac-toe** with Rizky and Sari.
  - **Ular tangga** (snakes and ladders) with Bimo and Nisa.
  - **Chess** with Pak RT Darto, Mas Eko and Mbah Wiryo, from easy to hard.

  The first win of the day against each villager pays coins.
- **Time and weather:** fast time (1 day = 4 minutes) or real time. Day and night lighting with
  lit windows. When it rains outside your house (live weather), it rains on your farm and waters
  the crops.
- **Controls:** floating joystick + A button, or tap to walk. Progress is saved in flash.

<p align="center"><img src="docs/screenshots/ular.png" width="360" alt="Ular tangga"></p>

## Technical highlights

- **30+ fps on a microcontroller.** The map is a 480×416 canvas in PSRAM, with day/night applied
  through colour lookup tables.
  - Rain drops and other small changes are written straight to the LCD, skipping LVGL's
    per-area overhead.
  - Moving to a new area draws one tile row per frame instead of the whole screen at once.
  - Measured: the game loop runs at about 48 ticks/s, the slowest LVGL frame on the map is
    27 ms, and mini game frames stay under 11 ms.
- **Chess engine on the device.**
  - Full legal move generation (castling, en passant, promotion), verified on the board with
    perft: 8,902 positions at depth 3 from the start, 2,039 at depth 2 for "Kiwipete".
  - The bot is an alpha-beta search with quiescence and a node limit. Each opponent gets a
    different depth and an amount of randomness, so the easy ones make human-looking mistakes.
  - The bot thinks in its own low-priority FreeRTOS task (0.03–1.5 s), so the screen keeps moving.
- **Art pipeline.**
  - Python scripts (`tools/make_farm_art.py`, `tools/farm_portraits.py`) build every picture into
    RGB565 C arrays.
  - Ground, buildings, people and cars come from Kenney's CC0 packs, recoloured and autotiled.
  - The farmer, crops, animals, shop furniture and the 64×72 anime portraits are drawn by code.
- **World as data.** Areas are 15×13 character maps with a legend (`farm_world.c`). Roads, sand,
  water and fences join up with their neighbours automatically.
- **Saves that survive updates.** The game state is a versioned struct in NVS with migration from
  older versions and spare bytes reserved for new fields.
- **Testable hardware.** A USB dev console takes screenshots, sends touches and runs game
  commands. That made scripted playtests and an on-device selftest (game rules, chess perft, bot
  timing) possible.
- **Fits in flash.** The whole firmware is 2.7 MB in a 3 MB OTA slot, and it updates over WiFi.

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
3. On the board: **Settings > WiFi > Scan**, pick your network (2.4 GHz). WiFi is needed for the
   clock and the live weather only. Then open **Games > Tani Santuy**.

### Updating over WiFi

1. Bump `PROJECT_VER` in the top-level `CMakeLists.txt` and run `idf.py build`.
2. Open the address shown in **Settings > Firmware update** (e.g. `http://192.168.1.x/`) from a
   computer on the same network.
3. Choose `build/anna_display.bin`, type the 4-digit code from the screen and press **Upload**.

### Dev console (testing from a computer)

With the board on USB, `tools/board.py` talks to the firmware over the USB serial console (close
any serial monitor first):
```
python tools/board.py shot screen.png        # screenshot as PNG
python tools/board.py tap 240 300            # touch the screen
python tools/board.py open Games             # open an app by name
python tools/board.py cmd fps 2000           # frame statistics
python tools/board.py cmd farm state         # game state (while the game is open)
python tools/board.py cmd farm selftest      # rules, save migration, chess perft and bot timing
python tools/board.py cmd farm mg 7          # start the chess game against Mbah Wiryo
```
Run `python tools/board.py cmd help` and `cmd farm` for the full lists. The port is COM3 by
default (`--port` or the `BOARD_PORT` environment variable to change it).

### Windows Smart App Control

If Windows blocks `xtensa-esp32s3-elf-objdump.exe` during the build ("An Application Control policy
has blocked this file"), point CMake at the Python stand-in in `tools/`: in `build/CMakeCache.txt` set
`CMAKE_OBJDUMP:FILEPATH=<project>/tools/objdump_h.bat`. It is needed again after `idf.py fullclean`.

## Project layout

```
main/apps/games/farm/
  farm_logic.c/.h       rules and save: crops, coins, stamina, food (no LVGL, testable)
  farm_world.c/.h       the nine areas and five shop interiors as character maps, villagers
  farm_game.c           drawing, lighting, rain, actors and cars, controls, shops, dialogs
  farm_mg.c/.h          mini game rules and bots (tic-tac-toe, ular tangga, chess engine)
  farm_minigame.c/.h    mini game screen
  farm_art.c/.h         generated pixel art (do not edit, run tools/make_farm_art.py)
main/apps/games/        games menu
main/                   the Anna Hub base: core/ (state machine, app registry), ui/, services/
                        (WiFi, time, OTA, weather, Bluetooth, dev console), other apps
components/             Waveshare BSP (patched for ESP-IDF v6), PCF85063 RTC driver
tools/                  board.py dev console client, art generators (Python + Pillow), Kenney sheets
```

## Licenses and credits

Ground, trees, fences, buildings, townspeople and cars use the **Tiny Town**, **Tiny Battle**,
**Tiny Dungeon** and **RPG Urban** packs by [Kenney](https://www.kenney.nl) (CC0 / public domain;
sheets and license files in `tools/assets/kenney`). The farmer, crops, animals, icons, shop
furniture and dialog portraits are drawn by the scripts in `tools/`.

The Waveshare BSP in `components/esp32_s3_touch_lcd_4` keeps its own license (see the LICENSE file
in that folder). ESP-IDF, LVGL and the managed components are under their respective licenses.
