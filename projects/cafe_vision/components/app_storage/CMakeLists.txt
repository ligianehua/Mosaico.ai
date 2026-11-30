idf_component_register(SRCS "app_storage.c" "avi_writer.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-mosaico-bsp
    PRIV_REQUIRES fatfs vfs spi_nand_flash_fatfs log)
