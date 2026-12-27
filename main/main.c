/*
 * Anna Hub for the Waveshare ESP32-S3-Touch-LCD-4 (V3.0).
 *
 * Boot: storage -> events + network worker -> RTC/time -> display (locks ST7701 SPI cmds) ->
 *       MicroSD worker -> shell (navigation + home screen) -> dev console -> WiFi + OTA server ->
 *       Bluetooth if it was on.
 * Apps are not listed here: each components/app_<name> registers itself.
 * Rollback is NOT cancelled here: ota_health confirms the image only after 60 s of healthy UI
 * with WiFi driver + OTA server running (and IP, radio scan, no saved network, or WiFi off).
 */
#include <stdlib.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "bsp/esp-bsp.h"
#include "pcf85063.h"
#include "hub_config.h"
#include "hub_events.h"
#include "services/bt_svc.h"
#include "services/dev_console.h"
#include "services/mqtt_svc.h"
#include "services/net_worker.h"
#include "services/ota_health.h"
#include "services/ota_svc.h"
#include "services/phase1_bench.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "services/store_svc.h"
#include "services/time_svc.h"
#include "services/weather_svc.h"
#include "services/wifi_svc.h"
#include "ui/hub_shell.h"
#include "ui/notif_shade.h"
#include "ui/ui_common.h"

static const char *TAG = "main";

static void rollback_if_pending(void)
{
    if (ota_svc_is_pending_verify() && esp_ota_check_rollback_is_possible()) {
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

static void notify(const char *title, const char *text)
{
    bsp_display_lock(0);
    notif_shade_push(LV_SYMBOL_WARNING, title, text, true);     // stays in the history
    bsp_display_unlock();
}

void app_main(void)
{
#ifdef CONFIG_ANNA_TEST_BOOT_CRASH
    ESP_LOGE(TAG, "CONFIG_ANNA_TEST_BOOT_CRASH: forcing boot abort for rollback test");
    abort();
#endif
    // 1. NVS (64 KB) + coredump check + LittleFS (/assets and /user)
    if (storage_init() != ESP_OK) {
        ESP_LOGW(TAG, "storage not fully available");
    }
    store_svc_init();

    // 2. Service events + the one network task; before WiFi, so no event is missed
    ESP_ERROR_CHECK(hub_events_init());
    ESP_ERROR_CHECK(ota_health_init());
    if (net_worker_start() != ESP_OK) {
        ESP_LOGE(TAG, "network worker failed to start");
    }
    weather_svc_init();

    // 3. RTC + time service (optional: clock shows --:-- without it)
    pcf85063_handle_t rtc = NULL;
    if (pcf85063_new(bsp_i2c_get_handle(), PCF85063_I2C_ADDR, &rtc) != ESP_OK) {
        ESP_LOGW(TAG, "RTC not found, clock disabled");
    }
    time_svc_init(rtc);

    // 4. Display + touch (locks ST7701 3-wire SPI commands once display is on)
    bsp_display_cfg_t disp_cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
    };
    disp_cfg.lvgl_port_cfg.task_stack = LVGL_TASK_STACK;
    if (bsp_display_start_with_config(&disp_cfg) == NULL) {
        ESP_LOGE(TAG, "Display init failed - check board revision (this BSP is for V3.0)");
        rollback_if_pending();
        return;
    }
    bsp_display_backlight_on();

    // 5. MicroSD worker (only after ST7701 init finished and LCD SPI commands are locked)
    if (sd_svc_start() != ESP_OK) {
        ESP_LOGW(TAG, "MicroSD service failed to start");
    }

    // 6. Navigation, status bar, quick panel, home screen
    if (hub_shell_start() != ESP_OK) {
        ESP_LOGE(TAG, "shell failed to start");
        rollback_if_pending();
        return;
    }
    if (storage_nvs_was_erased()) {
        notify("Storage", "Settings & WiFi were reset (NVS rebuilt)");
    } else if (storage_user_corrupt()) {
        notify("Storage", "User storage unreadable (not formatted to protect notes)");
    }

    // 7. Dev console over USB-Serial-JTAG + Phase 1 test/benchmark commands
    if (dev_console_start() == ESP_OK) {
        ota_svc_register_console();
        sd_svc_register_console();
        bt_svc_register_console();
        mqtt_svc_register_console();
        store_svc_register_console();
        phase1_bench_register_console();
    } else {
        ESP_LOGW(TAG, "dev console not started");
    }

    // 8. WiFi + MQTT + OTA HTTP server (server starts as soon as WiFi driver is up, without waiting for IP)
    if (wifi_svc_init() == ESP_OK) {
        mqtt_svc_init();
        if (ota_svc_start() != ESP_OK) {
            ESP_LOGE(TAG, "OTA HTTP server failed to start");
        }
    } else {
        ESP_LOGE(TAG, "WiFi init failed (pending firmware will roll back)");
    }

    // 9. Bluetooth last: it only starts when enough internal RAM is left
    if (bt_svc_restore() != ESP_OK) {
        notify("Bluetooth", "Bluetooth could not be turned on again");
    }
}
