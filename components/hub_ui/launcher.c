/*
 * Home screen: the wallpaper with paged grids of app icons and a persistent dock, built from the
 * app registry. Plates and icons are baked into one Ridge picture per page; only names, page dots
 * and press feedback are LVGL objects.
 */
#include <stdint.h>
#include "app_registry.h"
#include "ui/motion.h"
#include "ui/ridge.h"
#include "ui/ui_common.h"
#include "ui/launcher.h"

#define COLS            3
#define ROWS            2
#define PER_PAGE        (COLS * ROWS)
#define MAX_PAGES       4
#define MAX_GRID_APPS   (PER_PAGE * MAX_PAGES)
#define ICON_SIZE       92
#define CELL_W          148
#define CELL_H          146
#define GRID_X          46
#define GRID_Y          48
#define NAME_Y          100         // below the top of the icon
#define DOTS_Y          352
#define DOCK_Y          374
#define DOCK_H          92
#define DOCK_ICON       64
#define DOCK_STEP       91
#define DOCK_MAX        4

static lv_obj_t *screen;
static lv_obj_t *grid_layer;
static lv_obj_t *dots_row;
static launcher_open_cb_t open_cb;
static lv_area_t last_icon = { 200, 200, 279, 279 };

static int grid_apps[MAX_GRID_APPS];
static int grid_count;
static int dock_apps[DOCK_MAX];
static int dock_count;
static int pages_total = 1;
static int current_page;
static lv_image_dsc_t *page_walls[MAX_PAGES];
static bool bake_busy;
static bool bake_dirty;
static int bake_page_idx;

static void collect_apps(void)
{
    grid_count = 0;
    for (size_t i = 0; i < app_registry_count() && grid_count < MAX_GRID_APPS; i++) {
        if (!app_registry_get(i)->dock_only) {
            grid_apps[grid_count++] = (int)i;
        }
    }
    pages_total = LV_MAX(1, (grid_count + PER_PAGE - 1) / PER_PAGE);

    dock_count = 0;
    for (int pos = 1; pos <= DOCK_MAX; pos++) {
        for (size_t i = 0; i < app_registry_count(); i++) {
            if (app_registry_get(i)->dock == pos) {
                dock_apps[dock_count++] = (int)i;
                break;
            }
        }
    }
}

static void icon_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_get_coords(lv_event_get_target_obj(e), &last_icon);
    if (open_cb) {
        open_cb(index);
    }
}

static void draw_app_on_page(ridge_page_t *page, int index, int x, int y, bool docked)
{
    const app_desc_t *app = app_registry_get(index);
    const lv_image_dsc_t *img = app->get_icon_img ? app->get_icon_img() : app->icon_img;
    int size = docked ? DOCK_ICON : ICON_SIZE, radius = docked ? 20 : 28;
    ridge_page_glass(page, x, y, size, size, radius, RIDGE_APP, app->color);
    if (img && img->header.cf == LV_COLOR_FORMAT_ARGB8888 && img->header.w == img->header.h) {
        int pic = docked ? 40 : 58;
        ridge_page_image(page, x + (size - pic) / 2, y + (size - pic) / 2, pic, img);
    }
}

static lv_image_dsc_t *bake_page(int pg)
{
    ridge_page_t *page = ridge_page_begin(false);
    if (!page) {
        return NULL;
    }
    int start = pg * PER_PAGE;
    for (int cell = 0; cell < PER_PAGE && start + cell < grid_count; cell++) {
        draw_app_on_page(page, grid_apps[start + cell],
                         GRID_X + cell % COLS * CELL_W, GRID_Y + cell / COLS * CELL_H, false);
    }
    if (dock_count > 0) {
        int w = dock_count * DOCK_STEP + 8, left = (UI_SCREEN_W - w) / 2;
        ridge_page_glass(page, left, DOCK_Y, w, DOCK_H, 28, RIDGE_DOCK, 0);
        for (int i = 0; i < dock_count; i++) {
            draw_app_on_page(page, dock_apps[i], left + 18 + i * DOCK_STEP,
                             DOCK_Y + (DOCK_H - DOCK_ICON) / 2, true);
        }
    }
    return ridge_page_finish(page);
}

static void widget_icon_create(lv_obj_t *parent, int index, int x, int y, bool docked, bool has_wall)
{
    const app_desc_t *app = app_registry_get(index);
    const lv_image_dsc_t *img = app->get_icon_img ? app->get_icon_img() : app->icon_img;
    int size = docked ? DOCK_ICON : ICON_SIZE, radius = docked ? 20 : 28;

    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, size, size);
    lv_obj_set_ext_click_area(btn, docked ? 12 : 20);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_30, LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, icon_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    bool baked_img = has_wall && img && img->header.cf == LV_COLOR_FORMAT_ARGB8888 && img->header.w == img->header.h;
    if (!has_wall) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(app->color), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    }
    if (!baked_img) {
        lv_obj_t *icon = lv_label_create(btn);
        lv_label_set_text(icon, app->icon ? app->icon : LV_SYMBOL_FILE);
        lv_obj_set_style_text_font(icon, docked ? &ui_font_24 : &ui_font_48, 0);
        lv_obj_set_style_text_color(icon, lv_color_white(), 0);
        lv_obj_center(icon);
    }
    if (docked) {
        return;
    }
    lv_obj_t *name = lv_label_create(parent);
    lv_label_set_text(name, app->name);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(name, CELL_W - 8, 20);
    lv_obj_set_pos(name, x - (CELL_W - 8 - ICON_SIZE) / 2, y + NAME_Y);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(name, &ui_font_16, 0);
    lv_obj_set_style_text_color(name, lv_color_hex(UI_COLOR_TEXT), 0);
}

