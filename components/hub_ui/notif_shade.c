/*
 * Notification Shade. See notif_shade.h.
 *
 * Uses the same strip-only curtain animation as Control Center (quick_panel.c) so pulling the
 * shade down/up stays smooth at 480x480 without redrawing unchanged rows.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "app_registry.h"
#include "app_sm.h"
#include "services/time_svc.h"
#include "ui/island.h"
#include "ui/motion.h"
#include "ui/statusbar.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "ui/notif_shade.h"

#define NOTIF_MAX       12
#define ANIM_MS         210
#define MAX_STEP        60

typedef struct {
    char icon[8];
    char title[28];
    char text[200];
    char time_str[8];
    bool unread;
} notif_item_t;

static notif_item_t *items;     // PSRAM ring buffer (newest at index 0)
static int count;
static int unread_cnt;

static lv_obj_t *shade;
static lv_obj_t *bg_img;
static lv_obj_t *lbl_header;
static lv_obj_t *lbl_count;
static lv_obj_t *btn_clear;
static lv_obj_t *list_box;
static bool is_open;

static void rebuild_list(void);

static void set_height(void *obj, int32_t h)
{
    (void)obj;
    int32_t old = lv_obj_get_height(shade);
    h = LV_CLAMP(old - MAX_STEP, h, old + MAX_STEP);
    if (h == old) {
        return;
    }
    lv_display_t *disp = lv_obj_get_display(shade);
    lv_display_enable_invalidation(disp, false);
    lv_obj_set_height(shade, h);
    lv_obj_update_layout(shade);
    lv_display_enable_invalidation(disp, true);
    lv_area_t strip = { 0, LV_MIN(old, h), UI_SCREEN_W - 1, LV_MAX(old, h) - 1 };
    lv_obj_invalidate_area(lv_layer_top(), &strip);
}

static void curtain(int32_t to);

static void anim_done(lv_anim_t *a)
{
    (void)a;
    int32_t to = is_open ? UI_SCREEN_H : 0;
    if (lv_obj_get_height(shade) != to) {
        curtain(to);
        return;
    }
    if (!is_open) {
        lv_obj_add_flag(shade, LV_OBJ_FLAG_HIDDEN);
    }
}

static void curtain(int32_t to)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, shade);
    lv_anim_set_exec_cb(&a, set_height);
    lv_anim_set_values(&a, lv_obj_get_height(shade), to);
    lv_anim_set_duration(&a, LV_MAX(ANIM_MS * LV_ABS(to - lv_obj_get_height(shade)) / UI_SCREEN_H, 1));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, anim_done);
    lv_anim_start(&a);
}

static void style_chrome(void)
{
    if (!shade) {
        return;
    }
    const ui_palette_t *p = ui_palette();
    const lv_image_dsc_t *wall = ui_soft_wall();
    if (wall) {
        lv_image_set_src(bg_img, wall);
        lv_obj_remove_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_bg_color(shade, lv_color_hex(p->bg), 0);
    lv_obj_set_style_text_color(lbl_header, lv_color_hex(p->text), 0);
    lv_obj_set_style_text_color(lbl_count, lv_color_hex(p->text_dim), 0);
    lv_obj_set_style_bg_color(btn_clear, lv_color_hex(p->track), 0);
    lv_obj_set_style_text_color(btn_clear, lv_color_hex(count > 0 ? p->text : p->text_dim), 0);
    if (list_box) {
        lv_obj_set_style_bg_color(list_box, lv_color_hex(motion_scroller_bg_color()), 0);
    }
}

static void rebuild_async(void *unused)
{
    (void)unused;
    if (shade) {
        rebuild_list();
    }
}

static void clear_clicked(lv_event_t *e)
{
    (void)e;
    if (count == 0) {
        return;
    }
    ui_sound_beep(1);
    notif_shade_clear();
}

static void copy_utf8_ellipsis(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t slen = strlen(src);
    if (slen < dst_sz) {
        memcpy(dst, src, slen + 1);
        return;
    }
    size_t cut = dst_sz > 4 ? dst_sz - 4 : 0;
    while (cut > 0 && ((unsigned char)src[cut] & 0xC0) == 0x80) {
        cut--;
    }
    memcpy(dst, src, cut);
    if (dst_sz > 4) {
        memcpy(dst + cut, "...", 4);
    } else {
        dst[cut] = '\0';
    }
}

static int app_index_for_title(const char *title)
{
    if (!title || !title[0]) {
        return -1;
    }
    const char *target = title;
    if (strcasecmp(title, "WiFi") == 0 || strcasecmp(title, "Bluetooth") == 0
            || strcasecmp(title, "Update") == 0) {
        target = "Settings";
    } else if (strcasecmp(title, "Timer") == 0) {
        target = "Clock";
    }
    for (size_t i = 0; i < app_registry_count(); i++) {
        if (strcasecmp(app_registry_get(i)->name, target) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void card_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!items || idx < 0 || idx >= count) {
        return;
    }
    int app_idx = app_index_for_title(items[idx].title);
    if (app_idx >= 0) {
        ui_sound_beep(1);
        notif_shade_close();
        app_sm_request_open(app_idx);
    }
}

static void dismiss_clicked(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!items || idx < 0 || idx >= count) {
        return;
    }
    if (items[idx].unread && unread_cnt > 0) {
        unread_cnt--;
    }
    if (idx < count - 1) {
        memmove(&items[idx], &items[idx + 1], (size_t)(count - 1 - idx) * sizeof(*items));
    }
    count--;
    statusbar_set_notif_count(unread_cnt);
    ui_sound_beep(1);
    lv_async_call(rebuild_async, NULL);
}

static void rebuild_list(void)
{
    if (!list_box) {
        return;
    }
    const ui_palette_t *p = ui_palette();

    if (count > 0) {
        lv_label_set_text_fmt(lbl_count, "%d", count);
        lv_obj_remove_flag(btn_clear, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(lbl_count, "");
        lv_obj_add_flag(btn_clear, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_clean(list_box);

    if (count == 0) {
        lv_obj_t *empty = lv_obj_create(list_box);
        lv_obj_remove_style_all(empty);
        lv_obj_set_size(empty, lv_pct(100), 260);
        lv_obj_set_flex_flow(empty, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(empty, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(empty, 10, 0);
        lv_obj_remove_flag(empty, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *ic = lv_label_create(empty);
        lv_label_set_text(ic, LV_SYMBOL_BELL);
        lv_obj_set_style_text_font(ic, &ui_font_48, 0);
        lv_obj_set_style_text_color(ic, lv_color_hex(p->icon_off), 0);

        lv_obj_t *t = lv_label_create(empty);
        lv_label_set_text(t, "No notifications yet");
        lv_obj_set_style_text_font(t, &ui_font_20, 0);
        lv_obj_set_style_text_color(t, lv_color_hex(p->text), 0);
        return;
    }

    for (int i = 0; i < count; i++) {
        const notif_item_t *it = &items[i];
        lv_obj_t *card = lv_obj_create(list_box);
        lv_obj_remove_style_all(card);
        lv_obj_set_width(card, lv_pct(100));
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        ui_solid_card_style(card);
        lv_obj_set_style_radius(card, 18, 0);
        lv_obj_set_style_pad_hor(card, 14, 0);
        lv_obj_set_style_pad_ver(card, 12, 0);
        lv_obj_set_style_pad_column(card, 12, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
        if (app_index_for_title(it->title) >= 0) {
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, card_clicked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
        } else {
            lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t *badge = lv_obj_create(card);
        lv_obj_remove_style_all(badge);
        lv_obj_set_size(badge, 38, 38);
        lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(badge, lv_color_hex(p->accent), 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *ic = lv_label_create(badge);
        lv_label_set_text(ic, it->icon[0] ? it->icon : LV_SYMBOL_BELL);
        lv_obj_set_style_text_font(ic, &ui_font_16, 0);
        lv_obj_set_style_text_color(ic, lv_color_white(), 0);
        lv_obj_center(ic);

        lv_obj_t *col = lv_obj_create(card);
        lv_obj_remove_style_all(col);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, 3, 0);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *top = lv_obj_create(col);
        lv_obj_remove_style_all(top);
        lv_obj_set_width(top, lv_pct(100));
        lv_obj_set_height(top, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *ttl = lv_label_create(top);
        lv_label_set_text(ttl, it->title[0] ? it->title : "Hub");
        lv_obj_set_style_text_font(ttl, &ui_font_16, 0);
        lv_obj_set_style_text_color(ttl, lv_color_hex(p->text), 0);

        lv_obj_t *tm = lv_label_create(top);
        lv_label_set_text(tm, it->time_str);
        lv_obj_set_style_text_font(tm, &ui_font_14, 0);
        lv_obj_set_style_text_color(tm, lv_color_hex(p->text_dim), 0);

        lv_obj_t *body = lv_label_create(col);
        lv_label_set_text(body, it->text);
        lv_obj_set_width(body, lv_pct(100));
        lv_label_set_long_mode(body, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(body, &ui_font_14, 0);
        lv_obj_set_style_text_color(body, lv_color_hex(p->text_dim), 0);

        lv_obj_t *btn_x = lv_button_create(card);
        lv_obj_set_size(btn_x, 32, 32);
        lv_obj_set_style_radius(btn_x, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_shadow_width(btn_x, 0, 0);
        lv_obj_set_style_bg_color(btn_x, lv_color_hex(p->track), 0);
        lv_obj_remove_flag(btn_x, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(btn_x, dismiss_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *lx = lv_label_create(btn_x);
        lv_label_set_text(lx, LV_SYMBOL_CLOSE);
        lv_obj_set_style_text_font(lx, &ui_font_14, 0);
        lv_obj_set_style_text_color(lx, lv_color_hex(p->text_dim), 0);
        lv_obj_center(lx);
    }
}

void notif_shade_create(void)
{
    if (shade) {
        return;
    }
    shade = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(shade);
    lv_obj_set_size(shade, UI_SCREEN_W, 0);
    lv_obj_set_pos(shade, 0, 0);
    lv_obj_set_style_bg_opa(shade, LV_OPA_COVER, 0);
    lv_obj_add_flag(shade, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(shade, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_background(shade);

    bg_img = lv_image_create(shade);
    lv_obj_set_pos(bg_img, 0, 0);
    lv_obj_add_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(bg_img, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *head = lv_obj_create(shade);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, UI_SCREEN_W, 56);
    lv_obj_set_pos(head, 0, UI_STATUSBAR_H);
    lv_obj_set_style_pad_hor(head, 18, 0);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *left = lv_obj_create(head);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 8, 0);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);

    lbl_header = lv_label_create(left);
    lv_label_set_text(lbl_header, "Notifications");
    lv_obj_set_style_text_font(lbl_header, &ui_font_24, 0);

    lbl_count = lv_label_create(left);
    lv_label_set_text(lbl_count, "");
    lv_obj_set_style_text_font(lbl_count, &ui_font_16, 0);

    btn_clear = lv_button_create(head);
    lv_obj_set_size(btn_clear, 96, 34);
    lv_obj_set_style_radius(btn_clear, 17, 0);
    lv_obj_set_style_shadow_width(btn_clear, 0, 0);
    lv_obj_add_event_cb(btn_clear, clear_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(btn_clear);
    lv_label_set_text(cl, "Clear all");
    lv_obj_set_style_text_font(cl, &ui_font_14, 0);
    lv_obj_center(cl);

    list_box = lv_obj_create(shade);
    lv_obj_remove_style_all(list_box);
    lv_obj_set_pos(list_box, 0, UI_STATUSBAR_H + 56);
    lv_obj_set_size(list_box, UI_SCREEN_W, UI_SCREEN_H - UI_STATUSBAR_H - 56);
    lv_obj_set_style_bg_color(list_box, lv_color_hex(motion_scroller_bg_color()), 0);
    lv_obj_set_style_bg_opa(list_box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(list_box, 16, 0);
    lv_obj_set_style_pad_top(list_box, 10, 0);
    lv_obj_set_style_pad_bottom(list_box, 24, 0);
    lv_obj_set_style_pad_row(list_box, 10, 0);
    lv_obj_set_flex_flow(list_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_box, LV_SCROLLBAR_MODE_OFF);
    motion_overlay_scroller_register(list_box);

    style_chrome();
    rebuild_list();
}

void notif_shade_push(const char *icon, const char *title, const char *text, bool show_island)
{
    if (!text || !text[0]) {
        return;
    }
    if (!items) {
        items = heap_caps_calloc(NOTIF_MAX, sizeof(*items), MALLOC_CAP_SPIRAM);
    }
    if (items) {
        if (count < NOTIF_MAX) {
            memmove(&items[1], &items[0], (size_t)count * sizeof(*items));
            count++;
        } else {
            if (items[NOTIF_MAX - 1].unread && unread_cnt > 0) {
                unread_cnt--;
            }
            memmove(&items[1], &items[0], (size_t)(NOTIF_MAX - 1) * sizeof(*items));
        }
        notif_item_t *it = &items[0];
        memset(it, 0, sizeof(*it));
        strlcpy(it->icon, icon && icon[0] ? icon : LV_SYMBOL_BELL, sizeof(it->icon));
        strlcpy(it->title, title && title[0] ? title : "Hub", sizeof(it->title));
        copy_utf8_ellipsis(it->text, sizeof(it->text), text);

        struct tm now;
        if (time_svc_now(&now)) {
            snprintf(it->time_str, sizeof(it->time_str), "%02d:%02d", now.tm_hour, now.tm_min);
        } else {
            strlcpy(it->time_str, "now", sizeof(it->time_str));
        }
        it->unread = !is_open;
        if (it->unread) {
            unread_cnt++;
        }
        statusbar_set_notif_count(unread_cnt);
        if (is_open && shade) {
            lv_async_call(rebuild_async, NULL);
        }
    }
    if (show_island && !is_open) {
        island_message(icon && icon[0] ? icon : LV_SYMBOL_BELL, text);
    }
}

void notif_shade_open(void)
{
    if (!shade || is_open) {
        return;
    }
    is_open = true;
    unread_cnt = 0;
    if (items) {
        for (int i = 0; i < count; i++) {
            items[i].unread = false;
        }
    }
    statusbar_set_notif_count(0);
    style_chrome();
    rebuild_list();
    lv_obj_scroll_to_y(list_box, 0, LV_ANIM_OFF);
    motion_overlay_scroller_reset();
    lv_obj_remove_flag(shade, LV_OBJ_FLAG_HIDDEN);
    curtain(UI_SCREEN_H);
}

void notif_shade_close(void)
{
    if (!shade || !is_open) {
        return;
    }
    is_open = false;
    curtain(0);
}

bool notif_shade_is_open(void)
{
    return is_open;
}

void notif_shade_clear(void)
{
    count = 0;
    unread_cnt = 0;
    statusbar_set_notif_count(0);
    if (shade) {
        lv_async_call(rebuild_async, NULL);
    }
}

int notif_shade_count(void)
{
    return count;
}

int notif_shade_unread_count(void)
{
    return unread_cnt;
}

void notif_shade_apply_theme(void)
{
    if (!shade) {
        return;
    }
    style_chrome();
    if (is_open) {
        rebuild_list();
    }
}
