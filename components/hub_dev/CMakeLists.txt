idf_component_register(SRCS "dev_console.c"
                            "phase1_bench.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub_core hub_services hub_ui esp32_s3_touch_lcd_4
                                esp_lcd espcoredump mqtt mbedtls esp_timer lvgl)
