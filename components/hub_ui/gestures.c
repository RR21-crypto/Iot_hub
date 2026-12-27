/*
 * Edge gestures. See gestures.h.
 */
#include <stdlib.h>
#include "app_sm.h"
#include "ui/gestures.h"
#include "ui/launcher.h"
#include "ui/notif_shade.h"
#include "ui/quick_panel.h"
#include "ui/recents.h"
#include "ui/ui_common.h"

#define POLL_MS         16
#define EDGE_TOP        44          // where a swipe has to start
#define EDGE_BOTTOM     28          // compact bottom edge so list bottoms scroll cleanly
#define EDGE_SIDE       24
#define DRAG_CANCEL_PX  16          // drag past this cancels accidental button/tile clicks
#define DIST_VERTICAL   32          // how far it has to go
#define DIST_HOME_SWIPE 40          // horizontal thumb swipe between Home pages
#define DIST_BACK       60
#define BUBBLE          48
#define HOLD_MS         220         // finger rests this long after swiping up: recent apps
#define HOLD_MOVE       18          // tolerates natural thumb jitter while holding still

typedef enum { EDGE_NONE, TOP, BOTTOM, LEFT, RIGHT, HOME_SWIPE, PANEL_SWIPE } edge_t;

static lv_indev_t *touch;
static lv_timer_t *timer;           // runs only while a finger that started at an edge is down
static edge_t edge;
static lv_point_t start;
static lv_obj_t *bubble;            // arrow that follows the finger on a back swipe
static lv_obj_t *up_hint;           // pill that rises with the finger on a bottom swipe
static bool back_ready;
static bool up_ready;               // swiped up far enough; letting go now means home
static bool game_mode;              // fullscreen game: narrow center bottom swipe, no side edge-back
static int kb_count;                // > 0 while an on-screen keyboard is open
static uint32_t gesture_seq;        // increments whenever a gesture takes over touch input
static lv_point_t prev;             // previous poll point for jump detection
static lv_point_t drag_origin;      // press origin for global drag-cancels-click guard
static bool drag_cancelled;
static lv_point_t rest;             // where the finger rests, and since when
static uint32_t rest_since;

static void claim_touch(void)
{
    gesture_seq++;
    lv_indev_wait_release(touch);
}

static bool hit_bottom_zone(const lv_point_t *p, bool narrow)
{
    if (narrow) {
        return p->y >= UI_SCREEN_H - 22 && p->x >= 165 && p->x <= 315;
    }
    return p->y >= UI_SCREEN_H - EDGE_BOTTOM;
}

bool gestures_in_edge(const lv_point_t *p)
{
    if (!p) {
        return false;
    }
    if (p->x < EDGE_SIDE || p->x >= UI_SCREEN_W - EDGE_SIDE) {
        return true;
    }
    bool panel = quick_panel_is_open() || notif_shade_is_open();
    bool narrow = (game_mode || kb_count > 0 || launcher_is_editing()) && !panel && !recents_is_open();
    return hit_bottom_zone(p, narrow);
}

uint32_t gestures_seq(void)
{
    return gesture_seq;
}

void gestures_set_keyboard_open(bool on)
{
    if (on) {
        kb_count++;
    } else if (kb_count > 0) {
        kb_count--;
    }
}

