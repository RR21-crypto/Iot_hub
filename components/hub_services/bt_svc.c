/*
 * Bluetooth Low Energy service (NimBLE) with HID over GATT (Keyboard + Media) and persistent
 * bonding, plus Anna Hub's Info/Message service. See bt_svc.h.
 */
#include <sys/lock.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "nvs.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "hub_cmd.h"
#include "hub_config.h"
#include "hub_events.h"
#include "services/ota_svc.h"
#include "services/time_svc.h"
#include "services/wifi_svc.h"
#include "services/bt_svc.h"

void ble_store_config_init(void);

static const char *TAG = "bt_svc";

#define NVS_NS      "bt"
#define NVS_KEY_ON  "on"        // the user's choice, restored after a restart

// 128-bit UUIDs, written little-endian: 414e4e41-xxxx-4875-6200-000000000000 ("ANNA ... Hub")
#define ANNA_UUID(x)    BLE_UUID128_INIT(0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x62, \
                                         0x75, 0x48, (x), 0x00, 0x41, 0x4e, 0x4e, 0x41)
static const ble_uuid128_t svc_uuid  = ANNA_UUID(0x01);
static const ble_uuid128_t info_uuid = ANNA_UUID(0x02);
static const ble_uuid128_t msg_uuid  = ANNA_UUID(0x03);

#define BLE_MIN_DMA_FREE        (46 * 1024)     // stack takes ~38.6 KB + working room
#define HID_APPEARANCE_KEYBOARD 0x03C1
#define HID_RELEASE_US          30000           // 30 ms key hold before automatic release

#define UUID_SVC_DEV_INFO       0x180A
#define UUID_CHR_PNP_ID         0x2A50
#define UUID_SVC_BATTERY        0x180F
#define UUID_CHR_BATTERY_LEVEL  0x2A19
#define UUID_SVC_HID            0x1812
#define UUID_CHR_HID_INFO       0x2A4A
#define UUID_CHR_REPORT_MAP     0x2A4B
#define UUID_CHR_HID_CTRL_PT    0x2A4C
#define UUID_CHR_REPORT         0x2A4D
#define UUID_CHR_PROTOCOL_MODE  0x2A4E
#define UUID_DSC_USER_DESC      0x2901
#define UUID_DSC_REPORT_REF     0x2908

// Composite USB HID Report Descriptor:
//   Report ID 1: Standard 8-byte Keyboard (modifiers, reserved, 6 keycodes)
//   Report ID 2: 2-byte Consumer Control (16-bit media usage: Play/Pause, Mute, Vol+/-, Next/Prev)
static const uint8_t hid_report_map[] = {
    // Keyboard (Report ID 1)
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x06,       // Usage (Keyboard)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1)
    0x05, 0x07,       //   Usage Page (Keyboard/Keypad)
    0x19, 0xE0,       //   Usage Minimum (Left Control)
    0x29, 0xE7,       //   Usage Maximum (Right GUI)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x01,       //   Logical Maximum (1)
    0x75, 0x01,       //   Report Size (1)
    0x95, 0x08,       //   Report Count (8)
    0x81, 0x02,       //   Input (Data, Variable, Absolute)
    0x95, 0x01,       //   Report Count (1)
    0x75, 0x08,       //   Report Size (8)
    0x81, 0x01,       //   Input (Constant) - reserved byte
    0x95, 0x06,       //   Report Count (6)
    0x75, 0x08,       //   Report Size (8)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x65,       //   Logical Maximum (101)
    0x05, 0x07,       //   Usage Page (Keyboard/Keypad)
    0x19, 0x00,       //   Usage Minimum (0)
    0x29, 0x65,       //   Usage Maximum (101)
    0x81, 0x00,       //   Input (Data, Array)
    0xC0,             // End Collection

    // Consumer Control / Media (Report ID 2)
    0x05, 0x0C,       // Usage Page (Consumer)
    0x09, 0x01,       // Usage (Consumer Control)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x02,       //   Report ID (2)
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x03, //   Logical Maximum (0x03FF)
    0x19, 0x00,       //   Usage Minimum (0)
    0x2A, 0xFF, 0x03, //   Usage Maximum (0x03FF)
    0x75, 0x10,       //   Report Size (16)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x00,       //   Input (Data, Array)
    0xC0,             // End Collection
};

