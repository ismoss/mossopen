#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
# 在仓库根运行：用设备同一份渲染层和演示代码在电脑上画三档 PNG 到 build/render/，检查刷新方式；
# 再用设备同一份包管理和 JS 运行时测应用的安装和运行（包要先用 tools/render/make_test_tpks.py 造到 build/tpk-test）。
#   python tools/render/make_test_tpks.py
#   docker run --rm -v "$PWD:/w" -w /w gcc:14 bash tools/render/run.sh
# 拼音词库和设备一样编进程序（sdcard/ime/pinyin-v1.bin），不用另外挂载。
# The pinyin lexicon is built in as on the device (sdcard/ime/pinyin-v1.bin); nothing extra to mount.
# Run from the repository root: draw the three sizes with the device's renderer and demo code into build/render/ and
# check the refresh modes; then test installing and running apps with the device's package manager and JS runtime
# (build the packages into build/tpk-test with tools/render/make_test_tpks.py first), inside a gcc container as shown.
set -euo pipefail
OUT=${OUT:-build/render}
OBJ=build/render-obj
mkdir -p "$OUT" "$OBJ" build/sdcard/TreaderOS
INC="-Icomponents/tos_i18n/include -Icomponents/tos_book/include -Icomponents/tos_pkg/include -Icomponents/tos_book -Icomponents/tos_book/vendor -Icomponents/pinyin_ime/include -Itools/render/stubs -Idrivers/epdiy/src -Idrivers/epdiy/include -Icomponents/tos_ui/include -Icomponents/tos_ui -Icomponents/tos_font/include -Icomponents/tos_mem/include -Icomponents/tos_font -Icomponents/tos_ota/include -Icomponents/e0470_page_turn/include -Imain/demo -Imain"
CFLAGS="-std=gnu11 -O1 -g -w -include tools/render/host_fs.h"
if [ "$(uname -s)" = Darwin ]; then
    python3 tools/render/embed_macos.py components/tos_font/assets/builtin.ttf builtin_ttf "$OBJ/builtin_ttf.o"
    python3 tools/render/embed_macos.py sdcard/ime/pinyin-v1.bin pinyin_v1_bin "$OBJ/pinyin_lexicon.o"
else
    CFLAGS="$CFLAGS -fno-pie -no-pie"
    (cd components/tos_font/assets && ld -r -b binary -o "../../../$OBJ/builtin_ttf.o" builtin.ttf)
    (cd sdcard/ime && ld -r -b binary -o "../../$OBJ/pinyin_lexicon.o" pinyin-v1.bin)
fi
# 拼音词库和设备一样编进程序（内置词库）。/ The pinyin lexicon is built in, as on the device.
CFLAGS="$CFLAGS -DPINYIN_IME_BUILTIN=1"
if [ "${TOS_APPS_ONLY:-0}" != 1 ]; then
gcc $CFLAGS $INC tools/render/render.c components/tos_ui/tos_ui.c components/tos_ui/tos_icons.c components/tos_ui/tos_xfer.c components/tos_ui/tos_wall.c components/tos_ui/tos_pack.c components/tos_ui/tos_canvas.c components/tos_ui/tos_tarot.c components/tos_ui/tos_frame.c components/tos_ui/tos_kbd.c components/tos_pkg/zip_reader.c \
    components/pinyin_ime/pinyin_ime.c components/tos_font/ttf_font.c components/tos_i18n/tos_i18n.c components/tos_i18n/tos_i18n_table.c \
    components/tos_book/book_source.c components/tos_book/book_txt.c components/tos_book/book_epub.c components/tos_book/book_cover_epub.c \
    components/tos_book/book_image.c tools/render/book_jpegdec_host.c components/tos_book/vendor/tjpgd.c \
    components/tos_book/html_text.c \
    components/tos_book/book_layout.c components/tos_book/gbk.c components/tos_ui/tos_read.c components/tos_ui/tos_read_marks.c components/tos_ui/vendor/qrcodegen.c \
    main/demo/tos_demo.c "$OBJ/builtin_ttf.o" "$OBJ/pinyin_lexicon.o" -lz -lm -o "$OBJ/render"
"$OBJ/render" "$OUT"

