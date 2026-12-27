/*
 * 2-Tier Store service: SHA-256 verified Content Packs, signed .aota Firmware Editions,
 * and persistent Android-style Home app remove/restore. See store_svc.h.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "psa/crypto.h"
#include "nvs.h"
#include "hub_cmd.h"
#include "hub_events.h"
#include "services/ota_svc.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "services/store_svc.h"

static const char *TAG = "store_svc";

#define PACKS_DIR           STORAGE_USER_PATH "/packs"
#define DECK_ACTIVE_PATH    STORAGE_USER_PATH "/deck.json"
#define DECK_MAX_SLOTS      6
#define DECK_DEFAULT_SLOTS  3
#define SD_PACKS_DIR        SD_SVC_ROOT_DIR "/packs"
#define SD_FIRMWARE_DIR     SD_SVC_ROOT_DIR "/firmware"
#define NVS_NS              "store"
#define NVS_KEY_HIDDEN      "hidden"
#define HIDDEN_BUF_LEN      256

/* ---------- Built-in curated Content Packs (Stream Deck JSON profiles) ---------- */

typedef struct {
    const char *id;
    const char *name;
    const char *kind;
    uint32_t color;
    const char *payload;        // JSON content written on install
} builtin_pack_t;

static const char PACK_MEETING_JSON[] =
    "{\"profiles\":["
    "{\"name\":\"Video Call\",\"keys\":["
    "{\"label\":\"Mute mic\",\"sub\":\"Ctrl+Shift+M\",\"kind\":\"ble_key\",\"mod\":3,\"key\":16,\"icon\":\"mute\"},"
    "{\"label\":\"Camera\",\"sub\":\"Ctrl+Shift+O\",\"kind\":\"ble_key\",\"mod\":3,\"key\":18,\"icon\":\"lamp\"},"
    "{\"label\":\"Share screen\",\"sub\":\"Ctrl+Shift+E\",\"kind\":\"ble_key\",\"mod\":3,\"key\":8,\"icon\":\"shot\"},"
    "{\"label\":\"Raise hand\",\"sub\":\"Ctrl+Alt+H\",\"kind\":\"ble_key\",\"mod\":5,\"key\":11,\"icon\":\"ok\"},"
    "{\"label\":\"Desk light\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/lamp/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/lamp/state\",\"icon\":\"lamp\"},"
    "{\"label\":\"Leave call\",\"sub\":\"Ctrl+Shift+H\",\"kind\":\"ble_key\",\"mod\":3,\"key\":11,\"icon\":\"lock\"}"
    "]},"
    "{\"name\":\"Media\",\"keys\":["
    "{\"label\":\"Play / Pause\",\"sub\":\"Media\",\"kind\":\"ble_media\",\"media\":205,\"icon\":\"play\"},"
    "{\"label\":\"Previous\",\"sub\":\"Track\",\"kind\":\"ble_media\",\"media\":182,\"icon\":\"prev\"},"
    "{\"label\":\"Next\",\"sub\":\"Track\",\"kind\":\"ble_media\",\"media\":181,\"icon\":\"next\"},"
    "{\"label\":\"Vol down\",\"sub\":\"Volume\",\"kind\":\"ble_media\",\"media\":234,\"icon\":\"down\"},"
    "{\"label\":\"Vol up\",\"sub\":\"Volume\",\"kind\":\"ble_media\",\"media\":233,\"icon\":\"vol\"},"
    "{\"label\":\"Mute audio\",\"sub\":\"System\",\"kind\":\"ble_media\",\"media\":226,\"icon\":\"mute\"}"
    "]}]}";

