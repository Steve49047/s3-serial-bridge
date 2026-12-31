idf_component_register(
    SRCS "main.c" "uart_bridge.c" "wifi_mgr.c" "http_api.c" "filter.c" "mdns_adv.c" "frame.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_http_server nvs_flash driver esp_timer esp_netif esp_event mdns
)
