/*
 * Deferred OTA rollback confirmation monitor (60 s healthy-UI + radio/server gate).
 * Lives in hub_services so hub_core/app_sm has zero dependency on WiFi or OTA.
 */
#pragma once

#include "esp_err.h"

esp_err_t ota_health_init(void);

/**
 * @brief Called once per second from the UI tick. Unlocks/relocks display around WiFi scans.
 */
void ota_health_tick(void (*unlock_ui)(void), void (*lock_ui)(void));

/**
 * @brief Returns true once after a boot caused by an automatic OTA rollback.
 */
bool ota_health_take_rollback_notice(void);
