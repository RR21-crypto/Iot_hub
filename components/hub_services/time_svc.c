/*
 * Time service. See time_svc.h.
 */
#include <stdlib.h>
#include <sys/time.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "hub_config.h"
#include "hub_events.h"
#include "nvs.h"
#include "rtc/rtc_time.h"
#include "services/time_svc.h"

static const char *TAG = "time_svc";

#define NVS_NS          "time"
#define NVS_KEY_LAST    "last"
#define SAVE_EVERY_S    3600

static pcf85063_handle_t rtc_dev;
static bool sntp_started;
static time_t last_saved;

static void on_wifi_up(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    time_svc_sync_start();
}

esp_err_t time_svc_init(pcf85063_handle_t rtc)
{
    setenv("TZ", APP_TIMEZONE, 1);
    tzset();

    if (hub_events_init() == ESP_OK) {
        esp_event_handler_register(HUB_EVENTS, HUB_EVT_WIFI_UP, on_wifi_up, NULL);
    }

    rtc_dev = rtc;
    if (!rtc_dev) {
        return ESP_ERR_NOT_FOUND;
    }
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        int64_t v = 0;
        nvs_get_i64(nvs, NVS_KEY_LAST, &v);
        last_saved = (time_t)v;
        nvs_close(nvs);
    }
    return rtc_time_fix_if_invalid(rtc_dev, last_saved);
}

bool time_svc_now(struct tm *now)
{
    return rtc_dev && pcf85063_get_time(rtc_dev, now) == ESP_OK;
}

void time_svc_remember(const struct tm *now)
{
    struct tm copy = *now;
    time_t t = mktime(&copy);
    if (t >= last_saved && t - last_saved < SAVE_EVERY_S) {
        return;
    }
    last_saved = t;
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_set_i64(nvs, NVS_KEY_LAST, t) == ESP_OK) {
            nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
}

// Runs in the network task when NTP has set the system clock (UTC)
static void sntp_synced(struct timeval *tv)
{
    struct tm local;
    localtime_r(&tv->tv_sec, &local);   // UTC -> APP_TIMEZONE
    if (rtc_dev && pcf85063_set_time(rtc_dev, &local) == ESP_OK) {
        ESP_LOGI(TAG, "RTC set from NTP: %04d-%02d-%02d %02d:%02d:%02d", local.tm_year + 1900,
                 local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    }
    hub_events_post(HUB_EVT_TIME_SYNCED, 0);
}

void time_svc_sync_start(void)
{
    if (sntp_started) {
        esp_netif_sntp_start();     // WiFi came back: sync again
        return;
    }
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(3, ESP_SNTP_SERVER_LIST(APP_NTP_SERVERS));
    cfg.sync_cb = sntp_synced;
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        sntp_started = true;
        ESP_LOGI(TAG, "NTP sync started");
    }
}
