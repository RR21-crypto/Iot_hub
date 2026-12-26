idf_component_register(SRCS "ui_common.c"
                            "statusbar.c"
                            "quick_panel.c"
                            "notif_shade.c"
                            "launcher.c"
                            "hub_shell.c"
                            "weather_icons.c"
                            "ridge.c"
                            "island.c"
                            "gestures.c"
                            "motion.c"
                            "recents.c"
                            "keyboard.c"
                            "lv_mem_psram.c"
                            "fonts/ui_font_14.c"
                            "fonts/ui_font_16.c"
                            "fonts/ui_font_20.c"
                            "fonts/ui_font_24.c"
                            "fonts/ui_font_48.c"
                            "ui_sound.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub_core hub_services esp32_s3_touch_lcd_4 lvgl
                       PRIV_REQUIRES esp_lcd esp_rom esp_timer esp_app_format nvs_flash
                       EMBED_FILES "icons/clear.z" "icons/partly.z" "icons/cloudy.z" "icons/fog.z" "icons/rain.z" "icons/thunder.z" "icons/snow.z"
                                   "ridge/dawn_wall.z" "ridge/dawn_near.z" "ridge/dawn_mid.z" "ridge/dawn_far.z"
                                   "ridge/night_wall.z" "ridge/night_near.z" "ridge/night_mid.z" "ridge/night_far.z")

# LVGL calls these; without -u the linker would not look for them in this library
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_malloc_core")
