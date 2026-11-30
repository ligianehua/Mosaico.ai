idf_component_register(SRCS "app_capture.c"
    INCLUDE_DIRS "include"
    REQUIRES mosaico_module_camera esp_driver_jpeg esp_driver_ppa
    PRIV_REQUIRES esp_mm log)
