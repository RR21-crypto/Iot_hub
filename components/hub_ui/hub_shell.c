/*
 * Shell: hooks between the navigation state machine, the UI and the services.
 */
#include <stdio.h>
#include <time.h>
#include "esp_check.h"
#include "esp_timer.h"
#include "bsp/esp-bsp.h"
#include "app_sm.h"
#include "services/bt_svc.h"
#include "services/ota_health.h"
#include "services/ota_svc.h"
#include "services/sd_svc.h"
#include "services/time_svc.h"
#include "services/weather_svc.h"
#include "services/wifi_svc.h"
#include "ui/gestures.h"
#include "ui/island.h"
#include "ui/launcher.h"
#include "ui/motion.h"
#include "ui/notif_shade.h"
#include "ui/quick_panel.h"
#include "ui/recents.h"
#include "ui/statusbar.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "ui/hub_shell.h"

static const char *TAG = "hub_shell";

#define SD_BOOT_US  (15 * 1000 * 1000)      // the card is found within this time after power-on

static void lock_display(void)
{
    bsp_display_lock(0);
}

static void unlock_display(void)
{
    bsp_display_unlock();
}

/* ---------- hooks: run in the state machine task with the display lock held ---------- */

static lv_obj_t *create_app_screen(const char *title, bool fullscreen, lv_obj_t **content)
{
    if (!fullscreen) {
        return ui_app_screen_create(title, content);
    }
    lv_obj_t *scr = ui_screen_create();
    lv_obj_t *area = lv_obj_create(scr);
    lv_obj_remove_style_all(area);
    lv_obj_set_size(area, UI_SCREEN_W, UI_SCREEN_H - UI_STATUSBAR_H);
    lv_obj_set_pos(area, 0, UI_STATUSBAR_H);
    lv_obj_remove_flag(area, LV_OBJ_FLAG_SCROLLABLE);
    *content = area;
    return scr;
}

void hub_shell_close_overlays(void)
{
    recents_close();
    quick_panel_close();
    notif_shade_close();
}

static void switch_begin(bool opening)
{
    if (opening) {
        if (recents_is_open() || quick_panel_is_open() || notif_shade_is_open()) {
            hub_shell_close_overlays();
        }
    } else {
        gestures_set_game_mode(false);
        recents_capture();
    }
    motion_reveal_begin();
}

static void switch_end(bool opened)
{
    lv_area_t icon;
    launcher_last_icon(&icon);
    if (opened) {
        motion_reveal_grow(&icon);
    } else {
        motion_reveal_shrink(&icon);
    }
}

// MicroSD changes go to the notification history
static void watch_sd(void)
{
    static sd_state_t last = SD_STATE_NO_CARD;
    sd_status_t st;
    sd_svc_get_status(&st);
    sd_state_t now = st.state == SD_STATE_BUSY ? SD_STATE_MOUNTED : st.state;
    if (now == last) {
        return;
    }
    sd_state_t before = last;
    last = now;
    const char *text = NULL;
    switch (now) {
    case SD_STATE_MOUNTED:
        // The card that was there at power-on is no news
        text = esp_timer_get_time() < SD_BOOT_US ? NULL : "MicroSD card is ready";
        break;
    case SD_STATE_EJECTED:
        text = "MicroSD card can be removed";
        break;
    case SD_STATE_NO_CARD:
        text = before == SD_STATE_MOUNTED ? "MicroSD card was removed without eject" : NULL;
        break;
    case SD_STATE_NEEDS_FAT32:
        text = "MicroSD card needs the FAT32 format";
        break;
    default:
        text = "MicroSD card cannot be read";
        break;
    }
    if (text) {
        notif_shade_push(LV_SYMBOL_SD_CARD, "Storage", text, true);
    }
}

static void on_tick(void)
{
    static bool rb_checked;
    if (!rb_checked) {
        rb_checked = true;
        if (ota_health_take_rollback_notice()) {
            notif_shade_push(LV_SYMBOL_WARNING, "Update",
                             "The update did not work. The old version is back.", true);
        }
    }
    struct tm now;
    bool has_time = time_svc_now(&now);
    statusbar_set_time(has_time ? &now : NULL);
    if (has_time) {
        ui_look_auto_tick(now.tm_hour);
        time_svc_remember(&now);
    }
    ui_screen_timeout_tick();
    watch_sd();
    ota_health_tick(unlock_display, lock_display);

    // Refresh weather forecast every 3 hours while WiFi is up (also follows DST for auto time zone)
    static int weather_ticks;
    if (++weather_ticks >= 3 * 3600) {
        weather_ticks = 0;
        wifi_svc_status_t ws;
        wifi_svc_get_status(&ws);
        if (ws.state == WIFI_SVC_CONNECTED) {
            weather_svc_refresh();
        }
    }
}

