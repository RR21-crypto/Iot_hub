/*
 * Internal flash storage: NVS + LittleFS (/assets and /user) + coredump status.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_check.h"
#include "esp_core_dump.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "services/storage.h"

static const char *TAG = "storage";

static bool coredump_present;
static bool nvs_erased;
static bool user_corrupt;

static const struct {
    const char *label;
    const char *path;
    bool protect_data;      // if true, only auto-format when flash is blank (all 0xFF)
} areas[] = {
    [STORAGE_ASSETS] = { "assets", STORAGE_ASSETS_PATH, false },
    [STORAGE_USER]   = { "user",   STORAGE_USER_PATH,   true  },
};

static bool partition_is_blank(const char *label)
{
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (!part) {
        return false;
    }
    uint8_t *buf = malloc(4096);
    if (!buf) {
        return false;
    }
    bool blank = false;
    if (esp_partition_read(part, 0, buf, 4096) == ESP_OK) {
        blank = true;
        for (size_t i = 0; i < 4096; i++) {
            if (buf[i] != 0xFF) {
                blank = false;
                break;
            }
        }
    }
    free(buf);
    return blank;
}

static esp_err_t mount_area(storage_area_t area)
{
    bool allow_format = !areas[area].protect_data || partition_is_blank(areas[area].label);
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = areas[area].path,
        .partition_label = areas[area].label,
        .format_if_mount_failed = allow_format,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS mount %s (%s) failed: %s (format_allowed=%d)",
                 areas[area].path, areas[area].label, esp_err_to_name(err), allow_format ? 1 : 0);
        if (area == STORAGE_USER && !allow_format) {
            user_corrupt = true;
        }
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
        ESP_LOGW(TAG, "NVS reset required (%s), erasing NVS (settings/WiFi cleared)", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "NVS erase failed");
        nvs_erased = true;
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

bool storage_nvs_was_erased(void)
{
    return nvs_erased;
}

bool storage_user_corrupt(void)
{
    return user_corrupt;
}

static bool is_littlefs_path(const char *path)
{
    size_t n = strlen(STORAGE_USER_PATH);
    if (strncmp(path, STORAGE_USER_PATH, n) == 0 && path[n] == '/') {
        return true;
    }
    n = strlen(STORAGE_ASSETS_PATH);
    return strncmp(path, STORAGE_ASSETS_PATH, n) == 0 && path[n] == '/';
}

void storage_recover_bak(const char *path)
{
    if (!path || !path[0]) {
        return;
    }
    struct stat st;
    if (stat(path, &st) == 0) {
        return;
    }
    char bak[160];
    if (snprintf(bak, sizeof(bak), "%s.bak", path) >= (int)sizeof(bak)) {
        return;
    }
    if (stat(bak, &st) == 0) {
        if (rename(bak, path) == 0) {
            ESP_LOGW(TAG, "recovered %s from %s", path, bak);
        }
    }
}

esp_err_t storage_write_atomic(const char *path, const void *data, size_t len)
{
    if (!path || !path[0] || (!data && len > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    char tmp[160];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        return ESP_ERR_INVALID_SIZE;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        ESP_LOGE(TAG, "cannot open %s for write", tmp);
        return ESP_FAIL;
    }
    bool ok = (len == 0 || fwrite(data, 1, len, f) == len)
           && fflush(f) == 0
           && ferror(f) == 0;
    if (ok) {
        fsync(fileno(f));
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        unlink(tmp);
        return ESP_FAIL;
    }

    if (is_littlefs_path(path)) {
        // LittleFS rename replaces an existing target atomically without unlinking first
        if (rename(tmp, path) != 0) {
            unlink(tmp);
            return ESP_FAIL;
        }
        return ESP_OK;
    }

    // FAT does not allow rename over an existing file: move old -> .bak, swap new in, then drop .bak
    char bak[160];
    if (snprintf(bak, sizeof(bak), "%s.bak", path) >= (int)sizeof(bak)) {
        unlink(tmp);
        return ESP_ERR_INVALID_SIZE;
    }
    struct stat st;
    bool had_old = (stat(path, &st) == 0);
    if (had_old) {
        unlink(bak);
        if (rename(path, bak) != 0) {
            unlink(tmp);
            return ESP_FAIL;
        }
    }
    if (rename(tmp, path) != 0) {
        if (had_old) {
            rename(bak, path);
        }
        unlink(tmp);
        return ESP_FAIL;
    }
    if (had_old) {
        unlink(bak);
    }
    return ESP_OK;
}