static const uint8_t pnp_id[7]      = { 0x02, 0xE5, 0x02, 0x01, 0xA0, 0x00, 0x02 }; // USB VID 0x02E5
static const uint8_t hid_info[4]    = { 0x11, 0x01, 0x00, 0x03 }; // HID v1.11, remote wake + normally conn
static const uint8_t ref_kb[2]      = { 0x01, 0x01 };             // Report ID 1, Input
static const uint8_t ref_media[2]   = { 0x02, 0x01 };             // Report ID 2, Input

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bt_svc_status_t status;          // guarded by lock
static char message[BT_SVC_MESSAGE_LEN + 1];
static bool stack_started;
static bool stack_broken;               // could not be freed: only a restart helps
static _lock_t api_lock;                // one bt_svc_set_enabled() at a time
static bool synced;                     // host and controller are ready
static uint8_t own_addr_type;
static uint16_t conn_handle = BLE_HS_CONN_HANDLE_NONE;

static uint8_t hid_proto_mode = 1;      // 1 = Report Protocol
static uint8_t kb_report[8];
static uint8_t media_report[2];
static uint16_t hid_kb_handle;
static uint16_t hid_media_handle;
static bool hid_kb_sub;
static bool hid_media_sub;
static esp_timer_handle_t release_timer;
static bool release_is_media;

static void advertise(void);

/* ---------- HID report notifications ---------- */

static esp_err_t notify_report(uint16_t val_handle, const uint8_t *data, size_t len)
{
    uint16_t ch = conn_handle;
    if (!stack_started || ch == BLE_HS_CONN_HANDLE_NONE || val_handle == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (!om) {
        return ESP_ERR_NO_MEM;
    }
    int rc = ble_gatts_notify_custom(ch, val_handle, om);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

static void release_cb(void *arg)
{
    uint8_t zero[8] = { 0 };
    portENTER_CRITICAL(&lock);
    bool is_media = release_is_media;
    if (is_media) {
        memset(media_report, 0, sizeof(media_report));
    } else {
        memset(kb_report, 0, sizeof(kb_report));
    }
    portEXIT_CRITICAL(&lock);
    if (is_media) {
        notify_report(hid_media_handle, zero, sizeof(media_report));
    } else {
        notify_report(hid_kb_handle, zero, sizeof(kb_report));
    }
}

/* ---------- GATT ---------- */

static int hid_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    if (uuid == UUID_CHR_PNP_ID) {
        return os_mbuf_append(ctxt->om, pnp_id, sizeof(pnp_id)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (uuid == UUID_CHR_BATTERY_LEVEL) {
        uint8_t level = 100;
        return os_mbuf_append(ctxt->om, &level, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (uuid == UUID_CHR_HID_INFO) {
        return os_mbuf_append(ctxt->om, hid_info, sizeof(hid_info)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (uuid == UUID_CHR_REPORT_MAP) {
        return os_mbuf_append(ctxt->om, hid_report_map, sizeof(hid_report_map)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (uuid == UUID_CHR_PROTOCOL_MODE) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            return os_mbuf_append(ctxt->om, &hid_proto_mode, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        uint16_t len = 0;
        ble_hs_mbuf_to_flat(ctxt->om, &hid_proto_mode, 1, &len);
        return 0;
    }
    if (uuid == UUID_CHR_HID_CTRL_PT) {
        return 0;
    }
    if (uuid == UUID_CHR_REPORT) {
        if (arg == (void *)1) {
            return os_mbuf_append(ctxt->om, kb_report, sizeof(kb_report)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return os_mbuf_append(ctxt->om, media_report, sizeof(media_report)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int report_ref_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    return os_mbuf_append(ctxt->om, arg, 2) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int anna_chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ble_uuid_cmp(ctxt->chr->uuid, &info_uuid.u) == 0 && ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        char text[96];
        struct tm now;
        bool have_time = time_svc_now(&now);
        snprintf(text, sizeof(text), "%s %s | %02d:%02d:%02d | up %lus", APP_DISPLAY_NAME,
                 esp_app_get_description()->version, have_time ? now.tm_hour : 0,
                 have_time ? now.tm_min : 0, have_time ? now.tm_sec : 0,
                 (unsigned long)(esp_timer_get_time() / 1000000));
        return os_mbuf_append(ctxt->om, text, strlen(text)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ble_uuid_cmp(ctxt->chr->uuid, &msg_uuid.u) == 0 && ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        char buf[BT_SVC_MESSAGE_LEN + 1];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, BT_SVC_MESSAGE_LEN, &len) != 0) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        buf[len] = '\0';
        portENTER_CRITICAL(&lock);
        memcpy(message, buf, len + 1);
        portEXIT_CRITICAL(&lock);
        ESP_LOGI(TAG, "message: %s", buf);
        hub_events_post(HUB_EVT_BT_MESSAGE, 0);
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int desc_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    const char *name = arg;
    return os_mbuf_append(ctxt->om, name, strlen(name)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static const struct ble_gatt_svc_def gatt_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC_DEV_INFO),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(UUID_CHR_PNP_ID), .access_cb = hid_access, .flags = BLE_GATT_CHR_F_READ },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC_BATTERY),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(UUID_CHR_BATTERY_LEVEL), .access_cb = hid_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC_HID),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(UUID_CHR_HID_INFO), .access_cb = hid_access, .flags = BLE_GATT_CHR_F_READ },
            { .uuid = BLE_UUID16_DECLARE(UUID_CHR_REPORT_MAP), .access_cb = hid_access, .flags = BLE_GATT_CHR_F_READ },
            { .uuid = BLE_UUID16_DECLARE(UUID_CHR_HID_CTRL_PT), .access_cb = hid_access, .flags = BLE_GATT_CHR_F_WRITE_NO_RSP },
            { .uuid = BLE_UUID16_DECLARE(UUID_CHR_PROTOCOL_MODE), .access_cb = hid_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_REPORT),
                .access_cb = hid_access,
                .arg = (void *)1,
                .val_handle = &hid_kb_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(UUID_DSC_REPORT_REF), .att_flags = BLE_ATT_F_READ,
                      .access_cb = report_ref_access, .arg = (void *)ref_kb },
                    { 0 },
                },
            },
            {
                .uuid = BLE_UUID16_DECLARE(UUID_CHR_REPORT),
                .access_cb = hid_access,
                .arg = (void *)2,
                .val_handle = &hid_media_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(UUID_DSC_REPORT_REF), .att_flags = BLE_ATT_F_READ,
                      .access_cb = report_ref_access, .arg = (void *)ref_media },
                    { 0 },
                },
            },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &info_uuid.u,
                .access_cb = anna_chr_access,
                .flags = BLE_GATT_CHR_F_READ,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(UUID_DSC_USER_DESC), .att_flags = BLE_ATT_F_READ,
                      .access_cb = desc_access, .arg = "Info" },
                    { 0 },
                },
            },
            {
                .uuid = &msg_uuid.u,
                .access_cb = anna_chr_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(UUID_DSC_USER_DESC), .att_flags = BLE_ATT_F_READ,
                      .access_cb = desc_access, .arg = "Message (text shown on screen)" },
                    { 0 },
                },
            },
            { 0 },
        },
    },
    { 0 },
};

