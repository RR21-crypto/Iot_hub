/*
 * Control Center. The page with its glass plates is one picture drawn in the background after
 * boot; only texts, round icons and the storage bar are LVGL objects on top of it.
 *
 * Tap a tile to toggle it. Long-press a tile to open an expanded One UI-style option card
 * with quick controls and a "Details" jump into Settings.
 */
#include <stddef.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "app_registry.h"
#include "app_sm.h"
#include "services/bt_svc.h"
#include "services/sd_svc.h"
#include "services/wifi_svc.h"
#include "ui/ridge.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "ui/hub_shell.h"
#include "ui/notif_shade.h"
#include "ui/quick_panel.h"

#define ANIM_MS         240
#define MAX_STEP        60          // rows per frame: a taller strip takes longer than 33 ms to draw
#define REFRESH_MS      1000
#define CHIP            52
#define CHIP_SMALL      44
#define PLATE_RADIUS    28

typedef struct {
    lv_obj_t *chip;
    lv_obj_t *icon;
    lv_obj_t *title;
    lv_obj_t *state;
    bool compact;
} tile_t;

typedef struct {
    int x, y, w, h, radius;
} rect_t;

enum { WIFI, BT, SD, SCREEN_OFF, SOUND, NIGHT, SYSTEM, PLATES };

static const rect_t plates[PLATES] = {
    [WIFI]       = { 16,  44, 216,  92, PLATE_RADIUS },
    [BT]         = { 248, 44, 216,  92, PLATE_RADIUS },
    [SD]         = { 16, 148, 448, 112, PLATE_RADIUS },
    [SCREEN_OFF] = { 16, 272, 142, 100, 26 },
    [SOUND]      = { 169, 272, 142, 100, 26 },
    [NIGHT]      = { 322, 272, 142, 100, 26 },
    [SYSTEM]     = { 16, 384, 448,  76, 20 },
};

static lv_obj_t *panel;         // clips the page; its height is animated
static lv_obj_t *page_img;
static lv_image_dsc_t *page_dsc;
static bool page_busy;
static bool page_dirty;
static lv_obj_t *plate_obj[PLATES];
static tile_t tiles[PLATES];
static lv_obj_t *sd_btn, *sd_btn_text, *sd_bar;
static lv_obj_t *sys_name[4];
static lv_obj_t *sys_value[4];
static lv_obj_t *sheet;         // expanded One UI-style popup card, NULL when closed
static lv_obj_t *sheet_sw_lbl;  // mutated in place on switch toggles (no flash)
static lv_obj_t *sheet_info_lbl;
static lv_obj_t *sheet_sd_btn;
static lv_obj_t *sheet_sd_btn_lbl;
static lv_obj_t *sheet_nets;    // networks in the WiFi card
static enum { SCAN_WANTED, SCAN_RUNNING, SCAN_DONE } sheet_scan;
static int sheet_tile = -1;
static bool sd_mounting;
static lv_timer_t *refresh_timer;
static bool is_open;

static void set_text(lv_obj_t *label, const char *text)
{
    if (lv_strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void sheet_close(void);

/* ---------- page picture ---------- */

static lv_image_dsc_t *draw_page(void)
{
    ridge_page_t *page = ridge_page_begin(true);
    if (!page) {
        return NULL;
    }
    for (int i = 0; i < PLATES; i++) {
        const rect_t *r = &plates[i];
        ridge_page_glass(page, r->x, r->y, r->w, r->h, r->radius, RIDGE_PLATE, 0);
    }
    return ridge_page_finish(page);
}

static void page_ready(lv_image_dsc_t *img)
{
    page_busy = false;
    if (page_dirty) {
        ridge_image_free(img);
        page_dirty = false;
        page_busy = true;
        ridge_draw_async(draw_page, page_ready);
        return;
    }
    if (!img) {
        return;                 // keep the plain look
    }
    lv_image_dsc_t *old = page_dsc;
    page_dsc = img;
    lv_image_set_src(page_img, page_dsc);
    for (int i = 0; i < PLATES; i++) {
        lv_obj_set_style_bg_opa(plate_obj[i], LV_OPA_TRANSP, 0);
    }
    ridge_image_free(old);
}

static void page_request_draw(void)
{
    if (page_busy) {
        page_dirty = true;
    } else {
        page_busy = true;
        ridge_draw_async(draw_page, page_ready);
    }
}

/* ---------- curtain ---------- */

static void set_height(void *obj, int32_t h)
{
    int32_t old = lv_obj_get_height(panel);
    h = LV_CLAMP(old - MAX_STEP, h, old + MAX_STEP);
    if (h == old) {
        return;
    }
    // Resizing would redraw the full panel; only the strip that appears or disappears changed
    lv_display_t *disp = lv_obj_get_display(panel);
    lv_display_enable_invalidation(disp, false);
    lv_obj_set_height(panel, h);
    lv_obj_update_layout(panel);
    lv_display_enable_invalidation(disp, true);
    lv_area_t strip = { 0, LV_MIN(old, h), UI_SCREEN_W - 1, LV_MAX(old, h) - 1 };
    lv_obj_invalidate_area(lv_layer_top(), &strip);
}

static void curtain(int32_t to);

static void anim_done(lv_anim_t *a)
{
    int32_t to = is_open ? UI_SCREEN_H : 0;
    if (lv_obj_get_height(panel) != to) {
        curtain(to);            // the time was over before all rows were drawn
        return;
    }
    if (!is_open) {
        lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
    }
}

static void curtain(int32_t to)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, panel);
    lv_anim_set_exec_cb(&a, set_height);        // replaces a running animation
    lv_anim_set_values(&a, lv_obj_get_height(panel), to);
    lv_anim_set_duration(&a, LV_MAX(ANIM_MS * LV_ABS(to - lv_obj_get_height(panel)) / UI_SCREEN_H, 1));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, anim_done);
    lv_anim_start(&a);
}

