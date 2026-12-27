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
#define FAIL_MAX_PEERS          4
#define FAIL_WINDOW_US          (60LL * 1000000LL)
#define FAIL_LIMIT              3
#define FAIL_BLOCK_US           (5LL * 60LL * 1000000LL)
#define BONDED_ADV_MS           5000            // prioritize good bonded peers for 5 s after disconnect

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

typedef struct {
    ble_addr_t addr;
    int fails;
    int64_t last_us;
    int64_t blocked_until_us;
} fail_entry_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bt_svc_status_t status;          // guarded by lock
static char message[BT_SVC_MESSAGE_LEN + 1];
static char alert_msg[128];             // guarded by lock
static bool stack_started;
static bool stack_broken;               // could not be freed: only a restart helps
static _lock_t api_lock;                // one bt_svc_set_enabled() at a time
static bool synced;                     // host and controller are ready
static uint8_t own_addr_type;
static uint16_t conn_handle = BLE_HS_CONN_HANDLE_NONE;
static bool link_encrypted;
static fail_entry_t fail_tbl[FAIL_MAX_PEERS];
static bool prefer_bonded;
static int64_t pairing_until_us;
static esp_timer_handle_t pairing_timer;

static uint8_t hid_proto_mode = 1;      // 1 = Report Protocol
static uint8_t kb_report[8];
static uint8_t media_report[2];
static uint16_t hid_kb_handle;
static uint16_t hid_media_handle;
static bool hid_kb_sub;
static bool hid_media_sub;
static esp_timer_handle_t kb_release_timer;
static esp_timer_handle_t media_release_timer;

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

static void kb_release_cb(void *arg)
{
    (void)arg;
    uint8_t zero[8] = { 0 };
    portENTER_CRITICAL(&lock);
    memset(kb_report, 0, sizeof(kb_report));
    portEXIT_CRITICAL(&lock);
    notify_report(hid_kb_handle, zero, sizeof(kb_report));
}

