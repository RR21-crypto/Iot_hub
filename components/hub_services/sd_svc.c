/*
 * MicroSD service (1-bit SDMMC, dedicated worker task, clock fallback, lease-safe eject).
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/sdmmc_host.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "psa/crypto.h"
#include "sdmmc_cmd.h"
#include "bsp/esp-bsp.h"
#include "hub_cmd.h"
#include "hub_events.h"
#include "services/sd_svc.h"

static const char *TAG = "sd_svc";

#define SD_WORKER_STACK         6144
#define SD_WORKER_PRIO          3
#define SD_HEALTH_POLL_MS       2500
#define SD_HEALTH_FAIL_LIMIT    3
#define SD_EJECT_WAIT_MS        3000

typedef enum {
    SD_REQ_MOUNT,
    SD_REQ_EJECT,
    SD_REQ_FINISH_REMOVAL,
    SD_REQ_REFRESH_SPACE,
} sd_req_kind_t;

typedef struct {
    sd_req_kind_t kind;
    SemaphoreHandle_t done;
    esp_err_t *result;
} sd_req_t;

static QueueHandle_t req_queue;
static SemaphoreHandle_t state_lock;
static sdmmc_card_t *card;
static sd_status_t cur_status = { .state = SD_STATE_NO_CARD };
static int io_active;
static bool ejecting;
static bool removal_pending;
static int health_fail_streak;

static const uint32_t freqs_khz[] = { 20000, 10000, 4000 };

const char *sd_state_name(sd_state_t state)
{
    switch (state) {
    case SD_STATE_NO_CARD:     return "no_card";
    case SD_STATE_MOUNTED:     return "mounted";
    case SD_STATE_BUSY:        return "busy";
    case SD_STATE_EJECTED:     return "ejected";
    case SD_STATE_NEEDS_FAT32: return "needs_fat32";
    case SD_STATE_UNREADABLE:  return "unreadable";
    case SD_STATE_ERROR:       return "error";
    default:                   return "?";
    }
}

/* Query FATFS free space WITHOUT holding state_lock (avoids stalling UI/Settings). */
static void read_space_unlocked(uint64_t *total_out, uint64_t *free_out)
{
    *total_out = 0;
    *free_out = 0;
    FATFS *fs = NULL;
    DWORD free_clust = 0;
    if (f_getfree("0:", &free_clust, &fs) == FR_OK && fs) {
        uint64_t sect_size = fs->ssize ? fs->ssize : 512;
        uint64_t total_sect = (uint64_t)(fs->n_fatent - 2) * fs->csize;
        uint64_t free_sect = (uint64_t)free_clust * fs->csize;
        *total_out = total_sect * sect_size;
        *free_out = free_sect * sect_size;
    }
}

static void ensure_dirs(void)
{
    static const char *const dirs[] = {
        SD_SVC_ROOT_DIR,
        SD_SVC_ROOT_DIR "/gallery",
        SD_SVC_ROOT_DIR "/packs",
        SD_SVC_ROOT_DIR "/logs",
        SD_SVC_ROOT_DIR "/firmware",
        SD_SVC_ROOT_DIR "/backup",
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (mkdir(dirs[i], 0755) != 0 && errno != EEXIST) {
            ESP_LOGW(TAG, "mkdir %s failed (errno %d)", dirs[i], errno);
        }
    }
}

/*
 * Probe boot sector at 4 MHz after FATFS mount failed at all clocks (B7):
 * report SD_STATE_NEEDS_FAT32 ONLY if sector 0 reads cleanly and clearly shows another FS (e.g. exFAT/NTFS).
 */
