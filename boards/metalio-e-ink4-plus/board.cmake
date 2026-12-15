# Metalio E-Ink4-Plus：ESP32-S31。用到的驱动由 components/board/CMakeLists.txt 的 PRIV_REQUIRES 列出。
# Metalio E-Ink4-Plus: ESP32-S31. The drivers it uses are listed in PRIV_REQUIRES of components/board/CMakeLists.txt.
set(BOARD_TARGET esp32s31)
set(BOARD_DISPLAY_NAME "Metalio E-Ink4-Plus")
set(BOARD_RELEASED 1)
# 内置字体：双槽 OTA 下两个程序槽各 7 MB，完整中日韩字体（约 5.2 MB）加上程序本身就超了，所以和小纸 Pico 一样用精简
# UI 字体（约 0.6 MB），完整字体放 TF 卡 fonts/ 里按需加载。/ Built-in font: with dual-slot OTA the two app slots are 7 MB
# each, which the full CJK font (~5.2 MB) plus the program overflows, so use the small UI font (~0.6 MB) as on Read Pico
# and load the full font from fonts/ on the TF card.
set(BOARD_BUILTIN_FONT builtin-ui.ttf)
# 蓝牙：芯片有经典蓝牙和 BLE；先用和小纸 Pico 同一套 BLE（NimBLE），经典蓝牙等实机核对后再改成 dual。/ Bluetooth:
# the chip has Classic and BLE; it uses the same BLE stack (NimBLE) as Read Pico for now and becomes dual once Classic
# is checked on the device.
set(BOARD_BT ble)
# 文字抗锯齿的伽马不设，和小纸 Pico 一样用 0.6：0.8 留下的浅灰字边多，翻页时最容易残留成残影（0.0.31～0.0.34 用 0.8）。
# 想要完全没有灰边，设置 › 显示 › 文字平滑可以关掉。/ Text antialiasing gamma is unset, so 0.6 as on Read Pico: 0.8 left
# more light-gray glyph edges, the part most prone to ghosting on page turns (0.8 in 0.0.31-0.0.34). Settings ›
# Display › Smooth text turns gray edges off entirely.
# 高压轨空闲多久断电（毫秒）：用户反馈画面静置后发灰发黑；官方固件和 FreeInk 每次刷完就断，这里也是 0（刷完马上断）。
# 不写就是 8000（小纸 Pico，和小纸官方固件一样）。/ How long the rails stay up when idle (ms): users saw still images
# drift gray; the stock firmware and FreeInk power down after every update, so 0 here too (off right after). Unset
# means 8000 (Read Pico, as its vendor firmware).
set(BOARD_RAILS_IDLE_MS 0)
# 差分刷连续多少次后升一次整屏 GC16：Metalio 官方固件是 15。不写就是 14（小纸，和小纸官方固件一样）。/ Soft updates
# before one is promoted to a full GC16: 15 in the Metalio vendor firmware. Unset means 14 (Read Pico, as its vendor
# firmware).
set(BOARD_GC16_EVERY 15)
