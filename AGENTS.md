# AGENTS.md

给在这个仓库里干活的 agent 的入口。人看的概览见 [README.md](README.md)，编译细节见 [docs/BUILD.md](docs/BUILD.md)。

Agent entry for this repository. Humans: see [README.md](README.md); build details: [docs/BUILD.md](docs/BUILD.md).

## 这是什么 / What this is

TreaderOS 的二改（代号 mossopen，中文代称「开放系统」）：跑在小纸 Pico（ESP32-S3）和 Metalio E-Ink4-Plus（ESP32-S31）上的
嵌入式开放应用系统。固件只管硬件、显示和跑应用；看书、漫画、内容应用都是可单独安装的 JS 应用。

A fork of TreaderOS (codename mossopen) for Read Pico and Metalio E-Ink4-Plus. The firmware owns hardware, display and
the app runtime; reading and content apps are separately installable JavaScript packages.

## 怎么跑起来 / How to run

| 目的 / Goal | 命令 / Command |
| --- | --- |
| 编译（先激活 ESP-IDF v6.1） | `python tools/build_board.py read-pico` → `build-read-pico/TreaderOS.bin` |
| 列板型 / 别的板 | `python tools/build_board.py --list`、`python tools/build_board.py metalio-e-ink4-plus` |
| 应用检查 | `python tools/check_apps.py` |
| 板级回归 | `python3 tools/board_tests/run.py`、`tools/font_tests/run.py`、`tools/wifi_tests/run.py`、`node tools/board_tests/test_launcher.js` |
| 渲染/应用截图测试 | `python tools/render/make_test_tpks.py`，再 `docker run --rm -v "$PWD:/w" -w /w gcc:14 bash tools/render/run.sh` |
| 宿主测试 | `cd host` 后 `docker run --rm -v "$PWD/..:/w" -w /w/host node:22-slim node --test --test-timeout=90000` |
| 桌面应用语法 | `node --check main/apps/launcher.js` |
| 文案多语言 | `python tools/i18n.py extract && python tools/i18n.py gen && python tools/i18n.py check` |

USB 刷机必须 `--before usb-reset --after no-reset`，写完跑 `python tools/jtag_reset.py`（本板 EN 归 PMU，RTS 够不到）。
小纸 Pico 的 flash/PSRAM 是 **80 MHz**，改回 120 MHz 会卡在 `MSPI Timing: Enter psram timing tuning`。

USB flashing needs `--before usb-reset --after no-reset`, then `python tools/jtag_reset.py` (the board's EN belongs to the
PMU, so RTS cannot reach it). Read Pico runs flash/PSRAM at **80 MHz**; 120 MHz hangs at PSRAM timing tuning.

## 目录与约定 / Layout and conventions

| 路径 / Path | 放什么 / Contents |
| --- | --- |
| `main/` | 固件入口：`tos_main.c` 主循环与锁屏、`display.c` 刷屏、`app_touch.c` 触摸、`apps/launcher.js` 桌面（单文件 JS，编成字节码嵌入） |
| `components/` | 与硬件无关的系统组件：渲染与阅读页（`tos_ui`）、JS 运行时（`tos_js`）、`quickjs`、应用包（`tos_pkg`）、联网（`tos_net`）、传书（`tos_transfer`）、远程监看（`tos_monitor`）、升级（`tos_ota`）、书与图片（`tos_book`）、字体（`tos_font`）、板级接口（`tos_board`）、分带翻页引擎（`e0470_page_turn`）等 |
| `drivers/` | 一颗芯片一个驱动，由板子挑 |
| `boards/<板型>/` | 板级实现、板级组件、`board.cmake`（目标芯片、蓝牙档位、内置字体）和 `sdkconfig.defaults` |
| `apps/` `community/` | 官方应用 / 社区投稿应用 |
| `host/` `host/android/` | 应用宿主（Node.js）与安卓宿主 |
| `site/` | 官网、应用商店和 OTA 清单（`site/ota/update.json`） |

- 应用只描述界面（积木），排版、分页、显示大小和刷新方式由系统决定；应用不能直接选波形。
- 注释、文档、提交信息一律中英双语，不写具体日期，用批次名、功能名或版本号表述。
- `build-*/`、`sdkconfig`、`docs/local/`、`local_app/` 都已 gitignore；本地账本放 `docs/local/`，不进提交。

Apps describe UI in blocks; layout, paging, scale and refresh modes belong to the system, and apps never pick a waveform.
Comments, docs and commit messages are bilingual and carry no calendar dates. Build outputs, `sdkconfig`, `docs/local/`
and `local_app/` are ignored; local ledgers live in `docs/local/`.

## 发布 / Releasing

版本号在根 `CMakeLists.txt` 的 `PROJECT_VER`。推 `main` 触发固件 CI：每次出一份「最新构建」，某个版本号第一次出现时
另发固定的 `treaderos-v<版本号>`；两块板同一版本一起发，文件名不能混刷。在线 OTA 清单用
`python tools/publish_ota.py` 生成，再跑 Pages 工作流。改 `docs/CHANGELOG.md` 才算用户可见的更新说明。

发版后三件事别忘：① 清单提交后等 Pages 部署，`curl https://ismoss.github.io/mossopen/ota/update.json` 确认版本；
② **purge 备用源**（jsDelivr 有 CDN 缓存，不刷设备会读到旧版）：
`curl https://purge.jsdelivr.net/gh/ismoss/mossopen@main/site/ota/update.json`；
③ 改过界面文案就跑 `python tools/i18n.py extract && gen && check`，并检查 `tools/board_tests/test_launcher.js`
里有没有断言旧文案（改标题/按钮字会导致 board-tests 红）。

The version lives in `PROJECT_VER` in the root `CMakeLists.txt`. Pushing `main` runs the firmware CI: a latest build each
time, plus a permanent `treaderos-v<version>` the first time a version appears. Both boards ship together and their files
must not be mixed. `tools/publish_ota.py` writes the OTA manifest; then run the Pages workflow. Only `docs/CHANGELOG.md`
counts as user-visible release notes.

After a release: ① wait for the Pages deploy and confirm the version at
`https://ismoss.github.io/mossopen/ota/update.json`; ② **purge the backup source** (jsDelivr caches aggressively, and the
firmware falls back to it): `curl https://purge.jsdelivr.net/gh/ismoss/mossopen@main/site/ota/update.json`; ③ after any UI
wording change run `python tools/i18n.py extract && gen && check` and check `tools/board_tests/test_launcher.js` for
assertions on the old text (renaming a title or button turns board-tests red).

## 当前状态 / Current state

固件 **0.0.58**（2026-12-18 发布，两块板同号）。设备侧真机验收仍停在 **0.0.42**：0.0.43 起的全部改动只到
「两板编过 + CI 绿」，**汇报不得写成已验证**。接手第一件事通常是真机验收，不是加功能。

Firmware **0.0.58** (released 2026-12-18, both boards). On-device acceptance still stops at **0.0.42**: everything from
0.0.43 on has only reached "both boards build + CI green", and must never be reported as verified. The first job for a
new session is usually on-device acceptance, not new features.

## 验证等级 / Verification levels

汇报时写清是哪一级：真机肉眼 / 串口日志 / 代码级推演 / CI 编译。编译通过不等于真机验过。

State the level in every report: on-device visual, serial log, code-level reasoning, or CI build. A green build is not a
device test.
