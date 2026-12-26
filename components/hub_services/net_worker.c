/*
 * Long-lived network worker task with PSRAM stack and heap watermark tracking.
 */
#include <limits.h>
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "services/net_worker.h"

static const char *TAG = "net_worker";

#define NET_WORKER_STACK        8192
#define NET_WORKER_PRIO         3
#define NET_WORKER_QUEUE_LEN    8

typedef struct {
    net_worker_job_fn_t fn;
    void *ctx;
} net_job_t;

static QueueHandle_t job_queue;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;
static net_worker_mem_stats_t stats = {
    .min_int_free = SIZE_MAX,
    .min_dma_free = SIZE_MAX,
    .min_int_largest = SIZE_MAX,
};

void net_worker_sample_mem(void)
{
    size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t dma_free = heap_caps_get_free_size(MALLOC_CAP_DMA);
    size_t int_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    portENTER_CRITICAL(&stats_lock);
    if (int_free < stats.min_int_free) {
        stats.min_int_free = int_free;
    }
    if (dma_free < stats.min_dma_free) {
        stats.min_dma_free = dma_free;
    }
    if (int_largest < stats.min_int_largest) {
        stats.min_int_largest = int_largest;
    }
    portEXIT_CRITICAL(&stats_lock);
}

void net_worker_get_mem_stats(net_worker_mem_stats_t *out)
{
    if (!out) {
        return;
    }
    portENTER_CRITICAL(&stats_lock);
    *out = stats;
    portEXIT_CRITICAL(&stats_lock);
}

void net_worker_reset_mem_stats(void)
{
    portENTER_CRITICAL(&stats_lock);
    stats.min_int_free = SIZE_MAX;
    stats.min_dma_free = SIZE_MAX;
    stats.min_int_largest = SIZE_MAX;
    stats.jobs_run = 0;
    portEXIT_CRITICAL(&stats_lock);
}

static void net_worker_task(void *arg)
{
    (void)arg;
    net_job_t job;
    while (true) {
        if (xQueueReceive(job_queue, &job, portMAX_DELAY) == pdTRUE) {
            net_worker_sample_mem();
            if (job.fn) {
                job.fn(job.ctx);
            }
            net_worker_sample_mem();
            portENTER_CRITICAL(&stats_lock);
            stats.jobs_run++;
            portEXIT_CRITICAL(&stats_lock);
        }
    }
}

esp_err_t net_worker_start(void)
{
    if (job_queue) {
        return ESP_OK;
    }
    job_queue = xQueueCreate(NET_WORKER_QUEUE_LEN, sizeof(net_job_t));
    ESP_RETURN_ON_FALSE(job_queue, ESP_ERR_NO_MEM, TAG, "queue create failed");

    // Stack lives in PSRAM: jobs submitted here must only do network/JSON work, never flash/NVS writes.
    BaseType_t ok = xTaskCreateWithCaps(net_worker_task, "net_worker", NET_WORKER_STACK,
                                        NULL, NET_WORKER_PRIO, NULL, MALLOC_CAP_SPIRAM);
    if (ok != pdPASS) {
        ESP_LOGW(TAG, "PSRAM stack alloc failed, falling back to internal RAM");
        ok = xTaskCreate(net_worker_task, "net_worker", NET_WORKER_STACK, NULL, NET_WORKER_PRIO, NULL);
    }
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task create failed");
    ESP_LOGI(TAG, "started (8 KB PSRAM stack)");
    return ESP_OK;
}

esp_err_t net_worker_submit(net_worker_job_fn_t fn, void *ctx)
{
    if (!job_queue || !fn) {
        return ESP_ERR_INVALID_STATE;
    }
    const net_job_t job = { .fn = fn, .ctx = ctx };
    return xQueueSend(job_queue, &job, pdMS_TO_TICKS(50)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
