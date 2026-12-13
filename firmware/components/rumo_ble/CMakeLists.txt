idf_component_register(
    SRCS "rumo_ble.c"
    INCLUDE_DIRS "include"
    REQUIRES bt nvs_flash esp_timer
)