static const char PACK_VSCODE_JSON[] =
    "{\"profiles\":["
    "{\"name\":\"VS Code\",\"keys\":["
    "{\"label\":\"Build\",\"sub\":\"Ctrl+Shift+B\",\"kind\":\"ble_key\",\"mod\":3,\"key\":5,\"icon\":\"build\"},"
    "{\"label\":\"Terminal\",\"sub\":\"Ctrl+`\",\"kind\":\"ble_key\",\"mod\":1,\"key\":53,\"icon\":\"file\"},"
    "{\"label\":\"Find all\",\"sub\":\"Ctrl+Shift+F\",\"kind\":\"ble_key\",\"mod\":3,\"key\":9,\"icon\":\"file\"},"
    "{\"label\":\"Run / Debug\",\"sub\":\"F5\",\"kind\":\"ble_key\",\"mod\":0,\"key\":62,\"icon\":\"play\"},"
    "{\"label\":\"Format\",\"sub\":\"Shift+Alt+F\",\"kind\":\"ble_key\",\"mod\":6,\"key\":9,\"icon\":\"edit\"},"
    "{\"label\":\"Save all\",\"sub\":\"Ctrl+S\",\"kind\":\"ble_key\",\"mod\":1,\"key\":22,\"icon\":\"ok\"}"
    "]},"
    "{\"name\":\"Desk IoT\",\"keys\":["
    "{\"label\":\"Desk lamp\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/lamp/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/lamp/state\",\"icon\":\"lamp\"},"
    "{\"label\":\"Lab fan\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/fan/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/fan/state\",\"icon\":\"fan\"},"
    "{\"label\":\"Soldering\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/solder/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/solder/state\",\"icon\":\"power\"},"
    "{\"label\":\"Screenshot\",\"sub\":\"Win+Shift+S\",\"kind\":\"ble_key\",\"mod\":10,\"key\":22,\"icon\":\"shot\"},"
    "{\"label\":\"Lock PC\",\"sub\":\"Win+L\",\"kind\":\"ble_key\",\"mod\":8,\"key\":15,\"icon\":\"lock\"},"
    "{\"label\":\"Mute\",\"sub\":\"Audio\",\"kind\":\"ble_media\",\"media\":226,\"icon\":\"mute\"}"
    "]}]}";

static const char PACK_SMARTHOME_JSON[] =
    "{\"profiles\":["
    "{\"name\":\"Smart Room\",\"keys\":["
    "{\"label\":\"Main light\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/room/light/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/room/light/state\",\"icon\":\"lamp\"},"
    "{\"label\":\"Desk lamp\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/lamp/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/lamp/state\",\"icon\":\"lamp\"},"
    "{\"label\":\"AC / Fan\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/fan/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/fan/state\",\"icon\":\"fan\"},"
    "{\"label\":\"Soldering\",\"sub\":\"Off\",\"kind\":\"mqtt\",\"pub\":\"anna/desk/solder/cmd\",\"payload\":\"TOGGLE\",\"state\":\"anna/desk/solder/state\",\"icon\":\"power\"},"
    "{\"label\":\"All Off\",\"sub\":\"Scene\",\"kind\":\"mqtt\",\"pub\":\"anna/room/scene\",\"payload\":\"ALL_OFF\",\"state\":\"anna/room/scene/state\",\"icon\":\"lock\"},"
    "{\"label\":\"Work Mode\",\"sub\":\"Scene\",\"kind\":\"mqtt\",\"pub\":\"anna/room/scene\",\"payload\":\"WORK\",\"state\":\"anna/room/scene/state\",\"icon\":\"ok\"}"
    "]}]}";

static const builtin_pack_t builtin_packs[] = {
    { "video_call", "Video call keys",  "deck", 0x1D3C48, PACK_MEETING_JSON },
    { "vscode",     "VS Code deck",     "deck", 0x3585AD, PACK_VSCODE_JSON },
    { "smart_room", "Smart room pack",  "deck", 0x4F8446, PACK_SMARTHOME_JSON },
};

static char hidden_apps[HIDDEN_BUF_LEN];    // comma-delimited names, e.g. ",Gallery,Notes,"

/* ---------- SHA-256 helpers ---------- */

static bool sha256_bytes(const void *data, size_t len, uint8_t out[32])
{
    size_t out_len = 0;
    return psa_crypto_init() == PSA_SUCCESS &&
           psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)data, len,
                            out, 32, &out_len) == PSA_SUCCESS &&
           out_len == 32;
}

