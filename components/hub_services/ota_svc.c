/*
 * Signed firmware update (ECDSA P-256 + SHA-256), PIN rate limiting, and safe rollback.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/pk.h"
#include "psa/crypto.h"
#include "hub_config.h"
#include "hub_cmd.h"
#include "hub_events.h"
#include "services/sd_svc.h"
#include "ota_pubkey.h"
#include "services/ota_svc.h"

static const char *TAG = "ota_svc";

#define OTA_BUF_SIZE            4096
#define OTA_RECV_RETRIES        5
#define OTA_PIN_MAX_FAILS       5
#define OTA_PIN_LOCKOUT_US      (30LL * 1000 * 1000)

#define ANNA_OTA_MAGIC          "ANNAOTA1"
#define ANNA_OTA_HEADER_VER     1
#define ANNA_OTA_MAX_SIG_LEN    72

typedef struct __attribute__((packed)) {
    char     magic[8];
    uint16_t header_ver;
    uint16_t flags;
    uint32_t payload_size;
    char     board_id[32];
    uint8_t  sha256[32];
    uint16_t sig_len;
    uint16_t reserved;
    uint8_t  sig[ANNA_OTA_MAX_SIG_LEN];
} anna_ota_hdr_t;

_Static_assert(sizeof(anna_ota_hdr_t) == 156, "anna_ota_hdr_t size mismatch");

static httpd_handle_t server;
static char pin_code[5];
static int pin_failures;
static int64_t pin_locked_until_us;

static void rotate_pin(void)
{
    snprintf(pin_code, sizeof(pin_code), "%04u", (unsigned)(esp_random() % 10000));
    ESP_LOGI(TAG, "OTA PIN rotated (view on screen in Settings)");
}

static bool ct_equal_4(const char *a, const char *b)
{
    uint8_t diff = 0;
    for (int i = 0; i < 4; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0 && a[4] == '\0' && b[4] == '\0';
}

typedef enum {
    PIN_OK,
    PIN_WRONG,
    PIN_LOCKED,
} pin_result_t;

static pin_result_t verify_pin_query(httpd_req_t *req)
{
    int64_t now = esp_timer_get_time();
    if (now < pin_locked_until_us) {
        return PIN_LOCKED;
    }

    char query[320], value[8] = { 0 };
    bool has_val = (httpd_req_get_hdr_value_str(req, "X-Anna-Pin", value, sizeof(value)) == ESP_OK);
    if (!has_val && httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        has_val = (httpd_query_key_value(query, "code", value, sizeof(value)) == ESP_OK);
    }
    bool match = has_val && strlen(value) == 4 && ct_equal_4(value, pin_code);
    if (match) {
        pin_failures = 0;
        return PIN_OK;
    }

    pin_failures++;
    ESP_LOGW(TAG, "wrong OTA PIN (%d/%d)", pin_failures, OTA_PIN_MAX_FAILS);
    if (pin_failures >= OTA_PIN_MAX_FAILS) {
        pin_failures = 0;
        pin_locked_until_us = now + OTA_PIN_LOCKOUT_US;
        rotate_pin();
        return PIN_LOCKED;
    }
    return PIN_WRONG;
}

static void invalidate_rejected_slot(const esp_partition_t *part)
{
    if (!part) {
        return;
    }
    // Erase first flash sector so a rejected/tampered image can never remain bootable
    esp_err_t err = esp_partition_erase_range(part, 0, 4096);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "failed to erase rejected slot %s header: %s", part->label, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "erased header of rejected slot %s", part->label);
    }
}

static bool validate_header(const anna_ota_hdr_t *hdr, size_t max_part_size, const char **err_msg)
{
    if (memcmp(hdr->magic, ANNA_OTA_MAGIC, 8) != 0) {
        *err_msg = "Invalid package: signed .aota file required.";
        return false;
    }
    if (hdr->header_ver != ANNA_OTA_HEADER_VER) {
        *err_msg = "Unsupported OTA package version.";
        return false;
    }
    if (hdr->board_id[31] != '\0' || strcmp(hdr->board_id, ANNA_OTA_BOARD_ID) != 0) {
        *err_msg = "Wrong target board ID.";
        return false;
    }
    if (hdr->payload_size == 0 || hdr->payload_size > max_part_size) {
        *err_msg = "Firmware payload size does not fit.";
        return false;
    }
    if (hdr->sig_len == 0 || hdr->sig_len > ANNA_OTA_MAX_SIG_LEN) {
        *err_msg = "Invalid signature length.";
        return false;
    }
    return true;
}

static bool verify_signature(const anna_ota_hdr_t *hdr, const uint8_t computed_sha[32], const char **err_msg)
{
    if (memcmp(hdr->sha256, computed_sha, 32) != 0) {
        *err_msg = "SHA-256 mismatch (corrupted transfer).";
        return false;
    }

    if (psa_crypto_init() != PSA_SUCCESS) {
        *err_msg = "Crypto init failed.";
        return false;
    }

    // Signed message = header_ver(le16) || flags(le16) || payload_size(le32) || board_id[32] || sha256[32]
    uint8_t sign_msg[72];
    sign_msg[0] = (uint8_t)(hdr->header_ver & 0xFF);
    sign_msg[1] = (uint8_t)((hdr->header_ver >> 8) & 0xFF);
    sign_msg[2] = (uint8_t)(hdr->flags & 0xFF);
    sign_msg[3] = (uint8_t)((hdr->flags >> 8) & 0xFF);
    sign_msg[4] = (uint8_t)(hdr->payload_size & 0xFF);
    sign_msg[5] = (uint8_t)((hdr->payload_size >> 8) & 0xFF);
    sign_msg[6] = (uint8_t)((hdr->payload_size >> 16) & 0xFF);
    sign_msg[7] = (uint8_t)((hdr->payload_size >> 24) & 0xFF);
    memcpy(sign_msg + 8, hdr->board_id, 32);
    memcpy(sign_msg + 40, hdr->sha256, 32);

    uint8_t msg_digest[32];
    size_t digest_len = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, sign_msg, sizeof(sign_msg),
                         msg_digest, sizeof(msg_digest), &digest_len) != PSA_SUCCESS || digest_len != 32) {
        *err_msg = "Hash computation failed.";
        return false;
    }

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int rc = mbedtls_pk_parse_public_key(&pk, (const unsigned char *)ANNA_OTA_PUBKEY_PEM,
                                         sizeof(ANNA_OTA_PUBKEY_PEM));
    if (rc != 0) {
        mbedtls_pk_free(&pk);
        ESP_LOGE(TAG, "public key parse failed: -0x%04x", (unsigned)(-rc));
        *err_msg = "Public key error.";
        return false;
    }

    rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, msg_digest, sizeof(msg_digest),
                           hdr->sig, hdr->sig_len);
    mbedtls_pk_free(&pk);
    if (rc != 0) {
        ESP_LOGW(TAG, "ECDSA signature verification failed: -0x%04x", (unsigned)(-rc));
        *err_msg = "Invalid firmware signature.";
        return false;
    }
    return true;
}

/* ---------- Web page ---------- */

