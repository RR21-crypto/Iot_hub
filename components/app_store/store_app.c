/*
 * 2-Tier Store app:
 *   - Packs:    Tier 1 Stream Deck Content Packs (SHA-256 verified, atomic install/delete)
 *   - Apps:     Android-style Home app manager (remove / restore hidden apps)
 *   - Editions: Tier 2 signed .aota Firmware Editions on MicroSD + WiFi browser OTA info
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "app_registry.h"
#include "services/ota_svc.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "services/store_svc.h"
#include "services/wifi_svc.h"
#include "ui/motion.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"

static const char *TAG = "store_app";

typedef enum {
    TAB_PACKS = 0,
    TAB_APPS = 1,
    TAB_EDITIONS = 2,
} store_tab_t;

static struct {
    lv_obj_t *root;
    lv_obj_t *tab_btns[3];
    lv_obj_t *list;
    lv_obj_t *strip;
    lv_obj_t *lbl_sd;
    lv_obj_t *lbl_flash;
    store_tab_t tab;

    store_pack_t *packs;                // PSRAM-allocated while app is open
    int pack_count;
    store_edition_t *editions;          // PSRAM-allocated while app is open
    int edition_count;
} s;

static bool edition_busy;
static char edition_path[STORE_PATH_LEN];

static void render_content(void);

static void rebuild_async(void *unused)
{
    (void)unused;
    if (s.root) {
        render_content();
    }
}

static void schedule_rebuild(void)
{
    lv_async_call_cancel(rebuild_async, NULL);
    lv_async_call(rebuild_async, NULL);
}

/* ---------- formatting helpers ---------- */

static void fmt_bytes(char *buf, size_t n, uint64_t bytes)
{
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, n, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        snprintf(buf, n, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        snprintf(buf, n, "%.1f KB", (double)bytes / 1024.0);
    } else {
        snprintf(buf, n, "%u B", (unsigned)bytes);
    }
}

