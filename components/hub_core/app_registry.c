/*
 * Sorted self-registering app table (zero hard-coded app references in hub_core).
 */
#include <string.h>
#include "esp_log.h"
#include "app_registry.h"

#define APP_REGISTRY_MAX 16

static const char *TAG = "app_registry";

static const app_desc_t *apps[APP_REGISTRY_MAX];
static size_t app_count;

bool app_registry_register(const app_desc_t *app)
{
    if (!app || !app->name || !app->create || app_count >= APP_REGISTRY_MAX) {
        // Runs before app_main, so only the early log works
        ESP_EARLY_LOGE(TAG, "app '%s' not registered: incomplete, or more than %d apps",
                       app && app->name ? app->name : "?", APP_REGISTRY_MAX);
        return false;
    }
    for (size_t i = 0; i < app_count; i++) {
        if (apps[i] == app || strcmp(apps[i]->name, app->name) == 0) {
            ESP_EARLY_LOGE(TAG, "app '%s' not registered: name already used", app->name);
            return false;
        }
    }
    // Insertion sort by (order, name) so launcher ordering is deterministic across link orders
    size_t pos = app_count;
    while (pos > 0) {
        const app_desc_t *prev = apps[pos - 1];
        bool before = (app->order < prev->order)
                      || (app->order == prev->order && strcmp(app->name, prev->name) < 0);
        if (!before) {
            break;
        }
        apps[pos] = apps[pos - 1];
        pos--;
    }
    apps[pos] = app;
    app_count++;
    return true;
}

size_t app_registry_count(void)
{
    return app_count;
}

const app_desc_t *app_registry_get(size_t index)
{
    return index < app_count ? apps[index] : NULL;
}
