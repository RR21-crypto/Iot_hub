/*
 * Ridge look. See ridge.h. The pictures come from tools/make_ridge_assets.py.
 */
#include <math.h>
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "miniz.h"
#include "bsp/esp-bsp.h"
#include "ui/ridge.h"

static const char *TAG = "ridge";

#define N               480
#define SHADOW          22      // how far a shadow reaches, px
#define SHADOW_DROP     6
#define VEIL_DAWN       0.42f   // soft pages are lighter in dawn, darker in night, so text stays readable
#define VEIL_NIGHT      0.40f
#define SUN_X           0.5f    // direction to the light
#define SUN_Y           (-0.866f)

typedef struct {
    uint8_t *px;                // RGB888
    int size;
} layer_t;

struct ridge_page {
    uint8_t *out;               // RGB888, N x N
    layer_t near, blur;         // seen through the bent edge / through the middle of the glass
    int64_t t0;
    bool night;
};

static volatile bool night_look;

#define ASSET(look, name)                                                                   \
    extern const uint8_t look##_##name##_start[] asm("_binary_" #look "_" #name "_z_start");\
    extern const uint8_t look##_##name##_end[] asm("_binary_" #look "_" #name "_z_end");
ASSET(dawn, wall)
ASSET(dawn, near)
ASSET(dawn, mid)
ASSET(dawn, far)
ASSET(night, wall)
ASSET(night, near)
ASSET(night, mid)
ASSET(night, far)

void ridge_set_night(bool night)
{
    night_look = night;
}

bool ridge_is_night(void)
{
    return night_look;
}

