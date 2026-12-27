/*
 * Control Center: full-screen page with WiFi, Bluetooth, MicroSD, screen, sound and system tiles.
 * Swipe down from the top edge to open (gestures.h), swipe up anywhere on it to close.
 * Call every function with the display lock held.
 */
#pragma once

#include <stdbool.h>

void quick_panel_create(void);

void quick_panel_open(void);

void quick_panel_close(void);

void quick_panel_back(void);

bool quick_panel_is_open(void);

/**
 * @brief Update tiles and texts now (while open they also refresh every second)
 */
void quick_panel_refresh(void);

/**
 * @brief A WiFi scan is over: list the networks if the WiFi card is open
 */
void quick_panel_wifi_scanned(void);

/**
 * @brief MicroSD state changed: clear pending mount state and refresh tiles/sheet
 */
void quick_panel_sd_changed(void);

void quick_panel_apply_theme(void);
