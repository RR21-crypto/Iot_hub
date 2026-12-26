/*
 * Home screen: the wallpaper with a grid of app icons built from the app registry.
 * Plates and icons are drawn into one picture; only the names and press effects are LVGL objects.
 */
#include <stdint.h>
#include "app_registry.h"
#include "ui/ridge.h"
#include "ui/ui_common.h"
#include "ui/launcher.h"

#define COLS            3
#define ROWS            3
#define ICON_SIZE       92
#define ICON_RADIUS     28
#define CELL_W          148
#define CELL_H          146
#define GRID_X          46
#define GRID_Y          48
#define NAME_Y          100         // below the top of the icon

static lv_obj_t *screen;
static launcher_open_cb_t open_cb;

static void icon_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (open_cb) {
        open_cb(index);
    }
}

static void icon_create(ridge_page_t *page, int index, const app_desc_t *app)
{
    int x = GRID_X + index % COLS * CELL_W, y = GRID_Y + index / COLS * CELL_H;
    const lv_image_dsc_t *img = app->get_icon_img ? app->get_icon_img() : app->icon_img;

    lv_obj_t *btn = lv_obj_create(screen);
    lv_obj_remove_style_all(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, ICON_SIZE, ICON_SIZE);
    lv_obj_set_ext_click_area(btn, 20);
    lv_obj_set_style_radius(btn, ICON_RADIUS, 0);
    lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_30, LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, icon_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    if (page) {
        ridge_page_glass(page, x, y, ICON_SIZE, ICON_SIZE, ICON_RADIUS, RIDGE_APP, app->color);
    } else {                                        // no memory for the picture: plain buttons
        lv_obj_set_style_bg_color(btn, lv_color_hex(app->color), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    }
    if (page && img && img->header.cf == LV_COLOR_FORMAT_ARGB8888 && img->header.w <= ICON_SIZE) {
        ridge_page_image(page, x + (ICON_SIZE - img->header.w) / 2, y + (ICON_SIZE - img->header.h) / 2, img);
    } else {
        lv_obj_t *icon = lv_label_create(btn);
        lv_label_set_text(icon, app->icon ? app->icon : LV_SYMBOL_FILE);
        lv_obj_set_style_text_font(icon, &lv_font_montserrat_48, 0);
        lv_obj_set_style_text_color(icon, lv_color_white(), 0);
        lv_obj_center(icon);
    }

    lv_obj_t *name = lv_label_create(screen);
    lv_label_set_text(name, app->name);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(name, CELL_W - 8, 20);
    lv_obj_set_pos(name, x - (CELL_W - 8 - ICON_SIZE) / 2, y + NAME_Y);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_16, 0);
}

lv_obj_t *launcher_create(launcher_open_cb_t on_open)
{
    open_cb = on_open;
    screen = ui_screen_create();

    ridge_page_t *page = ridge_page_begin(false);
    for (size_t i = 0; i < app_registry_count() && i < COLS * ROWS; i++) {
        icon_create(page, (int)i, app_registry_get(i));
    }
    lv_image_dsc_t *wall = ridge_page_finish(page);
    if (wall) {
        lv_obj_set_style_bg_image_src(screen, wall, 0);
    }
    return screen;
}

lv_obj_t *launcher_screen(void)
{
    return screen;
}
