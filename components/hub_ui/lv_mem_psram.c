/*
 * LVGL's memory functions (CONFIG_LV_USE_CUSTOM_MALLOC). Everything goes to PSRAM: a screen has
 * hundreds of small objects, and with malloc() they would fill the internal RAM that WiFi and
 * Bluetooth need.
 */
#include <string.h>
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "src/stdlib/lv_mem_private.h"

#define CAPS    MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
}

void *lv_malloc_core(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, CAPS);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    return heap_caps_realloc_prefer(p, new_size, 2, CAPS);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon)
{
    memset(mon, 0, sizeof(*mon));
}

lv_result_t lv_mem_test_core(void)
{
    return LV_RESULT_OK;
}
