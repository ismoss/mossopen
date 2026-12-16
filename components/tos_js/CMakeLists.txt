idf_component_register(
    SRCS "tos_js.c"
    INCLUDE_DIRS "include"
    REQUIRES tos_ui
    PRIV_REQUIRES tos_font tos_i18n quickjs pinyin_ime tos_bt tos_pkg tos_net tos_ota tos_json tos_transfer tos_book tos_monitor fatfs heap log esp_timer
)
