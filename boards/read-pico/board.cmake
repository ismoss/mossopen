# 小纸 Pico：ESP32-S3。用到的驱动由 components/board/CMakeLists.txt 的 PRIV_REQUIRES 列出。
# Read Pico: ESP32-S3. The drivers it uses are listed in PRIV_REQUIRES of components/board/CMakeLists.txt.
set(BOARD_TARGET esp32s3)
set(BOARD_DISPLAY_NAME "小纸 Pico")
set(BOARD_RELEASED 1)
# 内置字体：双槽 OTA 下使用精简 UI 字体（~600KB），全量字体由 SD 卡加载
set(BOARD_BUILTIN_FONT builtin-ui.ttf)
# 蓝牙：芯片只有 BLE，用 NimBLE。/ Bluetooth: the chip has BLE only, on NimBLE.
set(BOARD_BT ble)