static void show_ota_progress(int percent)
{
    char text[96];
    if (percent < 0) {
        const char *reason = ota_svc_last_error();
        if (reason) {
            snprintf(text, sizeof(text), "Update failed: %s", reason);
        } else {
            snprintf(text, sizeof(text), "Update failed");
        }
    } else if (percent >= 100) {
        snprintf(text, sizeof(text), "Update done, restarting...");
    } else {
        snprintf(text, sizeof(text), "Update %d%%", percent);
    }
    if (percent < 0) {
        island_hold(NULL, NULL);
        notif_shade_push(LV_SYMBOL_WARNING, "Update", text, true);
    } else {
        island_hold(LV_SYMBOL_DOWNLOAD, text);
    }
}

static void on_hub_event(hub_event_id_t event, int arg)
{
    switch (event) {
    case HUB_EVT_WIFI_UP: {
        statusbar_set_wifi(true);
        quick_panel_refresh();
        weather_t w;
        if (!weather_svc_get(&w)) {
            weather_svc_refresh();
        }
        break;
    }
    case HUB_EVT_WIFI_DOWN: {
        statusbar_set_wifi(false);
        quick_panel_refresh();
        char alert[128];
        if (wifi_svc_take_alert(alert, sizeof(alert))) {
            notif_shade_push(LV_SYMBOL_WIFI, "WiFi", alert, true);
        }
        break;
    }
    case HUB_EVT_WIFI_SCAN_DONE:
        quick_panel_wifi_scanned();
        break;
    case HUB_EVT_OTA_PROGRESS:
        show_ota_progress(arg);
        break;
    case HUB_EVT_BT_CHANGED: {
        bt_svc_status_t st;
        bt_svc_get_status(&st);
        statusbar_set_bt(st.enabled, st.connected);
        quick_panel_refresh();
        char alert[128];
        if (bt_svc_take_alert(alert, sizeof(alert))) {
            notif_shade_push(LV_SYMBOL_BLUETOOTH, "Bluetooth", alert, true);
            ui_sound_beep(1);
        }
        break;
    }
    case HUB_EVT_BT_MESSAGE: {
        char text[BT_SVC_MESSAGE_LEN + 1];
        if (bt_svc_get_message(text, sizeof(text))) {
            notif_shade_push(LV_SYMBOL_BLUETOOTH, "Bluetooth", text, true);
            ui_sound_beep(1);
        }
        break;
    }
    case HUB_EVT_NOTIFY: {
        char title[28], text[200];
        bool any = false;
        while (ota_svc_take_notify(title, sizeof(title), text, sizeof(text))) {
            notif_shade_push(LV_SYMBOL_BELL, title, text, true);
            any = true;
        }
        if (any) {
            ui_sound_beep(1);
        }
        break;
    }
    case HUB_EVT_SD_CHANGED:
        quick_panel_sd_changed();
        break;
    case HUB_EVT_WEATHER_UPDATED:
        if (arg == 0) {
            weather_t w;
            if (weather_svc_get(&w) && w.has_utc_offset) {
                time_svc_apply_auto_zone(w.utc_offset_s / 60);
            }
        }
        break;
    case HUB_EVT_TIME_SYNCED: {
        struct tm now;
        bool has_time = time_svc_now(&now);
        statusbar_set_time(has_time ? &now : NULL);
        if (has_time) {
            ui_look_auto_tick(now.tm_hour);
        }
        break;
    }
    case HUB_EVT_STORE_CHANGED:
        launcher_reload();
        break;
    default:
        break;
    }
}

static const app_sm_hooks_t hooks = {
    .lock_display = lock_display,
    .unlock_display = unlock_display,
    .get_home_screen = launcher_screen,
    .create_app_screen = create_app_screen,
    .create_error_screen = ui_error_screen_create,
    .switch_begin = switch_begin,
    .switch_end = switch_end,
    .on_tick = on_tick,
    .on_hub_event = on_hub_event,
};

esp_err_t hub_shell_start(void)
{
    app_sm_set_hooks(&hooks);
    ESP_RETURN_ON_ERROR(app_sm_start(), TAG, "state machine failed");

    lock_display();
    ui_common_init();
    ui_sound_init();
    statusbar_create();
    quick_panel_create();
    notif_shade_create();
    bool ok = launcher_create(app_sm_request_open) != NULL;
    gestures_create();
    unlock_display();

    app_sm_post_init(ok);
    return ok ? ESP_OK : ESP_FAIL;
}
