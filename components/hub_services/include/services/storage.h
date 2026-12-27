/*
 * Internal flash storage: NVS (64 KB) + LittleFS partitions (/assets and /user),
 * plus coredump status and user-data protection.
 * LVGL opens files with the "S:" drive letter, e.g. "S:/assets/anna.jpg".
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#define STORAGE_ASSETS_PATH     "/assets"
#define STORAGE_GALLERY_PATH    STORAGE_ASSETS_PATH
#define STORAGE_USER_PATH       "/user"
#define STORAGE_LVGL_PREFIX     "S:"

typedef enum {
    STORAGE_ASSETS,
    STORAGE_GALLERY = STORAGE_ASSETS,
    STORAGE_USER,
} storage_area_t;

esp_err_t storage_init(void);

esp_err_t storage_get_usage(storage_area_t area, size_t *total, size_t *used);

bool storage_has_coredump(void);

/**
 * @brief Return true if NVS had to be erased during this boot (WiFi/settings reset).
 */
bool storage_nvs_was_erased(void);

/**
 * @brief Return true if /user failed to mount on a non-blank partition (not auto-formatted).
 */
bool storage_user_corrupt(void);

/**
 * @brief Atomically write `data` to `path` using a temp file, fflush+fsync+fclose check,
 *        and safe rename (direct replace on LittleFS /user; .bak swap on FAT /sdcard).
 */
esp_err_t storage_write_atomic(const char *path, const void *data, size_t len);

/**
 * @brief If `path` is missing on FAT but `<path>.bak` exists from an interrupted save, restore it.
 */
void storage_recover_bak(const char *path);
