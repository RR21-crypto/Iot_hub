/*
 * Wireless Stream Deck app: clean 3x2 Ridge glass keys (BLE HID PC shortcuts + stateful MQTT
 * IoT toggles + empty slots) with a live PC telemetry strip, long-press in-app Key Editor
 * (add/change/clear keys from 18 presets), and Bluetooth/MQTT/Preset Setup page.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "app_registry.h"
#include "services/bt_svc.h"
#include "services/mqtt_svc.h"
#include "services/sd_svc.h"
#include "ui/keyboard.h"
#include "ui/motion.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "deck_profiles.h"

static const char *TAG = "deck_app";

#define KEY_W           146
#define KEY_H           110
#define KEY_GAP         9
#define SPARK_W         56
#define SPARK_H         24

typedef enum {
    VIEW_DECK = 0,
    VIEW_SETUP,
    VIEW_EDIT_KEY,
    VIEW_PROFILES,
} deck_view_t;

typedef struct {
    lv_obj_t *card;
    lv_obj_t *icon;
    lv_obj_t *title;
    lv_obj_t *sub;
} key_ui_t;

static struct {
    lv_obj_t *root;
    int profile_idx;
    deck_view_t view;
    int edit_key_idx;
    int pending_edit_idx;
    int rename_prof_idx;        // -1 = new profile, >= 0 = renaming existing
    lv_obj_t *ta_prof;
    lv_obj_t *kb_prof;
    lv_obj_t *prof_box;

    // Main deck widgets
    lv_obj_t *lbl_ble;
    lv_obj_t *lbl_mqtt;
    key_ui_t keys[DECK_KEYS_PER_PAGE];
    lv_obj_t *lbl_cpu;
    lv_obj_t *lbl_ram;
    lv_obj_t *lbl_temp;
    lv_obj_t *bar_ram;
    lv_obj_t *bar_temp;
    lv_obj_t *spark_line;
    lv_point_precise_t spark_pts[MQTT_CPU_HIST_LEN];

    // Setup sub-page widgets
    lv_obj_t *setup_list;
    lv_obj_t *card_bt;
    lv_obj_t *card_presets;
    lv_obj_t *lbl_setup_bt;
    lv_obj_t *btn_setup_bt;
    lv_obj_t *lbl_setup_mqtt;
    lv_obj_t *ta_uri;
    lv_obj_t *ta_user;
    lv_obj_t *ta_pass;
    lv_obj_t *kb;
} d;

/* ---------- Built-in 1-tap Key Presets for the Key Editor ---------- */

typedef struct {
    const char *cat;
    deck_key_t key;
} key_preset_t;

static const key_preset_t key_presets[] = {
    { .cat = "PC Media",    .key = { .label = "Play / Pause", .sub = "Media",        .symbol = LV_SYMBOL_PLAY,       .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_PLAY } },
    { .cat = "PC Media",    .key = { .label = "Next track",   .sub = "Media",        .symbol = LV_SYMBOL_RIGHT,      .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_NEXT } },
    { .cat = "PC Media",    .key = { .label = "Previous",     .sub = "Media",        .symbol = LV_SYMBOL_LEFT,       .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_PREV } },
    { .cat = "PC Media",    .key = { .label = "Vol up",       .sub = "Volume",       .symbol = LV_SYMBOL_VOLUME_MAX, .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_VOL_UP } },
    { .cat = "PC Media",    .key = { .label = "Vol down",     .sub = "Volume",       .symbol = LV_SYMBOL_VOLUME_MID, .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_VOL_DN } },
    { .cat = "PC Media",    .key = { .label = "Mute audio",   .sub = "System",       .symbol = LV_SYMBOL_MUTE,       .kind = DECK_KEY_BLE_MEDIA, .media = BT_HID_MEDIA_MUTE } },

    { .cat = "PC Shortcut", .key = { .label = "Mute mic",     .sub = "Ctrl+Shift+M", .symbol = LV_SYMBOL_MUTE,       .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL | BT_HID_MOD_LSHIFT, .keycode = 0x10 } },
    { .cat = "PC Shortcut", .key = { .label = "Screenshot",   .sub = "Win+Shift+S",  .symbol = LV_SYMBOL_IMAGE,      .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LGUI  | BT_HID_MOD_LSHIFT, .keycode = 0x16 } },
    { .cat = "PC Shortcut", .key = { .label = "Lock PC",      .sub = "Win+L",        .symbol = LV_SYMBOL_EYE_CLOSE,  .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LGUI,  .keycode = 0x0F } },
    { .cat = "PC Shortcut", .key = { .label = "Copy",         .sub = "Ctrl+C",       .symbol = LV_SYMBOL_FILE,       .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL, .keycode = 0x06 } },
    { .cat = "PC Shortcut", .key = { .label = "Paste",        .sub = "Ctrl+V",       .symbol = LV_SYMBOL_EDIT,       .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL, .keycode = 0x19 } },
    { .cat = "PC Shortcut", .key = { .label = "Undo",         .sub = "Ctrl+Z",       .symbol = LV_SYMBOL_LEFT,       .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL, .keycode = 0x1D } },
    { .cat = "PC Shortcut", .key = { .label = "Save",         .sub = "Ctrl+S",       .symbol = LV_SYMBOL_OK,         .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL, .keycode = 0x16 } },
    { .cat = "PC Shortcut", .key = { .label = "Close tab",    .sub = "Ctrl+W",       .symbol = LV_SYMBOL_EYE_CLOSE,  .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL, .keycode = 0x1A } },
    { .cat = "PC Shortcut", .key = { .label = "Terminal",     .sub = "Ctrl+`",       .symbol = LV_SYMBOL_LIST,       .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL, .keycode = 0x35 } },
    { .cat = "PC Shortcut", .key = { .label = "Build",        .sub = "Ctrl+Shift+B", .symbol = LV_SYMBOL_SETTINGS,   .kind = DECK_KEY_BLE_KEY,   .mod = BT_HID_MOD_LCTRL | BT_HID_MOD_LSHIFT, .keycode = 0x05 } },

    { .cat = "IoT MQTT",    .key = { .label = "Desk lamp",    .sub = "--",           .symbol = LV_SYMBOL_EYE_OPEN,   .kind = DECK_KEY_MQTT,      .pub_topic = "anna/desk/lamp/cmd",   .pub_payload = "TOGGLE", .state_topic = "anna/desk/lamp/state" } },
    { .cat = "IoT MQTT",    .key = { .label = "Lab fan",      .sub = "--",           .symbol = LV_SYMBOL_REFRESH,    .kind = DECK_KEY_MQTT,      .pub_topic = "anna/desk/fan/cmd",    .pub_payload = "TOGGLE", .state_topic = "anna/desk/fan/state" } },
    { .cat = "IoT MQTT",    .key = { .label = "Room light",   .sub = "--",           .symbol = LV_SYMBOL_EYE_OPEN,   .kind = DECK_KEY_MQTT,      .pub_topic = "anna/room/light/cmd",  .pub_payload = "TOGGLE", .state_topic = "anna/room/light/state" } },
    { .cat = "IoT MQTT",    .key = { .label = "Power plug",   .sub = "--",           .symbol = LV_SYMBOL_BELL,       .kind = DECK_KEY_MQTT,      .pub_topic = "anna/desk/solder/cmd", .pub_payload = "TOGGLE", .state_topic = "anna/desk/solder/state" } },
};

