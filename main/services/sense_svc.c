/*
 * Motion sensing with WiFi CSI. See sense_svc.h.
 *
 * ping task -> router -> reply -> csi_rx() in the WiFi task -> queue -> sense_task() -> status
 */
#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "ping/ping_sock.h"
#include "sense_svc.h"

static const char *TAG = "sense_svc";

#define PING_INTERVAL_MS    20
#define PING_TIMEOUT_MS     200
#define SUBCARRIERS         64
#define FIRST_SUBCARRIER    2           // 0 = DC, and the first 4 bytes can be invalid
#define USED                (SUBCARRIERS - FIRST_SUBCARRIER)
#define WINDOW              50          // packets the score looks at (about 1 s)
#define EVAL_MS             100         // a new score 10 times per second
#define QUEUE_LEN           16
#define SENSE_TASK_STACK    4096
#define SENSE_TASK_PRIO     3

#define DEFAULT_THRESHOLD   8.0f        // guess, used until the room is calibrated
#define MIN_THRESHOLD       1.0f
#define MOTION_ON_COUNT     3           // scores above the threshold in a row -> motion
#define MOTION_OFF_COUNT    15          // scores below 80 % of it in a row -> clear
#define CAL_WAIT_US         (10 * 1000 * 1000)
#define CAL_MEASURE_US      (10 * 1000 * 1000)
#define CAL_MIN_SCORES      50          // of about 100
#define STALE_US            (1500 * 1000)       // no packets for this long: score is not valid

#define NVS_NS              "sense"
#define NVS_KEY             "cal"

typedef struct {
    int8_t iq[SUBCARRIERS * 2];
    uint8_t format;                     // packets of different formats are not comparable
    int8_t rssi;
} csi_msg_t;

typedef struct {
    uint8_t bssid[6];
    float threshold;
} sense_cal_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static sense_status_t status;           // guarded by lock
static QueueHandle_t queue;
static esp_ping_handle_t ping;
static uint8_t ap_mac[6];               // written while CSI is off
static volatile bool running;
static volatile bool reset_request;
static volatile bool cal_request;

/* ---------- packets (WiFi task: only copy, never block) ---------- */

static void csi_rx(void *ctx, wifi_csi_info_t *info)
{
    if (!running || !info || !info->buf || info->len < SUBCARRIERS * 2 || memcmp(info->mac, ap_mac, 6) != 0) {
        return;
    }
    csi_msg_t msg;
    memcpy(msg.iq, info->buf, sizeof(msg.iq));
    msg.format = info->rx_ctrl.sig_mode << 1 | info->rx_ctrl.cwb;
    msg.rssi = info->rx_ctrl.rssi;
    xQueueSend(queue, &msg, 0);         // full: drop it, the next one comes in 20 ms
}

/* ---------- signal processing (sense task) ---------- */

static float window[WINDOW][USED];
static int win_pos, win_count;
static uint8_t cur_format;
static int format_seen[8];

static void window_clear(void)
{
    win_pos = 0;
    win_count = 0;
}

static void window_add(const csi_msg_t *msg)
{
    float row[USED];
    float sum = 0;
    for (int i = 0; i < USED; i++) {
        float a = msg->iq[(i + FIRST_SUBCARRIER) * 2];
        float b = msg->iq[(i + FIRST_SUBCARRIER) * 2 + 1];
        row[i] = sqrtf(a * a + b * b);
        sum += row[i];
    }
    if (sum < 1.0f) {
        return;
    }
    // The receiver changes its gain all the time: keep the shape of the pattern, not its size
    float scale = USED / sum;
    for (int i = 0; i < USED; i++) {
        window[win_pos][i] = row[i] * scale;
    }
    win_pos = (win_pos + 1) % WINDOW;
    if (win_count < WINDOW) {
        win_count++;
    }
}

// Average standard deviation of the subcarriers over the window. The average amplitude is 1.
static float window_score(void)
{
    float total = 0;
    for (int i = 0; i < USED; i++) {
        float mean = 0, var = 0;
        for (int n = 0; n < WINDOW; n++) {
            mean += window[n][i];
        }
        mean /= WINDOW;
        for (int n = 0; n < WINDOW; n++) {
            float d = window[n][i] - mean;
            var += d * d;
        }
        total += sqrtf(var / WINDOW);
    }
    return total / USED * 100.0f;
}

/* ---------- calibration storage ---------- */

static bool cal_load(float *threshold)
{
    sense_cal_t cal;
    size_t len = sizeof(cal);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_blob(h, NVS_KEY, &cal, &len) == ESP_OK && len == sizeof(cal)
              && memcmp(cal.bssid, ap_mac, 6) == 0 && isfinite(cal.threshold) && cal.threshold >= MIN_THRESHOLD;
    nvs_close(h);
    if (ok) {
        *threshold = cal.threshold;
    }
    return ok;
}