/* ---------- GAP ---------- */

static void update_status(bool connected, const ble_addr_t *peer)
{
    portENTER_CRITICAL(&lock);
    status.connected = connected;
    status.hid_ready = connected && (hid_kb_sub || hid_media_sub);
    if (connected && peer) {
        snprintf(status.peer, sizeof(status.peer), "%02X:%02X:%02X:%02X:%02X:%02X",
                 peer->val[5], peer->val[4], peer->val[3], peer->val[2], peer->val[1], peer->val[0]);
    } else if (!connected) {
        status.peer[0] = '\0';
    }
    portEXIT_CRITICAL(&lock);
    hub_events_post(HUB_EVT_BT_CHANGED, connected);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            conn_handle = event->connect.conn_handle;
            hid_kb_sub = false;
            hid_media_sub = false;
            ble_gap_conn_find(conn_handle, &desc);
            update_status(true, &desc.peer_id_addr);
            ESP_LOGI(TAG, "connected to %s", status.peer);
            ble_gap_security_initiate(conn_handle);
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected, reason %d", event->disconnect.reason);
        if (release_timer) {
            esp_timer_stop(release_timer);
        }
        conn_handle = BLE_HS_CONN_HANDLE_NONE;
        hid_kb_sub = false;
        hid_media_sub = false;
        update_status(false, NULL);
        advertise();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI(TAG, "encryption status=%d", event->enc_change.status);
        if (conn_handle != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(conn_handle, &desc) == 0) {
            update_status(true, &desc.peer_id_addr);
        }
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == hid_kb_handle) {
            hid_kb_sub = event->subscribe.cur_notify != 0;
        } else if (event->subscribe.attr_handle == hid_media_handle) {
            hid_media_sub = event->subscribe.cur_notify != 0;
        }
        ESP_LOGI(TAG, "HID subscribe kb=%d media=%d", hid_kb_sub, hid_media_sub);
        if (conn_handle != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(conn_handle, &desc) == 0) {
            update_status(true, &desc.peer_id_addr);
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        // Replace old bond when peer re-pairs (e.g. Windows forgot the device)
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    if (!synced || !status.enabled || conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    static const ble_uuid16_t hid_uuid = BLE_UUID16_INIT(UUID_SVC_HID);
    struct ble_hs_adv_fields fields = { 0 };
    const char *name = ble_svc_gap_device_name();
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids16 = (ble_uuid16_t *)&hid_uuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    fields.appearance = HID_APPEARANCE_KEYBOARD;
    fields.appearance_is_present = 1;
    fields.name = (uint8_t *)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields failed: %d", rc);
        return;
    }
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv start failed: %d", rc);
    } else {
        ESP_LOGI(TAG, "advertising HID keyboard as \"%s\"", name);
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &own_addr_type);
    synced = true;
    advertise();
}