static bool state_is_on(const char *val)
{
    if (!val || !val[0]) {
        return false;
    }
    if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
        return false;
    }
    return true;
}

static void show_deck(void);
static void show_setup(void);
static void show_key_editor(int key_idx);
static void show_profiles(void);

/* ---------- live state refresh ---------- */

static void refresh_badges(void)
{
    if (d.view != VIEW_DECK || !d.lbl_ble || !d.lbl_mqtt) {
        return;
    }
    bt_svc_status_t bt;
    bt_svc_get_status(&bt);
    lv_label_set_text(d.lbl_ble, bt.hid_ready ? LV_SYMBOL_BLUETOOTH " HID"
                               : bt.connected ? LV_SYMBOL_BLUETOOTH " Conn"
                               : bt.enabled   ? LV_SYMBOL_BLUETOOTH " Pair"
                                              : LV_SYMBOL_BLUETOOTH " Off");
    lv_obj_set_style_text_color(d.lbl_ble,
        lv_color_hex(bt.hid_ready ? UI_COLOR_ACCENT : bt.enabled ? UI_COLOR_TEXT : ui_palette()->icon_off), 0);

    mqtt_svc_status_t mq;
    mqtt_svc_get_status(&mq);
    lv_label_set_text(d.lbl_mqtt, mq.connected ? "MQTT On"
                                : mq.enabled   ? "MQTT ..."
                                               : "MQTT Off");
    lv_obj_set_style_text_color(d.lbl_mqtt,
        lv_color_hex(mq.connected ? UI_COLOR_ACCENT : ui_palette()->icon_off), 0);
}

