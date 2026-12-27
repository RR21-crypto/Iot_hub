/*
 * Shared look and building blocks for all screens.
 */
#include "esp_log.h"
#include "nvs.h"
#include "bsp/esp-bsp.h"
#include "hub_events.h"
#include "ui/island.h"
#include "ui/launcher.h"
#include "ui/notif_shade.h"
#include "ui/quick_panel.h"
#include "ui/recents.h"
#include "ui/ridge.h"
#include "ui/statusbar.h"
#include "ui/ui_common.h"

#define NVS_NAMESPACE   "ui"
#define NVS_KEY_NIGHT   "night"
#define NVS_KEY_SLEEP   "sleep_s"

static const char *TAG = "ui_common";

static const ui_palette_t palettes[2] = {
    [0] = {     // Dawn
        .bg           = 0xDFE7E6,
        .surface      = 0xF1F5F4,
        .track        = 0xCDD9DA,
        .accent       = 0x0B5F78,
        .text         = 0x0E2129,
        .text_dim     = 0x2B434C,
        .icon_off     = 0x8FA6AD,
        .glass_bg     = 0xF7FBFB,
        .glass_border = 0xFFFFFF,
        .kb_board     = 0xD5DFE0,
        .kb_key       = 0xFFFFFF,
        .kb_fn        = 0xB9C8CB,
        .kb_pressed   = 0xA9DCEB,
        .editor_bg    = 0xFAFCFB,
    },
    [1] = {     // Night
        .bg           = 0x0F1C23,
        .surface      = 0x1A2B34,
        .track        = 0x2E4754,
        .accent       = 0x258FB5,
        .text         = 0xEAF2F4,
        .text_dim     = 0xB4C7D0,
        .icon_off     = 0x627C88,
        .glass_bg     = 0x182831,
        .glass_border = 0x627D89,
        .kb_board     = 0x111E26,
        .kb_key       = 0x22343F,
        .kb_fn        = 0x17252D,
        .kb_pressed   = 0x2D6D86,
        .editor_bg    = 0x14222B,
    },
};

static bool night_mode;
static ui_look_mode_t look_mode = UI_LOOK_DAY;
static int last_hour = -1;
static uint16_t screen_timeout_s = 0;
static char pending_settings_page[48];
static bool perf_shown;
static lv_image_dsc_t *soft_wall;       // blurred wallpaper behind every app
static bool soft_valid;                 // false while baking a new look: apps use solid UI_COLOR_BG
static bool soft_busy;
static bool soft_dirty;

const ui_palette_t *ui_palette(void)
{
    return &palettes[night_mode ? 1 : 0];
}

bool ui_night_is_enabled(void)
{
    return night_mode;
}

ui_look_mode_t ui_look_mode_get(void)
{
    return look_mode;
}

void ui_settings_request_page(const char *topic)
{
    if (topic && topic[0]) {
        lv_snprintf(pending_settings_page, sizeof(pending_settings_page), "%s", topic);
    } else {
        pending_settings_page[0] = '\0';
    }
}

const char *ui_settings_take_page(void)
{
    static char out[sizeof(pending_settings_page)];
    if (!pending_settings_page[0]) {
        return NULL;
    }
    lv_snprintf(out, sizeof(out), "%s", pending_settings_page);
    pending_settings_page[0] = '\0';
    return out;
}

static lv_image_dsc_t *draw_soft_wall(void)
{
    return ridge_page_finish(ridge_page_begin(true));
}

static void soft_wall_ready(lv_image_dsc_t *img)
{
    soft_busy = false;
    if (soft_dirty) {
        ridge_image_free(img);
        soft_dirty = false;
        soft_busy = true;
        ridge_draw_async(draw_soft_wall, soft_wall_ready);
        return;
    }
    if (!img) {
        return;
    }
    lv_image_dsc_t *old = soft_wall;
    soft_wall = img;
    soft_valid = true;
    lv_obj_t *act = lv_screen_active();
    if (act && act != launcher_screen()) {
        lv_obj_set_style_bg_image_src(act, soft_wall, 0);
    }
    recents_apply_theme();
    notif_shade_apply_theme();
    ridge_image_free(old);
}

