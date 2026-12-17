# 从源码编译与测试 / Build and test from source

## 仓库结构 / Repository layout

| 路径 / Path | 内容 / Contents |
| --- | --- |
| `main/` | 固件入口：开机、主循环、刷屏、锁屏时机、桌面应用（`main/apps/launcher.js`），只经板级接口碰硬件 / Firmware entry: boot, main loop, refresh, lock timing, launcher; hardware only through the board interface |
| `components/` | 系统组件，和硬件无关：渲染与阅读页（`tos_ui`）、JS 运行时（`tos_js`）、QuickJS（`quickjs`）、应用包（`tos_pkg`）、联网（`tos_net`）、传书（`tos_transfer`）、远程监看（`tos_monitor`）、升级（`tos_ota`）、蓝牙（`tos_bt`）、书和图片（`tos_book`）、字体（`tos_font`）、板级接口（`tos_board`）、内存（`tos_mem`）、多语言（`tos_i18n`）、JSON（`tos_json`）、拼音（`pinyin_ime`）、WiFi 口令保管（`read_pico_wifi_vault`）、分带翻页引擎（`e0470_page_turn`）/ System components, hardware-independent, including the board interface |
| `drivers/` | 芯片驱动，一颗芯片一个，哪块板用哪块板挑 / Chip drivers, one per chip, picked by each board |
| `boards/` | 每块板一个目录：板级实现、这块板独有的组件和配置，见 [BOARDS.md](BOARDS.md) / One directory per board, see BOARDS.md |
| `apps/` | 官方应用，见 [apps/README.md](../apps/README.md) / Official apps |
| `community/` | 社区投稿的应用，见 [community/README.md](../community/README.md) / Community apps |
| `host/` | 应用宿主（Node.js，Docker 部署），见 [host/README.md](../host/README.md) / The app host |
| `host/android/` | 安卓宿主 App（同一份宿主代码跑在手机上），见 [host/android/README.md](../host/android/README.md) / The Android host app |
| `sdcard/` | TF 卡模板 / TF card template |
| `tools/` | 打包（`tpk.py`）、应用检查（`check_apps.py`）、渲染测试（`render/`）、字体和开机画面工具 / Packing, checks, render tests |
| `docs/` | 应用开发（[APP_GUIDE.md](APP_GUIDE.md)）、安装（[INSTALL.md](INSTALL.md)）/ Docs |

## 编译固件 / Build the firmware

需要 [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/)（和 Treader 同一版本，NVS 格式要一致）。

Needs [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/) (the same as Treader, so the NVS format matches).

按板型编译，每块板一个构建目录 `build-<板型>/`（先激活 ESP-IDF 环境）：

Build per board, each in its own build directory `build-<board>/` (activate ESP-IDF first):

```
python tools/build_board.py --list
python tools/build_board.py read-pico
python tools/build_board.py metalio-e-ink4-plus
```

照旧 `idf.py build` 也能用，没指定板型时编小纸 Pico（`idf.py -DBOARD=<板型> build` 选别的板）。

A plain `idf.py build` still works and builds Read Pico when no board is given (`idf.py -DBOARD=<board> build` picks
another).

配置分两层：仓库根的 `sdkconfig.defaults` 是所有板共用的，`boards/<板型>/sdkconfig.defaults` 是这块板的。

Configuration comes in two layers: `sdkconfig.defaults` at the root is shared by every board, and
`boards/<board>/sdkconfig.defaults` is the board's own.

小纸 Pico 用 **80 MHz** flash/PSRAM。120 MHz 在这块板（Zbit ZB25VQ128 + ESP-IDF v6.1）会卡死在 `MSPI Timing:
Enter psram timing tuning` 之后，冷启动也复现，所以不要改回去；依据见 `boards/read-pico/sdkconfig.defaults` 的注释。

Read Pico runs **80 MHz** flash/PSRAM. At 120 MHz this board (Zbit ZB25VQ128 + ESP-IDF v6.1) hangs after
`MSPI Timing: Enter psram timing tuning` even on a cold boot, so do not raise it back; see the comments in
`boards/read-pico/sdkconfig.defaults`.

