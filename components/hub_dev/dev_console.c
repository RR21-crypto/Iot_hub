/*
 * Developer console over USB-Serial-JTAG. See dev_console.h.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "app_registry.h"
#include "app_sm.h"
#include "hub_cmd.h"
#include "ui/gestures.h"
#include "ui/motion.h"
#include "ui/notif_shade.h"
#include "ui/ui_common.h"
#include "services/dev_console.h"

static const char *TAG = "dev_console";

#define CONSOLE_LINE_LEN    160
#define CONSOLE_TASK_STACK  10240
#define CONSOLE_TASK_PRIO   2
#define CONSOLE_POLL_MS     10
#define SHOT_ROW_BYTES      (BSP_LCD_H_RES * 2)

typedef struct {
    const char *name;
    dev_console_cmd_t handler;
} console_cmd_t;

// Virtual touch: written by the console task, read by LVGL
static volatile int32_t touch_x, touch_y;
static volatile bool touch_pressed;

static uint16_t *shot_buf;          // copy of the frame buffer (PSRAM), kept after the first shot

/* ---------- virtual touch ---------- */

static void vtouch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    data->point.x = touch_x;
    data->point.y = touch_y;
    data->state = touch_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static bool in_screen(int x, int y)
{
    return x >= 0 && y >= 0 && x < BSP_LCD_H_RES && y < BSP_LCD_V_RES;
}

static void cmd_tap(const char *args)
{
    int x, y, ms = 120;
    if (sscanf(args, "%d %d %d", &x, &y, &ms) < 2 || !in_screen(x, y)) {
        printf("@@err usage: tap X Y [MS]\n");
        return;
    }
    touch_x = x;
    touch_y = y;
    touch_pressed = true;
    vTaskDelay(pdMS_TO_TICKS(ms));
    touch_pressed = false;
    vTaskDelay(pdMS_TO_TICKS(60));      // let LVGL see the release before the next command
    printf("@@ok\n");
}

static void swipe(const char *args, int hold_ms)
{
    int x1, y1, x2, y2, ms = 300;
    if (sscanf(args, "%d %d %d %d %d", &x1, &y1, &x2, &y2, &ms) < 4 || !in_screen(x1, y1) || !in_screen(x2, y2)) {
        printf("@@err usage: swipe X1 Y1 X2 Y2 [MS]\n");
        return;
    }
    int steps = ms / CONSOLE_POLL_MS;
    steps = steps < 2 ? 2 : steps;
    touch_x = x1;
    touch_y = y1;
    touch_pressed = true;
    for (int i = 1; i <= steps; i++) {
        vTaskDelay(pdMS_TO_TICKS(CONSOLE_POLL_MS));
        touch_x = x1 + (x2 - x1) * i / steps;
        touch_y = y1 + (y2 - y1) * i / steps;
    }
    vTaskDelay(pdMS_TO_TICKS(hold_ms));
    touch_pressed = false;
    vTaskDelay(pdMS_TO_TICKS(60));
    printf("@@ok\n");
}

static void cmd_swipe(const char *args)
{
    swipe(args, 30);
}

// Like swipe, but the finger rests at the end
static void cmd_hold(const char *args)
{
    swipe(args, 700);
}

/* ---------- screenshot ---------- */

static void cmd_shot(const char *args)
{
    void *fb = NULL;
    esp_lcd_panel_handle_t panel = bsp_display_get_panel();
    if (!panel || esp_lcd_rgb_panel_get_frame_buffer(panel, 1, &fb) != ESP_OK || !fb) {
        printf("@@err no frame buffer\n");
        return;
    }
    if (!shot_buf) {
        shot_buf = heap_caps_malloc(SHOT_ROW_BYTES * BSP_LCD_V_RES, MALLOC_CAP_SPIRAM);
        if (!shot_buf) {
            printf("@@err out of memory\n");
            return;
        }
    }
    // LVGL draws into the frame buffer only while it holds this lock: the copy is one whole frame
    bsp_display_lock(0);
    memcpy(shot_buf, fb, SHOT_ROW_BYTES * BSP_LCD_V_RES);
    bsp_display_unlock();

    static unsigned char line[SHOT_ROW_BYTES * 4 / 3 + 8];
    printf("SHOT %d %d rgb565le\n", BSP_LCD_H_RES, BSP_LCD_V_RES);
    uint32_t crc = 0;
    for (int y = 0; y < BSP_LCD_V_RES; y++) {
        const unsigned char *row = (const unsigned char *)shot_buf + y * SHOT_ROW_BYTES;
        size_t olen = 0;
        mbedtls_base64_encode(line, sizeof(line), &olen, row, SHOT_ROW_BYTES);
        line[olen] = 0;
        crc = esp_rom_crc32_le(crc, row, SHOT_ROW_BYTES);
        printf("R%03d:%s\n", y, line);
    }
    printf("SHOT_END %08lx\n", (unsigned long)crc);
    printf("@@ok\n");
}

