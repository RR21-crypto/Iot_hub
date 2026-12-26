/*
 * Developer console over the USB cable (USB-Serial-JTAG, the same port as the log).
 *
 * Lets a computer drive the board without touching it: take screenshots, tap the screen, open apps.
 * Used by tools/board.py, e.g.  python tools/board.py shot home.png   /   python tools/board.py tap 240 300
 *
 * Commands (one per line):
 *   help                      list the commands
 *   tap X Y [MS]              touch the screen at X,Y for MS milliseconds (default 120)
 *   swipe X1 Y1 X2 Y2 [MS]    drag from X1,Y1 to X2,Y2 in MS milliseconds (default 300)
 *   shot                      print the screen as base64 rows (SHOT ... SHOT_END)
 *   open NAME                 open an app by its name (from the home screen)
 *   back                      close the open app
 *   perf on|off               show the FPS / CPU overlay
 *   mem                       free internal RAM and PSRAM
 * Apps can add their own commands with dev_console_register().
 */
#pragma once

#include "esp_err.h"

/**
 * @brief Command handler. Runs in the console task WITHOUT the display lock:
 *        take bsp_display_lock() before touching LVGL or app state.
 *
 * @param args the rest of the line after the command name (may be empty)
 */
typedef void (*dev_console_cmd_t)(const char *args);

/**
 * @brief Add the virtual touch input and start the console task (call after the display started)
 */
esp_err_t dev_console_start(void);

/**
 * @brief Add a command (replaces one with the same name). Up to 8 extra commands.
 */
void dev_console_register(const char *name, dev_console_cmd_t handler);

/**
 * @brief Remove a command added with dev_console_register()
 */
void dev_console_unregister(const char *name);