static bool sha256_file(const char *path, uint8_t out[32], size_t *out_size)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        fclose(f);
        return false;
    }
    uint8_t buf[512];
    size_t total = 0, got;
    bool ok = true;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (psa_hash_update(&op, buf, got) != PSA_SUCCESS) {
            ok = false;
            break;
        }
        total += got;
    }
    if (ferror(f) != 0) {
        ok = false;
    }
    fclose(f);
    size_t out_len = 0;
    if (ok) {
        ok = psa_hash_finish(&op, out, 32, &out_len) == PSA_SUCCESS && out_len == 32;
    } else {
        psa_hash_abort(&op);
    }
    if (out_size) {
        *out_size = total;
    }
    return ok;
}

static void sha256_to_hex(const uint8_t in[32], char hex[65])
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        hex[i * 2] = digits[in[i] >> 4];
        hex[i * 2 + 1] = digits[in[i] & 0xF];
    }
    hex[64] = '\0';
}

// Atomic write: write to .tmp, verify SHA-256 on disk matches expected, then rename into place
static esp_err_t write_verified_atomic(const char *dest, const void *data, size_t len, const uint8_t expected[32])
{
    char tmp[STORE_PATH_LEN + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", dest);

    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return ESP_ERR_NO_MEM;
    }
    size_t written = fwrite(data, 1, len, f);
    int ferr = ferror(f);
    int fl = fflush(f);
    if (written == len && ferr == 0 && fl == 0) {
        fsync(fileno(f));
    }
    int cl = fclose(f);
    if (written != len || ferr != 0 || fl != 0 || cl != 0) {
        unlink(tmp);
        return ESP_FAIL;
    }

    uint8_t actual[32];
    size_t disk_len = 0;
    if (!sha256_file(tmp, actual, &disk_len) || disk_len != len || memcmp(actual, expected, 32) != 0) {
        ESP_LOGE(TAG, "SHA-256 verification failed for %s", dest);
        unlink(tmp);
        return ESP_ERR_INVALID_CRC;
    }
    // LittleFS rename replaces target atomically without unlinking first
    if (rename(tmp, dest) != 0) {
        unlink(tmp);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool id_valid(const char *id)
{
    if (!id || !id[0] || strlen(id) >= STORE_ID_LEN) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        bool ok = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= '0' && *p <= '9') || *p == '_' || *p == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static void pack_paths(const char *id, char json_path[STORE_PATH_LEN], char sha_path[STORE_PATH_LEN])
{
    snprintf(json_path, STORE_PATH_LEN, PACKS_DIR "/%s.json", id);
    if (sha_path) {
        snprintf(sha_path, STORE_PATH_LEN, PACKS_DIR "/%s.sha", id);
    }
}

static bool has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && strcasecmp(name + n - e, ext) == 0;
}

/* ---------- Hidden apps (NVS) ---------- */

static void hidden_load(void)
{
    hidden_apps[0] = '\0';
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(hidden_apps);
        if (nvs_get_str(nvs, NVS_KEY_HIDDEN, hidden_apps, &len) != ESP_OK) {
            hidden_apps[0] = '\0';
        }
        nvs_close(nvs);
    }
}

static esp_err_t hidden_save(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(nvs, NVS_KEY_HIDDEN, hidden_apps);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return err;
}

bool store_svc_app_can_hide(const char *app_name)
{
    if (!app_name || !app_name[0]) {
        return false;
    }
    // Settings and Store stay reachable so the user can never lock themselves out
    return strcasecmp(app_name, "Settings") != 0 && strcasecmp(app_name, "Store") != 0;
}

bool store_svc_app_hidden(const char *app_name)
{
    if (!app_name || !app_name[0] || !hidden_apps[0]) {
        return false;
    }
    char needle[40];
    snprintf(needle, sizeof(needle), ",%s,", app_name);
    return strstr(hidden_apps, needle) != NULL;
}

