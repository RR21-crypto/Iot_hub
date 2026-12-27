/*
 * Island. See island.h.
 */
#include <stdio.h>
#include "ui/ui_common.h"
#include "ui/island.h"

#define TOP             3
#define CLOCK_W         74
#define CLOCK_H         26
#define MAX_W           360
#define MIN_W           160
#define MAX_H           84
#define PAD_LEFT        52          // room for the icon
#define PAD_RIGHT       22
#define MESSAGE_MS      4000
#define GROW_MS         200
#define COLOR_OPEN      0x0E2129
#define TEXT_LEN        128

static lv_obj_t *pill;
static lv_obj_t *clock_lbl;
static lv_obj_t *icon_lbl;
static lv_obj_t *text_lbl;
static lv_timer_t *timer;           // runs while a message is shown
static const char *hold_icon;       // NULL: nothing is held
static char hold_text[TEXT_LEN];
static bool is_open;
static int from_w, from_h, to_w, to_h;

static void set_step(void *obj, int32_t v)
{
    int w = from_w + (to_w - from_w) * v / 256, h = from_h + (to_h - from_h) * v / 256;
    lv_obj_set_size(pill, w, h);
    lv_obj_set_x(pill, (UI_SCREEN_W - w) / 2);
}

static void resize(int w, int h)
{
    if (w == to_w && h == to_h) {
        return;
    }
    from_w = lv_obj_get_width(pill);
    from_h = lv_obj_get_height(pill);
    to_w = w;
    to_h = h;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, pill);
    lv_anim_set_exec_cb(&a, set_step);          // replaces a running animation
    lv_anim_set_values(&a, 0, 256);
    lv_anim_set_duration(&a, GROW_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void set_hidden(lv_obj_t *obj, bool hidden)
{
    if (hidden) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void style_pill(void)
{
    if (!pill) {
        return;
    }
    bool night = ui_night_is_enabled();
    if (is_open) {
        lv_obj_set_style_bg_color(pill, lv_color_hex(night ? 0x1D3340 : COLOR_OPEN), 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_bg_color(pill, night ? lv_color_hex(0x2A3D47) : lv_color_white(), 0);
        lv_obj_set_style_bg_opa(pill, night ? LV_OPA_70 : LV_OPA_50, 0);
    }
    lv_obj_set_style_text_color(clock_lbl, lv_color_hex(UI_COLOR_TEXT), 0);
}

static void set_open(bool open)
{
    if (open == is_open) {
        return;
    }
    is_open = open;
    style_pill();
    set_hidden(clock_lbl, open);
    set_hidden(icon_lbl, !open);
    set_hidden(text_lbl, !open);
    if (open) {
        lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_move_foreground(pill);
    } else {
        lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);    // taps reach the status bar
    }
}

void island_apply_theme(void)
{
    style_pill();
}

bool island_is_open(void)
{
    return is_open;
}

static void show(const char *icon, const char *text)
{
    const int max_text = MAX_W - PAD_LEFT - PAD_RIGHT;
    lv_point_t size;
    lv_text_get_size(&size, text, &ui_font_16, 0, 0, max_text, LV_TEXT_FLAG_NONE);
    int text_h = LV_MIN(size.y, MAX_H - 20);
    int w = LV_MAX(MIN_W, size.x + PAD_LEFT + PAD_RIGHT);
    int h = LV_CLAMP(48, size.y + 24, MAX_H);
    lv_label_set_long_mode(text_lbl, size.y > text_h ? LV_LABEL_LONG_MODE_DOTS : LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(icon_lbl, icon);
    lv_label_set_text(text_lbl, text);
    lv_obj_set_size(text_lbl, w - PAD_LEFT - PAD_RIGHT + 1, text_h);
    lv_obj_set_pos(text_lbl, PAD_LEFT, (h - text_h) / 2);
    lv_obj_set_pos(icon_lbl, 20, (h - lv_font_get_line_height(&ui_font_20)) / 2);
    set_open(true);
    resize(w, h);
}

static void settle(void)            // back to what is held, or to the clock
{
    if (hold_icon) {
        show(hold_icon, hold_text);
    } else {
        set_open(false);
        resize(CLOCK_W, CLOCK_H);
    }
}

static void stop_timer(void)
{
    if (timer) {
        lv_timer_delete(timer);
        timer = NULL;
    }
}

static void message_over(lv_timer_t *t)
{
    stop_timer();
    settle();
}

static void clicked(lv_event_t *e)
{
    if (!timer) {
        hold_icon = NULL;
    }
    stop_timer();
    settle();
}

void island_message(const char *icon, const char *text)
{
    if (!pill) {
        return;
    }
    stop_timer();
    timer = lv_timer_create(message_over, MESSAGE_MS, NULL);
    show(icon, text);
}

void island_hold(const char *icon, const char *text)
{
    if (!pill) {
        return;
    }
    hold_icon = icon;
    snprintf(hold_text, sizeof(hold_text), "%s", text ? text : "");
    if (!timer) {
        settle();
    }
}

void island_set_time(const struct tm *now)
{
    char text[8] = "--:--";
    if (now) {
        lv_snprintf(text, sizeof(text), "%02d:%02d", now->tm_hour, now->tm_min);
    }
    if (lv_strcmp(lv_label_get_text(clock_lbl), text) != 0) {
        lv_label_set_text(clock_lbl, text);
    }
}

void island_create(void)
{
    pill = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(pill);
    lv_obj_set_size(pill, CLOCK_W, CLOCK_H);
    lv_obj_set_pos(pill, (UI_SCREEN_W - CLOCK_W) / 2, TOP);
    lv_obj_set_style_radius(pill, 24, 0);
    lv_obj_set_style_bg_color(pill, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_50, 0);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(pill, clicked, LV_EVENT_CLICKED, NULL);
    to_w = CLOCK_W;
    to_h = CLOCK_H;

    clock_lbl = lv_label_create(pill);
    lv_label_set_text(clock_lbl, "");
    lv_obj_set_style_text_font(clock_lbl, &ui_font_16, 0);
    lv_obj_center(clock_lbl);

    icon_lbl = lv_label_create(pill);
    lv_obj_set_style_text_font(icon_lbl, &ui_font_20, 0);
    lv_obj_set_style_text_color(icon_lbl, lv_color_hex(0x7FD0E6), 0);
    lv_obj_add_flag(icon_lbl, LV_OBJ_FLAG_HIDDEN);

    text_lbl = lv_label_create(pill);
    lv_label_set_long_mode(text_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(text_lbl, &ui_font_16, 0);
    lv_obj_set_style_text_color(text_lbl, lv_color_white(), 0);
    lv_obj_add_flag(text_lbl, LV_OBJ_FLAG_HIDDEN);
    style_pill();
    island_set_time(NULL);
}