static uint8_t *unpack(const uint8_t *start, const uint8_t *end, int size)
{
    size_t len = (size_t)size * size * 3, in_len = end - start, out_len = len;
    uint8_t *px = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    tinfl_decompressor *d = heap_caps_malloc(sizeof(*d), MALLOC_CAP_SPIRAM);
    if (px && d) {
        tinfl_init(d);
        tinfl_status st = tinfl_decompress(d, start, &in_len, px, px, &out_len,
                                           TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (st == TINFL_STATUS_DONE && out_len == len) {
            free(d);
            for (size_t i = size * 3; i < len; i++) {       // rows are stored as differences
                px[i] += px[i - size * 3];
            }
            return px;
        }
        ESP_LOGE(TAG, "bad picture data");
    }
    free(d);
    free(px);
    return NULL;
}

static void page_free(ridge_page_t *p)
{
    free(p->out);
    free(p->near.px);
    free(p->blur.px);
    free(p);
}

static inline float clamp01(float v)
{
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

// Bilinear sample at screen position x, y
static void sample(const layer_t *l, float x, float y, float *rgb)
{
    float k = (float)l->size / N, max = l->size - 1.001f;
    x = (x + 0.5f) * k - 0.5f;
    y = (y + 0.5f) * k - 0.5f;
    x = x < 0 ? 0 : x > max ? max : x;
    y = y < 0 ? 0 : y > max ? max : y;
    int i = (int)x, j = (int)y, row = l->size * 3;
    float u = x - i, v = y - j;
    const uint8_t *a = l->px + j * row + i * 3;
    for (int c = 0; c < 3; c++) {
        rgb[c] = (a[c] * (1 - u) + a[c + 3] * u) * (1 - v) + (a[c + row] * (1 - u) + a[c + row + 3] * u) * v;
    }
}

ridge_page_t *ridge_page_begin(bool soft)
{
    ridge_page_t *p = calloc(1, sizeof(*p));
    if (!p) {
        return NULL;
    }
    bool night = night_look;
    p->night = night;
    p->t0 = esp_timer_get_time();
    const uint8_t *w_s = night ? night_wall_start : dawn_wall_start;
    const uint8_t *w_e = night ? night_wall_end : dawn_wall_end;
    const uint8_t *n_s = night ? night_near_start : dawn_near_start;
    const uint8_t *n_e = night ? night_near_end : dawn_near_end;
    const uint8_t *m_s = night ? night_mid_start : dawn_mid_start;
    const uint8_t *m_e = night ? night_mid_end : dawn_mid_end;
    const uint8_t *f_s = night ? night_far_start : dawn_far_start;
    const uint8_t *f_e = night ? night_far_end : dawn_far_end;
    if (soft) {
        p->near = (layer_t) { unpack(m_s, m_e, 240), 240 };
        p->blur = (layer_t) { unpack(f_s, f_e, 120), 120 };
        p->out = heap_caps_malloc(N * N * 3, MALLOC_CAP_SPIRAM);
    } else {
        p->near = (layer_t) { unpack(n_s, n_e, 240), 240 };
        p->blur = (layer_t) { unpack(m_s, m_e, 240), 240 };
        p->out = unpack(w_s, w_e, N);
    }
    if (!p->near.px || !p->blur.px || !p->out) {
        ESP_LOGE(TAG, "no memory for a page");
        page_free(p);
        return NULL;
    }
    if (soft) {
        float rgb[3];
        const float veil = night ? VEIL_NIGHT : VEIL_DAWN;
        const float target[3] = { night ? 16.0f : 244.0f, night ? 28.0f : 244.0f, night ? 34.0f : 244.0f };
        uint8_t *o = p->out;
        for (int y = 0; y < N; y++) {
            for (int x = 0; x < N; x++, o += 3) {
                sample(&p->near, x, y, rgb);
                for (int c = 0; c < 3; c++) {
                    o[c] = (uint8_t)(rgb[c] * (1 - veil) + target[c] * veil + 0.5f);
                }
            }
        }
    }
    return p;
}

// Distance to the edge of a rounded box (negative inside) and the direction outwards.
// Corners are superellipses with exponent e; 2 = circle.
static float edge(float px, float py, int x, int y, int w, int h, float r, float e, float *nx, float *ny)
{
    float dx = px - (x + w / 2.0f), dy = py - (y + h / 2.0f);
    float qx = fabsf(dx) - w / 2.0f + r, qy = fabsf(dy) - h / 2.0f + r;
    float sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    if (qx > 0 && qy > 0) {
        float m, ax, ay;
        if (e == 2) {
            m = sqrtf(qx * qx + qy * qy);
            ax = qx;
            ay = qy;
        } else {
            ax = powf(qx, e - 1);
            ay = powf(qy, e - 1);
            m = powf(ax * qx + ay * qy, 1 / e);
        }
        float l = sqrtf(ax * ax + ay * ay);
        *nx = sx * ax / l;
        *ny = sy * ay / l;
        return m - r;
    }
    *nx = qx > qy ? sx : 0;
    *ny = qx > qy ? 0 : sy;
    return (qx > qy ? qx : qy) - r;
}

void ridge_page_glass(ridge_page_t *p, int x, int y, int w, int h, int radius, ridge_glass_t type, uint32_t tint)
{
    static const struct {
        uint32_t color;
        float opa;
        float depth;        // width of the bent edge
    } styles[2][4] = {
        [0] = {
            [RIDGE_PLATE] = { 0xF7FBFB, 0.60f, 15 },
            [RIDGE_PILL]  = { 0xFFFFFF, 0.50f, 10 },
            [RIDGE_DOCK]  = { 0xF4FAFA, 0.34f, 15 },
            [RIDGE_APP]   = { 0,        0.86f, 8 },
        },
        [1] = {
            [RIDGE_PLATE] = { 0x1A2A33, 0.62f, 15 },
            [RIDGE_PILL]  = { 0x2A3D47, 0.55f, 10 },
            [RIDGE_DOCK]  = { 0x8FA8B2, 0.16f, 15 },
            [RIDGE_APP]   = { 0,        0.84f, 8 },
        },
    };
    const int mode = p->night ? 1 : 0;
    const float shadow_opa = p->night ? 0.38f : 0.20f;
    const float rim_k = p->night ? 0.55f : 0.95f;
    uint32_t hex = type == RIDGE_APP ? tint : styles[mode][type].color;
    float col[3] = { hex >> 16 & 255, hex >> 8 & 255, hex & 255 };
    if (p->night && type == RIDGE_APP) {
        for (int c = 0; c < 3; c++) {
            col[c] = col[c] * 0.86f + 10.0f;
        }
    }
    const float opa = styles[mode][type].opa, depth = styles[mode][type].depth;
    int half = LV_MIN(w, h) / 2;
    bool pill = radius >= half - 1;
    float r = pill ? half : LV_MIN(radius * 1.22f, half), e = pill ? 2 : 2.7f;

    for (int j = LV_MAX(0, y - SHADOW); j < LV_MIN(N, y + h + SHADOW + SHADOW_DROP); j++) {
        if ((j & 31) == 0) {
            vTaskDelay(1);      // keep IDLE and LVGL responsive during background bakes
        }
        for (int i = LV_MAX(0, x - SHADOW); i < LV_MIN(N, x + w + SHADOW); i++) {
            uint8_t *o = p->out + (j * N + i) * 3;
            float nx, ny, v[3];
            float d = edge(i + 0.5f, j + 0.5f, x, y, w, h, r, e, &nx, &ny);
            float cover = clamp01(0.5f - d);
            if (cover < 1) {
                float ux, uy;
                float s = edge(i + 0.5f, j + 0.5f - SHADOW_DROP, x, y, w, h, r, e, &ux, &uy);
                float k = clamp01(1 - s / 20);
                float dark = 1 - shadow_opa * k * k;
                for (int c = 0; c < 3; c++) {
                    o[c] = (uint8_t)(o[c] * dark + 0.5f);
                }
            }
            if (cover <= 0) {
                continue;
            }
            float t = clamp01(1 + d / depth);
            if (t <= 0) {                       // flat middle: most of the pixels
                sample(&p->blur, i, j, v);
                for (int c = 0; c < 3; c++) {
                    o[c] = (uint8_t)(v[c] * (1 - opa) + col[c] * opa + 0.5f);
                }
                continue;
            }
            // Edge: the background is bent inwards, and the rim catches the light
            float bend = t * t * t * depth * 1.5f, light = nx * SUN_X + ny * SUN_Y;
            float line = clamp01(1 - fabsf(d + 0.9f) / 1.05f);
            float rim = 0;
            if (line > 0) {
                rim = line * rim_k * (0.16f + 0.84f * powf(LV_MAX(0, light), 1.4f) + 0.42f * powf(LV_MAX(0, -light), 2.5f));
                rim = LV_MIN(1, rim);
            }
            float inner = t * t * t * (light > 0 ? 0.20f : 0.10f) * light * rim_k;
            float sharp[3], mix = t * t * 0.7f, a = opa * (1 - t * t * 0.28f);
            sample(&p->blur, i - nx * bend, j - ny * bend, v);
            sample(&p->near, i - nx * bend, j - ny * bend, sharp);
            for (int c = 0; c < 3; c++) {
                float q = (v[c] * (1 - mix) + sharp[c] * mix) * (1 - a) + col[c] * a;
                q += (inner > 0 ? 255 - q : q) * inner;
                q += (255 - q) * rim;
                o[c] = (uint8_t)(o[c] * (1 - cover) + q * cover + 0.5f);
            }
        }
    }
}

void ridge_page_image(ridge_page_t *p, int x, int y, int size, const lv_image_dsc_t *img)
{
    int n = img->header.w;
    for (int j = LV_MAX(0, -y); j < size && y + j < N; j++) {
        for (int i = LV_MAX(0, -x); i < size && x + i < N; i++) {
            // Average the source pixels under this one, weighted by their opacity
            uint32_t sum[3] = { 0 }, alpha = 0, count = 0;
            for (int v = j * n / size; v < LV_MAX(j * n / size + 1, ((j + 1) * n + size - 1) / size); v++) {
                const uint8_t *s = img->data + v * img->header.stride + i * n / size * 4;
                for (int u = i * n / size; u < LV_MAX(i * n / size + 1, ((i + 1) * n + size - 1) / size); u++, s += 4) {
                    for (int c = 0; c < 3; c++) {
                        sum[c] += s[2 - c] * s[3];
                    }
                    alpha += s[3];
                    count++;
                }
            }
            uint8_t *o = p->out + ((y + j) * N + x + i) * 3;
            for (int c = 0; c < 3; c++) {
                o[c] = (uint8_t)((sum[c] + o[c] * (255 * count - alpha)) / (255 * count));
            }
        }
    }
}

// Ordered dithering hides the steps of RGB565 in the soft gradients
static void dither_row(const uint8_t *in, uint16_t *out, int y)
{
    static const uint8_t two[2][2] = { { 0, 2 }, { 3, 1 } };
    int t[8];
    for (int x = 0; x < 8; x++) {
        t[x] = 16 * two[y & 1][x & 1] + 4 * two[y >> 1 & 1][x >> 1 & 1] + two[y >> 2 & 1][x >> 2 & 1];  // 0..63
    }
    for (int x = 0; x < N; x++, in += 3) {
        int k = t[x & 7] * 4 + 2;       // 0..255: rounds up when the rest is above it
        out[x] = (uint16_t)(((in[0] * 31 + k) / 255) << 11 | ((in[1] * 63 + k) / 255) << 5 | ((in[2] * 31 + k) / 255));
    }
}

lv_image_dsc_t *ridge_page_finish(ridge_page_t *p)
{
    if (!p) {
        return NULL;
    }
    lv_image_dsc_t *img = calloc(1, sizeof(*img));
    uint16_t *px = heap_caps_malloc(N * N * 2, MALLOC_CAP_SPIRAM);
    if (!img || !px) {
        ESP_LOGE(TAG, "no memory for an image");
        free(img);
        free(px);
        page_free(p);
        return NULL;
    }
    for (int y = 0; y < N; y++) {
        if ((y & 63) == 0) {
            vTaskDelay(1);
        }
        dither_row(p->out + y * N * 3, px + y * N, y);
    }
    img->header.magic = LV_IMAGE_HEADER_MAGIC;
    img->header.cf = LV_COLOR_FORMAT_RGB565;
    img->header.w = N;
    img->header.h = N;
    img->header.stride = N * 2;
    img->data_size = N * N * 2;
    img->data = (const uint8_t *)px;
    ESP_LOGI(TAG, "page drawn in %d ms", (int)((esp_timer_get_time() - p->t0) / 1000));
    page_free(p);
    return img;
}

void ridge_image_free(lv_image_dsc_t *img)
{
    if (img) {
        free((void *)img->data);
        free(img);
    }
}

typedef struct {
    lv_image_dsc_t *(*draw)(void);
    void (*done)(lv_image_dsc_t *img);
} job_t;

static QueueHandle_t draw_queue;

// Single serialized worker: keeps peak PSRAM to one page (~1.5 MB) and never starves IDLE/LVGL
static void draw_worker(void *arg)
{
    job_t job;
    while (xQueueReceive(draw_queue, &job, portMAX_DELAY) == pdTRUE) {
        lv_image_dsc_t *img = job.draw();
        bsp_display_lock(0);
        job.done(img);
        bsp_display_unlock();
    }
}

void ridge_draw_async(lv_image_dsc_t *(*draw)(void), void (*done)(lv_image_dsc_t *img))
{
    if (!draw_queue) {
        draw_queue = xQueueCreate(8, sizeof(job_t));
        if (!draw_queue || xTaskCreateWithCaps(draw_worker, "ridge", 8192, NULL, 1, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
            ESP_LOGE(TAG, "no memory for the drawing worker");
            if (draw_queue) {
                vQueueDelete(draw_queue);
                draw_queue = NULL;
            }
            done(NULL);
            return;
        }
    }
    job_t job = { draw, done };
    if (xQueueSend(draw_queue, &job, 0) != pdTRUE) {
        ESP_LOGW(TAG, "drawing queue full");
        done(NULL);
    }
}