static const char page_fmt[] =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>" APP_DISPLAY_NAME " Hub</title><style>"
    "body{font-family:sans-serif;background:#12101a;color:#eee;max-width:440px;margin:28px auto;padding:0 16px}"
    "h1,h2{color:#7cc4e0}input,select,button{font-size:16px;margin:6px 0;width:100%%;box-sizing:border-box;padding:10px;border-radius:8px}"
    "button{background:#3585ad;border:0;color:#fff;font-weight:bold;cursor:pointer}"
    ".box{background:#1b252c;padding:14px;border-radius:12px;margin:14px 0}"
    "progress{width:100%%;height:18px}</style></head><body>"
    "<h1>" APP_DISPLAY_NAME "</h1><p>Version: <b>%s</b></p>"
    "<p>4-digit PIN (Settings &gt; Update or Store &gt; Editions):</p>"
    "<input id='c' inputmode='numeric' maxlength='4' placeholder='0000'>"
    "<div class='box'><h2>Send Notification</h2>"
    "<input id='nt' maxlength='24' placeholder='Title (e.g. Phone, WA)'>"
    "<input id='nb' maxlength='100' placeholder='Message to display on board'>"
    "<button onclick='sendn()'>Send Notification</button><p id='ns'></p></div>"
    "<div class='box'><h2>Upload to MicroSD</h2>"
    "<select id='d'><option value='gallery'>Gallery (/sdcard/anna/gallery)</option>"
    "<option value='packs'>Stream Deck Packs (/sdcard/anna/packs)</option>"
    "<option value='firmware'>Firmware Editions (/sdcard/anna/firmware)</option></select>"
    "<input type='file' id='sf' multiple>"
    "<button onclick='upsd()'>Upload to MicroSD</button><p id='ss'></p></div>"
    "<div class='box'><h2>Signed Firmware Update (.aota)</h2>"
    "<input type='file' id='f' accept='.aota'>"
    "<button onclick='up()'>Upload Firmware</button><progress id='p' value='0' max='100'></progress><p id='s'></p></div>"
    "<script>"
    "function up(){var f=document.getElementById('f').files[0],c=document.getElementById('c').value,"
    "s=document.getElementById('s'),p=document.getElementById('p');p.value=0;"
    "if(!f){s.textContent='Choose a signed .aota file first';return}"
    "if(!/^[0-9]{4}$/.test(c)){s.textContent='Enter the 4-digit PIN first';return}"
    "fetch('/check',{headers:{'X-Anna-Pin':c}}).then(function(r){if(r.status===429){s.textContent='Locked 30s. Check new PIN.';return}"
    "if(!r.ok){s.textContent='Wrong PIN.';return}"
    "var x=new XMLHttpRequest();x.open('POST','/update');x.setRequestHeader('X-Anna-Pin',c);"
    "x.upload.onprogress=function(e){p.value=e.loaded*100/e.total};"
    "x.onload=function(){s.textContent=x.responseText};x.onerror=function(){s.textContent='Connection failed'};"
    "s.textContent='Uploading...';x.send(f)})}"
    "async function upsd(){var fs=document.getElementById('sf').files,c=document.getElementById('c').value,"
    "d=document.getElementById('d').value,s=document.getElementById('ss');"
    "if(!fs.length){s.textContent='Choose file(s) first';return}"
    "if(!/^[0-9]{4}$/.test(c)){s.textContent='Enter the 4-digit PIN first';return}"
    "for(var i=0;i<fs.length;i++){s.textContent='Uploading '+fs[i].name+' ('+(i+1)+'/'+fs.length+')...';"
    "var r=await fetch('/sd-upload?dir='+d+'&name='+encodeURIComponent(fs[i].name),{method:'POST',headers:{'X-Anna-Pin':c},body:fs[i]});"
    "if(!r.ok){s.textContent=await r.text();return}}s.textContent='Uploaded '+fs.length+' file(s) to MicroSD!';}"
    "async function sendn(){var c=document.getElementById('c').value,t=document.getElementById('nt').value||'Phone',"
    "b=document.getElementById('nb').value,s=document.getElementById('ns');"
    "if(!b){s.textContent='Enter a message first';return}"
    "if(!/^[0-9]{4}$/.test(c)){s.textContent='Enter the 4-digit PIN first';return}"
    "var r=await fetch('/notify?title='+encodeURIComponent(t),{method:'POST',headers:{'X-Anna-Pin':c},body:b});"
    "s.textContent=r.ok?'Notification sent!':await r.text();}"
    "</script></body></html>";

