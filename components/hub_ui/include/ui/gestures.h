/*
 * Phone-style navigation, working on every screen:
 *   swipe down from the top edge       open the Control Center
 *   swipe up from the bottom edge      go home (or close the Control Center)
 *   the same, but hold the finger       recent apps
 *   swipe in from the left/right edge  one step back
 * Touches that start elsewhere, and taps at the edges, go to the app as usual.
 */
#pragma once

#include "lvgl.h"

/**
 * @brief Start watching the touch screen. Call with the display lock held, after the status bar.
 */
void gestures_create(void);

/**
 * @brief Also watch an input device that was added later
 */
void gestures_watch(lv_indev_t *indev);
