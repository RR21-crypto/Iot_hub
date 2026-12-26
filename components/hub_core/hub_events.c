/*
 * Hub-wide esp_event helper.
 */
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "hub_events.h"

ESP_EVENT_DEFINE_BASE(HUB_EVENTS);

static const char *TAG = "hub_events";

esp_err_t hub_events_init(void)
{
    esp_err_t err = esp_event_loop_create_default();
    if (err == ESP_ERR_INVALID_STATE) {
        return ESP_OK;
    }
    return err;
}

esp_err_t hub_events_post(hub_event_id_t id, int32_t arg)
{
    const hub_event_data_t data = { .arg = arg };
    esp_err_t err = esp_event_post(HUB_EVENTS, (int32_t)id, &data, sizeof(data), pdMS_TO_TICKS(50));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "post event %d failed: %s", (int)id, esp_err_to_name(err));
    }
    return err;
}