static esp_err_t page_get(httpd_req_t *req)
{
    char *page = malloc(sizeof(page_fmt) + 32);
    if (!page) {
        return httpd_resp_send_500(req);
    }
    int len = snprintf(page, sizeof(page_fmt) + 32, page_fmt, esp_app_get_description()->version);
    httpd_resp_set_type(req, "text/html");
    esp_err_t ret = httpd_resp_send(req, page, len);
    free(page);
    return ret;
}

static esp_err_t check_get(httpd_req_t *req)
{
    pin_result_t r = verify_pin_query(req);
    if (r == PIN_LOCKED) {
        httpd_resp_set_status(req, "429 Too Many Requests");
    } else if (r == PIN_WRONG) {
        httpd_resp_set_status(req, "403 Forbidden");
    }
    return httpd_resp_sendstr(req, "");
}

static volatile bool updating;
static SemaphoreHandle_t ota_mutex;
static char last_err_msg[64];

static void set_ota_err(const char *msg)
{
    strlcpy(last_err_msg, msg ? msg : "Update failed", sizeof(last_err_msg));
}

static bool ota_lock_try(void)
{
    if (!ota_mutex) {
        ota_mutex = xSemaphoreCreateMutex();
        if (!ota_mutex) {
            return false;
        }
    }
    if (xSemaphoreTake(ota_mutex, 0) != pdTRUE) {
        return false;
    }
    updating = true;
    last_err_msg[0] = '\0';
    return true;
}

static void ota_unlock(void)
{
    updating = false;
    if (ota_mutex) {
        xSemaphoreGive(ota_mutex);
    }
}

const char *ota_svc_last_error(void)
{
    return last_err_msg[0] ? last_err_msg : NULL;
}

static esp_err_t fail_http(httpd_req_t *req, const esp_partition_t *wipe_part, esp_ota_handle_t ota,
                           psa_hash_operation_t *hash_op, bool notify_ui,
                           const char *status, const char *msg)
{
    ESP_LOGE(TAG, "%s", msg);
    if (hash_op) {
        psa_hash_abort(hash_op);
    }
    if (ota) {
        esp_ota_abort(ota);
    }
    if (wipe_part) {
        invalidate_rejected_slot(wipe_part);
    }
    if (notify_ui) {
        set_ota_err(msg);
        hub_events_post(HUB_EVT_OTA_PROGRESS, -1);
    }
    httpd_resp_set_status(req, status);
    return httpd_resp_sendstr(req, msg);
}