static void cal_save(float threshold)
{
    sense_cal_t cal = { .threshold = threshold };
    memcpy(cal.bssid, ap_mac, 6);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(h, NVS_KEY, &cal, sizeof(cal)) != ESP_OK || nvs_commit(h) != ESP_OK) {
        ESP_LOGW(TAG, "calibration not saved");
    }
    nvs_close(h);
}

/* ---------- task ---------- */

static void set_state(sense_state_t state)
{
    portENTER_CRITICAL(&lock);
    status.state = state;
    portEXIT_CRITICAL(&lock);
}

static void sense_task(void *arg)
{
    csi_msg_t msg;
    sense_state_t state = SENSE_WARMUP;
    int64_t next_eval = 0, second_start = 0, last_packet = 0, cal_end = 0;
    int packets = 0, above = 0, below = 0, cal_n = 0;
    float cal_sum = 0, cal_sq = 0, cal_max = 0;

    while (true) {
        bool got = xQueueReceive(queue, &msg, running ? pdMS_TO_TICKS(EVAL_MS) : portMAX_DELAY) == pdTRUE;
        if (!running) {
            continue;
        }
        int64_t now = esp_timer_get_time();

        if (reset_request) {
            reset_request = false;
            window_clear();
            memset(format_seen, 0, sizeof(format_seen));
            state = SENSE_WARMUP;
            packets = above = below = 0;
            second_start = next_eval = last_packet = now;
            float threshold = DEFAULT_THRESHOLD;
            bool calibrated = cal_load(&threshold);
            portENTER_CRITICAL(&lock);
            memset(&status, 0, sizeof(status));
            status.state = state;
            status.threshold = threshold;
            status.calibrated = calibrated;
            portEXIT_CRITICAL(&lock);
        }

        if (got && msg.format < 8) {
            format_seen[msg.format]++;
            if (msg.format == cur_format) {
                window_add(&msg);
                packets++;
                last_packet = now;
                portENTER_CRITICAL(&lock);
                status.rssi = msg.rssi;
                portEXIT_CRITICAL(&lock);
            }
        }

        // Once per second: packet rate, and follow the format the router uses most
        if (now - second_start >= 1000 * 1000) {
            int rate = (int)(packets * 1000000LL / (now - second_start));
            int best = cur_format;
            for (int i = 0; i < 8; i++) {
                if (format_seen[i] > format_seen[best] * 2) {
                    best = i;
                }
            }
            if (best != cur_format) {
                ESP_LOGI(TAG, "packet format %d -> %d", cur_format, best);
                cur_format = best;
                window_clear();
            }
            memset(format_seen, 0, sizeof(format_seen));
            packets = 0;
            second_start = now;
            portENTER_CRITICAL(&lock);
            status.packets_per_s = rate;
            portEXIT_CRITICAL(&lock);
        }

        if (cal_request) {
            cal_request = false;
            state = SENSE_CAL_WAIT;
            cal_end = now + CAL_WAIT_US;
            portENTER_CRITICAL(&lock);
            status.cal_failed = false;
            portEXIT_CRITICAL(&lock);
        }

        if (now < next_eval) {
            continue;
        }
        next_eval = now + EVAL_MS * 1000;

        if (now - last_packet > STALE_US) {
            window_clear();             // old packets must not mix with new ones
        }
        bool valid = win_count == WINDOW;
        float score = valid ? window_score() : 0;
        bool new_motion = false;

        portENTER_CRITICAL(&lock);
        float threshold = status.threshold;
        portEXIT_CRITICAL(&lock);

        switch (state) {
        case SENSE_CAL_WAIT:
            if (now >= cal_end) {
                state = SENSE_CAL_MEASURE;
                cal_end = now + CAL_MEASURE_US;
                cal_n = 0;
                cal_sum = cal_sq = cal_max = 0;
            }
            break;
        case SENSE_CAL_MEASURE:
            if (valid) {
                cal_n++;
                cal_sum += score;
                cal_sq += score * score;
                cal_max = fmaxf(cal_max, score);
            }
            if (now >= cal_end) {
                state = SENSE_WARMUP;
                above = below = 0;
                bool ok = cal_n >= CAL_MIN_SCORES;
                if (ok) {
                    float mean = cal_sum / cal_n;
                    float sd = sqrtf(fmaxf(cal_sq / cal_n - mean * mean, 0));
                    threshold = fmaxf(fmaxf(mean + 4 * sd, cal_max * 1.2f), MIN_THRESHOLD);
                    cal_save(threshold);
                    ESP_LOGI(TAG, "calibrated: still room %.2f (sd %.2f, max %.2f), threshold %.2f",
                             mean, sd, cal_max, threshold);
                } else {
                    ESP_LOGW(TAG, "calibration failed: only %d scores", cal_n);
                }
                portENTER_CRITICAL(&lock);
                status.cal_failed = !ok;
                if (ok) {
                    status.threshold = threshold;
                    status.calibrated = true;
                }
                portEXIT_CRITICAL(&lock);
            }
            break;
        default:
            if (!valid) {
                state = SENSE_WARMUP;
                above = below = 0;
                break;
            }
            if (state == SENSE_WARMUP) {
                state = SENSE_CLEAR;
            }
            above = score > threshold ? above + 1 : 0;
            below = score < threshold * 0.8f ? below + 1 : 0;
            if (state == SENSE_CLEAR && above >= MOTION_ON_COUNT) {
                state = SENSE_MOTION;
                new_motion = true;
            } else if (state == SENSE_MOTION && below >= MOTION_OFF_COUNT) {
                state = SENSE_CLEAR;
            }
            break;
        }

        bool calibrating = state == SENSE_CAL_WAIT || state == SENSE_CAL_MEASURE;
        portENTER_CRITICAL(&lock);
        if (running) {                  // sense_svc_stop() may have set SENSE_OFF meanwhile
            status.state = state;
            status.score = score;
            status.cal_left_s = calibrating ? (int)((cal_end - now + 999999) / 1000000) : 0;
            if (new_motion) {
                status.motions++;
            }
            if (state == SENSE_MOTION) {
                status.last_motion_us = now;
            }
        }
        portEXIT_CRITICAL(&lock);
    }
}

