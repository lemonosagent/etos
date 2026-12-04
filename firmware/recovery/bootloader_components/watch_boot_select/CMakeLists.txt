idf_component_register(SRCS "select.c" PRIV_REQUIRES bootloader_support spi_flash esp_app_format WHOLE_ARCHIVE)
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${IDF_PATH}/components/bootloader_support/private_include"
    "${IDF_PATH}/components/bootloader_support/bootloader_flash/include"
    "${CMAKE_CURRENT_LIST_DIR}/../../..")
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=bootloader_utility_get_selected_boot_partition")