static void dots_rebuild(void)
{
    lv_obj_clean(dots_row);
    if (pages_total <= 1) {
        lv_obj_add_flag(dots_row, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(dots_row, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < pages_total; i++) {
        lv_obj_t *dot = lv_obj_create(dots_row);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, i == current_page ? 16 : 6, 6);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(i == current_page ? UI_COLOR_TEXT : ui_palette()->icon_off), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }
}

static void render_page_widgets(void)
{
    bool has_wall = page_walls[current_page] != NULL;
    lv_obj_set_style_bg_image_src(screen, page_walls[current_page], 0);
    lv_obj_clean(grid_layer);

    int start = current_page * PER_PAGE;
    for (int cell = 0; cell < PER_PAGE && start + cell < grid_count; cell++) {
        widget_icon_create(grid_layer, grid_apps[start + cell],
                           GRID_X + cell % COLS * CELL_W, GRID_Y + cell / COLS * CELL_H, false, has_wall);
    }
    if (dock_count > 0) {
        int w = dock_count * DOCK_STEP + 8, left = (UI_SCREEN_W - w) / 2;
        for (int i = 0; i < dock_count; i++) {
            widget_icon_create(grid_layer, dock_apps[i], left + 18 + i * DOCK_STEP,
                               DOCK_Y + (DOCK_H - DOCK_ICON) / 2, true, has_wall);
        }
    }
    dots_rebuild();
}

static lv_image_dsc_t *async_bake_job(void)
{
    return bake_page(bake_page_idx);
}

static void async_bake_done(lv_image_dsc_t *img)
{
    bake_busy = false;
    if (bake_dirty) {
        ridge_image_free(img);
        bake_dirty = false;
        bake_busy = true;
        bake_page_idx = current_page;
        ridge_draw_async(async_bake_job, async_bake_done);
        return;
    }
    if (!img) {
        return;
    }
    int pg = bake_page_idx;
    lv_image_dsc_t *old = page_walls[pg];
    page_walls[pg] = img;
    if (pg == current_page) {
        render_page_widgets();
    }
    ridge_image_free(old);
}

static void request_async_bake(int pg)
{
    if (bake_busy) {
        bake_dirty = true;
    } else {
        bake_busy = true;
        bake_page_idx = pg;
        ridge_draw_async(async_bake_job, async_bake_done);
    }
}

static void screen_gesture(lv_event_t *e)
{
    if (pages_total <= 1) {
        return;
    }
    lv_indev_t *indev = lv_indev_active();
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_LEFT && current_page + 1 < pages_total) {
        lv_indev_wait_release(indev);
        launcher_set_page(current_page + 1);
    } else if (dir == LV_DIR_RIGHT && current_page > 0) {
        lv_indev_wait_release(indev);
        launcher_set_page(current_page - 1);
    }
}

int launcher_page_count(void)
{
    return pages_total;
}

void launcher_set_page(int pg)
{
    if (!screen || pg < 0 || pg >= pages_total || pg == current_page) {
        return;
    }
    bool forward = pg > current_page;
    current_page = pg;
    if (!page_walls[pg]) {
        page_walls[pg] = bake_page(pg);
    }
    motion_reveal_begin();
    render_page_widgets();
    motion_reveal_side(forward);
}

void launcher_apply_theme(void)
{
    if (!screen) {
        return;
    }
    lv_obj_set_style_bg_color(screen, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_set_style_bg_image_src(screen, NULL, 0);
    for (int i = 0; i < MAX_PAGES; i++) {
        ridge_image_free(page_walls[i]);
        page_walls[i] = NULL;
    }
    render_page_widgets();
    request_async_bake(current_page);
}

lv_obj_t *launcher_create(launcher_open_cb_t on_open)
{
    open_cb = on_open;
    collect_apps();
    current_page = 0;

    screen = ui_screen_create();
    lv_obj_add_event_cb(screen, screen_gesture, LV_EVENT_GESTURE, NULL);

    grid_layer = lv_obj_create(screen);
    lv_obj_remove_style_all(grid_layer);
    lv_obj_set_size(grid_layer, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_remove_flag(grid_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(grid_layer, LV_OBJ_FLAG_CLICKABLE);

    dots_row = lv_obj_create(screen);
    lv_obj_remove_style_all(dots_row);
    lv_obj_set_size(dots_row, LV_SIZE_CONTENT, 12);
    lv_obj_align(dots_row, LV_ALIGN_TOP_MID, 0, DOTS_Y);
    lv_obj_set_flex_flow(dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dots_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dots_row, 8, 0);
    lv_obj_remove_flag(dots_row, LV_OBJ_FLAG_CLICKABLE);

    page_walls[0] = bake_page(0);
    render_page_widgets();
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
