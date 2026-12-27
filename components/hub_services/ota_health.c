/*
 * Safe rollback health check for pending OTA images (Phase 1 B3 + B4 + F1 + F2).
 */
#include <stdbool.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "nvs.h"
#include "hub_events.h"
#include "services/ota_svc.h"
#include "services/wifi_svc.h"
#include "services/ota_health.h"

static const char *TAG = "ota_health";

#define NVS_NS_OTA      "ota"
#define NVS_KEY_RB      "rolled_back"

static int healthy_ticks;
static volatile bool got_wifi_ip;
static int next_scan_try_tick = 15;
static bool mark_valid_failed;

static void record_rollback(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS_OTA, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_u8(nvs, NVS_KEY_RB, 1);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

bool ota_health_take_rollback_notice(void)
{
    nvs_handle_t nvs;
    uint8_t flag = 0;
    if (nvs_open(NVS_NS_OTA, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, NVS_KEY_RB, &flag);
        if (flag) {
            nvs_erase_key(nvs, NVS_KEY_RB);
            nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    return flag != 0;
}

static void on_wifi_up(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    got_wifi_ip = true;
}

esp_err_t ota_health_init(void)
{
    esp_err_t err = hub_events_init();
    if (err != ESP_OK) {
        return err;
    }
    return esp_event_handler_register(HUB_EVENTS, HUB_EVT_WIFI_UP, on_wifi_up, NULL);
}

void ota_health_tick(void (*unlock_ui)(void), void (*lock_ui)(void))
{
    if (!ota_svc_is_pending_verify()) {
        return;
    }
    healthy_ticks++;
    bool driver_ok = wifi_svc_is_driver_started();
    bool ota_ok = ota_svc_is_running();
    bool cfg_ok = false;
    bool saved = wifi_svc_has_saved_network(&cfg_ok);

    if ((!driver_ok || !cfg_ok || !ota_ok) && healthy_ticks >= 30) {
        ESP_LOGE(TAG, "OTA health check failed (driver=%d cfg=%d ota=%d), rolling back",
                 driver_ok, cfg_ok, ota_ok);
        if (esp_ota_check_rollback_is_possible()) {
            record_rollback();
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        return;
    }

    if (driver_ok && cfg_ok && ota_ok && saved && !got_wifi_ip
            && !wifi_svc_scan_completed() && wifi_svc_is_enabled()
            && healthy_ticks >= next_scan_try_tick) {
        if (unlock_ui) {
            unlock_ui();
        }
        esp_err_t serr = wifi_svc_scan_start();
        if (lock_ui) {
            lock_ui();
        }
        if (serr == ESP_OK) {
            ESP_LOGI(TAG, "OTA health check: WiFi radio scan started (t=%ds)", healthy_ticks);
            next_scan_try_tick = healthy_ticks + 10;
        } else {
            ESP_LOGW(TAG, "OTA health check: scan attempt failed (%s), retrying", esp_err_to_name(serr));
            next_scan_try_tick = healthy_ticks + 3;
        }
    }

    if (driver_ok && cfg_ok && ota_ok && healthy_ticks >= 60) {
        bool radio_off_by_user = !wifi_svc_is_enabled();
        if (!saved || got_wifi_ip || wifi_svc_scan_completed() || radio_off_by_user) {
            if (!mark_valid_failed) {
                ota_svc_mark_valid();
                if (ota_svc_is_pending_verify()) {
                    mark_valid_failed = true;   // F35: avoid spamming error every second
                }
            }
        } else if (healthy_ticks >= 90) {
            ESP_LOGE(TAG, "OTA health check timed out without IP or completed scan, rolling back");
            if (esp_ota_check_rollback_is_possible()) {
                record_rollback();
                esp_ota_mark_app_invalid_rollback_and_reboot();
            }
        }
    }
}
