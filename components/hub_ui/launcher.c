/*
 * Home screen: the wallpaper with paged grids of app icons and a persistent dock, built from the
 * app registry. Plates and icons are baked into one Ridge picture per page; only names, page dots,
 * press feedback, long-press menu, and Edit Layout drag-and-drop overlays are LVGL objects.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "nvs.h"
#include "app_registry.h"
#include "services/store_svc.h"
#include "ui/motion.h"
#include "ui/ridge.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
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
#define NVS_NS          "launcher"
#define NVS_KEY_GRID    "grid"
#define NVS_KEY_DOCK    "dock"
#define LAYOUT_BUF_LEN  256

static lv_obj_t *screen;
static lv_obj_t *grid_layer;
static lv_obj_t *dots_row;
static lv_obj_t *menu_backdrop;
static lv_obj_t *edit_bar;
static lv_obj_t *drag_ghost;
static launcher_open_cb_t open_cb;
static lv_area_t last_icon = { 200, 200, 279, 279 };

static int grid_apps[MAX_GRID_APPS];
static int grid_count;
static int dock_apps[DOCK_MAX];
static int dock_count;
static int pages_total = 1;
static int current_page;
static lv_image_dsc_t *page_walls[MAX_PAGES];

static bool layout_loaded;
static char saved_grid[LAYOUT_BUF_LEN];
static char saved_dock[128];

static bool edit_mode;
static bool dragging;
static bool drag_src_dock;
static int drag_src_slot;
static int drag_app_idx;

static lv_image_dsc_t *bake_page(int pg);
static void render_page_widgets(void);
static void edit_exit(void);

/* ---------- NVS layout persistence ---------- */

