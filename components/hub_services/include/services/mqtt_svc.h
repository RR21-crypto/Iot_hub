/*
 * MQTT client service for Stream Deck IoT controls and live PC telemetry.
 * Broker URI, optional credentials and enable switch are persisted in NVS ("mqtt").
 * Connects automatically when enabled and WiFi is up; frees the client when disabled or WiFi drops.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define MQTT_URI_LEN        96
#define MQTT_CRED_LEN       40
#define MQTT_TOPIC_LEN      64
#define MQTT_VALUE_LEN      32
#define MQTT_MAX_TOPICS     36
#define MQTT_CPU_HIST_LEN   12

#define MQTT_PC_STATS_TOPIC "anna/pc/stats"

typedef struct {
    bool enabled;
    bool connected;
    char uri[MQTT_URI_LEN];
    char user[MQTT_CRED_LEN];
} mqtt_svc_status_t;

typedef struct {
    bool valid;
    int cpu;                            // 0..100 %
    int ram;                            // 0..100 %
    int temp;                           // deg C
    uint8_t cpu_hist[MQTT_CPU_HIST_LEN];
    int hist_count;
} mqtt_pc_stats_t;

esp_err_t mqtt_svc_init(void);

void mqtt_svc_get_status(mqtt_svc_status_t *out);

esp_err_t mqtt_svc_set_config(const char *uri, const char *user, const char *pass, bool enabled);

esp_err_t mqtt_svc_set_enabled(bool enabled);

/**
 * @brief Register a state topic to subscribe to and track (idempotent)
 */
void mqtt_svc_watch_topic(const char *topic);

/**
 * @brief Clear watched topics before re-registering current profiles
 */
void mqtt_svc_clear_topics(void);

/**
 * @brief Read last received payload for a watched topic (returns false if none yet)
 */
bool mqtt_svc_get_topic_state(const char *topic, char *buf, size_t len);

/**
 * @brief Publish a command payload (non-blocking)
 */
esp_err_t mqtt_svc_publish(const char *topic, const char *payload, bool retain);

void mqtt_svc_get_pc_stats(mqtt_pc_stats_t *out);

void mqtt_svc_register_console(void);