esp_err_t store_svc_set_app_hidden(const char *app_name, bool hidden)
{
    if (!app_name || !app_name[0] || strchr(app_name, ',') != NULL ||
        (hidden && !store_svc_app_can_hide(app_name))) {
        return ESP_ERR_INVALID_ARG;
    }
    bool cur = store_svc_app_hidden(app_name);
    if (cur == hidden) {
        return ESP_OK;
    }
    char needle[40];
    snprintf(needle, sizeof(needle), ",%s,", app_name);
    if (hidden) {
        if (!hidden_apps[0]) {
            strlcpy(hidden_apps, ",", sizeof(hidden_apps));
        }
        if (strlen(hidden_apps) + strlen(app_name) + 2 >= sizeof(hidden_apps)) {
            return ESP_ERR_NO_MEM;
        }
        strlcat(hidden_apps, app_name, sizeof(hidden_apps));
        strlcat(hidden_apps, ",", sizeof(hidden_apps));
    } else {
        char *pos = strstr(hidden_apps, needle);
        if (pos) {
            size_t tail_len = strlen(pos + strlen(needle) - 1);
            memmove(pos, pos + strlen(needle) - 1, tail_len + 1);
            if (strcmp(hidden_apps, ",") == 0) {
                hidden_apps[0] = '\0';
            }
        }
    }
    esp_err_t err = hidden_save();
    hub_events_post(HUB_EVT_STORE_CHANGED, 0);
    ESP_LOGI(TAG, "app '%s' %s", app_name, hidden ? "hidden" : "restored");
    return err;
}

/* ---------- Tier 1: Content Packs ---------- */

bool store_svc_verify_pack(const char *id)
{
    if (!id_valid(id)) {
        return false;
    }
    char jpath[STORE_PATH_LEN], spath[STORE_PATH_LEN];
    pack_paths(id, jpath, spath);
    FILE *sf = fopen(spath, "rb");
    if (!sf) {
        return false;
    }
    char expected_hex[65] = { 0 };
    size_t got = fread(expected_hex, 1, 64, sf);
    fclose(sf);
    if (got != 64) {
        return false;
    }
    uint8_t actual[32];
    if (!sha256_file(jpath, actual, NULL)) {
        return false;
    }
    char actual_hex[65];
    sha256_to_hex(actual, actual_hex);
    return strcmp(expected_hex, actual_hex) == 0;
}

static bool pack_is_installed(const char *id, size_t *size_out)
{
    char jpath[STORE_PATH_LEN];
    pack_paths(id, jpath, NULL);
    struct stat st;
    if (stat(jpath, &st) == 0) {
        if (size_out) {
            *size_out = (size_t)st.st_size;
        }
        return true;
    }
    return false;
}

int store_svc_list_packs(store_pack_t *out, int max_count)
{
    int count = 0;
    int nb = (int)(sizeof(builtin_packs) / sizeof(builtin_packs[0]));
    for (int i = 0; i < nb && count < max_count; i++) {
        store_pack_t *p = &out[count++];
        memset(p, 0, sizeof(*p));
        strlcpy(p->id, builtin_packs[i].id, sizeof(p->id));
        strlcpy(p->name, builtin_packs[i].name, sizeof(p->name));
        strlcpy(p->kind, builtin_packs[i].kind, sizeof(p->kind));
        p->color = builtin_packs[i].color;
        p->size_bytes = strlen(builtin_packs[i].payload);
        p->installed = pack_is_installed(p->id, &p->size_bytes);
        p->hash_ok = p->installed && store_svc_verify_pack(p->id);
    }

    // Also discover any custom JSON packs on MicroSD (/sdcard/anna/packs/*.json)
    if (sd_svc_is_mounted() && count < max_count && sd_svc_io_begin()) {
        DIR *dir = opendir(SD_PACKS_DIR);
        if (dir) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != NULL && count < max_count) {
                if (!has_ext(ent->d_name, ".json")) {
                    continue;
                }
                char id[STORE_ID_LEN] = { 0 };
                size_t stem = strlen(ent->d_name) - 5;
                if (stem == 0 || stem >= sizeof(id)) {
                    continue;
                }
                memcpy(id, ent->d_name, stem);
                bool dup = false;
                for (int j = 0; j < count; j++) {
                    if (strcmp(out[j].id, id) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
                char sd_file[STORE_PATH_LEN];
                snprintf(sd_file, sizeof(sd_file), SD_PACKS_DIR "/%s", ent->d_name);
                struct stat st;
                size_t sz = (stat(sd_file, &st) == 0) ? (size_t)st.st_size : 0;

                store_pack_t *p = &out[count++];
                memset(p, 0, sizeof(*p));
                strlcpy(p->id, id, sizeof(p->id));
                strlcpy(p->name, id, sizeof(p->name));
                strlcpy(p->kind, "deck", sizeof(p->kind));
                p->color = 0xB8643C;
                p->size_bytes = sz;
                p->on_sd = true;
                p->installed = pack_is_installed(p->id, NULL);
                p->hash_ok = p->installed && store_svc_verify_pack(p->id);
            }
            closedir(dir);
        }
        sd_svc_io_end();
    }
    return count;
}

