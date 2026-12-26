# REQUIRES must not depend on CONFIG_*: ESP-IDF reads it before the configuration is known.
set(srcs)
set(whole)
set(icon)
if(CONFIG_ANNA_APP_WATCH)
    set(srcs "watch_app.c")
    set(whole WHOLE_ARCHIVE)    # keeps the self-registration in the final link
    set(icon EMBED_FILES "icon_clock.bin")
endif()

idf_component_register(SRCS ${srcs}
                       REQUIRES hub_core hub_services hub_ui lvgl esp_timer
                       ${icon}
                       ${whole})
