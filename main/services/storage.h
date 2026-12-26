/*
 * Internal flash storage: NVS (64 KB) + LittleFS partitions (/assets and /user),
 * plus optional MicroSD gallery override when mounted.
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

/**
 * @brief Init NVS, check coredump status, and mount both LittleFS partitions.
 */
esp_err_t storage_init(void);

/**
 * @brief Total and used bytes of an internal LittleFS partition.
 */
esp_err_t storage_get_usage(storage_area_t area, size_t *total, size_t *used);

/**
 * @brief Return true if a valid core dump is stored in the coredump partition.
 */
bool storage_has_coredump(void);
