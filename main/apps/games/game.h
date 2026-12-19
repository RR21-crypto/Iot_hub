/*
 * A game inside the Games app. Each game lives in its own folder (games/<name>/) and
 * exports one `const game_desc_t`. Add it to the games[] table in games_app.c.
 *
 * All callbacks run with the display lock held (like app callbacks).
 */
#pragma once

#include "lvgl.h"
#include "core/app_sm.h"

typedef void (*game_exit_cb_t)(void);

typedef struct {
    const char *name;
    const char *desc;                   // one line under the name in the menu
    const lv_image_dsc_t *icon;         // menu picture (scaled to 72x72)
    uint32_t color;                     // menu card accent, 0xRRGGBB
    /**
     * Build the game inside `parent` (480 x 448, under the status bar).
     * Call `exit_cb` to go back to the menu (safe from an LVGL event).
     */
    void (*create)(lv_obj_t *parent, game_exit_cb_t exit_cb);
    void (*destroy)(void);              // optional: free buffers, timers, save progress
    void (*on_tick)(void);              // optional: once per second
    void (*on_event)(app_event_t event, int arg);   // optional: app events (WiFi, weather, BT...)
} game_desc_t;
