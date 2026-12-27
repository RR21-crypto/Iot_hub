/*
 * Shared look and building blocks for all screens.
 * Call every function with the display lock held.
 */
#pragma once

#include "lvgl.h"
#include "ui/ui_fonts.h"

#define UI_SCREEN_W         480
#define UI_SCREEN_H         480
#define UI_STATUSBAR_H      32      // always on top (lv_layer_top)
#define UI_TITLEBAR_H       48
#define UI_CONTENT_H        (UI_SCREEN_H - UI_STATUSBAR_H - UI_TITLEBAR_H)
#define UI_FLAG_ALLOW_DRAG  LV_OBJ_FLAG_USER_4  // opt-out of global drag-cancels-click guard

typedef struct {
    uint32_t bg;            // dialogs and full pages
    uint32_t surface;       // cards and tiles
    uint32_t track;         // switched-off tiles, empty bars
    uint32_t accent;        // primary buttons and active state
    uint32_t text;          // main text
    uint32_t text_dim;      // secondary labels
    uint32_t icon_off;      // inactive status icons
    uint32_t glass_bg;      // semi-transparent card fill
    uint32_t glass_border;  // semi-transparent card rim
    uint32_t kb_board;      // keyboard tray
    uint32_t kb_key;        // letter keys
    uint32_t kb_fn;         // shift/backspace/symbol keys
    uint32_t kb_pressed;    // pressed key highlight
    uint32_t editor_bg;     // full-screen note editor
} ui_palette_t;

const ui_palette_t *ui_palette(void);

#define UI_COLOR_BG         (ui_palette()->bg)
#define UI_COLOR_SURFACE    (ui_palette()->surface)
#define UI_COLOR_TRACK      (ui_palette()->track)
#define UI_COLOR_ACCENT     (ui_palette()->accent)
#define UI_COLOR_TEXT       (ui_palette()->text)
#define UI_COLOR_TEXT_DIM   (ui_palette()->text_dim)

/**
 * @brief Apply the Ridge theme (saved dawn/night look) to the default display
 */
void ui_common_init(void);

typedef enum {
    UI_LOOK_DAY = 0,        // always light dawn
    UI_LOOK_NIGHT = 1,      // always dark night
    UI_LOOK_AUTO = 2,       // night from 18:00 to 06:00
} ui_look_mode_t;

/**
 * @brief Switch between the light dawn look and the dark night look (saved in NVS)
 */
bool ui_night_is_enabled(void);

void ui_night_set_enabled(bool on);

ui_look_mode_t ui_look_mode_get(void);

void ui_look_mode_set(ui_look_mode_t mode);

/**
 * @brief Called periodically with the local hour (0..23) to update UI_LOOK_AUTO
 */
void ui_look_auto_tick(int hour);

/**
 * @brief Ask Settings to open directly on a sub-page ("wifi", "display", "storage")
 */
void ui_settings_request_page(const char *topic);

const char *ui_settings_take_page(void);

/**
 * @brief Re-apply current background, wallpaper and text color to an existing screen
 */
void ui_screen_apply_theme(lv_obj_t *scr);

/**
 * @brief Empty screen on the blurred wallpaper
 */
lv_obj_t *ui_screen_create(void);

/**
 * @brief The blurred wallpaper, NULL until it is drawn
 */
const lv_image_dsc_t *ui_soft_wall(void);

/**
 * @brief Screen for an app: title and a content area under it
 *
 * @param[out] content the area the app fills (480 x UI_CONTENT_H)
 */
lv_obj_t *ui_app_screen_create(const char *title, lv_obj_t **content);

/**
 * @brief Change the title of an app screen, e.g. for a sub-page
 */
void ui_app_title_set(lv_obj_t *content, const char *title);

/**
 * @brief Round button at the right of the title bar; more calls add buttons to the left of it
 */
lv_obj_t *ui_app_action_add(lv_obj_t *content, const char *symbol, lv_event_cb_t cb);

void ui_app_actions_clear(lv_obj_t *content);

/**
 * @brief Screen that only shows an error message
 */
lv_obj_t *ui_error_screen_create(const char *msg);

/**
 * @brief Text with fixed-width digits, for clocks and counters
 *
 * Montserrat digits have different widths ("1" is narrow, "0" is wide), so a normal label
 * changes width and jumps around when the numbers change. This puts every character in its
 * own cell; all digits get the width of the widest one. Only cells that change are redrawn.
 */
lv_obj_t *ui_digits_create(lv_obj_t *parent, const lv_font_t *font);

void ui_digits_set_text(lv_obj_t *digits, const char *text);

/**
 * @brief Show or hide LVGL's FPS / CPU overlay (bottom left). Hidden after ui_common_init().
 */
void ui_perf_monitor_set(bool show);

bool ui_perf_monitor_get(void);

/**
 * @brief Show a short message in the island at the top for a few seconds
 */
void ui_toast_show(const char *text);

/**
 * @brief Switch the backlight off until the next touch or ui_screen_wake()
 */
void ui_screen_off(void);

void ui_screen_wake(void);

bool ui_screen_is_off(void);

/**
 * @brief Auto screen-off timeout in seconds (0 = never, saved in NVS).
 */
uint16_t ui_screen_timeout_get(void);

void ui_screen_timeout_set(uint16_t seconds);

void ui_screen_timeout_tick(void);

/**
 * @brief Glass look for a panel: see-through with a light edge
 */
void ui_glass_style(lv_obj_t *obj);

/**
 * @brief Solid opaque card style for items inside fast motion_scroller sheets (zero alpha-blend)
 */
void ui_solid_card_style(lv_obj_t *obj);

/**
 * @brief Rounded panel ("card") that stacks its children vertically
 */
lv_obj_t *ui_card_create(lv_obj_t *parent, const char *title);

/**
 * @brief Opaque rounded card for fast-scrolling sheets; non-clickable so drags scroll cleanly
 */
lv_obj_t *ui_solid_card_create(lv_obj_t *parent, const char *title);

/**
 * @brief Set text and max length safely without O(N^2) per-character relayout
 */
void ui_textarea_set(lv_obj_t *ta, const char *text, uint32_t max_len);

typedef void (*ui_confirm_cb_t)(void *user_data);

/**
 * @brief Modal confirmation dialog over the screen. Action button is red when `danger` is true.
 */
lv_obj_t *ui_confirm(const char *title, const char *text, const char *action,
                     bool danger, ui_confirm_cb_t on_confirm, void *user_data);

void ui_confirm_close(void);

bool ui_confirm_is_open(void);
