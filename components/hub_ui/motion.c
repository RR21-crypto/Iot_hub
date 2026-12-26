/*
 * Reveal animations and fast scrolling. See motion.h.
 */
#include <string.h>
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_timer.h"
#include "src/display/lv_display_private.h"
#include "src/misc/lv_area_private.h"
#include "ui/motion.h"
#include "ui/ui_common.h"

#define REVEAL_MS       260
#define MAX_PIXELS      (UI_SCREEN_W * 60)  // new pixels per frame; more takes longer than 33 ms
#define SHEET_TOP       14          // rounded part of the sheet above the moving rows

/* ---------- reveal ---------- */

static struct {
    lv_area_t from, to, now;
    int v;                  // progress of `now`, 0..1024
    bool running;
    bool interrupted;       // a new one began before the last one ended: just draw everything
} rv;

static void redraw(int x1, int y1, int x2, int y2)
{
    if (x2 >= x1 && y2 >= y1) {
        lv_area_t a = { x1, y1, x2, y2 };
        lv_obj_invalidate_area(lv_layer_top(), &a);
    }
}

// Redraw the part of `big` that is outside of `small`
static void redraw_ring(const lv_area_t *big, const lv_area_t *small)
{
    redraw(big->x1, big->y1, big->x2, small->y1 - 1);
    redraw(big->x1, small->y2 + 1, big->x2, big->y2);
    redraw(big->x1, small->y1, small->x1 - 1, small->y2);
    redraw(small->x2 + 1, small->y1, big->x2, small->y2);
}

static lv_area_t area_at(int v)
{
    return (lv_area_t) {
        rv.from.x1 + (rv.to.x1 - rv.from.x1) * v / 1024, rv.from.y1 + (rv.to.y1 - rv.from.y1) * v / 1024,
        rv.from.x2 + (rv.to.x2 - rv.from.x2) * v / 1024, rv.from.y2 + (rv.to.y2 - rv.from.y2) * v / 1024,
    };
}

static void reveal_step(void *var, int32_t v)
{
    if (v <= rv.v) {
        return;
    }
    lv_area_t a = area_at(v);
    int now = lv_area_get_size(&rv.now);
    while (v > rv.v + 16 && LV_ABS((int)lv_area_get_size(&a) - now) > MAX_PIXELS) {
        v -= 16;
        a = area_at(v);
    }
    rv.v = v;
    if (rv.to.y2 - rv.to.y1 >= rv.from.y2 - rv.from.y1 && rv.to.x2 - rv.to.x1 >= rv.from.x2 - rv.from.x1) {
        redraw_ring(&a, &rv.now);
    } else {
        redraw_ring(&rv.now, &a);
        if (v == 1024) {
            redraw(a.x1, a.y1, a.x2, a.y2);
        }
    }
    rv.now = a;
}

static void run(void);

static void reveal_done(lv_anim_t *a)
{
    if (rv.v < 1024) {
        run();                  // the time was over before everything was drawn
    } else {
        rv.running = false;
    }
}

static void run(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &rv);
    lv_anim_set_exec_cb(&a, reveal_step);
    lv_anim_set_values(&a, rv.v, 1024);
    lv_anim_set_duration(&a, LV_MAX(REVEAL_MS * (1024 - rv.v) / 1024, 1));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, reveal_done);
    lv_anim_start(&a);
}

void motion_reveal_begin(void)
{
    if (rv.running) {
        lv_anim_delete(&rv, reveal_step);
        rv.running = false;
        rv.interrupted = true;
    }
    lv_display_enable_invalidation(NULL, false);
}

static void reveal(const lv_area_t *from, const lv_area_t *to, bool grow)
{
    lv_obj_update_layout(lv_layer_top());
    lv_obj_update_layout(lv_screen_active());   // otherwise the first frame would redraw everything
    lv_display_enable_invalidation(NULL, true);
    if (rv.interrupted) {
        rv.interrupted = false;
        lv_obj_invalidate(lv_layer_top());
        redraw(0, 0, UI_SCREEN_W - 1, UI_SCREEN_H - 1);
        return;
    }
    rv.from = *from;
    rv.to = *to;
    rv.now = *from;
    rv.v = 0;
    rv.running = true;
    if (grow) {
        redraw(from->x1, from->y1, from->x2, from->y2);
    }
    run();
}