static char *load_sd_pack(const char *id, size_t *out_len)
{
    if (!sd_svc_is_mounted() || !sd_svc_io_begin()) {
        return NULL;
    }
    char path[STORE_PATH_LEN];
    snprintf(path, sizeof(path), SD_PACKS_DIR "/%s.json", id);
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    long len = 0;
    if (f) {
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0 && len <= 32 * 1024) {
            buf = heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM);
            if (buf && fread(buf, 1, (size_t)len, f) != (size_t)len) {
                free(buf);
                buf = NULL;
            }
        }
        fclose(f);
    }
    sd_svc_io_end();
    if (buf && out_len) {
        *out_len = (size_t)len;
    }
    return buf;
}

static int last_added_profiles;

int store_svc_last_added(void)
{
    return last_added_profiles;
}

static char *read_file_psram(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = NULL;
    if (len > 0 && len <= 48 * 1024) {
        buf = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM);
        if (buf) {
            size_t got = fread(buf, 1, (size_t)len, f);
            buf[got] = '\0';
        }
    }
    fclose(f);
    return buf;
}

static int count_json_profiles(const char *json_text)
{
    cJSON *root = cJSON_Parse(json_text);
    if (!root) {
        return 0;
    }
    const cJSON *arr = cJSON_GetObjectItem(root, "profiles");
    int n = cJSON_IsArray(arr) ? cJSON_GetArraySize(arr) : 0;
    cJSON_Delete(root);
    return n;
}

static int count_installed_pack_profiles(const char *exclude_id)
{
    int total = 0;
    DIR *dir = opendir(PACKS_DIR);
    if (!dir) {
        return 0;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!has_ext(ent->d_name, ".json")) {
            continue;
        }
        if (exclude_id) {
            size_t idlen = strlen(exclude_id);
            if (strncmp(ent->d_name, exclude_id, idlen) == 0 && strcmp(ent->d_name + idlen, ".json") == 0) {
                continue;
            }
        }
        char path[STORE_PATH_LEN];
        snprintf(path, sizeof(path), PACKS_DIR "/%s", ent->d_name);
        char *buf = read_file_psram(path);
        if (buf) {
            total += count_json_profiles(buf);
            free(buf);
        }
    }
    closedir(dir);
    return total;
}

// Merge pack profiles into /user/deck.json (preserving all existing user profiles)
static esp_err_t merge_pack_into_deck(const char *id, const char *pack_json, int *out_added)
{
    cJSON *p_root = cJSON_Parse(pack_json);
    if (!p_root) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *p_arr = cJSON_GetObjectItem(p_root, "profiles");
    int add_n = cJSON_IsArray(p_arr) ? cJSON_GetArraySize(p_arr) : 0;
    if (add_n <= 0) {
        cJSON_Delete(p_root);
        return ESP_ERR_INVALID_ARG;
    }

    char *cur_text = read_file_psram(DECK_ACTIVE_PATH);
    if (!cur_text) {
        // No custom /user/deck.json yet: deck_profiles_load() merges built-in defaults + /user/packs/*.json
        int existing = DECK_DEFAULT_SLOTS + count_installed_pack_profiles(id);
        cJSON_Delete(p_root);
        if (existing + add_n > DECK_MAX_SLOTS) {
            return ESP_ERR_NO_MEM;
        }
        *out_added = add_n;
        return ESP_OK;
    }

    cJSON *d_root = cJSON_Parse(cur_text);
    free(cur_text);
    cJSON *d_arr = d_root ? cJSON_GetObjectItem(d_root, "profiles") : NULL;
    if (!cJSON_IsArray(d_arr)) {
        cJSON_Delete(d_root);
        cJSON_Delete(p_root);
        return ESP_FAIL;
    }

    // Remove any previous copy of this same pack id first
    for (int i = cJSON_GetArraySize(d_arr) - 1; i >= 0; i--) {
        cJSON *it = cJSON_GetArrayItem(d_arr, i);
        cJSON *jpk = cJSON_GetObjectItem(it, "pack");
        if (cJSON_IsString(jpk) && strcmp(jpk->valuestring, id) == 0) {
            cJSON_DeleteItemFromArray(d_arr, i);
        }
    }

    int cur_n = cJSON_GetArraySize(d_arr);
    if (cur_n + add_n > DECK_MAX_SLOTS) {
        cJSON_Delete(d_root);
        cJSON_Delete(p_root);
        return ESP_ERR_NO_MEM;
    }

    cJSON *item;
    cJSON_ArrayForEach(item, p_arr) {
        cJSON *dup = cJSON_Duplicate(item, true);
        if (dup) {
            cJSON_DeleteItemFromObject(dup, "pack");
            cJSON_AddStringToObject(dup, "pack", id);
            cJSON_AddItemToArray(d_arr, dup);
        }
    }
    char *out_text = cJSON_PrintUnformatted(d_root);
    cJSON_Delete(d_root);
    cJSON_Delete(p_root);
    if (!out_text) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = storage_write_atomic(DECK_ACTIVE_PATH, out_text, strlen(out_text));
    free(out_text);
    if (err == ESP_OK) {
        *out_added = add_n;
    }
    return err;
}

