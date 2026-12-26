# REQUIRES must not depend on CONFIG_*: ESP-IDF reads it before the configuration is known.
set(srcs)
set(whole)
set(icon)
if(CONFIG_ANNA_APP_SETTINGS)
    set(srcs "settings_app.c")
    set(whole WHOLE_ARCHIVE)    # keeps the self-registration in the final link
    set(icon EMBED_FILES "icon_settings.bin")
endif()

idf_component_register(SRCS ${srcs}
                       REQUIRES hub_core hub_services hub_ui lvgl esp32_s3_touch_lcd_4 esp_app_format
                       ${icon}
                       ${whole})
