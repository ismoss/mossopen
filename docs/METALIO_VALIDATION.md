# Metalio E-Ink4-Plus 验证与复现

更新日期：2026-12-04。参考硬件：Metalio E-Ink4-Plus V1.4 / ESP32-S31NRV16，16 MB Flash 与 16 MB PSRAM。
本板和小纸 Pico 用同一个版本号一起发布，网页刷机可选；下文“后续实物验收”里的项目仍待确认。

## 已实现与故障恢复

- 原生 ESP-IDF 6.1、EPDiy S31、LEDC 冷暖前光、PCF8563 UTC 时钟及 SC7A20H 拿起唤醒。
- 先恢复 P14，等待 80 ms，再恢复 P5，等待 80 ms，之后才访问 SD/TPS；休眠按反向顺序切断外围供电。
- 屏幕输出前检查 PWR_GOOD 和 TPS 轨压，失败帧不提交参考帧。断电确认失败仍禁止输出，但后续刷新会重试，
  不永久锁住屏幕。首次屏幕上电失败不退出 UI，保留电源键处理。
- 内部辅助任务或 48 KB PSRAM 界面任务分配失败时重启，避免在 8 KB 主任务栈上运行界面。
- 浅睡准备失败、I2C 失败或共享 IRQ 卡低时保持锁屏；退回有延时的电源键轮询，只接受新的消抖短按。
- 深睡保留 P06/P07、P10/P11、P15/P16/P17 为输入，避免高电平输出与接地按键争用；外围掉电后读两端口确认中断。
  TCA9555 没有逐引脚中断屏蔽，深睡时音量/状态输入变化也可能唤醒，不能保证只有电源键能唤醒。
- 按键空闲等待中断，在消抖、按住、读失败或共享 IRQ 卡低时轮询；恢复时通知按键任务重新采样，
  其他端口读取也记录按键电平，避免清中断导致漏键。
- 设置文件宽松读取：手改坏了、带 BOM 或超出 4096 字节时照样逐项读，保存时先把原文件备份成 `config.json.bak`；只有读卡出错才拒绝编辑。前光三项要整份文件合规才认，不然按关灯处理。
  非预设前光百分比仍显示实际值，档位选中最近预设，显示时不修改设置。

## 此前实物调试结果

下列结果来自本 PR 前期固件的实物测试；本轮审查修正的故障分支由主机回归覆盖，不等同于全部重新实测。

| 项目 | 证据与范围 |
| --- | --- |
| 桌面、触摸 | 用户确认桌面正常、触摸准确 |
| 前光 | 用户确认 10%/100%、冷暖两端、锁屏熄灭及唤醒恢复正常；未做光度测量 |
| RTC | 手动校时/读回、离线深睡与重启走时对照正常；未测长期漂移及完全断电保持 |
| 拿起唤醒 | 用户确认静置不误醒、拿起能唤醒 |
| 浅睡、深睡、关机 | 用户确认恢复桌面、时间和前光正常；串口记录了深睡及上电复位原因 |
| 文字 | 静态字体字重合成及灰色文字量化修复后，用户确认主文字和小字清楚、没有挤字 |
| Wi-Fi | 保存密码的 AES-GCM DMA 断言已复现并定位；改用片内栈后保存成功、取得 IP、连续网络请求超过 4 分钟无重启 |

实机曾发现两项芯片兼容问题：S31 picolibc 的 `fflush(NULL)` 崩溃，因此休眠不再调用它；
PCF8563 未定义位会读为 1，因此日历读取/写后校验只比较有效字段，仍拒绝 VL、STOP、TEST、century 和无效日历。
Wi-Fi 加密格式保持 AES-256-GCM，只有执行栈改变；密码不进入日志或 JS。

## 可复现检查

使用已安装的 ESP-IDF 6.1 环境；构建工具按板型生成独立配置与目录：

```sh
python tools/build_board.py metalio-e-ink4-plus build
python tools/build_board.py read-pico build
python3 tools/board_tests/run.py
python3 tools/font_tests/run.py
python3 tools/wifi_tests/run.py
node tools/board_tests/test_launcher.js
python3 tools/check_apps.py
python3 tools/render/make_test_tpks.py
bash tools/render/run.sh
```

主机测试编译生产驱动/状态机，以 I2C、LEDC、任务调度及硬件密码库替身注入失败；
覆盖前光上限、输入、配置、显示参考帧、屏幕重试、深睡输入方向、RTC、浅睡失败锁屏及启动分配失败。
它们不能证明真实电气波形、休眠电流或光学效果。渲染测试支持 macOS 系统 C 编译器；Linux 环境见 [BUILD.md](BUILD.md)。

## 全量包与刷写

首次从其他固件迁移会改变分区布局。先备份完整 16 MB Flash 和 SD 文件，不执行整片擦除。
全量包与官方布局一致：**文件从 0x0 开始，写入 0x0**；S31 引导程序位于文件内 0x2000，前 8 KB 为 0xFF。
0x9000～0x10000 的空白段会清掉旧 NVS/启动记录/校准数据。

从仓库根目录复现与 CI 一致的全量合成（输出文件名不影响布局）：

```sh
python -m esptool --chip esp32s31 merge-bin -o metalio-full.bin \
  --target-offset 0x0 --flash-mode keep --flash-freq keep --flash-size 16MB \
  0x2000 build-metalio-e-ink4-plus/bootloader/bootloader.bin \
  0x8000 build-metalio-e-ink4-plus/partition_table/partition-table.bin \
  0x10000 build-metalio-e-ink4-plus/ota_data_initial.bin \
  0x20000 build-metalio-e-ink4-plus/TreaderOS.bin
python -m esptool --chip esp32s31 image-info build-metalio-e-ink4-plus/TreaderOS.bin
python -m esptool --chip esp32s31 -p COMx read-flash 0 0x1000000 metalio-backup.bin
python -m esptool --chip esp32s31 -p COMx write-flash 0x0 metalio-full.bin
```

将 `COMx` 换成实际串口。发布的文件名为 `treaderos-metalio-e-ink4-plus-<版本>-full.bin`，同样写到 0x0。
仅已安装本仓库分区布局后，应用升级包才写到 `ota_0`（0x20000，双槽分区表）；不可写到 CrossMux 的旧应用槽 0x220000。Metalio 上的双槽布局尚未真机验证。
完整安装与恢复步骤见 [板级说明](../boards/metalio-e-ink4-plus/README.md)。

## 后续实物验收

- 本轮屏幕故障恢复、长按/卡低 IRQ 下保锁、深睡输入方向的电气检查及深睡额外唤醒行为。
- Wi-Fi 断开重连、文件传输、SD 大文件和错误恢复；TXT/EPUB 阅读进度、音量翻页与盖板键。
- 像素/灰阶/细线、刷新残影、VCOM 出厂值读取（当前沿用默认 1200 mV）。
- 电量/充电、浅睡与深睡电流、长待机和续航、RTC 长期漂移与完全断电保持。
- 仓库原有的在途下载退出与深睡卸载 SD 之间尚无完整同步屏障，不能据此宣称并发下载/休眠已通过。

参考：[Metalio 官方附件仓库](https://github.com/CloudZao/Metalio-E-INK4-Plus)、
[TCA9555 数据手册](https://www.ti.com/lit/ds/symlink/tca9555.pdf)、
[TPS65185 数据手册](https://www.ti.com/lit/ds/symlink/tps65185.pdf)、
[PCF8563 数据手册](https://www.nxp.com/docs/en/data-sheet/PCF8563.pdf)。
