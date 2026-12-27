/*
 * 2-Tier Store service:
 *   Tier 1: Content Packs (Stream Deck JSON profile packs, verified with SHA-256, written
 *           atomically to /user/packs/ or imported from MicroSD /sdcard/anna/packs/).
 *   Tier 2: Signed Firmware Editions (.aota files on MicroSD /sdcard/anna/firmware/ installed
 *           through ota_svc_install_file()).
 *   App visibility: Android-style remove/restore of Home apps persisted in NVS ("store"/"hidden").
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define STORE_MAX_PACKS     12
#define STORE_MAX_EDITIONS  8
#define STORE_ID_LEN        24
#define STORE_NAME_LEN      32
#define STORE_PATH_LEN      96

typedef struct {
    char id[STORE_ID_LEN];
    char name[STORE_NAME_LEN];
    char kind[16];              // "deck"
    size_t size_bytes;
    bool installed;
    bool on_sd;                 // source/location on MicroSD
    bool hash_ok;               // SHA-256 verified
    uint32_t color;             // UI badge color
} store_pack_t;

typedef struct {
    char name[STORE_NAME_LEN];
    char path[STORE_PATH_LEN];
    size_t size_bytes;
} store_edition_t;

esp_err_t store_svc_init(void);

/* ---------- Tier 1: Content Packs ---------- */

int store_svc_list_packs(store_pack_t *out, int max_count);

/**
 * @brief Install a pack by id (writes to .tmp, verifies SHA-256, atomic rename, merges into Stream Deck)
 */
esp_err_t store_svc_install_pack(const char *id);

/**
 * @brief Number of Stream Deck profiles added by the last successful store_svc_install_pack()
 */
int store_svc_last_added(void);

/**
 * @brief Delete an installed pack and genuinely reclaim flash space
 */
esp_err_t store_svc_delete_pack(const char *id);

/**
 * @brief Verify SHA-256 of an installed pack on disk
 */
bool store_svc_verify_pack(const char *id);

/* ---------- Tier 2: Signed Firmware Editions (.aota on MicroSD) ---------- */

int store_svc_list_editions(store_edition_t *out, int max_count);

/**
 * @brief Install a signed .aota edition from MicroSD (verifies board ID, SHA-256, ECDSA P-256).
 *        Runs synchronously; call from a worker or with enough stack (>= 8 KB).
 */
esp_err_t store_svc_install_edition(const char *path);

/* ---------- App visibility (Remove / Restore on Home) ---------- */

bool store_svc_app_can_hide(const char *app_name);

bool store_svc_app_hidden(const char *app_name);

esp_err_t store_svc_set_app_hidden(const char *app_name, bool hidden);

void store_svc_register_console(void);
