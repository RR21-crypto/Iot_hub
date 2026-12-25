/*
 * Motion: shows people moving in the room, sensed with WiFi only (services/sense_svc.h).
 *
 * Measuring runs only while the app is open.
 * Console: `sense` prints the current values, `sense cal` starts the calibration.
 */
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "services/dev_console.h"
#include "services/sense_svc.h"
#include "ui/ui_common.h"
#include "sense_app.h"

#define REFRESH_MS      100
#define CHART_POINTS    150         // 15 s
#define CHART_SCALE     100         // chart values are integers: percent * 100

#define COLOR_CLEAR     0x2E7D32
#define COLOR_MOTION    0xC62828
#define COLOR_WAIT      0x455A64

static lv_obj_t *banner;
static lv_obj_t *lbl_state;
static lv_obj_t *chart;
static lv_chart_series_t *ser_score;
static lv_chart_series_t *ser_limit;
static lv_obj_t *lbl_values;
static lv_obj_t *lbl_events;
static lv_obj_t *btn_cal;
static lv_timer_t *timer;
static uint32_t banner_color;
static int32_t chart_max;
static int32_t chart_limit;

static const char *const state_names[] = {
    [SENSE_OFF] = "OFF", [SENSE_WARMUP] = "WARMUP", [SENSE_CAL_WAIT] = "CAL_WAIT",
    [SENSE_CAL_MEASURE] = "CAL_MEASURE", [SENSE_CLEAR] = "CLEAR", [SENSE_MOTION] = "MOTION",
};

// Setting the same text again would redraw the label
static void set_text(lv_obj_t *lbl, const char *text)
{
    if (strcmp(lv_label_get_text(lbl), text) != 0) {
        lv_label_set_text(lbl, text);
    }
}

static void banner_show(const char *text, uint32_t color)
{
    set_text(lbl_state, text);
    if (color != banner_color) {
        banner_color = color;
        lv_obj_set_style_bg_color(banner, lv_color_hex(color), 0);
    }
}

static void banner_refresh(const sense_status_t *st)
{
    char text[48];
    switch (st->state) {
    case SENSE_OFF:
        banner_show("Connect WiFi in Settings", COLOR_WAIT);
        break;
    case SENSE_WARMUP:
        banner_show("Listening...", COLOR_WAIT);
        break;
    case SENSE_CAL_WAIT:
        snprintf(text, sizeof(text), "Leave the room: %d", st->cal_left_s);
        banner_show(text, COLOR_WAIT);
        break;
    case SENSE_CAL_MEASURE:
        snprintf(text, sizeof(text), "Learning the room: %d", st->cal_left_s);
        banner_show(text, COLOR_WAIT);
        break;
    case SENSE_CLEAR:
        banner_show("No motion", COLOR_CLEAR);
        break;
    case SENSE_MOTION:
        banner_show("MOTION DETECTED", COLOR_MOTION);
        break;
    }
}

static void refresh(lv_timer_t *t)
{
    sense_status_t st;
    sense_svc_get_status(&st);
    banner_refresh(&st);

    int32_t limit = (int32_t)(st.threshold * CHART_SCALE);
    if (limit != chart_limit) {
        chart_limit = limit;
        chart_max = limit * 3;
        lv_chart_set_axis_range(chart, LV_CHART_AXIS_PRIMARY_Y, 0, chart_max > 0 ? chart_max : 1);
        lv_chart_set_all_values(chart, ser_limit, limit);
    }
    if (st.state != SENSE_OFF && st.state != SENSE_WARMUP) {
        int32_t v = (int32_t)(st.score * CHART_SCALE);
        lv_chart_set_next_value(chart, ser_score, v < chart_max ? v : chart_max);
    }

    char text[96];
    snprintf(text, sizeof(text), "Level %.1f%%   Limit %.1f%%%s", st.score, st.threshold,
             st.cal_failed ? "   Calibration failed" : st.calibrated ? "" : "   Not calibrated");
    set_text(lbl_values, text);

    if (st.last_motion_us) {
        int ago = (int)((esp_timer_get_time() - st.last_motion_us) / 1000000);
        snprintf(text, sizeof(text), "Motions %u   Last %d s ago   %d pkt/s", (unsigned)st.motions, ago,
                 st.packets_per_s);
    } else {
        snprintf(text, sizeof(text), "Motions 0   %d pkt/s   %d dBm", st.packets_per_s, st.rssi);
    }
    set_text(lbl_events, text);

    bool can_cal = st.state == SENSE_WARMUP || st.state == SENSE_CLEAR || st.state == SENSE_MOTION;
    if (can_cal == lv_obj_has_state(btn_cal, LV_STATE_DISABLED)) {
        lv_obj_set_state(btn_cal, LV_STATE_DISABLED, !can_cal);
    }
}

