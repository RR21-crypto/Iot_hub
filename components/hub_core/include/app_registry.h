/*
 * Dynamic app registry.
 *
 * Adding a new app requires ZERO edits to hub_core, hub_ui, hub_services, or main:
 *   1. Create components/app_<name>/ with a Kconfig switch and WHOLE_ARCHIVE in CMakeLists.txt
 *   2. Define `static const app_desc_t <name>_app = { ... };`
 *   3. Place `HUB_REGISTER_APP(<name>_app);` in that source file
 *
 * All app callbacks run with the display lock held, so they may call LVGL directly.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "hub_events.h"

typedef struct {
    const char *name;                       // shown under the icon and in the title bar
    const char *icon;                       // an LV_SYMBOL_... fallback string
    const lv_image_dsc_t *icon_img;         // optional: static picture instead of `icon`
    const lv_image_dsc_t *(*get_icon_img)(void); // optional: dynamically loaded icon (NULL = use `icon`)
    uint32_t color;                         // icon background, 0xRRGGBB
    int order;                              // launcher sort order (lower appears first)
    int dock;                               // position in the dock (1..4), 0 = not there
    bool dock_only;                         // in the dock, not in the grid
    bool fullscreen;                        // no title bar: parent is 480 x 448 below status bar
    bool handles_theme;                     // true if app updates its own widgets on THEME_CHANGED
    void (*create)(lv_obj_t *parent);       // build the UI inside parent
    void (*destroy)(void);                  // optional: free non-LVGL resources
    bool (*on_back)(void);                  // optional: back swipe; close a sub-page and return true
    void (*on_tick)(void);                  // optional: called once per second while open
    void (*on_event)(hub_event_id_t event, int arg); // optional: forwarded HUB_EVENTS
} app_desc_t;

bool app_registry_register(const app_desc_t *app);
size_t app_registry_count(void);
const app_desc_t *app_registry_get(size_t index);

#define HUB_APP_ICON_SIZE   58

/**
 * Declare `var`, the picture in icon_<name>.bin (HUB_APP_ICON_SIZE square, ARGB8888, transparent
 * background), for app_desc_t.icon_img. List the file under EMBED_FILES in the app's CMakeLists.txt.
 */
#define HUB_APP_ICON(var, name)                                                             \
    extern const uint8_t var##_data[] asm("_binary_icon_" #name "_bin_start");              \
    static const lv_image_dsc_t var = {                                                     \
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,         \
                    .w = HUB_APP_ICON_SIZE, .h = HUB_APP_ICON_SIZE, .stride = HUB_APP_ICON_SIZE * 4 }, \
        .data_size = HUB_APP_ICON_SIZE * HUB_APP_ICON_SIZE * 4,                             \
        .data = var##_data,                                                                 \
    }

#define HUB_REGISTER_APP(desc_sym)                                      \
    static void __attribute__((constructor)) _hub_reg_##desc_sym(void)  \
    {                                                                   \
        app_registry_register(&(desc_sym));                             \
    }
