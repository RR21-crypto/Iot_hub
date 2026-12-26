/*
 * Thread-safe console command registry.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hub_cmd.h"

#define HUB_CMD_MAX         16
#define HUB_CMD_NAME_LEN    20

typedef struct {
    char name[HUB_CMD_NAME_LEN];
    hub_cmd_handler_t handler;
} hub_cmd_entry_t;

static hub_cmd_entry_t entries[HUB_CMD_MAX];
static StaticSemaphore_t lock_buf;
static SemaphoreHandle_t lock;

static void ensure_lock(void)
{
    if (!lock) {
        lock = xSemaphoreCreateMutexStatic(&lock_buf);
    }
}

void hub_cmd_register(const char *name, hub_cmd_handler_t handler)
{
    if (!name || !name[0] || !handler) {
        return;
    }
    ensure_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < HUB_CMD_MAX; i++) {
        if (entries[i].handler && strcmp(entries[i].name, name) == 0) {
            slot = i;
            break;
        }
        if (!entries[i].handler && slot < 0) {
            slot = i;
        }
    }
    if (slot >= 0) {
        strlcpy(entries[slot].name, name, sizeof(entries[slot].name));
        entries[slot].handler = handler;
    }
    xSemaphoreGive(lock);
}

void hub_cmd_unregister(const char *name)
{
    if (!name || !lock) {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < HUB_CMD_MAX; i++) {
        if (entries[i].handler && strcmp(entries[i].name, name) == 0) {
            entries[i].handler = NULL;
        }
    }
    xSemaphoreGive(lock);
}

bool hub_cmd_dispatch(const char *name, const char *args)
{
    if (!name || !lock) {
        return false;
    }
    hub_cmd_handler_t fn = NULL;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < HUB_CMD_MAX; i++) {
        if (entries[i].handler && strcmp(entries[i].name, name) == 0) {
            fn = entries[i].handler;
            break;
        }
    }
    xSemaphoreGive(lock);
    if (!fn) {
        return false;
    }
    fn(args ? args : "");
    return true;
}

void hub_cmd_print_names(void)
{
    if (!lock) {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < HUB_CMD_MAX; i++) {
        if (entries[i].handler) {
            printf(" %s", entries[i].name);
        }
    }
    xSemaphoreGive(lock);
}