static void style_key_state(int idx, const deck_key_t *dk)
{
    if (idx < 0 || idx >= DECK_KEYS_PER_PAGE || !d.keys[idx].card) {
        return;
    }
    key_ui_t *ku = &d.keys[idx];
    if (dk->kind == DECK_KEY_EMPTY) {
        ui_glass_style(ku->card);
        lv_obj_set_style_bg_opa(ku->card, LV_OPA_20, 0);
        lv_obj_set_style_radius(ku->card, 20, 0);
        lv_obj_set_style_text_color(ku->icon, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_set_style_text_color(ku->title, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        if (ku->sub) {
            lv_label_set_text(ku->sub, "");
        }
        return;
    }

    bool lit = false;
    char state_text[MQTT_VALUE_LEN] = { 0 };
    if (dk->kind == DECK_KEY_MQTT) {
        if (dk->state_topic[0] && mqtt_svc_get_topic_state(dk->state_topic, state_text, sizeof(state_text))) {
            lit = state_is_on(state_text);
            if (ku->sub) {
                lv_label_set_text(ku->sub, state_text);
            }
        } else if (ku->sub) {
            lv_label_set_text(ku->sub, "--");
        }
    }
    if (lit) {
        bool night = ui_night_is_enabled();
        lv_obj_set_style_bg_color(ku->card, lv_color_hex(night ? 0xD89A38 : 0xFFC565), 0);
        lv_obj_set_style_bg_opa(ku->card, LV_OPA_90, 0);
        lv_obj_set_style_text_color(ku->icon, lv_color_hex(0x241907), 0);
        lv_obj_set_style_text_color(ku->title, lv_color_hex(0x241907), 0);
        if (ku->sub) {
            lv_obj_set_style_text_color(ku->sub, lv_color_hex(0x473312), 0);
        }
    } else {
        ui_glass_style(ku->card);
        lv_obj_set_style_radius(ku->card, 20, 0);
        lv_obj_set_style_text_color(ku->icon, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_set_style_text_color(ku->title, lv_color_hex(UI_COLOR_TEXT), 0);
        if (ku->sub) {
            lv_obj_set_style_text_color(ku->sub, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        }
    }
}

static void refresh_keys(void)
{
    if (d.view != VIEW_DECK) {
        return;
    }
    const deck_profile_t *p = deck_profiles_get(d.profile_idx);
    if (!p) {
        return;
    }
    for (int i = 0; i < p->key_count; i++) {
        style_key_state(i, &p->keys[i]);
    }
}

static void refresh_pc_stats(void)
{
    if (d.view != VIEW_DECK || !d.lbl_cpu) {
        return;
    }
    mqtt_pc_stats_t st;
    mqtt_svc_get_pc_stats(&st);
    if (!st.valid) {
        lv_label_set_text(d.lbl_cpu, "--");
        lv_label_set_text(d.lbl_ram, "--");
        lv_label_set_text(d.lbl_temp, "--");
        lv_bar_set_value(d.bar_ram, 0, LV_ANIM_OFF);
        lv_bar_set_value(d.bar_temp, 0, LV_ANIM_OFF);
        lv_obj_add_flag(d.spark_line, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text_fmt(d.lbl_cpu, "%d%%", st.cpu);
    lv_label_set_text_fmt(d.lbl_ram, "%d%%", st.ram);
    if (st.temp > 0) {
        lv_label_set_text_fmt(d.lbl_temp, "%d°C", st.temp);
        lv_bar_set_value(d.bar_temp, LV_CLAMP(0, st.temp, 100), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(d.bar_temp,
            lv_color_hex(st.temp >= 78 ? 0xD9534F : UI_COLOR_ACCENT), LV_PART_INDICATOR);
    } else {
        lv_label_set_text(d.lbl_temp, "--");
        lv_bar_set_value(d.bar_temp, 0, LV_ANIM_OFF);
    }
    lv_bar_set_value(d.bar_ram, st.ram, LV_ANIM_OFF);

    if (st.hist_count >= 2) {
        for (int i = 0; i < st.hist_count; i++) {
            d.spark_pts[i].x = (lv_value_precise_t)(i * SPARK_W / (st.hist_count - 1));
            d.spark_pts[i].y = (lv_value_precise_t)(SPARK_H - 2 - st.cpu_hist[i] * (SPARK_H - 4) / 100);
        }
        lv_line_set_points(d.spark_line, d.spark_pts, (uint32_t)st.hist_count);
        lv_obj_remove_flag(d.spark_line, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh_setup(void)
{
    if (d.view != VIEW_SETUP || !d.lbl_setup_bt) {
        return;
    }
    bt_svc_status_t bt;
    bt_svc_get_status(&bt);
    lv_label_set_text(d.lbl_setup_bt, bt.hid_ready ? "HID Keyboard ready (paired)"
                                    : bt.connected ? "Connected (waiting for HID)"
                                    : bt.enabled   ? "Visible as \"Anna Hub\" - pair in PC Bluetooth"
                                                   : "Bluetooth is off");
    lv_label_set_text(lv_obj_get_child(d.btn_setup_bt, 0), bt.enabled ? "Turn Off" : "Turn On");

    mqtt_svc_status_t mq;
    mqtt_svc_get_status(&mq);
    lv_label_set_text(d.lbl_setup_mqtt, mq.connected ? "Connected to broker"
                                      : mq.enabled   ? "Connecting to broker..."
                                                     : "Disconnected");
}

/* ---------- async view transitions ---------- */

static void open_profiles_async(void *unused)
{
    (void)unused;
    if (!d.root) {
        return;
    }
    motion_reveal_begin();
    show_profiles();
    motion_reveal_side(true);
}

static void open_setup_async(void *unused)
{
    (void)unused;
    if (!d.root) {
        return;
    }
    motion_reveal_begin();
    show_setup();
    motion_reveal_side(true);
}

static void open_editor_async(void *unused)
{
    (void)unused;
    if (!d.root) {
        return;
    }
    motion_reveal_begin();
    show_key_editor(d.pending_edit_idx);
    motion_reveal_side(true);
}

static void return_deck_async(void *unused)
{
    (void)unused;
    if (!d.root) {
        return;
    }
    motion_reveal_begin();
    show_deck();
    motion_reveal_side(false);
}

/* ---------- actions ---------- */

static void key_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    const deck_profile_t *p = deck_profiles_get(d.profile_idx);
    if (!p || idx < 0 || idx >= p->key_count) {
        return;
    }
    const deck_key_t *dk = &p->keys[idx];
    ui_sound_beep(1);

    if (dk->kind == DECK_KEY_EMPTY) {
        d.pending_edit_idx = idx;
        lv_async_call(open_editor_async, NULL);
        return;
    }
    if (dk->kind == DECK_KEY_BLE_KEY || dk->kind == DECK_KEY_BLE_MEDIA) {
        if (!bt_svc_is_enabled()) {
            ui_toast_show("Turn on Bluetooth for PC shortcuts");
            return;
        }
        if (!bt_svc_hid_ready()) {
            ui_toast_show("Pair 'Anna Hub' in PC Bluetooth settings");
            return;
        }
        esp_err_t err = dk->kind == DECK_KEY_BLE_MEDIA
                      ? bt_svc_hid_send_media(dk->media)
                      : bt_svc_hid_send_key(dk->mod, dk->keycode);
        if (err != ESP_OK) {
            ui_toast_show("Key send failed");
        }
    } else if (dk->kind == DECK_KEY_MQTT) {
        esp_err_t err = mqtt_svc_publish(dk->pub_topic, dk->pub_payload, false);
        if (err == ESP_ERR_INVALID_STATE) {
            ui_toast_show("Set MQTT broker in gear menu");
        } else if (err != ESP_OK) {
            ui_toast_show("MQTT publish failed");
        }
    }
}

static void key_long_pressed(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    lv_indev_wait_release(lv_indev_active());
    ui_sound_beep(1);
    d.pending_edit_idx = idx;
    lv_async_call(open_editor_async, NULL);
}

static void open_profiles_clicked(lv_event_t *e)
{
    (void)e;
    lv_async_call(open_profiles_async, NULL);
}

static void open_setup_clicked(lv_event_t *e)
{
    (void)e;
    lv_async_call(open_setup_async, NULL);
}

static void ble_badge_clicked(lv_event_t *e)
{
    (void)e;
    esp_err_t err = bt_svc_set_enabled(!bt_svc_is_enabled());
    if (err == ESP_ERR_NO_MEM) {
        ui_toast_show("Not enough memory for Bluetooth");
    }
    refresh_badges();
}

static void setup_bt_toggle(lv_event_t *e)
{
    (void)e;
    esp_err_t err = bt_svc_set_enabled(!bt_svc_is_enabled());
    if (err == ESP_ERR_NO_MEM) {
        ui_toast_show("Not enough memory for Bluetooth");
    }
    refresh_setup();
}

static void confirm_bt_forget(void *unused)
{
    (void)unused;
    if (bt_svc_clear_bonds() == ESP_OK) {
        ui_toast_show("Paired PCs cleared");
    } else {
        ui_toast_show("Turn Bluetooth on first");
    }
    refresh_setup();
}

static void setup_bt_forget(lv_event_t *e)
{
    (void)e;
    ui_confirm("Forget all PCs?", "Remove all Bluetooth pairings?",
               LV_SYMBOL_TRASH " Forget", true, confirm_bt_forget, NULL);
}

static void hide_setup_kb(void)
{
    if (d.kb) {
        lv_obj_add_flag(d.kb, LV_OBJ_FLAG_HIDDEN);
    }
    if (d.card_bt) {
        lv_obj_remove_flag(d.card_bt, LV_OBJ_FLAG_HIDDEN);
    }
    if (d.card_presets) {
        lv_obj_remove_flag(d.card_presets, LV_OBJ_FLAG_HIDDEN);
    }
}

static void setup_mqtt_save(lv_event_t *e)
{
    (void)e;
    const char *uri = d.ta_uri ? lv_textarea_get_text(d.ta_uri) : "";
    const char *user = d.ta_user ? lv_textarea_get_text(d.ta_user) : "";
    const char *pass = d.ta_pass ? lv_textarea_get_text(d.ta_pass) : "";
    if (!uri[0]) {
        esp_err_t err = mqtt_svc_set_enabled(false);
        ui_toast_show(err == ESP_OK ? "MQTT turned off" : "Could not save MQTT");
    } else if (strncmp(uri, "mqtt://", 7) != 0 && strncmp(uri, "mqtts://", 8) != 0) {
        ui_toast_show("URI must start with mqtt:// or mqtts://");
        return;
    } else {
        esp_err_t err = mqtt_svc_set_config(uri, user, pass, true);
        if (err == ESP_OK) {
            ui_toast_show("MQTT settings saved");
            if (d.ta_pass) {
                ui_textarea_set(d.ta_pass, "", 0);
            }
        } else {
            ui_toast_show("Could not save MQTT settings");
        }
    }
    hide_setup_kb();
    refresh_setup();
}

static void setup_mqtt_off(lv_event_t *e)
{
    (void)e;
    mqtt_svc_set_enabled(false);
    hide_setup_kb();
    refresh_setup();
}

static void confirm_reset_defaults(void *unused)
{
    (void)unused;
    ui_sound_beep(1);
    deck_profiles_reset_defaults();
    d.profile_idx = 0;
    ui_toast_show("Deck reset to built-in presets");
}

static void setup_reset_clicked(lv_event_t *e)
{
    (void)e;
    ui_confirm("Reset Stream Deck?", "Replace all your profiles with the built-in presets?",
               "Reset", true, confirm_reset_defaults, NULL);
}

static void setup_export_sd_clicked(lv_event_t *e)
{
    (void)e;
    ui_sound_beep(1);
    if (deck_profiles_export_sd() == ESP_OK) {
        ui_toast_show("Exported to /sdcard/anna/deck.json");
    } else {
        ui_toast_show("Mount MicroSD first to export");
    }
}

static void confirm_import_sd(void *unused)
{
    (void)unused;
    ui_sound_beep(1);
    esp_err_t err = deck_profiles_import_sd();
    if (err == ESP_OK) {
        d.profile_idx = 0;
        ui_toast_show("Imported profiles from MicroSD");
    } else if (err == ESP_ERR_NOT_FOUND) {
        ui_toast_show("No valid deck.json found on MicroSD");
    } else {
        ui_toast_show("Mount MicroSD first to import");
    }
}

static void setup_import_sd_clicked(lv_event_t *e)
{
    (void)e;
    ui_confirm("Import from MicroSD?", "Replace your current profiles with /sdcard/anna/deck.json?",
               "Import", false, confirm_import_sd, NULL);
}

static void mqtt_field_clicked(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_current_target_obj(e);
    if (d.kb && ta) {
        ui_keyboard_set_textarea(d.kb, ta);
    }
    if (d.card_bt) {
        lv_obj_add_flag(d.card_bt, LV_OBJ_FLAG_HIDDEN);
    }
    if (d.card_presets) {
        lv_obj_add_flag(d.card_presets, LV_OBJ_FLAG_HIDDEN);
    }
    if (d.setup_list) {
        lv_obj_scroll_to_y(d.setup_list, 0, LV_ANIM_OFF);
    }
    if (d.kb) {
        lv_obj_remove_flag(d.kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(d.kb);
    }
}

/* ---------- Key Editor actions ---------- */

static void preset_picked(lv_event_t *e)
{
    int p_idx = (int)(intptr_t)lv_event_get_user_data(e);
    int total = (int)(sizeof(key_presets) / sizeof(key_presets[0]));
    if (p_idx < 0 || p_idx >= total) {
        return;
    }
    ui_sound_beep(1);
    if (deck_profiles_set_key(d.profile_idx, d.edit_key_idx, &key_presets[p_idx].key) == ESP_OK) {
        ui_toast_show("Key saved");
    } else {
        ui_toast_show("Could not save key");
    }
    lv_async_call(return_deck_async, NULL);
}

static void confirm_clear_key(void *unused)
{
    (void)unused;
    deck_key_t empty = {
        .label = "Add key",
        .sub = "",
        .symbol = LV_SYMBOL_PLUS,
        .kind = DECK_KEY_EMPTY,
    };
    ui_sound_beep(1);
    if (deck_profiles_set_key(d.profile_idx, d.edit_key_idx, &empty) == ESP_OK) {
        ui_toast_show("Key cleared");
    }
    lv_async_call(return_deck_async, NULL);
}

static void clear_key_clicked(lv_event_t *e)
{
    (void)e;
    ui_confirm("Clear key?", "Remove the action from this key?",
               "Clear", true, confirm_clear_key, NULL);
}

/* ---------- views ---------- */

static lv_obj_t *small_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, 40);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_style_radius(btn, 14, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(btn);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &ui_font_14, 0);
    lv_obj_center(l);
    return btn;
}

/* ---------- Profiles Manager (Add / Switch / Rename / Delete) ---------- */

static void prof_select_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= deck_profiles_count()) {
        return;
    }
    ui_sound_beep(1);
    d.profile_idx = idx;
    lv_async_call(return_deck_async, NULL);
}

static void confirm_prof_delete(void *arg)
{
    int idx = (int)(intptr_t)arg;
    ui_sound_beep(1);
    if (deck_profiles_delete(idx) == ESP_OK) {
        if (idx < d.profile_idx) {
            d.profile_idx--;
        }
        if (d.profile_idx >= deck_profiles_count()) {
            d.profile_idx = deck_profiles_count() - 1;
        }
        ui_toast_show("Profile deleted");
        lv_async_call(open_profiles_async, NULL);
    } else {
        ui_toast_show("Keep at least 1 profile");
    }
}

static void prof_delete_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    const deck_profile_t *p = deck_profiles_get(idx);
    if (!p) {
        return;
    }
    if (deck_profiles_count() <= 1) {
        ui_toast_show("Keep at least 1 profile");
        return;
    }
    char msg[80];
    snprintf(msg, sizeof(msg), "Delete profile \"%s\"?", p->name);
    ui_confirm("Delete profile?", msg, LV_SYMBOL_TRASH " Delete", true,
               confirm_prof_delete, (void *)(intptr_t)idx);
}

static void prof_kb_save(lv_event_t *e)
{
    (void)e;
    if (!d.ta_prof) {
        return;
    }
    const char *name = lv_textarea_get_text(d.ta_prof);
    if (!name || !name[0]) {
        ui_toast_show("Enter a profile name");
        return;
    }
    ui_sound_beep(1);
    if (d.rename_prof_idx < 0) {
        int created = 0;
        if (deck_profiles_add(name, &created) == ESP_OK) {
            d.profile_idx = created;
            ui_toast_show("Profile created");
            lv_async_call(return_deck_async, NULL);
            return;
        }
        ui_toast_show("Max 6 profiles reached");
    } else {
        if (deck_profiles_rename(d.rename_prof_idx, name) == ESP_OK) {
            ui_toast_show("Profile renamed");
        }
    }
    lv_async_call(open_profiles_async, NULL);
}

static void prof_kb_cancel(lv_event_t *e)
{
    (void)e;
    if (d.prof_box) {
        lv_obj_delete(d.prof_box);
        d.prof_box = NULL;
        d.ta_prof = NULL;
        d.kb_prof = NULL;
    }
}

static void open_prof_name_editor(int prof_idx)
{
    prof_kb_cancel(NULL);
    d.rename_prof_idx = prof_idx;

    d.prof_box = lv_obj_create(lv_obj_get_screen(d.root));
    lv_obj_remove_style_all(d.prof_box);
    lv_obj_set_size(d.prof_box, UI_SCREEN_W, UI_CONTENT_H);
    lv_obj_set_pos(d.prof_box, 0, UI_STATUSBAR_H + UI_TITLEBAR_H);
    lv_obj_set_style_bg_color(d.prof_box, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(d.prof_box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(d.prof_box, 12, 0);
    lv_obj_set_style_pad_top(d.prof_box, 10, 0);
    lv_obj_set_style_pad_row(d.prof_box, 8, 0);
    lv_obj_set_flex_flow(d.prof_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(d.prof_box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = ui_card_create(d.prof_box, prof_idx < 0 ? "New Profile Name" : "Rename Profile");
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_style_pad_row(card, 8, 0);

    d.ta_prof = lv_textarea_create(card);
    lv_obj_set_width(d.ta_prof, lv_pct(100));
    lv_textarea_set_one_line(d.ta_prof, true);
    lv_textarea_set_placeholder_text(d.ta_prof, "e.g. Gaming, Room, Work");
    lv_obj_set_style_bg_color(d.ta_prof, lv_color_hex(ui_palette()->editor_bg), 0);
    lv_obj_set_style_text_color(d.ta_prof, lv_color_hex(UI_COLOR_TEXT), 0);
    const deck_profile_t *p = prof_idx >= 0 ? deck_profiles_get(prof_idx) : NULL;
    ui_textarea_set(d.ta_prof, p ? p->name : "", 18);

    lv_obj_t *r = lv_obj_create(card);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r, 10, 0);
    small_btn(r, "Save", prof_kb_save);
    lv_obj_t *bc = small_btn(r, "Cancel", prof_kb_cancel);
    lv_obj_set_style_bg_color(bc, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_text_color(bc, lv_color_hex(UI_COLOR_TEXT), 0);

    d.kb_prof = ui_keyboard_create(d.prof_box, d.ta_prof, LV_SYMBOL_OK);
    if (d.kb_prof) {
        lv_obj_add_flag(d.kb_prof, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(d.kb_prof, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_add_event_cb(d.kb_prof, prof_kb_save, LV_EVENT_READY, NULL);
    }
}

static void prof_rename_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    ui_sound_beep(1);
    open_prof_name_editor(idx);
}

static void prof_new_clicked(lv_event_t *e)
{
    (void)e;
    ui_sound_beep(1);
    open_prof_name_editor(-1);
}

static void show_profiles(void)
{
    prof_kb_cancel(NULL);
    d.view = VIEW_PROFILES;
    d.lbl_ble = NULL;
    d.lbl_mqtt = NULL;
    d.lbl_cpu = NULL;
    d.setup_list = NULL;
    d.card_bt = NULL;
    d.card_presets = NULL;
    d.kb = NULL;

    lv_obj_remove_flag(d.root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clean(d.root);
    lv_obj_set_style_pad_all(d.root, 12, 0);
    lv_obj_set_style_pad_row(d.root, 8, 0);
    ui_app_title_set(d.root, "Deck Profiles");
    ui_app_actions_clear(d.root);

    int cnt = deck_profiles_count();
    if (cnt < DECK_MAX_PROFILES) {
        lv_obj_t *btn_new = lv_button_create(d.root);
        lv_obj_set_size(btn_new, lv_pct(100), 42);
        lv_obj_set_style_radius(btn_new, 14, 0);
        lv_obj_set_style_shadow_width(btn_new, 0, 0);
        lv_obj_set_style_bg_color(btn_new, lv_color_hex(UI_COLOR_ACCENT), 0);
        lv_obj_add_event_cb(btn_new, prof_new_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *ln = lv_label_create(btn_new);
        lv_label_set_text_fmt(ln, LV_SYMBOL_PLUS " New Profile (%d/%d)", cnt, DECK_MAX_PROFILES);
        lv_obj_set_style_text_font(ln, &ui_font_16, 0);
        lv_obj_set_style_text_color(ln, lv_color_white(), 0);
        lv_obj_center(ln);
    }

    lv_obj_t *list = motion_scroller_create(d.root);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_style_pad_hor(list, 10, 0);
    lv_obj_set_style_pad_bottom(list, 10, 0);

    for (int i = 0; i < cnt; i++) {
        const deck_profile_t *p = deck_profiles_get(i);
        if (!p) {
            continue;
        }
        bool active = (i == d.profile_idx);
        lv_obj_t *row = lv_obj_create(list);
        lv_obj_set_size(row, lv_pct(100), 58);
        ui_solid_card_style(row);
        lv_obj_set_style_radius(row, 16, 0);
        if (active) {
            lv_obj_set_style_border_color(row, lv_color_hex(UI_COLOR_ACCENT), 0);
            lv_obj_set_style_border_width(row, 2, 0);
        }
        lv_obj_set_style_pad_hor(row, 12, 0);
        lv_obj_set_style_pad_ver(row, 6, 0);
        lv_obj_set_style_pad_column(row, 8, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(row, prof_select_clicked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text_fmt(name, "%s%s", p->name, active ? "  (active)" : "");
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(name, 1);
        lv_obj_set_style_text_font(name, &ui_font_16, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(UI_COLOR_TEXT), 0);

        lv_obj_t *b_ren = lv_button_create(row);
        lv_obj_set_size(b_ren, 40, 38);
        lv_obj_set_style_radius(b_ren, 12, 0);
        lv_obj_set_style_shadow_width(b_ren, 0, 0);
        lv_obj_set_style_bg_color(b_ren, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_add_event_cb(b_ren, prof_rename_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *lr = lv_label_create(b_ren);
        lv_label_set_text(lr, LV_SYMBOL_EDIT);
        lv_obj_set_style_text_color(lr, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(lr);

        if (cnt > 1) {
            lv_obj_t *b_del = lv_button_create(row);
            lv_obj_set_size(b_del, 40, 38);
            lv_obj_set_style_radius(b_del, 12, 0);
            lv_obj_set_style_shadow_width(b_del, 0, 0);
            lv_obj_set_style_bg_color(b_del, lv_color_hex(0xB8463C), 0);
            lv_obj_add_event_cb(b_del, prof_delete_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            lv_obj_t *ld = lv_label_create(b_del);
            lv_label_set_text(ld, LV_SYMBOL_TRASH);
            lv_obj_set_style_text_color(ld, lv_color_white(), 0);
            lv_obj_center(ld);
        }
    }
}

static void show_key_editor(int key_idx)
{
    prof_kb_cancel(NULL);
    d.view = VIEW_EDIT_KEY;
    d.edit_key_idx = key_idx;
    d.lbl_ble = NULL;
    d.lbl_mqtt = NULL;
    d.lbl_cpu = NULL;
    d.setup_list = NULL;
    d.card_bt = NULL;
    d.card_presets = NULL;
    d.kb = NULL;

    lv_obj_clean(d.root);
    lv_obj_set_style_pad_all(d.root, 12, 0);
    lv_obj_set_style_pad_row(d.root, 8, 0);

    char title_buf[32];
    snprintf(title_buf, sizeof(title_buf), "Edit Key %d", key_idx + 1);
    ui_app_title_set(d.root, title_buf);
    ui_app_actions_clear(d.root);

    // Top quick Clear / Remove Key button
    lv_obj_t *btn_clr = lv_button_create(d.root);
    lv_obj_set_size(btn_clr, lv_pct(100), 40);
    lv_obj_set_style_radius(btn_clr, 14, 0);
    lv_obj_set_style_shadow_width(btn_clr, 0, 0);
    lv_obj_set_style_bg_color(btn_clr, lv_color_hex(0xB8463C), 0);
    lv_obj_add_event_cb(btn_clr, clear_key_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_clr = lv_label_create(btn_clr);
    lv_label_set_text(l_clr, LV_SYMBOL_TRASH " Remove / Clear this key");
    lv_obj_set_style_text_font(l_clr, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_clr, lv_color_white(), 0);
    lv_obj_center(l_clr);

    lv_obj_t *list = motion_scroller_create(d.root);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_style_pad_hor(list, 10, 0);
    lv_obj_set_style_pad_bottom(list, 10, 0);

    int total = (int)(sizeof(key_presets) / sizeof(key_presets[0]));
    const char *last_cat = NULL;
    for (int i = 0; i < total; i++) {
        if (!last_cat || strcmp(last_cat, key_presets[i].cat) != 0) {
            last_cat = key_presets[i].cat;
            lv_obj_t *hdr = lv_label_create(list);
            lv_label_set_text(hdr, last_cat);
            lv_obj_set_style_text_font(hdr, &ui_font_14, 0);
            lv_obj_set_style_text_color(hdr, lv_color_hex(UI_COLOR_ACCENT), 0);
            lv_obj_set_style_pad_top(hdr, i == 0 ? 0 : 6, 0);
        }
        const deck_key_t *pk = &key_presets[i].key;
        lv_obj_t *row = lv_obj_create(list);
        lv_obj_set_size(row, lv_pct(100), 50);
        ui_solid_card_style(row);
        lv_obj_set_style_radius(row, 14, 0);
        lv_obj_set_style_pad_hor(row, 12, 0);
        lv_obj_set_style_pad_ver(row, 6, 0);
        lv_obj_set_style_pad_column(row, 12, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(row, preset_picked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *ic = lv_label_create(row);
        lv_label_set_text(ic, pk->symbol);
        lv_obj_set_style_text_font(ic, &ui_font_20, 0);
        lv_obj_set_style_text_color(ic, lv_color_hex(UI_COLOR_TEXT), 0);

        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, pk->label);
        lv_obj_set_flex_grow(name, 1);
        lv_obj_set_style_text_font(name, &ui_font_16, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(UI_COLOR_TEXT), 0);

        lv_obj_t *sub = lv_label_create(row);
        lv_label_set_text(sub, pk->kind == DECK_KEY_MQTT ? "MQTT" : pk->sub);
        lv_obj_set_style_text_font(sub, &ui_font_14, 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    }
}

static void show_setup(void)
{
    prof_kb_cancel(NULL);
    d.view = VIEW_SETUP;
    d.lbl_ble = NULL;
    d.lbl_mqtt = NULL;
    d.lbl_cpu = NULL;
    lv_obj_clean(d.root);
    lv_obj_remove_flag(d.root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(d.root, 0, 0);
    lv_obj_set_style_pad_row(d.root, 0, 0);
    ui_app_title_set(d.root, "Deck Setup");
    ui_app_actions_clear(d.root);

    d.setup_list = motion_scroller_create(d.root);
    lv_obj_set_flex_flow(d.setup_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(d.setup_list, 12, 0);
    lv_obj_set_style_pad_bottom(d.setup_list, 22, 0);
    lv_obj_set_style_pad_row(d.setup_list, 10, 0);

    // Card 1: BLE HID
    lv_obj_t *c_bt = ui_solid_card_create(d.setup_list, "BLE HID Keyboard");
    lv_obj_set_style_pad_ver(c_bt, 10, 0);
    lv_obj_set_style_pad_row(c_bt, 6, 0);
    d.card_bt = c_bt;
    d.lbl_setup_bt = lv_label_create(c_bt);
    lv_obj_set_width(d.lbl_setup_bt, lv_pct(100));
    lv_label_set_long_mode(d.lbl_setup_bt, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(d.lbl_setup_bt, &ui_font_14, 0);

    lv_obj_t *r1 = lv_obj_create(c_bt);
    lv_obj_remove_style_all(r1);
    lv_obj_set_size(r1, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r1, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r1, 10, 0);
    lv_obj_remove_flag(r1, LV_OBJ_FLAG_CLICKABLE);
    d.btn_setup_bt = small_btn(r1, "Turn On", setup_bt_toggle);
    lv_obj_t *b_fgt = small_btn(r1, "Forget PC", setup_bt_forget);
    lv_obj_set_style_bg_color(b_fgt, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_text_color(b_fgt, lv_color_hex(UI_COLOR_TEXT), 0);

    // Card 2: MQTT Broker
    lv_obj_t *c_mq = ui_solid_card_create(d.setup_list, "MQTT Broker");
    lv_obj_set_style_pad_ver(c_mq, 10, 0);
    lv_obj_set_style_pad_row(c_mq, 6, 0);
    d.lbl_setup_mqtt = lv_label_create(c_mq);
    lv_obj_set_style_text_font(d.lbl_setup_mqtt, &ui_font_14, 0);
    lv_obj_set_style_text_color(d.lbl_setup_mqtt, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    mqtt_svc_status_t mq;
    mqtt_svc_get_status(&mq);
    d.ta_uri = lv_textarea_create(c_mq);
    lv_obj_set_width(d.ta_uri, lv_pct(100));
    lv_textarea_set_one_line(d.ta_uri, true);
    lv_textarea_set_placeholder_text(d.ta_uri, "mqtt://host:1883");
    lv_obj_set_style_bg_color(d.ta_uri, lv_color_hex(ui_palette()->editor_bg), 0);
    lv_obj_set_style_text_color(d.ta_uri, lv_color_hex(UI_COLOR_TEXT), 0);
    if (mq.uri[0]) {
        ui_textarea_set(d.ta_uri, mq.uri, 0);
    }
    lv_obj_add_event_cb(d.ta_uri, mqtt_field_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cred = lv_obj_create(c_mq);
    lv_obj_remove_style_all(cred);
    lv_obj_set_size(cred, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cred, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(cred, 8, 0);
    lv_obj_remove_flag(cred, LV_OBJ_FLAG_CLICKABLE);

    d.ta_user = lv_textarea_create(cred);
    lv_obj_set_flex_grow(d.ta_user, 1);
    lv_textarea_set_one_line(d.ta_user, true);
    lv_textarea_set_placeholder_text(d.ta_user, "User (keep)");
    lv_obj_set_style_bg_color(d.ta_user, lv_color_hex(ui_palette()->editor_bg), 0);
    lv_obj_set_style_text_color(d.ta_user, lv_color_hex(UI_COLOR_TEXT), 0);
    if (mq.user[0]) {
        ui_textarea_set(d.ta_user, mq.user, 0);
    }
    lv_obj_add_event_cb(d.ta_user, mqtt_field_clicked, LV_EVENT_CLICKED, NULL);

    d.ta_pass = lv_textarea_create(cred);
    lv_obj_set_flex_grow(d.ta_pass, 1);
    lv_textarea_set_one_line(d.ta_pass, true);
    lv_textarea_set_password_mode(d.ta_pass, true);
    lv_textarea_set_placeholder_text(d.ta_pass, "Pass (keep)");
    lv_obj_set_style_bg_color(d.ta_pass, lv_color_hex(ui_palette()->editor_bg), 0);
    lv_obj_set_style_text_color(d.ta_pass, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_add_event_cb(d.ta_pass, mqtt_field_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *r2 = lv_obj_create(c_mq);
    lv_obj_remove_style_all(r2);
    lv_obj_set_size(r2, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r2, 10, 0);
    lv_obj_remove_flag(r2, LV_OBJ_FLAG_CLICKABLE);
    small_btn(r2, "Save & Connect", setup_mqtt_save);
    lv_obj_t *b_off = small_btn(r2, "Disconnect", setup_mqtt_off);
    lv_obj_set_style_bg_color(b_off, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_text_color(b_off, lv_color_hex(UI_COLOR_TEXT), 0);

    // Card 3: Presets & MicroSD Backup
    lv_obj_t *c_pr = ui_solid_card_create(d.setup_list, "Keys & Backup");
    lv_obj_set_style_pad_ver(c_pr, 10, 0);
    lv_obj_set_style_pad_row(c_pr, 6, 0);
    d.card_presets = c_pr;
    lv_obj_t *r3 = lv_obj_create(c_pr);
    lv_obj_remove_style_all(r3);
    lv_obj_set_size(r3, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r3, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r3, 8, 0);
    lv_obj_remove_flag(r3, LV_OBJ_FLAG_CLICKABLE);
    small_btn(r3, "Export SD", setup_export_sd_clicked);
    small_btn(r3, "Import SD", setup_import_sd_clicked);

    lv_obj_t *b_rst = small_btn(c_pr, "Reset Defaults", setup_reset_clicked);
    lv_obj_set_flex_grow(b_rst, 0);
    lv_obj_set_width(b_rst, lv_pct(100));
    lv_obj_set_style_bg_color(b_rst, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_text_color(b_rst, lv_color_hex(UI_COLOR_TEXT), 0);

    d.kb = ui_keyboard_create(d.root, d.ta_uri, LV_SYMBOL_OK);
    if (d.kb) {
        lv_obj_add_flag(d.kb, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(d.kb, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_add_flag(d.kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(d.kb, setup_mqtt_save, LV_EVENT_READY, NULL);
    }
    refresh_setup();
}

static void show_deck(void)
{
    prof_kb_cancel(NULL);
    d.view = VIEW_DECK;
    d.setup_list = NULL;
    d.card_bt = NULL;
    d.card_presets = NULL;
    d.lbl_setup_bt = NULL;
    d.ta_uri = NULL;
    d.ta_user = NULL;
    d.ta_pass = NULL;
    d.kb = NULL;
    memset(d.keys, 0, sizeof(d.keys));

    const deck_profile_t *p = deck_profiles_get(d.profile_idx);
    lv_obj_remove_flag(d.root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clean(d.root);
    lv_obj_set_style_pad_hor(d.root, 12, 0);
    lv_obj_set_style_pad_top(d.root, 2, 0);
    lv_obj_set_style_pad_bottom(d.root, 12, 0);
    lv_obj_set_style_pad_row(d.root, 8, 0);

    ui_app_title_set(d.root, p ? p->name : "Stream Deck");
    ui_app_actions_clear(d.root);
    ui_app_action_add(d.root, LV_SYMBOL_SETTINGS, open_setup_clicked);
    ui_app_action_add(d.root, LV_SYMBOL_LIST, open_profiles_clicked);

    // Compact status row: profile index + hint on left, BLE & MQTT status on right
    lv_obj_t *srow = lv_obj_create(d.root);
    lv_obj_remove_style_all(srow);
    lv_obj_set_size(srow, lv_pct(100), 22);
    lv_obj_set_flex_flow(srow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(srow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *pinfo = lv_label_create(srow);
    lv_label_set_text_fmt(pinfo, "%d/%d · Hold key to edit", d.profile_idx + 1, deck_profiles_count());
    lv_obj_set_style_text_font(pinfo, &ui_font_14, 0);
    lv_obj_set_style_text_color(pinfo, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    lv_obj_t *badges = lv_obj_create(srow);
    lv_obj_remove_style_all(badges);
    lv_obj_set_size(badges, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(badges, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(badges, 12, 0);

    d.lbl_mqtt = lv_label_create(badges);
    lv_obj_set_style_text_font(d.lbl_mqtt, &ui_font_14, 0);
    d.lbl_ble = lv_label_create(badges);
    lv_obj_set_style_text_font(d.lbl_ble, &ui_font_14, 0);
    lv_obj_add_flag(d.lbl_ble, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(d.lbl_ble, ble_badge_clicked, LV_EVENT_CLICKED, NULL);

    // Clean, uncluttered 3x2 key grid
    lv_obj_t *grid = lv_obj_create(d.root);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, lv_pct(100), KEY_H * 2 + KEY_GAP);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, KEY_GAP, 0);
    lv_obj_set_style_pad_column(grid, KEY_GAP, 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

    if (p) {
        for (int i = 0; i < p->key_count; i++) {
            const deck_key_t *dk = &p->keys[i];
            lv_obj_t *card = lv_obj_create(grid);
            lv_obj_remove_style_all(card);
            lv_obj_set_size(card, KEY_W, KEY_H);
            ui_glass_style(card);
            lv_obj_set_style_radius(card, 20, 0);
            lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_ACCENT), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(card, LV_OPA_40, LV_STATE_PRESSED);
            lv_obj_set_style_pad_all(card, 14, 0);
            lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_event_cb(card, key_clicked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
            lv_obj_add_event_cb(card, key_long_pressed, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);

            lv_obj_t *icon = lv_label_create(card);
            lv_label_set_text(icon, dk->symbol ? dk->symbol : LV_SYMBOL_SETTINGS);
            lv_obj_set_style_text_font(icon, &ui_font_24, 0);

            lv_obj_t *title = lv_label_create(card);
            lv_label_set_text(title, dk->label);
            lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_width(title, KEY_W - 28);
            lv_obj_set_style_text_font(title, &ui_font_16, 0);

            lv_obj_t *sub = NULL;
            if (dk->kind == DECK_KEY_EMPTY) {
                lv_obj_align(icon, LV_ALIGN_CENTER, 0, -10);
                lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_align(title, LV_ALIGN_CENTER, 0, 18);
            } else if (dk->kind == DECK_KEY_MQTT) {
                lv_obj_align(icon, LV_ALIGN_TOP_LEFT, 0, 0);
                lv_obj_align(title, LV_ALIGN_BOTTOM_LEFT, 0, -18);
                sub = lv_label_create(card);
                lv_label_set_text(sub, "--");
                lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
                lv_obj_set_width(sub, KEY_W - 28);
                lv_obj_set_style_text_font(sub, &ui_font_14, 0);
                lv_obj_align(sub, LV_ALIGN_BOTTOM_LEFT, 0, 0);
            } else {
                // Clean breathable BLE key: Icon + Label only (no cluttered corner badges)
                lv_obj_align(icon, LV_ALIGN_TOP_LEFT, 0, 2);
                lv_obj_align(title, LV_ALIGN_BOTTOM_LEFT, 0, -2);
            }

            d.keys[i] = (key_ui_t) { card, icon, title, sub };
        }
    }

    // Bottom PC monitor plate (CPU + sparkline, Memory + bar, CPU temp + bar)
    lv_obj_t *mon = lv_obj_create(d.root);
    lv_obj_remove_style_all(mon);
    lv_obj_set_size(mon, lv_pct(100), 76);
    ui_glass_style(mon);
    lv_obj_set_style_radius(mon, 20, 0);
    lv_obj_set_style_pad_hor(mon, 16, 0);
    lv_obj_set_style_pad_ver(mon, 10, 0);
    lv_obj_set_flex_flow(mon, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mon, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(mon, LV_OBJ_FLAG_SCROLLABLE);

    // Col 1: CPU + sparkline
    lv_obj_t *c1 = lv_obj_create(mon);
    lv_obj_remove_style_all(c1);
    lv_obj_set_size(c1, 134, 54);
    lv_obj_t *l_cpu_h = lv_label_create(c1);
    lv_label_set_text(l_cpu_h, "CPU");
    lv_obj_set_style_text_font(l_cpu_h, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_cpu_h, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    d.lbl_cpu = lv_label_create(c1);
    lv_obj_set_style_text_font(d.lbl_cpu, &ui_font_24, 0);
    lv_obj_set_pos(d.lbl_cpu, 0, 20);
    d.spark_line = lv_line_create(c1);
    lv_obj_set_pos(d.spark_line, 74, 22);
    lv_obj_set_style_line_width(d.spark_line, 2, 0);
    lv_obj_set_style_line_color(d.spark_line, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_set_style_line_rounded(d.spark_line, true, 0);

    // Col 2: Memory + bar
    lv_obj_t *c2 = lv_obj_create(mon);
    lv_obj_remove_style_all(c2);
    lv_obj_set_size(c2, 126, 54);
    lv_obj_t *l_ram_h = lv_label_create(c2);
    lv_label_set_text(l_ram_h, "Memory");
    lv_obj_set_style_text_font(l_ram_h, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_ram_h, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    d.lbl_ram = lv_label_create(c2);
    lv_obj_set_style_text_font(d.lbl_ram, &ui_font_20, 0);
    lv_obj_set_pos(d.lbl_ram, 0, 18);
    d.bar_ram = lv_bar_create(c2);
    lv_obj_set_size(d.bar_ram, 112, 6);
    lv_obj_set_pos(d.bar_ram, 0, 46);
    lv_obj_set_style_bg_color(d.bar_ram, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_color(d.bar_ram, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);

    // Col 3: CPU Temp + bar
    lv_obj_t *c3 = lv_obj_create(mon);
    lv_obj_remove_style_all(c3);
    lv_obj_set_size(c3, 126, 54);
    lv_obj_t *l_tmp_h = lv_label_create(c3);
    lv_label_set_text(l_tmp_h, "CPU temp");
    lv_obj_set_style_text_font(l_tmp_h, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_tmp_h, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    d.lbl_temp = lv_label_create(c3);
    lv_obj_set_style_text_font(d.lbl_temp, &ui_font_20, 0);
    lv_obj_set_pos(d.lbl_temp, 0, 18);
    d.bar_temp = lv_bar_create(c3);
    lv_obj_set_size(d.bar_temp, 112, 6);
    lv_obj_set_pos(d.bar_temp, 0, 46);
    lv_obj_set_style_bg_color(d.bar_temp, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_color(d.bar_temp, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);

    refresh_badges();
    refresh_keys();
    refresh_pc_stats();
}

/* ---------- app callbacks ---------- */

static void deck_create(lv_obj_t *parent)
{
    int saved_idx = d.profile_idx;
    memset(&d, 0, sizeof(d));
    d.root = parent;
    deck_profiles_load();
    d.profile_idx = saved_idx < deck_profiles_count() ? saved_idx : 0;
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    show_deck();
    const deck_profile_t *cur = deck_profiles_get(d.profile_idx);
    ESP_LOGI(TAG, "opened profile '%s'", cur ? cur->name : "none");
}

static void deck_destroy(void)
{
    prof_kb_cancel(NULL);
    lv_async_call_cancel(open_profiles_async, NULL);
    lv_async_call_cancel(open_setup_async, NULL);
    lv_async_call_cancel(open_editor_async, NULL);
    lv_async_call_cancel(return_deck_async, NULL);
    d.root = NULL;
}

static bool deck_back(void)
{
    if (d.view == VIEW_DECK) {
        return false;
    }
    if (d.view == VIEW_PROFILES && d.prof_box) {
        prof_kb_cancel(NULL);
        return true;
    }
    if (d.view == VIEW_SETUP && d.kb && !lv_obj_has_flag(d.kb, LV_OBJ_FLAG_HIDDEN)) {
        hide_setup_kb();
        return true;
    }
    motion_reveal_begin();
    show_deck();
    motion_reveal_side(false);
    return true;
}

static void deck_event(hub_event_id_t event, int arg)
{
    (void)arg;
    switch (event) {
    case HUB_EVT_BT_CHANGED:
    case HUB_EVT_MQTT_CHANGED:
        refresh_badges();
        refresh_setup();
        break;
    case HUB_EVT_MQTT_MESSAGE:
        refresh_keys();
        refresh_pc_stats();
        break;
    case HUB_EVT_STORE_CHANGED:
        deck_profiles_load();
        if (d.profile_idx >= deck_profiles_count()) {
            d.profile_idx = 0;
        }
        if (d.view == VIEW_DECK && d.root) {
            show_deck();
        }
        break;
    case HUB_EVT_THEME_CHANGED:
        if (d.root) {
            if (d.view == VIEW_SETUP) {
                show_setup();
            } else if (d.view == VIEW_PROFILES) {
                show_profiles();
            } else if (d.view == VIEW_EDIT_KEY) {
                show_key_editor(d.edit_key_idx);
            } else {
                show_deck();
            }
        }
        break;
    default:
        break;
    }
}

static void deck_tick(void)
{
    refresh_pc_stats();
}

HUB_APP_ICON(app_icon, deck);

static const app_desc_t deck_app = {
    .name = "Stream Deck",
    .icon = LV_SYMBOL_SETTINGS,
    .icon_img = &app_icon,
    .color = 0x1D3C48,
    .order = 5,
    .handles_theme = true,
    .create = deck_create,
    .destroy = deck_destroy,
    .on_back = deck_back,
    .on_tick = deck_tick,
    .on_event = deck_event,
};
HUB_REGISTER_APP(deck_app);