static sd_state_t classify_fs_failure(const sdmmc_slot_config_t *slot_cfg)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = 4000;
    sdmmc_card_t *probe = calloc(1, sizeof(sdmmc_card_t));
    uint8_t *sec0 = heap_caps_malloc(512, MALLOC_CAP_DMA);
    sd_state_t result = SD_STATE_UNREADABLE;

    if (!probe || !sec0) {
        free(probe);
        free(sec0);
        return SD_STATE_UNREADABLE;
    }

    if (sdmmc_host_init() == ESP_OK) {
        if (sdmmc_host_init_slot(host.slot, slot_cfg) == ESP_OK
                && sdmmc_card_init(&host, probe) == ESP_OK
                && sdmmc_read_sectors(probe, sec0, 0, 1) == ESP_OK) {
            bool valid_sig = (sec0[510] == 0x55 && sec0[511] == 0xAA);
            bool is_exfat_vbr = (memcmp(sec0 + 3, "EXFAT   ", 8) == 0);
            uint8_t p0_type = sec0[446 + 4];
            bool is_non_fat_mbr = (p0_type == 0x07 || p0_type == 0xEE || p0_type == 0x83);
            if (valid_sig && (is_exfat_vbr || is_non_fat_mbr)) {
                result = SD_STATE_NEEDS_FAT32;
            }
        }
        sdmmc_host_deinit();
    }

    free(sec0);
    free(probe);
    return result;
}