static void soft_wall_request(void)
{
    if (soft_busy) {
        soft_dirty = true;
    } else {
        soft_busy = true;
        ridge_draw_async(draw_soft_wall, soft_wall_ready);
    }
}

static void apply_lvgl_theme(void)
{
    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *theme = lv_theme_default_init(disp, lv_color_hex(UI_COLOR_ACCENT), lv_color_hex(0xB8643C),
                                              night_mode, &ui_font_20);
    lv_display_set_theme(disp, theme);
    lv_obj_set_style_text_color(lv_layer_top(), lv_color_hex(UI_COLOR_TEXT), 0);
}

void ui_common_init(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t saved = UI_LOOK_DAY;
        nvs_get_u8(nvs, NVS_KEY_NIGHT, &saved);
        if (saved <= UI_LOOK_AUTO) {
            look_mode = (ui_look_mode_t)saved;
        }
        uint16_t sleep_saved = 0;
        if (nvs_get_u16(nvs, NVS_KEY_SLEEP, &sleep_saved) == ESP_OK) {
            screen_timeout_s = sleep_saved;
        }
        nvs_close(nvs);
    }
    night_mode = (look_mode == UI_LOOK_NIGHT);
    ridge_set_night(night_mode);
    apply_lvgl_theme();
    soft_wall_request();
    ui_perf_monitor_set(false);     // LVGL shows it by default when enabled in menuconfig
}

void ui_screen_apply_theme(lv_obj_t *scr)
{
    if (!scr) {
        return;
    }
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(UI_COLOR_TEXT), 0);
    if (scr != launcher_screen() && soft_wall) {
        lv_obj_set_style_bg_image_src(scr, soft_wall, 0);
    }
}

static void apply_night_state(bool on)
{
    if (night_mode == on) {
        return;
    }
    night_mode = on;
    soft_valid = false;         // never paint new screens with the opposite look's wallpaper
    ridge_set_night(on);
    apply_lvgl_theme();
    statusbar_apply_theme();
    island_apply_theme();
    lv_obj_t *act = lv_screen_active();
    if (act && act != launcher_screen()) {
        lv_obj_set_style_bg_color(act, lv_color_hex(UI_COLOR_BG), 0);
        lv_obj_set_style_text_color(act, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_set_style_bg_image_src(act, NULL, 0);    // hide old look while the new wallpaper draws
    }
    // Queue soft_wall first (fastest, ~150 ms), then launcher, then Control Center
    soft_wall_request();
    launcher_apply_theme();
    quick_panel_apply_theme();
    notif_shade_apply_theme();
    recents_apply_theme();
    hub_events_post(HUB_EVT_THEME_CHANGED, on ? 1 : 0);
}

static bool hour_is_night(int hour)
{
    return hour >= 18 || hour < 6;
}

void ui_look_mode_set(ui_look_mode_t mode)
{
    if (mode > UI_LOOK_AUTO) {
        mode = UI_LOOK_DAY;
    }
    look_mode = mode;

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, NVS_KEY_NIGHT, (uint8_t)mode);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "look mode not saved: %s", esp_err_to_name(err));
    }

    bool want_night = (mode == UI_LOOK_NIGHT) || (mode == UI_LOOK_AUTO && last_hour >= 0 && hour_is_night(last_hour));
    bool changed = (want_night != night_mode);
    apply_night_state(want_night);
    if (!changed) {
        hub_events_post(HUB_EVT_THEME_CHANGED, night_mode ? 1 : 0);
    }
    quick_panel_refresh();
}

void ui_night_set_enabled(bool on)
{
    ui_look_mode_set(on ? UI_LOOK_NIGHT : UI_LOOK_DAY);
}

