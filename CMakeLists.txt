cmake_minimum_required(VERSION 3.16)

set(PROJECT_VER "0.0.45")

# 板型：idf.py -DBOARD=<板型>（boards/ 下的目录名），或环境变量 TREADEROS_BOARD；都没给时是 read-pico，
# 照旧 idf.py build 编出来的还是小纸 Pico。用 tools/build_board.py 每块板各用一个构建目录。
# Board: idf.py -DBOARD=<board> (a directory under boards/) or the TREADEROS_BOARD environment variable; with neither
# it is read-pico, so a plain idf.py build still builds Read Pico. tools/build_board.py gives each board its own
# build directory.
if(NOT DEFINED BOARD)
    if(DEFINED ENV{TREADEROS_BOARD})
        set(BOARD $ENV{TREADEROS_BOARD})
    else()
        set(BOARD read-pico)
    endif()
endif()
set(BOARD_DIR "${CMAKE_CURRENT_LIST_DIR}/boards/${BOARD}")
if(NOT EXISTS "${BOARD_DIR}/board.cmake")
    message(FATAL_ERROR "unknown board '${BOARD}': no boards/${BOARD}/board.cmake")
endif()
# board.cmake 给出 BOARD_TARGET（目标芯片）。/ board.cmake sets BOARD_TARGET (the chip).
include("${BOARD_DIR}/board.cmake")
set(IDF_TARGET ${BOARD_TARGET})

# 组件：系统在 components/（自动找到），芯片驱动在 drivers/，板子自己的在 boards/<板型>/components/。只编 main 用到的
# 组件，drivers/ 里这块板没用的驱动不进固件。/ Components: the system in components/ (found automatically), chip
# drivers in drivers/, the board's own in boards/<board>/components/. Only what main needs is built, so drivers this
# board does not use stay out of the firmware.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/drivers" "${BOARD_DIR}/components")
set(COMPONENTS main)

# 配置：共用的 sdkconfig.defaults 加上板子的。/ Configuration: the shared sdkconfig.defaults plus the board's.
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults" "${BOARD_DIR}/sdkconfig.defaults")
# 蓝牙：board.cmake 的 BOARD_BT 是 none（没有）、ble（只有 BLE）或 dual（经典蓝牙加 BLE），不写就是 none。不是 none 时
# 加上 sdkconfig.bt-<BOARD_BT>（打开对应的协议栈）。/ Bluetooth: BOARD_BT in board.cmake is none, ble (BLE only) or dual
# (Classic plus BLE), none when unset. When it is not none, sdkconfig.bt-<BOARD_BT> is added (turning that stack on).
if(NOT DEFINED BOARD_BT)
    set(BOARD_BT none)
endif()
if(NOT BOARD_BT MATCHES "^(none|ble|dual)$")
    message(FATAL_ERROR "board '${BOARD}': BOARD_BT is '${BOARD_BT}', expected none, ble or dual")
endif()
if(NOT BOARD_BT STREQUAL "none")
    if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.bt-${BOARD_BT}")
        message(FATAL_ERROR "board '${BOARD}': BOARD_BT=${BOARD_BT} needs sdkconfig.bt-${BOARD_BT}")
    endif()
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.bt-${BOARD_BT}")
    # 只编 main 用到的组件时 bt 的配置项不会出现，要先把它列进来。/ With only main's components built, bt's options
    # never appear, so list it up front.
    list(APPEND COMPONENTS bt)
endif()
# PSRAM 诊断版再加上堆追踪的配置（main/heap_diag.h）。/ PSRAM diagnostic builds add the heap tracing settings
# (main/heap_diag.h).
if(TOS_HEAP_DIAG)
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.heapdiag")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# 组件在早期展开依赖时看不到上面的普通变量，蓝牙类型经构建属性交给 tos_bt。/ Components cannot see the plain variables
# above while their requirements expand early, so the Bluetooth kind reaches tos_bt as a build property.
idf_build_set_property(TOS_BOARD_BT ${BOARD_BT})
# 板子自己的文字抗锯齿伽马（board.cmake 的 BOARD_TTF_COVER_GAMMA，见 ttf_font.h）。/ The board's own text antialiasing
# gamma (BOARD_TTF_COVER_GAMMA in board.cmake; see ttf_font.h).
if(DEFINED BOARD_TTF_COVER_GAMMA)
    idf_build_set_property(COMPILE_DEFINITIONS "TTF_COVER_GAMMA=${BOARD_TTF_COVER_GAMMA}" APPEND)
endif()
# 板子自己的高压轨空闲保持时间（board.cmake 的 BOARD_RAILS_IDLE_MS，见 main/display.c）。/ The board's own rail idle
# hold time (BOARD_RAILS_IDLE_MS in board.cmake; see main/display.c).
if(DEFINED BOARD_RAILS_IDLE_MS)
    idf_build_set_property(COMPILE_DEFINITIONS "BOARD_RAILS_IDLE_MS=${BOARD_RAILS_IDLE_MS}" APPEND)
endif()
# 板子自己的 GC16 升级间隔（board.cmake 的 BOARD_GC16_EVERY，见 main/app_config.h）。/ The board's own GC16 promotion
# interval (BOARD_GC16_EVERY in board.cmake; see main/app_config.h).
if(DEFINED BOARD_GC16_EVERY)
    idf_build_set_property(COMPILE_DEFINITIONS "BOARD_GC16_EVERY=${BOARD_GC16_EVERY}" APPEND)
endif()
project(TreaderOS)
