/*
 * Recent apps: horizontal card carousel (phone style). Drag left/right at any speed to slide
 * between recent apps, drag up or tap X to dismiss a card, tap the center card to jump to it.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#include "app_registry.h"
#include "app_sm.h"
#include "ui/motion.h"
#include "ui/recents.h"
#include "ui/ui_common.h"

#define MAX_CARDS       4
#define PIC_W           240         // exact 1/2 of the app area (480 x 448)
#define PIC_H           224
#define CARD_PAD        12
#define HEADER_H        40
#define CARD_W          (PIC_W + CARD_PAD * 2)              // 264
#define CARD_H          (PIC_H + HEADER_H + CARD_PAD * 2)   // 288
#define CARD_Y          68
#define SIDE_GAP        28
#define STEP_X          (CARD_W + SIDE_GAP)                 // 292
#define CENTER_X        ((UI_SCREEN_W - CARD_W) / 2)        // 108
#define DRAG_SLOP       14          // movement past this is a drag, never an accidental tap
#define FLIP_DIST       45          // horizontal drag distance to switch cards
#define DISMISS_DIST    65          // upward drag distance to close the focused card

typedef struct {
    const app_desc_t *app;      // NULL: free
    uint16_t *px;               // NULL when redacted
    bool redacted;
    lv_image_dsc_t img;
} card_t;

static card_t cards[MAX_CARDS];     // newest first
static lv_obj_t *page;
static lv_obj_t *box_prev, *box_cur, *box_next;
static int focused;
static bool private_mode;

// Active finger drag state
static bool drag_active;
static bool drag_moved;
static int drag_axis;               // 0 = undecided, 1 = horizontal, 2 = vertical
static int drag_target;             // card index, or -1 for background
static lv_point_t drag_start;
static int drag_dx, drag_dy;

static int card_count(void)
{
    int n = 0;
    while (n < MAX_CARDS && cards[n].app) {
        n++;
    }
    return n;
}

static void card_drop(int i)
{
    free(cards[i].px);
    memmove(&cards[i], &cards[i + 1], (MAX_CARDS - 1 - i) * sizeof(card_t));
    memset(&cards[MAX_CARDS - 1], 0, sizeof(card_t));
}

static uint16_t mean4(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t rb = (a & 0xF81F) + (b & 0xF81F) + (c & 0xF81F) + (d & 0xF81F);
    uint32_t g = (a & 0x07E0) + (b & 0x07E0) + (c & 0x07E0) + (d & 0x07E0);
    return (uint16_t)((rb >> 2 & 0xF81F) | (g >> 2 & 0x07E0));
}

void recents_set_private(bool on)
{
    private_mode = on;
}

void recents_capture(void)
{
    const app_desc_t *app = app_sm_active_app();
    if (!app || page) {
        return;
    }
    uint16_t *px = NULL;
    for (int i = 0; i < MAX_CARDS; i++) {
        if (cards[i].app == app) {
            px = cards[i].px;       // reuse buffer when not redacted
            cards[i].px = NULL;
            card_drop(i);
            break;
        }
    }
    if (private_mode) {
        free(px);
        if (cards[MAX_CARDS - 1].app) {
            card_drop(MAX_CARDS - 1);
        }
        memmove(&cards[1], &cards[0], (MAX_CARDS - 1) * sizeof(card_t));
        cards[0] = (card_t) { .app = app, .redacted = true };
        return;
    }
    void *fb = NULL;
    if (esp_lcd_rgb_panel_get_frame_buffer(bsp_display_get_panel(), 1, &fb) != ESP_OK || !fb) {
        free(px);
        return;
    }
    if (!px) {
        px = heap_caps_malloc(PIC_W * PIC_H * 2, MALLOC_CAP_SPIRAM);
    }
    if (!px) {
        return;
    }
    if (cards[MAX_CARDS - 1].app) {
        card_drop(MAX_CARDS - 1);
    }
    const uint16_t *src = (const uint16_t *)fb + UI_STATUSBAR_H * UI_SCREEN_W;
    for (int y = 0; y < PIC_H; y++) {
        const uint16_t *a = src + (y * 2) * UI_SCREEN_W, *b = a + UI_SCREEN_W;
        for (int x = 0; x < PIC_W; x++) {
            int sx = x * 2;
            px[y * PIC_W + x] = mean4(a[sx], a[sx + 1], b[sx], b[sx + 1]);
        }
    }
    memmove(&cards[1], &cards[0], (MAX_CARDS - 1) * sizeof(card_t));
    cards[0] = (card_t) { .app = app, .px = px };
}

static void open_app(void *arg)
{
    const app_desc_t *app = arg;
    recents_close();
    if (app == app_sm_active_app()) {
        return;
    }
    if (app_sm_get_state() == APP_STATE_APP) {
        app_sm_request_close();
    }
    for (size_t i = 0; i < app_registry_count(); i++) {
        if (app_registry_get(i) == app) {
            app_sm_request_open((int)i);
        }
    }
}

static void page_build(void);

static void rebuild(void *unused)
{
    if (!page) {
        return;
    }
    int n = card_count();
    if (focused >= n) {
        focused = LV_MAX(0, n - 1);
    }
    lv_obj_clean(page);
    page_build();
}

static void focus_card(int next)
{
    int n = card_count();
    if (next < 0 || next >= n || next == focused) {
        return;
    }
    bool forward = next > focused;
    focused = next;
    motion_reveal_begin();
    lv_obj_clean(page);
    page_build();
    motion_reveal_side(forward);
}

static void remove_index(int idx)
{
    int n = card_count();
    if (idx < 0 || idx >= n) {
        return;
    }
    card_drop(idx);
    lv_async_call(rebuild, NULL);
}

static void remove_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_add_flag(lv_obj_get_parent(lv_event_get_target_obj(e)), LV_OBJ_FLAG_HIDDEN);
    remove_index(idx);
}

static void close_async(void *unused)
{
    recents_close();
}

static void clear_all_clicked(lv_event_t *e)
{
    while (cards[0].app) {
        card_drop(0);
    }
    lv_async_call(close_async, NULL);
}

static void reset_positions(void)
{
    if (box_prev) {
        lv_obj_set_pos(box_prev, CENTER_X - STEP_X, CARD_Y + 14);
    }
    if (box_cur) {
        lv_obj_set_pos(box_cur, CENTER_X, CARD_Y);
    }
    if (box_next) {
        lv_obj_set_pos(box_next, CENTER_X + STEP_X, CARD_Y + 14);
    }
}

// Direct finger tracking: works at any swipe speed and guarantees a drag never opens an app
static void drag_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p;

    if (code == LV_EVENT_PRESSED) {
        if (!indev) {
            return;
        }
        lv_indev_get_point(indev, &drag_start);
        drag_active = true;
        drag_moved = false;
        drag_axis = 0;
        drag_dx = 0;
        drag_dy = 0;
        drag_target = (int)(intptr_t)lv_event_get_user_data(e);
        return;
    }
    if (!drag_active) {
        return;
    }
    if (code == LV_EVENT_PRESSING) {
        if (!indev) {
            return;
        }
        lv_indev_get_point(indev, &p);
        int dx = p.x - drag_start.x, dy = p.y - drag_start.y;
        if (!drag_moved && (LV_ABS(dx) > DRAG_SLOP || LV_ABS(dy) > DRAG_SLOP)) {
            drag_moved = true;
            drag_axis = LV_ABS(dx) >= LV_ABS(dy) ? 1 : 2;
        }
        if (!drag_moved || !box_cur) {
            return;
        }
        drag_dx = dx;
        drag_dy = dy;
        int n = card_count();
        if (drag_axis == 1) {
            // Rubber-band when dragging past the first or last card
            bool past_edge = (dx > 0 && focused == 0) || (dx < 0 && focused + 1 >= n);
            int shift = past_edge ? dx / 3 : LV_CLAMP(-STEP_X, dx, STEP_X);
            if (box_prev) {
                lv_obj_set_x(box_prev, CENTER_X - STEP_X + shift);
            }
            lv_obj_set_x(box_cur, CENTER_X + shift);
            if (box_next) {
                lv_obj_set_x(box_next, CENTER_X + STEP_X + shift);
            }
        } else if (dy < 0) {
            lv_obj_set_y(box_cur, CARD_Y + LV_MAX(-140, dy));
        }
        return;
    }

    // Released or press lost
    drag_active = false;
    if (code == LV_EVENT_PRESS_LOST) {
        reset_positions();
        return;
    }
    int n = card_count();
    if (drag_moved) {
        if (drag_axis == 1 && drag_dx <= -FLIP_DIST && focused + 1 < n) {
            focus_card(focused + 1);
        } else if (drag_axis == 1 && drag_dx >= FLIP_DIST && focused > 0) {
            focus_card(focused - 1);
        } else if (drag_axis == 2 && drag_dy <= -DISMISS_DIST && n > 0) {
            remove_index(focused);
        } else {
            reset_positions();
        }
        return;
    }

    // Stationary tap
    if (drag_target < 0) {
        lv_async_call(close_async, NULL);
    } else if (drag_target != focused) {
        focus_card(drag_target);
    } else if (focused < n) {
        lv_async_call(open_app, (void *)cards[focused].app);
    }
}

static void attach_drag(lv_obj_t *obj, int target_id)
{
    static const lv_event_code_t codes[] = {
        LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST
    };
    for (int i = 0; i < 4; i++) {
        lv_obj_add_event_cb(obj, drag_event, codes[i], (void *)(intptr_t)target_id);
    }
}

static lv_obj_t *card_create(int i, int offset)
{
    card_t *c = &cards[i];
    bool center = offset == 0;
    int x = CENTER_X + offset * STEP_X;
    int y = center ? CARD_Y : CARD_Y + 14;

    lv_obj_t *box = lv_obj_create(page);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, CARD_W, CARD_H);
    lv_obj_set_style_radius(box, 24, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(box, center ? LV_OPA_COVER : LV_OPA_80, 0);
    lv_obj_set_style_border_width(box, center ? 2 : 1, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(center ? UI_COLOR_ACCENT : ui_palette()->glass_border), 0);
    lv_obj_set_style_border_opa(box, center ? LV_OPA_60 : LV_OPA_40, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    attach_drag(box, i);

    // Header: color dot + app name + X button
    lv_obj_t *dot = lv_obj_create(box);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 14, 14);
    lv_obj_set_pos(dot, CARD_PAD + 2, CARD_PAD + 11);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(c->app->color), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *name = lv_label_create(box);
    lv_label_set_text(name, c->app->name);
    lv_obj_set_style_text_font(name, &ui_font_20, 0);
    lv_obj_set_style_text_color(name, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_set_pos(name, CARD_PAD + 24, CARD_PAD + 6);

    if (center) {
        lv_obj_t *xbtn = lv_obj_create(box);
        lv_obj_remove_style_all(xbtn);
        lv_obj_set_size(xbtn, 36, 36);
        lv_obj_set_pos(xbtn, CARD_W - CARD_PAD - 34, CARD_PAD);
        lv_obj_set_style_radius(xbtn, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(xbtn, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_set_style_bg_opa(xbtn, LV_OPA_COVER, 0);
        lv_obj_add_event_cb(xbtn, remove_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *sign = lv_label_create(xbtn);
        lv_label_set_text(sign, LV_SYMBOL_CLOSE);
        lv_obj_set_style_text_font(sign, &ui_font_16, 0);
        lv_obj_set_style_text_color(sign, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(sign);
    }

    // Preview frame (clipped rounded box)
    lv_obj_t *frame = lv_obj_create(box);
    lv_obj_remove_style_all(frame);
    lv_obj_set_pos(frame, CARD_PAD, CARD_PAD + HEADER_H);
    lv_obj_set_size(frame, PIC_W, PIC_H);
    lv_obj_set_style_radius(frame, 14, 0);
    lv_obj_set_style_clip_corner(frame, true, 0);
    lv_obj_set_style_bg_color(frame, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_CLICKABLE);

    if (c->redacted || !c->px) {
        lv_obj_t *ico = lv_label_create(frame);
        lv_label_set_text(ico, LV_SYMBOL_EYE_CLOSE);
        lv_obj_set_style_text_font(ico, &ui_font_48, 0);
        lv_obj_set_style_text_color(ico, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_align(ico, LV_ALIGN_CENTER, 0, -14);
        lv_obj_t *lbl = lv_label_create(frame);
        lv_label_set_text(lbl, "Hidden for privacy");
        lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 32);
    } else {
        c->img = (lv_image_dsc_t) {
            .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                        .w = PIC_W, .h = PIC_H, .stride = PIC_W * 2 },
            .data_size = PIC_W * PIC_H * 2,
            .data = (const uint8_t *)c->px,
        };
        lv_obj_t *img = lv_image_create(frame);
        lv_image_set_src(img, &c->img);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    }
    return box;
}

static void page_build(void)
{
    box_prev = NULL;
    box_cur = NULL;
    box_next = NULL;
    drag_active = false;

    int n = card_count();
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(page);
        lv_label_set_text(lbl, "No recent apps");
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_center(lbl);
        return;
    }
    // Draw peeking neighbors first, then centered card on top
    if (focused > 0) {
        box_prev = card_create(focused - 1, -1);
    }
    if (focused + 1 < n) {
        box_next = card_create(focused + 1, 1);
    }
    box_cur = card_create(focused, 0);

    // Page indicator dots
    if (n > 1) {
        lv_obj_t *dots = lv_obj_create(page);
        lv_obj_remove_style_all(dots);
        lv_obj_set_size(dots, LV_SIZE_CONTENT, 10);
        lv_obj_align(dots, LV_ALIGN_TOP_MID, 0, CARD_Y + CARD_H + 18);
        lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(dots, 8, 0);
        lv_obj_remove_flag(dots, LV_OBJ_FLAG_CLICKABLE);
        for (int i = 0; i < n; i++) {
            lv_obj_t *d = lv_obj_create(dots);
            lv_obj_remove_style_all(d);
            lv_obj_set_size(d, i == focused ? 18 : 6, 6);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(d, lv_color_hex(i == focused ? UI_COLOR_ACCENT : ui_palette()->icon_off), 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        }
    }

    // "Clear all" pill button at the bottom
    lv_obj_t *clr = lv_obj_create(page);
    lv_obj_remove_style_all(clr);
    lv_obj_set_size(clr, 136, 40);
    lv_obj_align(clr, LV_ALIGN_BOTTOM_MID, 0, -24);
    ui_glass_style(clr);
    lv_obj_set_style_radius(clr, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(clr, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
    lv_obj_add_event_cb(clr, clear_all_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(clr);
    lv_label_set_text(cl, "Clear all");
    lv_obj_set_style_text_font(cl, &ui_font_16, 0);
    lv_obj_set_style_text_color(cl, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(cl);
}

void recents_open(void)
{
    if (page) {
        return;
    }
    recents_capture();
    focused = 0;
    motion_reveal_begin();
    page = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    const lv_image_dsc_t *wall = ui_soft_wall();
    if (wall) {
        lv_obj_set_style_bg_image_src(page, wall, 0);
    }
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE);
    attach_drag(page, -1);
    lv_obj_move_to_index(page, 0);          // the status bar stays on top
    page_build();
    motion_reveal_grow(&(lv_area_t) { CENTER_X, UI_SCREEN_H - 12, CENTER_X + CARD_W, UI_SCREEN_H - 1 });
}

void recents_close(void)
{
    if (!page) {
        return;
    }
    drag_active = false;
    box_prev = NULL;
    box_cur = NULL;
    box_next = NULL;
    motion_reveal_begin();
    lv_obj_delete(page);
    page = NULL;
    motion_reveal_shrink(&(lv_area_t) { CENTER_X, UI_SCREEN_H - 12, CENTER_X + CARD_W, UI_SCREEN_H - 1 });
}

bool recents_is_open(void)
{
    return page != NULL;
}

void recents_apply_theme(void)
{
    if (!page) {
        return;
    }
    lv_obj_set_style_bg_color(page, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_image_src(page, ui_soft_wall(), 0);
    lv_obj_clean(page);
    page_build();
}
