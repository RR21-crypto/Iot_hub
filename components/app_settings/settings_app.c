/*
 * Settings: a menu with one page per topic. WiFi (scan, connect, forget), display and sound,
 * firmware update over WiFi (OTA), MicroSD and storage, board info.
 * Scrollable lists (Display & Sound, WiFi scan results) use motion_scroller for 60 fps scrolling.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_timer.h"
#include "bsp/esp-bsp.h"
#include "app_registry.h"
#include "hub_config.h"
#include "i2c/i2c_scan.h"
#include "services/bt_svc.h"
#include "services/ota_svc.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "services/time_svc.h"
#include "services/weather_svc.h"
#include "services/wifi_svc.h"
#include "ui/keyboard.h"
#include "ui/motion.h"
#include "ui/recents.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"

typedef enum { PAGE_WIFI, PAGE_BT, PAGE_DISPLAY, PAGE_TIME, PAGE_UPDATE, PAGE_STORAGE, PAGE_SYSTEM, PAGE_COUNT, PAGE_MENU } page_t;

static lv_obj_t *root;
static page_t page;
static lv_obj_t *display_list;
static bool built_night;
static ui_look_mode_t built_look;
static lv_obj_t *menu_state[PAGE_COUNT];
static lv_obj_t *lbl_wifi;
static lv_obj_t *sw_wifi;
static lv_obj_t *btn_scan;
static lv_obj_t *list_aps;
static lv_obj_t *lbl_bt;
static lv_obj_t *sw_bt;
static lv_obj_t *btn_pair;
static lv_obj_t *list_bonds;
static bt_bond_info_t bonds[8];
static int bond_count;
static lv_obj_t *lbl_tz_info;
static lv_obj_t *lbl_tz_val;
static lv_obj_t *tz_manual_row;
static lv_obj_t *lbl_time_preview;
static lv_obj_t *lbl_date_preview;
static lv_obj_t *lbl_update;
static lv_obj_t *lbl_memory;
static lv_obj_t *lbl_uptime;
static lv_obj_t *dialog;            // password dialog, NULL when closed
static lv_obj_t *ta_password;

static wifi_svc_ap_t aps[WIFI_SVC_MAX_APS];
static char join_ssid[WIFI_SVC_SSID_LEN];    // the password dialog is for this one (a new scan changes aps[])

static lv_obj_t *info_label_create(lv_obj_t *card)
{
    lv_obj_t *lbl = lv_label_create(card);
    lv_obj_set_width(lbl, lv_pct(100));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_WRAP);
    return lbl;
}

static lv_obj_t *button_create(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, 44);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    return btn;
}

static lv_obj_t *row_create(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

/* ---------- WiFi ---------- */

static void update_wifi(void)
{
    if (page != PAGE_WIFI) {
        return;
    }
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    switch (st.state) {
    case WIFI_SVC_NOT_SET:
        lv_label_set_text(lbl_wifi, "Not connected. Choose a network.");
        break;
    case WIFI_SVC_CONNECTING:
        lv_label_set_text_fmt(lbl_wifi, "Connecting to %s...", st.ssid);
        break;
    case WIFI_SVC_CONNECTED:
        lv_label_set_text_fmt(lbl_wifi, "Connected: %s\nIP: %s   Signal: %d dBm\nAccess point: %s",
                              st.ssid, st.ip, st.rssi, st.bssid);
        break;
    case WIFI_SVC_OFF:
        lv_label_set_text(lbl_wifi, "WiFi is off. Turn it on in the Control Center (swipe down from the top).");
        break;
    case WIFI_SVC_FAILED:
        lv_label_set_text_fmt(lbl_wifi, "Failed to join %s: %s\nRetrying...", st.ssid, st.fail_reason);
        break;
    }
}

static void update_ota(void)
{
    if (page != PAGE_UPDATE) {
        return;
    }
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    const char *version = esp_app_get_description()->version;
    const char *code = ota_svc_code();
    if (st.state == WIFI_SVC_CONNECTED && code) {
        lv_label_set_text_fmt(lbl_update, "Version: %s\nOpen in a browser:\nhttp://%s/\nCode: %s",
                              version, st.ip, code);
    } else {
        lv_label_set_text_fmt(lbl_update, "Version: %s\nConnect WiFi to update without a cable.", version);
    }
}

static void dialog_close(void)
{
    recents_set_private(false);
    if (dialog) {
        lv_obj_delete(dialog);
        dialog = NULL;
        ta_password = NULL;
    }
}

static void dialog_close_async(void *unused)
{
    dialog_close();
}

static void connect_clicked(lv_event_t *e)
{
    const char *pw = lv_textarea_get_text(ta_password);
    if (strlen(pw) < 8) {
        ui_toast_show("Password must be at least 8 characters");
        return;
    }
    wifi_svc_connect(join_ssid, pw);
    lv_obj_add_flag(lv_obj_get_parent(list_aps), LV_OBJ_FLAG_HIDDEN);
    update_wifi();
    lv_async_call(dialog_close_async, NULL);    // don't delete the dialog inside its own event
}

static void cancel_clicked(lv_event_t *e)
{
    lv_async_call(dialog_close_async, NULL);
}

