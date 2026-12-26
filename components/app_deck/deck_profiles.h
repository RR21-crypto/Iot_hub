/*
 * Stream Deck JSON profile loader (MicroSD /sdcard/anna/deck.json -> LittleFS /user/deck.json -> defaults).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "services/mqtt_svc.h"

#define DECK_MAX_PROFILES   6
#define DECK_KEYS_PER_PAGE  6

typedef enum {
    DECK_KEY_BLE_KEY = 0,       // USB HID keyboard shortcut (mod + keycode)
    DECK_KEY_BLE_MEDIA,         // USB HID Consumer Control media key
    DECK_KEY_MQTT,              // Stateful MQTT toggle/command key
} deck_key_kind_t;

typedef struct {
    char label[24];
    char sub[24];
    const char *symbol;         // LV_SYMBOL_* glyph
    deck_key_kind_t kind;
    uint8_t mod;
    uint8_t keycode;
    uint16_t media;
    char pub_topic[MQTT_TOPIC_LEN];
    char pub_payload[MQTT_VALUE_LEN];
    char state_topic[MQTT_TOPIC_LEN];
} deck_key_t;

typedef struct {
    char name[20];
    int key_count;
    deck_key_t keys[DECK_KEYS_PER_PAGE];
} deck_profile_t;

void deck_profiles_load(void);

int deck_profiles_count(void);

const deck_profile_t *deck_profiles_get(int index);
