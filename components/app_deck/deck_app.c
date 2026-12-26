/*
 * Wireless Stream Deck app: 3x2 Ridge glass keys (BLE HID PC shortcuts + stateful MQTT IoT
 * toggles) with a live PC telemetry strip (CPU sparkline, RAM & temperature bars) and an
 * in-app Bluetooth/MQTT setup page.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "app_registry.h"
#include "services/bt_svc.h"
#include "services/mqtt_svc.h"
#include "ui/keyboard.h"
#include "ui/motion.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "deck_profiles.h"

static const char *TAG = "deck_app";

#define KEY_W           146
#define KEY_H           112
#define KEY_GAP         9
#define SPARK_W         56
#define SPARK_H         24

typedef struct {
    lv_obj_t *card;
    lv_obj_t *icon;
    lv_obj_t *tag;
    lv_obj_t *title;
    lv_obj_t *sub;
} key_ui_t;

static struct {
    lv_obj_t *root;
    int profile_idx;
    bool in_setup;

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
    lv_obj_t *card_bt;
    lv_obj_t *lbl_setup_bt;
    lv_obj_t *btn_setup_bt;
    lv_obj_t *lbl_setup_mqtt;
    lv_obj_t *ta_uri;
    lv_obj_t *kb;
} d;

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

/* ---------- live state refresh ---------- */

static void refresh_badges(void)
{
    if (d.in_setup || !d.lbl_ble || !d.lbl_mqtt) {
        return;
    }
    bt_svc_status_t bt;
    bt_svc_get_status(&bt);
    lv_label_set_text(d.lbl_ble, bt.hid_ready ? LV_SYMBOL_BLUETOOTH " HID ready"
                               : bt.connected ? LV_SYMBOL_BLUETOOTH " Connected"
                               : bt.enabled   ? LV_SYMBOL_BLUETOOTH " Pair PC"
                                              : LV_SYMBOL_BLUETOOTH " Off");
    lv_obj_set_style_text_color(d.lbl_ble,
        lv_color_hex(bt.hid_ready ? UI_COLOR_ACCENT : bt.enabled ? UI_COLOR_TEXT : ui_palette()->icon_off), 0);

    mqtt_svc_status_t mq;
    mqtt_svc_get_status(&mq);
    lv_label_set_text(d.lbl_mqtt, mq.connected ? "MQTT online"
                                : mq.enabled   ? "MQTT connecting"
                                               : "MQTT off");
    lv_obj_set_style_text_color(d.lbl_mqtt,
        lv_color_hex(mq.connected ? UI_COLOR_ACCENT : ui_palette()->icon_off), 0);
}

