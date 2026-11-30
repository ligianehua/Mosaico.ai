idf_component_register(SRCS "app_detect.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES human_face_detect esp-dl esp_timer log)
