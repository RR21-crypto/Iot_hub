/*
 * Recent apps: up to four cards with the last picture of each app, to jump between them.
 *
 * Only one app exists at a time and leaving it frees its memory, so this is a shortcut and not a
 * list of running programs. Removing a card frees its picture (59 KB of PSRAM).
 *
 * Call every function with the display lock held.
 */
#pragma once

#include <stdbool.h>

/**
 * @brief Remember the open app with what is on the screen now. Call before it is left.
 */
void recents_capture(void);

/**
 * @brief Show the cards over the current screen
 */
void recents_open(void);

void recents_close(void);

bool recents_is_open(void);

/**
 * @brief Hide screen content in Recent Apps while sensitive input (e.g. a password) is visible
 */
void recents_set_private(bool on);

void recents_apply_theme(void);
