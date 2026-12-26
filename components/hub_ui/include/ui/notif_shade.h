/*
 * Notification Shade: pull-down notification history drawer on lv_layer_top().
 * Swipe down from the top-left of the screen to open (top-right opens Control Center),
 * swipe up from the bottom or edge-back to close.
 *
 * History ring buffer lives in PSRAM (allocated on first push) to preserve internal RAM.
 * Call every function with the display lock held.
 */
#pragma once

#include <stdbool.h>

void notif_shade_create(void);

/**
 * @brief Record a notification in history, update unread badge, and optionally pop the island.
 */
void notif_shade_push(const char *icon, const char *title, const char *text, bool show_island);

void notif_shade_open(void);

void notif_shade_close(void);

bool notif_shade_is_open(void);

void notif_shade_clear(void);

int notif_shade_count(void);

int notif_shade_unread_count(void);

void notif_shade_apply_theme(void);
