/*
 * The pill in the middle of the status bar. It shows the clock and grows for messages
 * and for things that are going on, such as an update.
 * Call every function with the display lock held.
 */
#pragma once

#include <time.h>

void island_create(void);

/**
 * @brief Show the time (NULL shows "--:--")
 */
void island_set_time(const struct tm *now);

/**
 * @brief Show a message for a few seconds. A tap closes it earlier.
 *
 * @param icon an LV_SYMBOL_... string
 */
void island_message(const char *icon, const char *text);

/**
 * @brief Show text until island_hold(NULL, NULL) or a tap. Messages may cover it for a moment.
 */
void island_hold(const char *icon, const char *text);

void island_apply_theme(void);

bool island_is_open(void);