static void on_reset(int reason)
{
    synced = false;
    ESP_LOGW(TAG, "BLE host reset, reason %d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();      // returns only after nimble_port_stop()
    nimble_port_freertos_deinit();
}

static void stack_free(void)
{
    esp_err_t err = nimble_port_deinit();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble deinit failed: %s", esp_err_to_name(err));
        stack_broken = true;
    }
}

static esp_err_t stack_start(void)
{
    if (stack_broken || ota_svc_is_updating()) {
        ESP_LOGW(TAG, "not started: %s", stack_broken ? "restart needed" : "firmware update running");
        return ESP_ERR_INVALID_STATE;
    }
    size_t dma_free = heap_caps_get_free_size(MALLOC_CAP_DMA);
    if (dma_free < BLE_MIN_DMA_FREE) {
        ESP_LOGW(TAG, "not started: %u B internal RAM free, %u needed", (unsigned)dma_free, BLE_MIN_DMA_FREE);
        return ESP_ERR_NO_MEM;
    }
    if (!release_timer) {
        const esp_timer_create_args_t args = { .callback = release_cb, .name = "hid_rel" };
        ESP_ERROR_CHECK(esp_timer_create(&args, &release_timer));
    }
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble init failed: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_appearance_set(HID_APPEARANCE_KEYBOARD);
    if (ble_gatts_count_cfg(gatt_services) != 0 || ble_gatts_add_svcs(gatt_services) != 0) {
        ESP_LOGE(TAG, "GATT setup failed");
        stack_free();
        return ESP_FAIL;
    }
    ble_svc_gap_device_name_set(APP_DISPLAY_NAME);
    nimble_port_freertos_init(host_task);
    if (!xTaskGetHandle("nimble_host")) {
        ESP_LOGE(TAG, "no memory for the host task");
        stack_free();
        return ESP_ERR_NO_MEM;
    }
    stack_started = true;
    return ESP_OK;
}

static esp_err_t stack_stop(void)
{
    int64_t t0 = esp_timer_get_time();
    if (release_timer) {
        esp_timer_stop(release_timer);
    }
    esp_err_t err = nimble_port_stop();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble stop failed: %d", err);
        return err;
    }
    synced = false;
    stack_started = false;
    conn_handle = BLE_HS_CONN_HANDLE_NONE;
    hid_kb_sub = false;
    hid_media_sub = false;
    stack_free();
    portENTER_CRITICAL(&lock);
    status.connected = false;
    status.hid_ready = false;
    status.peer[0] = '\0';
    portEXIT_CRITICAL(&lock);
    ESP_LOGI(TAG, "stack freed in %d ms", (int)((esp_timer_get_time() - t0) / 1000));
    return ESP_OK;
}

/* ---------- API ---------- */

