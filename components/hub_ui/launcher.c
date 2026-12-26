/*
 * Home screen: the wallpaper with a grid of app icons and a dock, built from the app registry.
 * Plates and icons are drawn into one picture; only the names and press effects are LVGL objects.
 */
#include <stdint.h>
#include "app_registry.h"
#include "ui/ridge.h"
#include "ui/ui_common.h"
#include "ui/launcher.h"

#define COLS            3
#define ROWS            2
#define ICON_SIZE       92
#define CELL_W          148
#define CELL_H          146
#define GRID_X          46
#define GRID_Y          48
#define NAME_Y          100         // below the top of the icon
#define DOCK_Y          374
#define DOCK_H          92
#define DOCK_ICON       64
#define DOCK_STEP       91
#define DOCK_MAX        4

static lv_obj_t *screen;
static launcher_open_cb_t open_cb;
static lv_area_t last_icon = { 200, 200, 279, 279 };

static void icon_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_get_coords(lv_event_get_target_obj(e), &last_icon);
    if (open_cb) {
        open_cb(index);
    }
}

static void icon_create(ridge_page_t *page, int index, int x, int y, bool docked)
{
    const app_desc_t *app = app_registry_get(index);
    const lv_image_dsc_t *img = app->get_icon_img ? app->get_icon_img() : app->icon_img;
    int size = docked ? DOCK_ICON : ICON_SIZE, radius = docked ? 20 : 28;

    lv_obj_t *btn = lv_obj_create(screen);
    lv_obj_remove_style_all(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, size, size);
    lv_obj_set_ext_click_area(btn, docked ? 12 : 20);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_30, LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, icon_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    if (page) {
        ridge_page_glass(page, x, y, size, size, radius, RIDGE_APP, app->color);
    } else {                                        // no memory for the picture: plain buttons
        lv_obj_set_style_bg_color(btn, lv_color_hex(app->color), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    }
    if (page && img && img->header.cf == LV_COLOR_FORMAT_ARGB8888 && img->header.w == img->header.h) {
        int pic = docked ? 40 : 58;
        ridge_page_image(page, x + (size - pic) / 2, y + (size - pic) / 2, pic, img);
    } else {
        lv_obj_t *icon = lv_label_create(btn);
        lv_label_set_text(icon, app->icon ? app->icon : LV_SYMBOL_FILE);
        lv_obj_set_style_text_font(icon, docked ? &ui_font_24 : &ui_font_48, 0);
        lv_obj_set_style_text_color(icon, lv_color_white(), 0);
        lv_obj_center(icon);
    }
    if (docked) {
        return;
    }
    lv_obj_t *name = lv_label_create(screen);
    lv_label_set_text(name, app->name);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(name, CELL_W - 8, 20);
    lv_obj_set_pos(name, x - (CELL_W - 8 - ICON_SIZE) / 2, y + NAME_Y);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(name, &ui_font_16, 0);
}

static void dock_create(ridge_page_t *page)
{
    int apps[DOCK_MAX], n = 0;
    for (int pos = 1; pos <= DOCK_MAX; pos++) {
        for (size_t i = 0; i < app_registry_count(); i++) {
            if (app_registry_get(i)->dock == pos) {
                apps[n++] = (int)i;
                break;
            }
        }
    }
    if (n == 0) {
        return;
    }
    int w = n * DOCK_STEP + 8, left = (UI_SCREEN_W - w) / 2;
    if (page) {
        ridge_page_glass(page, left, DOCK_Y, w, DOCK_H, 28, RIDGE_DOCK, 0);
    }
    for (int i = 0; i < n; i++) {
        icon_create(page, apps[i], left + 18 + i * DOCK_STEP, DOCK_Y + (DOCK_H - DOCK_ICON) / 2, true);
    }
}

lv_obj_t *launcher_create(launcher_open_cb_t on_open)
{
    open_cb = on_open;
    screen = ui_screen_create();

    ridge_page_t *page = ridge_page_begin(false);
    int cell = 0;
    for (size_t i = 0; i < app_registry_count() && cell < COLS * ROWS; i++) {
        if (!app_registry_get(i)->dock_only) {
            icon_create(page, (int)i, GRID_X + cell % COLS * CELL_W, GRID_Y + cell / COLS * CELL_H, false);
            cell++;
        }
    }
    dock_create(page);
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

void launcher_last_icon(lv_area_t *area)
{
    *area = last_icon;
}