# 生僻字补字（要完整版思源宋体：TOS_FONT_FULL=<路径>）。/ Rare-character filling (needs the full Noto Serif CJK SC:
# TOS_FONT_FULL=<path>).
if [ -n "${TOS_FONT_FULL:-}" ]; then
    gcc $CFLAGS $INC tools/render/font_fallback_test.c components/tos_font/ttf_font.c "$OBJ/builtin_ttf.o" -lm -o "$OBJ/font_fallback"
    "$OBJ/font_fallback" "$OUT"
fi

# TXT 目录快路扫描和逐字扫描逐条对照（含存下的目录、追加后接着扫）。/ The fast TXT index scan checked entry for entry
# against the character scan (with the stored index and continuing after an append).
gcc $CFLAGS $INC tools/render/txt_index_test.c components/tos_book/book_source.c components/tos_book/book_txt.c     components/tos_book/book_epub.c components/tos_book/book_cover_epub.c components/tos_book/book_image.c     tools/render/book_jpegdec_host.c components/tos_book/vendor/tjpgd.c components/tos_book/html_text.c     components/tos_book/gbk.c components/tos_pkg/zip_reader.c components/tos_i18n/tos_i18n.c components/tos_i18n/tos_i18n_table.c -lz -lm -o "$OBJ/txt_index"
"$OBJ/txt_index"

# 读书排版折行：英文按词、汉字逐字。/ Book layout wrapping: English by word, Chinese per character.
gcc $CFLAGS $INC tools/render/layout_wrap_test.c components/tos_font/ttf_font.c components/tos_i18n/tos_i18n.c components/tos_i18n/tos_i18n_table.c "$OBJ/builtin_ttf.o" -lm -o "$OBJ/layout_wrap"
"$OBJ/layout_wrap"

# 阅读书签存储：存、读、删、按书隔离、容量上限。/ Reading bookmark storage: save, load, delete, per-book isolation, cap.
gcc $CFLAGS $INC tools/render/bookmark_test.c components/tos_ui/tos_read_marks.c -o "$OBJ/bookmark_test"
"$OBJ/bookmark_test"

fi

# 应用：设备同一份包管理、QuickJS 和 tos_js。/ Apps with the device's own package manager, QuickJS and tos_js.
gcc $CFLAGS -DTOS_APPS_RUNNER -DTOS_HOST_LOG $INC -Icomponents/tos_js/include -Icomponents/tos_bt/include -Icomponents/quickjs/include \
    -Icomponents/tos_pkg/include -Icomponents/tos_pkg -Icomponents/tos_json/include -Icomponents/tos_net/include -Icomponents/tos_transfer/include \
    tools/render/apps.c tools/render/render.c components/tos_js/tos_js.c components/tos_pkg/tos_pkg.c \
    components/tos_pkg/zip_reader.c components/tos_pkg/sha256.c components/tos_ui/tos_ui.c components/tos_ui/tos_icons.c components/tos_ui/tos_xfer.c components/tos_ui/tos_wall.c components/tos_ui/tos_pack.c components/tos_ui/tos_canvas.c components/tos_ui/tos_tarot.c components/tos_ui/tos_frame.c components/tos_ui/tos_kbd.c \
    components/pinyin_ime/pinyin_ime.c components/tos_bt/tos_bt.c components/tos_i18n/tos_i18n.c components/tos_i18n/tos_i18n_table.c \
    components/tos_book/book_source.c components/tos_book/book_txt.c components/tos_book/book_epub.c components/tos_book/book_cover_epub.c \
    components/tos_book/book_image.c tools/render/book_jpegdec_host.c components/tos_book/vendor/tjpgd.c \
    components/tos_book/html_text.c \
    components/tos_book/book_layout.c components/tos_book/gbk.c components/tos_ui/tos_read.c components/tos_ui/tos_read_marks.c components/tos_ui/vendor/qrcodegen.c \
    components/tos_json/tos_json.c components/tos_net/tos_time.c tools/render/net_stub.c tools/render/transfer_stub.c tools/render/page_turn_stub.c components/tos_transfer/transfer_rules.c \
    components/tos_font/ttf_font.c components/quickjs/quickjs-amalgam.c \
    "$OBJ/builtin_ttf.o" "$OBJ/pinyin_lexicon.o" -lz -lm -lpthread -o "$OBJ/apps"
"$OBJ/apps" "$OUT"