void ui_look_auto_tick(int hour)
{
    if (hour < 0 || hour > 23) {
        return;
    }
    last_hour = hour;
    if (look_mode == UI_LOOK_AUTO) {
        apply_night_state(hour_is_night(hour));
    }
}

lv_obj_t *ui_digits_create(lv_obj_t *parent, const lv_font_t *font)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_pad_column(box, 0, 0);
    lv_obj_set_style_text_font(box, font, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
    return box;
}

static int32_t digit_width(const lv_font_t *font)
{
    int32_t w = 0;
    for (char c = '0'; c <= '9'; c++) {
        int32_t cw = lv_font_get_glyph_width(font, c, 0);
        w = cw > w ? cw : w;
    }
    return w;
}

void ui_digits_set_text(lv_obj_t *digits, const char *text)
{
    const lv_font_t *font = lv_obj_get_style_text_font(digits, 0);
    uint32_t len = lv_strlen(text);
    int32_t dw = digit_width(font);

    // Different number of characters (e.g. "--:--" -> "1:05:00"): rebuild the cells
    if (lv_obj_get_child_count(digits) != len) {
        lv_obj_clean(digits);
        for (uint32_t i = 0; i < len; i++) {
            lv_obj_t *cell = lv_label_create(digits);
            lv_obj_set_style_text_align(cell, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_text(cell, "");
        }
    }
    char ch[2] = { 0 };
    for (uint32_t i = 0; i < len; i++) {
        lv_obj_t *cell = lv_obj_get_child(digits, i);
        ch[0] = text[i];
        if (lv_strcmp(lv_label_get_text(cell), ch) == 0) {
            continue;   // unchanged: nothing to redraw
        }
        bool digit = text[i] >= '0' && text[i] <= '9';
        int32_t w = digit ? dw : lv_font_get_glyph_width(font, text[i], 0);
        if (lv_obj_get_style_width(cell, 0) != w) {
            lv_obj_set_width(cell, w);
        }
        lv_label_set_text(cell, ch);
    }
}

void ui_perf_monitor_set(bool show)
{
#if LV_USE_PERF_MONITOR
    if (show) {
        lv_sysmon_show_performance(NULL);
    } else {
        lv_sysmon_hide_performance(NULL);
    }
    perf_shown = show;
#endif
}

bool ui_perf_monitor_get(void)
{
    return perf_shown;
}

const lv_image_dsc_t *ui_soft_wall(void)
{
    return soft_valid ? soft_wall : NULL;
}

lv_obj_t *ui_screen_create(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(UI_COLOR_TEXT), 0);
    if (soft_valid && soft_wall) {
        lv_obj_set_style_bg_image_src(scr, soft_wall, 0);
    }
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    return scr;
}

lv_obj_t *ui_app_screen_create(const char *title, lv_obj_t **content)
{
    lv_obj_t *scr = ui_screen_create();

    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_set_size(bar, UI_SCREEN_W, UI_TITLEBAR_H);
    lv_obj_set_pos(bar, 0, UI_STATUSBAR_H);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl = lv_label_create(bar);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &ui_font_24, 0);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 20, 0);

    lv_obj_t *area = lv_obj_create(scr);
    lv_obj_set_size(area, UI_SCREEN_W, UI_CONTENT_H);
    lv_obj_set_pos(area, 0, UI_STATUSBAR_H + UI_TITLEBAR_H);
    lv_obj_set_style_radius(area, 0, 0);
    lv_obj_set_style_border_width(area, 0, 0);
    lv_obj_set_style_bg_opa(area, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(area, 12, 0);

    *content = area;
    return scr;
}

void ui_app_title_set(lv_obj_t *content, const char *title)
{
    lv_obj_t *bar = lv_obj_get_child(lv_obj_get_screen(content), 0);
    lv_label_set_text(lv_obj_get_child(bar, 0), title);
}

