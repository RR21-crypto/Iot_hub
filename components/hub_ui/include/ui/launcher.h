/*
 * Home screen: a grid of app icons built from the app registry.
 * Call every function with the display lock held.
 */
#pragma once

#include "lvgl.h"

typedef void (*launcher_open_cb_t)(int app_index);

/**
 * @brief Build the home screen (not shown yet)
 *
 * @param on_open called from the LVGL task when an icon is tapped
 */
lv_obj_t *launcher_create(launcher_open_cb_t on_open);

lv_obj_t *launcher_screen(void);

/**
 * @brief Where the last tapped icon is, for the open and close animation
 */
void launcher_last_icon(lv_area_t *area);

int launcher_page_count(void);

int launcher_current_page(void);

bool launcher_can_swipe(void);

bool launcher_is_editing(void);

bool launcher_has_overlay(void);

void launcher_close_menu(void);

void launcher_edit_end(void);

void launcher_set_page(int page);

void launcher_apply_theme(void);

void launcher_reload(void);