static int recv_exact(httpd_req_t *req, void *dst, size_t len)
{
    uint8_t *p = dst;
    size_t got = 0;
    int retries = 0;
    while (got < len) {
        int n = httpd_req_recv(req, (char *)(p + got), len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++retries <= OTA_RECV_RETRIES) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        retries = 0;
        got += (size_t)n;
    }
    return 0;
}

static esp_err_t receive_update(httpd_req_t *req)
{
    pin_result_t pr = verify_pin_query(req);
    if (pr == PIN_LOCKED) {
        // Do not post UI error on unauthenticated PIN failures
        return fail_http(req, NULL, 0, NULL, false, "429 Too Many Requests", "Too many wrong codes. Wait 30 s.");
    }
    if (pr == PIN_WRONG) {
        return fail_http(req, NULL, 0, NULL, false, "403 Forbidden", "Wrong code.");
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || req->content_len <= sizeof(anna_ota_hdr_t)) {
        return fail_http(req, NULL, 0, NULL, true, "400 Bad Request", "Missing or truncated .aota package.");
    }

    anna_ota_hdr_t hdr;
    if (recv_exact(req, &hdr, sizeof(hdr)) != 0) {
        return fail_http(req, NULL, 0, NULL, true, "400 Bad Request", "Failed to read package header.");
    }

    const char *err_msg = "Invalid package.";
    if (!validate_header(&hdr, part->size, &err_msg)) {
        return fail_http(req, NULL, 0, NULL, true, "403 Forbidden", err_msg);
    }
    if ((size_t)req->content_len != sizeof(hdr) + hdr.payload_size) {
        return fail_http(req, NULL, 0, NULL, true, "400 Bad Request", "Package length does not match header.");
    }

    if (psa_crypto_init() != PSA_SUCCESS) {
        return fail_http(req, NULL, 0, NULL, true, "500 Internal Server Error", "Crypto init failed.");
    }
    psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        return fail_http(req, NULL, 0, NULL, true, "500 Internal Server Error", "SHA-256 setup failed.");
    }

    esp_ota_handle_t ota = 0;
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
        return fail_http(req, NULL, 0, &hash_op, true, "500 Internal Server Error", "Could not start OTA write.");
    }
    ESP_LOGI(TAG, "receiving signed %u bytes into %s", (unsigned)hdr.payload_size, part->label);

    static uint8_t buf[OTA_BUF_SIZE];
    size_t remaining = hdr.payload_size;
    int retries = 0, last_pct = -1;
    while (remaining > 0) {
        size_t chunk = remaining < sizeof(buf) ? remaining : sizeof(buf);
        int n = httpd_req_recv(req, (char *)buf, chunk);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++retries <= OTA_RECV_RETRIES) {
            continue;
        }
        if (n <= 0) {
            return fail_http(req, part, ota, &hash_op, true, "400 Bad Request", "Upload interrupted.");
        }
        retries = 0;
        if (psa_hash_update(&hash_op, buf, (size_t)n) != PSA_SUCCESS) {
            return fail_http(req, part, ota, &hash_op, true, "500 Internal Server Error", "Hash update failed.");
        }
        if (esp_ota_write(ota, buf, (size_t)n) != ESP_OK) {
            return fail_http(req, part, ota, &hash_op, true, "500 Internal Server Error", "Flash write failed.");
        }
        remaining -= (size_t)n;
        int pct = (int)((hdr.payload_size - remaining) * 100 / hdr.payload_size);
        if (pct / 5 != last_pct / 5 && pct < 100) {
            hub_events_post(HUB_EVT_OTA_PROGRESS, pct);
            last_pct = pct;
        }
    }

    uint8_t computed_sha[32];
    size_t sha_len = 0;
    if (psa_hash_finish(&hash_op, computed_sha, sizeof(computed_sha), &sha_len) != PSA_SUCCESS || sha_len != 32) {
        return fail_http(req, part, ota, NULL, true, "500 Internal Server Error", "SHA-256 finalize failed.");
    }
    if (!verify_signature(&hdr, computed_sha, &err_msg)) {
        return fail_http(req, part, ota, NULL, true, "403 Forbidden", err_msg);
    }

    if (esp_ota_end(ota) != ESP_OK) {
        invalidate_rejected_slot(part);
        set_ota_err("Invalid firmware image");
        hub_events_post(HUB_EVT_OTA_PROGRESS, -1);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Invalid ESP-IDF image.");
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        invalidate_rejected_slot(part);
        set_ota_err("Could not switch boot slot");
        hub_events_post(HUB_EVT_OTA_PROGRESS, -1);
        return httpd_resp_send_500(req);
    }

    hub_events_post(HUB_EVT_OTA_PROGRESS, 100);
    httpd_resp_sendstr(req, "Verified & installed! Restarting...");
    ESP_LOGI(TAG, "signed OTA OK, restarting");
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t update_post(httpd_req_t *req)
{
    if (!ota_lock_try()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "An update is already running.");
    }
    esp_err_t err = receive_update(req);    // restarts the board when the update is installed
    ota_unlock();
    return err;
}