static void media_release_cb(void *arg)
{
    (void)arg;
    uint8_t zero[2] = { 0 };
    portENTER_CRITICAL(&lock);
    memset(media_report, 0, sizeof(media_report));
    portEXIT_CRITICAL(&lock);
    notify_report(hid_media_handle, zero, sizeof(media_report));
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
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC,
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

static bool addr_eq(const ble_addr_t *a, const ble_addr_t *b)
{
    return a->type == b->type && memcmp(a->val, b->val, 6) == 0;
}

static bool pairing_is_open(void)
{
    return pairing_until_us > 0 && esp_timer_get_time() < pairing_until_us;
}

static fail_entry_t *fail_find(const ble_addr_t *addr, bool create)
{
    int empty = -1, oldest = 0;
    for (int i = 0; i < FAIL_MAX_PEERS; i++) {
        if (fail_tbl[i].last_us != 0 && addr_eq(&fail_tbl[i].addr, addr)) {
            return &fail_tbl[i];
        }
        if (fail_tbl[i].last_us == 0 && empty < 0) {
            empty = i;
        }
        if (fail_tbl[i].last_us < fail_tbl[oldest].last_us) {
            oldest = i;
        }
    }
    if (!create) {
        return NULL;
    }
    int slot = empty >= 0 ? empty : oldest;
    memset(&fail_tbl[slot], 0, sizeof(fail_tbl[slot]));
    fail_tbl[slot].addr = *addr;
    return &fail_tbl[slot];
}

static void fail_clear(const ble_addr_t *addr)
{
    fail_entry_t *e = fail_find(addr, false);
    if (e) {
        memset(e, 0, sizeof(*e));
    }
}

static bool peer_is_blocked(const ble_addr_t *addr)
{
    fail_entry_t *e = fail_find(addr, false);
    return e && e->blocked_until_us > 0 && esp_timer_get_time() < e->blocked_until_us;
}

static int get_good_bonds(ble_addr_t *out, int max)
{
    ble_addr_t all[8];
    int num = 0;
    if (ble_store_util_bonded_peers(all, &num, 8) != 0) {
        return 0;
    }
    int good = 0;
    for (int i = 0; i < num && good < max; i++) {
        if (!peer_is_blocked(&all[i])) {
            out[good++] = all[i];
        }
    }
    return good;
}

static bool peer_is_bonded(const ble_addr_t *addr, int *total_bonds)
{
    ble_addr_t all[8];
    int num = 0;
    if (ble_store_util_bonded_peers(all, &num, 8) != 0) {
        if (total_bonds) {
            *total_bonds = 0;
        }
        return false;
    }
    if (total_bonds) {
        *total_bonds = num;
    }
    for (int i = 0; i < num; i++) {
        if (addr_eq(&all[i], addr)) {
            return true;
        }
    }
    return false;
}

static void set_alert(const char *text)
{
    portENTER_CRITICAL(&lock);
    strlcpy(alert_msg, text, sizeof(alert_msg));
    portEXIT_CRITICAL(&lock);
}

// A device that still has an old pairing (removed here) tries again and again: tell the user how to fix it, once
static void note_rejected(const ble_addr_t *addr)
{
    static bool told;
    static ble_addr_t last;
    static int64_t first_us;
    static int tries;
    int64_t now = esp_timer_get_time();
    if (told) {
        return;
    }
    if (tries == 0 || !addr_eq(&last, addr) || now - first_us > FAIL_WINDOW_US) {
        last = *addr;
        first_us = now;
        tries = 0;
    }
    if (++tries >= FAIL_LIMIT) {
        told = true;
        set_alert("A device with an old pairing keeps trying. Remove 'Anna Hub' on it, then pair again in Settings > Bluetooth.");
        hub_events_post(HUB_EVT_BT_CHANGED, 0);
    }
}

static void update_status(bool connected, const ble_addr_t *peer)
{
    portENTER_CRITICAL(&lock);
    status.connected = connected;
    status.hid_ready = connected && (hid_kb_sub || hid_media_sub);
    status.pairing = pairing_is_open();
    if (connected && peer) {
        snprintf(status.peer, sizeof(status.peer), "%02X:%02X:%02X:%02X:%02X:%02X",
                 peer->val[5], peer->val[4], peer->val[3], peer->val[2], peer->val[1], peer->val[0]);
    } else if (!connected) {
        status.peer[0] = '\0';
    }
    portEXIT_CRITICAL(&lock);
    hub_events_post(HUB_EVT_BT_CHANGED, connected);
}

static void pairing_expired_cb(void *arg)
{
    (void)arg;
    pairing_until_us = 0;
    portENTER_CRITICAL(&lock);
    status.pairing = false;
    portEXIT_CRITICAL(&lock);
    hub_events_post(HUB_EVT_BT_CHANGED, status.connected);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            conn_handle = event->connect.conn_handle;
            link_encrypted = false;
            hid_kb_sub = false;
            hid_media_sub = false;
            if (ble_gap_conn_find(conn_handle, &desc) == 0) {
                if (peer_is_blocked(&desc.peer_id_addr)) {
                    ESP_LOGW(TAG, "rejecting blocked peer");
                    prefer_bonded = true;
                    ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                    break;
                }
                int total_bonds = 0;
                bool bonded = peer_is_bonded(&desc.peer_id_addr, &total_bonds);
                if (!bonded && total_bonds > 0 && !pairing_is_open()) {
                    ESP_LOGW(TAG, "rejecting unbonded peer outside pairing window");
                    note_rejected(&desc.peer_id_addr);
                    prefer_bonded = true;
                    ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                    break;
                }
                ESP_LOGI(TAG, "link opened, securing...");
                ble_gap_security_initiate(conn_handle);
            }
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT: {
        ESP_LOGI(TAG, "disconnected, reason %d", event->disconnect.reason);
        if (kb_release_timer) {
            esp_timer_stop(kb_release_timer);
        }
        if (media_release_timer) {
            esp_timer_stop(media_release_timer);
        }
        bool was_connected = link_encrypted;
        conn_handle = BLE_HS_CONN_HANDLE_NONE;
        link_encrypted = false;
        hid_kb_sub = false;
        hid_media_sub = false;
        if (was_connected) {
            update_status(false, NULL);
        }
        if (!pairing_is_open()) {
            prefer_bonded = true;
        }
        advertise();
        break;
    }
    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI(TAG, "encryption status=%d", event->enc_change.status);
        if (conn_handle != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(conn_handle, &desc) == 0) {
            if (event->enc_change.status == 0) {
                link_encrypted = true;
                fail_clear(&desc.peer_id_addr);
                pairing_until_us = 0;       // paired: the window has done its job
                esp_timer_stop(pairing_timer);
                update_status(true, &desc.peer_id_addr);
            } else {
                int64_t now = esp_timer_get_time();
                fail_entry_t *fe = fail_find(&desc.peer_id_addr, true);
                if (fe) {
                    if (fe->last_us > 0 && (now - fe->last_us) > FAIL_WINDOW_US) {
                        fe->fails = 0;
                    }
                    fe->fails++;
                    fe->last_us = now;
                    if (fe->fails >= FAIL_LIMIT) {
                        ESP_LOGW(TAG, "peer failed encryption %d times in 60s; deleting bond & blocking 5m",
                                 fe->fails);
                        ble_store_util_delete_peer(&desc.peer_id_addr);
                        fe->fails = 0;
                        fe->blocked_until_us = now + FAIL_BLOCK_US;
                        set_alert("A device could not connect. Remove 'Anna Hub' on it, then pair again in Settings > Bluetooth.");
                        hub_events_post(HUB_EVT_BT_CHANGED, 0);
                        prefer_bonded = true;
                    }
                }
                ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);     // useless link: free it
            }
        }
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == hid_kb_handle) {
            hid_kb_sub = event->subscribe.cur_notify != 0;
        } else if (event->subscribe.attr_handle == hid_media_handle) {
            hid_media_sub = event->subscribe.cur_notify != 0;
        }
        ESP_LOGI(TAG, "HID subscribe kb=%d media=%d", hid_kb_sub, hid_media_sub);
        if (link_encrypted && conn_handle != BLE_HS_CONN_HANDLE_NONE
                && ble_gap_conn_find(conn_handle, &desc) == 0) {
            update_status(true, &desc.peer_id_addr);
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        // Replace old bond when peer re-pairs (e.g. Windows forgot the device)
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            fail_clear(&desc.peer_id_addr);
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        prefer_bonded = false;          // 5 s accept-list window ended; open to RPA reconnects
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
    int32_t duration_ms = BLE_HS_FOREVER;
    if (prefer_bonded && !pairing_is_open()) {
        ble_addr_t good[8];
        int ngood = get_good_bonds(good, 8);
        if (ngood > 0 && ble_gap_wl_set(good, (uint8_t)ngood) == 0) {
            params.filter_policy = BLE_HCI_ADV_FILT_CONN;
            duration_ms = BONDED_ADV_MS;
        } else {
            prefer_bonded = false;
        }
    }
    rc = ble_gap_adv_start(own_addr_type, NULL, duration_ms, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv start failed: %d", rc);
    } else {
        ESP_LOGI(TAG, "advertising HID keyboard as \"%s\"%s", name,
                 params.filter_policy == BLE_HCI_ADV_FILT_CONN ? " (bonded priority)" : "");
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
    if (!kb_release_timer) {
        const esp_timer_create_args_t args = { .callback = kb_release_cb, .name = "hid_kb_rel" };
        ESP_ERROR_CHECK(esp_timer_create(&args, &kb_release_timer));
    }
    if (!media_release_timer) {
        const esp_timer_create_args_t args = { .callback = media_release_cb, .name = "hid_med_rel" };
        ESP_ERROR_CHECK(esp_timer_create(&args, &media_release_timer));
    }
    if (!pairing_timer) {
        const esp_timer_create_args_t args = { .callback = pairing_expired_cb, .name = "bt_pair" };
        ESP_ERROR_CHECK(esp_timer_create(&args, &pairing_timer));
    }
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble init failed: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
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
    if (kb_release_timer) {
        esp_timer_stop(kb_release_timer);
    }
    if (media_release_timer) {
        esp_timer_stop(media_release_timer);
    }
    if (pairing_timer) {
        esp_timer_stop(pairing_timer);
    }
    pairing_until_us = 0;
    esp_err_t err = nimble_port_stop();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble stop failed: %d", err);
        return err;
    }
    synced = false;
    stack_started = false;
    link_encrypted = false;
    conn_handle = BLE_HS_CONN_HANDLE_NONE;
    hid_kb_sub = false;
    hid_media_sub = false;
    stack_free();
    portENTER_CRITICAL(&lock);
    status.connected = false;
    status.hid_ready = false;
    status.pairing = false;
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
    esp_timer_stop(kb_release_timer);
    portENTER_CRITICAL(&lock);
    memcpy(kb_report, rpt, sizeof(kb_report));
    portEXIT_CRITICAL(&lock);
    esp_err_t err = notify_report(hid_kb_handle, rpt, sizeof(rpt));
    if (err == ESP_OK) {
        esp_timer_start_once(kb_release_timer, HID_RELEASE_US);
    }
    return err;
}

