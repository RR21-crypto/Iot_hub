/*
 * Signed firmware update over WiFi (HTTP) or local .aota file on MicroSD,
 * with PIN brute-force protection and safe rollback confirmation.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/**
 * @brief Start the OTA web server (idempotent; call when WiFi is up).
 */
esp_err_t ota_svc_start(void);

/**
 * @brief Return true if the OTA HTTP server is running.
 */
bool ota_svc_is_running(void);

/**
 * @brief Return true while a firmware package is being received or installed.
 */
bool ota_svc_is_updating(void);

/**
 * @brief Human-readable reason for the last OTA failure (or NULL if none).
 */
const char *ota_svc_last_error(void);

/**
 * @brief Current 4-digit PIN required for browser uploads (rotates after failed attempts).
 */
const char *ota_svc_code(void);

/**
 * @brief Mark the running OTA firmware valid (cancels bootloader rollback).
 */
void ota_svc_mark_valid(void);

/**
 * @brief Return true if the current image is still in PENDING_VERIFY state.
 */
bool ota_svc_is_pending_verify(void);

/**
 * @brief Install a signed .aota firmware package from local filesystem (e.g. MicroSD).
 *        Verifies board ID, SHA-256, and ECDSA P-256 signature before switching boot partition.
 *        Does not reboot automatically so caller can show UI status first.
 */
esp_err_t ota_svc_install_file(const char *path);

/**
 * @brief Pop the latest HTTP notification received on POST /notify (thread-safe).
 */
bool ota_svc_take_notify(char *title, size_t title_sz, char *body, size_t body_sz);

/**
 * @brief Register the 'ota' dev console command (status / rollback / install).
 */
void ota_svc_register_console(void);