bool ota_svc_is_updating(void)
{
    return updating;
}

/* ---------- Local file install (MicroSD / LittleFS) ---------- */

static bool is_sd_path(const char *path)
{
    size_t n = strlen(SD_SVC_MOUNT_POINT);
    return strncmp(path, SD_SVC_MOUNT_POINT, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static esp_err_t install_file(const char *path)
{
    bool sd_lease = false;
    if (is_sd_path(path)) {
        if (!sd_svc_io_begin()) {
            set_ota_err("MicroSD card not available");
            ESP_LOGE(TAG, "SD not available for %s", path);
            return ESP_ERR_INVALID_STATE;
        }
        sd_lease = true;
    }

    FILE *f = NULL;
    uint8_t *buf = NULL;
    esp_ota_handle_t ota = 0;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    bool wrote_flash = false;
    psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
    bool hash_active = false;
    esp_err_t err = ESP_FAIL;

    if (!part) {
        set_ota_err("No update partition");
        err = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }

    f = fopen(path, "rb");
    if (!f) {
        set_ota_err("Cannot open update file");
        ESP_LOGE(TAG, "cannot open %s", path);
        err = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }

    anna_ota_hdr_t hdr;
    if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        set_ota_err("Update file is too short");
        err = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    const char *err_msg = "Invalid package";
    if (!validate_header(&hdr, part->size, &err_msg)) {
        set_ota_err(err_msg);
        ESP_LOGE(TAG, "%s: %s", path, err_msg);
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        err = ESP_FAIL;
        goto cleanup;
    }
    hash_active = true;

    err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) {
        goto cleanup;
    }
    wrote_flash = true;

    buf = malloc(OTA_BUF_SIZE);
    if (!buf) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    size_t remaining = hdr.payload_size;
    while (remaining > 0) {
        size_t chunk = remaining < OTA_BUF_SIZE ? remaining : OTA_BUF_SIZE;
        size_t n = fread(buf, 1, chunk, f);
        if (n != chunk) {
            err = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        if (psa_hash_update(&hash_op, buf, n) != PSA_SUCCESS) {
            err = ESP_FAIL;
            goto cleanup;
        }
        err = esp_ota_write(ota, buf, n);
        if (err != ESP_OK) {
            goto cleanup;
        }
        remaining -= n;
    }

    uint8_t computed_sha[32];
    size_t sha_len = 0;
    hash_active = false;
    if (psa_hash_finish(&hash_op, computed_sha, sizeof(computed_sha), &sha_len) != PSA_SUCCESS || sha_len != 32) {
        err = ESP_FAIL;
        goto cleanup;
    }
    if (!verify_signature(&hdr, computed_sha, &err_msg)) {
        set_ota_err(err_msg);
        ESP_LOGE(TAG, "%s: %s", path, err_msg);
        err = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    err = esp_ota_end(ota);
    ota = 0;
    if (err != ESP_OK) {
        set_ota_err("Invalid firmware image");
        goto cleanup;
    }
    err = esp_ota_set_boot_partition(part);
    if (err == ESP_OK) {
        wrote_flash = false;
        ESP_LOGI(TAG, "verified %s and set boot partition %s", path, part->label);
    } else {
        set_ota_err("Could not switch boot slot");
    }

cleanup:
    if (hash_active) {
        psa_hash_abort(&hash_op);
    }
    if (ota) {
        esp_ota_abort(ota);
    }
    if (err != ESP_OK && wrote_flash) {
        invalidate_rejected_slot(part);
    }
    free(buf);
    if (f) {
        fclose(f);
    }
    if (sd_lease) {
        sd_svc_io_end();
    }
    if (err != ESP_OK && !last_err_msg[0]) {
        set_ota_err("Update file failed");
    }
    return err;
}

esp_err_t ota_svc_install_file(const char *path)
{
    if (!ota_lock_try()) {
        set_ota_err("An update is already running");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = install_file(path);
    ota_unlock();
    return err;
}

static bool safe_sd_name(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n > 48 || strstr(s, "..") != NULL) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static esp_err_t sd_upload_post(httpd_req_t *req)
{
    pin_result_t pin = verify_pin_query(req);
    if (pin == PIN_LOCKED) {
        httpd_resp_set_status(req, "429 Too Many Requests");
        return httpd_resp_sendstr(req, "Too many wrong PINs. Wait 30 s.");
    }
    if (pin == PIN_WRONG) {
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "Wrong PIN.");
    }
    if (!sd_svc_is_mounted()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "MicroSD not mounted.");
    }

    char query[128], dir[16] = { 0 }, name[64] = { 0 };
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "dir", dir, sizeof(dir)) != ESP_OK ||
        httpd_query_key_value(query, "name", name, sizeof(name)) != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Missing dir or name.");
    }
    bool dir_ok = strcmp(dir, "gallery") == 0 || strcmp(dir, "packs") == 0 ||
                  strcmp(dir, "firmware") == 0 || strcmp(dir, "logs") == 0;
    if (!dir_ok || !safe_sd_name(name)) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Invalid folder or filename.");
    }
    if (req->content_len <= 0 || req->content_len > 8 * 1024 * 1024) {
        httpd_resp_set_status(req, "413 Content Too Large");
        return httpd_resp_sendstr(req, "File empty or over 8 MB.");
    }
    if (!sd_svc_io_begin()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "MicroSD busy.");
    }

    char dest[128], tmp[136];
    snprintf(dest, sizeof(dest), SD_SVC_ROOT_DIR "/%s/%s", dir, name);
    snprintf(tmp, sizeof(tmp), "%s.tmp", dest);

    uint8_t *buf = malloc(OTA_BUF_SIZE);
    FILE *f = buf ? fopen(tmp, "wb") : NULL;
    esp_err_t err = ESP_OK;
    size_t rem = (size_t)req->content_len;
    int retries = 0;
    if (!buf || !f) {
        err = ESP_ERR_NO_MEM;
    }
    while (err == ESP_OK && rem > 0) {
        size_t chunk = rem < OTA_BUF_SIZE ? rem : OTA_BUF_SIZE;
        int n = httpd_req_recv(req, (char *)buf, chunk);
        if (n <= 0) {
            if (n == HTTPD_SOCK_ERR_TIMEOUT && ++retries <= OTA_RECV_RETRIES) {
                continue;
            }
            err = ESP_FAIL;
            break;
        }
        retries = 0;
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
            err = ESP_FAIL;
            break;
        }
        rem -= (size_t)n;
    }
    if (f) {
        bool flush_ok = (err == ESP_OK) && (fflush(f) == 0) && (ferror(f) == 0);
        if (flush_ok) {
            fsync(fileno(f));
        }
        if (fclose(f) != 0 || !flush_ok) {
            err = ESP_FAIL;
        }
    }
    free(buf);
    if (err == ESP_OK) {
        char bak[136];
        snprintf(bak, sizeof(bak), "%s.bak", dest);
        struct stat st;
        bool had_old = (stat(dest, &st) == 0);
        if (had_old) {
            unlink(bak);
            if (rename(dest, bak) != 0) {
                unlink(tmp);
                err = ESP_FAIL;
            }
        }
        if (err == ESP_OK) {
            if (rename(tmp, dest) != 0) {
                if (had_old) {
                    rename(bak, dest);
                }
                unlink(tmp);
                err = ESP_FAIL;
            } else if (had_old) {
                unlink(bak);
            }
        }
    } else {
        unlink(tmp);
    }
    sd_svc_io_end();

    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "SD write failed.");
    }
    ESP_LOGI(TAG, "uploaded %s (%d B) to MicroSD", dest, req->content_len);
    sd_svc_refresh_space();
    return httpd_resp_sendstr(req, "OK");
}

