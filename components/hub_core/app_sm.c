/*
 * Navigation-only state machine. Zero compile-time dependency on hub_ui or hub_services.
 */
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hub_config.h"
#include "hub_events.h"
#include "app_registry.h"
#include "app_sm.h"

static const char *TAG = "app_sm";

#define APP_SM_QUEUE_LEN        32
#define APP_SM_TASK_PRIO        4
#define APP_SM_TICK_PERIOD_US   (1000 * 1000)

typedef struct {
    app_nav_event_t nav;
    hub_event_id_t hub_evt;
    int arg;
} app_msg_t;

typedef bool (*app_action_t)(const app_msg_t *msg);

typedef struct {
    app_state_t     state;
    app_nav_event_t nav;
    app_state_t     next;
    app_action_t    action;
} app_transition_t;

static bool action_open_app(const app_msg_t *msg);
static bool action_close_app(const app_msg_t *msg);
static bool action_tick(const app_msg_t *msg);
static bool action_hub_event(const app_msg_t *msg);

static const app_transition_t transitions[] = {
    { APP_STATE_BOOT, APP_NAV_INIT_DONE,   APP_STATE_HOME,  NULL },
    { APP_STATE_BOOT, APP_NAV_INIT_FAILED, APP_STATE_ERROR, NULL },
    { APP_STATE_HOME, APP_NAV_OPEN,        APP_STATE_APP,   action_open_app },
    { APP_STATE_HOME, APP_NAV_TICK,        APP_STATE_HOME,  action_tick },
    { APP_STATE_APP,  APP_NAV_CLOSE,       APP_STATE_HOME,  action_close_app },
    { APP_STATE_APP,  APP_NAV_TICK,        APP_STATE_APP,   action_tick },
    { APP_STATE_ANY,  APP_NAV_HUB_EVENT,   APP_STATE_ANY,   action_hub_event },
};

static const char *const state_names[APP_STATE_COUNT] = {
    [APP_STATE_BOOT]  = "BOOT",
    [APP_STATE_HOME]  = "HOME",
    [APP_STATE_APP]   = "APP",
    [APP_STATE_ERROR] = "ERROR",
};

static const char *const nav_names[APP_NAV_COUNT] = {
    [APP_NAV_INIT_DONE]   = "INIT_DONE",
    [APP_NAV_INIT_FAILED] = "INIT_FAILED",
    [APP_NAV_OPEN]        = "APP_OPEN",
    [APP_NAV_CLOSE]       = "APP_CLOSE",
    [APP_NAV_TICK]        = "TICK",
    [APP_NAV_HUB_EVENT]   = "HUB_EVENT",
};

static app_sm_hooks_t sm_hooks;
static QueueHandle_t event_queue;
static volatile app_state_t current_state = APP_STATE_BOOT;
static const app_desc_t *active_app;
static lv_obj_t *active_screen;

static bool enqueue(const app_msg_t *msg, TickType_t wait_ticks)
{
    if (!event_queue || xQueueSend(event_queue, msg, wait_ticks) != pdTRUE) {
        ESP_LOGW(TAG, "nav event %d (hub=%d) dropped", (int)msg->nav, (int)msg->hub_evt);
        return false;
    }
    return true;
}