static void remove_pack_from_deck(const char *id)
{
    char *cur_text = read_file_psram(DECK_ACTIVE_PATH);
    if (!cur_text) {
        return;
    }
    cJSON *d_root = cJSON_Parse(cur_text);
    free(cur_text);
    cJSON *d_arr = d_root ? cJSON_GetObjectItem(d_root, "profiles") : NULL;
    if (!cJSON_IsArray(d_arr)) {
        cJSON_Delete(d_root);
        return;
    }
    bool changed = false;
    for (int i = cJSON_GetArraySize(d_arr) - 1; i >= 0; i--) {
        cJSON *it = cJSON_GetArrayItem(d_arr, i);
        cJSON *jpk = cJSON_GetObjectItem(it, "pack");
        if (cJSON_IsString(jpk) && strcmp(jpk->valuestring, id) == 0) {
            cJSON_DeleteItemFromArray(d_arr, i);
            changed = true;
        }
    }
    if (changed) {
        if (cJSON_GetArraySize(d_arr) == 0) {
            unlink(DECK_ACTIVE_PATH);
        } else {
            char *out_text = cJSON_PrintUnformatted(d_root);
            if (out_text) {
                storage_write_atomic(DECK_ACTIVE_PATH, out_text, strlen(out_text));
                free(out_text);
            }
        }
    }
    cJSON_Delete(d_root);
}

esp_err_t store_svc_install_pack(const char *id)
{
    if (!id_valid(id)) {
        return ESP_ERR_INVALID_ARG;
    }
    const void *data = NULL;
    size_t len = 0;
    char *sd_buf = NULL;

    int nb = (int)(sizeof(builtin_packs) / sizeof(builtin_packs[0]));
    for (int i = 0; i < nb; i++) {
        if (strcmp(builtin_packs[i].id, id) == 0) {
            data = builtin_packs[i].payload;
            len = strlen(builtin_packs[i].payload);
            break;
        }
    }
    if (!data) {
        sd_buf = load_sd_pack(id, &len);
        data = sd_buf;
    }
    if (!data || len == 0) {
        return ESP_ERR_NOT_FOUND;
    }

    mkdir(PACKS_DIR, 0755);
    int added = 0;
    esp_err_t err = merge_pack_into_deck(id, (const char *)data, &added);
    if (err != ESP_OK) {
        free(sd_buf);
        return err;
    }

    uint8_t digest[32];
    sha256_bytes(data, len, digest);
    char hex[65];
    sha256_to_hex(digest, hex);

    char jpath[STORE_PATH_LEN], spath[STORE_PATH_LEN];
    pack_paths(id, jpath, spath);
    err = write_verified_atomic(jpath, data, len, digest);
    if (err == ESP_OK) {
        uint8_t sha_digest[32];
        sha256_bytes(hex, 64, sha_digest);
        err = write_verified_atomic(spath, hex, 64, sha_digest);
    }
    if (err != ESP_OK) {
        remove_pack_from_deck(id);
    }
    free(sd_buf);

    if (err == ESP_OK) {
        last_added_profiles = added;
        ESP_LOGI(TAG, "installed pack '%s' (+%d profile(s), %u B, sha256 %.12s...)",
                 id, added, (unsigned)len, hex);
        hub_events_post(HUB_EVT_STORE_CHANGED, 0);
    }
    return err;
}

