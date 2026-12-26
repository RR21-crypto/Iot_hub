/*
 * Single long-lived network worker task (HTTP/HTTPS/JSON jobs).
 *
 * Replaces per-request xTaskCreate() in network services so fragmented internal RAM
 * never prevents a fetch, and places the 8 KB TLS stack in PSRAM (safe because jobs
 * run on net_worker MUST NOT write to SPI flash or NVS).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef void (*net_worker_job_fn_t)(void *ctx);

typedef struct {
    size_t min_int_free;
    size_t min_dma_free;
    size_t min_int_largest;
    uint32_t jobs_run;
} net_worker_mem_stats_t;

esp_err_t net_worker_start(void);
esp_err_t net_worker_submit(net_worker_job_fn_t fn, void *ctx);

/**
 * @brief Record a heap watermark sample (called before/during/after HTTPS requests).
 */
void net_worker_sample_mem(void);

void net_worker_get_mem_stats(net_worker_mem_stats_t *out);
void net_worker_reset_mem_stats(void);