static void password_dialog_open(void)
{
    recents_set_private(true);
    // Full-screen panel over the app (under the status bar)
    dialog = lv_obj_create(lv_obj_get_screen(root));
    lv_obj_set_size(dialog, UI_SCREEN_W, UI_SCREEN_H - UI_STATUSBAR_H);
    lv_obj_set_pos(dialog, 0, UI_STATUSBAR_H);
    lv_obj_set_style_radius(dialog, 0, 0);
    lv_obj_set_style_border_width(dialog, 0, 0);
    lv_obj_set_style_bg_color(dialog, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_flex_flow(dialog, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(dialog, 10, 0);
    lv_obj_remove_flag(dialog, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(dialog);
    lv_label_set_text_fmt(title, LV_SYMBOL_WIFI "  %s", join_ssid);
    lv_obj_set_style_text_color(title, lv_color_hex(UI_COLOR_ACCENT), 0);

    ta_password = lv_textarea_create(dialog);
    lv_obj_set_width(ta_password, lv_pct(100));
    lv_textarea_set_one_line(ta_password, true);
    lv_textarea_set_password_mode(ta_password, false);     // easier to type correctly on a small keyboard
    lv_textarea_set_placeholder_text(ta_password, "Password");
    lv_obj_set_style_bg_color(ta_password, lv_color_hex(ui_palette()->editor_bg), 0);
    lv_obj_set_style_text_color(ta_password, lv_color_hex(UI_COLOR_TEXT), 0);

    lv_obj_t *row = row_create(dialog);
    button_create(row, LV_SYMBOL_CLOSE " Cancel", cancel_clicked);
    button_create(row, LV_SYMBOL_OK " Connect", connect_clicked);

    lv_obj_t *kb = ui_keyboard_create(dialog, ta_password, LV_SYMBOL_OK);
    if (kb) {
        lv_obj_add_flag(kb, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, lv_obj_get_style_pad_bottom(dialog, 0));
        lv_obj_add_event_cb(kb, connect_clicked, LV_EVENT_READY, NULL);
    }
}

static void confirm_join_open_ap(void *unused)
{
    (void)unused;
    wifi_svc_connect(join_ssid, "");
    lv_obj_add_flag(lv_obj_get_parent(list_aps), LV_OBJ_FLAG_HIDDEN);
    update_wifi();
}

static void ap_clicked(lv_event_t *e)
{
    const wifi_svc_ap_t *ap = &aps[(int)(intptr_t)lv_event_get_user_data(e)];
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    if (st.state == WIFI_SVC_CONNECTED && lv_strcmp(st.ssid, ap->ssid) == 0) {
        ui_toast_show("Already connected");
        return;
    }
    strlcpy(join_ssid, ap->ssid, sizeof(join_ssid));
    if (ap->secure) {
        password_dialog_open();
    } else {
        char msg[96];
        lv_snprintf(msg, sizeof(msg), "Join open network \"%s\" without a password?", join_ssid);
        ui_confirm("Join open WiFi?", msg, "Join", false, confirm_join_open_ap, NULL);
    }
}

static void show_scan_results(void)
{
    if (page != PAGE_WIFI) {
        return;
    }
    lv_label_set_text(lv_obj_get_child(btn_scan, 0), LV_SYMBOL_REFRESH " Scan");
    lv_obj_clean(list_aps);
    int n = wifi_svc_scan_results(aps, WIFI_SVC_MAX_APS);
    if (n == 0) {
        lv_label_set_text(lv_label_create(list_aps), "   No networks found");
    }
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    for (int i = 0; i < n; i++) {
        bool joined = st.state == WIFI_SVC_CONNECTED && lv_strcmp(st.ssid, aps[i].ssid) == 0;
        lv_obj_t *item = lv_obj_create(list_aps);
        lv_obj_remove_style_all(item);
        lv_obj_set_size(item, lv_pct(100), 54);
        lv_obj_set_style_bg_color(item, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(item, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_remove_flag(item, LV_OBJ_FLAG_PRESS_LOCK);       // sliding off a row is not a tap
        lv_obj_add_event_cb(item, ap_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *icon = lv_label_create(item);
        lv_label_set_text(icon, LV_SYMBOL_WIFI);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 18, 0);
        // Weak networks have a pale icon
        lv_obj_set_style_text_color(icon, lv_color_hex(aps[i].rssi > -70 ? UI_COLOR_ACCENT : ui_palette()->icon_off), 0);
        lv_obj_t *name = lv_label_create(item);
        lv_label_set_text(name, aps[i].ssid);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_size(name, 260, lv_font_get_line_height(&ui_font_20));
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 58, 0);
        lv_obj_t *info = lv_label_create(item);
        if (joined) {
            lv_label_set_text(info, LV_SYMBOL_OK);
            lv_obj_set_style_text_color(info, lv_color_hex(UI_COLOR_ACCENT), 0);
        } else {
            lv_label_set_text_fmt(info, "%s%s", aps[i].secure ? "Locked" : "Open",
                                  aps[i].rssi > -60 ? "  High" : aps[i].rssi > -75 ? "  Med" : "  Low");
            lv_obj_set_style_text_font(info, &ui_font_14, 0);
            lv_obj_set_style_text_color(info, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        }
        lv_obj_align(info, LV_ALIGN_RIGHT_MID, -16, 0);
    }
    lv_obj_remove_flag(lv_obj_get_parent(list_aps), LV_OBJ_FLAG_HIDDEN);
}

static void wifi_sw_changed(lv_event_t *e)
{
    bool on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    wifi_svc_set_enabled(on);
    update_wifi();
    if (on && wifi_svc_scan_start() == ESP_OK) {
        lv_label_set_text(lv_obj_get_child(btn_scan, 0), "Scanning...");
    } else if (!on && list_aps) {
        lv_obj_add_flag(lv_obj_get_parent(list_aps), LV_OBJ_FLAG_HIDDEN);
    }
}

static void scan_clicked(lv_event_t *e)
{
    if (wifi_svc_scan_start() == ESP_OK) {
        lv_label_set_text(lv_obj_get_child(btn_scan, 0), "Scanning...");
    } else {
        ui_toast_show("Scan failed, try again in a moment");
    }
}

static void confirm_forget_wifi(void *unused)
{
    (void)unused;
    wifi_svc_forget();
    update_wifi();
    update_ota();
}

static void forget_clicked(lv_event_t *e)
{
    (void)e;
    ui_confirm("Forget WiFi?", "Remove the saved WiFi network and disconnect?",
               LV_SYMBOL_TRASH " Forget", true, confirm_forget_wifi, NULL);
}

static void wifi_page(void)
{
    lv_obj_t *wifi = ui_card_create(root, NULL);
    lv_obj_t *top = row_create(wifi);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *lbl = lv_label_create(top);
    lv_label_set_text(lbl, "WiFi");
    sw_wifi = lv_switch_create(top);
    lv_obj_set_size(sw_wifi, 60, 32);
    lv_obj_set_state(sw_wifi, LV_STATE_CHECKED, wifi_svc_is_enabled());
    lv_obj_add_event_cb(sw_wifi, wifi_sw_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lbl_wifi = info_label_create(wifi);
    lv_obj_t *row = row_create(wifi);
    btn_scan = button_create(row, LV_SYMBOL_REFRESH " Scan", scan_clicked);
    button_create(row, LV_SYMBOL_TRASH " Forget", forget_clicked);
    list_aps = motion_scroller_create(root);
    lv_obj_set_flex_flow(list_aps, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(lv_obj_get_parent(list_aps), LV_OBJ_FLAG_HIDDEN);
    update_wifi();
    if (wifi_svc_is_enabled() && wifi_svc_scan_start() == ESP_OK) {     // no tap needed to see the list
        lv_label_set_text(lv_obj_get_child(btn_scan, 0), "Scanning...");
    }
}

/* ---------- Bluetooth ---------- */

static void rebuild_bonds_list(void);

static void update_bt(void)
{
    if (page != PAGE_BT || !lbl_bt) {
        return;
    }
    bt_svc_status_t st;
    bt_svc_get_status(&st);
    if (sw_bt) {
        lv_obj_set_state(sw_bt, LV_STATE_CHECKED, st.enabled);
    }
    int left = bt_svc_pairing_left_s();
    if (!st.enabled) {
        lv_label_set_text(lbl_bt, "Bluetooth is off.");
    } else if (st.connected) {
        lv_label_set_text_fmt(lbl_bt, "Connected to %s", st.peer);
    } else if (left > 0) {
        lv_label_set_text_fmt(lbl_bt, "Ready to pair (%d s left).\nChoose \"Anna Hub\" on your PC or phone.", left);
    } else {
        lv_label_set_text(lbl_bt, "On. Tap below to pair a new device.");
    }
    if (btn_pair) {
        lv_obj_set_state(btn_pair, LV_STATE_DISABLED, !st.enabled);
        lv_label_set_text(lv_obj_get_child(btn_pair, 0),
                          left > 0 ? "Pairing open..." : LV_SYMBOL_BLUETOOTH "  Pair a new device");
    }
}

static void bt_sw_changed(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    esp_err_t err = bt_svc_set_enabled(lv_obj_has_state(sw, LV_STATE_CHECKED));
    if (err != ESP_OK) {
        ui_toast_show(err == ESP_ERR_NO_MEM ? "Not enough memory for Bluetooth" : "Bluetooth error");
    }
    update_bt();
    rebuild_bonds_list();
}

static void bt_pair_clicked(lv_event_t *e)
{
    (void)e;
    if (bt_svc_start_pairing(60) == ESP_OK) {
        ui_toast_show("Pairing open for 60 seconds");
        update_bt();
    } else {
        ui_toast_show("Turn on Bluetooth first");
    }
}

static void confirm_forget_bond(void *arg)
{
    int idx = (int)(intptr_t)arg;
    if (idx >= 0 && idx < bond_count) {
        bt_svc_forget_peer(bonds[idx].addr, bonds[idx].addr_type);
        ui_toast_show("Device removed");
        rebuild_bonds_list();
        update_bt();
    }
}

static void bond_forget_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= bond_count) {
        return;
    }
    char msg[96];
    lv_snprintf(msg, sizeof(msg), "Forget paired device %s?", bonds[idx].addr_str);
    ui_confirm("Forget device?", msg, LV_SYMBOL_TRASH " Forget", true, confirm_forget_bond, (void *)(intptr_t)idx);
}

static void rebuild_bonds_list(void)
{
    if (page != PAGE_BT || !list_bonds) {
        return;
    }
    lv_obj_clean(list_bonds);
    if (!bt_svc_is_enabled()) {
        lv_obj_t *l = lv_label_create(list_bonds);
        lv_label_set_text(l, "Turn on Bluetooth to manage paired devices.");
        lv_obj_set_style_text_font(l, &ui_font_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        return;
    }
    bond_count = bt_svc_list_bonds(bonds, 8);
    if (bond_count == 0) {
        lv_obj_t *l = lv_label_create(list_bonds);
        lv_label_set_text(l, "No paired devices yet.");
        lv_obj_set_style_text_font(l, &ui_font_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        return;
    }
    for (int i = 0; i < bond_count; i++) {
        lv_obj_t *card = lv_obj_create(list_bonds);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, lv_pct(100), 58);
        ui_solid_card_style(card);
        lv_obj_set_style_radius(card, 16, 0);
        lv_obj_set_style_pad_hor(card, 14, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *col = lv_obj_create(card);
        lv_obj_remove_style_all(col);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *addr = lv_label_create(col);
        lv_label_set_text(addr, bonds[i].addr_str);
        lv_obj_set_style_text_font(addr, &ui_font_16, 0);
        lv_obj_set_style_text_color(addr, lv_color_hex(UI_COLOR_TEXT), 0);

        lv_obj_t *sub = lv_label_create(col);
        lv_label_set_text(sub, bonds[i].connected ? "Connected" : "Paired");
        lv_obj_set_style_text_font(sub, &ui_font_14, 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(bonds[i].connected ? UI_COLOR_ACCENT : UI_COLOR_TEXT_DIM), 0);

        lv_obj_t *bf = lv_button_create(card);
        lv_obj_set_size(bf, 92, 36);
        lv_obj_set_style_radius(bf, 12, 0);
        lv_obj_set_style_shadow_width(bf, 0, 0);
        lv_obj_set_style_bg_color(bf, lv_color_hex(0xB8463C), 0);
        lv_obj_add_event_cb(bf, bond_forget_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *lf = lv_label_create(bf);
        lv_label_set_text(lf, "Forget");
        lv_obj_set_style_text_font(lf, &ui_font_14, 0);
        lv_obj_set_style_text_color(lf, lv_color_white(), 0);
        lv_obj_center(lf);
    }
}

static void bt_page(void)
{
    lv_obj_t *card = ui_card_create(root, NULL);
    lv_obj_t *top = row_create(card);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *lbl = lv_label_create(top);
    lv_label_set_text(lbl, "Bluetooth");
    sw_bt = lv_switch_create(top);
    lv_obj_set_size(sw_bt, 60, 32);
    lv_obj_set_state(sw_bt, LV_STATE_CHECKED, bt_svc_is_enabled());
    lv_obj_add_event_cb(sw_bt, bt_sw_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lbl_bt = info_label_create(card);
    lv_obj_set_style_text_font(lbl_bt, &ui_font_16, 0);
    btn_pair = button_create(card, LV_SYMBOL_BLUETOOTH "  Pair a new device", bt_pair_clicked);
    lv_obj_set_flex_grow(btn_pair, 0);
    lv_obj_set_size(btn_pair, lv_pct(100), 44);

    list_bonds = motion_scroller_create(root);
    lv_obj_set_flex_flow(list_bonds, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(list_bonds, 10, 0);
    lv_obj_set_style_pad_ver(list_bonds, 8, 0);
    lv_obj_set_style_pad_row(list_bonds, 8, 0);
    lv_obj_set_style_pad_bottom(list_bonds, 24, 0);
    update_bt();
    rebuild_bonds_list();
}

/* ---------- display and sound ---------- */

static void fps_changed(lv_event_t *e)
{
    ui_perf_monitor_set(lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED));
}

static void sound_changed(lv_event_t *e)
{
    ui_sound_set_enabled(lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED));
    ui_sound_beep(1);
}

static void switch_create(lv_obj_t *parent, const char *name, const char *hint, bool on, lv_event_cb_t cb)
{
    lv_obj_t *card = ui_solid_card_create(parent, NULL);
    lv_obj_t *row = row_create(card);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_label_set_text(lv_label_create(row), name);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 64, 34);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_state(sw, LV_STATE_CHECKED, on);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *lbl = info_label_create(card);
    lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_label_set_text(lbl, hint);
}

static void display_page(void);
static void rebuild_display_async(void *unused);

static void look_mode_clicked(lv_event_t *e)
{
    ui_look_mode_t mode = (ui_look_mode_t)(uintptr_t)lv_event_get_user_data(e);
    ui_look_mode_set(mode);
    lv_async_call(rebuild_display_async, NULL);
}

static void sleep_timeout_clicked(lv_event_t *e)
{
    uint16_t sec = (uint16_t)(uintptr_t)lv_event_get_user_data(e);
    ui_screen_timeout_set(sec);
    ui_sound_beep(1);
    lv_async_call(rebuild_display_async, NULL);
}

static void display_page(void)
{
    built_night = ui_night_is_enabled();
    built_look = ui_look_mode_get();
    lv_obj_set_style_pad_all(root, 0, 0);
    display_list = motion_scroller_create(root);
    lv_obj_set_flex_flow(display_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(display_list, 12, 0);
    lv_obj_set_style_pad_bottom(display_list, 16, 0);
    lv_obj_set_style_pad_row(display_list, 10, 0);

    // Appearance: Day / Night / Auto (18:00 - 06:00)
    lv_obj_t *card = ui_solid_card_create(display_list, NULL);
    lv_label_set_text(lv_label_create(card), "Appearance");
    lv_obj_t *row = row_create(card);
    lv_obj_set_style_pad_column(row, 8, 0);
    static const char *const labels[] = { "Day", "Night", "Auto" };
    ui_look_mode_t cur = ui_look_mode_get();
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(row);
        lv_obj_set_height(btn, 40);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_radius(btn, 14, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        bool active = (int)cur == i;
        lv_obj_set_style_bg_color(btn, lv_color_hex(active ? UI_COLOR_ACCENT : UI_COLOR_TRACK), 0);
        lv_obj_set_style_text_color(btn, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_add_event_cb(btn, look_mode_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, labels[i]);
        lv_obj_set_style_text_font(lbl, &ui_font_16, 0);
        lv_obj_center(lbl);
    }
    lv_obj_t *hint = info_label_create(card);
    lv_obj_set_style_text_font(hint, &ui_font_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_label_set_text(hint, "Auto uses Night look from 18:00 to 06:00.");

    // Auto screen off timeout
    lv_obj_t *scard = ui_solid_card_create(display_list, NULL);
    lv_label_set_text(lv_label_create(scard), "Auto screen off");
    lv_obj_t *srow = row_create(scard);
    lv_obj_set_style_pad_column(srow, 8, 0);
    static const char *const slabels[] = { "Never", "1m", "5m", "15m" };
    static const uint16_t svals[] = { 0, 60, 300, 900 };
    uint16_t cur_s = ui_screen_timeout_get();
    for (int i = 0; i < 4; i++) {
        lv_obj_t *btn = lv_button_create(srow);
        lv_obj_set_height(btn, 38);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_radius(btn, 14, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        bool active = cur_s == svals[i];
        lv_obj_set_style_bg_color(btn, lv_color_hex(active ? UI_COLOR_ACCENT : UI_COLOR_TRACK), 0);
        lv_obj_set_style_text_color(btn, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_add_event_cb(btn, sleep_timeout_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)svals[i]);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, slabels[i]);
        lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
        lv_obj_center(lbl);
    }

    switch_create(display_list, "Sound", "Beeps, for example when a timer is done.", ui_sound_is_enabled(), sound_changed);
    switch_create(display_list, "Show FPS / CPU", "Bottom left: frames per second and CPU load.", ui_perf_monitor_get(), fps_changed);
}

/* ---------- update ---------- */

static void update_page(void)
{
    lbl_update = info_label_create(ui_card_create(root, NULL));
    update_ota();
}

/* ---------- storage ---------- */

static void storage_label_create(lv_obj_t *card, storage_area_t area, const char *name)
{
    size_t total, used;
    if (storage_get_usage(area, &total, &used) == ESP_OK) {
        lv_label_set_text_fmt(info_label_create(card), "%s: %u of %u KB used", name,
                              (unsigned)(used / 1024), (unsigned)(total / 1024));
    }
}

static void storage_page(void)
{
    lv_obj_t *inside = ui_card_create(root, "Inside");
    storage_label_create(inside, STORAGE_ASSETS, "Assets");
    storage_label_create(inside, STORAGE_USER, "User data");

    lv_obj_t *card = ui_card_create(root, "MicroSD");
    sd_status_t sd;
    sd_svc_get_status(&sd);
    if ((sd.state == SD_STATE_MOUNTED || sd.state == SD_STATE_BUSY) && sd.total_bytes > 0) {
        unsigned free_x10 = (unsigned)(sd.free_bytes * 10 >> 30);
        unsigned total_x10 = (unsigned)(sd.total_bytes * 10 >> 30);
        lv_label_set_text_fmt(info_label_create(card), "%u.%u GB free of %u.%u GB",
                              free_x10 / 10, free_x10 % 10, total_x10 / 10, total_x10 % 10);
    } else {
        const char *st = sd.state == SD_STATE_NO_CARD ? "No card inserted"
                       : sd.state == SD_STATE_EJECTED ? "Card can be removed"
                       : sd.state == SD_STATE_ERROR   ? "Card could not be read"
                                                      : "Card not ready";
        lv_label_set_text(info_label_create(card), st);
    }
}

/* ---------- system info ---------- */

static void update_system(void)
{
    if (page != PAGE_SYSTEM) {
        return;
    }
    uint32_t s = (uint32_t)(esp_timer_get_time() / 1000000);
    lv_label_set_text_fmt(lbl_memory, "RAM: %u KB free\nPSRAM: %u KB free",
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    lv_label_set_text_fmt(lbl_uptime, "Uptime: %02u:%02u:%02u",
                          (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
}

static void system_page(void)
{
    lv_obj_t *sys = ui_card_create(root, NULL);
    lv_label_set_text_fmt(info_label_create(sys), "Firmware %s\nESP-IDF %s",
                          esp_app_get_description()->version, esp_get_idf_version());
    lbl_memory = info_label_create(sys);
    lbl_uptime = info_label_create(sys);
    lv_label_set_text_fmt(info_label_create(sys), "Error log: %s", storage_has_coredump() ? "saved" : "none");

    // Live I2C scan: shows what answers on the bus right now
    lv_obj_t *i2c = ui_card_create(root, "I2C devices");
    uint8_t devices[I2C_MAX_DEVICES];
    size_t n = i2c_scan(bsp_i2c_get_handle(), devices, I2C_MAX_DEVICES);
    char text[I2C_TEXT_LEN];
    i2c_scan_format(devices, n > I2C_MAX_DEVICES ? I2C_MAX_DEVICES : n, text, sizeof(text));
    lv_obj_t *lbl = info_label_create(i2c);
    lv_obj_set_style_text_font(lbl, &ui_font_16, 0);
    lv_label_set_text(lbl, text);
    update_system();
}

/* ---------- Date and time ---------- */

static void update_time_page(void)
{
    if (page != PAGE_TIME) {
        return;
    }
    bool auto_tz = true;
    int tz_min = 420;
    time_svc_get_zone(&auto_tz, &tz_min);
    char off[16];
    time_svc_format_offset(tz_min, off, sizeof(off));
    if (lbl_tz_info) {
        if (auto_tz) {
            lv_label_set_text_fmt(lbl_tz_info, "From your Weather city: %s", off);
        } else {
            lv_label_set_text(lbl_tz_info, "Manual time zone (-12 to +14 hours)");
        }
    }
    if (lbl_tz_val) {
        lv_label_set_text(lbl_tz_val, off);
    }
    if (tz_manual_row) {
        if (auto_tz) {
            lv_obj_add_flag(tz_manual_row, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(tz_manual_row, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (lbl_time_preview && lbl_date_preview) {
        struct tm now;
        if (time_svc_now(&now)) {
            static const char *const days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
            char tbuf[12];
            snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d", now.tm_hour, now.tm_min, now.tm_sec);
            ui_digits_set_text(lbl_time_preview, tbuf);
            lv_label_set_text_fmt(lbl_date_preview, "%s, %02d-%02d-%04d",
                                  days[now.tm_wday % 7], now.tm_mday, now.tm_mon + 1, now.tm_year + 1900);
        } else {
            ui_digits_set_text(lbl_time_preview, "--:--:--");
            lv_label_set_text(lbl_date_preview, "Waiting for clock");
        }
    }
}

static void tz_auto_changed(lv_event_t *e)
{
    bool on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    int cur_min = 420;
    time_svc_get_zone(NULL, &cur_min);
    if (on) {
        weather_t w;
        if (weather_svc_get(&w) && w.has_utc_offset) {
            cur_min = w.utc_offset_s / 60;
        }
        time_svc_set_zone(true, cur_min);
        weather_svc_refresh();
    } else {
        int hours = (cur_min >= 0) ? ((cur_min + 30) / 60) : ((cur_min - 30) / 60);
        hours = LV_CLAMP(-12, hours, 14);
        time_svc_set_zone(false, hours * 60);
    }
    update_time_page();
}

static void tz_step_clicked(lv_event_t *e)
{
    int delta_h = (int)(intptr_t)lv_event_get_user_data(e);
    int cur_min = 420;
    time_svc_get_zone(NULL, &cur_min);
    int hours = (cur_min >= 0) ? ((cur_min + 30) / 60) : ((cur_min - 30) / 60);
    hours = LV_CLAMP(-12, hours + delta_h, 14);
    time_svc_set_zone(false, hours * 60);
    update_time_page();
}

static void time_page(void)
{
    bool auto_tz = true;
    int tz_min = 420;
    time_svc_get_zone(&auto_tz, &tz_min);

    lv_obj_t *card = ui_card_create(root, "Time zone");
    lv_obj_t *top = row_create(card);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *lbl = lv_label_create(top);
    lv_label_set_text(lbl, "Automatic");
    lv_obj_t *sw = lv_switch_create(top);
    lv_obj_set_size(sw, 60, 32);
    lv_obj_set_state(sw, LV_STATE_CHECKED, auto_tz);
    lv_obj_add_event_cb(sw, tz_auto_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lbl_tz_info = info_label_create(card);
    lv_obj_set_style_text_font(lbl_tz_info, &ui_font_16, 0);
    lv_obj_set_style_text_color(lbl_tz_info, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    tz_manual_row = row_create(card);
    lv_obj_set_flex_align(tz_manual_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *b_minus = lv_button_create(tz_manual_row);
    lv_obj_set_size(b_minus, 84, 48);
    lv_obj_add_event_cb(b_minus, tz_step_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
    lv_obj_t *lm = lv_label_create(b_minus);
    lv_label_set_text(lm, LV_SYMBOL_MINUS);
    lv_obj_center(lm);

    lbl_tz_val = lv_label_create(tz_manual_row);
    lv_obj_set_style_text_font(lbl_tz_val, &ui_font_24, 0);
    lv_obj_set_style_text_color(lbl_tz_val, lv_color_hex(UI_COLOR_TEXT), 0);

    lv_obj_t *b_plus = lv_button_create(tz_manual_row);
    lv_obj_set_size(b_plus, 84, 48);
    lv_obj_add_event_cb(b_plus, tz_step_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)1);
    lv_obj_t *lp = lv_label_create(b_plus);
    lv_label_set_text(lp, LV_SYMBOL_PLUS);
    lv_obj_center(lp);

    lv_obj_t *preview = ui_card_create(root, "Current time");
    lv_obj_set_flex_align(preview, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lbl_time_preview = ui_digits_create(preview, &ui_font_48);
    lbl_date_preview = lv_label_create(preview);
    lv_obj_set_style_text_font(lbl_date_preview, &ui_font_16, 0);
    lv_obj_set_style_text_color(lbl_date_preview, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    update_time_page();
}

/* ---------- menu ---------- */

static const struct {
    const char *icon;
    const char *name;
    uint32_t color;
    void (*build)(void);
} pages[PAGE_COUNT] = {
    [PAGE_WIFI]    = { LV_SYMBOL_WIFI, "WiFi", 0x3585AD, wifi_page },
    [PAGE_BT]      = { LV_SYMBOL_BLUETOOTH, "Bluetooth", 0x2A6F9E, bt_page },
    [PAGE_DISPLAY] = { LV_SYMBOL_EYE_OPEN, "Display and sound", 0xB8643C, display_page },
    [PAGE_TIME]    = { LV_SYMBOL_BELL, "Date and time", 0x1D6A73, time_page },
    [PAGE_UPDATE]  = { LV_SYMBOL_DOWNLOAD, "Update", 0x4F8446, update_page },
    [PAGE_STORAGE] = { LV_SYMBOL_SD_CARD, "Storage", 0xB9831F, storage_page },
    [PAGE_SYSTEM]  = { LV_SYMBOL_SETTINGS, "System", 0x68787F, system_page },
};

static void update_menu(void)
{
    if (page != PAGE_MENU) {
        return;
    }
    wifi_svc_status_t st;
    wifi_svc_get_status(&st);
    bt_svc_status_t bt;
    bt_svc_get_status(&bt);
    sd_status_t sd;
    sd_svc_get_status(&sd);
    bool auto_tz = true;
    int tz_min = 420;
    time_svc_get_zone(&auto_tz, &tz_min);
    char tz_off[16], tz_txt[32];
    time_svc_format_offset(tz_min, tz_off, sizeof(tz_off));
    snprintf(tz_txt, sizeof(tz_txt), auto_tz ? "%s, auto" : "%s", tz_off);

    ui_look_mode_t lm = ui_look_mode_get();
    const char *disp_text = lm == UI_LOOK_NIGHT ? (ui_sound_is_enabled() ? "Night, sound" : "Night, muted")
                          : lm == UI_LOOK_AUTO  ? (ui_sound_is_enabled() ? "Auto, sound" : "Auto, muted")
                                                : (ui_sound_is_enabled() ? "Sound on" : "Muted");
    const char *text[PAGE_COUNT] = {
        [PAGE_WIFI] = st.state == WIFI_SVC_CONNECTED ? st.ssid
                      : st.state == WIFI_SVC_OFF     ? "Off"
                      : st.state == WIFI_SVC_NOT_SET ? "Not connected"
                      : st.state == WIFI_SVC_FAILED  ? "Failed"
                                                     : "Connecting...",
        [PAGE_BT]   = bt.connected ? "Connected" : bt.pairing ? "Pairing..." : bt.enabled ? "On" : "Off",
        [PAGE_DISPLAY] = disp_text,
        [PAGE_TIME] = tz_txt,
        [PAGE_UPDATE] = esp_app_get_description()->version,
        [PAGE_STORAGE] = sd.state == SD_STATE_MOUNTED ? "MicroSD ready" : "No MicroSD",
        [PAGE_SYSTEM] = "Device info",
    };
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (menu_state[i] && lv_strcmp(lv_label_get_text(menu_state[i]), text[i]) != 0) {
            lv_label_set_text(menu_state[i], text[i]);
        }
    }
}

static void show_page(void *arg)
{
    page = (page_t)(uintptr_t)arg;
    display_list = NULL;
    motion_reveal_begin();
    lv_obj_clean(root);
    lv_obj_set_style_pad_all(root, 12, 0);
    ui_app_title_set(root, pages[page].name);
    pages[page].build();
    motion_reveal_side(true);
}

static void item_clicked(lv_event_t *e)
{
    lv_async_call(show_page, lv_event_get_user_data(e));    // not inside its own event: the menu gets deleted
}

static void show_menu(void)
{
    page = PAGE_MENU;
    display_list = NULL;
    lv_obj_clean(root);
    lv_obj_set_style_pad_all(root, 0, 0);
    ui_app_title_set(root, "Settings");
    lv_obj_t *list = motion_scroller_create(root);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(list, 12, 0);
    lv_obj_set_style_pad_top(list, 10, 0);
    lv_obj_set_style_pad_bottom(list, 24, 0);
    lv_obj_set_style_pad_row(list, 8, 0);
    for (int i = 0; i < PAGE_COUNT; i++) {
        lv_obj_t *item = lv_obj_create(list);
        ui_solid_card_style(item);
        lv_obj_set_size(item, lv_pct(100), 64);
        lv_obj_set_style_pad_all(item, 0, 0);
        lv_obj_set_style_bg_color(item, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
        lv_obj_remove_flag(item, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(item, item_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *chip = lv_obj_create(item);
        lv_obj_remove_style_all(chip);
        lv_obj_set_size(chip, 42, 42);
        lv_obj_align(chip, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_set_style_radius(chip, 14, 0);
        lv_obj_set_style_bg_color(chip, lv_color_hex(pages[i].color), 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(chip, lv_color_white(), 0);
        lv_obj_remove_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *icon = lv_label_create(chip);
        lv_label_set_text(icon, pages[i].icon);
        lv_obj_center(icon);

        lv_obj_t *name = lv_label_create(item);
        lv_label_set_text(name, pages[i].name);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 66, 0);

        lv_obj_t *arrow = lv_label_create(item);
        lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(arrow, &ui_font_16, 0);
        lv_obj_set_style_text_color(arrow, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -14, 0);

        menu_state[i] = lv_label_create(item);
        lv_label_set_text(menu_state[i], "");
        lv_obj_set_style_text_font(menu_state[i], &ui_font_16, 0);
        lv_obj_set_style_text_color(menu_state[i], lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_align(menu_state[i], LV_ALIGN_RIGHT_MID, -36, 0);
    }
    update_menu();
}

static void rebuild_display_async(void *unused)
{
    (void)unused;
    if (!root || dialog) {
        return;
    }
    if (page == PAGE_DISPLAY) {
        int32_t sy = display_list ? lv_obj_get_scroll_y(display_list) : 0;
        display_list = NULL;
        lv_obj_clean(root);
        display_page();
        if (sy > 0 && display_list) {
            lv_obj_scroll_to_y(display_list, sy, LV_ANIM_OFF);
        }
    } else if (page == PAGE_MENU) {
        show_menu();
    } else if (page == PAGE_WIFI || page == PAGE_BT || page == PAGE_TIME
               || page == PAGE_UPDATE || page == PAGE_STORAGE || page == PAGE_SYSTEM) {
        lv_obj_clean(root);
        pages[page].build();
    }
}

/* ---------- app callbacks ---------- */

static void settings_create(lv_obj_t *parent)
{
    root = parent;
    display_list = NULL;
    dialog = NULL;
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(parent, 8, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    const char *topic = ui_settings_take_page();
    if (topic) {
        page_t target = PAGE_MENU;
        if (strncmp(topic, "wifi", 4) == 0) {
            target = PAGE_WIFI;
        } else if (lv_strcmp(topic, "bt") == 0) {
            target = PAGE_BT;
        } else if (lv_strcmp(topic, "display") == 0) {
            target = PAGE_DISPLAY;
        } else if (lv_strcmp(topic, "time") == 0) {
            target = PAGE_TIME;
        } else if (lv_strcmp(topic, "storage") == 0) {
            target = PAGE_STORAGE;
        } else if (lv_strcmp(topic, "update") == 0) {
            target = PAGE_UPDATE;
        } else if (lv_strcmp(topic, "system") == 0) {
            target = PAGE_SYSTEM;
        }
        if (target != PAGE_MENU) {
            page = target;
            ui_app_title_set(root, pages[page].name);
            pages[page].build();
            if (strncmp(topic, "wifi:", 5) == 0) {      // chosen in the Control Center
                strlcpy(join_ssid, topic + 5, sizeof(join_ssid));
                password_dialog_open();
            }
            return;
        }
    }
    show_menu();
}

static void settings_destroy(void)
{
    recents_set_private(false);
    lv_async_call_cancel(dialog_close_async, NULL);
    lv_async_call_cancel(rebuild_display_async, NULL);
    for (int i = 0; i < PAGE_COUNT; i++) {
        lv_async_call_cancel(show_page, (void *)(uintptr_t)i);
    }
    display_list = NULL;
    dialog = NULL;      // deleted together with the screen
    root = NULL;
}

static void settings_tick(void)
{
    if (page == PAGE_DISPLAY && root
            && (built_night != ui_night_is_enabled() || built_look != ui_look_mode_get())) {
        lv_async_call(rebuild_display_async, NULL);
    }
    update_menu();
    update_wifi();
    update_bt();
    update_time_page();
    update_ota();
    update_system();
}

static void settings_event(hub_event_id_t event, int arg)
{
    (void)arg;
    switch (event) {
    case HUB_EVT_WIFI_SCAN_DONE:
        show_scan_results();
        break;
    case HUB_EVT_WIFI_UP:
    case HUB_EVT_WIFI_DOWN:
        settings_tick();
        if (page == PAGE_WIFI && sw_wifi) {
            lv_obj_set_state(sw_wifi, LV_STATE_CHECKED, wifi_svc_is_enabled());
        }
        break;
    case HUB_EVT_TIME_SYNCED:
        update_menu();
        update_time_page();
        break;
    case HUB_EVT_BT_CHANGED:
        update_menu();
        if (page == PAGE_BT) {
            update_bt();
            rebuild_bonds_list();
        }
        break;
    case HUB_EVT_SD_CHANGED:
        if (root && !dialog && (page == PAGE_STORAGE || page == PAGE_MENU)) {
            lv_async_call(rebuild_display_async, NULL);
        }
        break;
    case HUB_EVT_THEME_CHANGED:
        if (root && !dialog) {
            lv_async_call(rebuild_display_async, NULL);
        }
        break;
    default:
        break;
    }
}

static bool settings_back(void)
{
    if (dialog) {
        dialog_close();
    } else if (page != PAGE_MENU) {
        motion_reveal_begin();
        show_menu();
        motion_reveal_side(false);
    } else {
        return false;
    }
    return true;
}

HUB_APP_ICON(app_icon, settings);

static const app_desc_t settings_app = {
    .name = "Settings",
    .icon = LV_SYMBOL_SETTINGS,
    .icon_img = &app_icon,
    .color = 0x68787F,
    .order = 90,
    .dock = 4,
    .dock_only = true,
    .handles_theme = true,
    .create = settings_create,
    .destroy = settings_destroy,
    .on_back = settings_back,
    .on_tick = settings_tick,
    .on_event = settings_event,
};
HUB_REGISTER_APP(settings_app);
