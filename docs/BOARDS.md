# 板型 / Boards

TreaderOS 的系统代码和硬件分开：系统（`main/`、`components/`）只经板级接口 `tos_board.h` 碰硬件，每块板在
`boards/<板型>/` 里实现一份。应用和宿主看到的只有系统，同一个应用在每块板上都能跑。

TreaderOS keeps the system apart from the hardware: the system (`main/`, `components/`) reaches hardware only through
the board interface `tos_board.h`, implemented once per board under `boards/<board>/`. Apps and the host only see the
system, so the same app runs on every board.

## 目录 / Layout

| 路径 / Path | 放什么 / Holds |
| --- | --- |
| `components/` | 系统组件，和硬件无关；`tos_board/` 是板级接口（只有头文件）/ System components, hardware-independent; `tos_board/` is the board interface (a header only) |
| `drivers/` | 芯片驱动，一颗芯片一个，只管这颗芯片，不知道自己在哪块板上 / Chip drivers, one per chip, unaware of the board they sit on |
| `boards/<板型>/board.cmake` | 目标芯片（`BOARD_TARGET`）；可选：内置字体 `BOARD_BUILTIN_FONT`（`components/tos_font/assets/` 里的文件名，不写是中日韩常用字的 `builtin.ttf`，约 5.2 MB，单分区布局才放得下；双槽 OTA 的 7 MB 程序槽必须用 `builtin-ui.ttf`，约 0.6 MB），内存预算覆盖 `BOARD_MEM_GLYPH_CACHE_KB`、`BOARD_MEM_ICON_TILES`、`BOARD_MEM_THUMBS`、`BOARD_MEM_SYSTEM_RESERVE_KB`、`BOARD_MEM_APP_AREA_KB`（不写按 PSRAM 总量算，见 `components/tos_mem/include/tos_mem.h`）/ The target chip; optionally the built-in font `BOARD_BUILTIN_FONT` (a file in `components/tos_font/assets/`; without it the CJK `builtin.ttf`, about 5.2 MB, which only fits a single-partition layout; the 7 MB app slots of dual-slot OTA need `builtin-ui.ttf`, about 0.6 MB) and memory budget overrides `BOARD_MEM_*` (otherwise computed from the PSRAM size, see `tos_mem.h`) |
| `boards/<板型>/sdkconfig.defaults` | 这块板的配置，叠在仓库根的共用配置之后 / The board's configuration, applied after the shared one at the root |
| `boards/<板型>/components/board/` | 板级接口的实现；在 `PRIV_REQUIRES` 里列出用到的驱动 / The interface implementation; lists the drivers it uses in `PRIV_REQUIRES` |
| `boards/<板型>/components/…` | 只有这块板有的东西（BSP、引脚、板上单片机的协议）/ What only this board has (BSP, pins, the protocol of an on-board MCU) |

编译只带 `main` 用到的组件：`drivers/` 里这块板没用的驱动不编译、不进固件。

A build includes only what `main` needs: drivers this board does not use are neither compiled nor linked.

## 编译 / Build

```
python tools/build_board.py --list
python tools/build_board.py <板型 / board>
```

每块板一个构建目录 `build-<板型>/`，配置文件也在里面。/ Each board has its own build directory `build-<board>/`,
with its sdkconfig inside.

## 板级接口 / The board interface

见 [`components/tos_board/include/tos_board.h`](../components/tos_board/include/tos_board.h)。分几块：

See the header for details. It covers:

- 开机：`tos_board_init()` 带起整块板，交回 EPDiy 的高层状态和帧缓冲。/ Bring-up, handing back EPDiy's state and
  framebuffer.
- 墨水屏：默认波形、跟手波形、每次推屏前后的板级时序、供数不足时退回安全时钟。屏幕尺寸和旋转经 EPDiy 拿。/ Panel:
  waveforms, per-update board timing, the underrun fallback. Size and rotation come from EPDiy.
- 触摸和按键：一帧触摸（屏幕坐标）、屏外按键区（返回 / 主页 / 最近）、电源键短按。/ Touch, keys outside the panel
  (back / home / recent) and the power key.
- 电源：电量和充电、浅睡（可选拿起唤醒）、深睡、关机。/ Battery, light sleep (optional pickup wake), deep sleep,
  power-off.
- 实体翻页键：有的板子拿音量键翻页，只在阅读和看图时用。/ Physical page keys (volume keys on some boards), used only
  while reading or viewing pictures.
- 声音：能不能发声、在后台按顺序放一串音（频率、毫秒）、停下、是不是在响、音量三档（每档多响由板子定）。睡眠前板子
  自己停掉。应用经 `os.sound` 用，系统的触摸音也走这里。/ Sound: whether the board can sound, playing a list of notes
  (frequency, ms) in the background, stopping, whether it is sounding, three volume levels (how loud each is is up to
  the board). The board stops it before sleeping. Apps reach it through `os.sound`; the system's touch click uses it
  too.
- TF 卡：能不能用，必要时重新挂载。/ Whether the TF card is usable, remounting when needed.

板子没有的能力不报错：没有屏外按键区就总是 -1，没有电量计就返回 false，不能拿起唤醒就只等电源键，没有发声硬件就
`tos_board_sound_ready()` 返回 false、放音返回 `ESP_ERR_NOT_SUPPORTED`（设置页不显示声音开关，应用的
`os.sound.available()` 为假）。

