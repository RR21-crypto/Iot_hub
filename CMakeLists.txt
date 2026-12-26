cmake_minimum_required(VERSION 3.16)

# Firmware version: shown in Settings and on the OTA page. Bump it for every release.
set(PROJECT_VER "2.0.0-p1")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(anna_display)
