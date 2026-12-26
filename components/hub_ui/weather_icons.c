/*
 * Weather icons: zlib streams embedded in the firmware (258 KB of pixels -> 15 KB of flash),
 * unpacked into PSRAM the first time an icon is shown. They travel with every OTA update.
 */
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "miniz.h"
#include "ui/weather_icons.h"

static const char *TAG = "weather_icons";

#define ICON_BYTES      (WEATHER_ICON_SIZE * WEATHER_ICON_SIZE * 4)

#define ICON_DECL(n)    extern const uint8_t n##_start[] asm("_binary_" #n "_z_start"); \
                        extern const uint8_t n##_end[] asm("_binary_" #n "_z_end");
#define ICON_ROW(n)     { n##_start, n##_end }

ICON_DECL(clear)
ICON_DECL(partly)
ICON_DECL(cloudy)
ICON_DECL(fog)
ICON_DECL(rain)
ICON_DECL(thunder)
ICON_DECL(snow)

static const struct {
    const uint8_t *start;
    const uint8_t *end;
} packed[] = {
    [WEATHER_ICON_CLEAR]   = ICON_ROW(clear),
    [WEATHER_ICON_PARTLY]  = ICON_ROW(partly),
    [WEATHER_ICON_CLOUDY]  = ICON_ROW(cloudy),
    [WEATHER_ICON_FOG]     = ICON_ROW(fog),
    [WEATHER_ICON_RAIN]    = ICON_ROW(rain),
    [WEATHER_ICON_THUNDER] = ICON_ROW(thunder),
    [WEATHER_ICON_SNOW]    = ICON_ROW(snow),
};
#define ICON_COUNT      (sizeof(packed) / sizeof(packed[0]))

static lv_image_dsc_t icons[ICON_COUNT];

static bool unpack(size_t i, uint8_t *out)
{
    // The decompressor state is ~11 KB: too big for a task stack
    tinfl_decompressor *d = heap_caps_malloc(sizeof(*d), MALLOC_CAP_SPIRAM);
    if (!d) {
        return false;
    }
    tinfl_init(d);
    size_t in_len = packed[i].end - packed[i].start;
    size_t out_len = ICON_BYTES;
    tinfl_status st = tinfl_decompress(d, packed[i].start, &in_len, out, out, &out_len,
                                       TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    free(d);
    return st == TINFL_STATUS_DONE && out_len == ICON_BYTES;
}

const lv_image_dsc_t *weather_icons_get(weather_icon_t icon)
{
    size_t i = (size_t)icon;
    if (i >= ICON_COUNT) {
        return NULL;
    }
    if (icons[i].data) {
        return &icons[i];
    }
    uint8_t *px = heap_caps_malloc(ICON_BYTES, MALLOC_CAP_SPIRAM);
    if (!px || !unpack(i, px)) {
        ESP_LOGE(TAG, "icon %u failed", (unsigned)i);
        free(px);
        return NULL;
    }
    icons[i] = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_ARGB8888,
            .w = WEATHER_ICON_SIZE,
            .h = WEATHER_ICON_SIZE,
            .stride = WEATHER_ICON_SIZE * 4,
        },
        .data_size = ICON_BYTES,
        .data = px,
    };
    return &icons[i];
}