static void refresh_storage_strip(void)
{
    if (!s.lbl_sd || !s.lbl_flash) {
        return;
    }
    if (s.strip) {
        ui_glass_style(s.strip);
    }
    lv_obj_set_style_text_color(s.lbl_sd, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_obj_set_style_text_color(s.lbl_flash, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    sd_status_t sd;
    sd_svc_get_status(&sd);
    if (sd.state == SD_STATE_MOUNTED) {
        char sz[24];
        fmt_bytes(sz, sizeof(sz), sd.free_bytes);
        lv_label_set_text_fmt(s.lbl_sd, LV_SYMBOL_SD_CARD " %s free on SD", sz);
    } else {
        lv_label_set_text(s.lbl_sd, LV_SYMBOL_SD_CARD " No MicroSD");
    }

    size_t total = 0, used = 0;
    if (storage_get_usage(STORAGE_USER, &total, &used) == ESP_OK && total >= used) {
        char sz[24];
        fmt_bytes(sz, sizeof(sz), total - used);
        lv_label_set_text_fmt(s.lbl_flash, "%s free inside", sz);
    } else {
        lv_label_set_text(s.lbl_flash, "Flash --");
    }
}

/* ---------- UI item builders ---------- */

static lv_obj_t *item_card_create(lv_obj_t *parent, uint32_t badge_color, const char *symbol,
                                  const char *title, const char *subtitle,
                                  const char *btn_text, bool primary_btn, bool danger_btn,
                                  lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_size(card, lv_pct(100), LV_SIZE_CONTENT);
    ui_solid_card_style(card);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_pad_hor(card, 12, 0);
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_style_pad_column(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *badge = lv_obj_create(card);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, 44, 44);
    lv_obj_set_style_radius(badge, 14, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(badge_color), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *sym = lv_label_create(badge);
    lv_label_set_text(sym, symbol);
    lv_obj_set_style_text_font(sym, &ui_font_20, 0);
    lv_obj_set_style_text_color(sym, lv_color_white(), 0);
    lv_obj_center(sym);

    lv_obj_t *col = lv_obj_create(card);
    lv_obj_remove_style_all(col);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *l_title = lv_label_create(col);
    lv_label_set_text(l_title, title);
    lv_label_set_long_mode(l_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(l_title, lv_pct(100));
    lv_obj_set_style_text_font(l_title, &ui_font_20, 0);
    lv_obj_set_style_text_color(l_title, lv_color_hex(UI_COLOR_TEXT), 0);

    lv_obj_t *l_sub = lv_label_create(col);
    lv_label_set_text(l_sub, subtitle);
    lv_label_set_long_mode(l_sub, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(l_sub, lv_pct(100));
    lv_obj_set_style_text_font(l_sub, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_sub, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    if (btn_text) {
        lv_obj_t *btn = lv_button_create(card);
        lv_obj_set_size(btn, 92, 38);
        lv_obj_set_style_radius(btn, 14, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        uint32_t bg = primary_btn ? UI_COLOR_ACCENT : (danger_btn ? 0xB8463C : UI_COLOR_TRACK);
        lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
        if (cb) {
            lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
        } else {
            lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, btn_text);
        lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
        lv_obj_set_style_text_color(lbl, (primary_btn || danger_btn) ? lv_color_white()
                                                                     : lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_center(lbl);
    }
    return card;
}

/* ---------- Tab 1: Content Packs ---------- */

static char pending_pack_id[STORE_ID_LEN];

static void confirm_pack_delete(void *unused)
{
    (void)unused;
    if (!pending_pack_id[0]) {
        return;
    }
    ui_sound_beep(1);
    if (store_svc_delete_pack(pending_pack_id) == ESP_OK) {
        ui_toast_show("Pack removed from Stream Deck");
    } else {
        ui_toast_show("Could not delete pack");
    }
    schedule_rebuild();
}

static void pack_btn_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!s.packs || idx < 0 || idx >= s.pack_count) {
        return;
    }
    const store_pack_t *p = &s.packs[idx];
    if (p->installed) {
        strlcpy(pending_pack_id, p->id, sizeof(pending_pack_id));
        char msg[96];
        snprintf(msg, sizeof(msg), "Remove \"%s\" from Stream Deck?", p->name);
        ui_confirm("Delete pack?", msg, LV_SYMBOL_TRASH " Delete", true, confirm_pack_delete, NULL);
        return;
    }
    ui_sound_beep(1);
    esp_err_t err = store_svc_install_pack(p->id);
    if (err == ESP_OK) {
        int added = store_svc_last_added();
        char msg[64];
        snprintf(msg, sizeof(msg), "Added %d profile%s to Stream Deck", added, added == 1 ? "" : "s");
        ui_toast_show(msg);
    } else if (err == ESP_ERR_NO_MEM) {
        ui_toast_show("Stream Deck is full (max 6 profiles)");
    } else {
        ui_toast_show("Install failed (SHA-256 check)");
    }
    schedule_rebuild();
}

static void render_packs(void)
{
    s.pack_count = s.packs ? store_svc_list_packs(s.packs, STORE_MAX_PACKS) : 0;
    if (s.pack_count == 0) {
        lv_obj_t *lbl = lv_label_create(s.list);
        lv_label_set_text(lbl, "No content packs available.");
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        return;
    }
    for (int i = 0; i < s.pack_count; i++) {
        const store_pack_t *p = &s.packs[i];
        char sz[24], sub[96];
        fmt_bytes(sz, sizeof(sz), p->size_bytes);
        if (p->installed) {
            snprintf(sub, sizeof(sub), "%s  ·  inside  ·  %s",
                     sz, p->hash_ok ? "SHA-256 ok" : "SHA-256 mismatch");
        } else {
            snprintf(sub, sizeof(sub), "%s  ·  %s  ·  Stream Deck",
                     sz, p->on_sd ? "on SD" : "ready");
        }
        item_card_create(s.list, p->color, LV_SYMBOL_KEYBOARD, p->name, sub,
                         p->installed ? "Delete" : "Install",
                         !p->installed, p->installed,
                         pack_btn_clicked, (void *)(intptr_t)i);
    }
}

/* ---------- Tab 2: Home Apps (Remove / Restore) ---------- */

static void app_toggle_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    const app_desc_t *app = app_registry_get((size_t)idx);
    if (!app || !store_svc_app_can_hide(app->name)) {
        return;
    }
    bool hidden = store_svc_app_hidden(app->name);
    ui_sound_beep(1);
    if (store_svc_set_app_hidden(app->name, !hidden) == ESP_OK) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s %s Home",
                 app->name, hidden ? "restored to" : "hidden from");
        ui_toast_show(msg);
    }
    schedule_rebuild();
}

static void render_apps(void)
{
    lv_obj_t *hint = lv_label_create(s.list);
    lv_obj_set_width(hint, lv_pct(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(hint, "Tip: long-press any icon on Home to hide it, or toggle apps here.");
    lv_obj_set_style_text_font(hint, &ui_font_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    size_t count = app_registry_count();
    for (size_t i = 0; i < count; i++) {
        const app_desc_t *app = app_registry_get(i);
        if (!store_svc_app_can_hide(app->name)) {
            continue;
        }
        bool hidden = store_svc_app_hidden(app->name);
        item_card_create(s.list, app->color, app->icon ? app->icon : LV_SYMBOL_FILE,
                         app->name, hidden ? "Hidden from Home" : "Shown on Home",
                         hidden ? "Restore" : "Hide",
                         hidden, false,
                         app_toggle_clicked, (void *)(intptr_t)i);
    }
}

/* ---------- Tab 3: Signed Firmware Editions ---------- */

static void edition_worker(void *arg)
{
    (void)arg;
    esp_err_t err = store_svc_install_edition(edition_path);
    edition_busy = false;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "edition installed, restarting");
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    } else {
        ESP_LOGW(TAG, "edition install failed: %s", esp_err_to_name(err));
        hub_events_post(HUB_EVT_OTA_PROGRESS, -1);
    }
    vTaskDelete(NULL);
}

static void confirm_edition_install(void *unused)
{
    (void)unused;
    if (edition_busy || ota_svc_is_updating() || !edition_path[0]) {
        ui_toast_show("An update is already running");
        return;
    }
    edition_busy = true;
    ui_sound_beep(1);
    ui_toast_show("Verifying update...");
    if (xTaskCreate(edition_worker, "edition_ota", 8192, NULL, 5, NULL) != pdPASS) {
        edition_busy = false;
        ui_toast_show("Not enough RAM for installer");
    }
}

static void edition_install_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (edition_busy || ota_svc_is_updating() || !s.editions || idx < 0 || idx >= s.edition_count) {
        if (edition_busy || ota_svc_is_updating()) {
            ui_toast_show("An update is already running");
        }
        return;
    }
    strlcpy(edition_path, s.editions[idx].path, sizeof(edition_path));
    char msg[112];
    snprintf(msg, sizeof(msg), "Install \"%s\"? The hub will restart after verification.", s.editions[idx].name);
    ui_confirm("Install firmware?", msg, "Install", false, confirm_edition_install, NULL);
}

static void render_editions(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    char cur_sub[80];
    snprintf(cur_sub, sizeof(cur_sub), "v%s  ·  Verified", desc->version);
    item_card_create(s.list, 0x4F8446, LV_SYMBOL_OK, "Anna Hub OS", cur_sub,
                     "Running", false, false, NULL, NULL);

    s.edition_count = s.editions ? store_svc_list_editions(s.editions, STORE_MAX_EDITIONS) : 0;
    for (int i = 0; i < s.edition_count; i++) {
        char sz[24], sub[64];
        fmt_bytes(sz, sizeof(sz), s.editions[i].size_bytes);
        snprintf(sub, sizeof(sub), "%s  ·  on MicroSD", sz);
        item_card_create(s.list, 0x3585AD, LV_SYMBOL_DOWNLOAD, s.editions[i].name, sub,
                         edition_busy ? "Busy" : "Install", true, false,
                         edition_install_clicked, (void *)(intptr_t)i);
    }

    if (s.edition_count == 0) {
        lv_obj_t *hint = ui_solid_card_create(s.list, NULL);
        lv_obj_t *lbl = lv_label_create(hint);
        lv_obj_set_width(lbl, lv_pct(100));
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_label_set_text(lbl, "Put signed updates in anna/firmware on MicroSD to install offline.");
    }

    // Browser WiFi OTA info card
    wifi_svc_status_t ws;
    wifi_svc_get_status(&ws);
    lv_obj_t *ota_card = ui_solid_card_create(s.list, "WiFi Browser Update");
    lv_obj_t *lbl_ota = lv_label_create(ota_card);
    lv_obj_set_width(lbl_ota, lv_pct(100));
    lv_label_set_long_mode(lbl_ota, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(lbl_ota, &ui_font_14, 0);
    lv_obj_set_style_text_color(lbl_ota, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    if (ws.state == WIFI_SVC_CONNECTED && ota_svc_is_running()) {
        lv_label_set_text_fmt(lbl_ota, "Open http://%s/ in a browser\nPIN: %s  ·  .aota signature verified",
                              ws.ip, ota_svc_code());
    } else {
        lv_label_set_text(lbl_ota, "Connect to WiFi in Settings to upload signed .aota updates.");
    }
}

/* ---------- Tab switching & main layout ---------- */

static void update_tab_styles(void)
{
    for (int i = 0; i < 3; i++) {
        if (!s.tab_btns[i]) {
            continue;
        }
        bool active = (int)s.tab == i;
        lv_obj_set_style_bg_color(s.tab_btns[i], lv_color_hex(active ? UI_COLOR_ACCENT : UI_COLOR_TRACK), 0);
        lv_obj_t *lbl = lv_obj_get_child(s.tab_btns[i], 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);
        }
    }
}

static void render_content(void)
{
    if (!s.list) {
        return;
    }
    int32_t saved_y = lv_obj_get_scroll_y(s.list);
    uint32_t sheet_col = motion_scroller_bg_color();
    lv_obj_t *sheet = lv_obj_get_parent(s.list);
    if (sheet) {
        lv_obj_set_style_bg_color(sheet, lv_color_hex(sheet_col), 0);
    }
    lv_obj_set_style_bg_color(s.list, lv_color_hex(sheet_col), 0);
    update_tab_styles();
    lv_obj_clean(s.list);
    if (s.tab == TAB_PACKS) {
        render_packs();
    } else if (s.tab == TAB_APPS) {
        render_apps();
    } else {
        render_editions();
    }
    if (saved_y > 0) {
        lv_obj_update_layout(s.list);
        lv_obj_scroll_to_y(s.list, saved_y, LV_ANIM_OFF);
    }
    refresh_storage_strip();
}

static void tab_clicked(lv_event_t *e)
{
    store_tab_t next = (store_tab_t)(uintptr_t)lv_event_get_user_data(e);
    if (next == s.tab) {
        return;
    }
    s.tab = next;
    lv_obj_scroll_to_y(s.list, 0, LV_ANIM_OFF);
    ui_sound_beep(1);
    render_content();
}

static void store_create(lv_obj_t *parent)
{
    store_tab_t saved_tab = s.tab;
    memset(&s, 0, sizeof(s));
    s.root = parent;
    s.tab = saved_tab;
    s.packs = heap_caps_calloc(STORE_MAX_PACKS, sizeof(store_pack_t), MALLOC_CAP_SPIRAM);
    s.editions = heap_caps_calloc(STORE_MAX_EDITIONS, sizeof(store_edition_t), MALLOC_CAP_SPIRAM);

    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(parent, 10, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    // Segmented pill tabs
    lv_obj_t *tabs = lv_obj_create(parent);
    lv_obj_remove_style_all(tabs);
    lv_obj_set_size(tabs, lv_pct(100), 40);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tabs, 8, 0);

    static const char *const names[] = { "Packs", "Apps", "Editions" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(tabs);
        lv_obj_set_height(btn, 38);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_radius(btn, 14, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_add_event_cb(btn, tab_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, names[i]);
        lv_obj_set_style_text_font(lbl, &ui_font_16, 0);
        lv_obj_center(lbl);
        s.tab_btns[i] = btn;
    }

    // Scrollable main content
    s.list = motion_scroller_create(parent);
    lv_obj_set_flex_flow(s.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s.list, 10, 0);
    lv_obj_set_style_pad_hor(s.list, 10, 0);
    lv_obj_set_style_pad_bottom(s.list, 24, 0);

    // Bottom storage strip
    s.strip = lv_obj_create(parent);
    lv_obj_t *strip = s.strip;
    lv_obj_set_size(strip, lv_pct(100), 34);
    ui_glass_style(strip);
    lv_obj_set_style_radius(strip, 12, 0);
    lv_obj_set_style_pad_hor(strip, 12, 0);
    lv_obj_set_style_pad_ver(strip, 6, 0);
    lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(strip, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_SCROLLABLE);

    s.lbl_sd = lv_label_create(strip);
    lv_obj_set_style_text_font(s.lbl_sd, &ui_font_14, 0);
    lv_obj_set_style_text_color(s.lbl_sd, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    s.lbl_flash = lv_label_create(strip);
    lv_obj_set_style_text_font(s.lbl_flash, &ui_font_14, 0);
    lv_obj_set_style_text_color(s.lbl_flash, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    render_content();
}

static void store_destroy(void)
{
    lv_async_call_cancel(rebuild_async, NULL);
    free(s.packs);
    free(s.editions);
    s.packs = NULL;
    s.editions = NULL;
    s.root = NULL;
    s.list = NULL;
}

static void store_event(hub_event_id_t event, int arg)
{
    (void)arg;
    switch (event) {
    case HUB_EVT_STORE_CHANGED:
    case HUB_EVT_SD_CHANGED:
    case HUB_EVT_WIFI_UP:
    case HUB_EVT_WIFI_DOWN:
    case HUB_EVT_THEME_CHANGED:
        schedule_rebuild();
        break;
    default:
        break;
    }
}

HUB_APP_ICON(app_icon, store);

static const app_desc_t store_app = {
    .name = "Store",
    .icon = LV_SYMBOL_DOWNLOAD,
    .icon_img = &app_icon,
    .color = 0x3585AD,
    .order = 60,
    .handles_theme = true,
    .create = store_create,
    .destroy = store_destroy,
    .on_event = store_event,
};
HUB_REGISTER_APP(store_app);
