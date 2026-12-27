/*
 * MicroSD service for Waveshare ESP32-S3-Touch-LCD-4 V3.0.
 *
 * Uses 1-bit SDMMC on GPIO 2 (CLK), GPIO 1 (CMD), GPIO 4 (D0) while leaving TCA9554 EXIO4
 * (P3 / D3) untouched (10K pull-up keeps the card in SD mode). Must only be started after
 * bsp_display_start_with_config() has finished ST7701 init and locked LCD SPI commands.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define SD_SVC_MOUNT_POINT  "/sdcard"
#define SD_SVC_ROOT_DIR     SD_SVC_MOUNT_POINT "/anna"

typedef enum {
    SD_STATE_NO_CARD,
    SD_STATE_MOUNTED,
    SD_STATE_BUSY,
    SD_STATE_EJECTED,
    SD_STATE_NEEDS_FAT32,
    SD_STATE_UNREADABLE,
    SD_STATE_ERROR,
} sd_state_t;

typedef struct {
    sd_state_t state;
    uint32_t freq_khz;
    uint64_t total_bytes;
    uint64_t free_bytes;
    char card_name[16];
} sd_status_t;

/**
 * @brief Start the SD worker task and attempt one mount at boot (non-blocking).
 */
esp_err_t sd_svc_start(void);

/**
 * @brief Request a mount on the worker task (blocks until finished if wait=true).
 */
esp_err_t sd_svc_mount(bool wait);

/**
 * @brief Safely eject the card: block new opens, wait for active I/O, unmount.
 *        Returns ESP_ERR_TIMEOUT and stays mounted if active I/O does not finish in time.
 */
esp_err_t sd_svc_eject(bool wait);

/**
 * @brief Acquire/release an I/O lease so eject and health checks never race active file ops.
 */
bool sd_svc_io_begin(void);
void sd_svc_io_end(void);

/**
 * @brief Copy current SD status snapshot (non-blocking, never runs FATFS under lock).
 */
void sd_svc_get_status(sd_status_t *out);

bool sd_svc_is_mounted(void);

/**
 * @brief Refresh cached free/total bytes on the SD worker task and post HUB_EVT_SD_CHANGED.
 */
void sd_svc_refresh_space(void);

const char *sd_state_name(sd_state_t state);

/**
 * @brief Register the 'sd' dev console command (status / mount / eject / stress_mount / stress_io).
 */
void sd_svc_register_console(void);
