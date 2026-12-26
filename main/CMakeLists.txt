# Apps are not listed: every component in components/ is linked, and apps register themselves.
idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES hub_core hub_services hub_ui hub_dev esp32_s3_touch_lcd_4 pcf85063
                                app_update)
