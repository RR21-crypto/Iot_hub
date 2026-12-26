/*
 * Ridge look: mountain wallpaper with glass plates, drawn once into a full-screen RGB565 image.
 *
 * Drawing a page takes a moment, showing it costs the same as any picture. So draw everything
 * that never changes (plates, icons) into the page and put only live parts on top as LVGL objects.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

typedef enum {
    RIDGE_PLATE,        // cards and tiles
    RIDGE_PILL,         // small round controls
    RIDGE_DOCK,
    RIDGE_APP,          // app icon: pass its color as tint
} ridge_glass_t;

typedef struct ridge_page ridge_page_t;

/**
 * @brief Switch the wallpaper and glass parameters between dawn (false) and night (true)
 */
void ridge_set_night(bool night);

bool ridge_is_night(void);

/**
 * @brief Start a page on the wallpaper
 *
 * @param soft true: blurred wallpaper, for screens with text and controls
 * @return NULL when out of memory
 */
ridge_page_t *ridge_page_begin(bool soft);

/**
 * @brief Draw a glass shape with its shadow. Draw large shapes before the ones on top of them.
 */
void ridge_page_glass(ridge_page_t *page, int x, int y, int w, int h, int radius, ridge_glass_t type, uint32_t tint);

/**
 * @brief Draw a square ARGB8888 picture, scaled down to `size` pixels
 */
void ridge_page_image(ridge_page_t *page, int x, int y, int size, const lv_image_dsc_t *img);

/**
 * @brief Turn the page into an image and free the page. The image stays in PSRAM until ridge_image_free().
 */
lv_image_dsc_t *ridge_page_finish(ridge_page_t *page);

void ridge_image_free(lv_image_dsc_t *img);

/**
 * @brief Draw a picture in a background task, so nobody has to wait for it
 *
 * @param draw runs in that task without the display lock; must not touch LVGL objects
 * @param done receives the picture (NULL when it failed) with the display lock held
 */
void ridge_draw_async(lv_image_dsc_t *(*draw)(void), void (*done)(lv_image_dsc_t *img));