void quick_panel_open(void)
{
    if (is_open) {
        return;
    }
    is_open = true;
    quick_panel_refresh();
    lv_timer_resume(refresh_timer);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_HIDDEN);
    curtain(UI_SCREEN_H);
}

void quick_panel_close(void)
{
    if (!is_open) {
        return;
    }
    sheet_close();
    is_open = false;
    lv_timer_pause(refresh_timer);
    curtain(0);
}

void quick_panel_back(void)
{
    if (sheet) {
        sheet_close();
    } else {
        quick_panel_close();
    }
}

bool quick_panel_is_open(void)
{
    return is_open;
}

static void panel_gesture(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    if (lv_indev_get_gesture_dir(indev) == LV_DIR_TOP) {
        lv_indev_wait_release(indev);           // do not also press the tile under the finger
        if (sheet) {
            sheet_close();
        } else {
            quick_panel_close();
        }
    }
}

/* ---------- expanded One UI-style option sheet ---------- */

static void open_settings_topic(const char *topic)
{
    ui_settings_request_page(topic);
    hub_shell_close_overlays();
    for (size_t i = 0; i < app_registry_count(); i++) {
        if (lv_strcmp(app_registry_get(i)->name, "Settings") == 0) {
            if (app_sm_get_state() == APP_STATE_APP) {
                app_sm_request_close();
            }
            app_sm_request_open((int)i);
            return;
        }
    }
}

static void sheet_close(void)
{
    if (sheet) {
        lv_obj_delete(sheet);
        sheet = NULL;
        sheet_sw_lbl = NULL;
        sheet_info_lbl = NULL;
        sheet_sd_btn = NULL;
        sheet_sd_btn_lbl = NULL;
        sheet_nets = NULL;
        sheet_tile = -1;
    }
}

static void sheet_close_async(void *unused)
{
    sheet_close();
}

static void sheet_done_clicked(lv_event_t *e)
{
    lv_async_call(sheet_close_async, NULL);
}

static void sheet_scrim_clicked(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == sheet) {
        lv_async_call(sheet_close_async, NULL);
    }
}

static void sheet_details_clicked(lv_event_t *e)
{
    const char *topic = lv_event_get_user_data(e);
    open_settings_topic(topic);
}

static void sheet_open(int tile_id);

static void sheet_reopen_async(void *arg)
{
    int id = (int)(intptr_t)arg;
    if (is_open && sheet) {
        sheet_open(id);
    }
}

static void sheet_update_wifi(void)
{
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    if (sheet_sw_lbl) {
        set_text(sheet_sw_lbl, st.state != WIFI_SVC_OFF ? "On" : "Off");
    }
    if (sheet_info_lbl) {
        if (st.state == WIFI_SVC_CONNECTED) {
            lv_label_set_text_fmt(sheet_info_lbl, "Connected to %s\nIP: %s  (%d dBm)", st.ssid, st.ip, st.rssi);
        } else if (st.state == WIFI_SVC_CONNECTING) {
            lv_label_set_text_fmt(sheet_info_lbl, "Connecting to %s...", st.ssid);
        } else {
            set_text(sheet_info_lbl, st.state == WIFI_SVC_OFF    ? "Turn on to see the networks near you."
                                   : st.state == WIFI_SVC_FAILED ? st.fail_reason
                                                                 : "Choose a network");
        }
    }
}

static void nets_message(const char *text)
{
    lv_obj_clean(sheet_nets);
    lv_obj_t *lbl = lv_label_create(sheet_nets);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, &ui_font_16, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
}

// Called every second: the radio may refuse a scan while it starts or connects
static void sheet_scan_try(void)
{
    if (!sheet_nets) {
        return;
    }
    if (!wifi_svc_is_enabled()) {
        lv_obj_clean(sheet_nets);
        sheet_scan = SCAN_WANTED;
    } else if (sheet_scan == SCAN_WANTED) {
        if (lv_obj_get_child_count(sheet_nets) == 0) {
            nets_message("Looking for networks...");
        }
        if (wifi_svc_scan_start() == ESP_OK) {
            sheet_scan = SCAN_RUNNING;
        }
    }
}

