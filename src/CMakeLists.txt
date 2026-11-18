idf_component_register(
    SRCS "gateway.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_adc esp_timer esp_wifi esp_netif esp_event nvs_flash esp_http_client mbedtls
)
