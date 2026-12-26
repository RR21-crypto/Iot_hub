/*
 * Status bar on the top layer: date, WiFi and Bluetooth icons, and the island with the clock.
 */
#include <string.h>
#include "hub_config.h"
#include "ui/island.h"
#include "ui/ui_common.h"
#include "ui/statusbar.h"

static lv_obj_t *lbl_date;
static lv_obj_t *notif_dot;
static lv_obj_t *lbl_wifi;
static lv_obj_t *lbl_bt;
static bool wifi_on, bt_on, bt_conn;
static int notif_unread;

static lv_obj_t *icon_create(lv_obj_t *bar, const char *symbol, int x)
{
    lv_obj_t *lbl = lv_label_create(bar);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, &ui_font_20, 0);
    lv_obj_align(lbl, LV_ALIGN_RIGHT_MID, x, 0);
    return lbl;
}

void statusbar_create(void)
{
    lv_obj_t *bar = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, UI_SCREEN_W, UI_STATUSBAR_H);
    lv_obj_set_style_pad_hor(bar, 16, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    lbl_date = lv_label_create(bar);
    lv_label_set_text(lbl_date, APP_DISPLAY_NAME);      // until the time is known
    lv_obj_set_style_text_font(lbl_date, &ui_font_14, 0);
    lv_obj_align(lbl_date, LV_ALIGN_LEFT_MID, 0, 0);

    notif_dot = lv_obj_create(bar);
    lv_obj_remove_style_all(notif_dot);
    lv_obj_set_size(notif_dot, 8, 8);
    lv_obj_set_style_radius(notif_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(notif_dot, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_set_style_bg_opa(notif_dot, LV_OPA_COVER, 0);
    lv_obj_align(notif_dot, LV_ALIGN_LEFT_MID, 96, 0);
    lv_obj_add_flag(notif_dot, LV_OBJ_FLAG_HIDDEN);

    lbl_wifi = icon_create(bar, LV_SYMBOL_WIFI, 0);
    lbl_bt = icon_create(bar, LV_SYMBOL_BLUETOOTH, -32);
    island_create();
    statusbar_set_wifi(false);
    statusbar_set_bt(false, false);
}

void statusbar_set_time(const struct tm *now)
{
    island_set_time(now);
    if (now) {
        char date[16];
        strftime(date, sizeof(date), "%a %e %b", now);
        if (strcmp(lv_label_get_text(lbl_date), date) != 0) {
            lv_label_set_text(lbl_date, date);
        }
    }
}

void statusbar_set_wifi(bool connected)
{
    wifi_on = connected;
    if (lbl_wifi) {
        lv_obj_set_style_text_color(lbl_wifi, lv_color_hex(connected ? UI_COLOR_TEXT : ui_palette()->icon_off), 0);
    }
}

void statusbar_set_bt(bool enabled, bool connected)
{
    bt_on = enabled;
    bt_conn = connected;
    if (lbl_bt) {
        uint32_t color = connected ? UI_COLOR_ACCENT : enabled ? UI_COLOR_TEXT : ui_palette()->icon_off;
        lv_obj_set_style_text_color(lbl_bt, lv_color_hex(color), 0);
    }
}

void statusbar_set_notif_count(int unread)
{
    notif_unread = unread;
    if (!notif_dot) {
        return;
    }
    lv_obj_set_style_bg_color(notif_dot, lv_color_hex(UI_COLOR_ACCENT), 0);
    if (unread > 0) {
        lv_obj_remove_flag(notif_dot, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(notif_dot, LV_OBJ_FLAG_HIDDEN);
    }
}

void statusbar_apply_theme(void)
{
    if (lbl_date) {
        lv_obj_set_style_text_color(lbl_date, lv_color_hex(UI_COLOR_TEXT), 0);
    }
    statusbar_set_wifi(wifi_on);
    statusbar_set_bt(bt_on, bt_conn);
    statusbar_set_notif_count(notif_unread);
}
