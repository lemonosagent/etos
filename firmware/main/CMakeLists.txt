set(watch_optional_sources services/optional_services.cpp)
if(CONFIG_WATCH_FEATURE_XIAOZHI)
    list(APPEND watch_optional_sources "services/watch_xiaozhi.cpp" "services/xiaozhi/bootstrap.cpp" "services/xiaozhi/channel.cpp")
endif()
if(CONFIG_WATCH_FEATURE_WEATHER)
    list(APPEND watch_optional_sources "services/watch_weather.cpp" "services/qweather.cpp")
endif()

idf_component_register(
    SRCS
        ${watch_optional_sources}
        "app_main.cpp"
        "cst9217_pointer.c"
        "app_index.cpp"
        "app_storage.cpp"
        "app_slots.cpp"
        "system_apps.cpp"
        "settings.cpp"
        "shell/app_launch.cpp"
        "axp2101_battery.c"
        "battery_soc.c"
        "shell/shell_home.cpp"
        "shell/boot_cover.cpp"
        "shell/clock_face.cpp"
        "shell/shell_keyboard.cpp"
        "shell/shell_panels.cpp"
        "shell/shell_loop.cpp"
        "shell/shell_sleep.cpp"
        "services/watch_services.cpp"
        "services/watch_hardware.cpp"
        "services/watch_ai.cpp"
        "services/watch_files.cpp"
        "services/app_config.cpp"
        "services/config_portal.cpp"
        "ui/runtime_ui.cpp"
        "ui/badge_player.cpp"
        "ui/graphics_psram.cpp"
        "ui/launcher_icons.cpp"
        "ui/photo_gallery.cpp"
        "ui/runtime_ui_parse.cpp"
        "ui/runtime_ui_custom.cpp"
        "ui/runtime_ui_weather.cpp"
        "ui/watch_face_expr.cpp"
        "ui/watch_font_store.cpp"
        "ui/watch_ui.cpp"
        "ui/watch_touch.cpp"
        "ui/watch_scroll_cache.cpp"
        "worker_task.cpp"
        "fonts/watch_zh_fallback_20.c"
        "fonts/watch_hero_80.c"
        "fonts/watch_split_112.c"
    INCLUDE_DIRS "." "shell" "services" "ui"
    PRIV_INCLUDE_DIRS ".."
    PRIV_REQUIRES waveshare__esp_lcd_touch_cst9217 console iphone_bridge watch_ble app_update bootloader_support esp_app_format esp_timer esp_hal_wdt esp_hw_support esp_psram spi_flash esp_wifi esp_netif esp_event nvs_flash esp_board_manager esp_codec_dev
                  joltwallet__littlefs esp_driver_gpio esp_driver_i2c esp_driver_usb_serial_jtag esp_http_client esp_http_server espressif__zlib mbedtls gen_bmgr_codes espressif__esp_new_jpeg espressif__libpng espressif__esp_lcd_co5300
    EMBED_FILES "assets/etos-boot.bin" "assets/config.html" "assets/files.html"
    EMBED_TXTFILES "assets/watch_wifi.lua"
)
# Give identically named package files distinct linker symbols.
foreach(app IN ITEMS files config photos)
    foreach(asset IN ITEMS manifest profile entry)
        if(asset STREQUAL "manifest")
            set(relative_path "manifest.json")
        elseif(asset STREQUAL "profile")
            set(relative_path "res/profile.json")
        else()
            set(relative_path "app/app.lua")
        endif()
        set(staged "${CMAKE_CURRENT_BINARY_DIR}/watch_${app}_${asset}")
        configure_file("${PROJECT_DIR}/../apps/${app}/${relative_path}" "${staged}" COPYONLY)
        target_add_binary_data(${COMPONENT_LIB} "${staged}" TEXT)
    endforeach()
endforeach()

# The software renderer runs on the display task and must finish a frame before it can sample touch again.
idf_component_get_property(watch_lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_options(${watch_lvgl_lib} PRIVATE -O2)
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,-u,watch_boot_health_descriptor"
    "-Wl,--wrap=power_manager_get_battery_state"
    "-Wl,-u,__wrap_power_manager_get_battery_state"
    "-Wl,--wrap=i2c_master_bus_add_device"
    "-Wl,--wrap=esp_lcd_touch_new_i2c_cst9217"
)
if(COMMAND littlefs_create_partition_image)
    littlefs_create_partition_image(littlefs_data "${PROJECT_DIR}/littlefs")
endif()
