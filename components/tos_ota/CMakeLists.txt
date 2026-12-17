idf_component_register(
    SRCS "tos_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES app_update esp_http_client mbedtls esp-tls tos_board tos_i18n tos_json tos_net tos_pkg
)