static void finish(void)
{
    edge = EDGE_NONE;
    lv_timer_pause(timer);
    lv_obj_add_flag(bubble, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(up_hint, LV_OBJ_FLAG_HIDDEN);
}

static void up_hint_show(int lift, bool recents)
{
    int y = UI_SCREEN_H - 36 - LV_CLAMP(0, lift / 2, 76);
    lv_obj_set_pos(up_hint, (UI_SCREEN_W - 156) / 2, y);
    lv_obj_set_style_bg_color(up_hint, lv_color_hex(recents ? UI_COLOR_ACCENT : 0x0E2129), 0);
    lv_label_set_text(lv_obj_get_child(up_hint, 0), recents ? LV_SYMBOL_LIST "  Recent apps" : LV_SYMBOL_UP "  Home (hold)");
    lv_obj_remove_flag(up_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(up_hint);
}

static void back_swipe(int dist, int y)
{
    if (dist < 12) {
        lv_obj_add_flag(bubble, LV_OBJ_FLAG_HIDDEN);
        back_ready = false;
        return;
    }
    claim_touch();                  // from here on the app does not see this touch
    back_ready = dist >= DIST_BACK;
    int out = LV_MIN(dist, DIST_BACK) * (BUBBLE + 10) / DIST_BACK;
    lv_obj_set_pos(bubble, edge == LEFT ? out - BUBBLE : UI_SCREEN_W - out,
                   LV_CLAMP(UI_STATUSBAR_H, start.y - BUBBLE / 2, UI_SCREEN_H - BUBBLE));
    lv_obj_set_style_bg_opa(bubble, back_ready ? LV_OPA_COVER : LV_OPA_50, 0);
    lv_label_set_text(lv_obj_get_child(bubble, 0), edge == LEFT ? LV_SYMBOL_LEFT : LV_SYMBOL_RIGHT);
    lv_obj_remove_flag(bubble, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(bubble);
}

static void go_home(void)
{
    ui_confirm_close();
    recents_close();
    launcher_close_menu();
    launcher_edit_end();
    if (app_sm_get_state() == APP_STATE_APP) {
        app_sm_request_close();
    }
}

static void poll(lv_timer_t *t)
{
    if (lv_indev_get_state(touch) != LV_INDEV_STATE_PRESSED) {
        bool back = (edge == LEFT || edge == RIGHT) && back_ready;
        bool home = edge == BOTTOM && up_ready;
        finish();
        if (back && ui_confirm_is_open()) {
            ui_confirm_close();
        } else if (back && quick_panel_is_open()) {
            quick_panel_back();
        } else if (back && notif_shade_is_open()) {
            notif_shade_close();
        } else if (back && recents_is_open()) {
            recents_close();
        } else if (back && app_sm_get_state() == APP_STATE_HOME && launcher_has_overlay()) {
            launcher_close_menu();
            launcher_edit_end();
        } else if (back) {
            app_sm_request_back();
        } else if (home) {
            lv_refr_now(NULL);      // erase the Home pill before capturing the app snapshot
            go_home();
        }
        return;
    }
    lv_point_t p;
    lv_indev_get_point(touch, &p);
    int dx = p.x - start.x, dy = p.y - start.y;
    if (kb_count > 0 && !quick_panel_is_open() && !notif_shade_is_open() && !recents_is_open()
            && (edge == LEFT || edge == RIGHT || edge == BOTTOM)
            && (LV_ABS(p.x - prev.x) > 120 || LV_ABS(p.y - prev.y) > 120)) {
        finish();                   // typing with two thumbs (Space to a letter, Q to P), not a swipe
        return;
    }
    switch (edge) {
    case TOP:
        if (dy > DIST_VERTICAL && dy > abs(dx)) {
            claim_touch();
            int sx = start.x;
            finish();
            if (sx < UI_SCREEN_W / 2) {
                notif_shade_open();
            } else {
                quick_panel_open();
            }
        }
        break;
    case BOTTOM: {
        bool shade_open = notif_shade_is_open();
        bool panel_open = quick_panel_is_open();
        int need_up = (game_mode && !panel_open && !shade_open && !recents_is_open()) ? 72 : DIST_VERTICAL;
        if (!up_ready && -dy > need_up && -dy > abs(dx)) {
            claim_touch();
            up_ready = true;
            rest = p;
            rest_since = lv_tick_get();
            if (panel_open) {
                finish();
                quick_panel_close();
            } else if (shade_open) {
                finish();
                notif_shade_close();
            } else if (!recents_is_open()) {
                up_hint_show(-dy, false);
            }
        } else if (up_ready) {
            if (!recents_is_open()) {
                up_hint_show(-dy, false);
            }
            if (abs(p.x - rest.x) > HOLD_MOVE || abs(p.y - rest.y) > HOLD_MOVE) {
                rest = p;
                rest_since = lv_tick_get();
            } else if (lv_tick_elaps(rest_since) > HOLD_MS && !recents_is_open()) {
                finish();
                lv_refr_now(NULL);          // erase the pill before capturing the app snapshot
                recents_open();
            }
        }
        break;
    }
    case HOME_SWIPE:
        if (abs(dx) >= DIST_HOME_SWIPE && abs(dx) > abs(dy)) {
            claim_touch();
            finish();
            int pg = launcher_current_page();
            if (dx < 0 && pg + 1 < launcher_page_count()) {
                launcher_set_page(pg + 1);
            } else if (dx > 0 && pg > 0) {
                launcher_set_page(pg - 1);
            }
        } else if (abs(dy) > 36 && abs(dy) > abs(dx)) {
            claim_touch();          // vertical drag on Home must not open an icon
            finish();
        }
        break;
    case PANEL_SWIPE:
        if (!quick_panel_is_open()) {
            finish();
        } else if (lv_indev_get_scroll_obj(touch) == NULL && -dy > DIST_VERTICAL && -dy > abs(dx)) {
            claim_touch();
            finish();
            quick_panel_back();
        }
        break;
    default:
        if (lv_obj_has_flag(bubble, LV_OBJ_FLAG_HIDDEN) && abs(dy) > 24 && abs(dy) > abs(dx)) {
            finish();               // scrolling along the edge
            break;
        }
        back_swipe(edge == LEFT ? dx : -dx, p.y);
        break;
    }
    prev = p;
}

static bool widget_keeps_drag(lv_obj_t *obj, int dx, int dy)
{
    if (!obj) {
        return true;
    }
    if (lv_obj_check_type(obj, &lv_slider_class)
            || lv_obj_check_type(obj, &lv_roller_class)
            || lv_obj_check_type(obj, &lv_switch_class)
            || lv_obj_check_type(obj, &lv_textarea_class)
            || lv_obj_check_type(obj, &lv_buttonmatrix_class)
            || lv_obj_has_flag(obj, UI_FLAG_ALLOW_DRAG)) {
        return true;
    }
    // Let scrollable ancestors start scrolling before cancelling (LVGL runs scroll_handler after PRESSING)
    bool ver = LV_ABS(dy) >= LV_ABS(dx);
    for (lv_obj_t *o = obj; o; o = lv_obj_get_parent(o)) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE)) {
            lv_dir_t dir = lv_obj_get_scroll_dir(o);
            if ((ver && (dir & LV_DIR_VER)) || (!ver && (dir & LV_DIR_HOR))) {
                return true;
            }
        }
    }
    return false;
}

