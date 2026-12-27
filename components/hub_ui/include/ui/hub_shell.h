/*
 * The shell around the apps: home screen, status bar, quick panel, and what they do when a
 * service reports something. Connects hub_core's navigation to the UI and the services.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/**
 * @brief Start the navigation state machine and build the shell screens
 *
 * Call without the display lock, after the display has started.
 */
esp_err_t hub_shell_start(void);

/**
 * @brief Close Recents, Control Center, and Notification Shade. Call with display lock held.
 */
void hub_shell_close_overlays(void);
