idf_component_register(
    SRCS
        "tos_main.c"
        "display.c"
        "app_touch.c"
        "tos_fonts.c"
        "tos_crash.c"
        "heap_diag.c"
        "lock_pin.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES
        "apps/launcher.js"
    EMBED_FILES
        "assets/splash.png"
    REQUIRES
        tos_js
        tos_i18n
        tos_mem
        tos_net
        tos_pkg
        tos_ui
        tos_transfer
        tos_monitor
        tos_book
        tos_font
        tos_board
        tos_bt
        e0470_page_turn
        board
        epdiy
        app_update
        esp_app_format
        esp_hw_support
        esp_timer
        esp_driver_gpio
        heap
        esp_psram
        nvs_flash
        pinyin_ime
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE TOS_BOARD_NAME="${BOARD_DISPLAY_NAME}" TOS_BOARD_RELEASED=${BOARD_RELEASED})
# 崩溃记录要记下崩溃位置：包一层系统的异常处理（见 tos_crash.c）。/ crash.log records where a crash happened: wrap the
# system panic handler (see tos_crash.c).
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
# PSRAM 诊断版（-DTOS_HEAP_DIAG=1）：见 heap_diag.h。/ PSRAM diagnostic build (-DTOS_HEAP_DIAG=1): see heap_diag.h.
if(TOS_HEAP_DIAG)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TOS_HEAP_DIAG=1)
endif()

# 桌面字节码：电脑上有 C 编译器就用固件里同一份 QuickJS 把 apps/launcher.js 预编译好嵌进固件（tools/qjs_bytecode.c），
# 设备开机直接从 flash 载入；没有就照旧只嵌源码、开机后现场编译。CI 上必须有（发布的固件都带字节码）。
# Launcher bytecode: with a host C compiler, apps/launcher.js is precompiled with the firmware's own QuickJS and
# embedded (tools/qjs_bytecode.c), so the device loads it from flash at boot; without one only the source is embedded
# and compiled on the device as before. CI must have one (every released firmware carries the bytecode).
find_program(TOS_HOST_CC NAMES cc gcc clang NO_CMAKE_FIND_ROOT_PATH)
if(TOS_HOST_CC)
    set(qjs_dir "${CMAKE_CURRENT_LIST_DIR}/../components/quickjs")
    set(qjs_tool "${CMAKE_CURRENT_BINARY_DIR}/qjs_bytecode${CMAKE_HOST_EXECUTABLE_SUFFIX}")
    set(launcher_bc "${CMAKE_CURRENT_BINARY_DIR}/launcher.bc")
    add_custom_command(OUTPUT "${qjs_tool}"
        COMMAND "${TOS_HOST_CC}" -O1 -w -I "${qjs_dir}/include" -o "${qjs_tool}"
                "${CMAKE_CURRENT_LIST_DIR}/../tools/qjs_bytecode.c" "${qjs_dir}/quickjs-amalgam.c" -lm -lpthread
        DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../tools/qjs_bytecode.c" "${qjs_dir}/quickjs-amalgam.c"
        COMMENT "Building qjs_bytecode on the host"
        VERBATIM)
    add_custom_command(OUTPUT "${launcher_bc}"
        COMMAND "${qjs_tool}" "${CMAKE_CURRENT_LIST_DIR}/apps/launcher.js" "${launcher_bc}" os.launcher
        DEPENDS "${qjs_tool}" "${CMAKE_CURRENT_LIST_DIR}/apps/launcher.js"
        COMMENT "Precompiling the launcher bytecode"
        VERBATIM)
    add_custom_target(tos_launcher_bc DEPENDS "${launcher_bc}")
    target_add_binary_data(${COMPONENT_LIB} "${launcher_bc}" BINARY DEPENDS tos_launcher_bc)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TOS_LAUNCHER_BC=1)
elseif(DEFINED ENV{CI})
    message(FATAL_ERROR "No host C compiler: the launcher bytecode cannot be precompiled")
else()
    message(STATUS "No host C compiler: the launcher is compiled on the device at boot")
endif()
