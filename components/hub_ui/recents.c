/*
 * Recent apps: 60 fps horizontal card carousel (phone style).
 *
 * Each card is rendered once into a PSRAM RGB565 buffer when Recents opens. Dragging left/right,
 * dragging up to dismiss, and snap-to-center animations composite directly from those buffers +
 * the blurred wallpaper straight into the RGB framebuffer (~4 ms/frame) for smooth 60 fps motion.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#include "app_registry.h"
#include "app_sm.h"
#include "ui/island.h"
#include "ui/motion.h"
#include "ui/notif_shade.h"
#include "ui/quick_panel.h"
#include "ui/recents.h"
#include "ui/ui_common.h"

#define MAX_CARDS       4
#define PIC_W           240         // exact 1/2 of the app area (480 x 448)
#define PIC_H           224
#define CARD_PAD        12
#define HEADER_H        40
#define CARD_W          (PIC_W + CARD_PAD * 2)              // 264
#define CARD_H          (PIC_H + HEADER_H + CARD_PAD * 2)   // 288
#define CARD_R          22
#define CAROUSEL_Y      62
#define CAROUSEL_H      300                                 // y = 62..361, clear of status bar & dots
#define CARD_TOP_OFF    ((CAROUSEL_H - CARD_H) / 2)         // 6
#define SIDE_GAP        28
#define STEP_X          (CARD_W + SIDE_GAP)                 // 292
#define CENTER_X        ((UI_SCREEN_W - CARD_W) / 2)        // 108
#define DRAG_SLOP       12
#define FLIP_DIST       48
#define FLICK_VEL       10
#define DISMISS_DIST    65

typedef struct {
    const app_desc_t *app;      // NULL: free
    uint16_t *px;               // NULL when redacted
    bool redacted;
    lv_image_dsc_t img;
} card_t;

static card_t cards[MAX_CARDS];     // newest first
static lv_obj_t *page;
static lv_obj_t *carousel_obj;
static lv_obj_t *dots_row;
static lv_obj_t *clear_btn;
static lv_obj_t *empty_lbl;

// Temporary PSRAM buffers allocated only while Recents is open
static uint16_t *view_buf;          // UI_SCREEN_W x CAROUSEL_H
static lv_image_dsc_t view_dsc;
static uint16_t *card_buf[MAX_CARDS];
static uint8_t corner_inset[CARD_R];
static bool inset_ready;

static int focused;
static int scroll_x;                // current horizontal scroll offset (card i centered at i * STEP_X)
static int lift_y;                  // vertical dismiss offset for the focused card (<= 0)
static bool private_mode;
static int anim_token;              // address used as LVGL animation target

// Active finger drag state
static bool drag_active;
static bool drag_moved;
static int drag_axis;               // 0 = undecided, 1 = horizontal, 2 = vertical
static lv_point_t drag_start;
static int drag_start_scroll;
static int drag_last_x;
static int drag_vel_x;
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

static void init_insets(void)
{
    if (inset_ready) {
        return;
    }
    for (int y = 0; y < CARD_R; y++) {
        float dy = (float)(CARD_R - y) - 0.5f;
        float dx = sqrtf((float)(CARD_R * CARD_R) - dy * dy);
        int ins = (int)ceilf((float)CARD_R - dx);
        corner_inset[y] = (uint8_t)LV_CLAMP(0, ins, CARD_R);
    }
    inset_ready = true;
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
    // Never snapshot an overlay (Control Center, Notification Shade, open Island, or confirm dialog)
    if (quick_panel_is_open() || notif_shade_is_open() || island_is_open() || ui_confirm_is_open()) {
        for (int i = 0; i < MAX_CARDS; i++) {
            if (cards[i].app == app) {
                if (i > 0) {
                    card_t keep = cards[i];
                    memmove(&cards[1], &cards[0], (size_t)i * sizeof(card_t));
                    cards[0] = keep;
                }
                return;
            }
        }
        return;
    }
    uint16_t *px = NULL;
    for (int i = 0; i < MAX_CARDS; i++) {
        if (cards[i].app == app) {
            px = cards[i].px;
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

/* ---------- pre-render cards & 60 fps framebuffer compositor ---------- */

static void cache_free(void)
{
    lv_anim_delete(&anim_token, NULL);
    for (int i = 0; i < MAX_CARDS; i++) {
        free(card_buf[i]);
        card_buf[i] = NULL;
    }
    free(view_buf);
    view_buf = NULL;
}