static void pointer_pressing(lv_event_t *e)
{
    (void)e;
    if (drag_cancelled) {
        return;
    }
    lv_indev_t *indev = lv_indev_active();
    if (!indev || lv_indev_get_scroll_obj(indev) != NULL) {
        return;
    }
    if (recents_is_open() || launcher_is_editing()) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int dx = p.x - drag_origin.x, dy = p.y - drag_origin.y;
    if (LV_ABS(dx) <= DRAG_CANCEL_PX && LV_ABS(dy) <= DRAG_CANCEL_PX) {
        return;
    }
    lv_obj_t *act = lv_indev_get_active_obj();
    if (widget_keeps_drag(act, dx, dy)) {
        return;
    }
    drag_cancelled = true;
    lv_indev_wait_release(indev);
}

static void pressed(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);
    drag_origin = pt;
    drag_cancelled = false;

    if (edge != EDGE_NONE) {
        return;                     // another finger or input device is already on it
    }
    touch = indev;
    start = pt;
    prev = start;
    bool panel = quick_panel_is_open() || notif_shade_is_open();
    bool can_back = app_sm_get_state() == APP_STATE_APP || recents_is_open()
                 || notif_shade_is_open() || quick_panel_is_open() || ui_confirm_is_open()
                 || (app_sm_get_state() == APP_STATE_HOME && launcher_has_overlay());
    bool in_game = game_mode && app_sm_get_state() == APP_STATE_APP && !panel && !recents_is_open();
    bool narrow_bottom = (in_game || ((kb_count > 0 || launcher_is_editing()) && !panel && !recents_is_open()));
    bool hit_bottom = hit_bottom_zone(&start, narrow_bottom);
    if (start.y < EDGE_TOP && !panel) {
        edge = TOP;
    } else if (hit_bottom) {
        edge = BOTTOM;
    } else if (start.x < EDGE_SIDE && can_back && !in_game) {
        edge = LEFT;
    } else if (start.x >= UI_SCREEN_W - EDGE_SIDE && can_back && !in_game) {
        edge = RIGHT;
    } else if (quick_panel_is_open()) {
        edge = PANEL_SWIPE;
    } else if (!can_back && !panel && launcher_can_swipe()) {
        edge = HOME_SWIPE;
    } else {
        return;
    }
    back_ready = false;
    up_ready = false;
    lv_timer_resume(timer);
}

void gestures_set_game_mode(bool on)
{
    game_mode = on;
}

void gestures_watch(lv_indev_t *indev)
{
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
        lv_indev_add_event_cb(indev, pressed, LV_EVENT_PRESSED, NULL);
        lv_indev_add_event_cb(indev, pointer_pressing, LV_EVENT_PRESSING, NULL);
    }
}

void gestures_create(void)
{
    // Home indicator
    lv_obj_t *bar = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 132, 5);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(bar, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_80, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_set_style_border_opa(bar, LV_OPA_40, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    bubble = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(bubble);
    lv_obj_set_size(bubble, BUBBLE, BUBBLE);
    lv_obj_set_style_radius(bubble, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(bubble, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_remove_flag(bubble, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bubble, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *arrow = lv_label_create(bubble);
    lv_obj_set_style_text_color(arrow, lv_color_white(), 0);
    lv_obj_set_style_text_font(arrow, &ui_font_20, 0);
    lv_obj_center(arrow);

    up_hint = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(up_hint);
    lv_obj_set_size(up_hint, 156, 36);
    lv_obj_set_style_radius(up_hint, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(up_hint, lv_color_hex(0x0E2129), 0);
    lv_obj_set_style_bg_opa(up_hint, LV_OPA_90, 0);
    lv_obj_remove_flag(up_hint, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(up_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *hl = lv_label_create(up_hint);
    lv_obj_set_style_text_color(hl, lv_color_white(), 0);
    lv_obj_set_style_text_font(hl, &ui_font_14, 0);
    lv_obj_center(hl);

    timer = lv_timer_create(poll, POLL_MS, NULL);
    lv_timer_pause(timer);
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        gestures_watch(i);
    }
}