static const lv_area_t full = { 0, 0, UI_SCREEN_W - 1, UI_SCREEN_H - 1 };

void motion_reveal_grow(const lv_area_t *from)
{
    reveal(from, &full, true);
}

void motion_reveal_shrink(const lv_area_t *to)
{
    reveal(&full, to, false);
}

void motion_reveal_side(bool from_right)
{
    lv_area_t edge = full;
    if (from_right) {
        edge.x1 = edge.x2 - 7;
    } else {
        edge.x2 = 7;
    }
    reveal(&edge, &full, true);
}

/* ---------- fast scroll ---------- */

static lv_obj_t *scroller;          // the one on the active screen; NULL when there is none
static int drawn_y;                 // scroll position of the picture in the frame buffer
static lv_obj_t *overlay_scroller;  // top-layer scroller (e.g. Notification Shade)
static int overlay_drawn_y;
static uint32_t shift_us;
static bool hooked;

static void add_area(lv_display_t *disp, lv_area_t a, const lv_area_t *clip)
{
    if (lv_area_intersect(&a, &a, clip) && disp->inv_p < LV_INV_BUF_SIZE) {
        disp->inv_areas[disp->inv_p++] = a;
    }
}

static bool shift_rows(const lv_area_t *v, int dy)
{
    void *fb = NULL;
    if (esp_lcd_rgb_panel_get_frame_buffer(bsp_display_get_panel(), 1, &fb) != ESP_OK || !fb) {
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    const int stride = UI_SCREEN_W * 2, len = lv_area_get_width(v) * 2;
    uint8_t *base = (uint8_t *)fb + v->x1 * 2;
    // The LCD driver reads the buffer through the cache (bounce buffers), so no write-back is needed
    if (dy > 0) {
        for (int y = v->y2; y >= v->y1 + dy; y--) {
            memcpy(base + y * stride, base + (y - dy) * stride, len);
        }
    } else {
        for (int y = v->y1; y <= v->y2 + dy; y++) {
            memcpy(base + y * stride, base + (y - dy) * stride, len);
        }
    }
    shift_us += (uint32_t)(esp_timer_get_time() - t0);
    return true;
}

// Before a redraw: replace "redraw the full scroller" by a shift and the few areas that need it
static void refresh_starts(lv_event_t *e)
{
    lv_display_t *disp = lv_event_get_target(e);
    lv_obj_t *ov_parent = overlay_scroller ? lv_obj_get_parent(overlay_scroller) : NULL;
    bool ov_active = overlay_scroller && ov_parent
                     && !lv_obj_has_flag(ov_parent, LV_OBJ_FLAG_HIDDEN)
                     && lv_obj_get_height(ov_parent) >= UI_SCREEN_H;
    if (ov_active && scroller) {
        drawn_y = lv_obj_get_scroll_y(scroller);
    } else if (!ov_active && overlay_scroller) {
        overlay_drawn_y = lv_obj_get_scroll_y(overlay_scroller);
    }

    lv_obj_t *target = ov_active ? overlay_scroller : scroller;
    int *p_drawn_y = ov_active ? &overlay_drawn_y : &drawn_y;
    if (!target) {
        return;
    }
    int y = lv_obj_get_scroll_y(target), dy = *p_drawn_y - y;
    lv_area_t v;
    lv_obj_get_coords(target, &v);
    if (dy == 0 || rv.running
            || (!ov_active && lv_obj_get_screen(target) != lv_screen_active())
            || !lv_area_intersect(&v, &v, &full)) {
        *p_drawn_y = y;
        return;
    }
    *p_drawn_y = y;
    int h = lv_area_get_height(&v), own = -1;
    if (LV_ABS(dy) >= h * 3 / 4) {
        return;
    }
    for (uint32_t i = 0; i < disp->inv_p; i++) {
        const lv_area_t *a = &disp->inv_areas[i];
        if (a->x1 == v.x1 && a->y1 == v.y1 && a->x2 == v.x2 && a->y2 == v.y2) {
            own = (int)i;
        } else if (lv_area_is_in(&v, a, 0)) {
            return;                 // everything is redrawn anyway
        }
    }
    if (own < 0) {
        return;
    }
    // Things drawn above the scroller would be shifted too
    lv_area_t over[6];
    int overs = 0;
    lv_obj_t *layers[] = { lv_layer_top(), lv_layer_sys() };
    int32_t ov_idx = ov_active ? lv_obj_get_index(ov_parent) : -1;
    for (int l = 0; l < 2; l++) {
        uint32_t start = (ov_active && l == 0 && ov_idx >= 0) ? (uint32_t)(ov_idx + 1) : 0;
        for (uint32_t i = start; i < lv_obj_get_child_count(layers[l]); i++) {
            lv_obj_t *o = lv_obj_get_child(layers[l], i);
            lv_area_t a;
            lv_obj_get_coords(o, &a);
            if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || !lv_area_intersect(&a, &a, &v)) {
                continue;
            }
            if (overs == 6 || lv_area_get_height(&a) > h / 4) {
                return;
            }
            over[overs++] = a;
        }
    }
    if (!shift_rows(&v, dy)) {
        return;
    }
    disp->inv_areas[own] = v;       // now only the rows that came in
    if (dy > 0) {
        disp->inv_areas[own].y2 = v.y1 + dy - 1;
    } else {
        disp->inv_areas[own].y1 = v.y2 + dy + 1;
    }
    // Changes inside the scroller may belong to the old or to the new position: redraw both
    uint32_t n = disp->inv_p;
    for (uint32_t i = 0; i < n; i++) {
        lv_area_t a = disp->inv_areas[i];
        if ((int)i != own && lv_area_is_on(&a, &v)) {
            lv_area_move(&a, 0, dy);
            add_area(disp, a, &v);
        }
    }
    for (int i = 0; i < overs; i++) {
        lv_area_t a = over[i];
        add_area(disp, a, &v);
        lv_area_move(&a, 0, dy);
        add_area(disp, a, &v);
    }
}

