/*
 * MQTT client service (espressif/mqtt). See mqtt_svc.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/lock.h>
#include "cJSON.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "hub_cmd.h"
#include "hub_events.h"
#include "services/wifi_svc.h"
#include "services/mqtt_svc.h"

static const char *TAG = "mqtt_svc";

#define NVS_NS          "mqtt"
#define NVS_KEY_URI     "uri"
#define NVS_KEY_USER    "user"
#define NVS_KEY_PASS    "pass"
#define NVS_KEY_EN      "en"

typedef struct {
    char topic[MQTT_TOPIC_LEN];
    char value[MQTT_VALUE_LEN];
    bool has_value;
} watched_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static _lock_t api_lock;
static esp_mqtt_client_handle_t client;
static bool enabled;
static bool connected;
static bool wifi_up;
static char broker_uri[MQTT_URI_LEN];
static char broker_user[MQTT_CRED_LEN];
static char broker_pass[MQTT_CRED_LEN];

static watched_t *watched;              // PSRAM-allocated table
static int watched_count;
static mqtt_pc_stats_t pc_stats;
static int64_t pc_stats_us;

#define PC_STATS_STALE_US   (30LL * 1000000)

static bool ensure_watched(void)
{
    if (!watched) {
        watched = heap_caps_calloc(MQTT_MAX_TOPICS, sizeof(watched_t), MALLOC_CAP_SPIRAM);
    }
    return watched != NULL;
}

static void record_pc_stats(int cpu, int ram, int temp)
{
    cpu = cpu < 0 ? 0 : cpu > 100 ? 100 : cpu;
    ram = ram < 0 ? 0 : ram > 100 ? 100 : ram;
    temp = temp < 0 ? 0 : temp > 150 ? 150 : temp;
    portENTER_CRITICAL(&lock);
    pc_stats.valid = true;
    pc_stats.cpu = cpu;
    pc_stats.ram = ram;
    pc_stats.temp = temp;
    pc_stats_us = esp_timer_get_time();
    if (pc_stats.hist_count < MQTT_CPU_HIST_LEN) {
        pc_stats.cpu_hist[pc_stats.hist_count++] = (uint8_t)cpu;
    } else {
        memmove(&pc_stats.cpu_hist[0], &pc_stats.cpu_hist[1], MQTT_CPU_HIST_LEN - 1);
        pc_stats.cpu_hist[MQTT_CPU_HIST_LEN - 1] = (uint8_t)cpu;
    }
    portEXIT_CRITICAL(&lock);
    hub_events_post(HUB_EVT_MQTT_MESSAGE, 0);
}

static void handle_message(const char *topic, int topic_len, const char *data, int data_len)
{
    if (topic_len <= 0 || topic_len >= MQTT_TOPIC_LEN) {
        return;
    }
    char tbuf[MQTT_TOPIC_LEN];
    memcpy(tbuf, topic, (size_t)topic_len);
    tbuf[topic_len] = '\0';

    char dbuf[128];
    int n = data_len < (int)sizeof(dbuf) - 1 ? data_len : (int)sizeof(dbuf) - 1;
    if (n < 0) {
        n = 0;
    }
    memcpy(dbuf, data, (size_t)n);
    dbuf[n] = '\0';

    if (strcmp(tbuf, MQTT_PC_STATS_TOPIC) == 0) {
        cJSON *root = cJSON_Parse(dbuf);
        if (root) {
            cJSON *jc = cJSON_GetObjectItem(root, "cpu");
            cJSON *jr = cJSON_GetObjectItem(root, "ram");
            cJSON *jt = cJSON_GetObjectItem(root, "temp");
            if (cJSON_IsNumber(jc) && cJSON_IsNumber(jr)) {
                record_pc_stats(jc->valueint, jr->valueint, cJSON_IsNumber(jt) ? jt->valueint : 0);
            }
            cJSON_Delete(root);
        }
        return;
    }

    bool matched = false;
    portENTER_CRITICAL(&lock);
    for (int i = 0; watched && i < watched_count; i++) {
        if (strcmp(watched[i].topic, tbuf) == 0) {
            strlcpy(watched[i].value, dbuf, sizeof(watched[i].value));
            watched[i].has_value = true;
            matched = true;
            break;
        }
    }
    portEXIT_CRITICAL(&lock);
    if (matched) {
        hub_events_post(HUB_EVT_MQTT_MESSAGE, 0);
    }
}

static void subscribe_all(esp_mqtt_client_handle_t c)
{
    esp_mqtt_client_subscribe_single(c, MQTT_PC_STATS_TOPIC, 0);
    char (*topics)[MQTT_TOPIC_LEN] = heap_caps_malloc(MQTT_MAX_TOPICS * MQTT_TOPIC_LEN, MALLOC_CAP_SPIRAM);
    if (!topics) {
        return;
    }
    int count = 0;
    portENTER_CRITICAL(&lock);
    if (watched) {
        count = watched_count;
        for (int i = 0; i < count; i++) {
            strlcpy(topics[i], watched[i].topic, MQTT_TOPIC_LEN);
        }
    }
    portEXIT_CRITICAL(&lock);
    for (int i = 0; i < count; i++) {
        esp_mqtt_client_subscribe_single(c, topics[i], 0);
    }
    free(topics);
}

static void mqtt_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t ev = event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", broker_uri);
        portENTER_CRITICAL(&lock);
        connected = true;
        portEXIT_CRITICAL(&lock);
        subscribe_all(ev->client);
        hub_events_post(HUB_EVT_MQTT_CHANGED, 1);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "disconnected");
        portENTER_CRITICAL(&lock);
        connected = false;
        portEXIT_CRITICAL(&lock);
        hub_events_post(HUB_EVT_MQTT_CHANGED, 0);
        break;
    case MQTT_EVENT_DATA:
        if (ev->current_data_offset == 0) {
            handle_message(ev->topic, ev->topic_len, ev->data, ev->data_len);
        }
        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGW(TAG, "client error");
        break;
    default:
        break;
    }
}

static void client_stop_locked(void)
{
    if (client) {
        esp_mqtt_client_stop(client);
        esp_mqtt_client_destroy(client);
        client = NULL;
    }
    portENTER_CRITICAL(&lock);
    connected = false;
    portEXIT_CRITICAL(&lock);
    hub_events_post(HUB_EVT_MQTT_CHANGED, 0);
}

static void client_sync_locked(void)
{
    if (!enabled || !wifi_up || broker_uri[0] == '\0') {
        if (client) {
            client_stop_locked();
        }
        return;
    }
    if (client) {
        return;
    }
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = broker_uri,
        .credentials.username = broker_user[0] ? broker_user : NULL,
        .credentials.authentication.password = broker_pass[0] ? broker_pass : NULL,
        .buffer.size = 1024,
        .buffer.out_size = 1024,
        .task.stack_size = 4096,
        .task.priority = 3,
        .network.reconnect_timeout_ms = 5000,
    };
    client = esp_mqtt_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "failed to init client");
        return;
    }
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_err_t err = esp_mqtt_client_start(client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "failed to start client: %s", esp_err_to_name(err));
        esp_mqtt_client_destroy(client);
        client = NULL;
    }
}

static void on_hub_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    _lock_acquire(&api_lock);
    if (id == HUB_EVT_WIFI_UP) {
        wifi_up = true;
        client_sync_locked();
    } else if (id == HUB_EVT_WIFI_DOWN) {
        wifi_up = false;
        client_sync_locked();
    }
    _lock_release(&api_lock);
}

static void load_nvs(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    size_t len = sizeof(broker_uri);
    if (nvs_get_str(nvs, NVS_KEY_URI, broker_uri, &len) != ESP_OK) {
        broker_uri[0] = '\0';
    }
    len = sizeof(broker_user);
    if (nvs_get_str(nvs, NVS_KEY_USER, broker_user, &len) != ESP_OK) {
        broker_user[0] = '\0';
    }
    len = sizeof(broker_pass);
    if (nvs_get_str(nvs, NVS_KEY_PASS, broker_pass, &len) != ESP_OK) {
        broker_pass[0] = '\0';
    }
    uint8_t en = 0;
    if (nvs_get_u8(nvs, NVS_KEY_EN, &en) == ESP_OK) {
        enabled = en != 0;
    }
    nvs_close(nvs);
}

static esp_err_t save_nvs(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    nvs_set_str(nvs, NVS_KEY_URI, broker_uri);
    nvs_set_str(nvs, NVS_KEY_USER, broker_user);
    nvs_set_str(nvs, NVS_KEY_PASS, broker_pass);
    nvs_set_u8(nvs, NVS_KEY_EN, enabled ? 1 : 0);
    err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t mqtt_svc_init(void)
{
    load_nvs();
    wifi_svc_status_t ws;
    wifi_svc_get_status(&ws);
    wifi_up = (ws.state == WIFI_SVC_CONNECTED);
    ESP_ERROR_CHECK(esp_event_handler_register(HUB_EVENTS, HUB_EVT_WIFI_UP, on_hub_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(HUB_EVENTS, HUB_EVT_WIFI_DOWN, on_hub_event, NULL));
    _lock_acquire(&api_lock);
    client_sync_locked();
    _lock_release(&api_lock);
    return ESP_OK;
}

void mqtt_svc_get_status(mqtt_svc_status_t *out)
{
    portENTER_CRITICAL(&lock);
    out->enabled = enabled;
    out->connected = connected;
    strlcpy(out->uri, broker_uri, sizeof(out->uri));
    strlcpy(out->user, broker_user, sizeof(out->user));
    portEXIT_CRITICAL(&lock);
}

esp_err_t mqtt_svc_set_config(const char *uri, const char *user, const char *pass, bool en)
{
    if (uri && uri[0] && strncmp(uri, "mqtt://", 7) != 0 && strncmp(uri, "mqtts://", 8) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    _lock_acquire(&api_lock);
    client_stop_locked();
    portENTER_CRITICAL(&lock);
    strlcpy(broker_uri, uri ? uri : "", sizeof(broker_uri));
    if (user && user[0]) {
        strlcpy(broker_user, user, sizeof(broker_user));
    }
    if (pass && pass[0]) {
        strlcpy(broker_pass, pass, sizeof(broker_pass));
    }
    enabled = en;
    portEXIT_CRITICAL(&lock);
    esp_err_t err = save_nvs();
    client_sync_locked();
    _lock_release(&api_lock);
    return err;
}

esp_err_t mqtt_svc_set_enabled(bool en)
{
    _lock_acquire(&api_lock);
    enabled = en;
    esp_err_t err = save_nvs();
    client_sync_locked();
    _lock_release(&api_lock);
    return err;
}

void mqtt_svc_clear_topics(void)
{
    portENTER_CRITICAL(&lock);
    watched_count = 0;
    portEXIT_CRITICAL(&lock);
}

void mqtt_svc_watch_topic(const char *topic)
{
    if (!topic || !topic[0] || !ensure_watched()) {
        return;
    }
    bool added = false;
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < watched_count; i++) {
        if (strcmp(watched[i].topic, topic) == 0) {
            portEXIT_CRITICAL(&lock);
            return;
        }
    }
    if (watched_count < MQTT_MAX_TOPICS) {
        strlcpy(watched[watched_count].topic, topic, sizeof(watched[watched_count].topic));
        watched[watched_count].value[0] = '\0';
        watched[watched_count].has_value = false;
        watched_count++;
        added = true;
    }
    portEXIT_CRITICAL(&lock);
    if (added) {
        _lock_acquire(&api_lock);
        if (client && connected) {
            esp_mqtt_client_subscribe_single(client, topic, 0);
        }
        _lock_release(&api_lock);
    }
}

bool mqtt_svc_get_topic_state(const char *topic, char *buf, size_t len)
{
    bool ok = false;
    portENTER_CRITICAL(&lock);
    for (int i = 0; watched && i < watched_count; i++) {
        if (strcmp(watched[i].topic, topic) == 0 && watched[i].has_value) {
            strlcpy(buf, watched[i].value, len);
            ok = true;
            break;
        }
    }
    portEXIT_CRITICAL(&lock);
    return ok;
}

esp_err_t mqtt_svc_publish(const char *topic, const char *payload, bool retain)
{
    if (!topic || !payload) {
        return ESP_ERR_INVALID_ARG;
    }
    _lock_acquire(&api_lock);
    if (!client || !connected) {
        _lock_release(&api_lock);
        return ESP_ERR_INVALID_STATE;
    }
    int id = esp_mqtt_client_enqueue(client, topic, payload, 0, 0, retain ? 1 : 0, true);
    _lock_release(&api_lock);
    return id >= 0 ? ESP_OK : ESP_FAIL;
}

void mqtt_svc_get_pc_stats(mqtt_pc_stats_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = pc_stats;
    int64_t age = esp_timer_get_time() - pc_stats_us;
    portEXIT_CRITICAL(&lock);
    if (out->valid && age > PC_STATS_STALE_US) {
        out->valid = false;
    }
}

/* ---------- console ---------- */

