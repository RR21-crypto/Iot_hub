/*
 * Time service. See time_svc.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/lock.h>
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
#define NVS_KEY_TZ_AUTO "tz_auto"
#define NVS_KEY_TZ_MIN  "tz_min"
#define NVS_KEY_RTC_UTC "rtc_utc"
#define DEFAULT_TZ_MIN  420         // GMT+7
#define MIN_TZ_MIN      (-12 * 60)
#define MAX_TZ_MIN      (14 * 60)
#define SAVE_EVERY_S    3600

static pcf85063_handle_t rtc_dev;
static bool sntp_started;
static bool time_valid;
static time_t last_saved;
static bool tz_auto = true;
static int tz_min = DEFAULT_TZ_MIN;
static bool rtc_utc_flag;
static _lock_t tz_lock;

static time_t utc_tm_to_epoch(const struct tm *t)
{
    int y = t->tm_year + 1900;
    int m = t->tm_mon + 1;
    int d = t->tm_mday;
    y -= (m <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return (time_t)(days * 86400LL + t->tm_hour * 3600LL + t->tm_min * 60LL + t->tm_sec);
}

static void apply_tz_locked(int m)
{
    // POSIX TZ sign is inverted: GMT+7 is "<GMT>-07:00"
    char tz[24];
    int a = abs(m);
    snprintf(tz, sizeof(tz), "<GMT>%c%02d:%02d", m >= 0 ? '-' : '+', a / 60, a % 60);
    setenv("TZ", tz, 1);
    tzset();
}

static void save_zone_nvs(bool automatic, int minutes)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_u8(nvs, NVS_KEY_TZ_AUTO, automatic ? 1 : 0);
        nvs_set_i16(nvs, NVS_KEY_TZ_MIN, (int16_t)minutes);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

static void mark_rtc_utc_nvs(void)
{
    if (rtc_utc_flag) {
        return;
    }
    rtc_utc_flag = true;
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_u8(nvs, NVS_KEY_RTC_UTC, 1);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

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
    uint8_t saved_auto = 1;
    int16_t saved_min = DEFAULT_TZ_MIN;
    uint8_t saved_utc = 0;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        int64_t v = 0;
        nvs_get_i64(nvs, NVS_KEY_LAST, &v);
        last_saved = (time_t)v;
        nvs_get_u8(nvs, NVS_KEY_TZ_AUTO, &saved_auto);
        nvs_get_i16(nvs, NVS_KEY_TZ_MIN, &saved_min);
        nvs_get_u8(nvs, NVS_KEY_RTC_UTC, &saved_utc);
        nvs_close(nvs);
    }
    if (saved_min < MIN_TZ_MIN || saved_min > MAX_TZ_MIN) {
        saved_min = DEFAULT_TZ_MIN;
    }
    tz_auto = (saved_auto != 0);
    tz_min = saved_min;
    rtc_utc_flag = (saved_utc != 0);

    _lock_acquire(&tz_lock);
    apply_tz_locked(tz_min);
    _lock_release(&tz_lock);

    if (hub_events_init() == ESP_OK) {
        esp_event_handler_register(HUB_EVENTS, HUB_EVT_WIFI_UP, on_wifi_up, NULL);
    }

    rtc_dev = rtc;
    if (!rtc_dev) {
        return ESP_ERR_NOT_FOUND;
    }

    bool valid = false;
    esp_err_t err = pcf85063_is_time_valid(rtc_dev, &valid);
    if (err != ESP_OK) {
        return err;
    }
    if (!valid) {
        err = rtc_time_fix_if_invalid(rtc_dev, last_saved);
        if (err != ESP_OK) {
            return err;
        }
        mark_rtc_utc_nvs();
    } else if (!rtc_utc_flag) {
        // One-time migration: previous firmware stored local GMT+7 in the RTC; shift to UTC
        struct tm old_t;
        if (pcf85063_get_time(rtc_dev, &old_t) == ESP_OK) {
            time_t epoch = utc_tm_to_epoch(&old_t) - (DEFAULT_TZ_MIN * 60);
            struct tm utc;
            gmtime_r(&epoch, &utc);
            if (pcf85063_set_time(rtc_dev, &utc) == ESP_OK) {
                mark_rtc_utc_nvs();
                ESP_LOGI(TAG, "migrated RTC from GMT+7 to UTC: %04d-%02d-%02d %02d:%02d:%02d",
                         utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                         utc.tm_hour, utc.tm_min, utc.tm_sec);
            }
        }
    }

    struct tm utc_now;
    if (pcf85063_get_time(rtc_dev, &utc_now) == ESP_OK) {
        struct timeval tv = { .tv_sec = utc_tm_to_epoch(&utc_now), .tv_usec = 0 };
        settimeofday(&tv, NULL);
        time_valid = true;
    }
    return ESP_OK;
}

bool time_svc_now(struct tm *now)
{
    if (!now || !time_valid) {
        return false;
    }
    _lock_acquire(&tz_lock);
    time_t t = time(NULL);
    localtime_r(&t, now);
    _lock_release(&tz_lock);
    return true;
}

void time_svc_remember(const struct tm *now)
{
    (void)now;
    if (!time_valid) {
        return;
    }
    time_t t = time(NULL);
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

void time_svc_set_zone(bool automatic, int minutes)
{
    if (minutes < MIN_TZ_MIN) {
        minutes = MIN_TZ_MIN;
    } else if (minutes > MAX_TZ_MIN) {
        minutes = MAX_TZ_MIN;
    }
    _lock_acquire(&tz_lock);
    tz_auto = automatic;
    tz_min = minutes;
    apply_tz_locked(tz_min);
    _lock_release(&tz_lock);

    save_zone_nvs(automatic, minutes);
    char label[20];
    time_svc_format_offset(minutes, label, sizeof(label));
    ESP_LOGI(TAG, "time zone set: %s (%s)", label, automatic ? "auto" : "manual");
    hub_events_post(HUB_EVT_TIME_SYNCED, 0);
}

void time_svc_get_zone(bool *automatic, int *minutes)
{
    _lock_acquire(&tz_lock);
    if (automatic) {
        *automatic = tz_auto;
    }
    if (minutes) {
        *minutes = tz_min;
    }
    _lock_release(&tz_lock);
}

void time_svc_apply_auto_zone(int minutes)
{
    if (minutes < MIN_TZ_MIN || minutes > MAX_TZ_MIN) {
        return;
    }
    _lock_acquire(&tz_lock);
    bool should_apply = tz_auto && (minutes != tz_min);
    if (should_apply) {
        tz_min = minutes;
        apply_tz_locked(tz_min);
    }
    _lock_release(&tz_lock);
    if (should_apply) {
        save_zone_nvs(true, minutes);
        char label[20];
        time_svc_format_offset(minutes, label, sizeof(label));
        ESP_LOGI(TAG, "auto time zone updated from Weather: %s", label);
        hub_events_post(HUB_EVT_TIME_SYNCED, 0);
    }
}

void time_svc_format_offset(int minutes, char *buf, size_t len)
{
    int a = abs(minutes);
    char sign = minutes >= 0 ? '+' : '-';
    if (a % 60 == 0) {
        snprintf(buf, len, "GMT%c%d", sign, a / 60);
    } else {
        snprintf(buf, len, "GMT%c%d:%02d", sign, a / 60, a % 60);
    }
}

// Runs in the network task when NTP has set the system clock (UTC)
static void sntp_synced(struct timeval *tv)
{
    time_valid = true;
    struct tm utc;
    gmtime_r(&tv->tv_sec, &utc);
    if (rtc_dev && pcf85063_set_time(rtc_dev, &utc) == ESP_OK) {
        ESP_LOGI(TAG, "RTC set from NTP (UTC): %04d-%02d-%02d %02d:%02d:%02d", utc.tm_year + 1900,
                 utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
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