static void render_card_bitmap(int i)
{
    card_t *c = &cards[i];
    if (!card_buf[i]) {
        card_buf[i] = heap_caps_malloc(CARD_W * CARD_H * 2, MALLOC_CAP_SPIRAM);
    }
    if (!card_buf[i]) {
        return;
    }
    lv_obj_t *cv = lv_canvas_create(page);
    lv_obj_add_flag(cv, LV_OBJ_FLAG_HIDDEN);
    lv_canvas_set_buffer(cv, card_buf[i], CARD_W, CARD_H, LV_COLOR_FORMAT_RGB565);
    lv_canvas_fill_bg(cv, lv_color_hex(UI_COLOR_SURFACE), LV_OPA_COVER);

    lv_layer_t layer;
    lv_canvas_init_layer(cv, &layer);

    // Outer rounded border
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_opa = LV_OPA_TRANSP;
    rd.radius = CARD_R;
    rd.border_width = 2;
    rd.border_color = lv_color_hex(UI_COLOR_ACCENT);
    rd.border_opa = LV_OPA_60;
    lv_area_t full_a = { 0, 0, CARD_W - 1, CARD_H - 1 };
    lv_draw_rect(&layer, &rd, &full_a);

    // App color dot
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(c->app->color);
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = LV_RADIUS_CIRCLE;
    lv_area_t dot_a = { CARD_PAD + 2, CARD_PAD + 11, CARD_PAD + 15, CARD_PAD + 24 };
    lv_draw_rect(&layer, &rd, &dot_a);

    // App title
    lv_draw_label_dsc_t ld;
    lv_draw_label_dsc_init(&ld);
    ld.color = lv_color_hex(UI_COLOR_TEXT);
    ld.font = &ui_font_20;
    ld.text = c->app->name;
    lv_area_t name_a = { CARD_PAD + 24, CARD_PAD + 6, CARD_W - CARD_PAD - 44, CARD_PAD + 34 };
    lv_draw_label(&layer, &ld, &name_a);

    // Round X close button (top-right)
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(UI_COLOR_TRACK);
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = LV_RADIUS_CIRCLE;
    lv_area_t x_a = { CARD_W - CARD_PAD - 34, CARD_PAD, CARD_W - CARD_PAD + 1, CARD_PAD + 35 };
    lv_draw_rect(&layer, &rd, &x_a);

    lv_draw_label_dsc_init(&ld);
    ld.color = lv_color_hex(UI_COLOR_TEXT);
    ld.font = &ui_font_16;
    ld.text = LV_SYMBOL_CLOSE;
    ld.align = LV_TEXT_ALIGN_CENTER;
    lv_area_t xl_a = { x_a.x1, x_a.y1 + 9, x_a.x2, x_a.y2 };
    lv_draw_label(&layer, &ld, &xl_a);

    // Preview frame background
    lv_area_t pic_a = { CARD_PAD, CARD_PAD + HEADER_H, CARD_PAD + PIC_W - 1, CARD_PAD + HEADER_H + PIC_H - 1 };
    if (c->redacted || !c->px) {
        lv_draw_rect_dsc_init(&rd);
        rd.bg_color = lv_color_hex(UI_COLOR_TRACK);
        rd.bg_opa = LV_OPA_COVER;
        rd.radius = 12;
        lv_draw_rect(&layer, &rd, &pic_a);

        lv_draw_label_dsc_init(&ld);
        ld.color = lv_color_hex(UI_COLOR_TEXT_DIM);
        ld.font = &ui_font_48;
        ld.text = LV_SYMBOL_EYE_CLOSE;
        ld.align = LV_TEXT_ALIGN_CENTER;
        lv_area_t ia = { pic_a.x1, pic_a.y1 + 64, pic_a.x2, pic_a.y1 + 124 };
        lv_draw_label(&layer, &ld, &ia);

        lv_draw_label_dsc_init(&ld);
        ld.color = lv_color_hex(UI_COLOR_TEXT_DIM);
        ld.font = &ui_font_14;
        ld.text = "Hidden for privacy";
        ld.align = LV_TEXT_ALIGN_CENTER;
        lv_area_t ta = { pic_a.x1, pic_a.y1 + 132, pic_a.x2, pic_a.y1 + 158 };
        lv_draw_label(&layer, &ld, &ta);
    } else {
        c->img = (lv_image_dsc_t) {
            .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                        .w = PIC_W, .h = PIC_H, .stride = PIC_W * 2 },
            .data_size = PIC_W * PIC_H * 2,
            .data = (const uint8_t *)c->px,
        };
        lv_draw_image_dsc_t id;
        lv_draw_image_dsc_init(&id);
        id.src = &c->img;
        lv_draw_image(&layer, &id, &pic_a);
    }

    lv_canvas_finish_layer(cv, &layer);
    lv_obj_delete(cv);
}

