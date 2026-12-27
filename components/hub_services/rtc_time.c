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

// From the app description, which is new in every release build: "Mmm dd yyyy" and "hh:mm:ss".
// __DATE__ here would be the time this one file was compiled, maybe weeks ago.
static void build_time(struct tm *t)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4];
    const esp_app_desc_t *app = esp_app_get_description();

    *t = (struct tm) { 0 };
    sscanf(app->date, "%3s %d %d", mon, &t->tm_mday, &t->tm_year);
    sscanf(app->time, "%d:%d:%d", &t->tm_hour, &t->tm_min, &t->tm_sec);
    t->tm_mon = (strstr(months, mon) - months) / 3;
    t->tm_year -= 1900;
    mktime(t);      // fills in tm_wday
}

esp_err_t rtc_time_fix_if_invalid(pcf85063_handle_t rtc, time_t last_known)
{
    bool valid;
    ESP_RETURN_ON_ERROR(pcf85063_is_time_valid(rtc, &valid), TAG, "read RTC status failed");
    if (valid) {
        return ESP_OK;
    }

    struct tm t;
    build_time(&t);
    if (last_known > mktime(&t)) {
        localtime_r(&last_known, &t);
    }
    ESP_RETURN_ON_ERROR(pcf85063_set_time(rtc, &t), TAG, "set RTC failed");
    ESP_LOGW(TAG, "RTC lost power, going on from %04d-%02d-%02d %02d:%02d until the next NTP sync", t.tm_year + 1900,
             t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
    return ESP_OK;
}
