idf_component_register(SRCS "main.c"
    PRIV_REQUIRES app_config app_display app_dashboard app_network app_pipeline app_station_link
        app_storage app_usb_export esp_iris esp_mosaico_app_recovery esp_mosaico_gsp_bundle
        esp_mosaico_gsp_iris mbedtls nvs_flash log)