static void cal_clicked(lv_event_t *e)
{
    sense_svc_calibrate();
}

// Runs in the console task: only uses the service, not LVGL
static void console_cmd(const char *args)
{
    if (strcmp(args, "cal") == 0) {
        sense_svc_calibrate();
        return;
    }
    sense_status_t st;
    sense_svc_get_status(&st);
    printf("state %s score %.2f limit %.2f calibrated %d rate %d rssi %d motions %u\n", state_names[st.state],
           st.score, st.threshold, st.calibrated, st.packets_per_s, st.rssi, (unsigned)st.motions);
}

static void sense_create(lv_obj_t *parent)
{
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(parent, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(parent, 10, 0);

    banner = lv_obj_create(parent);
    lv_obj_set_size(banner, lv_pct(100), 72);
    lv_obj_set_style_border_width(banner, 0, 0);
    lv_obj_set_style_radius(banner, 16, 0);
    lv_obj_remove_flag(banner, LV_OBJ_FLAG_SCROLLABLE);
    banner_color = COLOR_WAIT;
    lv_obj_set_style_bg_color(banner, lv_color_hex(banner_color), 0);
    lbl_state = lv_label_create(banner);
    lv_obj_set_style_text_font(lbl_state, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(lbl_state, lv_color_white(), 0);
    lv_label_set_text(lbl_state, "");
    lv_obj_center(lbl_state);

    chart = lv_chart_create(parent);
    lv_obj_set_width(chart, lv_pct(100));
    lv_obj_set_flex_grow(chart, 1);
    lv_obj_set_style_bg_color(chart, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_border_width(chart, 0, 0);
    lv_obj_set_style_size(chart, 0, 0, LV_PART_INDICATOR);      // lines only, no dots
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, CHART_POINTS);
    lv_chart_set_update_mode(chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(chart, 4, 0);
    ser_limit = lv_chart_add_series(chart, lv_color_hex(0xFFB300), LV_CHART_AXIS_PRIMARY_Y);
    ser_score = lv_chart_add_series(chart, lv_color_hex(UI_COLOR_ACCENT), LV_CHART_AXIS_PRIMARY_Y);
    chart_limit = -1;
    chart_max = 1;

    lbl_values = lv_label_create(parent);
    lv_label_set_text(lbl_values, "");
    lbl_events = lv_label_create(parent);
    lv_label_set_text(lbl_events, "");
    lv_obj_set_style_text_color(lbl_events, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    btn_cal = lv_button_create(parent);
    lv_obj_set_size(btn_cal, 200, 48);
    lv_obj_add_event_cb(btn_cal, cal_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn_cal);
    lv_label_set_text(lbl, LV_SYMBOL_REFRESH " Calibrate");
    lv_obj_center(lbl);

    sense_svc_start();      // without WiFi this fails and the banner says so
    timer = lv_timer_create(refresh, REFRESH_MS, NULL);
    refresh(timer);
    dev_console_register("sense", console_cmd);
}

static void sense_destroy(void)
{
    dev_console_unregister("sense");
    lv_timer_delete(timer);
    timer = NULL;
    sense_svc_stop();
}

static void sense_event(app_event_t event, int arg)
{
    if (event == APP_EVT_WIFI_UP) {
        sense_svc_start();
    } else if (event == APP_EVT_WIFI_DOWN) {
        sense_svc_stop();
    }
}

const app_desc_t sense_app = {
    .name = "Motion",
    .icon = LV_SYMBOL_EYE_OPEN,
    .color = 0x00897B,
    .create = sense_create,
    .destroy = sense_destroy,
    .on_event = sense_event,
};
