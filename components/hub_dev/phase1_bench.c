/*
 * Phase 1 Go/No-Go benchmarks: baked-glass UI frame times, tearing/buffer check,
 * and BLE + WiFi + MQTT coexistence spike.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#ifdef CONFIG_ANNA_TEST_ASSET_TOOLS
#include "mbedtls/base64.h"
#endif
#include "mqtt_client.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "services/bt_svc.h"
#include "services/dev_console.h"
#include "services/net_worker.h"
#include "services/storage.h"
#include "services/wifi_svc.h"
#include "ui/ui_common.h"
#include "services/phase1_bench.h"

#define MAX_SAMPLES         2400
#define MQTT_WINDOW_SLOTS   128

static int cmp_u32(const void *a, const void *b)
{
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

static void print_mem(const char *label)
{
    printf("MEM[%s] int_free=%u int_largest=%u dma_free=%u psram_free=%u psram_largest=%u\n",
           label,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

static void report_frame_stats(const char *name, uint32_t *us_samples, int count)
{
    if (count <= 0) {
        printf("UI[%s] no samples\n", name);
        return;
    }
    qsort(us_samples, (size_t)count, sizeof(uint32_t), cmp_u32);
    int le_332 = 0, gt_50 = 0;
    for (int i = 0; i < count; i++) {
        if (us_samples[i] <= 33200) {
            le_332++;
        }
        if (us_samples[i] > 50000) {
            gt_50++;
        }
    }
    double p50 = us_samples[count / 2] / 1000.0;
    double p95 = us_samples[(int)((count - 1) * 0.95)] / 1000.0;
    double mx  = us_samples[count - 1] / 1000.0;
    double mn  = us_samples[0] / 1000.0;
    double pct = (100.0 * le_332) / count;
    bool pass = (pct >= 95.0 && gt_50 == 0);
    printf("UI[%s] n=%d min=%.2f p50=%.2f p95=%.2f max=%.2f ms | <=33.2ms=%.1f%% >50ms=%d => %s\n",
           name, count, mn, p50, p95, mx, pct, gt_50, pass ? "PASS" : "FAIL");
    fflush(stdout);
}

/* Fill a synthetic baked RGB565 page in PSRAM (dithered ridge-style dawn/night gradient) */
static void fill_baked_page(uint16_t *buf, int w, int h, uint8_t variant)
{
    for (int y = 0; y < h; y++) {
        int r0 = variant ? (26 + y / 8) : (184 + y / 10);
        int g0 = variant ? (42 + y / 10) : (198 + y / 14);
        int b0 = variant ? (62 + y / 12) : (210 - y / 16);
        for (int x = 0; x < w; x++) {
            int d = ((x & 1) ^ (y & 1)) ? 2 : -2;
            int r = r0 + d; if (r < 0) r = 0; if (r > 255) r = 255;
            int g = g0 + d; if (g < 0) g = 0; if (g > 255) g = 255;
            int b = b0 + d; if (b < 0) b = 0; if (b > 255) b = 255;
            buf[y * w + x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
}

/* Measure Dynamic Island pill expand/collapse (up to 360x56) backed by a baked RGB565 glass image */
static void bench_ui_pill(int secs, uint32_t *samples)
{
    const int pw = 360, ph = 56;
    uint16_t *baked_pill = heap_caps_malloc((size_t)pw * ph * 2, MALLOC_CAP_SPIRAM);
    if (!baked_pill) {
        printf("UI[pill] alloc failed\n");
        return;
    }
    fill_baked_page(baked_pill, pw, ph, 0);
    // Top 1 px bright specular edge baked into the glass pill image
    for (int x = 0; x < pw; x++) {
        baked_pill[x] = 0xFFFF;
    }
    lv_image_dsc_t pill_dsc = {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = pw,
            .h = ph,
            .stride = pw * 2,
        },
        .data_size = (uint32_t)(pw * ph * 2),
        .data = (const uint8_t *)baked_pill,
    };

    bsp_display_lock(0);
    lv_obj_t *pill = lv_obj_create(lv_layer_top());
    lv_obj_set_size(pill, 140, 36);
    lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_radius(pill, 28, 0);
    lv_obj_set_style_pad_all(pill, 0, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(pill, LV_OPA_50, 0);
    lv_obj_set_style_clip_corner(pill, true, 0);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bg = lv_image_create(pill);
    lv_image_set_src(bg, &pill_dsc);
    lv_obj_center(bg);

    lv_obj_t *lbl = lv_label_create(pill);
    lv_label_set_text(lbl, "09:41  SD Mounted");
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x14202C), 0);
    lv_obj_center(lbl);
    bsp_display_unlock();

    int count = 0;
    int64_t end_us = esp_timer_get_time() + (int64_t)secs * 1000000LL;
    int step = 0;
    while (esp_timer_get_time() < end_us && count < MAX_SAMPLES) {
        int phase = step % 24;
        float t = phase < 12 ? (phase / 11.0f) : ((23 - phase) / 11.0f);
        int32_t w = 140 + (int32_t)(220.0f * t);
        int32_t h = 36 + (int32_t)(20.0f * t);

        int64_t t0 = esp_timer_get_time();
        bsp_display_lock(0);
        lv_obj_set_size(pill, w, h);
        lv_refr_now(NULL);
        bsp_display_unlock();
        samples[count++] = (uint32_t)(esp_timer_get_time() - t0);

        step++;
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    bsp_display_lock(0);
    lv_obj_delete(pill);
    bsp_display_unlock();
    free(baked_pill);

    report_frame_stats("pill_baked_360x56", samples, count);
}

/* Measure Control Center reveal: reports both per-strip (480x30) and full 10-strip reveal (480x300) */
static void bench_ui_panel(int secs, uint32_t *samples)
{
    esp_lcd_panel_handle_t panel = bsp_display_get_panel();
    const int pw = 480, ph = 300, strip = 30;
    const int strips_per_reveal = ph / strip;
    uint16_t *baked = heap_caps_malloc((size_t)pw * ph * 2, MALLOC_CAP_SPIRAM);
    uint32_t *reveal_samples = heap_caps_malloc(512 * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    if (!panel || !baked || !reveal_samples) {
        printf("UI[panel] alloc failed\n");
        free(baked);
        free(reveal_samples);
        return;
    }
    fill_baked_page(baked, pw, ph, 0);

    int strip_count = 0, reveal_count = 0;
    uint32_t reveal_acc_us = 0;
    int64_t end_us = esp_timer_get_time() + (int64_t)secs * 1000000LL;
    int step = 0;

    while (esp_timer_get_time() < end_us && strip_count < MAX_SAMPLES) {
        int sidx = step % strips_per_reveal;
        int y0 = sidx * strip;
        int y1 = y0 + strip;

        int64_t t0 = esp_timer_get_time();
        bsp_display_lock(0);
        esp_lcd_panel_draw_bitmap(panel, 0, y0, pw, y1, baked + y0 * pw);
        bsp_display_unlock();
        uint32_t dt = (uint32_t)(esp_timer_get_time() - t0);
        samples[strip_count++] = dt;
        reveal_acc_us += dt;
        if (sidx == strips_per_reveal - 1) {
            if (reveal_count < 512) {
                reveal_samples[reveal_count++] = reveal_acc_us;
            }
            reveal_acc_us = 0;
        }

        step++;
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    free(baked);
    bsp_display_lock(0);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    bsp_display_unlock();

    report_frame_stats("panel_1strip_480x30", samples, strip_count);
    report_frame_stats("panel_10strip_total_480x300", reveal_samples, reveal_count);
    free(reveal_samples);
}

/*
 * Measure horizontal 480x448 page swipe directly from two PSRAM pages using a 32-line
 * internal SRAM strip buffer (eliminates the extra full-screen PSRAM-to-PSRAM copy).
 */
static void bench_ui_swipe(int secs, uint32_t *samples)
{
    esp_lcd_panel_handle_t panel = bsp_display_get_panel();
    const int w = 480, h = 480, content_y0 = 32, strip_h = 32;
    uint16_t *page_a = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
    uint16_t *page_b = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
    uint16_t *strip_buf = heap_caps_malloc((size_t)w * strip_h * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!panel || !page_a || !page_b || !strip_buf) {
        printf("UI[swipe] alloc failed\n");
        free(page_a);
        free(page_b);
        free(strip_buf);
        return;
    }
    fill_baked_page(page_a, w, h, 0);
    fill_baked_page(page_b, w, h, 1);

    int count = 0;
    int64_t end_us = esp_timer_get_time() + (int64_t)secs * 1000000LL;
    int step = 0;
    while (esp_timer_get_time() < end_us && count < MAX_SAMPLES) {
        int off = ((step % 16) * (w / 16));
        int left_w = w - off;

        int64_t t0 = esp_timer_get_time();
        bsp_display_lock(0);
        for (int y0 = content_y0; y0 < h; y0 += strip_h) {
            int rows = (h - y0) < strip_h ? (h - y0) : strip_h;
            for (int r = 0; r < rows; r++) {
                int y = y0 + r;
                uint16_t *dst = strip_buf + r * w;
                memcpy(dst, page_a + y * w + off, (size_t)left_w * 2);
                if (off > 0) {
                    memcpy(dst + left_w, page_b + y * w, (size_t)off * 2);
                }
            }
            esp_lcd_panel_draw_bitmap(panel, 0, y0, w, y0 + rows, strip_buf);
        }
        bsp_display_unlock();
        samples[count++] = (uint32_t)(esp_timer_get_time() - t0);

        step++;
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    free(page_a);
    free(page_b);
    free(strip_buf);
    bsp_display_lock(0);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    bsp_display_unlock();

    report_frame_stats("swipe_direct_480x448", samples, count);
}

/* ---------- BLE + WiFi + MQTT coexistence spike ---------- */

static volatile bool mqtt_connected;
static volatile int mqtt_rx_count;
static int64_t mqtt_tx_ts[MQTT_WINDOW_SLOTS];
static uint32_t mqtt_tx_id[MQTT_WINDOW_SLOTS];
static uint32_t *mqtt_rtts_us;
static volatile int mqtt_rtt_n;
static int mqtt_rtt_cap;
static char mqtt_topic[48];

static void mqtt_ev_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    switch (id) {
    case MQTT_EVENT_CONNECTED:
        mqtt_connected = true;
        esp_mqtt_client_subscribe(ev->client, mqtt_topic, 0);
        break;
    case MQTT_EVENT_DISCONNECTED:
        mqtt_connected = false;
        break;
    case MQTT_EVENT_DATA: {
        char payload[32];
        int n = ev->data_len < (int)sizeof(payload) - 1 ? ev->data_len : (int)sizeof(payload) - 1;
        memcpy(payload, ev->data, (size_t)n);
        payload[n] = '\0';
        unsigned long seq = 0;
        if (sscanf(payload, "ping_%lu", &seq) == 1) {
            size_t slot = seq % MQTT_WINDOW_SLOTS;
            if (mqtt_tx_id[slot] == (uint32_t)seq && mqtt_tx_ts[slot] > 0) {
                uint32_t rtt = (uint32_t)(esp_timer_get_time() - mqtt_tx_ts[slot]);
                mqtt_tx_ts[slot] = 0;
                mqtt_rx_count++;
                if (mqtt_rtts_us && mqtt_rtt_n < mqtt_rtt_cap) {
                    mqtt_rtts_us[mqtt_rtt_n++] = rtt;
                }
            }
        }
        break;
    }
    default:
        break;
    }
}

static void bench_coex(const char *broker_uri, int secs)
{
    print_mem("coex_before");

    bool was_ble_on = bt_svc_is_enabled();
    esp_err_t bt_err = bt_svc_set_enabled(true); // automatically applies WIFI_PS_MIN_MODEM via unified policy
    vTaskDelay(pdMS_TO_TICKS(500));
    print_mem("coex_ble_on");

    mqtt_connected = false;
    mqtt_rx_count = 0;
    mqtt_rtt_n = 0;
    memset(mqtt_tx_ts, 0, sizeof(mqtt_tx_ts));
    memset(mqtt_tx_id, 0, sizeof(mqtt_tx_id));
    snprintf(mqtt_topic, sizeof(mqtt_topic), "anna_hub/coex/%08lx", (unsigned long)esp_timer_get_time());

    mqtt_rtt_cap = secs * 2 + 64;
    mqtt_rtts_us = heap_caps_malloc((size_t)mqtt_rtt_cap * sizeof(uint32_t), MALLOC_CAP_SPIRAM);

    wifi_svc_status_t wst;
    wifi_svc_get_status(&wst);
    uint32_t tx_count = 0;
    esp_mqtt_client_handle_t client = NULL;

    if (wst.state == WIFI_SVC_CONNECTED && broker_uri && broker_uri[0]) {
        esp_mqtt_client_config_t cfg = {
            .broker.address.uri = broker_uri,
            .network.timeout_ms = 5000,
        };
        client = esp_mqtt_client_init(&cfg);
        if (client) {
            esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_ev_cb, NULL);
            esp_mqtt_client_start(client);
        }
    }

    int64_t end_us = esp_timer_get_time() + (int64_t)secs * 1000000LL;
    while (esp_timer_get_time() < end_us) {
        if (client && mqtt_connected) {
            uint32_t seq = ++tx_count;
            size_t slot = seq % MQTT_WINDOW_SLOTS;
            mqtt_tx_id[slot] = seq;
            mqtt_tx_ts[slot] = esp_timer_get_time();
            char msg[32];
            snprintf(msg, sizeof(msg), "ping_%lu", (unsigned long)seq);
            if (esp_mqtt_client_publish(client, mqtt_topic, msg, 0, 0, 0) < 0) {
                mqtt_tx_ts[slot] = 0;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    vTaskDelay(pdMS_TO_TICKS(1000)); // let final replies arrive

    print_mem("coex_active");

    // Full 30 s baked-pill UI check while BLE + WiFi + MQTT are all active
    uint32_t *samples = heap_caps_malloc(MAX_SAMPLES * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    if (samples) {
        bench_ui_pill(30, samples);
        free(samples);
    }

    if (client) {
        esp_mqtt_client_stop(client);
        esp_mqtt_client_destroy(client);
    }
    if (!was_ble_on) {
        bt_svc_set_enabled(false);
    }

    double loss = tx_count > 0 ? (100.0 * (double)(tx_count - (uint32_t)mqtt_rx_count) / tx_count) : 0.0;
    if (mqtt_rtts_us && mqtt_rtt_n > 0) {
        qsort(mqtt_rtts_us, (size_t)mqtt_rtt_n, sizeof(uint32_t), cmp_u32);
        printf("COEX wifi=%d ble=%s mqtt_tx=%lu mqtt_rx=%d loss=%.1f%% rtt_p50=%.1fms rtt_p95=%.1fms max=%.1fms\n",
               (int)wst.state, esp_err_to_name(bt_err),
               (unsigned long)tx_count, mqtt_rx_count, loss,
               mqtt_rtts_us[mqtt_rtt_n / 2] / 1000.0,
               mqtt_rtts_us[(int)((mqtt_rtt_n - 1) * 0.95)] / 1000.0,
               mqtt_rtts_us[mqtt_rtt_n - 1] / 1000.0);
    } else {
        printf("COEX wifi=%d ble=%s mqtt_connected=%d mqtt_tx=%lu mqtt_rx=%d\n",
               (int)wst.state, esp_err_to_name(bt_err),
               mqtt_connected ? 1 : 0, (unsigned long)tx_count, mqtt_rx_count);
    }
    free(mqtt_rtts_us);
    mqtt_rtts_us = NULL;
    print_mem("coex_after");
}

// Lowest free heap seen around HTTP(S) requests
static void print_net(bool reset)
{
    net_worker_mem_stats_t st;
    net_worker_get_mem_stats(&st);
    if (st.jobs_run == 0) {
        printf("NET no requests yet\n");
    } else {
        printf("NET jobs=%u min_int_free=%u min_int_largest=%u min_dma_free=%u\n", (unsigned)st.jobs_run,
               (unsigned)st.min_int_free, (unsigned)st.min_int_largest, (unsigned)st.min_dma_free);
    }
    if (reset) {
        net_worker_reset_mem_stats();
    }
}

// Lowest free stack (bytes) since boot
static void print_stacks(void)
{
    static const char *const names[] = {
        "app_sm", "taskLVGL", "swdraw", "dev_console", "net_worker", "sd_worker", "sys_evt", "esp_timer",
        "Tmr Svc", "httpd", "tiT", "wifi", "nimble_host", "ipc0", "ipc1", "IDLE0", "IDLE1",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        TaskHandle_t t = xTaskGetHandle(names[i]);
        if (t) {
            printf("STACK %-12s %u\n", names[i], (unsigned)uxTaskGetStackHighWaterMark(t));
        }
    }
}

static void cmd_bench(const char *args)
{
    if (strcmp(args, "mem") == 0 || *args == '\0') {
        print_mem("now");
    } else if (strncmp(args, "ui", 2) == 0) {
        char mode[16] = "all";
        int secs = 30;
        sscanf(args + 2, "%15s %d", mode, &secs);
        if (secs < 1) {
            secs = 1;
        }
        uint32_t *samples = heap_caps_malloc(MAX_SAMPLES * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        if (!samples) {
            printf("OOM\n");
            return;
        }
        if (strcmp(mode, "pill") == 0 || strcmp(mode, "all") == 0) {
            bench_ui_pill(secs, samples);
        }
        if (strcmp(mode, "panel") == 0 || strcmp(mode, "all") == 0) {
            bench_ui_panel(secs, samples);
        }
        if (strcmp(mode, "swipe") == 0 || strcmp(mode, "all") == 0) {
            bench_ui_swipe(secs, samples);
        }
        free(samples);
    } else if (strncmp(args, "coex", 4) == 0) {
        char uri[96] = "mqtt://broker.hivemq.com:1883";
        int secs = 30;
        sscanf(args + 4, "%95s %d", uri, &secs);
        if (secs < 3) {
            secs = 3;
        }
        bench_coex(uri, secs);
    } else if (strncmp(args, "bl ", 3) == 0) {
        bool on = strcmp(args + 3, "off") != 0;
        esp_err_t err = on ? bsp_display_backlight_on() : bsp_display_backlight_off();
        printf("backlight %s -> %s\n", on ? "ON" : "OFF", esp_err_to_name(err));
    } else if (strncmp(args, "buzzer", 6) == 0) {
        int ms = 80;
        sscanf(args + 6, "%d", &ms);
        if (ms > 500) {
            ms = 500;
        }
        bsp_buzzer_set(true);
        vTaskDelay(pdMS_TO_TICKS(ms));
        bsp_buzzer_set(false);
        printf("buzzer beep %d ms\n", ms);
    } else if (strncmp(args, "coredump", 8) == 0) {
        if (strstr(args, "clear")) {
            esp_err_t err = esp_core_dump_image_erase();
            printf("coredump erase -> %s\n", esp_err_to_name(err));
        } else {
            size_t addr = 0, sz = 0;
            esp_err_t err = esp_core_dump_image_check();
            if (err == ESP_OK) {
                esp_core_dump_image_get(&addr, &sz);
                printf("coredump present: %u bytes @ 0x%x\n", (unsigned)sz, (unsigned)addr);
            } else {
                printf("coredump: none (%s)\n", esp_err_to_name(err));
            }
        }
    } else if (strncmp(args, "net", 3) == 0) {
        print_net(strstr(args, "reset") != NULL);
    } else if (strcmp(args, "stacks") == 0) {
        print_stacks();
    } else if (strncmp(args, "heapcheck", 9) == 0) {
        bool ok = heap_caps_check_integrity_all(true);
        printf("heapcheck: %s\n", ok ? "OK" : "CORRUPT");
#ifdef CONFIG_ANNA_TEST_ASSET_TOOLS
    } else if (strncmp(args, "asset_put ", 10) == 0) {
        char name[32], b64[128];
        if (sscanf(args + 10, "%31s %127s", name, b64) == 2 && !strchr(name, '/') && !strstr(name, "..")) {
            unsigned char out[96];
            size_t olen = 0;
            if (mbedtls_base64_decode(out, sizeof(out), &olen, (const unsigned char *)b64, strlen(b64)) == 0) {
                char path[64];
                snprintf(path, sizeof(path), STORAGE_ASSETS_PATH "/%s", name);
                FILE *f = fopen(path, "ab");
                if (f) {
                    fwrite(out, 1, olen, f);
                    fclose(f);
                    printf("wrote %u\n", (unsigned)olen);
                } else {
                    printf("fopen failed\n");
                }
            } else {
                printf("b64 decode failed\n");
            }
        } else {
            printf("usage: bench asset_put <name> <b64>\n");
        }
    } else if (strncmp(args, "asset_rm ", 9) == 0) {
        char name[32];
        if (sscanf(args + 9, "%31s", name) == 1 && !strchr(name, '/') && !strstr(name, "..")) {
            char path[64];
            snprintf(path, sizeof(path), STORAGE_ASSETS_PATH "/%s", name);
            printf("rm %s -> %d\n", path, remove(path));
        }
#endif
    } else {
        printf("usage: bench [mem|net [reset]|stacks|heapcheck|ui [pill|panel|swipe|all] [secs]|coex [uri] [secs]|bl on|off|buzzer [ms]|coredump [clear]]\n");
    }
}

void phase1_bench_register_console(void)
{
    dev_console_register("bench", cmd_bench);
}
