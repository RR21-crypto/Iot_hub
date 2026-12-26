/*
 * Buzzer sounds with a saved mute switch.
 * Call every function with the display lock held (the beeps are timed with an LVGL timer).
 */
#pragma once

#include <stdbool.h>

/**
 * @brief Load the saved switch (NVS must be initialized)
 */
void ui_sound_init(void);

bool ui_sound_is_enabled(void);

void ui_sound_set_enabled(bool enabled);

/**
 * @brief Beep a number of times without blocking. Does nothing when muted.
 */
void ui_sound_beep(int times);
