/*
 * Signed firmware update (ECDSA P-256 + SHA-256), PIN rate limiting, and safe rollback.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/pk.h"
#include "psa/crypto.h"
#include "main.h"
#include "core/app_sm.h"
#include "services/dev_console.h"
#include "ota_pubkey.h"
#include "ota_svc.h"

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
    ESP_LOGI(TAG, "OTA PIN rotated");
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

    char query[32], value[8];
    bool match = httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK
                 && httpd_query_key_value(query, "code", value, sizeof(value)) == ESP_OK
                 && strlen(value) == 4
                 && ct_equal_4(value, pin_code);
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

    // Signed message = sha256[32] || board_id[32] || payload_size(le32)
    uint8_t sign_msg[68];
    memcpy(sign_msg, hdr->sha256, 32);
    memcpy(sign_msg + 32, hdr->board_id, 32);
    sign_msg[64] = (uint8_t)(hdr->payload_size & 0xFF);
    sign_msg[65] = (uint8_t)((hdr->payload_size >> 8) & 0xFF);
    sign_msg[66] = (uint8_t)((hdr->payload_size >> 16) & 0xFF);
    sign_msg[67] = (uint8_t)((hdr->payload_size >> 24) & 0xFF);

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
    "<title>" APP_DISPLAY_NAME " Signed Update</title><style>"
    "body{font-family:sans-serif;background:#12101a;color:#eee;max-width:420px;margin:40px auto;padding:0 16px}"
    "h1{color:#b388ff}input,button{font-size:16px;margin:8px 0;width:100%%;box-sizing:border-box;padding:10px}"
    "button{background:#b388ff;border:0;border-radius:8px;color:#12101a;font-weight:bold}"
    "progress{width:100%%;height:20px}</style></head><body>"
    "<h1>" APP_DISPLAY_NAME " Update</h1><p>Current version: <b>%s</b></p>"
    "<p>Signed firmware package (.aota):</p><input type='file' id='f' accept='.aota'>"
    "<p>Code on the screen (Settings &gt; Update firmware):</p><input id='c' inputmode='numeric' maxlength='4'>"
    "<button onclick='up()'>Upload</button><progress id='p' value='0' max='100'></progress><p id='s'></p>"
    "<script>function up(){var f=document.getElementById('f').files[0],c=document.getElementById('c').value,"
    "s=document.getElementById('s'),p=document.getElementById('p');p.value=0;"
    "if(!f){s.textContent='Choose a signed .aota file first';return}"
    "if(!/^[0-9]{4}$/.test(c)){s.textContent='Enter the 4-digit code from the screen first';return}"
    "fetch('/check?code='+c).then(function(r){if(r.status===429){s.textContent='Too many attempts. Wait 30 s and check the new code.';return}"
    "if(!r.ok){s.textContent='Wrong code.';return}"
    "var x=new XMLHttpRequest();x.open('POST','/update?code='+c);"
    "x.upload.onprogress=function(e){p.value=e.loaded*100/e.total};"
    "x.onload=function(){s.textContent=x.responseText};x.onerror=function(){s.textContent='Connection failed'};"
    "s.textContent='Uploading...';x.send(f)}).catch(function(){s.textContent='Connection failed'})}"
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

static esp_err_t fail_http(httpd_req_t *req, esp_ota_handle_t ota, psa_hash_operation_t *hash_op,
                           const char *status, const char *msg)
{
    ESP_LOGE(TAG, "%s", msg);
    if (hash_op) {
        psa_hash_abort(hash_op);
    }
    if (ota) {
        esp_ota_abort(ota);
    }
    app_sm_post(APP_EVT_OTA_PROGRESS, -1);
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
        got += (size_t)n;
    }
    return 0;
}

static esp_err_t update_post(httpd_req_t *req)
{
    pin_result_t pr = verify_pin_query(req);
    if (pr == PIN_LOCKED) {
        return fail_http(req, 0, NULL, "429 Too Many Requests", "Too many wrong codes. Wait 30 s.");
    }
    if (pr == PIN_WRONG) {
        return fail_http(req, 0, NULL, "403 Forbidden", "Wrong code.");
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || req->content_len <= sizeof(anna_ota_hdr_t)) {
        return fail_http(req, 0, NULL, "400 Bad Request", "Missing or truncated .aota package.");
    }

    anna_ota_hdr_t hdr;
    if (recv_exact(req, &hdr, sizeof(hdr)) != 0) {
        return fail_http(req, 0, NULL, "400 Bad Request", "Failed to read package header.");
    }

    const char *err_msg = "Invalid package.";
    if (!validate_header(&hdr, part->size, &err_msg)) {
        return fail_http(req, 0, NULL, "403 Forbidden", err_msg);
    }
    if ((size_t)req->content_len != sizeof(hdr) + hdr.payload_size) {
        return fail_http(req, 0, NULL, "400 Bad Request", "Package length does not match header.");
    }

    if (psa_crypto_init() != PSA_SUCCESS) {
        return fail_http(req, 0, NULL, "500 Internal Server Error", "Crypto init failed.");
    }
    psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        return fail_http(req, 0, NULL, "500 Internal Server Error", "SHA-256 setup failed.");
    }

    esp_ota_handle_t ota = 0;
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
        return fail_http(req, 0, &hash_op, "500 Internal Server Error", "Could not start OTA write.");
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
            return fail_http(req, ota, &hash_op, "400 Bad Request", "Upload interrupted.");
        }
        if (psa_hash_update(&hash_op, buf, (size_t)n) != PSA_SUCCESS) {
            return fail_http(req, ota, &hash_op, "500 Internal Server Error", "Hash update failed.");
        }
        if (esp_ota_write(ota, buf, (size_t)n) != ESP_OK) {
            return fail_http(req, ota, &hash_op, "500 Internal Server Error", "Flash write failed.");
        }
        remaining -= (size_t)n;
        int pct = (int)((hdr.payload_size - remaining) * 100 / hdr.payload_size);
        if (pct / 5 != last_pct / 5 && pct < 100) {
            app_sm_post(APP_EVT_OTA_PROGRESS, pct);
            last_pct = pct;
        }
    }

    uint8_t computed_sha[32];
    size_t sha_len = 0;
    if (psa_hash_finish(&hash_op, computed_sha, sizeof(computed_sha), &sha_len) != PSA_SUCCESS || sha_len != 32) {
        return fail_http(req, ota, NULL, "500 Internal Server Error", "SHA-256 finalize failed.");
    }
    if (!verify_signature(&hdr, computed_sha, &err_msg)) {
        return fail_http(req, ota, NULL, "403 Forbidden", err_msg);
    }

    if (esp_ota_end(ota) != ESP_OK) {
        app_sm_post(APP_EVT_OTA_PROGRESS, -1);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Invalid ESP-IDF image.");
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        app_sm_post(APP_EVT_OTA_PROGRESS, -1);
        return httpd_resp_send_500(req);
    }

    app_sm_post(APP_EVT_OTA_PROGRESS, 100);
    httpd_resp_sendstr(req, "Verified & installed! Restarting...");
    ESP_LOGI(TAG, "signed OTA OK, restarting");
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return ESP_OK;
}

/* ---------- Local file install (MicroSD / LittleFS) ---------- */

