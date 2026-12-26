/*
 * Control Center: full-screen page with WiFi, Bluetooth, MicroSD, screen, sound and system tiles.
 * Tap the status bar or swipe down on it to open; tap it again or swipe up to close.
 * Call every function with the display lock held.
 */
#pragma once

void quick_panel_create(void);

void quick_panel_open(void);

void quick_panel_close(void);

void quick_panel_toggle(void);

/**
 * @brief Update tiles and texts now (while open they also refresh every second)
 */
void quick_panel_refresh(void);