static char open_net_ssid[WIFI_SVC_SSID_LEN];

static void confirm_join_open_net(void *unused)
{
    (void)unused;
    if (open_net_ssid[0]) {
        wifi_svc_connect(open_net_ssid, "");
        sheet_update_wifi();
    }
}

static void net_clicked(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_target_obj(e);
    const char *ssid = lv_label_get_text(lv_obj_get_child(row, 1));
    if (lv_event_get_user_data(e)) {        // needs a password: Settings has the keyboard page
        char topic[48];
        lv_snprintf(topic, sizeof(topic), "wifi:%s", ssid);
        open_settings_topic(topic);
    } else {
        lv_strlcpy(open_net_ssid, ssid, sizeof(open_net_ssid));
        char msg[96];
        lv_snprintf(msg, sizeof(msg), "Join open network \"%s\" without a password?", open_net_ssid);
        ui_confirm("Join open WiFi?", msg, "Join", false, confirm_join_open_net, NULL);
    }
}

void quick_panel_wifi_scanned(void)
{
    if (!sheet_nets) {
        return;
    }
    sheet_scan = SCAN_DONE;
    wifi_svc_ap_t *aps = lv_malloc(WIFI_SVC_MAX_APS * sizeof(*aps));
    int n = aps ? wifi_svc_scan_results(aps, WIFI_SVC_MAX_APS) : 0;
    if (n == 0) {
        nets_message("No networks found");
        lv_free(aps);
        return;
    }
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    lv_obj_clean(sheet_nets);
    for (int i = 0; i < n; i++) {
        bool joined = st.state == WIFI_SVC_CONNECTED && lv_strcmp(st.ssid, aps[i].ssid) == 0;
        lv_obj_t *row = lv_obj_create(sheet_nets);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, lv_pct(100), 44);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_PRESS_LOCK);        // sliding off a row is not a tap
        if (!joined) {
            lv_obj_add_event_cb(row, net_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)aps[i].secure);
        }
        const char *text[3] = { LV_SYMBOL_WIFI, aps[i].ssid, joined ? LV_SYMBOL_OK : aps[i].secure ? "" : "open" };
        for (int j = 0; j < 3; j++) {
            lv_obj_t *lbl = lv_label_create(row);
            lv_label_set_text(lbl, text[j]);
            lv_obj_set_style_text_font(lbl, j == 2 && !joined ? &ui_font_14 : &ui_font_20, 0);
            uint32_t color = j == 1 ? UI_COLOR_TEXT : j == 0 && aps[i].rssi <= -70 ? ui_palette()->icon_off : UI_COLOR_ACCENT;
            lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
            lv_obj_align(lbl, j == 2 ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, j == 1 ? 42 : j == 0 ? 6 : -8, 0);
            if (j == 1) {
                lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);
                lv_obj_set_size(lbl, 270, lv_font_get_line_height(&ui_font_20));
            }
        }
    }
    lv_free(aps);
}

static void sheet_update_bt(void)
{
    bt_svc_status_t st;
    bt_svc_get_status(&st);
    if (sheet_sw_lbl) {
        set_text(sheet_sw_lbl, st.enabled ? "On" : "Off");
    }
    if (sheet_info_lbl) {
        set_text(sheet_info_lbl, st.connected ? "Device connected over BLE."
                               : st.enabled   ? "Visible as Anna Hub for pairing."
                                              : "Bluetooth is off. Turning it off frees ~38 KB internal RAM.");
    }
}

static void sheet_wifi_sw(lv_event_t *e)
{
    wifi_svc_set_enabled(lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED));
    quick_panel_refresh();
}

static void report_bt_error(esp_err_t err)
{
    if (err != ESP_OK) {
        notif_shade_push(LV_SYMBOL_BLUETOOTH, "Bluetooth",
                         err == ESP_ERR_NO_MEM          ? "Not enough memory for Bluetooth, try again"
                         : err == ESP_ERR_INVALID_STATE ? "Bluetooth is not available right now"
                                                        : "Bluetooth error", true);
    }
}

static void sheet_bt_sw(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    esp_err_t err = bt_svc_set_enabled(lv_obj_has_state(sw, LV_STATE_CHECKED));
    quick_panel_refresh();
    report_bt_error(err);
    bt_svc_status_t st;
    bt_svc_get_status(&st);
    lv_obj_set_state(sw, LV_STATE_CHECKED, st.enabled);
    sheet_update_bt();
}

static void sheet_sound_sw(lv_event_t *e)
{
    bool on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    ui_sound_set_enabled(on);
    ui_sound_beep(1);
    quick_panel_refresh();
    if (sheet_sw_lbl) {
        set_text(sheet_sw_lbl, on ? "Sound on" : "Muted");
    }
}