esp_err_t bt_svc_hid_send_media(uint16_t usage)
{
    if (!bt_svc_hid_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t rpt[2] = { (uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8) };
    esp_timer_stop(media_release_timer);
    portENTER_CRITICAL(&lock);
    memcpy(media_report, rpt, sizeof(media_report));
    portEXIT_CRITICAL(&lock);
    esp_err_t err = notify_report(hid_media_handle, rpt, sizeof(rpt));
    if (err == ESP_OK) {
        esp_timer_start_once(media_release_timer, HID_RELEASE_US);
    }
    return err;
}

esp_err_t bt_svc_clear_bonds(void)
{
    if (!stack_started) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(fail_tbl, 0, sizeof(fail_tbl));
    int rc = ble_store_clear();
    ESP_LOGI(TAG, "cleared BLE bonds (rc=%d)", rc);
    hub_events_post(HUB_EVT_BT_CHANGED, status.connected);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

int bt_svc_list_bonds(bt_bond_info_t *out, int max)
{
    if (!stack_started || !out || max <= 0) {
        return 0;
    }
    ble_addr_t peers[8];
    int num = 0;
    if (ble_store_util_bonded_peers(peers, &num, 8) != 0) {
        return 0;
    }
    bt_svc_status_t st;
    bt_svc_get_status(&st);
    int n = num < max ? num : max;
    for (int i = 0; i < n; i++) {
        memcpy(out[i].addr, peers[i].val, 6);
        out[i].addr_type = peers[i].type;
        snprintf(out[i].addr_str, sizeof(out[i].addr_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 peers[i].val[5], peers[i].val[4], peers[i].val[3],
                 peers[i].val[2], peers[i].val[1], peers[i].val[0]);
        out[i].connected = st.connected && strcmp(st.peer, out[i].addr_str) == 0;
    }
    return n;
}

esp_err_t bt_svc_forget_peer(const uint8_t addr[6], uint8_t addr_type)
{
    if (!stack_started || !addr) {
        return ESP_ERR_INVALID_STATE;
    }
    ble_addr_t peer = { .type = addr_type };
    memcpy(peer.val, addr, 6);
    fail_clear(&peer);
    // Disconnect if this peer is currently connected
    struct ble_gap_conn_desc desc;
    if (conn_handle != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(conn_handle, &desc) == 0
            && addr_eq(&desc.peer_id_addr, &peer)) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    int rc = ble_store_util_delete_peer(&peer);
    ESP_LOGI(TAG, "forgot BLE peer (rc=%d)", rc);
    hub_events_post(HUB_EVT_BT_CHANGED, status.connected);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t bt_svc_start_pairing(int seconds)
{
    if (!stack_started || !status.enabled) {
        return ESP_ERR_INVALID_STATE;
    }
    if (seconds <= 0) {
        seconds = 60;
    }
    memset(fail_tbl, 0, sizeof(fail_tbl));
    prefer_bonded = false;
    pairing_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000LL;
    if (pairing_timer) {
        esp_timer_stop(pairing_timer);
        esp_timer_start_once(pairing_timer, (uint64_t)seconds * 1000000ULL);
    }
    portENTER_CRITICAL(&lock);
    status.pairing = true;
    portEXIT_CRITICAL(&lock);
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_adv_stop();
        advertise();
    }
    hub_events_post(HUB_EVT_BT_CHANGED, status.connected);
    return ESP_OK;
}

int bt_svc_pairing_left_s(void)
{
    if (!pairing_is_open()) {
        return 0;
    }
    int64_t rem = (pairing_until_us - esp_timer_get_time() + 999999LL) / 1000000LL;
    return rem > 0 ? (int)rem : 0;
}

bool bt_svc_take_alert(char *buf, size_t len)
{
    bool have = false;
    portENTER_CRITICAL(&lock);
    if (alert_msg[0]) {
        strlcpy(buf, alert_msg, len);
        alert_msg[0] = '\0';
        have = true;
    }
    portEXIT_CRITICAL(&lock);
    return have;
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