static esp_err_t set_enabled(bool enabled)
{
    esp_err_t ret = ESP_OK;
    status.enabled = enabled;
    if (enabled) {
        wifi_svc_set_ble_coex(true);
        if (!stack_started) {
            esp_err_t err = stack_start();
            if (err != ESP_OK) {
                status.enabled = false;
                wifi_svc_set_ble_coex(false);
                return err;
            }
        } else {
            advertise();
        }
        ESP_LOGI(TAG, "on");
    } else if (stack_started) {
        ble_gap_adv_stop();
        ret = stack_stop();
        if (ret == ESP_OK) {
            wifi_svc_set_ble_coex(false);
            ESP_LOGI(TAG, "off");
        }
    } else {
        wifi_svc_set_ble_coex(false);
    }
    hub_events_post(HUB_EVT_BT_CHANGED, status.connected);
    return ret;
}

static void save_choice(bool on)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, NVS_KEY_ON, on);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "on/off not saved: %s", esp_err_to_name(err));
    }
}

esp_err_t bt_svc_set_enabled(bool enabled)
{
    _lock_acquire(&api_lock);
    esp_err_t err = set_enabled(enabled);
    if (err == ESP_OK) {
        save_choice(enabled);
    }
    _lock_release(&api_lock);
    return err;
}

esp_err_t bt_svc_restore(void)
{
    nvs_handle_t nvs;
    uint8_t on = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, NVS_KEY_ON, &on);
        nvs_close(nvs);
    }
    if (!on) {
        return ESP_OK;
    }
    _lock_acquire(&api_lock);
    esp_err_t err = set_enabled(true);      // a failure keeps the choice for the next restart
    _lock_release(&api_lock);
    return err;
}

bool bt_svc_is_enabled(void)
{
    return status.enabled;
}

void bt_svc_get_status(bt_svc_status_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = status;
    portEXIT_CRITICAL(&lock);
}

bool bt_svc_hid_ready(void)
{
    portENTER_CRITICAL(&lock);
    bool r = status.hid_ready;
    portEXIT_CRITICAL(&lock);
    return r;
}

esp_err_t bt_svc_hid_send_key(uint8_t modifiers, uint8_t keycode)
{
    if (!bt_svc_hid_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t rpt[8] = { modifiers, 0, keycode, 0, 0, 0, 0, 0 };
    esp_timer_stop(release_timer);
    portENTER_CRITICAL(&lock);
    memcpy(kb_report, rpt, sizeof(kb_report));
    release_is_media = false;
    portEXIT_CRITICAL(&lock);
    esp_err_t err = notify_report(hid_kb_handle, rpt, sizeof(rpt));
    if (err == ESP_OK) {
        esp_timer_start_once(release_timer, HID_RELEASE_US);
    }
    return err;
}

esp_err_t bt_svc_hid_send_media(uint16_t usage)
{
    if (!bt_svc_hid_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t rpt[2] = { (uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8) };
    esp_timer_stop(release_timer);
    portENTER_CRITICAL(&lock);
    memcpy(media_report, rpt, sizeof(media_report));
    release_is_media = true;
    portEXIT_CRITICAL(&lock);
    esp_err_t err = notify_report(hid_media_handle, rpt, sizeof(rpt));
    if (err == ESP_OK) {
        esp_timer_start_once(release_timer, HID_RELEASE_US);
    }
    return err;
}

esp_err_t bt_svc_clear_bonds(void)
{
    if (!stack_started) {
        return ESP_ERR_INVALID_STATE;
    }
    int rc = ble_store_clear();
    ESP_LOGI(TAG, "cleared BLE bonds (rc=%d)", rc);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

size_t bt_svc_get_message(char *buf, size_t len)
{
    portENTER_CRITICAL(&lock);
    strlcpy(buf, message, len);
    portEXIT_CRITICAL(&lock);
    return strlen(buf);
}

static void cmd_bt(const char *args)
{
    if (strcasecmp(args, "on") == 0) {
        esp_err_t err = bt_svc_set_enabled(true);
        printf("bt on: %s\n", esp_err_to_name(err));
    } else if (strcasecmp(args, "off") == 0) {
        esp_err_t err = bt_svc_set_enabled(false);
        printf("bt off: %s\n", esp_err_to_name(err));
    } else if (strcasecmp(args, "clear") == 0) {
        printf("bt clear: %s\n", esp_err_to_name(bt_svc_clear_bonds()));
    } else {
        bt_svc_status_t st;
        bt_svc_get_status(&st);
        printf("bt: enabled=%d connected=%d hid_ready=%d peer=%s\n",
               st.enabled, st.connected, st.hid_ready, st.peer[0] ? st.peer : "-");
    }
}

void bt_svc_register_console(void)
{
    hub_cmd_register("bt", cmd_bt);
}
