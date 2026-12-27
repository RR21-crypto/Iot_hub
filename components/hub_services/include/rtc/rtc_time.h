/*
 * Keeping the RTC time sensible.
 */
#pragma once

#include <time.h>
#include "esp_err.h"
#include "pcf85063.h"

/**
 * @brief If the RTC lost its time (power cut, the board has no RTC battery), go on from the later
 *        of `last_known` and the firmware build time. WiFi corrects it.
 */
esp_err_t rtc_time_fix_if_invalid(pcf85063_handle_t rtc, time_t last_known);