| 能力 / Capability | 小纸 Pico / Read Pico | Metalio E-Ink4-Plus |
| --- | --- | --- |
| 声音 / Sound | 蜂鸣器（GPIO2），音量靠占空比 / Buzzer (GPIO2), volume by PWM duty | UART1 确认模式、I2S0 从机 + PA_EN，三档音量 / UART1 mode handshake, I2S0 slave + PA_EN, three volume levels |

A missing capability is never an error: no key area always answers -1, no gauge answers false, without pickup
sensing light sleep waits for the power key only, and without sound hardware `tos_board_sound_ready()` is false and
playing returns `ESP_ERR_NOT_SUPPORTED` (Settings hides the sound switch and apps see `os.sound.available()` false).

## 蓝牙 / Bluetooth

蓝牙不在 `tos_board.h` 里，走系统组件 `components/tos_bt`：系统和应用只看能力（`ble-central`、`ble-peripheral`、
`hid-ble`、`hid-classic`、`audio-out`、`spp`、`hid-device`），能力由“提供者”给。`board.cmake` 的 `BOARD_BT` 选这块板编进哪套协议栈：
`none`（默认，没有蓝牙）、`ble`（只有 BLE，NimBLE：连遥控器、翻页器、键盘、鼠标，也能自己当遥控器给电视盒子用）、`dual`（经典蓝牙加 BLE，
还没做）；不是 `none` 时根目录要有对应的 `sdkconfig.bt-<BOARD_BT>`，`bt` 组件会自动列进编译。板上另有蓝牙模块（比如带
蓝牙的音频芯片）时，板子在开机时用 `tos_bt_register()` 登记自己的提供者。没有提供者时一切能力都是“没有”，设置里不显示
蓝牙，应用看到 `os.info().bt` 是 `[]`。

| 板型 / Board | `BOARD_BT` | 说明 / Notes |
| --- | --- | --- |
| `read-pico` | `ble` | ESP32-S3 只有 BLE / BLE only |
| `metalio-e-ink4-plus` | `ble` | ESP32-S31 也有经典蓝牙，先用同一套 BLE；`dual` 和板上音频模块的蓝牙待实机核对 / The S31 also has Classic; it uses the same BLE for now, with `dual` and the audio module's Bluetooth pending device checks |

Bluetooth is not part of `tos_board.h`; it goes through the system component `components/tos_bt`. The system and apps
see only capabilities, which come from providers. `BOARD_BT` in `board.cmake` picks the stack: `none` (the default),
`ble` (BLE only on NimBLE: remotes, page turners, keyboards and mice, and acting as a remote for a TV box) or `dual` (Classic plus
BLE, not built yet); for anything but `none` the root needs the matching `sdkconfig.bt-<BOARD_BT>`, and the `bt`
component joins the build. A board with its own Bluetooth module registers its provider at boot with
`tos_bt_register()`. Without providers every capability is absent, Settings shows no Bluetooth and apps see
`os.info().bt` as `[]`.

## 加一块板 / Adding a board

1. 新建 `boards/<板型>/`，写 `board.cmake`、`sdkconfig.defaults` 和 `README.md`（硬件、芯片、引脚）。
   / Create `boards/<board>/` with `board.cmake`, `sdkconfig.defaults` and a `README.md` (hardware, chips, pins).
2. 缺的芯片驱动加进 `drivers/`，驱动里不写引脚和板名。/ Add missing chip drivers to `drivers/`, without pins or
   board names in them.
3. 在 `boards/<板型>/components/board/` 实现 `tos_board.h` 的全部函数。/ Implement every function of `tos_board.h`.
4. `python tools/build_board.py <板型>` 编过，再在 CI 里加上这块板。/ Build it, then add the board to CI.

应用区上限跟着 PSRAM 容量走（容量减 3.5 MB），内存大的板子应用能用得更多，不用改系统。

The app area cap follows the PSRAM size (size minus 3.5 MB), so boards with more memory give apps more without
system changes.

`main/` 和 `components/` 不用改；`main/` 里不许 include 板级或芯片头文件，CI 会检查。

`main/` and `components/` need no change; `main/` must not include board or chip headers, which CI checks.

## 给应用加硬件接口 / Hardware APIs for apps

只有部分板子有的功能（比如前光、震动）做成新增的接口：板子没有就什么都不做、返回不支持，另给一个能力查询让应用决定显不显示
相应按钮。现有接口不改，老应用不受影响；新应用用之前先判断接口在不在，旧固件上也能跑。

A feature only some boards have (a front light, a vibration motor) becomes a new API that does nothing and reports
"unsupported" on boards without it, with a capability query so apps can decide whether to show its controls. Existing
APIs stay as they are, so old apps are unaffected; new apps check that the API exists first, so they still run on older
firmware.

## 现有板型 / Boards

| 板型 / Board | 芯片 / Chip | 说明 / Notes |
| --- | --- | --- |
| [`read-pico`](../boards/read-pico/README.md) | ESP32-S3 | 小纸 Pico / Read Pico |
| [`metalio-e-ink4-plus`](../boards/metalio-e-ink4-plus/README.md) | ESP32-S31 | Metalio E-Ink4-Plus；含前光、RTC、浅睡拿起唤醒；和小纸 Pico 同版本一起发布，其余实机验收中 / frontlight, RTC, pickup; published with Read Pico under one version, remaining hardware checks in progress |
