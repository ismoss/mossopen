# Metalio E-Ink4-Plus

[Metalio E-Ink4-Plus](https://github.com/CloudZao/Metalio-E-INK4-Plus)：ESP32-S31，和小纸 Pico 同尺寸的 4.7 寸屏（684×1216）。

**状态：和小纸 Pico 用同一个版本号一起发布**（文件名 `treaderos-metalio-e-ink4-plus-<版本>-full.bin` / `-upgrade.bin`），网页刷机里选“Metalio E-Ink4-Plus”。桌面、触摸、前光、RTC、拿起唤醒及睡眠/开关机已在实物上确认，其余项目仍在验收，见文末。

本轮实现、主机回归和测试包校验见 [验证记录](../../docs/METALIO_VALIDATION.md)。

2026-12-04 字体修复：静态 TTF 的“文字深浅”现在补足抗锯齿笔画，字宽测量与绘制同步；
同时修正灰色小字混合后的灰阶取位错误。用户已确认正常界面主文字和设置说明均清楚。

Status: published together with Read Pico under one version (`treaderos-metalio-e-ink4-plus-<version>-full.bin` /
`-upgrade.bin`); pick "Metalio E-Ink4-Plus" in the web flasher. Desktop, touch, frontlight, RTC, pickup wake, sleep and
power cycling are confirmed on hardware; the rest is still being checked, listed at the end.

| 部件 / Part | 芯片 / Chip | 组件 / Component |
| --- | --- | --- |
| 主控 / SoC | ESP32-S31，16 MB flash，16 MB 八线 PSRAM / octal PSRAM，CPU 320 MHz | `board.cmake`、`sdkconfig.defaults` |
| 墨水屏 / Panel | E0470A14-AF，1216×684，8 位总线 / 8-bit bus，20 MHz | `drivers/epdiy`（S31 路径 / S31 path）、`drivers/e0470_epaper_waveform` |
| 屏幕电源 / Panel power | TPS65185（控制脚在 TCA9555 上 / control pins on the TCA9555） | `drivers/tps65185` |
| 触摸 / Touch | FT6336U；边框三个虚拟键在触摸 y≈1600 / three bezel keys at touch y about 1600 | `drivers/ft6336u` |
| IO 扩展 / IO expander | TCA9555（0x20，中断接 GPIO2 / interrupt on GPIO2） | `drivers/fca9555` |
| 电量计 / Fuel gauge | BQ27220 | `drivers/bq27220` |
| 充电 / Charger | CX25601N（只读状态 / status read only） | `drivers/cx25601n` |
| 加速度计 / Accelerometer | SC7A20H（浅睡可选拿起唤醒 / optional light-sleep pickup wake） | `drivers/sc7a20h` |
| 前光 / Frontlight | GPIO6/7 冷暖双色，20 kHz PWM，物理总占空比上限 10% | `drivers/frontlight_pwm` |
| 时钟 / RTC | PCF8563，0x51，UTC，2000..2099 | `drivers/pcf8563` |
| 声音 / Sound | 外置音频模块、NS4150 功放；UART1 + I2S0 从机 | `components/board/metalio_audio.c`、`metalio_sound.c` |
| TF 卡 / TF card | SDMMC 1 线 / 1-bit，20 MHz | ESP-IDF |

板级实现在 `components/board/board.c`。按键：边框三个虚拟键按位置对应 返回 / 主页 / 最近（和小纸 Pico 屏下三键一样）；
音量键在阅读和看图时翻页（音量- 下一页，音量+ 上一页）；电源键短按锁屏。

2026-12-03 增量：补齐前光、RTC、浅睡拿起唤醒，以及刷新后撤驱动、失败帧不提交参考帧、
按键消抖和睡眠期间共享中断的独占读取。**已通过主机检查及固件编译，专属外设正在逐项实机验收。**
本次参考硬件为 CrossMux 已验证的 V1.4；其他版本先核对引脚与中断接法。

实机启动补齐了 P14 → 等待 80 ms → P5 → 等待 80 ms 的外围供电恢复；深睡按相反顺序切断。
缺少 P14 时本机 TPS65185 不应答。睡眠路径不使用当前 S31 picolibc 会空指针崩溃的 `fflush(NULL)`；
文件仍由各自的应用/服务负责刷新与关闭，浅睡保留 SD 供电，深睡另卸载 SD。

- 设置 › 显示 › 前光：开关、亮度、冷暖；仅支持的板型显示。默认关闭，偏好存于 TF 卡配置。
  桌面底栏 Wi-Fi 后面有前光开关（灯泡空心是关、实心是开），亮度为 0 时开灯先调到 25%。
  浅睡临时熄灭，唤醒恢复；深睡/关机熄灭，开机按保存的偏好恢复。
- PCF8563 开机只读，不自动写日历；无效日期、VL、STOP、测试模式不用于校时。
  网络/手动可信校时使用 UTC 写入并读回核对，不改报警/定时器寄存器。
- 设置 › 睡眠与锁屏 › 抬起唤醒：默认关闭，仅浅睡有效。SC7A20H 的开漏低有效 INT1 与 TCA INT
  共用 GPIO2，运动源与电源键分别判断；音量键不解锁，共线卡低会退出睡眠准备。
- “关于”显示设备名；本板更新页不提供小纸 Pico 的网页升级入口，继续使用对应的测试包。

阅读、电量、前光、RTC 与睡眠的实际效果均需按下文逐项验收，编译通过不代表功耗或续航已测定。

## 声音输出 / Sound output

原生声音驱动接入既有 `os.sound` 与“设置 › 声音”，支持提示音、音序、触摸音及低/中/高三档音量。
最多拷贝 64 个音符，每个最长 2000 ms；0 Hz 为休止，频率必须小于 8000 Hz。接收后在片内栈后台任务播放，
新音序替换旧音序，停止和休眠取消尚未开始的任务。音频失败不阻止桌面启动。

引脚与协议依据 [Plus 官方配置](https://github.com/CloudZao/Metalio-E-INK4-Plus/blob/2742932aa324ee3b08280068e1be2b961400969e/main/boards/metalio-e-ink4-plus/config.h)
和[官方音频协议](https://github.com/CloudZao/Metalio-E-INK4-Plus/blob/2742932aa324ee3b08280068e1be2b961400969e/docs/ble_chip-audio-protocol.md)：
UART1 TX39/RX38，115200 8N1；发送 `AT+RX=2` 后等 700 ms，再发送 `AT+MODE=1`，必须收到完整 `SET MODE 1`。
I2S0 是 16 kHz、Philips 32 位立体声从机，BCLK42/WS43/DOUT44，左右槽输出相同 PCM；首轮只申请 TX，不开放录音。
开机只配置 UART、关闭功放并创建片内栈任务，模块等待、握手和只读 VCOM 查询均在后台串行完成；
确认模式前 `os.sound.available()` 为假，不阻塞桌面启动。普通 `sound.stop()` 只取消播放，不会重启初始化；
只有挂起/恢复失败取消初始化。首次模式失败后后台延迟三秒再尝试一次，仍失败则等待下一次唤醒重试。I2S 在播放任务中按需申请，
冷启动先在功放关闭时写入 40 ms 静音，缺少外部时钟时有界失败。

功放只操作 TCA P0.4，成功播放后保留 PA/I2S 三秒，连续点击跳过冷启动等待；到期、停止、取消和错误时关闭并释放。
单次写入错误在静音/释放成功后允许重试，连续三次错误或无法清理时暂停声音，浅睡恢复时可重试初始化。
休眠前取消队列并有界等待后台操作；清理成功后 I2S/RX 置为无上下拉输入，UART TX 输入上拉以保持模块接收端空闲，
浅睡唤醒恢复 UART 引脚。强制静音也失败时记 error，深睡/关机仍继续外围断电。
声音清理失败时尽力强制关闭功放；确认静音后允许尝试浅睡，深睡/关机继续外围断电，不由声音错误阻止。
网络排空和 SD 安全屏障仍是断电的硬条件。音频不单独切断共享 P1.4，也不发送尚未验证的模块低功耗/复位命令。
功放从关闭状态启动时，先保持 300 ms 静音再输出音符；这段等待也可取消，避免短音在模拟功放就绪前结束。
模块低功耗、录音、蓝牙配对及耳机路由不在本轮范围，待机电流仍需仪器测量。

协议、PCM、取消和并发回归已覆盖；音序与睡眠的完整实物验收仍未完成，测试中有一次未定位的深睡看门狗复位。

The board implementation is `components/board/board.c`. Keys: the three bezel keys map by position to back / home /
recent (as Read Pico's three keys below the panel); the volume keys turn pages while reading or viewing pictures
(Volume- next, Volume+ previous); a short press of the power key locks.

波形表和小纸 Pico 的 E0470 完全相同（逐字节对比过 GC16、GL16、DU 和两张 8 级灰表），直接共用。

The waveform tables are identical to Read Pico's E0470 ones (GC16, GL16, DU and both 8-level gray tables compared
byte by byte), so they are shared.

## 引脚和来源 / Pins and sources

引脚、TPS65185 上电顺序、电池曲线照 Metalio 官方固件（MIT）`main/boards/metalio-e-ink4-plus/config.h` 和
Free-Ink SDK 的 `BoardConfig`、`MetalioPlusEpd`；TF 卡 1 线 20 MHz、CPU 320 MHz、引导程序在 0x2000 照 CrossMux 的
实机记录（`docs/engineering/metalio-eink4-plus.md`）。

Pins, the TPS65185 power-up order and the battery curve follow the Metalio stock firmware (MIT) and the Free-Ink
SDK's MetalioPlusBoard; the 1-bit 20 MHz TF card, 320 MHz CPU and the bootloader at 0x2000 follow CrossMux's
hardware notes.

## 第一次安装 / First install

**从 CrossMux/ThingsOS 迁移注意：本仓库双槽分区后主程序在 `ota_0`（0x20000），CrossMux 应用槽是 0x220000，分区布局不同。
只有已安装本仓库分区布局后才能使用 `upgrade.bin`，不能直接写到旧应用槽。**

全量包（`-full.bin`）和官方固件一样**从 0x0 开始、写到 0x0**。S31 的引导程序在 0x2000（不是 S3 的 0x0），包里前 8 KB
（0x0～0x1FFF）是 0xFF，引导程序在包里 0x2000 处，所以要整个写到 0x0，写到别的地址起不来。0x9000～0x10000 在包里也是
空白，写进去就清掉原厂留在那里的 NVS、启动记录和校准数据——TreaderOS 的 NVS 占整段，系统不会自己擦 NVS。**不要整片
擦除。** 先完整备份 16 MB flash（原厂分区表不同，只有这份备份能恢复）：

Like the stock firmware, the full image (`-full.bin`) **starts at 0x0 and is written to 0x0**. The S31 bootloader
lives at 0x2000 (not 0x0 as on the S3); the first 8 KB of the image (0x0-0x1FFF) are 0xFF and the bootloader sits at
0x2000 inside it, so write the whole file to 0x0: at any other address the device will not boot. 0x9000-0x10000 is
blank in the image too, clearing the stock NVS, boot record and calibration left there, since TreaderOS's NVS spans
that whole range and the system never erases NVS itself. **Do not erase the whole chip.** Back up the whole 16 MB flash
first (the stock partition table differs and only this backup restores it):

```
python -m esptool --chip esp32s31 -p COMx read-flash 0 0x1000000 metalio-backup.bin
python -m esptool --chip esp32s31 -p COMx write-flash 0x0 treaderos-metalio-e-ink4-plus-<版本>-full.bin
```

网页刷机做的是同样的事：先点“先备份整片”，再选“完整安装”并勾“擦除设备”（从 0x0 写入整个全量包，不整片擦除）。
之后只换程序：`write-flash 0x20000 …-upgrade.bin`，或网页刷机选“升级”。恢复原厂：按住 BOOT 进下载模式，把备份从 0x0 整个写回。

The web flasher does the same: Back up first, then Full install with Erase the device ticked (the whole full image
from 0x0, no whole-chip erase). Later app-only updates: `write-flash 0x20000 …-upgrade.bin`, or Upgrade in the web
flasher. To restore the stock firmware, hold BOOT for
download mode and write the backup back from 0x0.

## 实物上要确认 / To check on hardware

- 声音：启用提示音、三档音量、8 ms 触摸音、音序/休止/替换/停止、重复锁屏恢复，以及联网/读卡/刷屏时的稳定性。
- 屏幕：每行开头的占位字节（现在 0 个，与官方和当前 CrossMux 的 S31 路径一致）、4 像素一组的位序（看 1 像素宽的竖线）、
  SPV 之后的延时（看顶部几行）、实际像素钟 20 MHz、刷新有没有供数不足、DU / GL16 的残影。
- VCOM：启动时复用音频 UART 只读查询 `AT+RDATA=470`，严格校验版本、负毫伏值、10 mV 步进和屏幕标识；
  通过片内栈 helper 在首屏前加载 NVS 已验证值，深睡可使用带魔数/反码的 RTC 缓存。无有效缓存时才默认 1200 mV；
  后台读取到有效出厂值后更新缓存，后续完整上电采用，不在显示中途修改。首次发现校准值前的默认显示仍需单独验收。本机已观察到默认回退；有效记录实物读取与光学验收待做。
- 触摸坐标方向、边框虚拟键位置。
- 电源键短按、音量键翻页、浅睡电源键/拿起唤醒、深睡、关机脉冲。
- 电量曲线和充电标志。
- TF 卡挂载和读写速度。
- 应用区：16 MB PSRAM 上应用区上限是 12.5 MB，看开机日志 `app area`。
- 前光：0/低亮/100%、冷暖两端与混色、关闭及连续浅睡恢复；确认低亮可以正常起亮。
- RTC：校时后直接读回、断网重启继续走时、无效/VL 时不误校时；完全断电保持与漂移另测。
- 拿起：开关关闭时不唤醒、静置不误唤醒、拿起唤醒、音量不解锁、电源唤醒不重复锁屏；深睡/关机回归。
- 深睡始终保留 TPS 状态和音量键为输入；GPIO2 是共享中断，音量或状态输入变化也可能唤醒。

- Panel: dummy byte per line (0, as in stock firmware and the current CrossMux S31 path), bit order inside each 4-pixel group
  (draw 1-pixel vertical lines), the delay after SPV (top rows), the real 20 MHz pixel clock, underruns, DU / GL16
  ghosting.
- VCOM: the audio UART owner reads factory slot 470 at boot, validates the version, negative millivolts, 10 mV step
  and panel ID, then persists the validated value in NVS and a checked RTC cache. Boot loads the cache before the first
  panel power-on; deep wake can reuse RTC. With no valid cache, the initial fallback is 1200 mV; adoption occurs only at
  full power-on, never during a refresh. Host tests
  pass and fallback is observed on this device; a valid factory-record readback and optical checks remain pending.
- Touch orientation and the bezel key positions.
- Power-key short press, volume-key paging, light-sleep power/pickup wake, deep sleep, the power-off pulses.
- Deep sleep keeps TPS status and volume pins as inputs; changes on these shared-IRQ sources may also wake the device.
- Battery curve and the charging flag.
- TF card mount and throughput.
- App area: 12.5 MB cap with 16 MB of PSRAM; see `app area` in the boot log.
