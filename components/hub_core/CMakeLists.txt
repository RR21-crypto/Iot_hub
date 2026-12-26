idf_component_register(SRCS "hub_events.c"
                            "hub_cmd.c"
                            "app_registry.c"
                            "app_sm.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_event esp_timer freertos lvgl)
