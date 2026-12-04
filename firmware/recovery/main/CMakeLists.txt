idf_component_register(SRCS "recovery.c" "screen.c"
    PRIV_INCLUDE_DIRS "../.."
    PRIV_REQUIRES app_update bootloader_support esp_partition esp_driver_usb_serial_jtag
                  esp_driver_spi esp_driver_i2c esp_lcd esp_timer mbedtls nvs_flash joltwallet__littlefs)
