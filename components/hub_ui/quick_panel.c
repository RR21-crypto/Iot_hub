/*
 * Control Center. The page with its glass plates is one picture drawn in the background after
 * boot; only texts, round icons and the storage bar are LVGL objects on top of it.
 *
 * It opens like a curtain: the content stands still and the visible height grows, so each frame
 * only draws the new strip instead of moving the full screen.
 */
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "services/bt_svc.h"
#include "services/sd_svc.h"
#include "services/wifi_svc.h"
#include "ui/ridge.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "ui/quick_panel.h"

#define ANIM_MS         240
#define MAX_STEP        60          // rows per frame: a taller strip takes longer than 33 ms to draw
#define REFRESH_MS      1000
#define CHIP            52
#define PLATE_RADIUS    28

typedef struct {
    lv_obj_t *chip;
    lv_obj_t *icon;
    lv_obj_t *state;
} tile_t;

typedef struct {
    int x, y, w, h, radius;
} rect_t;

enum { WIFI, BT, SD, SCREEN_OFF, SOUND, SYSTEM, PLATES };

static const rect_t plates[PLATES] = {
    [WIFI]       = { 16, 46, 216, 96, PLATE_RADIUS },
    [BT]         = { 248, 46, 216, 96, PLATE_RADIUS },
    [SD]         = { 16, 156, 448, 128, PLATE_RADIUS },
    [SCREEN_OFF] = { 16, 298, 216, 80, PLATE_RADIUS },
    [SOUND]      = { 248, 298, 216, 80, PLATE_RADIUS },
    [SYSTEM]     = { 16, 392, 448, 72, 20 },
};

static lv_obj_t *panel;         // clips the page; its height is animated
static lv_obj_t *page_img;
static lv_obj_t *plate_obj[PLATES];
static tile_t tiles[PLATES];
static lv_obj_t *sd_btn, *sd_btn_text, *sd_bar;
static lv_obj_t *sys_value[4];
static lv_timer_t *refresh_timer;
static bool is_open;

