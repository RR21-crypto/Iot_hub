/*
 * Smooth movement on a screen that needs 70-120 ms to be drawn completely.
 *
 * Reveal: the new content replaces the old one through a growing (or shrinking) window. Each
 * frame draws only the ring that was uncovered.
 * Fast scroll: the picture on the screen is shifted in the frame buffer, only new rows are drawn.
 *
 * Call every function with the display lock held.
 */
#pragma once

#include "lvgl.h"

/**
 * @brief Stop drawing. Switch screens or rebuild content now, then call one of the ends.
 */
void motion_reveal_begin(void);

/**
 * @brief Show the new content through a window that grows from `from` to the full screen
 */
void motion_reveal_grow(const lv_area_t *from);

/**
 * @brief The old content shrinks into `to`; the new content appears around it
 */
void motion_reveal_shrink(const lv_area_t *to);

/**
 * @brief The new content comes in from the right (deeper) or from the left (back)
 */
void motion_reveal_side(bool from_right);

/**
 * @brief Scrollable sheet for lists and grids, filling the free space of a column
 *
 * It must keep its plain background, and nothing on the same screen may lie on top of it.
 */
lv_obj_t *motion_scroller_create(lv_obj_t *parent);

/**
 * @brief Opaque sheet background color matching the active Day/Night look
 */
uint32_t motion_scroller_bg_color(void);

/**
 * @brief Register a top-layer scrollable list (e.g. Notification Shade) for framebuffer fast scroll
 */
void motion_overlay_scroller_register(lv_obj_t *s);

/**
 * @brief Sync the overlay scroller's cached scroll offset (call when opening the overlay)
 */
void motion_overlay_scroller_reset(void);

/**
 * @brief Time spent on shifting since the last call, in us (for measuring)
 */
uint32_t motion_shift_time(void);