static void carousel_compose(int sx, int ly, bool push_fb)
{
    if (!view_buf) {
        return;
    }
    const lv_image_dsc_t *wall = ui_soft_wall();
    if (wall && wall->data && wall->header.w == UI_SCREEN_W && wall->header.h >= CAROUSEL_Y + CAROUSEL_H) {
        memcpy(view_buf, (const uint16_t *)wall->data + CAROUSEL_Y * UI_SCREEN_W,
               UI_SCREEN_W * CAROUSEL_H * 2);
    } else {
        uint16_t bg = lv_color_to_u16(lv_color_hex(UI_COLOR_BG));
        for (int i = 0; i < UI_SCREEN_W * CAROUSEL_H; i++) {
            view_buf[i] = bg;
        }
    }

    int n = card_count();
    for (int i = 0; i < n; i++) {
        if (!card_buf[i]) {
            continue;
        }
        int cx = CENTER_X + i * STEP_X - sx;
        if (cx + CARD_W <= 0 || cx >= UI_SCREEN_W) {
            continue;
        }
        int cy = CARD_TOP_OFF + (i == focused ? ly : 0);
        int y0 = LV_MAX(0, -cy);
        int y1 = LV_MIN(CARD_H, CAROUSEL_H - cy);
        for (int ry = y0; ry < y1; ry++) {
            int ins = ry < CARD_R ? corner_inset[ry]
                    : ry >= CARD_H - CARD_R ? corner_inset[CARD_H - 1 - ry] : 0;
            int sx0 = ins, sx1 = CARD_W - ins;
            int dx0 = cx + sx0, dx1 = cx + sx1;
            if (dx0 < 0) {
                sx0 -= dx0;
                dx0 = 0;
            }
            if (dx1 > UI_SCREEN_W) {
                dx1 = UI_SCREEN_W;
            }
            int len = dx1 - dx0;
            if (len > 0) {
                memcpy(view_buf + (cy + ry) * UI_SCREEN_W + dx0,
                       card_buf[i] + ry * CARD_W + sx0, (size_t)len * 2);
            }
        }
    }

    if (push_fb) {
        void *fb = NULL;
        if (esp_lcd_rgb_panel_get_frame_buffer(bsp_display_get_panel(), 1, &fb) == ESP_OK && fb) {
            memcpy((uint16_t *)fb + CAROUSEL_Y * UI_SCREEN_W, view_buf, UI_SCREEN_W * CAROUSEL_H * 2);
        }
    }
}

/* ---------- UI controls & animations ---------- */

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

static void close_async(void *unused)
{
    recents_close();
}

