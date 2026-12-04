cmake_minimum_required(VERSION 3.16)

set(board_defaults "${CMAKE_CURRENT_SOURCE_DIR}/components/gen_bmgr_codes/board_manager.defaults")
if(EXISTS "${board_defaults}")
    set(SDKCONFIG_DEFAULTS "${board_defaults};sdkconfig.defaults")
endif()
if(WATCH_EXTRA_DEFAULTS)
    list(APPEND SDKCONFIG_DEFAULTS "${WATCH_EXTRA_DEFAULTS}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(WATCH_BOOTSTRAP_LOCK)
    idf_build_set_property(DEPENDENCIES_LOCK "${WATCH_BOOTSTRAP_LOCK}")
elseif(WATCH_DEPENDENCIES_LOCK)
    idf_build_set_property(DEPENDENCIES_LOCK "${WATCH_DEPENDENCIES_LOCK}")
endif()
# Resolve the dependency closure of main instead of building every discovered
# component. Plugin components remain explicit dependencies in the manifest.
idf_build_set_property(MINIMAL_BUILD ON)
idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/recovery/bootloader_components")
project(watch)

include(cmake/retain_app_data.cmake)
set(font_seed_dir "${PROJECT_DIR}/littlefs/system/fonts")
add_custom_target(check_init_fonts DEPENDS
    "${font_seed_dir}/watch_zh_20.wfnt"
    "${font_seed_dir}/watch_zh_28.wfnt"
)