static int find_app_by_name(const char *name)
{
    if (!name || !name[0]) {
        return -1;
    }
    for (size_t i = 0; i < app_registry_count(); i++) {
        if (strcasecmp(app_registry_get(i)->name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool int_in_array(const int *arr, int count, int val)
{
    for (int i = 0; i < count; i++) {
        if (arr[i] == val) {
            return true;
        }
    }
    return false;
}

static int find_in_dock(int app_idx)
{
    for (int i = 0; i < dock_count; i++) {
        if (dock_apps[i] == app_idx) {
            return i;
        }
    }
    return -1;
}

static void layout_load_nvs(void)
{
    if (layout_loaded) {
        return;
    }
    layout_loaded = true;
    saved_grid[0] = '\0';
    saved_dock[0] = '\0';
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        size_t gl = sizeof(saved_grid);
        if (nvs_get_str(nvs, NVS_KEY_GRID, saved_grid, &gl) != ESP_OK) {
            saved_grid[0] = '\0';
        }
        size_t dl = sizeof(saved_dock);
        if (nvs_get_str(nvs, NVS_KEY_DOCK, saved_dock, &dl) != ESP_OK) {
            saved_dock[0] = '\0';
        }
        nvs_close(nvs);
    }
}

static void save_layout(void)
{
    saved_grid[0] = '\0';
    for (int i = 0; i < grid_count; i++) {
        const app_desc_t *a = app_registry_get((size_t)grid_apps[i]);
        if (!a) {
            continue;
        }
        if (saved_grid[0]) {
            strlcat(saved_grid, ",", sizeof(saved_grid));
        }
        strlcat(saved_grid, a->name, sizeof(saved_grid));
    }
    saved_dock[0] = '\0';
    for (int i = 0; i < dock_count; i++) {
        const app_desc_t *a = app_registry_get((size_t)dock_apps[i]);
        if (!a) {
            continue;
        }
        if (saved_dock[0]) {
            strlcat(saved_dock, ",", sizeof(saved_dock));
        }
        strlcat(saved_dock, a->name, sizeof(saved_dock));
    }

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_str(nvs, NVS_KEY_GRID, saved_grid);
        nvs_set_str(nvs, NVS_KEY_DOCK, saved_dock);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

static void collect_apps(void)
{
    layout_load_nvs();
    grid_count = 0;

    // Respect saved grid order first
    if (saved_grid[0]) {
        char copy[LAYOUT_BUF_LEN];
        strlcpy(copy, saved_grid, sizeof(copy));
        char *saveptr = NULL;
        for (char *tok = strtok_r(copy, ",", &saveptr); tok && grid_count < MAX_GRID_APPS;
             tok = strtok_r(NULL, ",", &saveptr)) {
            int idx = find_app_by_name(tok);
            if (idx >= 0) {
                const app_desc_t *app = app_registry_get((size_t)idx);
                if (!app->dock_only && !store_svc_app_hidden(app->name)
                        && !int_in_array(grid_apps, grid_count, idx)) {
                    grid_apps[grid_count++] = idx;
                }
            }
        }
    }
    // Append any newly added / unrecorded visible apps
    for (size_t i = 0; i < app_registry_count() && grid_count < MAX_GRID_APPS; i++) {
        const app_desc_t *app = app_registry_get(i);
        if (!app->dock_only && !store_svc_app_hidden(app->name)
                && !int_in_array(grid_apps, grid_count, (int)i)) {
            grid_apps[grid_count++] = (int)i;
        }
    }
    pages_total = LV_MAX(1, (grid_count + PER_PAGE - 1) / PER_PAGE);

    dock_count = 0;
    if (saved_dock[0]) {
        char copy[128];
        strlcpy(copy, saved_dock, sizeof(copy));
        char *saveptr = NULL;
        for (char *tok = strtok_r(copy, ",", &saveptr); tok && dock_count < DOCK_MAX;
             tok = strtok_r(NULL, ",", &saveptr)) {
            int idx = find_app_by_name(tok);
            if (idx >= 0) {
                const app_desc_t *app = app_registry_get((size_t)idx);
                if (!store_svc_app_hidden(app->name) && !int_in_array(dock_apps, dock_count, idx)) {
                    dock_apps[dock_count++] = idx;
                }
            }
        }
    }
    if (dock_count == 0) {
        for (int pos = 1; pos <= DOCK_MAX; pos++) {
            for (size_t i = 0; i < app_registry_count(); i++) {
                const app_desc_t *app = app_registry_get(i);
                if (app->dock == pos && !store_svc_app_hidden(app->name)) {
                    dock_apps[dock_count++] = (int)i;
                    break;
                }
            }
        }
    }
    // Safety: ensure every dock_only app (Settings) stays reachable in the dock
    for (size_t i = 0; i < app_registry_count(); i++) {
        const app_desc_t *app = app_registry_get(i);
        if (app->dock_only && !int_in_array(dock_apps, dock_count, (int)i)) {
            if (dock_count < DOCK_MAX) {
                dock_apps[dock_count++] = (int)i;
            } else {
                dock_apps[DOCK_MAX - 1] = (int)i;
            }
        }
    }
}

static void invalidate_walls_and_rebake(void)
{
    for (int i = 0; i < MAX_PAGES; i++) {
        if (i != current_page) {
            ridge_image_free(page_walls[i]);
            page_walls[i] = NULL;
        }
    }
    // Bake the visible page immediately (now ~300 ms without powf) so icons never flash flat
    lv_image_dsc_t *fresh = bake_page(current_page);
    lv_image_dsc_t *old = page_walls[current_page];
    page_walls[current_page] = fresh;
    render_page_widgets();
    ridge_image_free(old);
}

/* ---------- Edit mode & drag-and-drop ---------- */

static void drag_ghost_clear(void)
{
    dragging = false;
    if (drag_ghost) {
        lv_obj_delete(drag_ghost);
        drag_ghost = NULL;
    }
}

static void edit_done_clicked(lv_event_t *e)
{
    (void)e;
    ui_sound_beep(1);
    edit_exit();
}

static void edit_prev_page(lv_event_t *e)
{
    (void)e;
    if (current_page > 0) {
        launcher_set_page(current_page - 1);
    }
}

static void edit_next_page(lv_event_t *e)
{
    (void)e;
    if (current_page + 1 < pages_total) {
        launcher_set_page(current_page + 1);
    }
}

static void edit_bar_rebuild(void)
{
    if (edit_bar) {
        lv_obj_delete(edit_bar);
        edit_bar = NULL;
    }
    if (!edit_mode || !screen) {
        return;
    }
    edit_bar = lv_obj_create(screen);
    lv_obj_set_size(edit_bar, 444, 38);
    lv_obj_align(edit_bar, LV_ALIGN_TOP_MID, 0, 326);
    lv_obj_set_style_radius(edit_bar, 16, 0);
    lv_obj_set_style_bg_color(edit_bar, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(edit_bar, LV_OPA_90, 0);
    lv_obj_set_style_border_color(edit_bar, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(edit_bar, 1, 0);
    lv_obj_set_style_pad_hor(edit_bar, 10, 0);
    lv_obj_set_style_pad_ver(edit_bar, 4, 0);
    lv_obj_set_style_pad_column(edit_bar, 6, 0);
    lv_obj_set_flex_flow(edit_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(edit_bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(edit_bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl = lv_label_create(edit_bar);
    lv_label_set_text(lbl, "Drag icon to move");
    lv_obj_set_flex_grow(lbl, 1);
    lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT), 0);

    if (pages_total > 1) {
        lv_obj_t *bp = lv_button_create(edit_bar);
        lv_obj_set_size(bp, 34, 30);
        lv_obj_set_style_radius(bp, 10, 0);
        lv_obj_set_style_shadow_width(bp, 0, 0);
        lv_obj_set_style_bg_color(bp, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_add_event_cb(bp, edit_prev_page, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lp = lv_label_create(bp);
        lv_label_set_text(lp, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_color(lp, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(lp);

        lv_obj_t *bn = lv_button_create(edit_bar);
        lv_obj_set_size(bn, 34, 30);
        lv_obj_set_style_radius(bn, 10, 0);
        lv_obj_set_style_shadow_width(bn, 0, 0);
        lv_obj_set_style_bg_color(bn, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_add_event_cb(bn, edit_next_page, LV_EVENT_CLICKED, NULL);
        lv_obj_t *ln = lv_label_create(bn);
        lv_label_set_text(ln, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_color(ln, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(ln);
    }

    lv_obj_t *done = lv_button_create(edit_bar);
    lv_obj_set_size(done, 72, 30);
    lv_obj_set_style_radius(done, 10, 0);
    lv_obj_set_style_shadow_width(done, 0, 0);
    lv_obj_set_style_bg_color(done, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_add_event_cb(done, edit_done_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ld = lv_label_create(done);
    lv_label_set_text(ld, "Done");
    lv_obj_set_style_text_font(ld, &ui_font_14, 0);
    lv_obj_set_style_text_color(ld, lv_color_white(), 0);
    lv_obj_center(ld);
}

static void edit_enter(void)
{
    if (edit_mode) {
        return;
    }
    edit_mode = true;
    render_page_widgets();
    edit_bar_rebuild();
}

static void edit_exit(void)
{
    drag_ghost_clear();
    if (!edit_mode) {
        return;
    }
    edit_mode = false;
    if (edit_bar) {
        lv_obj_delete(edit_bar);
        edit_bar = NULL;
    }
    render_page_widgets();
}

static void apply_drop(int x, int y)
{
    bool changed = false;
    if (y >= DOCK_Y - 14) {
        // Dropped onto the Dock bar
        int w = dock_count * DOCK_STEP + 8;
        int left = (UI_SCREEN_W - w) / 2;
        int dst = (x - (left + 18)) / DOCK_STEP;
        dst = LV_CLAMP(0, dst, LV_MAX(0, dock_count - 1));

        if (drag_src_dock) {
            if (dst != drag_src_slot && dst < dock_count) {
                int tmp = dock_apps[drag_src_slot];
                dock_apps[drag_src_slot] = dock_apps[dst];
                dock_apps[dst] = tmp;
                changed = true;
            }
        } else {
            // Dragged a Grid app onto Dock slot `dst`
            int existing = find_in_dock(drag_app_idx);
            if (existing >= 0) {
                if (existing != dst) {
                    int tmp = dock_apps[existing];
                    dock_apps[existing] = dock_apps[dst];
                    dock_apps[dst] = tmp;
                    changed = true;
                }
            } else if (dock_count < DOCK_MAX) {
                dock_apps[dock_count++] = drag_app_idx;
                changed = true;
            } else {
                const app_desc_t *victim = app_registry_get((size_t)dock_apps[dst]);
                if (victim && victim->dock_only) {
                    ui_toast_show("Settings stays pinned in Dock");
                } else {
                    dock_apps[dst] = drag_app_idx;
                    changed = true;
                }
            }
        }
    } else if (grid_count > 0) {
        // Dropped onto the Grid
        int col = LV_CLAMP(0, (x - (GRID_X - 18)) / CELL_W, COLS - 1);
        int row = LV_CLAMP(0, (y - (GRID_Y - 12)) / CELL_H, ROWS - 1);
        int dst = current_page * PER_PAGE + row * COLS + col;
        if (dst >= grid_count) {
            dst = grid_count - 1;
        }
        if (!drag_src_dock) {
            if (dst != drag_src_slot) {
                int tmp = grid_apps[drag_src_slot];
                grid_apps[drag_src_slot] = grid_apps[dst];
                grid_apps[dst] = tmp;
                changed = true;
            }
        } else {
            // Dragged a Dock app onto Grid slot `dst`: swap the Grid app into this Dock slot
            const app_desc_t *src_app = app_registry_get((size_t)dock_apps[drag_src_slot]);
            if (src_app && src_app->dock_only) {
                ui_toast_show("Settings stays pinned in Dock");
            } else {
                int target_app = grid_apps[dst];
                int existing = find_in_dock(target_app);
                if (existing >= 0) {
                    if (existing != drag_src_slot) {
                        ui_toast_show("Already in Dock");
                    }
                } else {
                    dock_apps[drag_src_slot] = target_app;
                    changed = true;
                }
            }
        }
    }

    if (changed) {
        ui_sound_beep(1);
        save_layout();
        invalidate_walls_and_rebake();
        edit_bar_rebuild();
    }
}

static void edit_icon_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);
    bool is_dock = (tag & 0x1000) != 0;
    int slot = (int)(tag & 0xFF);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        int app_idx = is_dock ? (slot < dock_count ? dock_apps[slot] : -1)
                              : (slot < grid_count ? grid_apps[slot] : -1);
        if (app_idx < 0) {
            return;
        }
        drag_ghost_clear();
        dragging = true;
        drag_src_dock = is_dock;
        drag_src_slot = slot;
        drag_app_idx = app_idx;

        const app_desc_t *app = app_registry_get((size_t)app_idx);
        drag_ghost = lv_obj_create(screen);
        lv_obj_remove_style_all(drag_ghost);
        lv_obj_set_size(drag_ghost, 84, 84);
        lv_obj_set_pos(drag_ghost, p.x - 42, p.y - 42);
        lv_obj_set_style_radius(drag_ghost, 24, 0);
        lv_obj_set_style_bg_color(drag_ghost, lv_color_hex(app->color), 0);
        lv_obj_set_style_bg_opa(drag_ghost, LV_OPA_90, 0);
        lv_obj_set_style_border_color(drag_ghost, lv_color_white(), 0);
        lv_obj_set_style_border_width(drag_ghost, 2, 0);
        lv_obj_remove_flag(drag_ghost, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(drag_ghost, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *lbl = lv_label_create(drag_ghost);
        lv_label_set_text(lbl, app->icon ? app->icon : LV_SYMBOL_FILE);
        lv_obj_set_style_text_font(lbl, &ui_font_24, 0);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_obj_center(lbl);
    } else if (code == LV_EVENT_PRESSING && dragging && drag_ghost) {
        lv_obj_set_pos(drag_ghost, p.x - 42, p.y - 42);
    } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && dragging) {
        drag_ghost_clear();
        apply_drop(p.x, p.y);
    }
}

/* ---------- Long-press popup menu ---------- */

static void menu_close(void)
{
    if (menu_backdrop) {
        lv_obj_delete(menu_backdrop);
        menu_backdrop = NULL;
    }
}

static void menu_cancel_clicked(lv_event_t *e)
{
    (void)e;
    menu_close();
}

static void menu_edit_clicked(lv_event_t *e)
{
    (void)e;
    menu_close();
    ui_sound_beep(1);
    edit_enter();
}

static void menu_dock_toggle_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    const app_desc_t *app = app_registry_get((size_t)index);
    menu_close();
    if (!app) {
        return;
    }
    int pos = find_in_dock(index);
    if (pos >= 0) {
        if (app->dock_only || dock_count <= 1) {
            ui_toast_show("Cannot remove from Dock");
            return;
        }
        memmove(&dock_apps[pos], &dock_apps[pos + 1], (size_t)(dock_count - 1 - pos) * sizeof(int));
        dock_count--;
        ui_toast_show("Unpinned from Dock");
    } else {
        if (dock_count < DOCK_MAX) {
            dock_apps[dock_count++] = index;
        } else {
            // Replace first non-dock_only slot
            int slot = 0;
            for (int i = 0; i < dock_count; i++) {
                if (!app_registry_get((size_t)dock_apps[i])->dock_only) {
                    slot = i;
                    break;
                }
            }
            dock_apps[slot] = index;
        }
        ui_toast_show("Pinned to Dock");
    }
    ui_sound_beep(1);
    save_layout();
    invalidate_walls_and_rebake();
}

static void menu_remove_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    const app_desc_t *app = app_registry_get((size_t)index);
    char msg[64] = { 0 };
    if (app) {
        snprintf(msg, sizeof(msg), "Hidden %s (restore in Store)", app->name);
    }
    menu_close();
    if (app && store_svc_set_app_hidden(app->name, true) == ESP_OK) {
        ui_sound_beep(1);
        ui_toast_show(msg);
    }
}

static void icon_long_pressed(lv_event_t *e)
{
    if (edit_mode) {
        return;
    }
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    const app_desc_t *app = app_registry_get((size_t)index);
    if (!app || !screen) {
        return;
    }
    lv_indev_wait_release(lv_indev_active());
    ui_sound_beep(1);
    menu_close();

    menu_backdrop = lv_obj_create(screen);
    lv_obj_remove_style_all(menu_backdrop);
    lv_obj_set_size(menu_backdrop, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(menu_backdrop, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(menu_backdrop, LV_OPA_50, 0);
    lv_obj_add_event_cb(menu_backdrop, menu_cancel_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *card = lv_obj_create(menu_backdrop);
    lv_obj_set_size(card, 356, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(ui_palette()->glass_border), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, app->name);
    lv_obj_set_style_text_font(title, &ui_font_20, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(UI_COLOR_TEXT), 0);

    bool can_hide = store_svc_app_can_hide(app->name);
    bool in_dock = find_in_dock(index) >= 0;

    lv_obj_t *hint = lv_label_create(card);
    lv_obj_set_width(hint, lv_pct(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(hint, &ui_font_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_label_set_text(hint, can_hide
        ? "Rearrange Home & Dock, or hide this app (restore in Store)."
        : "System app — always kept on Home.");

    // Row 1: Edit Layout (Drag & Drop) + Pin/Unpin Dock
    lv_obj_t *row1 = lv_obj_create(card);
    lv_obj_remove_style_all(row1);
    lv_obj_set_size(row1, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row1, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row1, 10, 0);

    lv_obj_t *btn_edit = lv_button_create(row1);
    lv_obj_set_height(btn_edit, 42);
    lv_obj_set_flex_grow(btn_edit, 1);
    lv_obj_set_style_radius(btn_edit, 14, 0);
    lv_obj_set_style_shadow_width(btn_edit, 0, 0);
    lv_obj_set_style_bg_color(btn_edit, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_add_event_cb(btn_edit, menu_edit_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_ed = lv_label_create(btn_edit);
    lv_label_set_text(l_ed, "Edit Layout");
    lv_obj_set_style_text_font(l_ed, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_ed, lv_color_white(), 0);
    lv_obj_center(l_ed);

    if (!app->dock_only) {
        lv_obj_t *btn_dk = lv_button_create(row1);
        lv_obj_set_height(btn_dk, 42);
        lv_obj_set_flex_grow(btn_dk, 1);
        lv_obj_set_style_radius(btn_dk, 14, 0);
        lv_obj_set_style_shadow_width(btn_dk, 0, 0);
        lv_obj_set_style_bg_color(btn_dk, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_add_event_cb(btn_dk, menu_dock_toggle_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);
        lv_obj_t *l_dk = lv_label_create(btn_dk);
        lv_label_set_text(l_dk, in_dock ? "Unpin Dock" : "Pin to Dock");
        lv_obj_set_style_text_font(l_dk, &ui_font_14, 0);
        lv_obj_set_style_text_color(l_dk, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(l_dk);
    }

    // Row 2: Remove (if allowed) + Cancel/OK
    lv_obj_t *row2 = lv_obj_create(card);
    lv_obj_remove_style_all(row2);
    lv_obj_set_size(row2, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row2, 10, 0);

    if (can_hide) {
        lv_obj_t *btn_rm = lv_button_create(row2);
        lv_obj_set_height(btn_rm, 42);
        lv_obj_set_flex_grow(btn_rm, 1);
        lv_obj_set_style_radius(btn_rm, 14, 0);
        lv_obj_set_style_shadow_width(btn_rm, 0, 0);
        lv_obj_set_style_bg_color(btn_rm, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_add_event_cb(btn_rm, menu_remove_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);
        lv_obj_t *l_rm = lv_label_create(btn_rm);
        lv_label_set_text(l_rm, LV_SYMBOL_EYE_CLOSE " Hide");
        lv_obj_set_style_text_font(l_rm, &ui_font_14, 0);
        lv_obj_set_style_text_color(l_rm, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(l_rm);
    }

    lv_obj_t *btn_ok = lv_button_create(row2);
    lv_obj_set_height(btn_ok, 42);
    lv_obj_set_flex_grow(btn_ok, 1);
    lv_obj_set_style_radius(btn_ok, 14, 0);
    lv_obj_set_style_shadow_width(btn_ok, 0, 0);
    lv_obj_set_style_bg_color(btn_ok, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_add_event_cb(btn_ok, menu_cancel_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_ok = lv_label_create(btn_ok);
    lv_label_set_text(l_ok, can_hide ? "Cancel" : "OK");
    lv_obj_set_style_text_font(l_ok, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_ok, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(l_ok);
}

static void icon_clicked(lv_event_t *e)
{
    if (edit_mode) {
        return;
    }
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_get_coords(lv_event_get_target_obj(e), &last_icon);
    if (open_cb) {
        open_cb(index);
    }
}

/* ---------- Ridge page baking & widget rendering ---------- */

static void draw_app_on_page(ridge_page_t *page, int index, int x, int y, bool docked)
{
    const app_desc_t *app = app_registry_get((size_t)index);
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

static void widget_icon_create(lv_obj_t *parent, int index, int slot, int x, int y, bool docked, bool has_wall)
{
    const app_desc_t *app = app_registry_get((size_t)index);
    const lv_image_dsc_t *img = app->get_icon_img ? app->get_icon_img() : app->icon_img;
    int size = docked ? DOCK_ICON : ICON_SIZE, radius = docked ? 20 : 28;

    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, size, size);
    lv_obj_set_ext_click_area(btn, docked ? 12 : 16);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_30, LV_STATE_PRESSED);
    if (edit_mode) {
        lv_obj_set_style_border_color(btn, lv_color_hex(UI_COLOR_ACCENT), 0);
        lv_obj_set_style_border_width(btn, 2, 0);
        lv_obj_set_style_border_opa(btn, LV_OPA_90, 0);
        uintptr_t tag = (docked ? 0x1000u : 0u) | (uintptr_t)(slot & 0xFF);
        lv_obj_add_event_cb(btn, edit_icon_event, LV_EVENT_PRESSED, (void *)tag);
        lv_obj_add_event_cb(btn, edit_icon_event, LV_EVENT_PRESSING, (void *)tag);
        lv_obj_add_event_cb(btn, edit_icon_event, LV_EVENT_RELEASED, (void *)tag);
        lv_obj_add_event_cb(btn, edit_icon_event, LV_EVENT_PRESS_LOST, (void *)tag);
    } else {
        lv_obj_add_event_cb(btn, icon_clicked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)index);
        lv_obj_add_event_cb(btn, icon_long_pressed, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)index);
    }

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
        widget_icon_create(grid_layer, grid_apps[start + cell], start + cell,
                           GRID_X + cell % COLS * CELL_W, GRID_Y + cell / COLS * CELL_H, false, has_wall);
    }
    if (dock_count > 0) {
        int w = dock_count * DOCK_STEP + 8, left = (UI_SCREEN_W - w) / 2;
        for (int i = 0; i < dock_count; i++) {
            widget_icon_create(grid_layer, dock_apps[i], i, left + 18 + i * DOCK_STEP,
                               DOCK_Y + (DOCK_H - DOCK_ICON) / 2, true, has_wall);
        }
    }
    dots_rebuild();
}

int launcher_page_count(void)
{
    return pages_total;
}

int launcher_current_page(void)
{
    return current_page;
}

bool launcher_can_swipe(void)
{
    return screen != NULL && menu_backdrop == NULL && !edit_mode;
}

bool launcher_is_editing(void)
{
    return edit_mode;
}

bool launcher_has_overlay(void)
{
    return menu_backdrop != NULL || edit_mode;
}

void launcher_close_menu(void)
{
    menu_close();
}

void launcher_edit_end(void)
{
    edit_exit();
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
    if (edit_mode) {
        edit_bar_rebuild();
    }
    motion_reveal_side(forward);
}

void launcher_apply_theme(void)
{
    if (!screen) {
        return;
    }
    menu_close();
    edit_exit();
    lv_obj_set_style_bg_color(screen, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(UI_COLOR_TEXT), 0);
    invalidate_walls_and_rebake();
}

void launcher_reload(void)
{
    if (!screen) {
        return;
    }
    int prev_grid[MAX_GRID_APPS];
    int prev_dock[DOCK_MAX];
    int prev_gc = grid_count;
    int prev_dc = dock_count;
    memcpy(prev_grid, grid_apps, sizeof(prev_grid));
    memcpy(prev_dock, dock_apps, sizeof(prev_dock));

    menu_close();
    edit_exit();
    collect_apps();
    if (current_page >= pages_total) {
        current_page = pages_total - 1;
    }
    if (grid_count == prev_gc && dock_count == prev_dc
            && memcmp(prev_grid, grid_apps, (size_t)grid_count * sizeof(int)) == 0
            && memcmp(prev_dock, dock_apps, (size_t)dock_count * sizeof(int)) == 0) {
        return;     // Home layout did not change; skip expensive Ridge rebake
    }
    invalidate_walls_and_rebake();
}

lv_obj_t *launcher_create(launcher_open_cb_t on_open)
{
    open_cb = on_open;
    collect_apps();
    current_page = 0;

    screen = ui_screen_create();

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
