<p align="center">
  <img src="Treaderos.png" alt="TreaderOS" width="420">
</p>

<p align="center"><b>墨水屏阅读器的嵌入式开放应用系统 · An embedded open app system for e-ink readers</b></p>

TreaderOS 是运行在小纸 Pico（Read Pico）和 Metalio E-Ink4-Plus 上的嵌入式开放应用系统：直接跑在 ESP32-S3 / ESP32-S31
微控制器上，系统本身只管硬件、显示和应用运行，**看书、漫画、番茄、微信读书、小红书、微博、X……每个功能都是一个可以单独安装、更新、卸载的应用**。

TreaderOS is an embedded open app system for Read Pico and Metalio E-Ink4-Plus, running directly on their ESP32-S3 /
ESP32-S31 microcontrollers. The system
only handles the hardware, the display and running apps; **books, comics, Tomato, WeRead, Xiaohongshu, Weibo, X and
everything else are apps you install, update and remove on their own**.

> **致谢 / Thanks**：感谢开放系统 [TreaderOS](https://github.com/bidabrain/treaderos) 的作者和贡献者——mossopen 是它的二改；也感谢 [Kiiko厂长 / wegooo-cell](https://github.com/wegooo-cell/read-pico-reader) 与 kiikoread 贡献者，小纸 Pico 上的很多技术基础来自他们。
> Thanks to the authors and contributors of the open system [TreaderOS](https://github.com/bidabrain/treaderos), of which mossopen is a fork, and to Kiiko厂长 / wegooo-cell and the kiikoread contributors, whose work is the technical foundation for much of what runs on Read Pico.

| 设备 / Device | 芯片 / Chip | 说明 / Notes |
| --- | --- | --- |
| 小纸 Pico（Read Pico） | ESP32-S3 | [板型说明 / Board notes](boards/read-pico/README.md) |
| Metalio E-Ink4-Plus | ESP32-S31 | 含前光、RTC、拿起唤醒；部分项目仍在实机验收 / Frontlight, RTC, pickup wake; some hardware checks still in progress — [板型说明 / Board notes](boards/metalio-e-ink4-plus/README.md) |

两种设备用同一个版本号一起发布，但固件文件各是各的，不能混刷（文件名带 `metalio-e-ink4-plus` 的是 Metalio 的）。
[网页刷机](https://ismoss.github.io/mossopen/#flash)先选设备，会核对文件和连上的芯片。

Both devices are released together under one version, but each has its own firmware files and they must not be mixed
(Metalio's have `metalio-e-ink4-plus` in the name). The [web flasher](https://ismoss.github.io/mossopen/#flash) asks
for the device and checks the file and the connected chip.

## 设计理念 / Design

- **系统小，应用多。** 固件只提供渲染、触摸、阅读页、存储和联网这些底层能力，功能都放进应用，加功能不用重新刷机。
- **一个应用，两半。** 设备上的 `app.js` 管界面和离线逻辑；宿主上的 `server.js` 干重活：抓网页、用浏览器登录、转图、
  打包。两半在同一个安装包里，版本始终一致。
- **为墨水屏设计。** 应用只描述界面（积木），排版、分页、显示大小（100%～200% 每十位一档）和刷新方式都由系统决定，残影和闪烁由系统统一处理。
- **离线优先，数据在卡上。** 内容先存到 TF 卡，断网照样看；缓存写成大文件，不写内部 flash。

- **A small system, many apps.** The firmware offers rendering, touch, the reader, storage and networking; features
  live in apps, so adding one needs no reflash.
- **One app, two halves.** `app.js` on the device runs the UI and offline logic; `server.js` on the host does the
  heavy work (fetching, browser sign-ins, image conversion, packing). Both ship in one package and never drift apart.
- **Built for e-ink.** Apps describe the UI in blocks; the system handles layout, paging, the display size (100% to
  200%, ten points a step) and the refresh modes, keeping ghosting and flashing in check.
- **Offline first, data on the card.** Content lands on the TF card and stays readable offline; caches are large files,
  never written to internal flash.

## 优势 / Highlights

- 装、更新、卸载应用像手机一样，不用碰固件；用 JavaScript 写应用，不用编译。
- 设备只连一个宿主地址，所有联网应用都走它；宿主一个 Docker 部署在 NAS 上，**没有 NAS 或服务器也可以装一个 App，把安卓手机变成宿主**（[安卓宿主](host/android/README.md)）。
- 重活放在宿主上，设备省内存、省电，翻页和唤醒都快。
- 应用的界面自动适配每一档显示大小（100%～200%），按 Treader 的风格统一。
- 官方应用就是完整的示例，社区可以把自己的应用 PR 进来；所有应用都在[应用商店](https://ismoss.github.io/mossopen/store.html)单独下载，合并后自动上架。

- Install, update and remove apps like on a phone, without touching the firmware; write them in JavaScript with no
  compiling.
- The device talks to a single host address for every online app; the host is one Docker deployment on a NAS, or,
  **without a NAS or server, one app that turns an Android phone into the host** ([Android host](host/android/README.md)).
- Heavy work stays on the host, so the device saves memory and power and turns pages and wakes quickly.
- App UIs fit every display size from 100% to 200% in a consistent, Treader-style look.
- The official apps are complete examples, and anyone can contribute apps by PR; every app can be downloaded on its
  own from the [app store](https://ismoss.github.io/mossopen/store.html), listed automatically once merged.

## 文档 / Documentation

| | |
| --- | --- |
| 安装与刷机 / Install and flash | [docs/INSTALL.md](docs/INSTALL.md) |
| 部署宿主（NAS / Docker）/ Deploy the host (NAS / Docker) | [host/README.md](host/README.md) · [网页教程 / guide](https://ismoss.github.io/mossopen/host.html) |
| 安卓手机当宿主 / An Android phone as the host | [host/android/README.md](host/android/README.md) · [网页教程 / guide](https://ismoss.github.io/mossopen/android.html) |
| TF 卡 / TF card | [sdcard/README.md](sdcard/README.md) |
| 写应用 / Write an app | [docs/APP_GUIDE.md](docs/APP_GUIDE.md) |
| 应用商店 / App store | [ismoss.github.io/mossopen/store.html](https://ismoss.github.io/mossopen/store.html) |
| 官方应用（示例）/ Official apps (examples) | [apps/README.md](apps/README.md) |
| 编译与测试 / Build and test | [docs/BUILD.md](docs/BUILD.md) |

## 投稿应用 / Contributing an app

1. Fork 本仓库，在 [`community/`](community/README.md) 下新建以应用 `id` 命名的文件夹（如 `yourname.weather`）。
2. 放入 `manifest.json`（写上 `description`，应用商店的简介）、`app.js`（需要宿主再加 `server.js`）和一份简短的 `README.md`。
3. 本地跑 `python tools/check_apps.py`，确认能打包、语法没错。
4. 提交 PR，按模板勾选；自动检查通过、维护者试用后合并，应用商店自动收录。

1. Fork this repository and add a folder named after your app `id` under [`community/`](community/README.md).
2. Put in `manifest.json` (with a `description`, the app store blurb), `app.js` (plus `server.js` if it needs the
   host) and a short `README.md`.
3. Run `python tools/check_apps.py` locally to make sure it packs and parses.
4. Open a PR and fill in the template; it is merged after the automatic check passes and a maintainer tries it, and
   the app store lists it automatically.

详细要求见 [CONTRIBUTING.md](CONTRIBUTING.md)。/ Details in [CONTRIBUTING.md](CONTRIBUTING.md).

## 致谢 / Acknowledgements

TreaderOS 站在这些项目的肩膀上 / TreaderOS builds on:

- MindReset 的小纸 Pico 硬件、[官方固件](https://github.com/MindReset/read_pico_firmware) 和板级驱动
  （[read_pico](https://github.com/mindreset/read_pico)、[read_pico_pmu](https://github.com/mindreset/read_pico_pmu)），
  以及在它之上的 [Treader](https://github.com/bidabrain/treader-eink) / Read Pico hardware, official firmware and board
  drivers by MindReset, and Treader built on them
- Metalio E-Ink4-Plus：[@lfxyl](https://github.com/lfxyl) 在实物上完成的原生适配和实机修复
  （[#2](https://github.com/bidabrain/treaderos/pull/2)：上电顺序、睡眠与开关机、前光、RTC、拿起唤醒等）；
  [Metalio 官方固件和硬件资料](https://github.com/CloudZao/Metalio-E-INK4-Plus)（MIT）、Free-Ink epdiy 的 ESP32-S31 移植、
  [CrossMux](https://github.com/0x1abin/crossmux) 的实机记录 / Metalio E-Ink4-Plus: the native port and on-device fixes by
  [@lfxyl](https://github.com/lfxyl) ([#2](https://github.com/bidabrain/treaderos/pull/2): power sequencing, sleep and
  power-off, frontlight, RTC, pickup wake and more); the Metalio stock firmware and hardware files (MIT), the Free-Ink
  epdiy ESP32-S31 port and CrossMux's hardware notes
- [ESP-IDF](https://github.com/espressif/esp-idf)、[epdiy](https://github.com/vroland/epdiy)（墨水屏驱动）、
  [QuickJS-ng](https://github.com/quickjs-ng/quickjs)（JS 引擎）
- [stb](https://github.com/nothings/stb)（stb_image、stb_truetype）、[TJpgDec](http://elm-chan.org/fsw/tjpgd/)、
  [JPEGDEC](https://github.com/bitbank2/JPEGDEC)、[QR Code generator](https://www.nayuki.io/page/qr-code-generator-library)
- [XH View OS For Pico](https://github.com/XHFO/XH-View-OS-For-Pico)（拼音输入法算法）、[jieba](https://github.com/fxsjy/jieba)、
  [pypinyin](https://github.com/mozillazg/python-pinyin)（词库数据）、思源宋体 Noto Serif CJK SC（SIL OFL，内置常用字版本）
- 宿主：[Node.js](https://nodejs.org/)、[sharp](https://github.com/lovell/sharp)、[Playwright](https://github.com/microsoft/playwright)、
  [noVNC](https://github.com/novnc/noVNC)；安卓宿主：[nodejs-mobile](https://github.com/nodejs-mobile/nodejs-mobile)、
  [Tomato-Novel-Downloader](https://github.com/zhongbai2333/Tomato-Novel-Downloader) 安卓版（MIT，内置）、[ZXing](https://github.com/zxing/zxing)
- 内容应用参考了 [Tomato-Novel-Downloader](https://github.com/zhongbai2333/Tomato-Novel-Downloader)、[CrossMux](https://github.com/0x1abin/crossmux) 的
  WeReadWebApi、[xiaohongshu-mcp](https://github.com/xpzouying/xiaohongshu-mcp) 和 [weiboX-server](https://github.com/bidabrain/weiboX-server) 的做法

各组件的许可证见对应目录。/ Each component's license is in its folder.

## 许可 / License

[Apache-2.0](LICENSE)