static void sheet_beep_clicked(lv_event_t *e)
{
    ui_sound_beep(1);
}

static const char *sd_friendly_text(sd_state_t st)
{
    switch (st) {
    case SD_STATE_MOUNTED:
    case SD_STATE_BUSY:        return "Card ready";
    case SD_STATE_EJECTED:     return "Card can be removed";
    case SD_STATE_NO_CARD:     return "No card";
    case SD_STATE_NEEDS_FAT32: return "Needs FAT32 format";
    default:                   return "Card cannot be read";
    }
}

static void sheet_update_sd(void)
{
    if (sheet_tile != SD || !sheet_info_lbl) {
        return;
    }
    sd_status_t sd;
    sd_svc_get_status(&sd);
    bool mounted = sd.state == SD_STATE_MOUNTED || sd.state == SD_STATE_BUSY;
    char text[64];
    if (sd_mounting && !mounted) {
        lv_snprintf(text, sizeof(text), "Mounting...");
    } else if (mounted && sd.total_bytes > 0) {
        unsigned free_x10 = (unsigned)(sd.free_bytes * 10 >> 30);
        unsigned total_x10 = (unsigned)(sd.total_bytes * 10 >> 30);
        lv_snprintf(text, sizeof(text), "Card ready\n%u.%u GB free of %u.%u GB",
                    free_x10 / 10, free_x10 % 10, total_x10 / 10, total_x10 % 10);
    } else {
        lv_snprintf(text, sizeof(text), "%s", sd_friendly_text(sd.state));
    }
    set_text(sheet_info_lbl, text);
    if (sheet_sd_btn && sheet_sd_btn_lbl) {
        bool active = mounted && !sd_mounting;
        lv_obj_set_style_bg_color(sheet_sd_btn, lv_color_hex(active ? UI_COLOR_ACCENT : UI_COLOR_TRACK), 0);
        lv_obj_set_style_text_color(sheet_sd_btn_lbl, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);
        set_text(sheet_sd_btn_lbl, sd_mounting ? "Mounting..."
                                 : mounted     ? LV_SYMBOL_EJECT "  Eject card"
                                               : LV_SYMBOL_REFRESH "  Mount card");
    }
}

static void sheet_sd_action(lv_event_t *e)
{
    bool mounted = sd_svc_is_mounted();
    if (!mounted) {
        sd_mounting = true;
    }
    esp_err_t err = mounted ? sd_svc_eject(false) : sd_svc_mount(false);
    if (err != ESP_OK) {
        sd_mounting = false;
        ui_toast_show("The card is busy, try again");
    }
    sheet_update_sd();
    quick_panel_refresh();
}

static void sheet_look_clicked(lv_event_t *e)
{
    ui_look_mode_t mode = (ui_look_mode_t)(uintptr_t)lv_event_get_user_data(e);
    ui_look_mode_set(mode);
    lv_async_call(sheet_reopen_async, (void *)(intptr_t)NIGHT);
}

static lv_obj_t *sheet_switch_row(lv_obj_t *parent, const char *text, bool on, lv_event_cb_t cb)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), 48);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, &ui_font_20, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT), 0);
    sheet_sw_lbl = lbl;

    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 64, 34);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_state(sw, LV_STATE_CHECKED, on);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return row;
}

