/*
 * Public ECDSA P-256 key used to verify signed Anna Hub OTA packages (.aota).
 * Private key is kept offline outside this repository.
 */
#pragma once

#define ANNA_OTA_BOARD_ID   "waveshare-s3-touch-lcd-4-v3"

static const char ANNA_OTA_PUBKEY_PEM[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEUVKLrN2f4XGghv7xoHwbDiM9Z6HL\n"
    "zOt8hmd5fzlxs3Ajn60h6Cq3ZjxNPDnVN8jimCUSPIOHnvOXXuQmWtMFCQ==\n"
    "-----END PUBLIC KEY-----\n";