static esp_err_t do_eject(void)
{
    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (!card) {
        xSemaphoreGive(state_lock);
        return ESP_OK;  // stay NO_CARD / EJECTED; never report "ejected" when no card was mounted
    }
    ejecting = true;
    xSemaphoreGive(state_lock);

    int waited = 0;
    int busy = 0;
    while (waited < SD_EJECT_WAIT_MS) {
        xSemaphoreTake(state_lock, portMAX_DELAY);
        busy = io_active;
        xSemaphoreGive(state_lock);
        if (busy == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
        waited += 20;
    }

    xSemaphoreTake(state_lock, portMAX_DELAY);
    busy = io_active;
    if (busy > 0) {
        // B5: refuse to free FATFS/card under active I/O; stay mounted and report timeout
        ejecting = false;
        cur_status.state = SD_STATE_BUSY;
        xSemaphoreGive(state_lock);
        ESP_LOGW(TAG, "eject timed out with %d active I/O lease(s); staying mounted", busy);
        hub_events_post(HUB_EVT_SD_CHANGED, (int)SD_STATE_BUSY);
        return ESP_ERR_TIMEOUT;
    }
    sdmmc_card_t *old_card = card;
    card = NULL;
    ejecting = false;
    removal_pending = false;
    health_fail_streak = 0;
    cur_status.state = SD_STATE_EJECTED;
    cur_status.freq_khz = 0;
    cur_status.total_bytes = 0;
    cur_status.free_bytes = 0;
    cur_status.card_name[0] = '\0';
    xSemaphoreGive(state_lock);

    esp_err_t err = esp_vfs_fat_sdcard_unmount(SD_SVC_MOUNT_POINT, old_card);
    ESP_LOGI(TAG, "ejected safely (%s)", esp_err_to_name(err));
    hub_events_post(HUB_EVT_SD_CHANGED, (int)SD_STATE_EJECTED);
    return err;
}

static void finish_surprise_removal(void)
{
    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (!card || !removal_pending || io_active > 0) {
        xSemaphoreGive(state_lock);
        return;
    }
    sdmmc_card_t *old_card = card;
    card = NULL;
    removal_pending = false;
    ejecting = false;
    health_fail_streak = 0;
    cur_status.state = SD_STATE_NO_CARD;
    cur_status.freq_khz = 0;
    cur_status.total_bytes = 0;
    cur_status.free_bytes = 0;
    cur_status.card_name[0] = '\0';
    xSemaphoreGive(state_lock);

    esp_err_t err = esp_vfs_fat_sdcard_unmount(SD_SVC_MOUNT_POINT, old_card);
    ESP_LOGW(TAG, "surprise removal unmount completed (%s)", esp_err_to_name(err));
    hub_events_post(HUB_EVT_SD_CHANGED, (int)SD_STATE_NO_CARD);
}

static esp_err_t do_mount(void)
{
    if (!bsp_display_cmds_locked()) {
        ESP_LOGE(TAG, "refusing SD mount before LCD ST7701 commands are locked");
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(state_lock, portMAX_DELAY);
    bool already = (card != NULL);
    xSemaphoreGive(state_lock);
    if (already) {
        return ESP_OK;
    }

    const esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,    // never auto-format without explicit user confirmation
        .max_files = 6,
        .allocation_unit_size = 16 * 1024,
    };

    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_cfg.width = 1;
    slot_cfg.clk = BSP_SD_CLK;
    slot_cfg.cmd = BSP_SD_CMD;
    slot_cfg.d0 = BSP_SD_D0;
    slot_cfg.cd = SDMMC_SLOT_NO_CD;
    slot_cfg.wp = SDMMC_SLOT_NO_WP;

    esp_err_t last_err = ESP_FAIL;
    uint32_t mounted_freq = 0;
    sdmmc_card_t *new_card = NULL;

    // B7: try all lower clocks (20 -> 10 -> 4 MHz) even on ESP_FAIL before diagnosing FS
    for (size_t i = 0; i < sizeof(freqs_khz) / sizeof(freqs_khz[0]); i++) {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.max_freq_khz = freqs_khz[i];
        sdmmc_card_t *cand = NULL;

        esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_SVC_MOUNT_POINT, &host, &slot_cfg, &mount_cfg, &cand);
        if (err == ESP_OK) {
            new_card = cand;
            mounted_freq = freqs_khz[i];
            last_err = ESP_OK;
            break;
        }
        last_err = err;
        ESP_LOGW(TAG, "SD mount at %lu kHz failed: %s", (unsigned long)freqs_khz[i], esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (last_err != ESP_OK || !new_card) {
        sd_state_t st;
        if (last_err == ESP_FAIL) {
            st = classify_fs_failure(&slot_cfg);
        } else if (last_err == ESP_ERR_TIMEOUT || last_err == ESP_ERR_INVALID_RESPONSE) {
            st = SD_STATE_NO_CARD;
        } else {
            st = SD_STATE_ERROR;
        }
        xSemaphoreTake(state_lock, portMAX_DELAY);
        cur_status.state = st;
        cur_status.freq_khz = 0;
        xSemaphoreGive(state_lock);
        ESP_LOGI(TAG, "SD mount result: %s (%s)", sd_state_name(st), esp_err_to_name(last_err));
        hub_events_post(HUB_EVT_SD_CHANGED, (int)st);
        return last_err;
    }

    // M3 & M5: create directories and read free space BEFORE publishing `card` or taking state_lock
    ensure_dirs();
    uint64_t total_b = 0, free_b = 0;
    read_space_unlocked(&total_b, &free_b);

    xSemaphoreTake(state_lock, portMAX_DELAY);
    card = new_card;
    removal_pending = false;
    ejecting = false;
    health_fail_streak = 0;
    cur_status.state = SD_STATE_MOUNTED;
    cur_status.freq_khz = mounted_freq;
    cur_status.total_bytes = total_b;
    cur_status.free_bytes = free_b;
    snprintf(cur_status.card_name, sizeof(cur_status.card_name), "%.15s", new_card->cid.name);
    xSemaphoreGive(state_lock);

    ESP_LOGI(TAG, "SD mounted: '%s' @ %lu kHz, %llu/%llu MB free",
             cur_status.card_name, (unsigned long)mounted_freq,
             (unsigned long long)(free_b / (1024 * 1024)),
             (unsigned long long)(total_b / (1024 * 1024)));
    hub_events_post(HUB_EVT_SD_CHANGED, (int)SD_STATE_MOUNTED);
    return ESP_OK;
}

static void do_refresh_space(void)
{
    if (!sd_svc_io_begin()) {
        return;
    }
    uint64_t total_b = 0, free_b = 0;
    read_space_unlocked(&total_b, &free_b);
    sd_svc_io_end();

    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (card && total_b > 0) {
        cur_status.total_bytes = total_b;
        cur_status.free_bytes = free_b;
    }
    sd_state_t st = cur_status.state;
    xSemaphoreGive(state_lock);
    hub_events_post(HUB_EVT_SD_CHANGED, (int)st);
}

static void sd_worker_task(void *arg)
{
    do_mount();

    while (true) {
        sd_req_t req;
        if (xQueueReceive(req_queue, &req, pdMS_TO_TICKS(SD_HEALTH_POLL_MS)) == pdTRUE) {
            esp_err_t res = ESP_OK;
            if (req.kind == SD_REQ_MOUNT) {
                res = do_mount();
            } else if (req.kind == SD_REQ_EJECT) {
                res = do_eject();
            } else if (req.kind == SD_REQ_FINISH_REMOVAL) {
                finish_surprise_removal();
            } else if (req.kind == SD_REQ_REFRESH_SPACE) {
                do_refresh_space();
            }
            if (req.result) {
                *req.result = res;
            }
            if (req.done) {
                xSemaphoreGive(req.done);
            }
            continue;
        }

        // M4: acquire an internal check lease atomically so I/O cannot race sdmmc_get_status(),
        // and require SD_HEALTH_FAIL_LIMIT consecutive failures before marking surprise removal.
        sdmmc_card_t *chk_card = NULL;
        xSemaphoreTake(state_lock, portMAX_DELAY);
        if (card && io_active == 0 && !ejecting && !removal_pending) {
            io_active = 1;
            chk_card = card;
        }
        xSemaphoreGive(state_lock);

        if (chk_card) {
            esp_err_t st = sdmmc_get_status(chk_card);
            bool trigger_remove = false;
            xSemaphoreTake(state_lock, portMAX_DELAY);
            io_active--;
            if (st == ESP_OK) {
                health_fail_streak = 0;
                if (io_active == 0 && card && !ejecting && !removal_pending) {
                    cur_status.state = SD_STATE_MOUNTED;
                }
            } else if (++health_fail_streak >= SD_HEALTH_FAIL_LIMIT) {
                removal_pending = true;
                trigger_remove = true;
            }
            xSemaphoreGive(state_lock);

            if (st != ESP_OK) {
                ESP_LOGW(TAG, "SD status check failed (%d/%d): %s",
                         health_fail_streak, SD_HEALTH_FAIL_LIMIT, esp_err_to_name(st));
            }
            if (trigger_remove) {
                finish_surprise_removal();
            }
        } else if (removal_pending) {
            finish_surprise_removal();
        }
    }
}

static esp_err_t enqueue_req(sd_req_kind_t kind, bool wait)
{
    if (!req_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    SemaphoreHandle_t done = wait ? xSemaphoreCreateBinary() : NULL;
    esp_err_t res = ESP_OK;
    sd_req_t req = {
        .kind = kind,
        .done = done,
        .result = wait ? &res : NULL,
    };
    if (xQueueSend(req_queue, &req, pdMS_TO_TICKS(1000)) != pdTRUE) {
        if (done) {
            vSemaphoreDelete(done);
        }
        return ESP_ERR_TIMEOUT;
    }
    if (done) {
        xSemaphoreTake(done, portMAX_DELAY);
        vSemaphoreDelete(done);
    }
    return res;
}

/* ---------- Public API ---------- */

esp_err_t sd_svc_start(void)
{
    if (req_queue) {
        return ESP_OK;
    }
    state_lock = xSemaphoreCreateMutex();
    req_queue = xQueueCreate(6, sizeof(sd_req_t));
    ESP_RETURN_ON_FALSE(state_lock && req_queue, ESP_ERR_NO_MEM, TAG, "alloc failed");
    BaseType_t ok = xTaskCreate(sd_worker_task, "sd_worker", SD_WORKER_STACK, NULL, SD_WORKER_PRIO, NULL);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task create failed");
    return ESP_OK;
}

esp_err_t sd_svc_mount(bool wait)
{
    return enqueue_req(SD_REQ_MOUNT, wait);
}

esp_err_t sd_svc_eject(bool wait)
{
    return enqueue_req(SD_REQ_EJECT, wait);
}

bool sd_svc_io_begin(void)
{
    if (!state_lock) {
        return false;
    }
    xSemaphoreTake(state_lock, portMAX_DELAY);
    bool ok = (card != NULL && !ejecting && !removal_pending);
    if (ok) {
        io_active++;
        cur_status.state = SD_STATE_BUSY;
    }
    xSemaphoreGive(state_lock);
    return ok;
}

void sd_svc_io_end(void)
{
    if (!state_lock) {
        return;
    }
    bool need_finish = false;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (io_active > 0) {
        io_active--;
    }
    if (io_active == 0) {
        if (removal_pending) {
            need_finish = true;
        } else if (card && !ejecting) {
            cur_status.state = SD_STATE_MOUNTED;
        }
    }
    xSemaphoreGive(state_lock);

    if (need_finish) {
        enqueue_req(SD_REQ_FINISH_REMOVAL, false);
    }
}

void sd_svc_get_status(sd_status_t *out)
{
    if (!state_lock) {
        memset(out, 0, sizeof(*out));
        out->state = SD_STATE_NO_CARD;
        return;
    }
    xSemaphoreTake(state_lock, portMAX_DELAY);
    *out = cur_status;
    xSemaphoreGive(state_lock);
}

bool sd_svc_is_mounted(void)
{
    sd_status_t st;
    sd_svc_get_status(&st);
    return st.state == SD_STATE_MOUNTED || st.state == SD_STATE_BUSY;
}

void sd_svc_refresh_space(void)
{
    enqueue_req(SD_REQ_REFRESH_SPACE, false);
}

/* ---------- Console commands & Phase 1 stress tests ---------- */

static void run_stress_mount(int cycles)
{
    if (cycles < 1) {
        cycles = 1;
    }
    printf("heap before: int=%u psram=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    int passed = 0;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < cycles; i++) {
        esp_err_t e1 = sd_svc_eject(true);
        esp_err_t e2 = sd_svc_mount(true);
        if (e1 == ESP_OK && e2 == ESP_OK && sd_svc_is_mounted()) {
            passed++;
        } else {
            printf("cycle %d failed: eject=%s mount=%s\n", i + 1, esp_err_to_name(e1), esp_err_to_name(e2));
            break;
        }
        if ((i + 1) % 20 == 0) {
            printf("mount/eject progress: %d/%d OK\n", i + 1, cycles);
            fflush(stdout);
        }
    }
    int64_t ms = (esp_timer_get_time() - t0) / 1000;
    printf("stress_mount: %d/%d passed in %lld ms\n", passed, cycles, (long long)ms);
    printf("heap after:  int=%u psram=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void run_stress_io(int total_mb)
{
    if (total_mb < 1) {
        total_mb = 1;
    }
    if (!sd_svc_io_begin()) {
        printf("SD not mounted\n");
        return;
    }

    const size_t buf_sz = 32768;
    const size_t file_mb = 32;
    uint8_t *buf = heap_caps_malloc(buf_sz, MALLOC_CAP_SPIRAM);
    if (!buf) {
        sd_svc_io_end();
        printf("OOM\n");
        return;
    }

    psa_crypto_init();
    const char *path = SD_SVC_ROOT_DIR "/logs/stress_io.bin";
    int64_t t0 = esp_timer_get_time();
    int done_mb = 0;
    bool all_ok = true;
    uint32_t seed = 0x12345678;

    while (done_mb < total_mb && all_ok) {
        int pass_mb = (total_mb - done_mb) > (int)file_mb ? (int)file_mb : (total_mb - done_mb);
        size_t pass_bytes = (size_t)pass_mb * 1024 * 1024;

        psa_hash_operation_t w_hash = PSA_HASH_OPERATION_INIT;
        psa_hash_setup(&w_hash, PSA_ALG_SHA_256);

        FILE *f = fopen(path, "wb");
        if (!f) {
            printf("fopen write failed (errno %d)\n", errno);
            psa_hash_abort(&w_hash);
            all_ok = false;
            break;
        }
        size_t written = 0;
        while (written < pass_bytes) {
            uint32_t *w = (uint32_t *)buf;
            for (size_t i = 0; i < buf_sz / 4; i++) {
                seed = seed * 1664525u + 1013904223u;
                w[i] = seed;
            }
            size_t chunk = (pass_bytes - written) < buf_sz ? (pass_bytes - written) : buf_sz;
            if (fwrite(buf, 1, chunk, f) != chunk) {
                printf("fwrite short at %u MB\n", (unsigned)(done_mb + written / (1024 * 1024)));
                all_ok = false;
                break;
            }
            psa_hash_update(&w_hash, buf, chunk);
            written += chunk;
        }
        fflush(f);
        fclose(f);

        uint8_t sha_w[32], sha_r[32];
        size_t sha_len = 0;
        psa_hash_finish(&w_hash, sha_w, sizeof(sha_w), &sha_len);
        if (!all_ok) {
            break;
        }

        psa_hash_operation_t r_hash = PSA_HASH_OPERATION_INIT;
        psa_hash_setup(&r_hash, PSA_ALG_SHA_256);
        f = fopen(path, "rb");
        if (!f) {
            printf("fopen read failed\n");
            psa_hash_abort(&r_hash);
            all_ok = false;
            break;
        }
        size_t rd = 0;
        while (rd < pass_bytes) {
            size_t chunk = (pass_bytes - rd) < buf_sz ? (pass_bytes - rd) : buf_sz;
            if (fread(buf, 1, chunk, f) != chunk) {
                printf("fread short\n");
                all_ok = false;
                break;
            }
            psa_hash_update(&r_hash, buf, chunk);
            rd += chunk;
        }
        fclose(f);
        psa_hash_finish(&r_hash, sha_r, sizeof(sha_r), &sha_len);

        if (!all_ok || memcmp(sha_w, sha_r, 32) != 0) {
            printf("SHA-256 mismatch on pass at %d MB!\n", done_mb);
            all_ok = false;
            break;
        }
        done_mb += pass_mb;
        printf("stress_io: %d/%d MB verified (SHA-256 match)\n", done_mb, total_mb);
        fflush(stdout);
    }

    remove(path);
    free(buf);
    sd_svc_io_end();

    double secs = (esp_timer_get_time() - t0) / 1000000.0;
    printf("stress_io: %s (%d MB write+read+SHA256 in %.1f s, avg %.2f MB/s rw)\n",
           all_ok ? "PASS" : "FAIL", done_mb, secs, secs > 0 ? (done_mb * 2.0) / secs : 0.0);
}

static void cmd_sd(const char *args)
{
    if (strcmp(args, "status") == 0 || *args == '\0') {
        sd_status_t st;
        sd_svc_get_status(&st);
        printf("state=%s freq=%lu kHz name='%s' free=%llu MB total=%llu MB\n",
               sd_state_name(st.state), (unsigned long)st.freq_khz, st.card_name,
               (unsigned long long)(st.free_bytes / (1024 * 1024)),
               (unsigned long long)(st.total_bytes / (1024 * 1024)));
    } else if (strcmp(args, "mount") == 0) {
        esp_err_t err = sd_svc_mount(true);
        printf("mount -> %s\n", esp_err_to_name(err));
    } else if (strcmp(args, "eject") == 0) {
        esp_err_t err = sd_svc_eject(true);
        printf("eject -> %s\n", esp_err_to_name(err));
    } else if (strncmp(args, "stress_mount", 12) == 0) {
        int n = 100;
        sscanf(args + 12, "%d", &n);
        run_stress_mount(n);
    } else if (strncmp(args, "stress_io", 9) == 0) {
        int mb = 64;
        sscanf(args + 9, "%d", &mb);
        run_stress_io(mb);
    } else {
        printf("usage: sd [status|mount|eject|stress_mount N|stress_io MB]\n");
    }
}

void sd_svc_register_console(void)
{
    hub_cmd_register("sd", cmd_sd);
}
