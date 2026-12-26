/*
 * Recent apps. See recents.h.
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

#define MAX_CARDS   4
#define PIC_W       180         // 3/8 of the app area (480 x 448)
#define PIC_H       168
#define LABEL_H     34
#define GRID_X      48
#define GRID_Y      42
#define GAP         24

typedef struct {
    const app_desc_t *app;      // NULL: free
    uint16_t *px;
    lv_image_dsc_t img;
} card_t;

static card_t cards[MAX_CARDS];     // newest first
static lv_obj_t *page;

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

void recents_capture(void)
{
    const app_desc_t *app = app_sm_active_app();
    void *fb = NULL;
    if (!app || page || esp_lcd_rgb_panel_get_frame_buffer(bsp_display_get_panel(), 1, &fb) != ESP_OK || !fb) {
        return;
    }
    uint16_t *px = NULL;
    for (int i = 0; i < MAX_CARDS; i++) {
        if (cards[i].app == app) {
            px = cards[i].px;       // use its memory again
            cards[i].px = NULL;
            card_drop(i);
            break;
        }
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
        const uint16_t *a = src + y * 8 / 3 * UI_SCREEN_W, *b = a + UI_SCREEN_W;
        for (int x = 0; x < PIC_W; x++) {
            int sx = x * 8 / 3;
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

static void card_clicked(lv_event_t *e)
{
    lv_async_call(open_app, lv_event_get_user_data(e));     // deletes the page: not inside its own event
}

static void page_build(void);

static void rebuild(void *unused)
{
    if (!page) {
        return;
    }
    lv_obj_clean(page);
    page_build();
}

static void remove_clicked(lv_event_t *e)
{
    const app_desc_t *app = lv_event_get_user_data(e);
    for (int i = 0; i < MAX_CARDS; i++) {
        if (cards[i].app == app) {
            lv_obj_add_flag(lv_obj_get_parent(lv_event_get_target_obj(e)), LV_OBJ_FLAG_HIDDEN);
            card_drop(i);
            break;
        }
    }
    lv_async_call(rebuild, NULL);
}

static void close_async(void *unused)
{
    recents_close();
}

static void page_clicked(lv_event_t *e)
{
    lv_async_call(close_async, NULL);
}

static void card_create(int i)
{
    card_t *c = &cards[i];
    c->img = (lv_image_dsc_t) {
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                    .w = PIC_W, .h = PIC_H, .stride = PIC_W * 2 },
        .data_size = PIC_W * PIC_H * 2,
        .data = (const uint8_t *)c->px,
    };
    lv_obj_t *box = lv_obj_create(page);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, GRID_X + i % 2 * (PIC_W + GAP), GRID_Y + i / 2 * (PIC_H + LABEL_H + 6));
    lv_obj_set_size(box, PIC_W, PIC_H + LABEL_H);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(box, card_clicked, LV_EVENT_CLICKED, (void *)c->app);

    lv_obj_t *name = lv_label_create(box);
    lv_label_set_text(name, c->app->name);
    lv_obj_set_style_text_font(name, &ui_font_16, 0);
    lv_obj_set_pos(name, 4, 8);

    lv_obj_t *img = lv_image_create(box);
    lv_image_set_src(img, &c->img);
    lv_obj_set_pos(img, 0, LABEL_H);
    lv_obj_set_style_outline_width(img, 2, 0);
    lv_obj_set_style_outline_color(img, lv_color_white(), 0);

    lv_obj_t *x = lv_obj_create(box);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 44, LABEL_H);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, 6, 0);
    lv_obj_add_event_cb(x, remove_clicked, LV_EVENT_CLICKED, (void *)c->app);
    lv_obj_t *sign = lv_label_create(x);
    lv_label_set_text(sign, LV_SYMBOL_CLOSE);
    lv_obj_center(sign);
}

static void page_build(void)
{
    int n = 0;
    while (n < MAX_CARDS && cards[n].app) {
        card_create(n++);
    }
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(page);
        lv_label_set_text(lbl, "No recent apps");
        lv_obj_center(lbl);
    }
}

void recents_open(void)
{
    if (page) {
        return;
    }
    recents_capture();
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
    lv_obj_add_event_cb(page, page_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_move_to_index(page, 0);          // the status bar stays on top
    page_build();
    motion_reveal_grow(&(lv_area_t) { 0, UI_SCREEN_H - 8, UI_SCREEN_W - 1, UI_SCREEN_H - 1 });
}

void recents_close(void)
{
    if (!page) {
        return;
    }
    motion_reveal_begin();
    lv_obj_delete(page);
    page = NULL;
    motion_reveal_shrink(&(lv_area_t) { 0, UI_SCREEN_H - 8, UI_SCREEN_W - 1, UI_SCREEN_H - 1 });
}

bool recents_is_open(void)
{
    return page != NULL;
}
