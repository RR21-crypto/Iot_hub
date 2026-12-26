/*
 * Anna Hub for the Waveshare ESP32-S3-Touch-LCD-4 (V3.0).
 *
 * Boot: storage -> RTC/time -> display (locks ST7701 SPI cmds) -> state machine -> UI ->
 *       INIT_DONE -> dev console -> WiFi + OTA server -> MicroSD worker.
 * Rollback is NOT cancelled here: app_sm confirms valid only after 60 s of healthy UI
 * with WiFi driver + OTA server running (and IP, radio scan, no saved network, or WiFi off).
 */
#include <stdlib.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "bsp/esp-bsp.h"
#include "pcf85063.h"
#include "main.h"
#include "core/app_sm.h"
#include "services/dev_console.h"
#include "services/ota_svc.h"
#include "services/phase1_bench.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "services/time_svc.h"
#include "services/weather_svc.h"
#include "services/wifi_svc.h"
#include "ui/launcher.h"
#include "ui/quick_panel.h"
#include "ui/statusbar.h"
#include "ui/ui_common.h"

static const char *TAG = "main";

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
    weather_svc_init();

    // 2. RTC + time service (optional: clock shows --:-- without it)
    pcf85063_handle_t rtc = NULL;
    if (pcf85063_new(bsp_i2c_get_handle(), PCF85063_I2C_ADDR, &rtc) != ESP_OK) {
        ESP_LOGW(TAG, "RTC not found, clock disabled");
    }
    time_svc_init(rtc);

    // 3. Display + touch (locks ST7701 3-wire SPI commands once display is on)
    bsp_display_cfg_t disp_cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
    };
    disp_cfg.lvgl_port_cfg.task_stack = LVGL_TASK_STACK;
    if (bsp_display_start_with_config(&disp_cfg) == NULL) {
        ESP_LOGE(TAG, "Display init failed - check board revision (this BSP is for V3.0)");
        if (ota_svc_is_pending_verify() && esp_ota_check_rollback_is_possible()) {
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        return;
    }
    bsp_display_backlight_on();

    // 4. State machine first, so it is ready to receive the result of UI init
    ESP_ERROR_CHECK(app_sm_start());

    // 6. UI: theme, status bar, quick panel, home screen
    bsp_display_lock(0);
    ui_common_init();
    statusbar_create();
    quick_panel_create();
    bool ui_ok = launcher_create(app_sm_request_open) != NULL;
    bsp_display_unlock();

    app_sm_post(ui_ok ? APP_EVT_INIT_DONE : APP_EVT_INIT_FAILED, 0);
    if (!ui_ok) {
        if (ota_svc_is_pending_verify() && esp_ota_check_rollback_is_possible()) {
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        return;
    }
    if (storage_nvs_was_erased()) {
        bsp_display_lock(0);
        ui_toast_show("Settings & WiFi were reset (NVS rebuilt)");
        bsp_display_unlock();
    } else if (storage_user_corrupt()) {
        bsp_display_lock(0);
        ui_toast_show("User storage unreadable (not formatted to protect notes)");
        bsp_display_unlock();
    }

    // 7. Dev console over USB-Serial-JTAG + Phase 1 test/benchmark commands
    if (dev_console_start() == ESP_OK) {
        ota_svc_register_console();
        sd_svc_register_console();
        phase1_bench_register_console();
    } else {
        ESP_LOGW(TAG, "dev console not started");
    }

    // 7. WiFi + OTA HTTP server (server starts as soon as WiFi driver is up, without waiting for IP)
    if (wifi_svc_init() == ESP_OK) {
        if (ota_svc_start() != ESP_OK) {
            ESP_LOGE(TAG, "OTA HTTP server failed to start");
        }
    } else {
        ESP_LOGE(TAG, "WiFi init failed (pending firmware will roll back)");
    }

    // 8. MicroSD worker (started after ST7701 lock AND after wifi_svc_init to avoid Core 0 esp_intr_alloc race)
    if (sd_svc_start() != ESP_OK) {
        ESP_LOGW(TAG, "MicroSD service failed to start");
    }
}