lv_obj_t *ui_app_action_add(lv_obj_t *content, const char *symbol, lv_event_cb_t cb)
{
    lv_obj_t *bar = lv_obj_get_child(lv_obj_get_screen(content), 0);
    int before = (int)lv_obj_get_child_count(bar) - 1;      // without the title
    lv_obj_t *btn = lv_button_create(bar);
    lv_obj_set_size(btn, 52, 44);
    lv_obj_align(btn, LV_ALIGN_RIGHT_MID, -14 - before * 62, 0);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_center(lbl);
    return btn;
}

void ui_app_actions_clear(lv_obj_t *content)
{
    lv_obj_t *bar = lv_obj_get_child(lv_obj_get_screen(content), 0);
    while (lv_obj_get_child_count(bar) > 1) {
        lv_obj_delete(lv_obj_get_child(bar, 1));
    }
}

lv_obj_t *ui_error_screen_create(const char *msg)
{
    lv_obj_t *scr = ui_screen_create();
    lv_obj_t *lbl = lv_label_create(scr);
    lv_label_set_text(lbl, msg);
    lv_obj_set_width(lbl, lv_pct(90));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(lbl, lv_palette_main(LV_PALETTE_RED), 0);
    lv_obj_center(lbl);
    return scr;
}

void ui_glass_style(lv_obj_t *obj)
{
    const ui_palette_t *p = ui_palette();
    lv_obj_set_style_bg_color(obj, lv_color_hex(p->glass_bg), 0);
    lv_obj_set_style_bg_opa(obj, night_mode ? LV_OPA_70 : LV_OPA_60, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(p->glass_border), 0);
    lv_obj_set_style_border_opa(obj, night_mode ? LV_OPA_50 : LV_OPA_80, 0);
    lv_obj_set_style_radius(obj, 24, 0);
}

void ui_solid_card_style(lv_obj_t *obj)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex(night_mode ? UI_COLOR_SURFACE : 0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(night_mode ? 0x2E4754 : 0xD4E0E2), 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, 20, 0);
}

lv_obj_t *ui_card_create(lv_obj_t *parent, const char *title)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    ui_glass_style(card);
    lv_obj_set_style_pad_row(card, 6, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    if (title) {
        lv_obj_t *lbl = lv_label_create(card);
        lv_label_set_text(lbl, title);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_ACCENT), 0);
    }
    return card;
}

lv_obj_t *ui_solid_card_create(lv_obj_t *parent, const char *title)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    ui_solid_card_style(card);
    lv_obj_set_style_pad_row(card, 6, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);

    if (title) {
        lv_obj_t *lbl = lv_label_create(card);
        lv_label_set_text(lbl, title);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_ACCENT), 0);
    }
    return card;
}

void ui_textarea_set(lv_obj_t *ta, const char *text, uint32_t max_len)
{
    lv_textarea_set_max_length(ta, 0);
    lv_textarea_set_text(ta, text ? text : "");
    if (max_len > 0) {
        lv_textarea_set_max_length(ta, max_len);
    }
}

static lv_obj_t *confirm_dlg;
static ui_confirm_cb_t confirm_cb;
static void *confirm_ud;

void ui_confirm_close(void)
{
    if (confirm_dlg) {
        lv_obj_delete_async(confirm_dlg);
        confirm_dlg = NULL;
    }
    confirm_cb = NULL;
    confirm_ud = NULL;
}

bool ui_confirm_is_open(void)
{
    return confirm_dlg != NULL;
}

static void confirm_cancel_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == lv_event_get_current_target_obj(e)) {
        ui_confirm_close();
    }
}

static void confirm_ok_cb(lv_event_t *e)
{
    (void)e;
    ui_confirm_cb_t cb = confirm_cb;
    void *ud = confirm_ud;
    ui_confirm_close();
    if (cb) {
        cb(ud);
    }
}

