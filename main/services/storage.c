/*
 * Internal flash storage: NVS + LittleFS (/assets and /user) + coredump status.
 */
#include <stdio.h>
#include "esp_check.h"
#include "esp_core_dump.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "storage.h"

static const char *TAG = "storage";

static bool coredump_present;

static const struct {
    const char *label;
    const char *path;
    bool format_if_failed;
} areas[] = {
    [STORAGE_ASSETS] = { "assets", STORAGE_ASSETS_PATH, true },
    [STORAGE_USER]   = { "user",   STORAGE_USER_PATH,   true },
};

static esp_err_t mount_area(storage_area_t area)
{
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = areas[area].path,
        .partition_label = areas[area].label,
        .format_if_mount_failed = areas[area].format_if_failed,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS mount %s (%s) failed: %s",
                 areas[area].path, areas[area].label, esp_err_to_name(err));
        return err;
    }

    size_t total = 0, used = 0;
    if (storage_get_usage(area, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "%s (LittleFS): %u KB used of %u KB",
                 areas[area].path, (unsigned)(used / 1024), (unsigned)(total / 1024));
    }
    return ESP_OK;
}

static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition reset required (%s), erasing NVS", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "NVS erase failed");
        err = nvs_flash_init();
    }
    if (err == ESP_OK) {
        nvs_stats_t stats;
        if (nvs_get_stats(NULL, &stats) == ESP_OK) {
            ESP_LOGI(TAG, "NVS: %u/%u entries used (%u namespaces)",
                     (unsigned)stats.used_entries, (unsigned)stats.total_entries,
                     (unsigned)stats.namespace_count);
        }
    }
    return err;
}

static void check_coredump(void)
{
    esp_err_t err = esp_core_dump_image_check();
    coredump_present = (err == ESP_OK);
    if (coredump_present) {
        size_t addr = 0, size = 0;
        esp_core_dump_image_get(&addr, &size);
        ESP_LOGW(TAG, "Previous crash core dump found in flash (%u bytes at 0x%x)",
                 (unsigned)size, (unsigned)addr);
    } else {
        ESP_LOGI(TAG, "No crash core dump in flash");
    }
}

esp_err_t storage_init(void)
{
    ESP_RETURN_ON_ERROR(nvs_init(), TAG, "NVS init failed");
    check_coredump();
    esp_err_t assets = mount_area(STORAGE_ASSETS);
    esp_err_t user = mount_area(STORAGE_USER);
    return assets != ESP_OK ? assets : user;
}

esp_err_t storage_get_usage(storage_area_t area, size_t *total, size_t *used)
{
    return esp_littlefs_info(areas[area].label, total, used);
}

bool storage_has_coredump(void)
{
    return coredump_present;
}
