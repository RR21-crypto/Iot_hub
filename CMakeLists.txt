cmake_minimum_required(VERSION 3.16)

# Firmware version: shown in Settings and on the OTA page. Bump it for every release.
set(PROJECT_VER "1.8.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# LVGL redraws the whole screen once more than LV_INV_BUF_SIZE areas change in one frame
# (default 32). The game moves rain drops, the farmer and the stick every frame, which went
# past 32 and turned every frame into a full-screen redraw. Applies to every component.
idf_build_set_property(COMPILE_DEFINITIONS "LV_INV_BUF_SIZE=128" APPEND)
project(anna_display)