static void scroller_deleted(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target_obj(e);
    if (scroller == obj) {
        scroller = NULL;
    }
    if (overlay_scroller == obj) {
        overlay_scroller = NULL;
    }
}

static void ensure_hooked(void)
{
    if (!hooked) {
        lv_display_add_event_cb(lv_display_get_default(), refresh_starts, LV_EVENT_REFR_START, NULL);
        hooked = true;
    }
}

uint32_t motion_scroller_bg_color(void)
{
    return ui_night_is_enabled() ? UI_COLOR_BG : 0xE9EFEE;
}

lv_obj_t *motion_scroller_create(lv_obj_t *parent)
{
    ensure_hooked();
    uint32_t sheet_col = motion_scroller_bg_color();
    lv_obj_t *sheet = lv_obj_create(parent);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_width(sheet, lv_pct(100));
    lv_obj_set_flex_grow(sheet, 1);
    lv_obj_set_style_radius(sheet, 24, 0);
    lv_obj_set_style_bg_color(sheet, lv_color_hex(sheet_col), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_top(sheet, SHEET_TOP, 0);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *s = lv_obj_create(sheet);
    lv_obj_remove_style_all(s);
    lv_obj_set_size(s, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s, lv_color_hex(sheet_col), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_scroll_dir(s, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s, scroller_deleted, LV_EVENT_DELETE, NULL);
    scroller = s;
    drawn_y = 0;
    return s;
}

void motion_overlay_scroller_register(lv_obj_t *s)
{
    ensure_hooked();
    overlay_scroller = s;
    overlay_drawn_y = s ? lv_obj_get_scroll_y(s) : 0;
    if (s) {
        lv_obj_add_event_cb(s, scroller_deleted, LV_EVENT_DELETE, NULL);
    }
}

void motion_overlay_scroller_reset(void)
{
    overlay_drawn_y = overlay_scroller ? lv_obj_get_scroll_y(overlay_scroller) : 0;
}

uint32_t motion_shift_time(void)
{
    uint32_t t = shift_us;
    shift_us = 0;
    return t;
}
