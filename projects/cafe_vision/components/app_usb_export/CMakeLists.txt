if(CONFIG_CAFE_VISION_USB_EXPORT)
    set(srcs "app_usb_export.c" "nand_blockdev.c")
else()
    set(srcs)
endif()
idf_component_register(SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp-mosaico-bsp esp_tinyusb spi_nand_flash esp_blockdev log)
