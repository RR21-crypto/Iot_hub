/*
 * Status bar on the top layer (visible above every screen): date, the island
 * with the clock (island.h), WiFi and Bluetooth icons.
 * Call every function with the display lock held.
 */
#pragma once

#include <stdbool.h>
#include <time.h>

void statusbar_create(void);

/**
 * @brief Show the time (NULL shows "--:--")
 */
void statusbar_set_time(const struct tm *now);

void statusbar_set_wifi(bool connected);

void statusbar_set_bt(bool enabled, bool connected);

void statusbar_set_notif_count(int unread);

void statusbar_apply_theme(void);