static void set_text(lv_obj_t *label, const char *text)
{
    if (lv_strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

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
    if (!img) {
        return;                 // keep the plain look
    }
    lv_image_set_src(page_img, img);
    for (int i = 0; i < PLATES; i++) {
        lv_obj_set_style_bg_opa(plate_obj[i], LV_OPA_TRANSP, 0);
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
    is_open = false;
    lv_timer_pause(refresh_timer);
    curtain(0);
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
        quick_panel_close();
    }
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
    if (err == ESP_ERR_NO_MEM) {
        ui_toast_show("Not enough memory for Bluetooth, try again");
    } else if (err == ESP_ERR_INVALID_STATE) {
        ui_toast_show("Bluetooth is not available right now");
    } else if (err != ESP_OK) {
        ui_toast_show("Bluetooth error");
    }
}

static void sd_clicked(lv_event_t *e)
{
    esp_err_t err = sd_svc_is_mounted() ? sd_svc_eject(false) : sd_svc_mount(false);
    if (err != ESP_OK) {
        ui_toast_show("The card is busy, try again");
    }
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

static void plate_create(int id, lv_event_cb_t cb)
{
    const rect_t *r = &plates[id];
    lv_obj_t *obj = lv_obj_create(panel);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, r->x, r->y);
    lv_obj_set_size(obj, r->w, r->h);
    lv_obj_set_style_radius(obj, r->radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);      // until the picture is there
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    if (cb) {
        lv_obj_set_style_bg_color(obj, lv_color_white(), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(obj, LV_OPA_40, LV_STATE_PRESSED);
        lv_obj_add_event_cb(obj, cb, LV_EVENT_CLICKED, NULL);
    }
    plate_obj[id] = obj;
}

static void tile_create(int id, const char *symbol, const char *name, lv_event_cb_t cb)
{
    plate_create(id, cb);
    lv_obj_t *obj = plate_obj[id];
    int y = id == SD ? 16 : (plates[id].h - CHIP) / 2;
    int text_w = id == SD ? 220 : plates[id].w - 80 - 12;

    lv_obj_t *chip = lv_obj_create(obj);
    lv_obj_remove_style_all(chip);
    lv_obj_set_pos(chip, 16, y);
    lv_obj_set_size(chip, CHIP, CHIP);
    lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_remove_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *icon = lv_label_create(chip);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, &ui_font_24, 0);
    lv_obj_center(icon);

    label_at(obj, 80, y + 2, text_w, &ui_font_20, UI_COLOR_TEXT, name);
    tiles[id].state = label_at(obj, 80, y + 29, text_w, &ui_font_16, UI_COLOR_TEXT_DIM, "");
    tiles[id].chip = chip;
    tiles[id].icon = icon;
}

static void tile_set(int id, bool on, const char *state)
{
    lv_color_t bg = lv_color_hex(on ? UI_COLOR_ACCENT : UI_COLOR_TRACK);
    if (!lv_color_eq(lv_obj_get_style_bg_color(tiles[id].chip, 0), bg)) {
        lv_obj_set_style_bg_color(tiles[id].chip, bg, 0);
        lv_obj_set_style_text_color(tiles[id].icon, on ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);
    }
    set_text(tiles[id].state, state);
}

static void sd_create(void)
{
    tile_create(SD, LV_SYMBOL_SD_CARD, "MicroSD", NULL);
    lv_obj_t *obj = plate_obj[SD];

    sd_btn = lv_button_create(obj);
    lv_obj_set_size(sd_btn, 124, 56);
    lv_obj_set_pos(sd_btn, plates[SD].w - 124 - 16, 14);
    lv_obj_set_style_radius(sd_btn, 20, 0);
    lv_obj_set_style_shadow_width(sd_btn, 0, 0);
    lv_obj_set_style_bg_color(sd_btn, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(sd_btn, LV_OPA_60, 0);
    lv_obj_set_style_text_color(sd_btn, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_set_style_text_font(sd_btn, &ui_font_16, 0);
    lv_obj_add_event_cb(sd_btn, sd_clicked, LV_EVENT_CLICKED, NULL);
    sd_btn_text = lv_label_create(sd_btn);
    lv_label_set_text(sd_btn_text, "");
    lv_obj_center(sd_btn_text);

    sd_bar = lv_bar_create(obj);
    lv_obj_set_size(sd_bar, plates[SD].w - 36, 10);
    lv_obj_set_pos(sd_bar, 18, 96);
    lv_obj_set_style_bg_color(sd_bar, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(sd_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(sd_bar, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);
}

static void system_create(void)
{
    static const char *const names[] = { "RAM free", "PSRAM free", "Uptime", "Firmware" };
    plate_create(SYSTEM, NULL);
    for (int i = 0; i < 4; i++) {
        int x = 8 + i * 108;
        lv_obj_t *name = label_at(plate_obj[SYSTEM], x, 13, 108, &ui_font_14, UI_COLOR_TEXT_DIM, names[i]);
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
        sys_value[i] = label_at(plate_obj[SYSTEM], x, 36, 108, &ui_font_16, UI_COLOR_TEXT, "");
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

    tile_create(WIFI, LV_SYMBOL_WIFI, "WiFi", wifi_clicked);
    tile_create(BT, LV_SYMBOL_BLUETOOTH, "Bluetooth", bt_clicked);
    sd_create();
    tile_create(SCREEN_OFF, LV_SYMBOL_EYE_CLOSE, "Screen off", screen_off_clicked);
    tile_create(SOUND, LV_SYMBOL_VOLUME_MAX, "Sound", sound_clicked);
    system_create();
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);

    refresh_timer = lv_timer_create(refresh_tick, REFRESH_MS, NULL);
    lv_timer_pause(refresh_timer);
    ridge_draw_async(draw_page, page_ready);
}

/* ---------- live state ---------- */

static void refresh_sd(void)
{
    sd_status_t sd;
    sd_svc_get_status(&sd);
    bool mounted = sd.state == SD_STATE_MOUNTED || sd.state == SD_STATE_BUSY;
    char text[48];
    if (mounted && sd.total_bytes > 0) {
        unsigned free_x10 = (unsigned)(sd.free_bytes * 10 >> 30), total_x10 = (unsigned)(sd.total_bytes * 10 >> 30);
        lv_snprintf(text, sizeof(text), "%u.%u GB free of %u.%u GB",
                    free_x10 / 10, free_x10 % 10, total_x10 / 10, total_x10 % 10);
        lv_bar_set_value(sd_bar, 100 - (int)(sd.free_bytes * 100 / sd.total_bytes), LV_ANIM_OFF);
    } else {
        lv_snprintf(text, sizeof(text), "%s", mounted                             ? "Mounted"
                                              : sd.state == SD_STATE_EJECTED     ? "Safe to remove"
                                              : sd.state == SD_STATE_NO_CARD     ? "No card"
                                              : sd.state == SD_STATE_NEEDS_FAT32 ? "Needs FAT32 format"
                                                                                 : "Card cannot be read");
        lv_bar_set_value(sd_bar, 0, LV_ANIM_OFF);
    }
    tile_set(SD, mounted, text);
    set_text(sd_btn_text, mounted ? LV_SYMBOL_EJECT "  Eject" : LV_SYMBOL_REFRESH "  Mount");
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
                                                                                  : "Connecting...");
    bt_svc_status_t bt;
    bt_svc_get_status(&bt);
    tile_set(BT, bt.enabled, bt.connected ? "Connected" : bt.enabled ? "Visible" : "Off");
    refresh_sd();
    tile_set(SCREEN_OFF, false, "Tap to wake");
    bool sound = ui_sound_is_enabled();
    tile_set(SOUND, sound, sound ? "On" : "Muted");
    set_text(tiles[SOUND].icon, sound ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE);
    refresh_system();
}