static void style_key_state(int idx, const deck_key_t *dk)
{
    if (idx < 0 || idx >= DECK_KEYS_PER_PAGE || !d.keys[idx].card) {
        return;
    }
    key_ui_t *ku = &d.keys[idx];
    bool lit = false;
    char state_text[MQTT_VALUE_LEN] = { 0 };
    if (dk->kind == DECK_KEY_MQTT) {
        if (dk->state_topic[0] && mqtt_svc_get_topic_state(dk->state_topic, state_text, sizeof(state_text))) {
            lit = state_is_on(state_text);
            lv_label_set_text(ku->sub, state_text);
        } else {
            lv_label_set_text(ku->sub, dk->sub);
        }
    }
    if (lit) {
        bool night = ui_night_is_enabled();
        lv_obj_set_style_bg_color(ku->card, lv_color_hex(night ? 0xD89A38 : 0xFFC565), 0);
        lv_obj_set_style_bg_opa(ku->card, LV_OPA_90, 0);
        lv_obj_set_style_text_color(ku->icon, lv_color_hex(0x241907), 0);
        lv_obj_set_style_text_color(ku->title, lv_color_hex(0x241907), 0);
        lv_obj_set_style_text_color(ku->sub, lv_color_hex(0x473312), 0);
        lv_obj_set_style_text_color(ku->tag, lv_color_hex(0x473312), 0);
    } else {
        ui_glass_style(ku->card);
        lv_obj_set_style_radius(ku->card, 20, 0);
        lv_obj_set_style_text_color(ku->icon, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_set_style_text_color(ku->title, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_set_style_text_color(ku->sub, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_set_style_text_color(ku->tag, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    }
}

static void refresh_keys(void)
{
    if (d.in_setup) {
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
    if (d.in_setup || !d.lbl_cpu) {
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
    if (!d.in_setup || !d.lbl_setup_bt) {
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

static void next_profile_async(void *unused)
{
    int n = deck_profiles_count();
    if (n <= 1) {
        return;
    }
    d.profile_idx = (d.profile_idx + 1) % n;
    motion_reveal_begin();
    show_deck();
    motion_reveal_side(true);
}

static void next_profile_clicked(lv_event_t *e)
{
    lv_async_call(next_profile_async, NULL);
}

static void open_setup_async(void *unused)
{
    motion_reveal_begin();
    show_setup();
    motion_reveal_side(true);
}

static void open_setup_clicked(lv_event_t *e)
{
    lv_async_call(open_setup_async, NULL);
}

static void ble_badge_clicked(lv_event_t *e)
{
    esp_err_t err = bt_svc_set_enabled(!bt_svc_is_enabled());
    if (err == ESP_ERR_NO_MEM) {
        ui_toast_show("Not enough memory for Bluetooth");
    }
    refresh_badges();
}

static void setup_bt_toggle(lv_event_t *e)
{
    esp_err_t err = bt_svc_set_enabled(!bt_svc_is_enabled());
    if (err == ESP_ERR_NO_MEM) {
        ui_toast_show("Not enough memory for Bluetooth");
    }
    refresh_setup();
}

static void setup_bt_forget(lv_event_t *e)
{
    if (bt_svc_clear_bonds() == ESP_OK) {
        ui_toast_show("Paired PCs cleared");
    } else {
        ui_toast_show("Turn Bluetooth on first");
    }
}

static void hide_setup_kb(void)
{
    if (d.kb) {
        lv_obj_add_flag(d.kb, LV_OBJ_FLAG_HIDDEN);
    }
    if (d.card_bt) {
        lv_obj_remove_flag(d.card_bt, LV_OBJ_FLAG_HIDDEN);
    }
}

static void setup_mqtt_save(lv_event_t *e)
{
    const char *uri = lv_textarea_get_text(d.ta_uri);
    if (!uri[0]) {
        mqtt_svc_set_enabled(false);
        ui_toast_show("MQTT turned off");
    } else {
        mqtt_svc_set_config(uri, "", "", true);
        ui_toast_show("MQTT broker saved");
    }
    hide_setup_kb();
    refresh_setup();
}

static void setup_mqtt_off(lv_event_t *e)
{
    mqtt_svc_set_enabled(false);
    hide_setup_kb();
    refresh_setup();
}

static void uri_clicked(lv_event_t *e)
{
    if (d.card_bt) {
        lv_obj_add_flag(d.card_bt, LV_OBJ_FLAG_HIDDEN);   // move MQTT card above the keyboard
    }
    if (d.kb) {
        lv_obj_remove_flag(d.kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(d.kb);
    }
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
    lv_obj_set_style_text_font(l, &ui_font_16, 0);
    lv_obj_center(l);
    return btn;
}

static void show_setup(void)
{
    d.in_setup = true;
    d.lbl_ble = NULL;
    d.lbl_mqtt = NULL;
    d.lbl_cpu = NULL;
    lv_obj_clean(d.root);
    lv_obj_set_style_pad_all(d.root, 12, 0);
    lv_obj_set_style_pad_row(d.root, 10, 0);
    ui_app_title_set(d.root, "Deck Setup");
    ui_app_actions_clear(d.root);

    // Card 1: BLE HID
    lv_obj_t *c_bt = ui_card_create(d.root, "BLE HID Keyboard");
    d.card_bt = c_bt;
    d.lbl_setup_bt = lv_label_create(c_bt);
    lv_obj_set_width(d.lbl_setup_bt, lv_pct(100));
    lv_label_set_long_mode(d.lbl_setup_bt, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(d.lbl_setup_bt, &ui_font_16, 0);

    lv_obj_t *r1 = lv_obj_create(c_bt);
    lv_obj_remove_style_all(r1);
    lv_obj_set_size(r1, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r1, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r1, 10, 0);
    d.btn_setup_bt = small_btn(r1, "Turn On", setup_bt_toggle);
    lv_obj_t *b_fgt = small_btn(r1, "Forget PC", setup_bt_forget);
    lv_obj_set_style_bg_color(b_fgt, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_text_color(b_fgt, lv_color_hex(UI_COLOR_TEXT), 0);

    // Card 2: MQTT Broker
    lv_obj_t *c_mq = ui_card_create(d.root, "MQTT Broker");
    d.lbl_setup_mqtt = lv_label_create(c_mq);
    lv_obj_set_style_text_font(d.lbl_setup_mqtt, &ui_font_14, 0);
    lv_obj_set_style_text_color(d.lbl_setup_mqtt, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    mqtt_svc_status_t mq;
    mqtt_svc_get_status(&mq);
    d.ta_uri = lv_textarea_create(c_mq);
    lv_obj_set_width(d.ta_uri, lv_pct(100));
    lv_textarea_set_one_line(d.ta_uri, true);
    lv_textarea_set_placeholder_text(d.ta_uri, "mqtt://192.168.1.10:1883");
    if (mq.uri[0]) {
        lv_textarea_set_text(d.ta_uri, mq.uri);
    }
    lv_obj_add_event_cb(d.ta_uri, uri_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *r2 = lv_obj_create(c_mq);
    lv_obj_remove_style_all(r2);
    lv_obj_set_size(r2, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r2, 10, 0);
    small_btn(r2, "Save & Connect", setup_mqtt_save);
    lv_obj_t *b_off = small_btn(r2, "Disconnect", setup_mqtt_off);
    lv_obj_set_style_bg_color(b_off, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_text_color(b_off, lv_color_hex(UI_COLOR_TEXT), 0);

    d.kb = ui_keyboard_create(d.root, d.ta_uri, LV_SYMBOL_OK);
    if (d.kb) {
        lv_obj_add_flag(d.kb, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(d.kb, LV_ALIGN_BOTTOM_MID, 0, 12);
        lv_obj_add_flag(d.kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(d.kb, setup_mqtt_save, LV_EVENT_READY, NULL);
    }
    refresh_setup();
}

static void show_deck(void)
{
    d.in_setup = false;
    d.card_bt = NULL;
    d.lbl_setup_bt = NULL;
    d.kb = NULL;
    memset(d.keys, 0, sizeof(d.keys));

    const deck_profile_t *p = deck_profiles_get(d.profile_idx);
    lv_obj_clean(d.root);
    lv_obj_set_style_pad_hor(d.root, 12, 0);
    lv_obj_set_style_pad_top(d.root, 2, 0);
    lv_obj_set_style_pad_bottom(d.root, 12, 0);
    lv_obj_set_style_pad_row(d.root, 8, 0);

    ui_app_title_set(d.root, p ? p->name : "Stream Deck");
    ui_app_actions_clear(d.root);
    ui_app_action_add(d.root, LV_SYMBOL_SETTINGS, open_setup_clicked);
    if (deck_profiles_count() > 1) {
        ui_app_action_add(d.root, LV_SYMBOL_LIST, next_profile_clicked);
    }

    // Status row: profile count on left, BLE & MQTT badges on right
    lv_obj_t *srow = lv_obj_create(d.root);
    lv_obj_remove_style_all(srow);
    lv_obj_set_size(srow, lv_pct(100), 22);
    lv_obj_set_flex_flow(srow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(srow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *pinfo = lv_label_create(srow);
    lv_label_set_text_fmt(pinfo, "Profile %d / %d", d.profile_idx + 1, deck_profiles_count());
    lv_obj_set_style_text_font(pinfo, &ui_font_14, 0);
    lv_obj_set_style_text_color(pinfo, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    lv_obj_t *badges = lv_obj_create(srow);
    lv_obj_remove_style_all(badges);
    lv_obj_set_size(badges, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(badges, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(badges, 14, 0);

    d.lbl_mqtt = lv_label_create(badges);
    lv_obj_set_style_text_font(d.lbl_mqtt, &ui_font_14, 0);
    d.lbl_ble = lv_label_create(badges);
    lv_obj_set_style_text_font(d.lbl_ble, &ui_font_14, 0);
    lv_obj_add_flag(d.lbl_ble, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(d.lbl_ble, ble_badge_clicked, LV_EVENT_CLICKED, NULL);

    // 3x2 key grid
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
            lv_obj_set_style_pad_all(card, 12, 0);
            lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_event_cb(card, key_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

            lv_obj_t *icon = lv_label_create(card);
            lv_label_set_text(icon, dk->symbol);
            lv_obj_set_style_text_font(icon, &ui_font_24, 0);
            lv_obj_align(icon, LV_ALIGN_TOP_LEFT, 0, 0);

            lv_obj_t *tag = lv_label_create(card);
            lv_label_set_text(tag, dk->kind == DECK_KEY_MQTT ? "MQTT" : "BLE");
            lv_obj_set_style_text_font(tag, &ui_font_14, 0);
            lv_obj_align(tag, LV_ALIGN_TOP_RIGHT, 0, 2);

            lv_obj_t *title = lv_label_create(card);
            lv_label_set_text(title, dk->label);
            lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_width(title, KEY_W - 24);
            lv_obj_set_style_text_font(title, &ui_font_16, 0);
            lv_obj_align(title, LV_ALIGN_BOTTOM_LEFT, 0, -20);

            lv_obj_t *sub = lv_label_create(card);
            lv_label_set_text(sub, dk->sub);
            lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_width(sub, KEY_W - 24);
            lv_obj_set_style_text_font(sub, &ui_font_14, 0);
            lv_obj_align(sub, LV_ALIGN_BOTTOM_LEFT, 0, 0);

            d.keys[i] = (key_ui_t) { card, icon, tag, title, sub };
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
    ESP_LOGI(TAG, "opened profile '%s'", deck_profiles_get(d.profile_idx)->name);
}

static void deck_destroy(void)
{
    lv_async_call_cancel(next_profile_async, NULL);
    lv_async_call_cancel(open_setup_async, NULL);
    d.root = NULL;
}

static bool deck_back(void)
{
    if (!d.in_setup) {
        return false;
    }
    if (d.kb && !lv_obj_has_flag(d.kb, LV_OBJ_FLAG_HIDDEN)) {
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
        if (!d.in_setup && d.root) {
            show_deck();
        }
        break;
    default:
        break;
    }
}

HUB_APP_ICON(app_icon, deck);

static const app_desc_t deck_app = {
    .name = "Stream Deck",
    .icon = LV_SYMBOL_SETTINGS,
    .icon_img = &app_icon,
    .color = 0x1D3C48,
    .order = 5,
    .create = deck_create,
    .destroy = deck_destroy,
    .on_back = deck_back,
    .on_event = deck_event,
};
HUB_REGISTER_APP(deck_app);
