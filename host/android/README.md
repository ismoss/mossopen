# TreaderOS 安卓宿主 / Android host

在安卓手机上运行 TreaderOS 宿主。App 里跑的是和 Docker 镜像同一份宿主代码（`host/src`、`host/panel`），设备接口、管理面板和应用都一样，设备（小纸 Pico、Metalio E-Ink4-Plus）和应用包都不用改。没有 NAS、不想常开电脑时，用一台闲置的安卓手机当宿主。

Runs the TreaderOS host on an Android phone. The app runs the same host code as the Docker image (`host/src`, `host/panel`), so the device API, the panel and the apps are identical, and neither the devices (Read Pico, Metalio E-Ink4-Plus) nor the app packages change. Use a spare Android phone as the host when there is no NAS or always-on computer.

图文教程见网页 [安卓宿主](https://ismoss.github.io/mossopen/android.html)。/ A step-by-step guide with pictures is on the [Android host](https://ismoss.github.io/mossopen/android.html) page.

## 要求 / Requirements

- 64 位 ARM（arm64）手机，Android 8.0 及以上。/ A 64-bit ARM (arm64) phone with Android 8.0 or later.
- 安装包约 33 MB，解压后宿主代码和数据在 App 私有目录。/ The APK is about 33 MB; host code and data live in app-private storage.

## 使用 / Use

1. 从 Releases 下载 `treaderos-host-android-<版本>.apk` 安装，打开后点“启动”。通知栏会常驻“TreaderOS 宿主运行中”。/ Install `treaderos-host-android-<version>.apk` from Releases, open it and tap 启动 (Start). A persistent notification shows while the host runs.
2. 让设备和手机在同一个网络里：手机开热点让设备（小纸 Pico 或 Metalio）连上，或者手机和设备连同一个 Wi-Fi。/ Put the device and the phone on one network: turn on the phone's hotspot and join it from the device (Read Pico or Metalio), or connect both to the same Wi-Fi.
3. 在设备“设置 › 桌面 › 宿主”里填 App 主界面“宿主地址”下显示的地址，点“配对”。地址每台手机、每个网络都不一样，照 App 上的填，不要抄例子（样子像 `http://192.168.43.1:8090`）；设备连手机热点就用“热点”那一条，连家里 Wi-Fi 就用“Wi-Fi”那一条。/ In the device's Settings › Home › Host enter the address listed under 宿主地址 on the app's main screen and pair. It differs per phone and network, so copy it from the app rather than the example (it looks like `http://192.168.43.1:8090`): the 热点 (hotspot) line when the device is on the phone's hotspot, the Wi-Fi line on home Wi-Fi.
4. 在 App 里点“打开面板”批准配对，上传应用包（从[应用商店](https://ismoss.github.io/mossopen/store.html)下载 `.tpk`）。App 会自动登录面板；面板密码显示在主界面，电脑连同一个网络、在浏览器里打开 App 上的宿主地址加 `/panel/`（比如 `http://192.168.1.5:8090/panel/`）时要用。/ Tap 打开面板 (Open panel) to approve the pairing and upload app packages (`.tpk` from the store). The app signs in to the panel by itself; the password on the main screen is for a computer on the same network opening the app's host address plus `/panel/` (such as `http://192.168.1.5:8090/panel/`).
5. 点“允许后台运行”关闭电池优化。有的手机还要在系统设置里允许“自启动”“后台运行”，否则熄屏后会被停掉。手机最好插着电。/ Tap 允许后台运行 to turn off battery optimization. Some phones also need auto-start and background running allowed in system settings, or the host stops with the screen off. Keep the phone on a charger.

App 的界面跟着手机的系统语言显示中文、英文、日文或韩文（其他语言显示英文，**0.1.16 起**）；面板的语言在面板右上角另选，默认也跟手机语言。/ The app's screens follow the phone's system language: Chinese, English, Japanese or Korean, and English for any other language (**from 0.1.16**). The panel has its own language picker at the top right, which also defaults to the phone's language.

“开机自动启动”默认打开：手机重启或 App 升级后，如果宿主之前在运行（最后点的是“启动”，不是“停止”），会自动启动。/ 开机自动启动 (start on boot) is on by default: after a reboot or an app upgrade the host starts again if it was running before (the last tap was Start, not Stop).

热点模式下手机用移动数据上网，应用下载书和图片会用流量。/ In hotspot mode the phone uses mobile data, so book and image downloads count against it.

应用登录：/ App sign-ins:

- **X 在安卓宿主上只能导入 Cookie 登录**：X 会识别出 App 里的网页，限制在里面登录（显示 limited login）。在电脑浏览器登录 X，用 Cookie-Editor 导出 Cookie（JSON），贴到 X 应用“面板”的“导入 Cookie”。/ **On the Android host X signs in only by importing cookies**: X recognizes in-app web views and limits sign-in there (limited login). Sign in to X in a computer browser, export the cookies with Cookie-Editor (JSON) and paste them into 导入 Cookie in the X app's 面板.
- 小红书：面板里点“去登录”，在手机上弹出的登录页里扫码（截图后在小红书 App 里从相册扫）或用手机号登录；也可以导入 Cookie。/ Xiaohongshu: press 去登录 in its panel and sign in on the screen that opens on the phone, by code (screenshot it and scan from the album in the Xiaohongshu app) or phone number; importing cookies also works.
- 微博用游客身份，不用登录。/ Weibo uses a visitor identity; no sign-in.

## 和 Docker 版的区别 / Differences from the Docker host

| 能力 / Ability | 安卓 / Android |
| --- | --- |
| 设备接口、面板、应用设置、定时任务 / Device API, panel, app settings, schedules | 一样 / Same |
| 图片处理（封面、漫画转换、WEBTOON 切页）/ Image processing | 有，用 sharp 的 WebAssembly 版，比原生慢 / Yes, with sharp's WebAssembly build; slower than native |
| 番茄下载器 / Tomato downloader | 内置，番茄书库应用自动指向它 / Built in; the Tomato app points at it automatically |
| 共享浏览器（小红书、微博、X）/ Shared browser | 手机自带的 WebView，见下文 / The phone's own WebView, see below |
| 远程画面 / Remote screen | 没有，登录在手机上进行 / None; sign-in happens on the phone |
| Python（`ctx.python`）| 没有 / None |
| 外网访问 / Outside access | Tailscale Funnel（**0.1.12 起**，面板“外网”页，见宿主 README）；没有 Cloudflare 隧道 / Tailscale Funnel (**from 0.1.12**, the panel's 外网 tab, see the host README); no Cloudflare tunnel |

用到 Python 的功能会返回“跑不起来”的错误，应用不会卡住。/ Features that need Python return a "cannot run" error instead of hanging.

## 浏览器和登录 / Browser and sign-in

手机上没有桌面 Chromium。App 在宿主进程里放了一个不显示的 WebView（手机系统自带的 Chromium 内核，不是无头浏览器），开着远程调试，宿主经 `127.0.0.1:9223` 用 CDP（Playwright）控制它，应用代码不用改。

Phones lack desktop Chromium. The app keeps a hidden WebView (the phone's own Chromium engine, not a headless browser) in the host process with remote debugging on; the host drives it over CDP (Playwright) through `127.0.0.1:9223`, and app code stays unchanged.

- 用“桌面版网站”模式，和手机 Chrome 菜单里勾“桌面版网站”一样：UA 和 Client Hints（经安卓的正式接口）一起改成 Linux 桌面、非移动设备，两边一致，按 1280×900 的桌面窗口排版；网站给桌面版页面，和 Docker 宿主一样（小红书只有桌面版页面才有登录码和应用要读的数据）。/ It runs in "desktop site" mode, as when ticking "Desktop site" in mobile Chrome: the UA and the client hints (through Android's official API) both say Linux desktop and not mobile, and pages lay out as a 1280x900 desktop window; sites serve desktop pages like for the Docker host (only Xiaohongshu's desktop pages have the sign-in code and the data the app reads).
- 应用要登录时，面板上点“去登录”：App 在前台时直接打开登录页，不在前台时通知栏会提示，点进去。登录页里就是宿主用的那个 WebView，在手机上登录好点“登录好了”（面板上点也行）。别的应用（比如小红书在后台拉内容）正在用浏览器时，“去登录”会排队等它这一步用完（最多 3 分钟），登录期间别的应用排队等着；登录总排在所有应用前面，应用之间按面板上设的浏览器排队优先级先后。/ When an app needs a sign-in, tap 去登录 in the panel: with the app in front the sign-in screen opens directly, otherwise a notification leads there. It shows the very WebView the host uses; sign in on the phone and tap 登录好了 (or use the panel's button). While another app (say Xiaohongshu pulling in the background) uses the browser, 去登录 waits for its current step (up to 3 minutes), and other apps wait during the sign-in; a sign-in always goes ahead of every app, and apps follow the browser queue priority set in the panel.
- 只有一个页面、一份 Cookie，所有应用共用（不同网站互不影响）；卸载应用不会清掉它在 WebView 里的登录。/ There is one page and one cookie jar shared by all apps (different sites do not interfere); uninstalling an app does not clear its sign-in in the WebView.
- X 会识别出内嵌的网页、限制在里面登录（显示 limited login），所以在安卓宿主上只能导入 Cookie；小红书在手机上也不方便扫码。这时在电脑浏览器登录，用 Cookie-Editor 导出 Cookie，贴到应用面板里的“导入 Cookie”。/ X recognizes an embedded web view and limits sign-in there (limited login), and scanning Xiaohongshu's code on the same phone is awkward. Then sign in on a computer browser, export the cookies with Cookie-Editor and paste them into the app panel's 导入 Cookie (import cookies).
- 网站会不会对手机 WebView 做额外的风控检查，要以真机上的实际情况为准。/ Whether a site applies extra risk checks to a phone WebView can only be judged on a real phone.

## 内部做法 / How it works

- Node.js 来自 [nodejs-mobile](https://github.com/nodejs-mobile/nodejs-mobile)（Node 18，官方版本），宿主服务在单独的 `:host` 进程里调 `node::Start` 跑 `host/src/main.js`。Node 一个进程只能起一次，所以“停止”就是结束这个进程。/ Node.js comes from nodejs-mobile (Node 18, the official build). The host service calls `node::Start` on `host/src/main.js` in its own `:host` process. Node starts once per process, so stopping ends that process.
- 宿主代码和只为安卓装的 npm 依赖（sharp 的 WebAssembly 版和控制 WebView 用的 playwright-core，不带 noVNC）在编译时打成 `assets/host.zip`，App 第一次运行或升级后解压到私有目录。/ The host code and the Android-only npm packages (sharp's WebAssembly build and playwright-core to drive the WebView, without noVNC) are zipped into `assets/host.zip` at build time and unpacked on first run or after an upgrade.
- 番茄下载器是 [Tomato-Novel-Downloader](https://github.com/zhongbai2333/Tomato-Novel-Downloader) 的安卓 arm64 版（MIT），以 `libtomato.so` 打进 APK（安卓只允许执行 `nativeLibraryDir` 里的程序），网页模式只听 `127.0.0.1:18423`。第一次启动时，番茄书库应用的下载器地址设成它（已有设置不改）。/ The Tomato downloader is Tomato-Novel-Downloader's Android arm64 build (MIT), shipped as `libtomato.so` because Android only executes programs in `nativeLibraryDir`; its web mode listens on `127.0.0.1:18423` only. On first start the Tomato app's downloader address is set to it (existing settings stay).
- nodejs-mobile 的版本、SHA-256 写在 `app/build.gradle.kts`；番茄下载器跟上游最新发布，编译时向 GitHub 查最新版本和它的 SHA-256，下载后校验（环境变量 `TOMATO_VERSION=2.5.1` 可指定版本）。所以每发一版 App 都带当时最新的下载器。/ nodejs-mobile is pinned by version and SHA-256 in `app/build.gradle.kts`; the Tomato downloader follows upstream's latest release: the build asks GitHub for the newest version and its SHA-256 and checks the download (`TOMATO_VERSION=2.5.1` picks a version). Each app release therefore carries the downloader that was newest at the time.
- 数据目录结构和 Docker 版一样（`files/data`），面板密码在 `files/admin-password`。/ The data directory has the same layout as the Docker host (`files/data`); the panel password is in `files/admin-password`.

## 编译 / Build

需要 JDK 17+、Android SDK（含 NDK 28.2 和 CMake 3.22.1）和 Node.js 22（打包宿主代码时用 npm）。

Needs JDK 17+, the Android SDK (with NDK 28.2 and CMake 3.22.1) and Node.js 22 (npm bundles the host code).

```bash
cd host/android
./gradlew assembleDebug     # 调试版，arm64 和 x86_64（模拟器）/ debug build, arm64 and x86_64 (emulator)
./gradlew assembleDebug -PphoneOnly   # 调试版，只有 arm64，装手机用，约 38 MB / debug build, arm64 only for phones, about 38 MB
./gradlew assembleRelease   # 发布版，只有 arm64 / release build, arm64 only
```

发布版用 `~/.android/treaderos-host.keystore`（别名 `host`，口令 `android`）签名，没有这个文件就输出未签名的 APK。CI 在打 tag `host-android-v<版本>` 时从 Secret `HOST_KEYSTORE_BASE64` 还原它并发布 Release；版本号在 `version.properties`。

Release builds are signed with `~/.android/treaderos-host.keystore` (alias `host`, password `android`); without it the APK is unsigned. On a `host-android-v<version>` tag CI restores it from the `HOST_KEYSTORE_BASE64` secret and publishes a Release; the version is in `version.properties`.

调试版在 x86_64 模拟器上也能跑：Node 用 x86_64 版，番茄下载器靠模拟器自带的 ARM 转译。/ Debug builds run on the x86_64 emulator too: Node uses its x86_64 build and the Tomato downloader runs through the emulator's ARM translation.

## CI

工作流 `.github/workflows/host-android.yml`：/ The `.github/workflows/host-android.yml` workflow:

- main 上 `host/src`、`host/panel`、`host/package*.json` 或 `host/android` 有改动时编调试版，只检查能编过，不发布。宿主代码和面板在编译时打进 APK，所以改了面板或宿主，安卓版也跟着重新编。/ Changes on main under `host/src`, `host/panel`, `host/package*.json` or `host/android` build a debug APK to check it compiles; nothing is published. The host code and panel are bundled at build time, so panel or host changes rebuild the Android app too.
- 打 tag `host-android-v<版本>`（和 `version.properties` 的 `versionName` 一致）时编发布版，用 Secret 里的 keystore 签名、核对签名后发布 GitHub Release（`treaderos-host-android-<版本>.apk`）。/ A `host-android-v<version>` tag (matching `versionName` in `version.properties`) builds the release APK, signs it with the keystore from the secret, checks the signature and publishes a GitHub Release (`treaderos-host-android-<version>.apk`).
- 安卓工程的改动不会触发 Docker 镜像和固件的构建。/ Changes to the Android project do not trigger the Docker image or firmware builds.
