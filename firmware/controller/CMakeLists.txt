# NuVoxel Shelf controller: ESP32-P4 (Waveshare 4.3 inch) on the PoE backbox and the J7
# breakout. Built by ../build.sh, which builds the bay boards' image first: it goes inside.
#
# Nothing is downloaded. Three checkouts are used from disk; an environment variable or -D
# overrides each:
#   NUVOXEL_PANEL_DIR            github.com/nuvoxel/panel      ~/git/nuvoxel-panel
#   NV_UPDATE_DIR                github.com/nuvoxel/nv-update  ~/git/nv-update
#   FILLA_PANEL_COMPONENT_CACHE  see the Panel's COMPONENTS.md
cmake_minimum_required(VERSION 3.16)
set(ENV{IDF_COMPONENT_MANAGER} 0)

function(checkout var default probe)
    if(NOT DEFINED ${var})
        if(DEFINED ENV{${var}})
            set(d "$ENV{${var}}")
        else()
            get_filename_component(d "${default}" ABSOLUTE)
        endif()
        set(${var} "${d}" PARENT_SCOPE)
    else()
        set(d "${${var}}")
    endif()
    if(NOT EXISTS "${d}/${probe}")
        message(FATAL_ERROR "nuvoxel-shelf: ${probe} not found in ${d}. Set ${var}.")
    endif()
endfunction()
checkout(NUVOXEL_PANEL_DIR "~/git/nuvoxel-panel" "main/fiq_report.c")
checkout(NV_UPDATE_DIR "~/git/nv-update" "include/nv_update.h")
checkout(FILLA_PANEL_COMPONENT_CACHE "~/git/mmkeypad-oss/firmware-idf/managed_components" "lvgl__lvgl/CMakeLists.txt")

# Kconfig and the source list name the Panel by a path that is the same everywhere.
file(CREATE_LINK "${NUVOXEL_PANEL_DIR}" "${CMAKE_CURRENT_LIST_DIR}/panel" SYMBOLIC)
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/panel/sdkconfig.defaults;${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")

set(_links "${CMAKE_BINARY_DIR}/links")
file(MAKE_DIRECTORY "${_links}")
foreach(c lvgl__lvgl espressif__esp_lvgl_port espressif__esp_lcd_st7701 espressif__esp_lcd_touch espressif__esp_lcd_touch_gt911
          espressif__led_strip espressif__cmake_utilities espressif__esp_hosted espressif__esp_wifi_remote
          espressif__wifi_remote_over_eppp espressif__eppp_link)
    string(REGEX REPLACE "^[a-z]+__" "" short "${c}")
    file(CREATE_LINK "${FILLA_PANEL_COMPONENT_CACHE}/${c}" "${_links}/${short}" SYMBOLIC)
endforeach()
file(CREATE_LINK "${NV_UPDATE_DIR}" "${_links}/nv_update" SYMBOLIC)
set(EXTRA_COMPONENT_DIRS "${_links}")

set(_bay "${CMAKE_CURRENT_LIST_DIR}/../bay/.pio/build/bay/firmware.bin")
if(NOT EXISTS "${_bay}")
    message(FATAL_ERROR "nuvoxel-shelf: build the bay board's firmware first (../build.sh does both).")
endif()
configure_file("${_bay}" "${CMAKE_BINARY_DIR}/bay.bin" COPYONLY)     # and again whenever it changes

file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/version.txt" PROJECT_VER LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/version.txt")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(nuvoxel_shelf)