lv_obj_t *ui_confirm(const char *title, const char *text, const char *action,
                     bool danger, ui_confirm_cb_t on_confirm, void *user_data)
{
    ui_confirm_close();
    confirm_cb = on_confirm;
    confirm_ud = user_data;

    lv_obj_t *scrim = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(scrim);
    lv_obj_set_size(scrim, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(scrim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_50, 0);
    lv_obj_add_event_cb(scrim, confirm_cancel_cb, LV_EVENT_CLICKED, NULL);
    confirm_dlg = scrim;

    lv_obj_t *card = lv_obj_create(scrim);
    lv_obj_set_size(card, 356, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 22, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(ui_palette()->glass_border), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_style_pad_row(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(card);
    lv_label_set_text(t, title ? title : "Confirm");
    lv_obj_set_style_text_font(t, &ui_font_20, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(UI_COLOR_TEXT), 0);

    if (text && text[0]) {
        lv_obj_t *m = lv_label_create(card);
        lv_obj_set_width(m, lv_pct(100));
        lv_label_set_long_mode(m, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(m, text);
        lv_obj_set_style_text_font(m, &ui_font_14, 0);
        lv_obj_set_style_text_color(m, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    }

    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 10, 0);

    lv_obj_t *btn_ok = lv_button_create(row);
    lv_obj_set_height(btn_ok, 44);
    lv_obj_set_flex_grow(btn_ok, 1);
    lv_obj_set_style_radius(btn_ok, 14, 0);
    lv_obj_set_style_shadow_width(btn_ok, 0, 0);
    lv_obj_set_style_bg_color(btn_ok, lv_color_hex(danger ? 0xB8463C : UI_COLOR_ACCENT), 0);
    lv_obj_add_event_cb(btn_ok, confirm_ok_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_ok = lv_label_create(btn_ok);
    lv_label_set_text(l_ok, action ? action : "OK");
    lv_obj_set_style_text_font(l_ok, &ui_font_16, 0);
    lv_obj_set_style_text_color(l_ok, lv_color_white(), 0);
    lv_obj_center(l_ok);

    lv_obj_t *btn_no = lv_button_create(row);
    lv_obj_set_height(btn_no, 44);
    lv_obj_set_flex_grow(btn_no, 1);
    lv_obj_set_style_radius(btn_no, 14, 0);
    lv_obj_set_style_shadow_width(btn_no, 0, 0);
    lv_obj_set_style_bg_color(btn_no, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_add_event_cb(btn_no, confirm_cancel_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_no = lv_label_create(btn_no);
    lv_label_set_text(l_no, "Cancel");
    lv_obj_set_style_text_font(l_no, &ui_font_16, 0);
    lv_obj_set_style_text_color(l_no, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(l_no);
    return scrim;
}

void ui_toast_show(const char *text)
{
    island_message(LV_SYMBOL_BELL, text);
}

static lv_obj_t *night;         // takes the wake-up touch, so it does not press anything

static void night_event(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        bsp_display_backlight_on();
    } else {                    // finger is up again
        ui_screen_wake();
    }
}

void ui_screen_off(void)
{
    if (night) {
        return;
    }
    night = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(night);
    lv_obj_set_size(night, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_add_flag(night, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(night, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(night, night_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(night, night_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(night, night_event, LV_EVENT_PRESS_LOST, NULL);
    bsp_display_backlight_off();
}

void ui_screen_wake(void)
{
    if (night) {
        lv_obj_delete_async(night);
        night = NULL;
        bsp_display_backlight_on();
        lv_display_trigger_activity(NULL);
    }
}

bool ui_screen_is_off(void)
{
    return night != NULL;
}

uint16_t ui_screen_timeout_get(void)
{
    return screen_timeout_s;
}

void ui_screen_timeout_set(uint16_t seconds)
{
    screen_timeout_s = seconds;
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_set_u16(nvs, NVS_KEY_SLEEP, seconds) == ESP_OK) {
            nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    lv_display_trigger_activity(NULL);
}

void ui_screen_timeout_tick(void)
{
    if (screen_timeout_s == 0 || night) {
        return;
    }
    if (lv_display_get_inactive_time(NULL) >= (uint32_t)screen_timeout_s * 1000U) {
        ui_screen_off();
    }
}