#define NOTIFY_Q_LEN    4
typedef struct {
    char title[28];
    char body[200];
} notify_msg_t;

static portMUX_TYPE notify_lock = portMUX_INITIALIZER_UNLOCKED;
static notify_msg_t notify_q[NOTIFY_Q_LEN];
static int notify_head;
static int notify_count;

static void sanitize_notify_body(char *s)
{
    size_t len = strlen(s);
    // The body can be cut in the middle of a UTF-8 character: drop only an incomplete last one
    size_t lead = len;
    while (lead > 0 && ((unsigned char)s[lead - 1] & 0xC0) == 0x80) {
        lead--;
    }
    if (lead > 0) {
        unsigned char c = (unsigned char)s[lead - 1];
        size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (len - (lead - 1) < need) {
            len = lead - 1;
        }
    }
    size_t w = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n' || c == '\t' || c >= 0x20) {
            s[w++] = (char)c;
        }
    }
    s[w] = '\0';
}

static void url_decode_into(const char *src, char *dst, size_t dst_sz)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '+') {
            dst[j++] = ' ';
        } else if (src[i] == '%' && src[i + 1] && src[i + 2]) {
            char hex[3] = { src[i + 1], src[i + 2], 0 };
            char *end = NULL;
            unsigned long v = strtoul(hex, &end, 16);
            if (end == hex + 2) {
                if (v >= 0x20 && v <= 0x7E) {
                    dst[j++] = (char)v;
                }
                i += 2;
            }
        } else if ((unsigned char)src[i] >= 0x20) {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

bool ota_svc_take_notify(char *title, size_t title_sz, char *body, size_t body_sz)
{
    bool got = false;
    portENTER_CRITICAL(&notify_lock);
    if (notify_count > 0) {
        strlcpy(title, notify_q[notify_head].title, title_sz);
        strlcpy(body, notify_q[notify_head].body, body_sz);
        notify_head = (notify_head + 1) % NOTIFY_Q_LEN;
        notify_count--;
        got = true;
    }
    portEXIT_CRITICAL(&notify_lock);
    return got;
}

static esp_err_t notify_post(httpd_req_t *req)
{
    pin_result_t pin = verify_pin_query(req);
    if (pin == PIN_LOCKED) {
        httpd_resp_set_status(req, "429 Too Many Requests");
        return httpd_resp_sendstr(req, "Too many wrong PINs. Wait 30 s.");
    }
    if (pin == PIN_WRONG) {
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "Wrong PIN.");
    }
    if (req->content_len <= 0 || req->content_len > 256) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Message empty or too long.");
    }

    char raw_title[128] = { 0 };
    char query[320];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "title", raw_title, sizeof(raw_title));
    }

    char body_buf[200] = { 0 };
    size_t want = (size_t)req->content_len;
    if (want >= sizeof(body_buf)) {
        want = sizeof(body_buf) - 1;
    }
    size_t got = 0;
    int retries = 0;
    while (got < want) {
        int n = httpd_req_recv(req, body_buf + got, want - got);
        if (n <= 0) {
            if (n == HTTPD_SOCK_ERR_TIMEOUT && ++retries <= OTA_RECV_RETRIES) {
                continue;
            }
            httpd_resp_set_status(req, "408 Request Timeout");
            return httpd_resp_sendstr(req, "Read timed out.");
        }
        retries = 0;
        got += (size_t)n;
    }
    body_buf[got] = '\0';
    sanitize_notify_body(body_buf);
    if (!body_buf[0]) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Message empty.");
    }

    char decoded_title[28];
    url_decode_into(raw_title, decoded_title, sizeof(decoded_title));
    if (!decoded_title[0]) {
        strlcpy(decoded_title, "Phone", sizeof(decoded_title));
    }

    portENTER_CRITICAL(&notify_lock);
    int slot;
    if (notify_count < NOTIFY_Q_LEN) {
        slot = (notify_head + notify_count) % NOTIFY_Q_LEN;
        notify_count++;
    } else {
        // Queue full: drop oldest
        slot = notify_head;
        notify_head = (notify_head + 1) % NOTIFY_Q_LEN;
    }
    strlcpy(notify_q[slot].title, decoded_title, sizeof(notify_q[slot].title));
    strlcpy(notify_q[slot].body, body_buf, sizeof(notify_q[slot].body));
    portEXIT_CRITICAL(&notify_lock);

    hub_events_post(HUB_EVT_NOTIFY, 0);
    return httpd_resp_sendstr(req, "OK");
}

