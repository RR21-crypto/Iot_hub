/*
 * Status bar on the top layer: date, clock, WiFi and Bluetooth icons.
 */
#include <string.h>
#include "hub_config.h"
#include "ui/quick_panel.h"
#include "ui/ui_common.h"
#include "ui/statusbar.h"

#define COLOR_ICON_OFF  0x8FA6AD

static lv_obj_t *lbl_time;
static lv_obj_t *lbl_wifi;
static lv_obj_t *lbl_name;
static lv_obj_t *lbl_bt;
static char date[16] = APP_DISPLAY_NAME;     // shown on the left; the name until the time is known
static bool message_shown;

static void bar_event(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        quick_panel_toggle();
    } else if (lv_indev_get_gesture_dir(indev) == LV_DIR_BOTTOM) {
        lv_indev_wait_release(indev);       // the swipe must not also count as a tap
        quick_panel_open();
    }
}

void statusbar_create(void)
{
    lv_obj_t *bar = lv_obj_create(lv_layer_top());
    lv_obj_set_size(bar, UI_SCREEN_W, UI_STATUSBAR_H);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_hor(bar, 16, 0);
    lv_obj_set_style_pad_ver(bar, 0, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_GESTURE_BUBBLE);     // swipes end here
    lv_obj_add_event_cb(bar, bar_event, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(bar, bar_event, LV_EVENT_GESTURE, NULL);

    lbl_name = lv_label_create(bar);
    lv_obj_set_style_text_font(lbl_name, &lv_font_montserrat_14, 0);
    lv_obj_align(lbl_name, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *pill = lv_obj_create(bar);
    lv_obj_remove_style_all(pill);
    lv_obj_set_size(pill, 74, 26);
    lv_obj_align(pill, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pill, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_50, 0);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);

    lbl_time = lv_label_create(pill);
    lv_obj_set_style_text_font(lbl_time, &lv_font_montserrat_16, 0);
    lv_obj_center(lbl_time);

    lbl_wifi = lv_label_create(bar);
    lv_label_set_text(lbl_wifi, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(lbl_wifi, &lv_font_montserrat_20, 0);
    lv_obj_align(lbl_wifi, LV_ALIGN_RIGHT_MID, 0, 0);

    lbl_bt = lv_label_create(bar);
    lv_label_set_text(lbl_bt, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_font(lbl_bt, &lv_font_montserrat_20, 0);
    lv_obj_align(lbl_bt, LV_ALIGN_RIGHT_MID, -32, 0);

    statusbar_set_time(NULL);
    statusbar_set_wifi(false);
    statusbar_set_bt(false, false);
    statusbar_set_message(NULL);
}

void statusbar_set_time(const struct tm *now)
{
    if (now) {
        lv_label_set_text_fmt(lbl_time, "%02d:%02d", now->tm_hour, now->tm_min);
        strftime(date, sizeof(date), "%a %e %b", now);
    } else {
        lv_label_set_text(lbl_time, "--:--");
    }
    if (!message_shown && strcmp(lv_label_get_text(lbl_name), date) != 0) {
        lv_label_set_text(lbl_name, date);
    }
}

void statusbar_set_wifi(bool connected)
{
    lv_obj_set_style_text_color(lbl_wifi, lv_color_hex(connected ? UI_COLOR_TEXT : COLOR_ICON_OFF), 0);
}

void statusbar_set_message(const char *text)
{
    message_shown = text != NULL;
    lv_label_set_text(lbl_name, text ? text : date);
    lv_obj_set_style_text_color(lbl_name, lv_color_hex(text ? UI_COLOR_ACCENT : UI_COLOR_TEXT), 0);
}

void statusbar_set_bt(bool enabled, bool connected)
{
    uint32_t color = connected ? UI_COLOR_ACCENT : enabled ? UI_COLOR_TEXT : COLOR_ICON_OFF;
    lv_obj_set_style_text_color(lbl_bt, lv_color_hex(color), 0);
}