static void dots_update(void)
{
    if (!dots_row) {
        return;
    }
    lv_obj_clean(dots_row);
    int n = card_count();
    if (n <= 1) {
        lv_obj_add_flag(dots_row, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(dots_row, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = lv_obj_create(dots_row);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, i == focused ? 18 : 6, 6);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(i == focused ? UI_COLOR_ACCENT : ui_palette()->icon_off), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    }
}

static void rebuild_all(void)
{
    if (!page) {
        return;
    }
    lv_anim_delete(&anim_token, NULL);
    int n = card_count();
    if (focused >= n) {
        focused = LV_MAX(0, n - 1);
    }
    scroll_x = focused * STEP_X;
    lift_y = 0;

    for (int i = 0; i < MAX_CARDS; i++) {
        if (i < n) {
            render_card_bitmap(i);
        } else {
            free(card_buf[i]);
            card_buf[i] = NULL;
        }
    }
    if (n == 0) {
        lv_obj_add_flag(carousel_obj, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(dots_row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(clear_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(empty_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(empty_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(carousel_obj, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(clear_btn, LV_OBJ_FLAG_HIDDEN);
        carousel_compose(scroll_x, 0, false);
        lv_obj_invalidate(carousel_obj);
        dots_update();
    }
}

static void snap_step(void *var, int32_t v)
{
    scroll_x = v;
    carousel_compose(scroll_x, 0, true);
}

static void snap_done(lv_anim_t *a)
{
    dots_update();
}

static void animate_to_card(int target)
{
    int n = card_count();
    target = LV_CLAMP(0, target, LV_MAX(0, n - 1));
    focused = target;
    int dest = target * STEP_X;
    if (scroll_x == dest) {
        dots_update();
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &anim_token);
    lv_anim_set_exec_cb(&a, snap_step);
    lv_anim_set_values(&a, scroll_x, dest);
    lv_anim_set_duration(&a, LV_CLAMP(90, LV_ABS(dest - scroll_x) * 200 / STEP_X, 220));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, snap_done);
    lv_anim_start(&a);
}

static void lift_step(void *var, int32_t v)
{
    lift_y = v;
    carousel_compose(scroll_x, lift_y, true);
}

static void dismiss_done(lv_anim_t *a)
{
    if (!page) {
        return;
    }
    int n = card_count();
    if (focused < n) {
        card_drop(focused);
    }
    rebuild_all();
}

static void animate_dismiss(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &anim_token);
    lv_anim_set_exec_cb(&a, lift_step);
    lv_anim_set_values(&a, lift_y, -CAROUSEL_H);
    lv_anim_set_duration(&a, 140);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_completed_cb(&a, dismiss_done);
    lv_anim_start(&a);
}

static void animate_lift_back(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &anim_token);
    lv_anim_set_exec_cb(&a, lift_step);
    lv_anim_set_values(&a, lift_y, 0);
    lv_anim_set_duration(&a, 140);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void clear_all_clicked(lv_event_t *e)
{
    while (cards[0].app) {
        card_drop(0);
    }
    lv_async_call(close_async, NULL);
}

/* ---------- direct 60 fps drag & tap input ---------- */

static void touch_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p;

    if (code == LV_EVENT_PRESSED) {
        if (!indev) {
            return;
        }
        lv_anim_delete(&anim_token, NULL);
        lv_indev_get_point(indev, &drag_start);
        drag_active = true;
        drag_moved = false;
        drag_axis = 0;
        drag_start_scroll = scroll_x;
        drag_last_x = drag_start.x;
        drag_vel_x = 0;
        drag_dx = 0;
        drag_dy = 0;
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
        drag_vel_x = p.x - drag_last_x;
        drag_last_x = p.x;
        if (!drag_moved && (LV_ABS(dx) > DRAG_SLOP || LV_ABS(dy) > DRAG_SLOP)) {
            drag_moved = true;
            drag_axis = LV_ABS(dx) >= LV_ABS(dy) ? 1 : 2;
        }
        if (!drag_moved || card_count() == 0) {
            return;
        }
        drag_dx = dx;
        drag_dy = dy;
        int n = card_count();
        int max_scroll = (n - 1) * STEP_X;
        if (drag_axis == 1) {
            int raw = drag_start_scroll - dx;
            if (raw < 0) {
                scroll_x = raw / 3;
            } else if (raw > max_scroll) {
                scroll_x = max_scroll + (raw - max_scroll) / 3;
            } else {
                scroll_x = raw;
            }
            carousel_compose(scroll_x, 0, true);
        } else if (dy < 0) {
            lift_y = LV_MAX(-CAROUSEL_H, dy);
            carousel_compose(scroll_x, lift_y, true);
        }
        return;
    }

    // Released or press lost
    drag_active = false;
    int n = card_count();
    if (code == LV_EVENT_PRESS_LOST) {
        if (lift_y < 0) {
            animate_lift_back();
        } else {
            animate_to_card(focused);
        }
        return;
    }
    if (drag_moved) {
        if (n == 0) {
            return;
        }
        if (drag_axis == 1) {
            int target = focused;
            if ((drag_dx <= -FLIP_DIST || drag_vel_x <= -FLICK_VEL) && focused + 1 < n) {
                target = focused + 1;
            } else if ((drag_dx >= FLIP_DIST || drag_vel_x >= FLICK_VEL) && focused > 0) {
                target = focused - 1;
            }
            animate_to_card(target);
        } else if (drag_axis == 2 && drag_dy <= -DISMISS_DIST) {
            animate_dismiss();
        } else if (lift_y < 0) {
            animate_lift_back();
        }
        return;
    }

    // Stationary tap
    if (n == 0) {
        lv_async_call(close_async, NULL);
        return;
    }
    int tx = drag_start.x, ty = drag_start.y;
    if (ty >= CAROUSEL_Y && ty < CAROUSEL_Y + CAROUSEL_H) {
        if (tx >= CENTER_X && tx < CENTER_X + CARD_W) {
            // Top-right X button on the centered card (matches drawn circle x=326..361)
            if (tx >= CENTER_X + CARD_W - 46 && ty < CAROUSEL_Y + 54) {
                animate_dismiss();
            } else {
                lv_async_call(open_app, (void *)cards[focused].app);
            }
        } else if (tx < CENTER_X - 8 && focused > 0) {
            animate_to_card(focused - 1);
        } else if (tx > CENTER_X + CARD_W + 8 && focused + 1 < n) {
            animate_to_card(focused + 1);
        } else {
            lv_async_call(close_async, NULL);
        }
    } else {
        lv_async_call(close_async, NULL);
    }
}

/* ---------- lifecycle ---------- */

void recents_open(void)
{
    if (page) {
        return;
    }
    init_insets();
    recents_capture();
    focused = 0;
    scroll_x = 0;
    lift_y = 0;
    drag_active = false;

    view_buf = heap_caps_malloc(UI_SCREEN_W * CAROUSEL_H * 2, MALLOC_CAP_SPIRAM);
    if (!view_buf) {
        return;
    }
    view_dsc = (lv_image_dsc_t) {
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                    .w = UI_SCREEN_W, .h = CAROUSEL_H, .stride = UI_SCREEN_W * 2 },
        .data_size = UI_SCREEN_W * CAROUSEL_H * 2,
        .data = (const uint8_t *)view_buf,
    };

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
    static const lv_event_code_t codes[] = {
        LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST
    };
    for (int i = 0; i < 4; i++) {
        lv_obj_add_event_cb(page, touch_event, codes[i], NULL);
    }
    lv_obj_move_to_index(page, 0);          // the status bar stays on top

    carousel_obj = lv_image_create(page);
    lv_image_set_src(carousel_obj, &view_dsc);
    lv_obj_set_pos(carousel_obj, 0, CAROUSEL_Y);
    lv_obj_remove_flag(carousel_obj, LV_OBJ_FLAG_CLICKABLE);

    empty_lbl = lv_label_create(page);
    lv_label_set_text(empty_lbl, "No recent apps");
    lv_obj_set_style_text_color(empty_lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_obj_center(empty_lbl);

    dots_row = lv_obj_create(page);
    lv_obj_remove_style_all(dots_row);
    lv_obj_set_size(dots_row, LV_SIZE_CONTENT, 10);
    lv_obj_align(dots_row, LV_ALIGN_TOP_MID, 0, CAROUSEL_Y + CAROUSEL_H + 12);
    lv_obj_set_flex_flow(dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(dots_row, 8, 0);
    lv_obj_remove_flag(dots_row, LV_OBJ_FLAG_CLICKABLE);

    clear_btn = lv_obj_create(page);
    lv_obj_remove_style_all(clear_btn);
    lv_obj_set_size(clear_btn, 136, 40);
    lv_obj_align(clear_btn, LV_ALIGN_BOTTOM_MID, 0, -24);
    ui_glass_style(clear_btn);
    lv_obj_set_style_radius(clear_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(clear_btn, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
    lv_obj_add_event_cb(clear_btn, clear_all_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(clear_btn);
    lv_label_set_text(cl, "Clear all");
    lv_obj_set_style_text_font(cl, &ui_font_16, 0);
    lv_obj_set_style_text_color(cl, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(cl);

    rebuild_all();
    motion_reveal_grow(&(lv_area_t) { CENTER_X, UI_SCREEN_H - 12, CENTER_X + CARD_W, UI_SCREEN_H - 1 });
}

void recents_close(void)
{
    if (!page) {
        return;
    }
    drag_active = false;
    motion_reveal_begin();
    lv_obj_delete(page);
    page = NULL;
    carousel_obj = NULL;
    dots_row = NULL;
    clear_btn = NULL;
    empty_lbl = NULL;
    cache_free();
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
    lv_obj_set_style_text_color(empty_lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    ui_glass_style(clear_btn);
    lv_obj_set_style_radius(clear_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(clear_btn, 0), lv_color_hex(UI_COLOR_TEXT), 0);
    rebuild_all();
}
