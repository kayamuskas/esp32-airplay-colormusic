idf_component_register(
    SRCS "app_main.cpp" "ota_server.cpp" "diag.cpp" "mqtt_diag.cpp" "light.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES raop alac esp_wifi nvs_flash mdns esp_event fastled esp_timer esp_http_server app_update esp_app_format mqtt json
)
