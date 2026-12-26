idf_component_register(SRCS "ui_common.c"
                            "statusbar.c"
                            "quick_panel.c"
                            "launcher.c"
                            "hub_shell.c"
                            "weather_icons.c"
                            "ridge.c"
                            "ui_sound.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub_core hub_services esp32_s3_touch_lcd_4 lvgl
                       PRIV_REQUIRES esp_rom esp_timer esp_app_format nvs_flash
                       EMBED_FILES "icons/clear.z" "icons/partly.z" "icons/cloudy.z" "icons/fog.z" "icons/rain.z" "icons/thunder.z" "icons/snow.z"
                                   "ridge/dawn_wall.z" "ridge/dawn_near.z" "ridge/dawn_mid.z" "ridge/dawn_far.z")
