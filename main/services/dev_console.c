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
#include "mbedtls/base64.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "core/app_registry.h"
#include "core/app_sm.h"
#include "ui/ui_common.h"
#include "dev_console.h"

static const char *TAG = "dev_console";

#define CONSOLE_LINE_LEN    160
#define CONSOLE_MAX_CMDS    8
#define CONSOLE_TASK_STACK  10240
#define CONSOLE_TASK_PRIO   2
#define CONSOLE_POLL_MS     10
#define SHOT_ROW_BYTES      (BSP_LCD_H_RES * 2)

typedef struct {
    char name[16];
    dev_console_cmd_t handler;
} console_cmd_t;

static console_cmd_t cmds[CONSOLE_MAX_CMDS];
static SemaphoreHandle_t cmds_lock;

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

static void cmd_swipe(const char *args)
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
    vTaskDelay(pdMS_TO_TICKS(30));
    touch_pressed = false;
    vTaskDelay(pdMS_TO_TICKS(60));
    printf("@@ok\n");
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
    app_sm_request_close();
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

static const console_cmd_t builtin[] = {
    { "help",  cmd_help },
    { "tap",   cmd_tap },
    { "swipe", cmd_swipe },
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
    xSemaphoreTake(cmds_lock, portMAX_DELAY);
    for (int i = 0; i < CONSOLE_MAX_CMDS; i++) {
        if (cmds[i].handler) {
            printf(" %s", cmds[i].name);
        }
    }
    xSemaphoreGive(cmds_lock);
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
    dev_console_cmd_t handler = NULL;
    xSemaphoreTake(cmds_lock, portMAX_DELAY);
    for (int i = 0; i < CONSOLE_MAX_CMDS; i++) {
        if (cmds[i].handler && strcmp(cmds[i].name, line) == 0) {
            handler = cmds[i].handler;
        }
    }
    xSemaphoreGive(cmds_lock);
    if (handler) {
        handler(args);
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
    if (!cmds_lock) {
        return;
    }
    xSemaphoreTake(cmds_lock, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < CONSOLE_MAX_CMDS; i++) {
        if (cmds[i].handler && strcmp(cmds[i].name, name) == 0) {
            slot = i;
            break;
        }
        if (!cmds[i].handler && slot < 0) {
            slot = i;
        }
    }
    if (slot >= 0) {
        strlcpy(cmds[slot].name, name, sizeof(cmds[slot].name));
        cmds[slot].handler = handler;
    }
    xSemaphoreGive(cmds_lock);
}

void dev_console_unregister(const char *name)
{
    if (!cmds_lock) {
        return;
    }
    xSemaphoreTake(cmds_lock, portMAX_DELAY);
    for (int i = 0; i < CONSOLE_MAX_CMDS; i++) {
        if (cmds[i].handler && strcmp(cmds[i].name, name) == 0) {
            cmds[i].handler = NULL;
        }
    }
    xSemaphoreGive(cmds_lock);
}

esp_err_t dev_console_start(void)
{
    cmds_lock = xSemaphoreCreateMutex();
    if (!cmds_lock) {
        return ESP_ERR_NO_MEM;
    }

    bsp_display_lock(0);
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, vtouch_read);
    bsp_display_unlock();

    if (xTaskCreate(console_task, "dev_console", CONSOLE_TASK_STACK, NULL, CONSOLE_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "ready (type 'help' on the USB serial port)");
    return ESP_OK;
}
