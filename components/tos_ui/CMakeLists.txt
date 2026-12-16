idf_component_register(
    SRCS "tos_ui.c" "tos_kbd.c" "tos_read.c" "tos_read_marks.c" "tos_icons.c" "tos_xfer.c" "tos_wall.c" "tos_pack.c" "tos_canvas.c" "tos_tarot.c" "tos_frame.c" "vendor/qrcodegen.c"
    INCLUDE_DIRS "include"
    REQUIRES epdiy
    PRIV_REQUIRES tos_i18n tos_mem tos_font tos_book tos_pkg pinyin_ime heap log esp_hw_support e0470_page_turn
)
