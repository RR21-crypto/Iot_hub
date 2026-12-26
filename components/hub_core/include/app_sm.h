/*
 * Navigation state machine (BOOT -> HOME <-> APP, ERROR).
 *
 * Decoupled from hub_ui and hub_services via app_sm_hooks_t and esp_event (HUB_EVENTS):
 *   - Navigation events (INIT_DONE/FAILED, APP_OPEN, APP_CLOSE, TICK) drive the state table.
 *   - Service events arrive via HUB_EVENTS, update UI hooks, and forward to the open app.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"
#include "app_registry.h"
#include "hub_events.h"

typedef enum {
    APP_STATE_BOOT,
    APP_STATE_HOME,
    APP_STATE_APP,
    APP_STATE_ERROR,
    APP_STATE_COUNT,
    APP_STATE_ANY = APP_STATE_COUNT,
} app_state_t;

typedef enum {
    APP_NAV_INIT_DONE,
    APP_NAV_INIT_FAILED,
    APP_NAV_OPEN,           // arg = index in app_registry
    APP_NAV_CLOSE,          // arg = 1: one step back, 0: straight home
    APP_NAV_TICK,           // once per second
    APP_NAV_HUB_EVENT,      // hub_event + arg forwarded from HUB_EVENTS
    APP_NAV_COUNT,
} app_nav_event_t;

typedef struct {
    void (*lock_display)(void);
    void (*unlock_display)(void);
    lv_obj_t *(*get_home_screen)(void);
    lv_obj_t *(*create_app_screen)(const char *title, bool fullscreen, lv_obj_t **content);
    lv_obj_t *(*create_error_screen)(const char *msg);
    void (*switch_begin)(bool opening);                     // optional: pause drawing before a screen change
    void (*switch_end)(bool opened);                        // optional: animate to the new screen
    void (*on_tick)(void);                                  // optional: status bar clock + health tick
    void (*on_hub_event)(hub_event_id_t event, int arg);    // optional: UI reactions to HUB_EVENTS
} app_sm_hooks_t;

/**
 * @brief Register UI/platform hooks before calling app_sm_start().
 */
void app_sm_set_hooks(const app_sm_hooks_t *hooks);

/**
 * @brief Create the event queue, subscribe to HUB_EVENTS, start the 1 s tick timer and SM task.
 */
esp_err_t app_sm_start(void);

bool app_sm_post_init(bool ok);
void app_sm_request_open(int app_index);

/**
 * @brief Close the open app and go home
 */
void app_sm_request_close(void);

/**
 * @brief One step back: the app may close a sub-page (app_desc_t.on_back), otherwise go home
 */
void app_sm_request_back(void);

app_state_t app_sm_get_state(void);

/**
 * @brief The open app, or NULL. Call with the display lock held.
 */
const app_desc_t *app_sm_active_app(void);