开发时只写主程序（设置和数据保留）。双槽分区后主程序在 `ota_0`（**0x20000**，不是旧单分区的 0x10000）：

During development, write only the app (settings and data stay). With the dual-slot table the app lives in `ota_0`
(**0x20000**, not 0x10000 from the old single-partition layout):

```
python -m esptool --chip esp32s3 -p COM3 -b 460800 --before usb-reset --after no-reset \
  write-flash 0x20000 build-read-pico/TreaderOS.bin
```

`--before usb-reset` 是这块板能用的复位方式：本板 EN 由 PMU(CW32) 控制，esptool 默认的 `--before default-reset`
与 `--after hard-reset` 走 RTS 引脚，根本够不到芯片（只打印 "Hard resetting via RTS pin"），只有 `usb-reset` 才会
通过 USB-Serial-JTAG 把正在运行 app 的芯片打回 ROM 下载模式（2026-12-14 实测）。

`--before usb-reset` is the reset that works here: this board's EN belongs to the PMU (CW32), so esptool's default
`--before default-reset` and `--after hard-reset` drive the RTS pin and never reach the chip (they just print
"Hard resetting via RTS pin"). Only `usb-reset` drops the chip back to the ROM loader over USB-Serial-JTAG, even
while the app is running (measured 2026-12-14).

写完镜像后芯片停在 ROM 下载模式（屏幕黑、串口静默），要再复位一次才会进系统：跑
`python tools/jtag_reset.py`（发 USB-Serial-JTAG 复位脉冲），或者按电源键关机再开。

After the write the chip stays in the ROM loader (black screen, silent port). Reset it once to boot:
`python tools/jtag_reset.py` (USB-Serial-JTAG pulse), or power the device off and on with the power key.

分区表或引导程序有改动时（例如第一次上双槽），写全套：

When the partition table or bootloader changed (e.g. the first dual-slot install), write the whole base:

```
python -m esptool --chip esp32s3 -p COM3 -b 460800 --before usb-reset --after no-reset write-flash \
  -z --flash-mode dio --flash-size 16MB --flash-freq 80m \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0x10000 build/ota_data_initial.bin \
  0x20000 build/TreaderOS.bin
```

日常开发不必走 USB：`设置 › 升级和恢复 › 系统升级` 会从 `site/ota/update.json` 在线升级，写完自动切槽并在下次启动前校验。

Day to day, USB is not needed: `Settings › Update & restore › System update` upgrades online from `site/ota/update.json`, writes
the spare slot and switches after verification.

发布由 CI 做（`.github/workflows/firmware.yml`）：main 上固件或应用有改动就更新“最新构建”，版本号（`CMakeLists.txt` 的
`PROJECT_VER`）第一次出现时另发一个固定版本。各个文件怎么用见 [INSTALL.md](INSTALL.md)。

CI publishes releases (`.github/workflows/firmware.yml`): the latest build on every change on main, plus a fixed
release the first time a `PROJECT_VER` appears. See [INSTALL.md](INSTALL.md) for the files.

## 测试 / Tests

**Metalio 板级回归（无需设备或额外 Python 包）：** 编译真实 RTC、前光、SC7A20H、显示高层和按键/睡眠状态机，
使用记录传输的硬件替身验证失败路径；也覆盖网络任务准入/退出、真实临时文件提交、VCOM 只读协议与崩溃阶段记录。需要系统 C 编译器；桌面能力和设置检查需要 Node.js。

```
python3 tools/board_tests/run.py
python3 tools/font_tests/run.py
python3 tools/wifi_tests/run.py
node tools/board_tests/test_launcher.js
```

这些检查不能验证实际波形、前光起亮、触摸校准和唤醒电流；见 [Metalio 验收项目](../boards/metalio-e-ink4-plus/README.md)。

**渲染和应用测试**：用设备同一份渲染层、JS 运行时和包管理，在电脑上画出 100%、130%、200% 三档显示大小的截图（`build/render/`），并检查
刷新方式、安装卸载、阅读页、打包缓存等。测试专用的几个小应用在 `tools/render/test-apps/`。

