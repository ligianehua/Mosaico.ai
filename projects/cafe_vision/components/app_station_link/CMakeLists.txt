idf_component_register(SRCS "app_station_link.c"
    INCLUDE_DIRS "include"
    REQUIRES app_storage
    PRIV_REQUIRES esp_http_server esp_timer log)