/* ---------- Public API & console ---------- */

esp_err_t ota_svc_start(void)
{
    if (server) {
        return ESP_OK;
    }
    rotate_pin();

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = 10;
    ESP_RETURN_ON_ERROR(httpd_start(&server, &cfg), TAG, "server start failed");

    const httpd_uri_t page = { .uri = "/", .method = HTTP_GET, .handler = page_get };
    const httpd_uri_t check = { .uri = "/check", .method = HTTP_GET, .handler = check_get };
    const httpd_uri_t update = { .uri = "/update", .method = HTTP_POST, .handler = update_post };
    const httpd_uri_t sd_up = { .uri = "/sd-upload", .method = HTTP_POST, .handler = sd_upload_post };
    const httpd_uri_t notif = { .uri = "/notify", .method = HTTP_POST, .handler = notify_post };
    httpd_register_uri_handler(server, &page);
    httpd_register_uri_handler(server, &check);
    httpd_register_uri_handler(server, &update);
    httpd_register_uri_handler(server, &sd_up);
    httpd_register_uri_handler(server, &notif);
    ESP_LOGI(TAG, "signed OTA & SD upload server started");
    return ESP_OK;
}

bool ota_svc_is_running(void)
{
    return server != NULL;
}

const char *ota_svc_code(void)
{
    return server ? pin_code : NULL;
}

