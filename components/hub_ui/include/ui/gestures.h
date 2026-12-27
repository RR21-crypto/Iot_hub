/*
 * Phone-style navigation, working on every screen:
 *   swipe down from top-left           open the Notification Shade
 *   swipe down from top-right          open the Control Center
 *   swipe up from the bottom edge      go home (or close Control Center / Notification Shade)
 *   the same, but hold the finger      recent apps
 *   swipe in from the left/right edge  one step back
 * Touches that start elsewhere, and taps at the edges, go to the app as usual.
 */
#pragma once

#include <stdbool.h>
#include "lvgl.h"

/**
 * @brief Start watching the touch screen. Call with the display lock held, after the status bar.
 */
void gestures_create(void);

/**
 * @brief Also watch an input device that was added later
 */
void gestures_watch(lv_indev_t *indev);

/**
 * @brief Restrict bottom/side edge gestures during fullscreen games so gameplay touches do not
 *        accidentally exit the game. Top edge (Notifications / Control Center) stays active.
 */
void gestures_set_game_mode(bool on);

/**
 * @brief Narrow the bottom Home gesture zone while an on-screen keyboard is open
 */
void gestures_set_keyboard_open(bool on);

/**
 * @brief True if `p` lies in an active edge gesture zone (sides or bottom)
 */
bool gestures_in_edge(const lv_point_t *p);

/**
 * @brief Monotonic counter incremented each time a gesture claims the current touch
 */
uint32_t gestures_seq(void);
