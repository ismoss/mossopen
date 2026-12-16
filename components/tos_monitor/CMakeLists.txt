idf_component_register(
    SRCS "tos_monitor.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common tos_board
    PRIV_REQUIRES esp_http_server esp_timer esp_netif esp_wifi heap freertos tos_net
)