**Render and app tests**: the device's own renderer, JS runtime and package manager draw display sizes 100%, 130% and
200% into `build/render/` and check refreshes, installs, the reader, the pack cache and more. Test-only apps live in
`tools/render/test-apps/`.

```
python tools/render/make_test_tpks.py
docker run --rm -v "$PWD:/w" -w /w gcc:14 bash tools/render/run.sh
```

macOS 可直接用系统 C 编译器运行 `bash tools/render/run.sh`。主机测试的 `/sdcard` 文件访问映射到
仓库 `build/sdcard/`，不要求写系统根目录；生成的所有截图和临时文件仍在 `build/`。
只复跑应用部分可用 `TOS_APPS_ONLY=1 bash tools/render/run.sh`。同一仓库内串行运行测试，避免共用的临时书籍相互覆盖。

加 `-e TOS_FONT=<卡上字体在容器里的路径>` 用卡上的字体画（内置字体是中日韩常用字，生僻字缺）。加 `-e TOS_FONT_FULL=<完整版思源宋体在容器里的路径>` 再跑生僻字补字测试（`tools/render/font_fallback_test.c`，对比图存到 `fallback.pgm`）。

跑过一次以后，可以用阅读页预览任意一本书（比如宿主做出来的 EPUB），前几页存进指定的文件夹：

```
docker run --rm -v "$PWD:/w" -w /w -e TOS_PREVIEW_READ=/w/build/post.epub -e TOS_PREVIEW_PAGES=6 gcc:14 build/render-obj/apps build/preview
```

Add `-e TOS_FONT=<the font's path in the container>` to draw with a card font (the built-in one has CJK common characters and lacks rare ones). Add `-e TOS_FONT_FULL=<the full Noto Serif CJK SC in the container>` to run the rare-character test as well (`tools/render/font_fallback_test.c`, picture in `fallback.pgm`). After one run, any book (say an EPUB made by the host) can be previewed in the reader, its first pages saved to a folder.

**PSRAM 诊断版**：`python tools/build_board.py <板型> --heap-diag` 编到 `build-<板型>-diag/`（多带 `sdkconfig.heapdiag` 的堆追踪配置），开机起每分钟和每次打开应用时在串口打 PSRAM 清单：总量、空闲、最大连续块、按大小分档、分布图、最大的几块和分配它的调用地址（用 `xtensa-esp32s3-elf-addr2line -e build-<板型>-diag/TreaderOS.elf` 换成函数名）。RISC-V 芯片默认没有调用栈回溯，只有前面几项。正式版里这些都是空函数。

PSRAM diagnostic build: `--heap-diag` builds into `build-<board>-diag/` and prints a PSRAM report every minute and at each app launch (totals, largest block, bands, a map, the biggest blocks and their call addresses); RISC-V chips lack the call stacks by default; empty in product builds.

**宿主测试** / **Host tests**：

```
cd host
docker run --rm -v "$PWD/..:/w" -w /w/host node:22-slim node --test --test-timeout=90000
```

**应用检查**（PR 的自动检查也跑它）/ **App check** (also run on every PR)：

```
python tools/check_apps.py
```

只给自己用、不上传的应用放在仓库根目录的 `local_app/`（已在 `.gitignore` 里），查它们用
`python tools/check_apps.py local_app`，打包用 `python tools/tpk.py pack local_app/<文件夹> -o local_app`。

Apps for yourself that are never pushed go in `local_app/` at the repository root (it is in `.gitignore`); check them
with `python tools/check_apps.py local_app` and pack with `python tools/tpk.py pack local_app/<folder> -o local_app`.

## 打包应用 / Pack an app

```
python tools/tpk.py pack apps/<id> -o build/release
```

`.tpk` 就是应用文件夹的 zip，不用编译；`tpk.py` 会先检查 `manifest.json`，再算出设备和宿主共用的内容哈希。

A `.tpk` is a zip of the app folder, with no compiling; `tpk.py` checks `manifest.json` and computes the content hash
shared by the device and the host.