esp_err_t store_svc_delete_pack(const char *id)
{
    if (!id_valid(id)) {
        return ESP_ERR_INVALID_ARG;
    }
    char jpath[STORE_PATH_LEN], spath[STORE_PATH_LEN];
    pack_paths(id, jpath, spath);
    unlink(jpath);
    unlink(spath);
    remove_pack_from_deck(id);
    ESP_LOGI(TAG, "deleted pack '%s'", id);
    hub_events_post(HUB_EVT_STORE_CHANGED, 0);
    return ESP_OK;
}

/* ---------- Tier 2: Signed Firmware Editions (.aota on MicroSD) ---------- */

int store_svc_list_editions(store_edition_t *out, int max_count)
{
    if (!sd_svc_is_mounted() || max_count <= 0 || !sd_svc_io_begin()) {
        return 0;
    }
    int count = 0;
    DIR *dir = opendir(SD_FIRMWARE_DIR);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && count < max_count) {
            if (!has_ext(ent->d_name, ".aota")) {
                continue;
            }
            store_edition_t *e = &out[count++];
            memset(e, 0, sizeof(*e));
            strlcpy(e->name, ent->d_name, sizeof(e->name));
            snprintf(e->path, sizeof(e->path), SD_FIRMWARE_DIR "/%s", ent->d_name);
            struct stat st;
            e->size_bytes = (stat(e->path, &st) == 0) ? (size_t)st.st_size : 0;
        }
        closedir(dir);
    }
    sd_svc_io_end();
    return count;
}

esp_err_t store_svc_install_edition(const char *path)
{
    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return ota_svc_install_file(path);
}

/* ---------- Init & console ---------- */

esp_err_t store_svc_init(void)
{
    hidden_load();
    mkdir(PACKS_DIR, 0755);
    return ESP_OK;
}

static void cmd_store(const char *args)
{
    char sub[16] = { 0 }, arg[32] = { 0 };
    int n = sscanf(args, "%15s %31[^\r\n]", sub, arg);
    if (n < 1 || strcasecmp(sub, "list") == 0) {
        store_pack_t packs[STORE_MAX_PACKS];
        int cnt = store_svc_list_packs(packs, STORE_MAX_PACKS);
        for (int i = 0; i < cnt; i++) {
            printf("pack %-12s %-18s %5u B installed=%d sha_ok=%d\n",
                   packs[i].id, packs[i].name, (unsigned)packs[i].size_bytes,
                   packs[i].installed, packs[i].hash_ok);
        }
        printf("hidden apps: %s\n", hidden_apps[0] ? hidden_apps : "(none)");
    } else if (strcasecmp(sub, "install") == 0 && n == 2) {
        printf("install %s: %s\n", arg, esp_err_to_name(store_svc_install_pack(arg)));
    } else if (strcasecmp(sub, "delete") == 0 && n == 2) {
        printf("delete %s: %s\n", arg, esp_err_to_name(store_svc_delete_pack(arg)));
    } else if (strcasecmp(sub, "verify") == 0 && n == 2) {
        printf("verify %s: %s\n", arg, store_svc_verify_pack(arg) ? "OK" : "FAIL");
    } else if (strcasecmp(sub, "hide") == 0 && n == 2) {
        printf("hide %s: %s\n", arg, esp_err_to_name(store_svc_set_app_hidden(arg, true)));
    } else if (strcasecmp(sub, "show") == 0 && n == 2) {
        printf("show %s: %s\n", arg, esp_err_to_name(store_svc_set_app_hidden(arg, false)));
    } else {
        printf("usage: store list | install <id> | delete <id> | verify <id> | hide <app> | show <app>\n");
    }
}

void store_svc_register_console(void)
{
    hub_cmd_register("store", cmd_store);
}
