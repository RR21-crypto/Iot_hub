/*
 * Keeping the RTC time sensible.
 */
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "rtc/rtc_time.h"

static const char *TAG = "rtc_time";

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

// From the app description, which is new in every release build: "Mmm dd yyyy" and "hh:mm:ss".
// __DATE__ here would be the time this one file was compiled, maybe weeks ago.
static time_t build_epoch_utc(void)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = { 0 };
    const esp_app_desc_t *app = esp_app_get_description();

    struct tm t = { 0 };
    sscanf(app->date, "%3s %d %d", mon, &t.tm_mday, &t.tm_year);
    sscanf(app->time, "%d:%d:%d", &t.tm_hour, &t.tm_min, &t.tm_sec);
    const char *p = strstr(months, mon);
    t.tm_mon = p ? (int)((p - months) / 3) : 0;
    t.tm_year -= 1900;
    return utc_tm_to_epoch(&t);
}

esp_err_t rtc_time_fix_if_invalid(pcf85063_handle_t rtc, time_t last_known)
{
    bool valid;
    ESP_RETURN_ON_ERROR(pcf85063_is_time_valid(rtc, &valid), TAG, "read RTC status failed");
    if (valid) {
        return ESP_OK;
    }

    time_t epoch = build_epoch_utc();
    if (last_known > epoch) {
        epoch = last_known;
    }
    struct tm utc;
    gmtime_r(&epoch, &utc);
    ESP_RETURN_ON_ERROR(pcf85063_set_time(rtc, &utc), TAG, "set RTC failed");
    ESP_LOGW(TAG, "RTC lost power, going on from %04d-%02d-%02d %02d:%02d UTC until the next NTP sync",
             utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min);
    return ESP_OK;
}
