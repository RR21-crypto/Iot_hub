/*
 * Time service: the one place the app asks "what time is it?".
 * The PCF85063 RTC keeps UTC across resets; the system clock is seeded from the RTC once at boot
 * and local time is formatted with the user's time zone (automatic from Weather city, or manual
 * GMT-12..+14). When WiFi is up, NTP updates both the system clock and the UTC RTC.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include "esp_err.h"
#include "pcf85063.h"

/**
 * @brief Start the service
 *
 * @param rtc RTC handle, or NULL if there is no RTC
 */
esp_err_t time_svc_init(pcf85063_handle_t rtc);

/**
 * @brief Current local date and time
 *
 * @return false if no valid time is available yet
 */
bool time_svc_now(struct tm *now);

/**
 * @brief Save the time once an hour, for the start after a power cut (the RTC has no battery)
 */
void time_svc_remember(const struct tm *now);

/**
 * @brief Ask the internet for the time (call when WiFi is up); posts HUB_EVT_TIME_SYNCED when done
 */
void time_svc_sync_start(void);

/**
 * @brief Set time zone mode (automatic from Weather city, or manual offset in minutes, -720..+840).
 *        Persists to NVS, updates TZ immediately, and posts HUB_EVT_TIME_SYNCED.
 */
void time_svc_set_zone(bool automatic, int minutes);

/**
 * @brief Read current time zone mode and offset in minutes.
 */
void time_svc_get_zone(bool *automatic, int *minutes);

/**
 * @brief Apply an automatic offset (from Weather utc_offset_seconds) only when in automatic mode
 *        and the offset actually changed. Call from app_sm / internal-RAM stack task, never net_worker.
 */
void time_svc_apply_auto_zone(int minutes);

/**
 * @brief Format offset minutes as "GMT+7", "GMT-5", "GMT+5:30", or "GMT+0".
 */
void time_svc_format_offset(int minutes, char *buf, size_t len);
