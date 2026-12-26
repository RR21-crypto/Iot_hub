/*
 * Hub-wide service events distributed over ESP-IDF's default esp_event loop.
 * Services post events here without depending on UI or the navigation state machine.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_event.h"

ESP_EVENT_DECLARE_BASE(HUB_EVENTS);

typedef enum {
    HUB_EVT_WIFI_UP = 1,            // arg = 0
    HUB_EVT_WIFI_DOWN,              // arg = 0
    HUB_EVT_WIFI_SCAN_DONE,         // arg = 1 ok, 0 failed
    HUB_EVT_TIME_SYNCED,            // arg = 0
    HUB_EVT_OTA_PROGRESS,           // arg = 0..100 percent, -1 failed
    HUB_EVT_WEATHER_UPDATED,        // arg = 0 ok, -1 failed
    HUB_EVT_WEATHER_SEARCH_DONE,    // arg = result count, -1 failed
    HUB_EVT_BT_CHANGED,             // arg = 1 connected, 0 disconnected
    HUB_EVT_BT_MESSAGE,             // arg = 0 (read via bt_svc_get_message)
    HUB_EVT_SD_CHANGED,             // arg = sd_state_t
    HUB_EVT_MQTT_CHANGED,           // arg = 1 connected, 0 disconnected
    HUB_EVT_MQTT_MESSAGE,           // arg = 0 (read via mqtt_svc state / pc stats)
    HUB_EVT_STORE_CHANGED,          // arg = 0 (pack or app visibility changed)
    HUB_EVT_NOTIFY,                 // arg = 0 (read via ota_svc_take_notify)
    HUB_EVT_THEME_CHANGED,          // arg = 1 night, 0 day
} hub_event_id_t;

typedef struct {
    int32_t arg;
} hub_event_data_t;

/**
 * @brief Ensure the default esp_event loop exists. Safe to call multiple times.
 */
esp_err_t hub_events_init(void);

/**
 * @brief Post a service event onto HUB_EVENTS.
 */
esp_err_t hub_events_post(hub_event_id_t id, int32_t arg);
