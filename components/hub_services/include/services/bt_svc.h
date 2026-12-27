/*
 * Bluetooth Low Energy service (NimBLE) with HID over GATT (Keyboard + Media keys) and persistent
 * bonding, plus Anna Hub's Info/Message GATT service.
 *
 * When enabled, the board advertises as a BLE Keyboard ("Anna Hub") so Windows, macOS, Linux and
 * Android pair natively without drivers. The BLE stack starts with bt_svc_set_enabled(true) and
 * is freed again with false, so it only costs internal RAM (~38 KB) while Bluetooth is on.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define BT_SVC_MESSAGE_LEN  100

// USB HID keyboard modifier bitmask
#define BT_HID_MOD_LCTRL    0x01
#define BT_HID_MOD_LSHIFT   0x02
#define BT_HID_MOD_LALT     0x04
#define BT_HID_MOD_LGUI     0x08    // Windows / Command key
#define BT_HID_MOD_RCTRL    0x10
#define BT_HID_MOD_RSHIFT   0x20
#define BT_HID_MOD_RALT     0x40
#define BT_HID_MOD_RGUI     0x80

// Common USB HID Usage Page 0x07 (Keyboard) keycodes
#define BT_HID_KEY_A        0x04
#define BT_HID_KEY_B        0x05
#define BT_HID_KEY_C        0x06
#define BT_HID_KEY_F        0x09
#define BT_HID_KEY_L        0x0F
#define BT_HID_KEY_M        0x10
#define BT_HID_KEY_S        0x16
#define BT_HID_KEY_V        0x19
#define BT_HID_KEY_ENTER    0x28
#define BT_HID_KEY_ESC      0x29
#define BT_HID_KEY_SPACE    0x2C
#define BT_HID_KEY_GRAVE    0x35    // ` ~ (VS Code terminal shortcut)
#define BT_HID_KEY_F1       0x3A
#define BT_HID_KEY_F5       0x3E
#define BT_HID_KEY_F7       0x40
#define BT_HID_KEY_F11      0x44
#define BT_HID_KEY_F12      0x45

// Common USB HID Usage Page 0x0C (Consumer / Media) 16-bit usages
#define BT_HID_MEDIA_NEXT   0x00B5
#define BT_HID_MEDIA_PREV   0x00B6
#define BT_HID_MEDIA_STOP   0x00B7
#define BT_HID_MEDIA_PLAY   0x00CD  // Play/Pause
#define BT_HID_MEDIA_MUTE   0x00E2
#define BT_HID_MEDIA_VOL_UP 0x00E9
#define BT_HID_MEDIA_VOL_DN 0x00EA

typedef struct {
    bool enabled;           // advertising / connectable
    bool connected;
    bool hid_ready;         // peer subscribed to HID reports (ready for keystrokes)
    bool pairing;           // temporary pairing window open for new devices
    char peer[18];          // address of the connected PC / phone
} bt_svc_status_t;

typedef struct {
    uint8_t addr[6];
    uint8_t addr_type;
    char addr_str[18];
    bool connected;
} bt_bond_info_t;

/**
 * @brief Turn Bluetooth on or off and remember it for the next start. Blocks until done: usually a few ms, up to 2 s when a connected
 *        peer went out of range.
 *
 * @return ESP_ERR_NO_MEM: too little internal RAM; ESP_ERR_INVALID_STATE: firmware update running
 */
esp_err_t bt_svc_set_enabled(bool enabled);

/**
 * @brief Turn Bluetooth on again if it was on before the restart. Call once, after WiFi started.
 */
esp_err_t bt_svc_restore(void);

bool bt_svc_is_enabled(void);

void bt_svc_get_status(bt_svc_status_t *status);

bool bt_svc_hid_ready(void);

/**
 * @brief Send one keyboard shortcut (press + automatic 30 ms release via timer, non-blocking)
 */
esp_err_t bt_svc_hid_send_key(uint8_t modifiers, uint8_t keycode);

/**
 * @brief Send one Consumer Control media key (press + automatic 30 ms release, non-blocking)
 */
esp_err_t bt_svc_hid_send_media(uint16_t usage);

/**
 * @brief Forget all bonded peers stored in NVS
 */
esp_err_t bt_svc_clear_bonds(void);

/**
 * @brief List bonded devices (up to `max`). Returns number written.
 */
int bt_svc_list_bonds(bt_bond_info_t *out, int max);

/**
 * @brief Forget one bonded device by address
 */
esp_err_t bt_svc_forget_peer(const uint8_t addr[6], uint8_t addr_type);

/**
 * @brief Open the pairing window for `seconds` (allows new unbonded devices to pair)
 */
esp_err_t bt_svc_start_pairing(int seconds);

/**
 * @brief Remaining pairing window seconds (0 if closed)
 */
int bt_svc_pairing_left_s(void);

/**
 * @brief Take any pending user alert (e.g. stale bond removed). Returns true if one was copied.
 */
bool bt_svc_take_alert(char *buf, size_t len);

/**
 * @brief Copy the last message written to Anna's Message characteristic
 */
size_t bt_svc_get_message(char *buf, size_t len);

void bt_svc_register_console(void);
