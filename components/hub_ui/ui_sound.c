/*
 * Buzzer sounds. See ui_sound.h.
 */
#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nvs.h"
#include "ui/ui_sound.h"

#define NVS_NAMESPACE   "ui"
#define NVS_KEY_SOUND   "sound"
#define BEEP_ON_MS      70
#define BEEP_OFF_MS     130

static const char *TAG = "sound";
static bool enabled = true;
static lv_timer_t *timer;
static int steps_left;          // on and off steps; the buzzer is on while this is odd

void ui_sound_init(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t on = 1;
        nvs_get_u8(nvs, NVS_KEY_SOUND, &on);
        enabled = on;
        nvs_close(nvs);
    }
}

bool ui_sound_is_enabled(void)
{
    return enabled;
}

static void stop(void)
{
    steps_left = 0;
    if (timer) {                // no timer: the buzzer is already off
        lv_timer_delete(timer);
        timer = NULL;
        bsp_buzzer_set(false);
    }
}

void ui_sound_set_enabled(bool on)
{
    enabled = on;
    if (!on) {
        stop();
    }
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, NVS_KEY_SOUND, on);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sound switch not saved: %s", esp_err_to_name(err));
    }
}

static void step(lv_timer_t *t)
{
    if (--steps_left <= 0) {
        stop();
        return;
    }
    bool on = steps_left & 1;
    bsp_buzzer_set(on);
    lv_timer_set_period(t, on ? BEEP_ON_MS : BEEP_OFF_MS);
}

void ui_sound_beep(int times)
{
    if (!enabled || times <= 0) {
        return;
    }
    stop();
    timer = lv_timer_create(step, BEEP_ON_MS, NULL);
    if (timer) {
        steps_left = times * 2 - 1;
        bsp_buzzer_set(true);
    }
}
