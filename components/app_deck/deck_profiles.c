/*
 * Stream Deck JSON profile engine with MicroSD/LittleFS loading and built-in presets.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "services/bt_svc.h"
#include "services/mqtt_svc.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "deck_profiles.h"

static const char *TAG = "deck_prof";

#define DECK_SD_FILE    SD_SVC_ROOT_DIR "/deck.json"
#define DECK_USER_FILE  STORAGE_USER_PATH "/deck.json"
#define DECK_MAX_JSON   (32 * 1024)

static deck_profile_t *profiles;        // allocated once in PSRAM to save ~8 KB internal DRAM
static int profile_count;

static bool ensure_profiles(void)
{
    if (!profiles) {
        profiles = heap_caps_calloc(DECK_MAX_PROFILES, sizeof(deck_profile_t), MALLOC_CAP_SPIRAM);
    }
    return profiles != NULL;
}

static const char *icon_from_name(const char *name)
{
    if (!name || !name[0]) {
        return LV_SYMBOL_SETTINGS;
    }
    if (strcasecmp(name, "mute") == 0)       return LV_SYMBOL_MUTE;
    if (strcasecmp(name, "vol") == 0)        return LV_SYMBOL_VOLUME_MAX;
    if (strcasecmp(name, "play") == 0)       return LV_SYMBOL_PLAY;
    if (strcasecmp(name, "pause") == 0)      return LV_SYMBOL_PAUSE;
    if (strcasecmp(name, "next") == 0)       return LV_SYMBOL_RIGHT;
    if (strcasecmp(name, "prev") == 0)       return LV_SYMBOL_LEFT;
    if (strcasecmp(name, "shot") == 0)       return LV_SYMBOL_IMAGE;
    if (strcasecmp(name, "lock") == 0)       return LV_SYMBOL_EYE_CLOSE;
    if (strcasecmp(name, "lamp") == 0)       return LV_SYMBOL_EYE_OPEN;
    if (strcasecmp(name, "fan") == 0)        return LV_SYMBOL_REFRESH;
    if (strcasecmp(name, "power") == 0)      return LV_SYMBOL_BELL;
    if (strcasecmp(name, "edit") == 0)       return LV_SYMBOL_EDIT;
    if (strcasecmp(name, "file") == 0)       return LV_SYMBOL_FILE;
    if (strcasecmp(name, "build") == 0)      return LV_SYMBOL_SETTINGS;
    if (strcasecmp(name, "ok") == 0)         return LV_SYMBOL_OK;
    if (strcasecmp(name, "down") == 0)       return LV_SYMBOL_DOWNLOAD;
    if (strcasecmp(name, "plus") == 0)       return LV_SYMBOL_PLUS;
    if (strcasecmp(name, "warning") == 0)    return LV_SYMBOL_WARNING;
    return LV_SYMBOL_SETTINGS;
}

static const char *name_from_icon(const char *sym)
{
    if (!sym) return "build";
    if (strcmp(sym, LV_SYMBOL_MUTE) == 0)       return "mute";
    if (strcmp(sym, LV_SYMBOL_VOLUME_MAX) == 0) return "vol";
    if (strcmp(sym, LV_SYMBOL_PLAY) == 0)       return "play";
    if (strcmp(sym, LV_SYMBOL_PAUSE) == 0)      return "pause";
    if (strcmp(sym, LV_SYMBOL_RIGHT) == 0)      return "next";
    if (strcmp(sym, LV_SYMBOL_LEFT) == 0)       return "prev";
    if (strcmp(sym, LV_SYMBOL_IMAGE) == 0)      return "shot";
    if (strcmp(sym, LV_SYMBOL_EYE_CLOSE) == 0)  return "lock";
    if (strcmp(sym, LV_SYMBOL_EYE_OPEN) == 0)   return "lamp";
    if (strcmp(sym, LV_SYMBOL_REFRESH) == 0)    return "fan";
    if (strcmp(sym, LV_SYMBOL_BELL) == 0)       return "power";
    if (strcmp(sym, LV_SYMBOL_EDIT) == 0)       return "edit";
    if (strcmp(sym, LV_SYMBOL_FILE) == 0)       return "file";
    if (strcmp(sym, LV_SYMBOL_OK) == 0)         return "ok";
    if (strcmp(sym, LV_SYMBOL_DOWNLOAD) == 0)   return "down";
    if (strcmp(sym, LV_SYMBOL_PLUS) == 0)       return "plus";
    if (strcmp(sym, LV_SYMBOL_WARNING) == 0)    return "warning";
    return "build";
}

static void load_defaults(void)
{
    if (!ensure_profiles()) {
        profile_count = 0;
        return;
    }
    memset(profiles, 0, DECK_MAX_PROFILES * sizeof(deck_profile_t));
    profile_count = 3;

    // Profile 0: Work (matches Ridge concept: 3 BLE shortcuts + 3 stateful MQTT desk devices)
    deck_profile_t *w = &profiles[0];
    strlcpy(w->name, "Work", sizeof(w->name));
    w->key_count = 6;
    w->keys[0] = (deck_key_t) {
        .label = "Mute mic", .sub = "Ctrl+Shift+M", .symbol = LV_SYMBOL_MUTE,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LCTRL | BT_HID_MOD_LSHIFT, .keycode = BT_HID_KEY_M,
    };
    w->keys[1] = (deck_key_t) {
        .label = "Screenshot", .sub = "Win+Shift+S", .symbol = LV_SYMBOL_IMAGE,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LGUI | BT_HID_MOD_LSHIFT, .keycode = BT_HID_KEY_S,
    };
    w->keys[2] = (deck_key_t) {
        .label = "Lock PC", .sub = "Win+L", .symbol = LV_SYMBOL_EYE_CLOSE,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LGUI, .keycode = BT_HID_KEY_L,
    };
    w->keys[3] = (deck_key_t) {
        .label = "Desk lamp", .sub = "Off", .symbol = LV_SYMBOL_EYE_OPEN,
        .kind = DECK_KEY_MQTT,
        .pub_topic = "anna/desk/lamp/cmd", .pub_payload = "TOGGLE", .state_topic = "anna/desk/lamp/state",
    };
    w->keys[4] = (deck_key_t) {
        .label = "Fan", .sub = "Off", .symbol = LV_SYMBOL_REFRESH,
        .kind = DECK_KEY_MQTT,
        .pub_topic = "anna/desk/fan/cmd", .pub_payload = "TOGGLE", .state_topic = "anna/desk/fan/state",
    };
    w->keys[5] = (deck_key_t) {
        .label = "Soldering", .sub = "Off", .symbol = LV_SYMBOL_WARNING,
        .kind = DECK_KEY_MQTT,
        .pub_topic = "anna/desk/solder/cmd", .pub_payload = "TOGGLE", .state_topic = "anna/desk/solder/state",
    };

    // Profile 1: Media (BLE Consumer Control)
    deck_profile_t *m = &profiles[1];
    strlcpy(m->name, "Media", sizeof(m->name));
    m->key_count = 6;
    m->keys[0] = (deck_key_t) {
        .label = "Play / Pause", .sub = "Media", .symbol = LV_SYMBOL_PLAY,
        .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_PLAY,
    };
    m->keys[1] = (deck_key_t) {
        .label = "Previous", .sub = "Track", .symbol = LV_SYMBOL_LEFT,
        .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_PREV,
    };
    m->keys[2] = (deck_key_t) {
        .label = "Next", .sub = "Track", .symbol = LV_SYMBOL_RIGHT,
        .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_NEXT,
    };
    m->keys[3] = (deck_key_t) {
        .label = "Vol down", .sub = "Volume", .symbol = LV_SYMBOL_DOWN,
        .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_VOL_DN,
    };
    m->keys[4] = (deck_key_t) {
        .label = "Vol up", .sub = "Volume", .symbol = LV_SYMBOL_UP,
        .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_VOL_UP,
    };
    m->keys[5] = (deck_key_t) {
        .label = "Mute audio", .sub = "System", .symbol = LV_SYMBOL_MUTE,
        .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_MUTE,
    };

    // Profile 2: Dev (coding shortcuts)
    deck_profile_t *d = &profiles[2];
    strlcpy(d->name, "Dev", sizeof(d->name));
    d->key_count = 6;
    d->keys[0] = (deck_key_t) {
        .label = "Build", .sub = "Ctrl+Shift+B", .symbol = LV_SYMBOL_SETTINGS,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LCTRL | BT_HID_MOD_LSHIFT, .keycode = BT_HID_KEY_B,
    };
    d->keys[1] = (deck_key_t) {
        .label = "Terminal", .sub = "Ctrl+`", .symbol = LV_SYMBOL_LIST,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LCTRL, .keycode = BT_HID_KEY_GRAVE,
    };
    d->keys[2] = (deck_key_t) {
        .label = "Search", .sub = "Ctrl+Shift+F", .symbol = LV_SYMBOL_FILE,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LCTRL | BT_HID_MOD_LSHIFT, .keycode = BT_HID_KEY_F,
    };
    d->keys[3] = (deck_key_t) {
        .label = "Run / Debug", .sub = "F5", .symbol = LV_SYMBOL_PLAY,
        .kind = DECK_KEY_BLE_KEY, .mod = 0, .keycode = BT_HID_KEY_F5,
    };
    d->keys[4] = (deck_key_t) {
        .label = "Copy", .sub = "Ctrl+C", .symbol = LV_SYMBOL_EDIT,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LCTRL, .keycode = BT_HID_KEY_C,
    };
    d->keys[5] = (deck_key_t) {
        .label = "Paste", .sub = "Ctrl+V", .symbol = LV_SYMBOL_DOWNLOAD,
        .kind = DECK_KEY_BLE_KEY, .mod = BT_HID_MOD_LCTRL, .keycode = BT_HID_KEY_V,
    };
}

static bool parse_json_into(const char *json_text, bool append, const char *force_pack_id)
{
    cJSON *root = cJSON_Parse(json_text);
    if (!root) {
        return false;
    }
    cJSON *arr = cJSON_GetObjectItem(root, "profiles");
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0 || !ensure_profiles()) {
        cJSON_Delete(root);
        return false;
    }
    if (!append) {
        memset(profiles, 0, DECK_MAX_PROFILES * sizeof(deck_profile_t));
        profile_count = 0;
    }

    int start_count = profile_count;
    cJSON *jp;
    cJSON_ArrayForEach(jp, arr) {
        if (profile_count >= DECK_MAX_PROFILES) {
            break;
        }
        cJSON *jname = cJSON_GetObjectItem(jp, "name");
        cJSON *jkeys = cJSON_GetObjectItem(jp, "keys");
        if (!cJSON_IsString(jname) || !cJSON_IsArray(jkeys)) {
            continue;
        }
        deck_profile_t *p = &profiles[profile_count];
        memset(p, 0, sizeof(*p));
        strlcpy(p->name, jname->valuestring, sizeof(p->name));
        cJSON *jpack = cJSON_GetObjectItem(jp, "pack");
        if (force_pack_id && force_pack_id[0]) {
            strlcpy(p->pack_id, force_pack_id, sizeof(p->pack_id));
        } else if (cJSON_IsString(jpack)) {
            strlcpy(p->pack_id, jpack->valuestring, sizeof(p->pack_id));
        }
        p->key_count = 0;

        cJSON *jk;
        cJSON_ArrayForEach(jk, jkeys) {
            if (p->key_count >= DECK_KEYS_PER_PAGE) {
                break;
            }
            deck_key_t *k = &p->keys[p->key_count];
            cJSON *jl = cJSON_GetObjectItem(jk, "label");
            cJSON *js = cJSON_GetObjectItem(jk, "sub");
            cJSON *ji = cJSON_GetObjectItem(jk, "icon");
            cJSON *jkind = cJSON_GetObjectItem(jk, "kind");
            strlcpy(k->label, cJSON_IsString(jl) ? jl->valuestring : "Key", sizeof(k->label));
            strlcpy(k->sub, cJSON_IsString(js) ? js->valuestring : "", sizeof(k->sub));
            k->symbol = icon_from_name(cJSON_IsString(ji) ? ji->valuestring : NULL);

            const char *ks = cJSON_IsString(jkind) ? jkind->valuestring : "ble_key";
            if (strcasecmp(ks, "mqtt") == 0) {
                k->kind = DECK_KEY_MQTT;
                cJSON *jpub = cJSON_GetObjectItem(jk, "pub");
                cJSON *jpay = cJSON_GetObjectItem(jk, "payload");
                cJSON *jst  = cJSON_GetObjectItem(jk, "state");
                strlcpy(k->pub_topic, cJSON_IsString(jpub) ? jpub->valuestring : "", sizeof(k->pub_topic));
                strlcpy(k->pub_payload, cJSON_IsString(jpay) ? jpay->valuestring : "TOGGLE", sizeof(k->pub_payload));
                strlcpy(k->state_topic, cJSON_IsString(jst) ? jst->valuestring : "", sizeof(k->state_topic));
                if (!k->sub[0]) {
                    strlcpy(k->sub, "Off", sizeof(k->sub));
                }
            } else if (strcasecmp(ks, "ble_media") == 0) {
                k->kind = DECK_KEY_BLE_MEDIA;
                cJSON *jm = cJSON_GetObjectItem(jk, "media");
                k->media = cJSON_IsNumber(jm) ? (uint16_t)jm->valueint : BT_HID_MEDIA_PLAY;
            } else if (strcasecmp(ks, "empty") == 0) {
                k->kind = DECK_KEY_EMPTY;
                k->symbol = LV_SYMBOL_PLUS;
            } else {
                k->kind = DECK_KEY_BLE_KEY;
                cJSON *jmod = cJSON_GetObjectItem(jk, "mod");
                cJSON *jkey = cJSON_GetObjectItem(jk, "key");
                k->mod = cJSON_IsNumber(jmod) ? (uint8_t)jmod->valueint : 0;
                k->keycode = cJSON_IsNumber(jkey) ? (uint8_t)jkey->valueint : 0;
            }
            p->key_count++;
        }
        if (p->key_count > 0) {
            profile_count++;
        }
    }
    cJSON_Delete(root);
    return profile_count > start_count;
}

static bool try_load_file(const char *path, bool use_sd_lease, bool append, const char *pack_id)
{
    if (use_sd_lease && !sd_svc_io_begin()) {
        return false;
    }
    if (use_sd_lease) {
        storage_recover_bak(path);
    }
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    if (f) {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0 && len < DECK_MAX_JSON) {
            buf = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM);
            if (buf) {
                size_t got = fread(buf, 1, (size_t)len, f);
                buf[got] = '\0';
            }
        }
        fclose(f);
    }
    if (use_sd_lease) {
        sd_svc_io_end();
    }
    bool ok = buf && parse_json_into(buf, append, pack_id);
    free(buf);
    if (ok) {
        ESP_LOGI(TAG, "loaded %d profile(s) from %s", profile_count, path);
    }
    return ok;
}

static void append_installed_packs(void)
{
    DIR *dir = opendir(STORAGE_USER_PATH "/packs");
    if (!dir) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && profile_count < DECK_MAX_PROFILES) {
        size_t n = strlen(ent->d_name);
        if (n <= 5 || strcasecmp(ent->d_name + n - 5, ".json") != 0) {
            continue;
        }
        char pack_id[24] = { 0 };
        size_t idlen = n - 5;
        if (idlen >= sizeof(pack_id)) {
            idlen = sizeof(pack_id) - 1;
        }
        memcpy(pack_id, ent->d_name, idlen);
        char path[96];
        snprintf(path, sizeof(path), STORAGE_USER_PATH "/packs/%s", ent->d_name);
        try_load_file(path, false, true, pack_id);
    }
    closedir(dir);
}

static void register_mqtt_topics(void)
{
    for (int i = 0; i < profile_count; i++) {
        for (int k = 0; k < profiles[i].key_count; k++) {
            const deck_key_t *dk = &profiles[i].keys[k];
            if (dk->kind == DECK_KEY_MQTT && dk->state_topic[0]) {
                mqtt_svc_watch_topic(dk->state_topic);
            }
        }
    }
}

void deck_profiles_load(void)
{
    // Always prefer /user/deck.json so edits are never shadowed by an older SD export (F13)
    if (!try_load_file(DECK_USER_FILE, false, false, NULL)) {
        load_defaults();
        append_installed_packs();
        ESP_LOGI(TAG, "using %d profile(s) (defaults + packs)", profile_count);
    }
    register_mqtt_topics();
}

int deck_profiles_count(void)
{
    return profile_count;
}

const deck_profile_t *deck_profiles_get(int index)
{
    if (!profiles || index < 0 || index >= profile_count) {
        return NULL;
    }
    return &profiles[index];
}

static esp_err_t write_profiles_json(const char *path, bool use_sd_lease)
{
    if (!profiles || profile_count <= 0) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "profiles");
    if (!root || !arr) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < profile_count; i++) {
        const deck_profile_t *p = &profiles[i];
        cJSON *jp = cJSON_CreateObject();
        cJSON_AddStringToObject(jp, "name", p->name);
        if (p->pack_id[0]) {
            cJSON_AddStringToObject(jp, "pack", p->pack_id);
        }
        cJSON *jkeys = cJSON_AddArrayToObject(jp, "keys");
        for (int k = 0; k < p->key_count; k++) {
            const deck_key_t *dk = &p->keys[k];
            cJSON *jk = cJSON_CreateObject();
            cJSON_AddStringToObject(jk, "label", dk->label);
            cJSON_AddStringToObject(jk, "sub", dk->sub);
            cJSON_AddStringToObject(jk, "icon", name_from_icon(dk->symbol));
            if (dk->kind == DECK_KEY_MQTT) {
                cJSON_AddStringToObject(jk, "kind", "mqtt");
                cJSON_AddStringToObject(jk, "pub", dk->pub_topic);
                cJSON_AddStringToObject(jk, "payload", dk->pub_payload);
                cJSON_AddStringToObject(jk, "state", dk->state_topic);
            } else if (dk->kind == DECK_KEY_BLE_MEDIA) {
                cJSON_AddStringToObject(jk, "kind", "ble_media");
                cJSON_AddNumberToObject(jk, "media", dk->media);
            } else if (dk->kind == DECK_KEY_EMPTY) {
                cJSON_AddStringToObject(jk, "kind", "empty");
            } else {
                cJSON_AddStringToObject(jk, "kind", "ble_key");
                cJSON_AddNumberToObject(jk, "mod", dk->mod);
                cJSON_AddNumberToObject(jk, "key", dk->keycode);
            }
            cJSON_AddItemToArray(jkeys, jk);
        }
        cJSON_AddItemToArray(arr, jp);
    }

    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_FAIL;
    if (!use_sd_lease || sd_svc_io_begin()) {
        err = storage_write_atomic(path, text, strlen(text));
        if (use_sd_lease) {
            sd_svc_io_end();
        }
    }
    free(text);
    return err;
}

esp_err_t deck_profiles_set_key(int profile_idx, int key_idx, const deck_key_t *key)
{
    if (!profiles || !key || profile_idx < 0 || profile_idx >= profile_count ||
        key_idx < 0 || key_idx >= DECK_KEYS_PER_PAGE) {
        return ESP_ERR_INVALID_ARG;
    }
    profiles[profile_idx].keys[key_idx] = *key;
    if (key_idx >= profiles[profile_idx].key_count) {
        profiles[profile_idx].key_count = key_idx + 1;
    }
    register_mqtt_topics();
    return write_profiles_json(DECK_USER_FILE, false);
}

esp_err_t deck_profiles_add(const char *name, int *out_index)
{
    if (!ensure_profiles() || !name || !name[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (profile_count >= DECK_MAX_PROFILES) {
        return ESP_ERR_NO_MEM;
    }
    int idx = profile_count++;
    deck_profile_t *p = &profiles[idx];
    memset(p, 0, sizeof(*p));
    strlcpy(p->name, name, sizeof(p->name));
    p->key_count = DECK_KEYS_PER_PAGE;
    for (int k = 0; k < DECK_KEYS_PER_PAGE; k++) {
        strlcpy(p->keys[k].label, "Add key", sizeof(p->keys[k].label));
        p->keys[k].symbol = LV_SYMBOL_PLUS;
        p->keys[k].kind = DECK_KEY_EMPTY;
    }
    if (out_index) {
        *out_index = idx;
    }
    return write_profiles_json(DECK_USER_FILE, false);
}

esp_err_t deck_profiles_rename(int profile_idx, const char *name)
{
    if (!profiles || !name || !name[0] || profile_idx < 0 || profile_idx >= profile_count) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(profiles[profile_idx].name, name, sizeof(profiles[profile_idx].name));
    return write_profiles_json(DECK_USER_FILE, false);
}

esp_err_t deck_profiles_delete(int profile_idx)
{
    if (!profiles || profile_count <= 1 || profile_idx < 0 || profile_idx >= profile_count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (profile_idx < profile_count - 1) {
        memmove(&profiles[profile_idx], &profiles[profile_idx + 1],
                (size_t)(profile_count - 1 - profile_idx) * sizeof(deck_profile_t));
    }
    profile_count--;
    register_mqtt_topics();
    return write_profiles_json(DECK_USER_FILE, false);
}

esp_err_t deck_profiles_reset_defaults(void)
{
    unlink(DECK_USER_FILE);
    load_defaults();
    register_mqtt_topics();
    ESP_LOGI(TAG, "reset deck profiles to defaults");
    return ESP_OK;
}

esp_err_t deck_profiles_export_sd(void)
{
    if (!sd_svc_is_mounted()) {
        return ESP_ERR_INVALID_STATE;
    }
    return write_profiles_json(DECK_SD_FILE, true);
}

esp_err_t deck_profiles_import_sd(void)
{
    if (!sd_svc_is_mounted()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!try_load_file(DECK_SD_FILE, true, false, NULL)) {
        return ESP_ERR_NOT_FOUND;
    }
    register_mqtt_topics();
    return write_profiles_json(DECK_USER_FILE, false);
}