esp_err_t ota_svc_install_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "cannot open %s", path);
        return ESP_ERR_NOT_FOUND;
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        fclose(f);
        return ESP_ERR_NOT_FOUND;
    }

    anna_ota_hdr_t hdr;
    if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return ESP_ERR_INVALID_SIZE;
    }

    const char *err_msg = "Invalid package";
    if (!validate_header(&hdr, part->size, &err_msg)) {
        ESP_LOGE(TAG, "%s: %s", path, err_msg);
        fclose(f);
        return ESP_ERR_INVALID_ARG;
    }

    if (psa_crypto_init() != PSA_SUCCESS) {
        fclose(f);
        return ESP_FAIL;
    }
    psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        fclose(f);
        return ESP_FAIL;
    }

    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) {
        psa_hash_abort(&hash_op);
        fclose(f);
        return err;
    }

    uint8_t *buf = malloc(OTA_BUF_SIZE);
    if (!buf) {
        esp_ota_abort(ota);
        psa_hash_abort(&hash_op);
        fclose(f);
        return ESP_ERR_NO_MEM;
    }

    size_t remaining = hdr.payload_size;
    while (remaining > 0) {
        size_t chunk = remaining < OTA_BUF_SIZE ? remaining : OTA_BUF_SIZE;
        size_t n = fread(buf, 1, chunk, f);
        if (n != chunk) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        if (psa_hash_update(&hash_op, buf, n) != PSA_SUCCESS) {
            err = ESP_FAIL;
            break;
        }
        err = esp_ota_write(ota, buf, n);
        if (err != ESP_OK) {
            break;
        }
        remaining -= n;
    }
    free(buf);
    fclose(f);

    if (err != ESP_OK) {
        esp_ota_abort(ota);
        psa_hash_abort(&hash_op);
        return err;
    }

    uint8_t computed_sha[32];
    size_t sha_len = 0;
    if (psa_hash_finish(&hash_op, computed_sha, sizeof(computed_sha), &sha_len) != PSA_SUCCESS || sha_len != 32) {
        esp_ota_abort(ota);
        return ESP_FAIL;
    }
    if (!verify_signature(&hdr, computed_sha, &err_msg)) {
        ESP_LOGE(TAG, "%s: %s", path, err_msg);
        esp_ota_abort(ota);
        return ESP_ERR_INVALID_STATE;
    }

    err = esp_ota_end(ota);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_ota_set_boot_partition(part);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "verified %s and set boot partition %s", path, part->label);
    }
    return err;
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
    httpd_register_uri_handler(server, &page);
    httpd_register_uri_handler(server, &check);
    httpd_register_uri_handler(server, &update);
    ESP_LOGI(TAG, "signed OTA page ready, code %s", pin_code);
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
        printf("running=%s ver=%s state=%d pending=%d server=%d code=%s\n",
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
            0x30,0x45,0x02,0x20,0x08,0x21,0x92,0x01,0xe9,0x14,0x18,0xef,0x5f,0x6f,0xba,0xac,
            0x00,0x66,0xa6,0x39,0x2b,0xdd,0x1c,0x8a,0x60,0x05,0x7c,0xce,0x54,0x7e,0xcd,0xb0,
            0x1a,0x28,0xd8,0xca,0x02,0x21,0x00,0xaa,0xe9,0xb9,0x3c,0xd8,0x69,0x31,0x0f,0x26,
            0xed,0xa8,0x73,0xac,0x5e,0xfc,0x76,0x38,0xe2,0x6a,0xd6,0xbc,0xe9,0x7a,0x6d,0xb4,
            0x4a,0x2b,0xf1,0x5a,0x57,0xc9,0xc7
        };
        memcpy(h.sha256, ok_sha, 32);
        memcpy(h.sig, ok_sig, sizeof(ok_sig));
        bool r4 = verify_signature(&h, ok_sha, &msg);   // real OpenSSL ECDSA sig accepted
        h.sig[10] ^= 0x01;
        bool r5 = !verify_signature(&h, ok_sha, &msg);  // 1-bit tampered sig rejected
        printf("ota_selftest: bad_magic=%s wrong_board=%s valid_hdr=%s valid_sig=%s bad_sig=%s => %s\n",
               r1 ? "OK" : "FAIL", r2 ? "OK" : "FAIL", r3 ? "OK" : "FAIL",
               r4 ? "OK" : "FAIL", r5 ? "OK" : "FAIL",
               (r1 && r2 && r3 && r4 && r5) ? "PASS" : "FAIL");
    } else if (strcmp(args, "boot_next") == 0) {
        const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
        esp_err_t err = next ? esp_ota_set_boot_partition(next) : ESP_ERR_NOT_FOUND;
        printf("set_boot_partition(%s) -> %s\n", next ? next->label : "?", esp_err_to_name(err));
        if (err == ESP_OK) {
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(150));
            esp_restart();
        }
    } else {
        printf("usage: ota [status|rollback|install <path>|selftest|boot_next]\n");
    }
}

void ota_svc_register_console(void)
{
    dev_console_register("ota", cmd_ota);
}