bool ota_svc_is_pending_verify(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running && esp_ota_get_state_partition(running, &state) == ESP_OK
           && state == ESP_OTA_IMG_PENDING_VERIFY;
}

void ota_svc_mark_valid(void)
{
    if (ota_svc_is_pending_verify()) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "new firmware confirmed after health checks, rollback cancelled");
    }
}

static void cmd_ota(const char *args)
{
    if (strcmp(args, "status") == 0 || *args == '\0') {
        const esp_partition_t *run = esp_ota_get_running_partition();
        esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
        esp_ota_get_state_partition(run, &st);
        printf("running=%s ver=%s state=%d pending=%d server=%d pin=%s\n",
               run ? run->label : "?",
               esp_app_get_description()->version,
               (int)st,
               ota_svc_is_pending_verify() ? 1 : 0,
               server ? 1 : 0,
               server ? pin_code : "-");
    } else if (strcmp(args, "rollback") == 0) {
        if (!esp_ota_check_rollback_is_possible()) {
            printf("rollback not possible (no valid previous image)\n");
            return;
        }
        printf("marking invalid and rolling back...\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_ota_mark_app_invalid_rollback_and_reboot();
    } else if (strncmp(args, "install ", 8) == 0) {
        const char *path = args + 8;
        esp_err_t err = ota_svc_install_file(path);
        printf("install %s -> %s\n", path, esp_err_to_name(err));
    } else if (strcmp(args, "selftest") == 0) {
        const char *msg = NULL;
        anna_ota_hdr_t h = { 0 };
        bool r1 = !validate_header(&h, 0x400000, &msg); // bad magic rejected
        memcpy(h.magic, ANNA_OTA_MAGIC, 8);
        h.header_ver = ANNA_OTA_HEADER_VER;
        strlcpy(h.board_id, "wrong-board", sizeof(h.board_id));
        h.payload_size = 16;
        h.sig_len = 71;
        bool r2 = !validate_header(&h, 0x400000, &msg); // wrong board rejected
        strlcpy(h.board_id, ANNA_OTA_BOARD_ID, sizeof(h.board_id));
        bool r3 = validate_header(&h, 0x400000, &msg);  // valid header accepted
        static const uint8_t ok_sha[32] = {
            0x51,0x63,0x3a,0x57,0x41,0x76,0xd1,0x15,0x78,0x3d,0x31,0xb4,0xc0,0x5c,0xaf,0x84,
            0x04,0x06,0x07,0xe8,0xcb,0x5c,0x2f,0x36,0x24,0x57,0x94,0xf7,0x21,0x2c,0x1e,0x40
        };
        static const uint8_t ok_sig[71] = {
            0x30,0x45,0x02,0x20,0x15,0xcf,0x84,0xd7,0x34,0x4d,0x65,0x9d,0x20,0x91,0x34,0x8c,
            0x0f,0xec,0xf8,0xfb,0xa7,0xbf,0xab,0xf1,0xd5,0xc3,0x91,0x6d,0xc3,0x2a,0xd9,0x2d,
            0x5d,0x67,0x64,0x66,0x02,0x21,0x00,0xea,0xf9,0x7d,0x6b,0xe9,0x34,0xb7,0xd5,0xf7,
            0xea,0xb6,0xa5,0x74,0x97,0x9e,0x83,0x75,0x01,0xcc,0x30,0x9b,0xc5,0xbf,0x82,0x1e,
            0xd3,0x64,0x91,0xe2,0x16,0xe9,0x99
        };
        memcpy(h.sha256, ok_sha, 32);
        memcpy(h.sig, ok_sig, sizeof(ok_sig));
        bool r4 = verify_signature(&h, ok_sha, &msg);   // real OpenSSL ECDSA sig accepted
        h.flags = 1;
        bool r5 = !verify_signature(&h, ok_sha, &msg);  // tampered flags rejected
        h.flags = 0;
        h.sig[10] ^= 0x01;
        bool r6 = !verify_signature(&h, ok_sha, &msg);  // 1-bit tampered sig rejected
        printf("ota_selftest: bad_magic=%s wrong_board=%s valid_hdr=%s valid_sig=%s bad_flags=%s bad_sig=%s => %s\n",
               r1 ? "OK" : "FAIL", r2 ? "OK" : "FAIL", r3 ? "OK" : "FAIL",
               r4 ? "OK" : "FAIL", r5 ? "OK" : "FAIL", r6 ? "OK" : "FAIL",
               (r1 && r2 && r3 && r4 && r5 && r6) ? "PASS" : "FAIL");
    } else {
        printf("usage: ota [status|rollback|install <path>|selftest]\n");
    }
}

void ota_svc_register_console(void)
{
    hub_cmd_register("ota", cmd_ota);
}
