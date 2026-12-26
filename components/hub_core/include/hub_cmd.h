/*
 * Lightweight console command registry in hub_core so services and apps can register
 * debug commands without depending on hub_dev or UI components.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef void (*hub_cmd_handler_t)(const char *args);

void hub_cmd_register(const char *name, hub_cmd_handler_t handler);
void hub_cmd_unregister(const char *name);
bool hub_cmd_dispatch(const char *name, const char *args);
void hub_cmd_print_names(void);
