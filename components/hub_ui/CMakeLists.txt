idf_component_register(SRCS "ui_common.c"
                            "statusbar.c"
                            "quick_panel.c"
                            "launcher.c"
                            "hub_shell.c"
                            "weather_icons.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub_core hub_services esp32_s3_touch_lcd_4 lvgl
                       PRIV_REQUIRES esp_rom
                       EMBED_FILES "icons/clear.z" "icons/partly.z" "icons/cloudy.z" "icons/fog.z" "icons/rain.z" "icons/thunder.z" "icons/snow.z")