static void cmd_mqtt(const char *args)
{
    char sub[16] = { 0 };
    if (sscanf(args, "%15s", sub) != 1 || strcasecmp(sub, "status") == 0) {
        mqtt_svc_status_t st;
        mqtt_svc_get_status(&st);
        printf("mqtt: enabled=%d connected=%d uri=%s\n", st.enabled, st.connected, st.uri[0] ? st.uri : "-");
        return;
    }
    const char *rest = args + strlen(sub);
    while (*rest == ' ') {
        rest++;
    }
    if (strcasecmp(sub, "on") == 0) {
        mqtt_svc_set_enabled(true);
        printf("mqtt enabled\n");
    } else if (strcasecmp(sub, "off") == 0) {
        mqtt_svc_set_enabled(false);
        printf("mqtt disabled\n");
    } else if (strcasecmp(sub, "set") == 0) {
        char uri[MQTT_URI_LEN] = { 0 }, user[MQTT_CRED_LEN] = { 0 }, pass[MQTT_CRED_LEN] = { 0 };
        int n = sscanf(rest, "%95s %39s %39s", uri, user, pass);
        if (n >= 1) {
            mqtt_svc_set_config(uri, n >= 2 ? user : "", n >= 3 ? pass : "", true);
            printf("mqtt set %s\n", uri);
        } else {
            printf("usage: mqtt set <mqtt://host:1883> [user] [pass]\n");
        }
    } else if (strcasecmp(sub, "pub") == 0) {
        char topic[MQTT_TOPIC_LEN] = { 0 }, val[64] = { 0 };
        if (sscanf(rest, "%63s %63[^\n]", topic, val) == 2) {
            printf("pub: %s\n", esp_err_to_name(mqtt_svc_publish(topic, val, false)));
        }
    } else if (strcasecmp(sub, "stats") == 0) {
        int cpu = 0, ram = 0, temp = 0;
        if (sscanf(rest, "%d %d %d", &cpu, &ram, &temp) >= 2) {
            record_pc_stats(cpu, ram, temp);
            printf("pc stats set: cpu=%d ram=%d temp=%d\n", cpu, ram, temp);
        }
    } else if (strcasecmp(sub, "sim") == 0) {
        char topic[MQTT_TOPIC_LEN] = { 0 }, val[MQTT_VALUE_LEN] = { 0 };
        if (sscanf(rest, "%63s %31[^\n]", topic, val) == 2) {
            handle_message(topic, (int)strlen(topic), val, (int)strlen(val));
            printf("sim %s = %s\n", topic, val);
        }
    }
}

void mqtt_svc_register_console(void)
{
    hub_cmd_register("mqtt", cmd_mqtt);
}
