/*
 * Shared configuration constants for Anna Hub v2.
 */
#pragma once

#define APP_DISPLAY_NAME            "Anna Hub"
#define APP_TIMEZONE                "WIB-7"
// Tried in this order; some home networks cannot reach pool.ntp.org
#define APP_NTP_SERVERS             "time.cloudflare.com", "time.windows.com", "pool.ntp.org"

#define WEATHER_DEFAULT_CITY        "Jakarta"
#define WEATHER_DEFAULT_LATITUDE    -6.2088f
#define WEATHER_DEFAULT_LONGITUDE   106.8456f

// Task stacks (bytes). Any task that invokes LVGL image APIs needs >= 8 KB
// because lv_tjpgd:decoder_info allocates ~4.3 KB on the caller's stack.
#define APP_SM_TASK_STACK           12288
#define LVGL_TASK_STACK             12288

#define I2C_MAX_DEVICES             8
#define I2C_TEXT_LEN                (I2C_MAX_DEVICES * 32)