static lv_obj_t *sheet_option_btn(lv_obj_t *parent, const char *title, const char *sub, bool active,
                                  lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, lv_pct(100), 50);
    lv_obj_set_style_radius(btn, 16, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(active ? UI_COLOR_ACCENT : UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(btn, 16, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);

    lv_obj_t *l1 = lv_label_create(btn);
    lv_label_set_text(l1, title);
    lv_obj_set_style_text_font(l1, &ui_font_16, 0);
    lv_obj_set_style_text_color(l1, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);

    if (sub) {
        lv_obj_t *l2 = lv_label_create(btn);
        lv_label_set_text(l2, sub);
        lv_obj_set_style_text_font(l2, &ui_font_14, 0);
        lv_obj_set_style_text_color(l2, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    }
    return btn;
}

static void sheet_open(int tile_id)
{
    sheet_close();
    sheet_tile = tile_id;

    sheet = lv_obj_create(panel);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_size(sheet, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(sheet, 0, 0);
    lv_obj_set_style_bg_color(sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sheet, ui_night_is_enabled() ? LV_OPA_80 : LV_OPA_70, 0);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(sheet, sheet_scrim_clicked, LV_EVENT_CLICKED, NULL);

    const char *heading = tile_id == WIFI  ? "WiFi"
                        : tile_id == BT    ? "Bluetooth"
                        : tile_id == SD    ? "MicroSD"
                        : tile_id == SOUND ? "Sound"
                                           : "Appearance";
    const char *details_topic = tile_id == WIFI  ? "wifi"
                              : tile_id == BT    ? "bt"
                              : tile_id == SD    ? "storage"
                              : tile_id == SOUND ? "display"
                              : tile_id == NIGHT ? "display"
                                                 : NULL;

    lv_obj_t *title = lv_label_create(sheet);
    lv_label_set_text(title, heading);
    lv_obj_set_style_text_font(title, &ui_font_24, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 52);

    lv_obj_t *card = lv_obj_create(sheet);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 412, 326);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 100);
    lv_obj_set_style_radius(card, 28, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(ui_palette()->glass_border), 0);
    lv_obj_set_style_border_opa(card, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *body = lv_obj_create(card);
    lv_obj_remove_style_all(body);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, 10, 0);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);

    if (tile_id == WIFI) {
        wifi_svc_status_t st;
        wifi_svc_get_status(&st);
        sheet_switch_row(body, st.state != WIFI_SVC_OFF ? "On" : "Off", st.state != WIFI_SVC_OFF, sheet_wifi_sw);
        sheet_info_lbl = lv_label_create(body);
        lv_obj_set_width(sheet_info_lbl, lv_pct(100));
        lv_label_set_long_mode(sheet_info_lbl, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(sheet_info_lbl, &ui_font_16, 0);
        lv_obj_set_style_text_color(sheet_info_lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        sheet_update_wifi();
        lv_obj_set_style_pad_row(body, 4, 0);
        sheet_nets = lv_obj_create(body);
        lv_obj_remove_style_all(sheet_nets);
        lv_obj_set_width(sheet_nets, lv_pct(100));
        lv_obj_set_flex_grow(sheet_nets, 1);
        lv_obj_set_flex_flow(sheet_nets, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scroll_dir(sheet_nets, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(sheet_nets, LV_SCROLLBAR_MODE_OFF);
        lv_obj_remove_flag(sheet_nets, LV_OBJ_FLAG_GESTURE_BUBBLE);     // scrolling must not close the card
        sheet_scan = SCAN_WANTED;
        sheet_scan_try();
    } else if (tile_id == BT) {
        bt_svc_status_t st;
        bt_svc_get_status(&st);
        sheet_switch_row(body, st.enabled ? "On" : "Off", st.enabled, sheet_bt_sw);
        sheet_info_lbl = lv_label_create(body);
        lv_obj_set_width(sheet_info_lbl, lv_pct(100));
        lv_label_set_long_mode(sheet_info_lbl, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(sheet_info_lbl, &ui_font_16, 0);
        lv_obj_set_style_text_color(sheet_info_lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        sheet_update_bt();
    } else if (tile_id == NIGHT) {
        ui_look_mode_t cur = ui_look_mode_get();
        sheet_option_btn(body, "Day (Default)", "Light dawn ridge", cur == UI_LOOK_DAY,
                         sheet_look_clicked, (void *)(uintptr_t)UI_LOOK_DAY);
        sheet_option_btn(body, "Night", "Dark ridge look", cur == UI_LOOK_NIGHT,
                         sheet_look_clicked, (void *)(uintptr_t)UI_LOOK_NIGHT);
        sheet_option_btn(body, "Auto", "Night 18:00 - 06:00", cur == UI_LOOK_AUTO,
                         sheet_look_clicked, (void *)(uintptr_t)UI_LOOK_AUTO);
    } else if (tile_id == SOUND) {
        bool on = ui_sound_is_enabled();
        sheet_switch_row(body, on ? "Sound on" : "Muted", on, sheet_sound_sw);
        sheet_option_btn(body, LV_SYMBOL_VOLUME_MAX "  Test beep", on ? "Tap to hear" : "Unmute first",
                         false, sheet_beep_clicked, NULL);
    } else if (tile_id == SD) {
        sheet_info_lbl = lv_label_create(body);
        lv_obj_set_width(sheet_info_lbl, lv_pct(100));
        lv_label_set_long_mode(sheet_info_lbl, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(sheet_info_lbl, &ui_font_16, 0);
        lv_obj_set_style_text_color(sheet_info_lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        sheet_sd_btn = sheet_option_btn(body, LV_SYMBOL_REFRESH "  Mount card",
                                        NULL, false, sheet_sd_action, NULL);
        sheet_sd_btn_lbl = lv_obj_get_child(sheet_sd_btn, 0);
        sheet_update_sd();
    }

    // Footer: Details | Done
    lv_obj_t *footer = lv_obj_create(card);
    lv_obj_remove_style_all(footer);
    lv_obj_set_size(footer, lv_pct(100), 48);
    lv_obj_set_style_border_width(footer, 1, 0);
    lv_obj_set_style_border_side(footer, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(footer, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_pad_top(footer, 8, 0);
    lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    if (details_topic) {
        lv_obj_t *b1 = lv_obj_create(footer);
        lv_obj_remove_style_all(b1);
        lv_obj_set_size(b1, 160, 40);
        lv_obj_set_style_radius(b1, 14, 0);
        lv_obj_set_style_bg_color(b1, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b1, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(b1, sheet_details_clicked, LV_EVENT_CLICKED, (void *)details_topic);
        lv_obj_t *l1 = lv_label_create(b1);
        lv_label_set_text(l1, "Details");
        lv_obj_set_style_text_font(l1, &ui_font_20, 0);
        lv_obj_set_style_text_color(l1, lv_color_hex(UI_COLOR_ACCENT), 0);
        lv_obj_center(l1);
    }
    lv_obj_t *b2 = lv_obj_create(footer);
    lv_obj_remove_style_all(b2);
    lv_obj_set_size(b2, 160, 40);
    lv_obj_set_style_radius(b2, 14, 0);
    lv_obj_set_style_bg_color(b2, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b2, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b2, sheet_done_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l2 = lv_label_create(b2);
    lv_label_set_text(l2, "Done");
    lv_obj_set_style_text_font(l2, &ui_font_20, 0);
    lv_obj_set_style_text_color(l2, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(l2);
}

static void tile_long_pressed(lv_event_t *e)
{
    lv_indev_wait_release(lv_indev_active());   // releasing the finger must not click the sheet
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    sheet_open(id);
}

/* ---------- actions ---------- */

static void wifi_clicked(lv_event_t *e)
{
    wifi_svc_set_enabled(!wifi_svc_is_enabled());
    quick_panel_refresh();
}

static void bt_clicked(lv_event_t *e)
{
    esp_err_t err = bt_svc_set_enabled(!bt_svc_is_enabled());
    quick_panel_refresh();
    report_bt_error(err);
}

static void sd_clicked(lv_event_t *e)
{
    bool mounted = sd_svc_is_mounted();
    if (!mounted) {
        sd_mounting = true;
    }
    esp_err_t err = mounted ? sd_svc_eject(false) : sd_svc_mount(false);
    if (err != ESP_OK) {
        sd_mounting = false;
        ui_toast_show("The card is busy, try again");
    }
    quick_panel_refresh();
}

static void screen_off_clicked(lv_event_t *e)
{
    ui_screen_off();
}

static void sound_clicked(lv_event_t *e)
{
    ui_sound_set_enabled(!ui_sound_is_enabled());
    ui_sound_beep(1);           // silent when it was just turned off
    quick_panel_refresh();
}

static void night_clicked(lv_event_t *e)
{
    // Tap switches between Day and Night; long-press picks Day / Night / Auto
    ui_night_set_enabled(!ui_night_is_enabled());
}

/* ---------- building ---------- */

static lv_obj_t *label_at(lv_obj_t *parent, int x, int y, int w, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_size(lbl, w, lv_font_get_line_height(font));
    lv_obj_set_pos(lbl, x, y);
    return lbl;
}

static void plate_create(int id, lv_event_cb_t tap_cb, bool has_long_press)
{
    const rect_t *r = &plates[id];
    lv_obj_t *obj = lv_obj_create(panel);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, r->x, r->y);
    lv_obj_set_size(obj, r->w, r->h);
    lv_obj_set_style_radius(obj, r->radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);      // until the picture is there
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
    if (tap_cb || has_long_press) {
        lv_obj_set_style_bg_color(obj, lv_color_white(), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(obj, LV_OPA_30, LV_STATE_PRESSED);
    }
    if (tap_cb) {
        lv_obj_add_event_cb(obj, tap_cb, has_long_press ? LV_EVENT_SHORT_CLICKED : LV_EVENT_CLICKED, NULL);
    }
    if (has_long_press) {
        lv_obj_add_event_cb(obj, tile_long_pressed, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)id);
    }
    plate_obj[id] = obj;
}

static void tile_create(int id, const char *symbol, const char *name, lv_event_cb_t cb,
                        bool compact, bool has_long_press)
{
    plate_create(id, cb, has_long_press);
    lv_obj_t *obj = plate_obj[id];
    tiles[id].compact = compact;

    int chip_sz = compact ? CHIP_SMALL : CHIP;
    lv_obj_t *chip = lv_obj_create(obj);
    lv_obj_remove_style_all(chip);
    lv_obj_set_size(chip, chip_sz, chip_sz);
    lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_remove_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *icon = lv_label_create(chip);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, compact ? &ui_font_20 : &ui_font_24, 0);
    lv_obj_center(icon);

    if (compact) {
        lv_obj_set_pos(chip, (plates[id].w - chip_sz) / 2, 10);
        tiles[id].title = label_at(obj, 6, 58, plates[id].w - 12, &ui_font_16, UI_COLOR_TEXT, name);
        lv_obj_set_style_text_align(tiles[id].title, LV_TEXT_ALIGN_CENTER, 0);
        tiles[id].state = label_at(obj, 6, 77, plates[id].w - 12, &ui_font_14, UI_COLOR_TEXT_DIM, "");
        lv_obj_set_style_text_align(tiles[id].state, LV_TEXT_ALIGN_CENTER, 0);
    } else {
        int y = id == SD ? 14 : (plates[id].h - CHIP) / 2;
        int text_w = id == SD ? 220 : plates[id].w - 80 - 12;
        lv_obj_set_pos(chip, 16, y);
        tiles[id].title = label_at(obj, 80, y + 2, text_w, &ui_font_20, UI_COLOR_TEXT, name);
        tiles[id].state = label_at(obj, 80, y + 29, text_w, &ui_font_16, UI_COLOR_TEXT_DIM, "");
    }
    tiles[id].chip = chip;
    tiles[id].icon = icon;
}

static void tile_set(int id, bool on, const char *state)
{
    lv_color_t bg = lv_color_hex(on ? UI_COLOR_ACCENT : UI_COLOR_TRACK);
    lv_color_t fg = on ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT);
    if (!lv_color_eq(lv_obj_get_style_bg_color(tiles[id].chip, 0), bg)) {
        lv_obj_set_style_bg_color(tiles[id].chip, bg, 0);
    }
    if (!lv_color_eq(lv_obj_get_style_text_color(tiles[id].icon, 0), fg)) {
        lv_obj_set_style_text_color(tiles[id].icon, fg, 0);
    }
    set_text(tiles[id].state, state);
}

static void sd_create(void)
{
    tile_create(SD, LV_SYMBOL_SD_CARD, "MicroSD", NULL, false, true);
    lv_obj_t *obj = plate_obj[SD];

    sd_btn = lv_button_create(obj);
    lv_obj_set_size(sd_btn, 124, 52);
    lv_obj_set_pos(sd_btn, plates[SD].w - 124 - 16, 14);
    lv_obj_set_style_radius(sd_btn, 20, 0);
    lv_obj_set_style_shadow_width(sd_btn, 0, 0);
    lv_obj_set_style_bg_color(sd_btn, lv_color_hex(ui_palette()->glass_bg), 0);
    lv_obj_set_style_bg_opa(sd_btn, LV_OPA_70, 0);
    lv_obj_set_style_text_color(sd_btn, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_set_style_text_font(sd_btn, &ui_font_16, 0);
    lv_obj_add_event_cb(sd_btn, sd_clicked, LV_EVENT_CLICKED, NULL);
    sd_btn_text = lv_label_create(sd_btn);
    lv_label_set_text(sd_btn_text, "");
    lv_obj_center(sd_btn_text);

    sd_bar = lv_bar_create(obj);
    lv_obj_set_size(sd_bar, plates[SD].w - 36, 10);
    lv_obj_set_pos(sd_bar, 18, 86);
    lv_obj_set_style_bg_color(sd_bar, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(sd_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(sd_bar, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);
}

static void system_create(void)
{
    static const char *const names[] = { "RAM free", "PSRAM free", "Uptime", "Firmware" };
    plate_create(SYSTEM, NULL, false);
    for (int i = 0; i < 4; i++) {
        int x = 8 + i * 108;
        sys_name[i] = label_at(plate_obj[SYSTEM], x, 14, 108, &ui_font_14, UI_COLOR_TEXT_DIM, names[i]);
        lv_obj_set_style_text_align(sys_name[i], LV_TEXT_ALIGN_CENTER, 0);
        sys_value[i] = label_at(plate_obj[SYSTEM], x, 38, 108, &ui_font_16, UI_COLOR_TEXT, "");
        lv_obj_set_style_text_align(sys_value[i], LV_TEXT_ALIGN_CENTER, 0);
    }
}

static void refresh_tick(lv_timer_t *t)
{
    quick_panel_refresh();
}

void quick_panel_create(void)
{
    panel = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, UI_SCREEN_W, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(panel, panel_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_move_to_index(panel, 0);             // the status bar stays on top

    page_img = lv_image_create(panel);
    lv_obj_set_pos(page_img, 0, 0);

    tile_create(WIFI, LV_SYMBOL_WIFI, "WiFi", wifi_clicked, false, true);
    tile_create(BT, LV_SYMBOL_BLUETOOTH, "Bluetooth", bt_clicked, false, true);
    sd_create();
    tile_create(SCREEN_OFF, LV_SYMBOL_EYE_CLOSE, "Screen off", screen_off_clicked, true, false);
    tile_create(SOUND, LV_SYMBOL_VOLUME_MAX, "Sound", sound_clicked, true, true);
    tile_create(NIGHT, LV_SYMBOL_TINT, "Night", night_clicked, true, true);
    system_create();
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);

    refresh_timer = lv_timer_create(refresh_tick, REFRESH_MS, NULL);
    lv_timer_pause(refresh_timer);
    page_request_draw();
}

void quick_panel_apply_theme(void)
{
    if (!panel) {
        return;
    }
    lv_obj_set_style_bg_color(panel, lv_color_hex(UI_COLOR_BG), 0);
    for (int i = 0; i < PLATES; i++) {
        lv_obj_set_style_bg_color(plate_obj[i], lv_color_hex(UI_COLOR_SURFACE), 0);
        if (!page_dsc) {
            lv_obj_set_style_bg_opa(plate_obj[i], LV_OPA_COVER, 0);
        }
        if (tiles[i].title) {
            lv_obj_set_style_text_color(tiles[i].title, lv_color_hex(UI_COLOR_TEXT), 0);
            lv_obj_set_style_text_color(tiles[i].state, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        }
    }
    lv_obj_set_style_bg_color(sd_btn, lv_color_hex(ui_palette()->glass_bg), 0);
    lv_obj_set_style_text_color(sd_btn, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_set_style_bg_color(sd_bar, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_color(sd_bar, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);
    for (int i = 0; i < 4; i++) {
        lv_obj_set_style_text_color(sys_name[i], lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_set_style_text_color(sys_value[i], lv_color_hex(UI_COLOR_TEXT), 0);
    }
    quick_panel_refresh();
    page_request_draw();
}

/* ---------- live state ---------- */

static void refresh_sd(void)
{
    sd_status_t sd;
    sd_svc_get_status(&sd);
    bool mounted = sd.state == SD_STATE_MOUNTED || sd.state == SD_STATE_BUSY;
    char text[48];
    if (sd_mounting && !mounted) {
        lv_snprintf(text, sizeof(text), "Mounting...");
        lv_bar_set_value(sd_bar, 0, LV_ANIM_OFF);
    } else if (mounted && sd.total_bytes > 0) {
        unsigned free_x10 = (unsigned)(sd.free_bytes * 10 >> 30), total_x10 = (unsigned)(sd.total_bytes * 10 >> 30);
        lv_snprintf(text, sizeof(text), "%u.%u GB free of %u.%u GB",
                    free_x10 / 10, free_x10 % 10, total_x10 / 10, total_x10 % 10);
        lv_bar_set_value(sd_bar, 100 - (int)(sd.free_bytes * 100 / sd.total_bytes), LV_ANIM_OFF);
    } else {
        lv_snprintf(text, sizeof(text), "%s", sd_friendly_text(sd.state));
        lv_bar_set_value(sd_bar, 0, LV_ANIM_OFF);
    }
    tile_set(SD, mounted, text);
    set_text(sd_btn_text, sd_mounting && !mounted ? "Mounting..."
                        : mounted                 ? LV_SYMBOL_EJECT "  Eject"
                                                  : LV_SYMBOL_REFRESH "  Mount");
}

void quick_panel_sd_changed(void)
{
    sd_mounting = false;
    quick_panel_refresh();
}

static void refresh_system(void)
{
    char text[24];
    lv_snprintf(text, sizeof(text), "%u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    set_text(sys_value[0], text);
    unsigned mb_x10 = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / (1024 * 1024 / 10));
    lv_snprintf(text, sizeof(text), "%u.%u MB", mb_x10 / 10, mb_x10 % 10);
    set_text(sys_value[1], text);
    unsigned min = (unsigned)(esp_timer_get_time() / 60000000);
    if (min >= 24 * 60) {
        lv_snprintf(text, sizeof(text), "%u d %u h", min / 1440, min / 60 % 24);
    } else if (min >= 60) {
        lv_snprintf(text, sizeof(text), "%u h %u m", min / 60, min % 60);
    } else {
        lv_snprintf(text, sizeof(text), "%u min", min);
    }
    set_text(sys_value[2], text);
    set_text(sys_value[3], esp_app_get_description()->version);
}

void quick_panel_refresh(void)
{
    if (!panel || !is_open) {
        return;
    }
    wifi_svc_status_t wifi;
    wifi_svc_get_status(&wifi);
    tile_set(WIFI, wifi.state != WIFI_SVC_OFF, wifi.state == WIFI_SVC_OFF         ? "Off"
                                               : wifi.state == WIFI_SVC_CONNECTED ? wifi.ssid
                                               : wifi.state == WIFI_SVC_NOT_SET   ? "Not set up"
                                               : wifi.state == WIFI_SVC_FAILED    ? (wifi.fail_reason ? wifi.fail_reason : "Failed")
                                                                                  : "Connecting...");
    bt_svc_status_t bt;
    bt_svc_get_status(&bt);
    tile_set(BT, bt.enabled, bt.connected ? "Connected" : bt.pairing ? "Pairing..." : bt.enabled ? "On" : "Off");
    refresh_sd();
    tile_set(SCREEN_OFF, false, "Tap to wake");
    bool sound = ui_sound_is_enabled();
    tile_set(SOUND, sound, sound ? "On" : "Muted");
    set_text(tiles[SOUND].icon, sound ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE);
    ui_look_mode_t mode = ui_look_mode_get();
    bool night = ui_night_is_enabled();
    tile_set(NIGHT, night, mode == UI_LOOK_AUTO ? (night ? "Auto (On)" : "Auto (Off)") : (night ? "On" : "Off"));
    refresh_system();
    if (sheet_tile == WIFI) {
        sheet_update_wifi();
        sheet_scan_try();
    } else if (sheet_tile == SD) {
        sheet_update_sd();
    }
}