/* ---------- public ---------- */

static esp_err_t ping_start(void)
{
    esp_netif_ip_info_t ip;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    ESP_RETURN_ON_FALSE(netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.gw.addr, ESP_ERR_INVALID_STATE,
                        TAG, "no gateway");

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.count = ESP_PING_COUNT_INFINITE;
    cfg.interval_ms = PING_INTERVAL_MS;
    cfg.timeout_ms = PING_TIMEOUT_MS;
    cfg.data_size = 1;
    cfg.target_addr.type = IPADDR_TYPE_V4;
    cfg.target_addr.u_addr.ip4.addr = ip.gw.addr;
    const esp_ping_callbacks_t cbs = { 0 };     // only the radio side of the replies matters
    ESP_RETURN_ON_ERROR(esp_ping_new_session(&cfg, &cbs, &ping), TAG, "ping session failed");
    return esp_ping_start(ping);
}

esp_err_t sense_svc_start(void)
{
    if (!queue) {
        queue = xQueueCreate(QUEUE_LEN, sizeof(csi_msg_t));
        ESP_RETURN_ON_FALSE(queue, ESP_ERR_NO_MEM, TAG, "no memory");
        if (xTaskCreate(sense_task, "sense", SENSE_TASK_STACK, NULL, SENSE_TASK_PRIO, NULL) != pdPASS) {
            vQueueDelete(queue);
            queue = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    sense_svc_stop();

    wifi_ap_record_t ap;
    ESP_RETURN_ON_ERROR(esp_wifi_sta_get_ap_info(&ap), TAG, "WiFi not connected");
    memcpy(ap_mac, ap.bssid, 6);

    // Only the legacy training field: every OFDM packet has it, always 64 subcarriers
    const wifi_csi_config_t cfg = {
        .lltf_en = true,
        .htltf_en = false,
        .stbc_htltf2_en = false,
        .ltf_merge_en = false,
        .channel_filter_en = false,
    };
    esp_err_t ret = ESP_OK;
    ESP_GOTO_ON_ERROR(esp_wifi_set_csi_config(&cfg), fail, TAG, "CSI config failed");
    ESP_GOTO_ON_ERROR(esp_wifi_set_csi_rx_cb(csi_rx, NULL), fail, TAG, "CSI callback failed");
    ESP_GOTO_ON_ERROR(esp_wifi_set_csi(true), fail, TAG, "CSI start failed");
    ESP_GOTO_ON_ERROR(ping_start(), fail, TAG, "ping failed");

    cal_request = false;
    reset_request = true;
    set_state(SENSE_WARMUP);
    running = true;
    const csi_msg_t wake = { .format = 0xFF };  // wakes the task; matches no format
    xQueueSend(queue, &wake, 0);
    ESP_LOGI(TAG, "started");
    return ESP_OK;

fail:
    sense_svc_stop();
    return ret;
}

void sense_svc_stop(void)
{
    running = false;
    if (ping) {
        esp_ping_stop(ping);
        esp_ping_delete_session(ping);
        ping = NULL;
    }
    esp_wifi_set_csi(false);            // fails harmlessly when WiFi is off
    set_state(SENSE_OFF);
}

void sense_svc_calibrate(void)
{
    if (running) {
        cal_request = true;
    }
}

void sense_svc_get_status(sense_status_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = status;
    portEXIT_CRITICAL(&lock);
}
