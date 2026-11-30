idf_component_register(SRCS "app_pipeline.c"
    INCLUDE_DIRS "include"
    REQUIRES app_dashboard app_storage
    PRIV_REQUIRES app_capture app_detect app_metrics esp_timer log)