/* ---------- other built-in commands ---------- */

static void cmd_open(const char *args)
{
    for (size_t i = 0; i < app_registry_count(); i++) {
        if (strcasecmp(app_registry_get(i)->name, args) == 0) {
            app_sm_request_open((int)i);
            vTaskDelay(pdMS_TO_TICKS(400));     // give the screen time to build
            printf("@@ok\n");
            return;
        }
    }
    printf("@@err no app named '%s'\n", args);
}

static void cmd_back(const char *args)
{
    if (strcmp(args, "step") == 0) {
        app_sm_request_back();
    } else {
        app_sm_request_close();
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    printf("@@ok\n");
}

static void cmd_perf(const char *args)
{
    bool on = strcasecmp(args, "off") != 0;
    bsp_display_lock(0);
    ui_perf_monitor_set(on);
    bsp_display_unlock();
    printf("@@ok\n");
}

static void cmd_mem(const char *args)
{
    printf("internal free %u (largest %u), psram free %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    printf("@@ok\n");
}

static void cmd_help(const char *args);

static void cmd_say(const char *args)
{
    bsp_display_lock(0);
    notif_shade_push(LV_SYMBOL_BELL, "Hub", *args ? args : "Hello", true);
    bsp_display_unlock();
    printf("@@ok\n");
}

static void cmd_look(const char *args)
{
    ui_look_mode_t mode = UI_LOOK_DAY;
    if (strcasecmp(args, "night") == 0) {
        mode = UI_LOOK_NIGHT;
    } else if (strcasecmp(args, "auto") == 0) {
        mode = UI_LOOK_AUTO;
    } else if (strcasecmp(args, "day") != 0) {
        printf("@@err usage: look day|night|auto\n");
        return;
    }
    bsp_display_lock(0);
    ui_look_mode_set(mode);
    bsp_display_unlock();
    printf("@@ok\n");
}

/* "frames on" ... "frames off": how long LVGL needed for each redraw, and the time from one
 * redraw to the next while something was moving. */
#define FRAMES_MAX  1500

typedef struct {
    int64_t start, prev;
    uint32_t work[FRAMES_MAX], gap[FRAMES_MAX];
    int works, gaps;
    int64_t flush_start, flush;
} frames_t;

static frames_t *frames;

static void frames_event(lv_event_t *e)
{
    int64_t now = esp_timer_get_time();
    if (lv_event_get_code(e) == LV_EVENT_FLUSH_START) {
        frames->flush_start = now;
        return;
    }
    if (lv_event_get_code(e) == LV_EVENT_FLUSH_FINISH) {
        frames->flush += now - frames->flush_start;
        return;
    }
    if (lv_event_get_code(e) == LV_EVENT_RENDER_START) {
        frames->start = now;
        if (frames->prev && now - frames->prev < 100000 && frames->gaps < FRAMES_MAX) {
            frames->gap[frames->gaps++] = (uint32_t)(now - frames->prev);
        }
        frames->prev = now;
    } else if (frames->start) {
        if (frames->works < FRAMES_MAX) {
            frames->work[frames->works++] = (uint32_t)(now - frames->start);
        }
        frames->start = 0;
    }
}

static int compare_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void frames_print(const char *name, uint32_t *v, int n)
{
    if (n == 0) {
        printf("%s: none\n", name);
        return;
    }
    qsort(v, n, sizeof(*v), compare_u32);
    printf("%s: n=%d median=%.1f p95=%.1f max=%.1f ms\n", name, n, v[n / 2] / 1000.0, v[n * 95 / 100] / 1000.0,
           v[n - 1] / 1000.0);
}

static void cmd_frames(const char *args)
{
    lv_display_t *disp = lv_display_get_default();
    if (strcmp(args, "on") == 0 && !frames) {
        frames = heap_caps_calloc(1, sizeof(*frames), MALLOC_CAP_SPIRAM);
        motion_shift_time();
        if (frames) {
            bsp_display_lock(0);
            lv_display_add_event_cb(disp, frames_event, LV_EVENT_RENDER_START, NULL);
            lv_display_add_event_cb(disp, frames_event, LV_EVENT_REFR_READY, NULL);
            lv_display_add_event_cb(disp, frames_event, LV_EVENT_FLUSH_START, NULL);
            lv_display_add_event_cb(disp, frames_event, LV_EVENT_FLUSH_FINISH, NULL);
            bsp_display_unlock();
        }
    } else if (strcmp(args, "off") == 0 && frames) {
        bsp_display_lock(0);
        lv_display_remove_event_cb_with_user_data(disp, frames_event, NULL);
        bsp_display_unlock();
        frames_print("redraw", frames->work, frames->works);
        printf("redraw: shifting for scrolling took %.1f ms per redraw\n",
               motion_shift_time() / 1000.0 / LV_MAX(1, frames->works));
        printf("redraw: copying to the screen took %.1f ms per redraw\n",
               frames->flush / 1000.0 / LV_MAX(1, frames->works));
        frames_print("frame gap", frames->gap, frames->gaps);
        free(frames);
        frames = NULL;
    }
    printf("@@ok\n");
}

static void cmd_sleep(const char *args)
{
    (void)args;
    bsp_display_lock(0);
    ui_screen_off();
    bsp_display_unlock();
    printf("@@ok\n");
}

static const console_cmd_t builtin[] = {
    { "say",   cmd_say },
    { "look",  cmd_look },
    { "sleep", cmd_sleep },
    { "frames", cmd_frames },
    { "help",  cmd_help },
    { "tap",   cmd_tap },
    { "swipe", cmd_swipe },
    { "hold",  cmd_hold },
    { "shot",  cmd_shot },
    { "open",  cmd_open },
    { "back",  cmd_back },
    { "perf",  cmd_perf },
    { "mem",   cmd_mem },
};

static void cmd_help(const char *args)
{
    printf("commands:");
    for (size_t i = 0; i < sizeof(builtin) / sizeof(builtin[0]); i++) {
        printf(" %s", builtin[i].name);
    }
    hub_cmd_print_names();
    printf("\n@@ok\n");
}

/* ---------- line handling ---------- */

static void run_line(char *line)
{
    while (isspace((unsigned char)*line)) {
        line++;
    }
    if (!*line) {
        return;
    }
    char *args = line;
    while (*args && !isspace((unsigned char)*args)) {
        args++;
    }
    if (*args) {
        *args++ = 0;
        while (isspace((unsigned char)*args)) {
            args++;
        }
    }
    for (size_t i = 0; i < sizeof(builtin) / sizeof(builtin[0]); i++) {
        if (strcmp(builtin[i].name, line) == 0) {
            builtin[i].handler(args);
            return;
        }
    }
    if (hub_cmd_dispatch(line, args)) {
        printf("@@ok\n");
    } else {
        printf("@@err unknown command '%s' (try help)\n", line);
    }
}

static void console_task(void *arg)
{
    char line[CONSOLE_LINE_LEN];
    size_t len = 0;
    // Without the USB-Serial-JTAG driver, a "blocking" read returns at once: 1 byte or nothing
    // (O_NONBLOCK would never return data, it asks the driver how much is buffered).
    while (true) {
        char c;
        if (read(fileno(stdin), &c, 1) != 1) {
            vTaskDelay(pdMS_TO_TICKS(CONSOLE_POLL_MS));
            continue;
        }
        if (c == '\n' || c == '\r') {
            line[len] = 0;
            len = 0;
            run_line(line);
            fflush(stdout);
        } else if (len < sizeof(line) - 1) {
            line[len++] = c;
        }
    }
}

/* ---------- public ---------- */

void dev_console_register(const char *name, dev_console_cmd_t handler)
{
    hub_cmd_register(name, handler);
}

void dev_console_unregister(const char *name)
{
    hub_cmd_unregister(name);
}

esp_err_t dev_console_start(void)
{
    bsp_display_lock(0);
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, vtouch_read);
    gestures_watch(indev);
    bsp_display_unlock();

    if (xTaskCreate(console_task, "dev_console", CONSOLE_TASK_STACK, NULL, CONSOLE_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "ready (type 'help' on the USB serial port)");
    return ESP_OK;
}