static bool action_open_app(const app_msg_t *msg)
{
    const app_desc_t *app = app_registry_get((size_t)msg->arg);
    if (!app || !sm_hooks.create_app_screen) {
        ESP_LOGW(TAG, "cannot open app at index %d", msg->arg);
        return false;
    }
    lv_obj_t *content = NULL;
    active_screen = sm_hooks.create_app_screen(app->name, app->fullscreen, &content);
    if (!active_screen || !content) {
        if (active_screen) {
            lv_obj_delete(active_screen);
            active_screen = NULL;
        }
        return false;
    }
    active_app = app;
    app->create(content);
    if (sm_hooks.switch_begin) {
        sm_hooks.switch_begin(true);
    }
    lv_screen_load(active_screen);
    if (sm_hooks.switch_end) {
        sm_hooks.switch_end(true);
    }
    ESP_LOGI(TAG, "opened app '%s' (stack left: %u bytes)",
             app->name, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return true;
}

static bool action_close_app(const app_msg_t *msg)
{
    if (msg->arg && active_app && active_app->on_back && active_app->on_back()) {
        return false;       // the app closed a sub-page and stays open
    }
    if (active_app && active_app->destroy) {
        active_app->destroy();
    }
    if (sm_hooks.switch_begin) {
        sm_hooks.switch_begin(false);
    }
    if (sm_hooks.get_home_screen) {
        lv_obj_t *home = sm_hooks.get_home_screen();
        if (home) {
            lv_screen_load(home);
        }
    }
    if (active_screen) {
        lv_obj_delete(active_screen);
    }
    if (sm_hooks.switch_end) {
        sm_hooks.switch_end(false);
    }
    ESP_LOGI(TAG, "closed app '%s'", active_app ? active_app->name : "?");
    active_app = NULL;
    active_screen = NULL;
    return true;
}

static bool action_tick(const app_msg_t *msg)
{
    (void)msg;
    if (sm_hooks.on_tick) {
        sm_hooks.on_tick();
    }
    if (active_app && active_app->on_tick) {
        active_app->on_tick();
    }
    return true;
}

static void reload_active_app(void)
{
    if (!active_app || !sm_hooks.create_app_screen) {
        return;
    }
    const app_desc_t *app = active_app;
    lv_obj_t *old_screen = active_screen;
    if (app->destroy) {
        app->destroy();
    }
    lv_obj_t *content = NULL;
    lv_obj_t *new_screen = sm_hooks.create_app_screen(app->name, app->fullscreen, &content);
    if (!new_screen || !content) {
        if (new_screen) {
            lv_obj_delete(new_screen);
        }
        return;
    }
    active_screen = new_screen;
    app->create(content);
    lv_screen_load(active_screen);
    if (old_screen) {
        lv_obj_delete(old_screen);
    }
}

static bool action_hub_event(const app_msg_t *msg)
{
    if (sm_hooks.on_hub_event) {
        sm_hooks.on_hub_event(msg->hub_evt, msg->arg);
    }
    if (active_app && active_app->on_event) {
        active_app->on_event(msg->hub_evt, msg->arg);
    }
    if (msg->hub_evt == HUB_EVT_THEME_CHANGED && current_state == APP_STATE_APP
            && active_app && !active_app->handles_theme) {
        reload_active_app();
    }
    return true;
}

static void state_enter(app_state_t state)
{
    if (state == APP_STATE_HOME && sm_hooks.get_home_screen) {
        lv_obj_t *home = sm_hooks.get_home_screen();
        if (home && lv_screen_active() != home) {
            lv_screen_load(home);
        }
    } else if (state == APP_STATE_ERROR && sm_hooks.create_error_screen) {
        lv_obj_t *err_scr = sm_hooks.create_error_screen("Startup failed.\nCheck the serial monitor log.");
        if (err_scr) {
            lv_screen_load(err_scr);
        }
    }
}

static void handle_event(const app_msg_t *msg)
{
    for (size_t i = 0; i < sizeof(transitions) / sizeof(transitions[0]); i++) {
        const app_transition_t *t = &transitions[i];
        if ((t->state != current_state && t->state != APP_STATE_ANY) || t->nav != msg->nav) {
            continue;
        }
        if (t->action && !t->action(msg)) {
            return;
        }
        if (t->next != current_state && t->next != APP_STATE_ANY) {
            ESP_LOGI(TAG, "%s --%s--> %s", state_names[current_state], nav_names[msg->nav], state_names[t->next]);
            current_state = t->next;
            state_enter(current_state);
        }
        return;
    }
}

static void app_sm_task(void *arg)
{
    (void)arg;
    app_msg_t msg;
    while (true) {
        if (xQueueReceive(event_queue, &msg, portMAX_DELAY) == pdTRUE) {
            if (sm_hooks.lock_display) {
                sm_hooks.lock_display();
            }
            handle_event(&msg);
            if (sm_hooks.unlock_display) {
                sm_hooks.unlock_display();
            }
        }
    }
}

static void tick_timer_cb(void *arg)
{
    (void)arg;
    const app_msg_t msg = { .nav = APP_NAV_TICK };
    enqueue(&msg, 0);   // never block esp_timer task
}

static void hub_event_bridge(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    int val = data ? (int)((const hub_event_data_t *)data)->arg : 0;
    const app_msg_t msg = {
        .nav = APP_NAV_HUB_EVENT,
        .hub_evt = (hub_event_id_t)id,
        .arg = val,
    };
    enqueue(&msg, pdMS_TO_TICKS(50));
}

void app_sm_set_hooks(const app_sm_hooks_t *hooks)
{
    if (hooks) {
        sm_hooks = *hooks;
    }
}

bool app_sm_post_init(bool ok)
{
    const app_msg_t msg = { .nav = ok ? APP_NAV_INIT_DONE : APP_NAV_INIT_FAILED };
    return enqueue(&msg, pdMS_TO_TICKS(100));
}

void app_sm_request_open(int app_index)
{
    const app_msg_t msg = { .nav = APP_NAV_OPEN, .arg = app_index };
    enqueue(&msg, pdMS_TO_TICKS(50));
}

void app_sm_request_close(void)
{
    const app_msg_t msg = { .nav = APP_NAV_CLOSE };
    enqueue(&msg, pdMS_TO_TICKS(50));
}

void app_sm_request_back(void)
{
    const app_msg_t msg = { .nav = APP_NAV_CLOSE, .arg = 1 };
    enqueue(&msg, 0);
}

const app_desc_t *app_sm_active_app(void)
{
    return active_app;
}

app_state_t app_sm_get_state(void)
{
    return current_state;
}

esp_err_t app_sm_start(void)
{
    ESP_RETURN_ON_ERROR(hub_events_init(), TAG, "hub_events init failed");

    event_queue = xQueueCreate(APP_SM_QUEUE_LEN, sizeof(app_msg_t));
    ESP_RETURN_ON_FALSE(event_queue, ESP_ERR_NO_MEM, TAG, "queue create failed");

    ESP_RETURN_ON_ERROR(
        esp_event_handler_register(HUB_EVENTS, ESP_EVENT_ANY_ID, hub_event_bridge, NULL),
        TAG, "register HUB_EVENTS failed");

    BaseType_t ok = xTaskCreate(app_sm_task, "app_sm", APP_SM_TASK_STACK, NULL, APP_SM_TASK_PRIO, NULL);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task create failed");

    const esp_timer_create_args_t timer_args = {
        .callback = tick_timer_cb,
        .name = "app_tick",
    };
    esp_timer_handle_t tick_timer;
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &tick_timer), TAG, "timer create failed");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(tick_timer, APP_SM_TICK_PERIOD_US), TAG, "timer start failed");

    ESP_LOGI(TAG, "started in state %s", state_names[current_state]);
    return ESP_OK;
}
