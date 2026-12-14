# TreaderOS 设计文档 / Design

> 做应用的人先看 [APP_GUIDE.md](APP_GUIDE.md)（应用开发指南）；这里是系统设计和取舍。/ App developers start with [APP_GUIDE.md](APP_GUIDE.md); this file is the system design.

状态：在用。本文写系统设计和取舍；安装见 [INSTALL.md](INSTALL.md)，编译和测试见 [BUILD.md](BUILD.md)。各阶段做到哪见第 15 节。
Status: in use. This file covers the system design and trade-offs; see [INSTALL.md](INSTALL.md) to install and
[BUILD.md](BUILD.md) to build and test. Section 15 shows where each phase stands.

TreaderOS 是给小纸 Pico（Read Pico）做的全新固件，后来也支持 Metalio E-Ink4-Plus（板级差异见 [BOARDS.md](BOARDS.md)）：系统只提供硬件、渲染和运行时，所有功能都是 JS 应用。
同一个应用包同时放在服务器和设备上：设备跑界面和本地逻辑，服务器跑重活；包版本一样时只传内容，不一样时自动更新；离线时用设备上已装的版本继续跑。

TreaderOS is a new firmware for Read Pico, later also Metalio E-Ink4-Plus (board differences in [BOARDS.md](BOARDS.md)): the system provides hardware, rendering and a runtime, and every feature is
a JS app. One app package lives on both the server and the device: the device runs the UI and local logic, the server
does the heavy work; with matching versions only content travels, otherwise the app updates itself; offline, the
installed version keeps running.

---

## 1. 目标与不做的事 / Goals and non-goals

**目标**

1. **只有一种应用**：每个功能都是一个应用包（`manifest.json` + `app.js` + 可选 `server.js` + 资源）。没有“纯服务器页面”“纯本地脚本”这类分支。
2. **服务器和设备是同一个包**：设备运行 `app.js`，服务器运行同一个包里的 `server.js`，两边版本永远一致。
3. **代码和内容分开传**：包只在版本变化时下载；平时联网只传内容。
4. **离线可用**：已装的应用离线照常启动；远程结果有缓存；离线时的修改先排队，联网后补发。
5. **重活上服务器**：抓取、解析、搜索、图片处理、AI 都放在 `server.js`，设备只显示。
6. **墨水屏优先**：界面按页而不是滚动；刷新策略（DU / GL16 / GC16）由系统统一决定，应用不碰波形。
7. **设备稳**：应用出错、死循环、内存超限都只结束这个应用，系统不重启。

**不做**

- 不做浏览器，不支持 HTML / CSS / DOM，不能直接跑网页。
- 不同时运行多个应用（后台同步由系统代办，见 §9.5）。
- 不在 JS 里做图片解码、灰度转换、加密、大文件解析，这些由系统用 C 提供。
- 不追求兼容现有 Treader 的页面代码；硬件层和系统服务尽量复用（§13）。

---

## 2. 总体架构 / Architecture

```
┌──────────────────────────── 设备 / Device ─────────────────────────────┐
│  应用 / Apps (JS)       桌面 · 设置 · Wi-Fi · 商店 · 书库 · 漫画 · …      │
│ ─────────────────────────────────────────────────────────────────────── │
│  运行时 / Runtime       QuickJS · JS API · 权限 · 内存/时间上限           │
│                         应用管理：安装 · 版本检查 · 原子更新 · 回滚        │
│ ─────────────────────────────────────────────────────────────────────── │
│  原生组件 / Native      阅读器(TXT/EPUB) · 看图(CBZ) · 键盘/拼音 · 二维码  │
│ ─────────────────────────────────────────────────────────────────────── │
│  渲染 / Rendering       积木树 → 排版 → 差异 → 刷新策略 → 帧缓冲          │
│ ─────────────────────────────────────────────────────────────────────── │
│  系统服务 / Services    联网任务 · Wi-Fi 保存 · 远程调用 · 缓存包 · 字体   │
│                         图片解码 · 设置(NVS) · 固件 OTA · 睡眠/锁屏        │
│ ─────────────────────────────────────────────────────────────────────── │
│  硬件 / Hardware        BSP · epdiy + E0470 波形 · CST836U · PMU · SD · USB │
└─────────────────────────────────────────────────────────────────────────┘
                 │  HTTPS：清单 / 包 / remote.call / 资源
                 ▼
┌──────────────────────────── 服务器 / App host ─────────────────────────┐
│  包仓库 · 目录 · 签名     每个应用一个 worker 跑 server.js               │
│  设备配对与令牌           统一 ctx：fetch · kv · 文件 · 图片 · 定时 · 密钥 │
└─────────────────────────────────────────────────────────────────────────┘
```

---

## 3. 硬件与资源预算 / Hardware and budgets

| 项目 | 规格 |
| --- | --- |
| 主控 | ESP32-S3 双核 240 MHz，512 KB SRAM，16 MB flash，8 MB Octal PSRAM（120 MHz） |
| 屏幕 | 4.7 寸单色墨水屏，1216 × 684，16 级灰阶（实测约 11 级可分），epdiy LCD 并口 |
| 输入 | CST836U 两点触摸；屏下三个按键区（KEY1 / 中键 / KEY3）；电源键经 PMU |
| 其它 | CW32L010 PMU（电池、RTC、开关机）、SY7636A 屏电源、SC7A20H 加速度计、FCA9555 IO 扩展、TF 卡、蜂鸣器、USB |

### 3.1 Flash 分区 / Flash layout

TreaderOS 用自己的分区表（`partitions_16M.csv`，两块板共用），不再沿用 Treader 的：引导程序、分区表，0x9000～0x10000 整段是 NVS（28 KB），
0x10000 是 otadata（8 KB，到 0x20000 之间留白，因为程序必须从 64 KB 边界开始），主程序是 **双槽** `ota_0`（0x20000，7 MB）与 `ota_1`（0x720000，7 MB），
配合 bootloader 的应用回滚（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`）：新固件进桌面后调用 `esp_ota_mark_app_valid_cancel_rollback()`
才算有效，起不来会自动退回旧槽，防变砖。射频校准不存 flash，也不要 phy_init。程序分区必须从 64 KB 边界开始，NVS 正好填满前面的空间。

> 原版设计是"单程序分区 0x10000 到末尾 + 只在电脑上刷机"（理由：7 MB 装不下内嵌字体与 QuickJS 镜像）。本仓库改双槽并把内嵌字体
> 换成 `builtin-ui.ttf` 压到约 4.47 MB，才在 7 MB 槽位里放下；单分区旧布局的设备升级到本版必须擦除重装（见 [INSTALL.md](INSTALL.md)）。

TreaderOS uses its own partition table (`partitions_16M.csv`, shared by both boards) instead of Treader's: bootloader,
partition table, NVS filling 0x9000-0x10000 (28 KB), otadata at 0x10000 (8 KB), and a **dual-slot** app layout with
`ota_0` (0x20000, 7 MB) and `ota_1` (0x720000, 7 MB) plus bootloader app rollback
(`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`): a new image is only accepted after the launcher calls
`esp_ota_mark_app_valid_cancel_rollback()`, otherwise the bootloader falls back to the previous slot. RF calibration is
not stored in flash, so there is no phy_init. The app must start on a 64 KB boundary and NVS fills the space before it.

> The original design was a single app partition from 0x10000 to the end, flashed only from a computer (a 7 MB slot could
> not hold the embedded font and the QuickJS image). This fork switched to dual slots and replaced the embedded font with
> `builtin-ui.ttf` (~4.47 MB) so it fits in 7 MB; devices on the old single-partition layout must erase and reinstall (see
> [INSTALL.md](INSTALL.md)).

系统应用（桌面、设置、Wi-Fi、商店）嵌在固件镜像里（只读），没有 TF 卡也能开机配网。
System apps (launcher, settings, Wi-Fi, store) are embedded read-only in the firmware, so the device boots and joins
Wi-Fi without a TF card.

### 3.2 安装与 NVS / Installing and NVS

1. **第一次安装要擦除**：分区表和 Treader 等其他固件不同，第一次刷 TreaderOS 用全量包并擦除整片 flash（见 [INSTALL.md](INSTALL.md)）。之后升级把主程序写到 `ota_0`（0x20000），NVS 与 otadata 保留。
2. **NVS 只放小东西**：命名空间 `tos` 只放配对令牌、Wi-Fi 钥匙、语言、显示大小这类几百字节的东西；设置和数据都放 TF 卡上，很少写 flash。
3. **换回 Treader**：用 Treader 自己的刷机方式擦除后重装，它的分区表会一起写回。

### 3.3 PSRAM 预算（目标值，P0/P2 实测后修订）

| 用途 | 预算 | 说明 |
| --- | --- | --- |
| 帧缓冲与 epdiy 工作区 | ≈ 1.3 MB | 4 bpp 一屏约 406 KB，前后缓冲加差分 |
| 字形缓存 | 0.5–1 MB | 可回收 |
| 系统服务（联网、缓存包索引、设置） | ≈ 0.5 MB | |
| **JS 堆（每次一个应用）** | **1.5 MB 默认，上限 2.5 MB** | 一整块预留区，见 §6.2 |
| 原生组件（阅读器分页、看图解码） | 1–2.7 MB | 只在使用时分配；和 JS 堆共存时先回收缓存 |
| 可回收缓存（封面、缩略图、拼音表） | 剩余部分 | 统一登记，内存紧张时放掉 |

原则：系统在打开应用前先回收缓存，再一次性划出 JS 堆；拿不到就提示“内存不足”，不硬开。

**P2 实测（2026-11-29，QuickJS-ng 0.18）**：

| 项目 | 数值 |
| --- | --- |
| 一个空应用的运行时（引擎 + 内置对象 + 我们的接口） | 约 160 KB |
| 待办、计数器这类示例应用的峰值 | 约 170 KB |
| 打开一个应用 | 18–34 ms |
| 应用都关掉后 PSRAM 剩余 / 最大连续块 | 约 4.47 MB / 3.97 MB，开关多次不变（没有泄漏） |
| 固件大小 | 1.64 MB（QuickJS 约 0.65 MB） |

结论：1.5 MB 的默认 JS 堆对普通应用绰绰有余，以后可以降到 1 MB，给原生组件多留空间；死循环 2 秒内被打断、内存用光、未处理的错误都只结束应用、回到桌面。

**应用区（P4b 起）**：开机先换上 TF 卡字体，再从 PSRAM 最大的连续块里一次划出应用区（0.0.22 起大小按 PSRAM 总量定，见 `components/tos_mem`：8 MB 的板子 3 MB，给系统至少留总量的 1/5、不少于 1.5 MB；以前是“当时最大的块减 1.5 MB、最多 4.5 MB”，别处省下的内存会被它吞掉），之后每个应用都用这一块，不会因为碎片打不开。应用打开时，开头是它的 JS 堆（manifest 的 `memory`，默认 1.5 MB），后面剩下的部分给系统组件当这个应用的“原生区”（`tos_js_native_calloc`）：0.0.15 以前拼音词库（约 1.1 MB）打开键盘时读进这里，关键盘就放掉；0.0.15 起词库编进固件、直接从 flash 读，不再占这块；应用退出时整块作废，什么都不用还。所以装多少应用、用不用键盘，系统那份内存都不变。

---

## 4. 应用包 / App package

### 4.1 目录

```
com.example.todo/              ← 包 id，反向域名，小写
  manifest.json
  app.js                       ← 设备端入口（ES2020，单文件或 import 同包模块）
  lib/*.js                     ← 可选，同包模块
  server.js                    ← 可选，服务器端入口
  assets/                      ← 图标、本地图片、字表等（图片应是灰度 JPEG/PNG）
  i18n/en.json  i18n/zh.json   ← 可选，界面文字
```

发布时打成一个 zip（扩展名 `.tpk`），包的身份是 **内容哈希**：对包内所有文件按路径排序后计算的 SHA-256。`server.js` 也计入哈希，所以设备和服务器只要哈希相同，前后端就一定是同一版。

设备和宿主拿到的是同一个包，但设备安装时只解自己要的文件：`manifest.json`、`app.js`、`signature` 和 `lib/`、`assets/`、`i18n/` 下的；`server.js`、它引用的模块（放在包根或别的目录）、Python 脚本和 `requirements.txt` 只在宿主上，不上卡。哈希照样按整个包算。
Device and host get the same package, but the device unpacks only its own files: `manifest.json`, `app.js`, `signature` and anything under `lib/`, `assets/` and `i18n/`. `server.js`, the modules it imports (at the package root or elsewhere), Python scripts and `requirements.txt` stay on the host and never reach the card. The hash still covers the whole package.

### 4.2 manifest.json

```json
{
  "id": "com.example.todo",
  "name": { "zh": "待办", "en": "To-do" },
  "version": "1.3.0",
  "runtime": 1,
  "icon": "assets/icon.png",
  "permissions": ["storage", "remote", "buzzer"],
  "remote": {
    "functions": ["lookup", "sync"],
    "cache": { "lookup": "7d" }
  },
  "sync": { "function": "sync", "every": "6h" },
  "server": { "hosts": ["api.example.com"] },
  "memory": "1.5M",
  "migrate": "lib/migrate.js"
}
```

| 字段 | 含义 |
| --- | --- |
| `id` | 包 id，设备和服务器上唯一 |
| `name` | 显示名，按系统语言取 |
| `version` | 给人看的版本号；身份以内容哈希为准 |
| `runtime` | 需要的设备运行时接口版本；设备低于它就装不了（§5.4） |
| `permissions` | 设备端能用的接口（§10.1） |
| `remote.functions` | `server.js` 导出、允许设备调用的函数 |
| `remote.cache` | 哪些函数的结果可以缓存、缓存多久 |
| `sync` | 系统后台同步时代调的函数和频率（§9.5） |
| `server.hosts` | `server.js` 能访问的外部域名白名单 |
| `memory` | 申请的 JS 堆大小，不超过系统上限 |
| `migrate` | 数据格式升级脚本，换版本后第一次运行时执行 |

---

## 5. 应用生命周期 / Lifecycle

### 5.1 设备上的目录（TF 卡）

```
/sdcard/Apps/                  每个应用一个文件夹，名字是应用 id，互不混放
  <id>/
    code/<hash>/               解开的包，只读
    code/current               当前使用的哈希（一行文本）
    code/previous              上一个哈希，回滚用
    data/                      应用自己的数据，换版本不动
    cache/                     remote.call 缓存和资源（缓存包，可整个删掉）
    queue.jsonl                离线排队的调用
/sdcard/Apps/.inbox/           手动放进来的 .tpk，开机或打开商店时安装
  inbox/                       手动放进来的 .tpk，开机或打开商店时安装
```

### 5.2 启动与更新

```
打开应用
 ├─ 运行 Apps/<id>/code/current 指向的版本（总是先用本地版本，不等网络）
 └─ 在线时后台：GET /v1/apps/<id>/manifest   If-None-Match: "<本地哈希>"
       ├─ 304：本地就是最新，什么都不传
       └─ 200：有新版本
             → 下载 /v1/apps/<id>/pkg/<新哈希>.tpk
             → 校验签名和哈希 → 解到 Apps/<id>/code/<新哈希>/
             → 写 previous、再原子改 current
             → 提示“已更新，下次打开生效”（或应用当前不在前台就直接生效）
```

- **原子**：新版本完全解开并校验通过才改 `current`。断电、断网、包损坏都只会留下一个没用上的目录。
- **回滚**：新版本启动后 10 秒内崩溃两次，自动切回 `previous`，并在桌面上标出来。
- **清理**：每个应用只留 `current` 和 `previous` 两个版本。

### 5.3 数据迁移

`Apps/<id>/data/` 和代码分开放。新版本第一次运行前，如果 manifest 有 `migrate`，先在同一个运行时里执行它，参数是旧版本号；失败就不切换，继续用旧版本并报错。

### 5.4 运行时版本不够

包的 `runtime` 大于设备支持的版本时，不下载、不切换，应用照旧用本地版本跑，桌面上标“需要升级系统”。固件 OTA 之后自动再试。

### 5.5 安装与卸载

- **从服务器**：商店应用列出 `/v1/catalog`，点安装就走 §5.2 的下载流程。
- **侧载**：把 `.tpk` 拷进 `/sdcard/Apps/.inbox/`（USB 传书或传书网页）。签名不是配对服务器的包，需要在设备上确认一次“信任这个应用”。
- **卸载**：删 `Apps/<id>/` 下的 `code/`、`cache/`、`queue.jsonl`；`data/` 询问是否保留（不保留就整个文件夹删掉）。

---

## 6. 设备运行时 / Device runtime

### 6.1 运行模型

- 引擎：QuickJS（ES2020，Promise / async、模块）。
- **一次只运行一个应用**。打开应用 = 创建一个新的 JSRuntime；退出 = 整个 JSRuntime 连同堆一起释放。
- 单线程事件循环，跑在一个独立任务里（栈 64 KB，放 PSRAM）。系统的触摸、按键、计时、远程结果都作为事件投递进来。
- 渲染、刷屏、解码、联网都在系统任务里做，JS 只是“提交积木树”和“发起请求”，不会被墨水屏刷新卡住。

### 6.2 资源上限

| 上限 | 做法 | 超过时 |
| --- | --- | --- |
| 内存 | 打开时从 PSRAM 一次划出一整块（默认 1.5 MB，manifest 可申请，系统上限 2.5 MB），用 QuickJS 的自定义分配器只在这块里分配 | 抛 `OutOfMemory`；应用没处理就结束应用并提示 |
| 单次执行时间 | `JS_SetInterruptHandler`：一个事件处理超过 2 秒就打断 | 结束这次处理并提示“应用无响应” |
| 定时器 | 最多 16 个；最短间隔 1 秒（墨水屏不需要更快） | 拒绝创建 |
| 存储 | `Apps/<id>/data/` 默认上限 16 MB，manifest 可申请更多，用户确认 | 写入失败 |

### 6.3 生命周期回调

```js
app.onLaunch(args => {})     // 打开（args：从别的应用或通知打开时带的参数）
app.onSuspend(() => {})      // 锁屏、切走之前：只存状态，不画界面
app.onResume(() => {})       // 解锁回来
app.onExit(() => {})         // 退出前最后一次存数据
```

锁屏时 JS 定时器暂停；锁屏期间的后台同步由系统做，不唤醒 JS（§9.5）。

应用被结束（切到别的应用、回桌面、锁屏深睡）时，它排着和正在跑的宿主请求一起作废（固件 0.0.7 起）：还没发的不再发，正在下的文件停下、删掉 `.part`，Promise 以“已取消”结束，联网马上让给下一个应用；传文件的连接和 Wi-Fi 扫描不受影响。0.0.6 及以前切走后下载会在后台下完，占着联网，下一个应用的请求要排在后面。应用要两种固件都能用：下次打开时先看卡上文件在不在，再决定要不要重新下。

When an app ends (switching apps, going home, deep-sleep lock), its queued and running host requests are void
(firmware 0.0.7 and later): unsent ones are dropped, a download under way stops with its `.part` removed, the Promise
ends with "已取消" and the network goes straight to the next app; transfer links and Wi-Fi scans are unaffected. Up to
0.0.6 a download kept running in the background after switching away and the next app's requests queued behind it.
Apps should work on both: on the next open, check whether the file is on the card before downloading again.

---

## 7. 界面模型 / UI model

### 7.1 声明式积木

应用把当前页面描述成一棵积木树交给系统：

```js
ui.render({
  type: "page", title: "待办", back: true,
  actions: [{ icon: "add", onTap: addItem }],
  body: [
    { type: "tabs", items: ["进行中", "已完成"], value: tab, onChange: v => { tab = v; draw(); } },
    { type: "list", rows: items.map(it => ({
        text: it.title, sub: it.due, check: it.done,
        onTap: () => toggle(it), onHold: () => remove(it) })) },
  ],
});
```

系统负责排版、按显示大小放大、分页、画按下态、选刷新方式；应用只关心“现在这一页长什么样”。

### 7.2 积木清单（runtime 1）

| 积木 | 主要属性 |
| --- | --- |
| `page` | `title`、`back`、`actions`、`body`、`footer` |
| `tabs` / `choice` | 分段选择，`items`、`value`、`onChange` |
| `list` | `rows`，按页显示，左右滑和翻页条翻页 |
| `row` | `text`、`sub`、`icon`、`thumb`、`badge`、`check`、`onTap`、`onHold`；有 `icon` 时画成设置页那种大行（黑色图形、粗体名字、灰字摘要），`pill` 是右边小胶囊 |
| `grid` | 封面网格，`cells`（`image` 卡上图片路径、`text`、`badge`），内存里缓存最近 12 张缩略图；卡上普通图片文件读加解码超过 50 毫秒的，主循环空闲时把画好的格子大小灰度存进 `TreaderOS/thumbs.pack`（打包缓存，两段各 16 MB、共 32 MB 封顶，满了清掉较旧那段，还在用的先挪到新段），按路径、大小、修改时间和格子大小认，下次直接读；打包缓存里的小图和 `fs.makeCover` 封面不存 |
| `post` | 帖子卡片（照 Treader 的小红书、微博、X 列表）：`author`、`meta`、`text`（`lines` 行）、`image`（`imageLeft` 放左边，否则在正文下面）、`foot`、`dot`、`avatar: false`（评论），一张卡不跨页 |
| `apps` | 桌面大图标网格，`items`（`text`、`icon`、`badge`、`onTap`），一行 4 个，排不下翻页 |
| 页面的 `dock` | 贴底的底栏（白底、上边一道细线），`[{text, icon, onTap}]` 最多 5 个，每页都在。0.0.22 起底栏和翻页键合成贴底的一条：左边是底栏按钮（只画图标，没有图标的才写名字），右边固定一对上下翻页键（胶囊，只有一页或到头时变灰）；没有底栏的页面这一条只有翻页键；全屏页不画翻页键。以前底栏占整条、翻页条另起一行在它上方，两条共 216 点高。应用的常用操作（搜索、刷新、检查更新、封面 / 列表、管理、Wi-Fi 传）都放底栏，右上角不放按钮。图标除了应用图标还有 search、refresh、trash、store、list、grid、light（前光关）、light_on（前光开） |
| `text` | 正文，支持段落、粗体、灰字；长文按页显示 |
| `image` | `src`（包内资源 / 远程资源 / 缓存键）、`fit` |
| `button` / `toggle` / `progress` | 常规控件 |
| `input` | 点了打开系统键盘（含拼音），`onSubmit` |
| `stack` | `row` / `column` 排列，`gap`、`align` |
| `divider` / `spacer` | 分隔 |
| `dialog` / `toast` | `ui.dialog({...})` 确认框；`ui.toast("…")` 提示 |
| 原生组件 | `reader`、`comic`、`qr`（§8） |

自由绘图用 `canvas` 积木（runtime 2，固件 0.0.12 起）：JS 只交出绘制指令（贴图块、填充 / 边框 / 图案矩形、文字），解码和绘制都在 C 里（`components/tos_ui/tos_canvas.c`），不占 JS 堆和 2 秒限额。图集（`app:` 或卡上的 JPEG / PNG）整张解成灰度加 alpha 放 PSRAM，按路径缓存一份，打开别的应用时放掉；图块按 alpha 一半二值透明、整数倍最近邻放大。新旧两帧同一位置的画布不整块比较，而是把两边的指令各算指纹、排序后配对，只在一边有的指令占的范围合起来作为刷新区（灰度，走 GL16 局部刷新）；比不了（图集、背景、切块变了）整块刷。点按事件多了画布坐标（`tos_event_t.x / y`），JS 里是 `onTap(x, y)`。坐标是屏幕像素，不跟显示大小缩放；最多 2048 条指令。设备的 `TOS_RUNTIME_VERSION` 和宿主的 `RUNTIME_VERSION` 都是 2；桌面同步时跳过 runtime 比本机高的应用，提示先更新固件。

### 7.3 渲染与刷新

1. 新树和旧树比较，算出变化的区域。
2. 按变化类型选刷新：
   - 按下态、勾选、计数这类局部小变化 → DU；
   - 换页、内容更新 → GL16；
   - 进入应用、累计若干次局刷、按住中键 0.5 秒 → GC16 定稿。
3. 按下态由系统在触摸瞬间直接画（不等 JS），JS 处理完再提交新树。
4. 应用可以提示 `ui.refresh("full")`，但不能直接选波形。

显示大小（正常 / 大 / 特大）、语言、字体由系统统一应用，应用不用管。字体：开机用 Treader 设置里选的 TF 卡字体（只读 Treader 的 NVS），没有就用卡上 `fonts/` 里排第一的 TTF，都没有用内置字体。内置字体是思源宋体可变字体的中日韩常用字子集（GB2312、JIS X 0208、KS X 1001 全部字符加源码里出现的字，约 10.5 MB，`tools/make_builtin_font.py` 生成），直接在 flash 里读。卡上的字体和内置的是同一家族（按 name 表的家族名，比如完整版思源宋体）时用内置的，内置没有的生僻字用到时才从卡上那份补（只记表位置、直接读卡几小段，查过的字记在 128 项的小表里）。字体引擎（stb_truetype）的字符→字形、字宽、轮廓位置、可变字重的变化数据位置都按需读，不整张进内存：内置字体直接查 flash；卡上字体只建一张 128 KB 的基本平面字符表和每字形 2 字节的字宽表；交给 stb_truetype 的工作字体只有 48 个槽（要画的字和它的部件，部件编号改成槽号）。板子 flash 不够放内置字体时在 `board.cmake` 里 `set(BOARD_BUILTIN_FONT builtin-ui.ttf)` 改用只有界面文字的小字体。

---

### 7.5 卡上文件 / Card files

应用读写卡上文件只用四种路径前缀：`data:`（自己的 `Apps/<id>/data/`）、`books:`（卡上书库 `books/`，要 manifest 声明 `library` 权限）、`comics:`（卡上漫画 `comics/`，要 `comics` 权限）和 `pictures:`（共享图片 `pictures/`，要 `pictures` 权限）；不许 `..`。

`books/`、`comics/`、`pictures/` 是**共享目录**：不属于哪个应用，谁有权限谁就能读写，卸载应用也不删；应用自己的东西放 `data:`。往共享目录存东西时各用一个子文件夹（比如 `pictures/小红书/`），方便认出来源。
Apps use four path prefixes: `data:` (their own `Apps/<id>/data/`), `books:` (`books/`, `library` permission), `comics:` (`comics/`, `comics` permission) and `pictures:` (`pictures/`, `pictures` permission). `books/`, `comics/` and `pictures/` are shared folders: no app owns them, any app with the permission reads and writes them, and uninstalling keeps them; an app's own files go in `data:`. Apps saving into a shared folder use a subfolder of their own (such as `pictures/小红书/`).
有 `files` 权限还能用 `card:`（整张卡，文件管理器用）。积木里的图片还能写 `app:`（固件 0.0.11 起）：应用自己包里的文件（`Apps/<id>/code/<版本>/` 下），只读、只给积木的图片用，`fs` 和 `remote.save` 不认；老固件把它当成没有图，不报错。`fs.makeCover(src, dst)` 把书的封面（EPUB 里的封面图、CBZ 的第一页或一张 JPEG / PNG）铺满裁成 300×400 灰度存成 `.cov`（`TRC1` + 宽高 + 每像素一字节），`grid` 的 `image` 直接能用。`fs.list(dir)`、`fs.stat(path)`、`fs.remove(path)` 是同步的；`fs.copy(src, dstDir, {onProgress})` 把文件或整个文件夹复制进 `dstDir`（同名改成“名字 (2)”）、`fs.removeTree(path, {onProgress})` 删掉文件或整个文件夹，都返回 Promise，在主循环里每轮做 40 ms（不卡界面），大约每半秒报一次进度，同一时间一个，应用退出就停（复制到一半的删掉），最多 2 万项，卡根不许删；`remote.save(blobRef, dest, {onProgress})` 把 server.js 用 `ctx.blob.put` 存的文件下载到卡上（先写 `.part` 再改名），返回 Promise；固件 0.0.7 起 `onProgress({done, total})` 大约每半秒报一次已收字节。

### 7.6 番茄书库 / Tomato

`apps/tomato.books`：设备上是书架、书城、搜索、下载到 `books/`、检查更新和下载更新；宿主上的 `server.js` 调 Tomato-Novel-Downloader 的接口（`/api/search`、`/api/jobs`、`/api/library`、`/download/…`、`/api/updates`，带 `x-tomato-password`），书的 TXT 存成 blob 交给设备，旧的一版删掉。下载器地址和密码是宿主面板里的应用设置（`manifest.server.settingHosts` 放行设置里填的主机），不进设备。下载器可以用宿主 compose 的 `tomato` 选项一起起，也可以填已有的（比如 Treader 那套）。点书用阅读页读；书在卡上 `books/` 里，书架应用和 Treader 也能读。

书城照 Treader（0.3.0）：男频 / 女频分类 → 榜单封面网格（第 N 名）→ 书的详情（封面、作者、在读人数、名次、简介）→“下载到书库”或“开始阅读”；番茄搜索的结果也进同一个详情页，不再点一下就下载。榜单来自 FanqieRankTracker 网站（`api/lastest/index.json` 和各分类文件，地址是宿主面板里的应用设置 `store`，默认和 Treader 一样），宿主缓存 6 小时，github.io 连不上换 jsDelivr 取同一仓库 main 分支的文件。榜单和详情的封面由宿主取图转成灰度基准 JPEG，存在应用数据 `data:store/<书号>.jpg`，最多 60 张，旧的先删；榜单网格的封面在后台一张张补，离开分类就停。

### 7.7 WEBTOON / WEBTOON

`apps/webtoon.comics`：我的漫画（订阅和卡上 `comics/<作品名>/` 里的话）、发现（排行、星期、完结、类型、搜索）、作品详情和三种订阅起点（最新一话、第一话、只等以后），检查更新一次最多下 10 话。宿主的 `server.js` 照 Treader webtoon 服务器的 `source.py` / `convert.py`：只读公开免费的话，同时最多 2 个请求、列表缓存 30 分钟、原图之间随机等 0.4～1.2 秒；一话在后台（`ctx.background`）转成整屏 684×1216 的灰度 CBZ（`ctx.image.stripPager` 在分镜空白处切），设备轮询 `episode`，存到卡上后调 `release` 让宿主删掉。看漫画用阅读页（`.cbz` 一屏一张图），看到第几页存在应用数据。语言是宿主面板里的应用设置。插件来源（Mihon、E-Hentai）不搬。

### 7.8 微读 / WeRead Web

`apps/weread.web`，不用任何私有解码（以前用非官方接口解码的 `weread.books` 已经下架、移出仓库）。搜书（`/web/search/global`，结果带阅读页网址）、简介、封面和公开目录（`/web/book/publicchapterInfos`，`price` 大于 0 是付费章节）都是网页版的普通接口，不登录也能用。正文：宿主在共享浏览器里打开网页版阅读页，挂在 `CanvasRenderingContext2D.fillText` 上记下网页画的每个字和位置，按 y 分行、按行距和行尾没写满分段，去掉零宽字符和网页量字号的字母表；从目录（DOM 里本来就有，带锁的项是没权限的）用真的鼠标点到要的那章，用右方向键翻页，网址或标题变了就是下一章。下载在宿主上排队，一本一本来；每批最多占浏览器 60 秒就放开、歇 8～20 秒（配合宿主的浏览器排队优先级），每页之间按设置停一会儿（快 / 适中 3～8 秒 / 像真人 30～90 秒）。设置里可开“每天限量”（按宿主本地日期数章，到量就等第二天）和“下载时段”（按宿主时间，可以跨半夜），等的时候任务还是下载中，原因显示在设备和面板上。碰到没购买的章节（目录带锁、没登录时的付费章节、或者抓到的字远少于目录字数的试读片段）就停，已下好的打成一本不完整的 TXT，末尾写明从哪章起没有购买。扫码登录可选：登录后把 `wr_vid`、`wr_skey`、`wr_rt` 放进浏览器，网页自己续期后的新 Cookie 存回来；还能同步书架（书架上的书按书名搜一次拿阅读页网址）。设备和宿主面板页都能看进度、暂停、继续、取消；下好的书设备取回 `books/<书名>-<书号>.txt` 后宿主删掉，没人取的留 `keepDays` 天。TXT 里每章一行章名，不是“第…章”开头的前面补“第 N 章”（阅读页只认这种行），所以 TXT 的第几章就是目录的第几项。登录时下载照常让网页报进度，看起来和人读一样；每批开始先记下原来的位置（有 API Key 用官方进度、准到章内，没有就用网页打开时停的那章），这一批完了跳回那里停几秒，网页自己把进度报回去。有 API Key 时跳回前再看一眼进度：落在这批下过的章或原来那章才跳回，落在别处说明你在手机或网页上读过，就不动。批进行中设备来问进度，给的是下载前记下的位置。小纸上读过的书可以“把小纸的进度传到微信读书”：宿主排到浏览器后在网页版翻到那一章大约那个位置停几秒，网页自己报进度（要扫码登录）；这本正在下的话，这一批完了直接回到上传的位置，不会被跳回盖掉。可选的官方接口：宿主面板设置里填微信读书 API Key（`wrk-` 开头，`weread.qq.com/r/weread-skills` 领），经 `https://i.weread.qq.com/api/agent/gateway`（`Authorization: Bearer`，参数平铺、带 `skill_version`）拿书架（`/shelf/sync`，不用扫码）、每章买没买（`/book/chapterinfo`，只显示“买到第几章”，会员书没买也可能能看，不拿来停下载）和阅读进度（`/book/getprogress`）。进度只拉不写：按 `chapterUid` 对到 TXT 的章，章内位置按偏移占字数的比例、每字约 2.7 字节估成字节偏移；设备点书时宿主连得上就问一次，比小纸上最后一次读的新、章节又不同就问要不要跳过去。官方接口拿不到正文。设备上底栏分三区：本地书架（宿主上的下载和卡上的书，封面网格或列表，管理时点书进详情删）、在线书架（微信读书书架，封面是宿主裁的 180×240 小图，后台取进打包缓存 `data:covers.pack`）、书城：顶上搜索框，下面“推荐 / 榜单 / 分类”。榜单和分类用网页版排行榜接口 `/web/bookListInCategory/<id>`（不用登录；7 个主榜要带 `rank=1`，21 个分类榜不能带），每页 20 本、按 `maxIndex` 翻页；“为你推荐”（`/book/recommend`）和书详情底下的“相似的书”（`/book/similar`）走官方接口，要 API Key，没填时设备提示去宿主面板填。应用说明里写明要领微信读书 AI 用的 API Key 才能开启全部功能。官方接口只能读书架，书的详情页“加入微信读书书架”走网页：宿主在浏览器里打开这本书、用真的鼠标点阅读页顶栏的“加入书架”（`.readerTopBar_addToShelf`），点完按钮文字变了才算成功（要扫码登录）；设备每 4 秒问一次结果，成功后同步一次在线书架。不做移出书架。

WeRead Web, with no private decoding (the old `weread.books`, which decoded through unofficial interfaces, is retired and gone from the repository). Search (results carry the reader
address), intro, cover and the public contents (`price` above 0 marks paid chapters) are the web site's ordinary
interfaces and work signed out. The text comes from the web reader opened in the shared browser: a hook on
`CanvasRenderingContext2D.fillText` records each character the page draws, rebuilt into lines by y and paragraphs by
line gap and short line ends. Downloads queue on the host one book at a time, each batch holding the browser for at
most 60 s; an unpurchased chapter stops the book and what is done becomes an incomplete TXT. The QR sign-in is
optional and adds purchased chapters and the shelf.

### 7.8.1 晋江文学 / JJWXC

`apps/jjwxc.books`，独立的 tpk，界面照番茄书库（书架、书城、榜单封面网格、详情、搜索、检查更新），和番茄书库共用卡上 `books/`，一本书一个 TXT（`books/<书名>.txt`，重名加书号尾号）。宿主 `server.js` 调晋江 App 的非官方接口（请求头带 App 的 UA 后缀 `/JINJIANG-Android` 和 `versiontype: reading`）：书城是 App 首页榜单、今日限免、最新完结和五个 TOP100，缓存 6 小时；搜索可按书名或作者。正文、登录密码和签名用 App 里固定的 DES 钥匙，宿主的 Node（OpenSSL 3）不再提供 DES，`des.js` 是纯 JS 实现，和标准向量、pyDes 核对过；被加密的回复体按回复头的 accesskey、keystring 算钥匙解开。下载在宿主后台一章一章取（章间随机等 1～2.5 秒，不并发），每章存在宿主 `dl/<书号>/`，拼成一个 TXT 交给设备；分章文件留 30 天，追更只取新章。免费章不用登录；VIP 章要登录且只下账号买过的，没买的、锁住的章只留章名和一行说明，买了再下载会补上。登录：设备上扫码（手机晋江 App 扫），或者在宿主面板这个应用的页面用账号密码（密码只用来换 token，不保存；晋江要验证设备时发验证码到邮箱或手机）。token 只存在宿主的应用数据里，不进设备。接口改版后可能失效。

JJWXC: a separate tpk laid out like Tomato, sharing `books/` on the card with one TXT per book. The host calls the
JJWXC app's unofficial interfaces with the app's headers; the store (front-page lists, free today, newly finished and
five TOP100 lists) is cached for six hours. Text, passwords and signatures use the app's fixed DES key; `des.js` is a
plain-JS DES (OpenSSL 3 in the host's Node no longer offers it), checked against the standard vector and pyDes.
Downloads fetch one chapter at a time on the host (1 to 2.5 s apart), keep chapters under `dl/<id>/` for 30 days so
updates fetch only new ones, and hand the device one TXT. Free chapters need no sign-in; VIP chapters come down only
when bought, others keep their title and a note. Sign-in is a QR code on the device or an account and password on the
host panel (used once for a token, never kept); the token stays on the host.

### 7.8.2 起点中文网 / Qidian

`apps/qidian.books`，独立的 tpk，界面照晋江文学（书架、书城、榜单封面网格、详情、搜索），和番茄书库共用卡上 `books/`，一本书一个 TXT。只做免费章节，不登录。宿主 `server.js` 用普通请求打开起点手机版网页（m.qidian.com，手机浏览器的 UA），只读页面里带的数据 `vite-plugin-ssr_pageContext`：九个榜单按分类各取前 20 本（分类写在网址里，`/rank/<榜>/catid<号>/`），缓存 6 小时；搜索取第一页 20 本；目录里每卷标着免费还是 VIP。要页面脚本签名的接口（榜单翻页、加载更多）不用；起点要求浏览器验证（回 202）时直接报错，不绕过，也不用共享浏览器。下载在宿主后台一章一章取（章间随机等 1～2.5 秒，不并发），只请求免费卷的章，每章存在宿主 `dl/<书号>/`，拼成一个 TXT 交给设备，书末写一句还有几章 VIP 没下载；再下载只取新的免费章，拼好的整本覆盖卡上的旧文件（前面的章不变，阅读进度不受影响）。检查更新只比免费章节数（新章节几乎都是 VIP，不算），一本一个目录请求、间隔一秒；检查时设备把书架上的书号发给宿主，这些书的分章文件算“刚用过”，下载和检查都没碰过 30 天的才删，所以书在书架上就一直能增量更新，删了的从头下载。封面按书号取 `bookcover.yuewen.com` 的 300×400 图，转灰度。网页改版后可能失效。

Qidian: a separate tpk laid out like JJWXC, sharing `books/` on the card; free chapters only, no sign-in. The host
opens the Qidian mobile pages with plain requests and reads only the data they embed: nine rankings by category (top 20
each, the category in the address), first-page search and the contents with each volume marked free or VIP.
Interfaces that need a page-script signature are not used; a browser check (HTTP 202) is reported, not worked around,
and the shared browser is not used. Downloads fetch only chapters in free volumes, one at a time 1 to 2.5 s apart, and
end the TXT with a line counting the VIP chapters left out; later downloads fetch only new free chapters and replace
the file whole. Update checks compare free chapter counts only and mark the shelf's chapter files as just used, so only
files neither downloaded nor checked for 30 days are removed. Covers come from `bookcover.yuewen.com` by book id.

### 7.8.3 懂球帝 / Dongqiudi

`apps/dongqiudi.news`，独立的 tpk，界面照虎扑：顶上新闻分类（取自懂球帝手机网页首页里带的数据，一天一次，取不到用内置的一份），下面新闻卡片（灰度封面、时间、评论数，视频标出来）和“加载更多”。宿主不定时拉，设备点什么才取什么，全是普通请求，不登录、不用浏览器：列表用懂球帝网页自己用的分类接口（`api.dongqiudi.com/app/tabs/…json`，带下一页地址，只认这个接口的地址），第一页缓存几分钟；文章打开手机网页的文章页、读 `window.__INITIAL_STATE__` 里的 `articleContent`，带图的正文连同灰度图片做成 EPUB，只有文字（不超过 5000 字）的直接把段落交给设备，视频文章只放封面和提示；评论用 `/v2/article/<编号>/comment`，只给用户名、赞数、时间和文字，不给 IP 属地。宿主缓存只是短时中转（文章半小时，有条数和大小上限），面板页能清空。接口和页面改版后可能失效。

Dongqiudi: a separate tpk laid out like Hupu: news tabs from the mobile home page's embedded data (daily, with a
built-in fallback), news cards and "load more". Fetched on demand with plain requests, no sign-in or browser: lists
from the site's own tab interface (only its next-page addresses accepted), articles from the embedded
`articleContent` (pictures make an EPUB, text-only bodies go to the device as paragraphs), comments as text without IP
location. The host cache is a short stopover.

### 7.8.4 天气 / Weather

`apps/weather.now`，独立的 tpk。宿主用 Open-Meteo（免费、不用密钥）查地名（中文，最多 10 个，带省份和国家）和天气（当前、接下来 12 小时、未来 7 天），只在设备要时查，同一地点 10 分钟内不重复请求；WMO 天气代码换成图名和中文（夜里的晴和少云用月亮版），风速换成风向和风力等级。设备上保存最多 12 个地点，每个地点的天气存在 `storage` 里，没联网也能看上次的，打开时超过一小时就顺手更新；底栏“搜索 | 更新 | 切换”。13 种天气图（3:4 灰度 PNG）放在应用包 `assets/` 里，用 `app:` 路径直接显示（固件 0.0.11 起），不用联网；老固件不认 `app:`，按 `os.info().version` 换成纯文字的写法。

Weather: the host asks Open-Meteo (free, no key) for Chinese place search and the forecast (now, 12 hours, 7 days)
only on request, caching a place for ten minutes; weather codes become picture names and Chinese. The device keeps up to
12 places with their last weather for offline viewing, updating on open when over an hour old, under a "搜索 | 更新 |
切换" dock. Thirteen weather pictures ship in the package and show through `app:` paths (firmware 0.0.11); older
firmware gets a text-only layout chosen by `os.info().version`.

### 7.8.5 地图 / Map

`apps/tools.map`，独立的 tpk（runtime 3）。设备没有 GPS，也不导航：搜一个地点看它在哪、周围有什么，或者查两个地点之间怎么走。数据都来自 OpenStreetMap，不用注册、不用 key：搜地点和长按“这是哪里”用 Photon（中文、日文、韩文地名比 Nominatim 准），底图用 OSM 瓦片；路线用 OSRM：默认是 FOSSGIS 维护的 `routing.openstreetmap.de`（openstreetmap.org 网页查路线用的也是它，全球数据），步行、骑车、开车各一个实例，没有公交换乘。这几个地址都能在宿主设置里换成自建的服务（自建 OSRM 直接接 `/route/v1`，三种走法共用）。宿主照公共服务的规矩做：带应用标识，搜索和路线各自每秒最多一次、只在用户点了才查、同样的问题一天内不再问，瓦片同时最多两路、缓存在宿主上（30 天后重取，超过上限先删最旧的）。出图不用浏览器：纯 JS 解 PNG（含调色板），256 像素瓦片放大 2 倍拼成一屏（墨水屏点距细，原尺寸的路名太小）。灰度按颜色分：OSM 样式里各级道路是粉、橙、黄等浅色，直接按亮度转灰会和底色糊在一起，所以暖色浅色一律成白、路的描边压黑，水面中灰、绿地浅灰，其余拉开对比（底色白、建筑中灰、字黑）。再画选中地点的大头针、收藏的小圆点、比例尺和右下角的放大缩小按钮，交给 `ctx.frame` 编成 TFRM。

点“搜索”先到搜地点页：输入新的（系统键盘不带候选，从空白开始）、查路线，或者点最近搜过的 10 个词直接搜。

查路线页选起点、终点（地图上标着的地点、收藏、最近看过，或者现搜一个）和走法。宿主调 `route`：查 OSRM，把路线存到 `routes/<id>.json`（留最近 100 条），回给设备 id、全程距离、用时、能装下整条路线的视图和逐段说明（OSRM 的转向按系统语言写成一句话）。之后设备每次要画面都带上这个 id，宿主把路线画成白边粗黑线、起点是白心黑圈、终点是大头针，所以平移、缩放、最近画面和离线保存里都有路线。看路线时底栏是路线说明、离线保存、查路线、列表；“回到地点”回到整条路线；说明里点一段把地图挪到那里放大。看路线时点“离线保存”存整条路线：总览那一屏，加上沿线放大的屏（宿主从 16 级往下挑第一个不超过 40 屏的级别，按四分之一屏的间隔沿线取点算出经过哪些屏；OSM 公共瓦片不欢迎大量下载，所以有上限）。离线保存的屏都按同一种网格编号（每级以保存中心为 (0, 0)，第 (i, j) 屏的中心是中心加 (i·W, j·H)），一片地方是 3×3，路线的屏列在 `cells` 里，设备按位置换算找屏。离线时打开这条路线先看总览，放大到沿线那级，点靠边翻到相邻存了的屏，路线说明照样能看，点一段跳到存着的那一屏。

设备上地图是整屏 `frame` 加一行说明和底栏（收藏、离线保存、搜索、列表）。地图里画着按钮：右下角一列回到地点（回到这个地点刚打开时的位置和级别）、放大、缩小（系统底栏没有减号、定位图标）；这一列连同周围整块只当按钮用，点在里面不会挪地图。设备按同样的位置认点击，离线保存的画面里也有，用不了的是灰的，高度按显示大小算好，老固件排版高度对不上时自动矮一点重来。点地图把那一点挪到中间，宿主用 `copy` 让设备搬动旧画面、只补新露出来的部分；长按问这是哪里。

三种东西分开存：
- **收藏**存在宿主的 `kv` 里，设备和面板共用一份，设备留一份名单（没联网也能列出来，点了直接开地图、不用再搜）；宿主面板能管理收藏，也能在电脑上搜好直接收藏。加、删收藏要联网。宿主改了名单不会通知设备，所以设备在打开应用、回到首页、停在首页时每分钟和点右上角刷新时去拉一次，名单没变不重画。
- **离线保存**（地图底栏）：宿主在后台以当前位置为中心画 3×3 屏、当前级别和放大一级（`offlineStart`，每屏一张独立关键帧），设备边问进度（`offlineStatus`）边下到 `data:off/<id>/`，一个地点约 1.5～2 MB。离线页点画面靠边翻到相邻一屏，地图上的放大、缩小在两级之间切，“联网看”回到在线地图。只有用户在首页“管理”里能删，不自动清理。
- **最近看过的画面**：在线地图停下 4 秒后宿主另画一张关键帧存到 `data:recent/`，最多 20 屏，多了先删最旧的。

联网失败时先找离线保存里覆盖这个位置的那一屏，再找最近看过的同一屏，都没有才报错。显示大小变了，画面尺寸对不上：最近看过的开应用时直接删，离线保存的标出“要重新保存”。

Map: a standalone tpk (runtime 3). The device has no GPS and does not navigate: look a place up to see where it is and
what is around it, or find how to get between two places. All data comes from OpenStreetMap with no sign-up or key: Photon for search and the long-press
"what is here" (better than Nominatim on Chinese, Japanese and Korean names) and OSM tiles for the map; both addresses
can point at self-hosted services. Routes use OSRM: by default FOSSGIS's `routing.openstreetmap.de` (also behind
openstreetmap.org's directions, worldwide), one instance each for walking, cycling and driving, with no public
transport; a self-hosted OSRM takes `/route/v1` directly for all three modes. The host follows the public services' rules: an app identifier, at most one search a
second and only when Search is pressed, repeats answered from memory for a day, at most two tile connections and a host
tile cache (refetched after 30 days, oldest dropped past the limit). No browser: plain-JS PNG decoding, 256-pixel tiles
enlarged twice into one screen. Gray is chosen by colour: OSM draws road classes in light pinks, oranges and yellows that
blur into the background when grayed by brightness, so warm light colours become white with black casings, water mid
gray, green light gray, and the rest is stretched (white background, mid-gray buildings, black text). A pin, favourite
dots, a scale bar and zoom buttons in the bottom-right corner are added and `ctx.frame` encodes the result.

Search opens a search page: type a new query (the system keyboard has no suggestions and starts empty), find a
route, or tap one of the last 10 queries.

The route page takes a start and an end (the place marked on the map, favourites, recent places or a fresh search)
and a mode. The host's `route` asks OSRM, keeps the line in `routes/<id>.json` (the last 100) and returns the id,
distance, time, a view fitting the whole route and the steps (OSRM's maneuvers written as sentences in the system
language). The device sends the id with every screen request and the host draws a thick black line with a white edge,
a ring at the start and the pin at the end, so panning, zooming, recent screens and offline saves all carry the
route. While a route shows the dock has directions, save offline, route and list; back-to-place returns to the whole
route; tapping a step moves the map there, zoomed in. Saving offline on a route keeps the whole route: the overview screen plus closer screens
along the line (the host picks the first level from 16 down that needs at most 40 screens, sampling the line every
quarter screen; the public OSM tiles do not welcome bulk downloads, hence the cap). Every offline save numbers its
screens on one grid (each level has the save's centre as (0, 0) and screen (i, j) centred at the centre plus
(i·W, j·H)); an area is 3×3 and a route lists its screens in `cells`, which the device maps positions onto. Offline,
the route opens on its overview, zooms to the line's level, turns to neighbouring saved screens on edge taps and keeps
its directions, a step jumping to its saved screen.

On the device the map is a full-screen `frame` with a caption and a dock (favourite, save offline, search, list). Buttons
are drawn into the picture: back-to-place (the view the place opened with), zoom in and zoom out in the bottom-right
corner (the dock has no minus or locate icon); the whole column and its surroundings belong to the buttons, so taps
there never pan. The device recognises taps at the same spots and offline screens carry them too, with unusable ones
gray, sized for the display size and retried shorter when older firmware lays it out differently. A tap moves that spot
to the middle and the host uses `copy` so only the new strip is sent; a long press asks what is there.

Three things are kept apart:
- **Favourites** live in the host's `kv`, shared by devices and the panel; the device keeps a copy of the list (shown
  offline, opening the map without a new search). The host panel manages them and can search and add from the
  computer. Adding and removing need the network. The host cannot tell the device
  about changes, so the device fetches the list on opening, on returning home, every minute while home shows and from
  the refresh button, redrawing only when it changed.
- **Save offline** (map dock): the host draws 3×3 screens around the current position at the current zoom and one level
  in, in the background (`offlineStart`, one standalone keyframe per screen), and the device downloads them as it polls
  (`offlineStatus`) into `data:off/<id>/`, about 1.5-2 MB a place. The offline page turns to the neighbouring screen on
  a tap near an edge, zooms between the two levels and returns online with "联网看". Only the user deletes them (Manage
  on the home page); nothing cleans them up automatically.
- **Recent screens**: four seconds after the online map rests the host draws a keyframe kept in `data:recent/`, 20 at
  most, oldest dropped first.

When the network fails the device looks for an offline save covering the position, then a matching recent screen, and
only then reports the error. A display-size change breaks the picture size: recent screens are deleted when the app
opens and offline saves are marked to be saved again.

### 7.8.6 PDF 阅读 / PDF Reader

`apps/tools.pdf`，独立的 tpk（runtime 3）。设备画不了 PDF（固件里没有 PDF 渲染器，flash 和内存也放不下），所以由宿主画：宿主用自己的浏览器跑 pdf.js（随应用带着：legacy 构建、CMap、标准字体、JPX / JBIG2 解码，Apache-2.0，许可证在 `pdfjs/LICENSES/`。这些文件由 `tools/pdfjs_bundle.py` 拼成一个 gzip 归档、切成不超过 240 KB 的 `pdfjs/part-NN.bin`，宿主第一次用时拼回来解开：设备装应用时要把包里每个文件整块解出来算哈希，1.3 MB 的 worker 在 PSRAM 碎了时分配不到，装不上），设备只下画好的屏。浏览器打开的是一个假网址上的空白页，pdf.js、字体表和 PDF 本身都由 `page.route` 从应用包和宿主文件里给，不上网；pdf.js 在主线程里跑（不开 Worker，所有请求都经过 `page.route`），PDF 按需一段一段读（`PDFDataRangeTransport`），大文件不用整个送进浏览器。安卓宿主的 WebView 也经 CDP 用同一套。

PDF 怎么进来：设备上点“上传”，宿主给一个一次性上传链接（`ctx.upload`，30 分钟、只收 `.pdf`、大小上限在设置里），设备同时显示二维码和完整网址，手机扫码、电脑浏览器打开都能传。设备不能把卡上的文件传给宿主，所以卡上已有的 PDF 用不了。宿主收到后查文件头、按内容去重（编号是 SHA-1 前 16 位），存到 `files/pdf/<编号>.pdf`，后台读一遍：页数、两层目录，再从均匀挑的最多 12 页定整本的左右裁切（各页有字范围靠外 15% 处那一页，加 1% 余量）和分栏位置（每页在中间 35%–65% 找最宽的无墨竖条投一票，单栏页不投，取中位数）。

三种显示方式：
- **整页**：裁掉白边，一页缩进一屏，居中。幻灯片、扫描件、图多的。
- **按屏宽**：裁掉左右白边按屏宽放大，整本接成一长条（页和页之间一条浅灰虚线），在空白行处分屏（从一屏高往上找到 60%，找不到硬切），一屏开头的空白不要。论文、正文多的。
- **双栏**：每页从分栏处切成左右两栏，各按屏宽放大，先左后右接进长条。双栏论文。

宿主按“哪本 + 显示方式 + 屏幕大小”各画一份，存成 `files/r/<键>/00000.tfrm …`（每屏一张独立关键帧），画完写 `meta.json`（屏数、每页开头在第几屏，空白页指向下一页）。第一次打开时才画，一批 6 页地占用浏览器（别的应用不用等太久），画好一屏设备就能取一屏。墨水屏上细字发灰，所以中间调压暗一点（纯白不动）。排好的总量超过设置里的上限（默认 1 GB）就从最久没打开的删，原始 PDF 不删，再打开重画；只有手动删（设备上“宿主上也删”或宿主面板）才删原始 PDF。

设备：列表是宿主上的 PDF（最近读过或传上来的在前），离线时只列卡上有的。打开时下到 `data:docs/<编号>/`，从读到的那一屏开始下（那里还没画好就等），要读的那屏和下一屏到了就能读，其余在阅读页上接着下。下好的屏记成区间表，翻到没下好的地方会提示。工具条：显示方式（换了整本删掉按新方式重下，“保留”照旧）、跳页、保留在卡上、目录、删除（只删卡上的，或宿主上也删）。卡上自动留最近读过的 5 本，多了删最久没读的那本；“保留在卡上”的不自动删。显示大小变了，自动留的直接删，保留的标“要重新下载”。阅读位置存在设备上（屏号、页号、显示方式、屏幕大小、时间），离开阅读页时和刷新列表时交给宿主；宿主上的比设备上的新（别的设备读过）就按宿主的页开始。

PDF Reader: a standalone tpk (runtime 3). The device cannot draw PDFs (the firmware has no PDF renderer and lacks the
flash and memory for one), so the host draws them: its browser runs pdf.js (shipped with the app: the legacy build, CMaps,
standard fonts and JPX / JBIG2 decoders, Apache-2.0, licences in `pdfjs/LICENSES/`; `tools/pdfjs_bundle.py` joins them
into one gzip archive cut into `pdfjs/part-NN.bin` pieces of at most 240 KB that the host joins and unpacks on first
use, because the device extracts every file whole to hash it when installing and the 1.3 MB worker fails to allocate
in fragmented PSRAM) and the device only downloads finished screens. The browser opens a blank page on a fake address and
`page.route` serves pdf.js, its font tables and the PDF from the app package and the host's files, offline; pdf.js runs
in the main thread (no Worker, so every request goes through `page.route`) and reads the PDF piece by piece on demand
(`PDFDataRangeTransport`), so large files never go into the browser whole. The Android host's WebView works the same
way over CDP.

Getting PDFs in: "上传" on the device asks the host for a one-time upload link (`ctx.upload`, 30 minutes, `.pdf` only,
size cap in the settings); the device shows the QR code and the full address, so a phone can scan it and a computer
browser can open it. The device cannot send card files to the host, so PDFs already on the card are not usable. The
host checks the header, deduplicates by content (the id is the first 16 hex digits of SHA-1), keeps the file at
`files/pdf/<id>.pdf` and takes a first look in the background: the page count, a two-level outline, and from up to 12
evenly spread pages the document's left/right crop (the page 15% in from the outside, plus 1%) and column gutter (each
page votes for the widest ink-free band in the middle 35%–65%, single-column pages abstain, the median wins).

Three modes:
- **Whole page**: margins trimmed, one page fitted and centred per screen. Slides, scans, picture-heavy files.
- **Screen width**: side margins trimmed, scaled to the screen width, the document joined into one strip (a light gray
  dashed line between pages) and cut at blank rows (searching up from one screen to 60%, cutting hard when there is
  none); blank rows at the top of a screen are dropped. Papers and text-heavy files.
- **Two columns**: each page split at the gutter, each column scaled to the screen width, left then right, joined into
  the strip. Two-column papers.

The host draws one copy per book, mode and screen size into `files/r/<key>/00000.tfrm …` (each screen a standalone
keyframe) and writes `meta.json` when done (the screen count and where each page starts, blank pages pointing at the
next). Drawing happens on first opening, six pages per turn with the browser so other apps do not wait long, and each
screen is fetchable as soon as it is drawn. Thin text looks gray on e-ink, so midtones are darkened (pure white is
left alone). Past the cap in the settings (1 GB by default) the least recently opened copy goes; the original stays and
is drawn again when opened. Originals go only when deleted by hand ("宿主上也删" on the device, or the host panel).

Device: the list shows the host's PDFs (most recently read or uploaded first), or only what is on the card when
offline. Opening downloads into `data:docs/<id>/`, starting at the screen to be read (waiting if that part is not drawn
yet); reading starts once that screen and the next are down and the rest continue while the reading page is open.
Downloaded screens are kept as a range list and a turn onto a missing one says so. The toolbar has the mode (a change
drops the copy and downloads in the new mode, keeping "keep"), go to page, keep on card, contents and delete (card only,
or the host too). The card keeps the 5 most recently read books automatically, the oldest going when there are more;
books marked "保留在卡上" are never removed automatically. When the display size changes, automatic copies are deleted
and kept ones are marked "要重新下载". The reading position (screen, page, mode, screen size and time) is kept on the
device and handed to the host on leaving the reader and on refreshing the list; a newer one on the host (another device)
decides the starting page.

### 7.9 小红书、微博、X / Xiaohongshu, Weibo, X

三个独立的 tpk（`apps/xhs.notes`、`apps/weibo.posts`、`apps/x.posts`），设备部分同一个写法：分段列表（离线能看上次的）、刷新（宿主后台取，按各自的防风控节奏）、正文和评论、看图（宿主把图转灰度装进整屏、长图按屏切，打成 CBZ，一条帖子一个文件，设备存进 `data:cache/` 用阅读页看，最多留 30 条、合计不超过 48 MB，旧的先删；列表只有文字，不下缩略图；宿主上打好的图包设备取走就删，6 小时没取走也删；工具条“存图”把当前这张存进共享图片 `pictures/小红书/`、`pictures/微博/`、`pictures/X/`，可以拿来当锁屏壁纸）、暂停时显示原因和“继续”。都用宿主的共享浏览器，不加镜像：

- **小红书**：照 xiaohongshu-mcp，真浏览器打开作者主页、`/explore`、笔记页，读 `window.__INITIAL_STATE__`，不伪造签名；防风控照 rednote 服务器（关注每轮至少隔 120 分钟、作者之间 15～30 秒、每人最多 5 条、推荐 10 分钟缓存、每天 200 次/推荐 60 次、视频跳过）；关注的作者在宿主面板里这个应用的面板页管理（加主页链接、从最近的推荐里挑作者、删除、WebDAV 备份恢复，备份文件和 Treader 的 rednote 服务器同一个 `rednote_backup.json`；设置里的“批量导入”一次并进来），登录在面板页点“去登录”用远程画面扫码，面板页显示上次看到的登录状态和今天的用量。
- **微博**：浏览器只用来拿游客 Cookie（打开 m.weibo.cn，缓存 30 分钟），之后照 weibo 服务器调 m.weibo.cn 接口（关注 uid、热门、长微博、评论）；每轮至少隔 30 分钟、用户之间 30～60 秒、长微博每天 150 次、视频跳过。关注的人在面板页管理（uid 或主页链接添加、按昵称搜索、删除、WebDAV 备份，和 Treader 的 weibo 服务器、weiboX-server 同一个 `weibox_backup.json`，特别关注标记保留）；设置里可以填登录后的 Cookie，填了就不用游客身份。
- **X**：照 x 服务器，打开 x.com/home 切分段、像人一样滚动，从页面收到的 GraphQL 回包里取（不自己调接口），去广告、转推保留原帖、长帖全文；为你推荐 120～180 分钟、正在关注 60～120 分钟各一个定时任务，夜里（默认 1:00～8:00）不刷；“正在关注”可以整个关掉。登录在面板页：“去登录”走远程画面的登录模式，登录不了可以导入 Cookie（Cookie-Editor 的 JSON、cookies.txt 或 `auth_token=…; ct0=…`），也能退出登录。

三个都由宿主按定时任务自动拉（§11.6），间隔、睡眠时段、每人条数、每天上限、图片数、保留条数都是应用设置。碰到要登录、验证码、账号被锁、429，都暂停并在面板上提示（带“去登录”），人处理好后在设备或面板页点“继续”。都只读。

### 7.10 书架和漫画 / Books and Comics

`apps/library.books` 和 `apps/library.comics` 看书看漫画只在设备上，不用宿主，在应用商店里装。漫画另带一个可选的 `server.js`，只给“传漫画”用。

- 书架：列出卡上 `books/` 里所有 TXT 和 EPUB（番茄、微信读书下载的和用电脑拷进去的都算）。最上面“继续阅读”是最近读的那本；列表可按最近读的或书名排，能搜书名（系统键盘），每本显示读到的百分比、“读完”或“未读”；“删书”点一本先弹确认，确认才删文件。阅读位置按文件名存在 `data:` 里，书从卡上没了就把它的位置一起丢掉。
- 漫画：列出卡上 `comics/` 里的系列（一个文件夹一个系列，里面每话一个 CBZ）和直接放在根上的单本 CBZ。话按自然顺序排（数字按大小比，第 2 话在第 10 话前面）。每话记看到第几页和有没有看完；系列页最上面“接着看”打开最近看的那一话，那一话看完了就接下一话。只读，不删文件。
- 传漫画（漫画 1.1.0）：一页两种传法。经宿主优化：设备调 `uploadStart` 拿一次性上传链接（`ctx.upload.create`，30 分钟、只收 `.cbz` / `.zip`、默认最大 1 GB），把 `ctx.device.base` 加路径做成二维码；手机打开宿主给的上传页传一本，宿主存进应用的 `files/uploads/`、调 `uploaded` 排队，后台一本本转：自然顺序读包里的图（`ctx.unzipFile` 按需读，跳过 `__MACOSX` 和隐藏文件），竖长条按屏切（`stripPager`），其余用 `ctx.image.comicPages` 转灰度、切白边、双页图按设置拆成两页（默认先左后右）、缩进 684×1216，打成一个 CBZ。设备点“查看宿主上做好的漫画”才去问（做的时候每 4 秒看一次进度），点一本下载到 `comics/<书名>.cbz`（固件 0.0.7 起显示进度；切走就停，回来重新点），下好调 `done` 让宿主删掉。清理：原文件转完就删，做好没取走的 24 小时后删，失败记录 24 小时后删，做好的总量超过上限（默认 2 GB）先删最旧的。老固件上切走后下载会在后台下完，下次看列表时文件在就告诉宿主删掉。直接传：系统 `ui.transfer` 原样传进 `comics/`。
- 两个都用 `ui.read` 打开系统阅读页；和番茄书库、微信读书、WEBTOON 各自的进度互不相通（各存各的应用数据）。
- 照 Treader 补齐（1.0.2）：书架默认封面网格（可切列表）；封面放在 `books/.covers/<文件名>.jpg`（番茄书库、微信读书下载时由宿主取图、转成 300×400 灰度基准 JPEG 带来）或 `.cov`（EPUB 自带的封面，书架用 `fs.makeCover` 在后台一本本做）；都没有就画文字封面；删书连封面一起删。漫画是封面网格（系列用第一话第一页，存在 `comics/.covers/`），按最近 / 名字排；系列页有“接着看”、按系列记的翻页方向（从左往右 / 从右往左）、清除进度、删除系列（先确认）；阅读时工具条“‹ 上一话 / 下一话 ›”直接接着看相邻那一话，翻过最后一页会打开工具条。
- 图库（`apps/library.pictures`）：看共享图片 `pictures/`。首页是相册（每个子文件夹一个，直接放在 `pictures/` 里的算“其它”），带封面缩略图和张数；点进去是缩略图网格；点一张用阅读页整屏看，左右翻同一相册（`ui.read` 的 `src` 给文件夹，`offset` 是第几张）；按住一张 0.6 秒，阅读页自己弹出菜单“取消 / 删除 / 设为壁纸”：“设为壁纸”由系统存进 `config.json`；“删除”再确认一次，删掉卡上文件后接着看下一张（删光了或只开了一张就关掉阅读页），删的要是当前壁纸，壁纸改成不用；只认 `pictures/` 里的单张图，漫画包里的页没有这个菜单；应用不经手，看完重新列一遍相册。
- Gallery (`apps/library.pictures`) browses `pictures/` by album with thumbnails, views pictures full screen turning through the album, and a 0.6 s hold on a picture opens a menu in the reading page: set as wallpaper (saved by the system) or delete (confirmed, then the next picture shows; a deleted wallpaper is cleared); pictures/ files only.

Comics 1.1.0 adds an optional `server.js` for its upload page: a phone scans a one-time link, the host grays, trims,
splits spreads (left to right by default) and fits each page, and the device downloads the result on a tap, telling
the host to delete its copy; uploads are removed once converted and uncollected books after 24 hours or over a 2 GB cap.
Reading needs no host. Books and Comics install from the app store. Books lists every TXT and EPUB in `books/` with a Continue row, recent or title order, title
search, the percentage reached and deletion after a confirmation; positions are kept per file name and dropped when a
book leaves the card. Comics lists the series folders and loose CBZ files in `comics/`, episodes in natural order,
each with its page and finished flag, and Continue in a series opens the last episode (or the next one once it is
finished); it never deletes files. Both open the system reading page through `ui.read` and keep their own progress,
separate from the Tomato, WeRead and WEBTOON apps.

### 7.4 系统设置 / System settings

桌面的“设置”页（只有桌面能改，0.0.15 起照 Treader 分四类，每类一页）：宿主（地址，英文键盘，没写 `http://` 自动补；配对）、显示（显示大小 正常 / 大 / 特大、文字深浅、锁屏壁纸、桌面排列）、睡眠与锁屏、关于（版本、字体、拼音词库、重启和关机）。“从宿主同步应用”在应用页底栏，没配对时变灰。宿主地址、显示大小和壁纸写进卡上 `TreaderOS/config.json`，不写 NVS。

**睡眠与锁屏**（照 Treader）：多久不碰自动锁屏（1 / 2 / 5 / 10 分钟 / 从不，默认 2 分钟）；锁屏时三选一（照 Treader）：浅睡（短按电源键回到当前页）、深睡（PMU 拉低主机使能断电，锁屏画面下面写“短按电源键开机”，短按开机重新启动）、关机（PMU 关机，长按约 1 秒开机）；`lock_mode` 0 浅睡、1 关机、2 深睡。传文件开着、应用有没回来的联网请求、后台在复制或删除时不算空闲。**抬起唤醒**（照 Treader，默认关）：浅睡锁屏前打开加速度计的运动中断（INT1，自己的引脚），等它安静下来才当唤醒源，刚睡下 80 毫秒内的晃动算放下时的余震不算，一直静不下来就只用按键；醒来把加速度计恢复成睡前的状态。深睡和关机时主机断电，拿起不会醒。存在 `config.json` 的 `lock_idle` / `lock_mode` / `pickup_wake`，JS 接口（只有桌面）：`os.power.get()` → `{idle, mode, pickup}` / `os.power.set({idle, mode, pickup})`。闹钟唤醒还没做（要在真机上调 PMU 闹钟）。

**回桌面**（0.0.22 起）：桌面每次从首页启动画好后，把屏上画面游程压缩存在 PSRAM（有对话框时不存，压缩后超过 256 KB 不存）；按 Home 回桌面首页时先把它解开、画上现在的状态栏、整页 GL16 刷上去，再启动桌面脚本，脚本画出的第一张和屏上逐字节一样就不刷，不一样照常整页 GL16（只有变了的点会动）并丢掉期间按存图点的触摸。桌面脚本（内置、源码在固件里）在编固件时用同一份 QuickJS 预编译成字节码（`tools/qjs_bytecode.c`，由 `main/CMakeLists.txt` 调用），和固件一起烧进 flash，运行时只读，开机直接载入，不占常驻内存；编固件的电脑上没有 C 编译器时只嵌源码，开机后第一次启动时现场编译并把字节码留在 PSRAM（CI 必须带编译器，发布的固件都是前一种）。卡上的应用第一次打开时编译，字节码存成 `Apps/<id>/code/app.bc`（和版本目录同级，每个应用一份，换版本、退回上一版都覆盖它，卸载随 `code/` 删掉），之后直接载入；文件头记版本目录名和 `app.js` 长度，对不上就重编。QuickJS 载入字节码几乎不做检查，而卡可能被改过，所以整份带 HMAC-SHA256，钥匙由设备钥匙（NVS）和这份固件的 ELF 哈希派生（`tos_secret_build_key`），校验不过当没有缓存、重编覆盖；换固件钥匙随之变，旧缓存自然作废。点了会换应用时（比如在桌面点应用图标），松手不再单独刷一次擦掉按下态，由新应用的整页刷盖掉。深睡唤醒同一套思路：深睡前把锁屏画面和画好的桌面首页存到卡上，醒来锁屏读进 back（屏上现状）、桌面读进 front 先刷出来。

**锁屏壁纸**：列出共享图片 `pictures/` 里（根上和下一层文件夹）的 JPEG / PNG，点一张可以先整屏“看一下”（阅读页打开单张图），再“设为壁纸”；也可以选“不用壁纸”。按电源键锁屏时壁纸等比铺满整屏（和看漫画同一种画法），没设、图删了或解不开就显示 TreaderOS。竖的、和屏幕一样大（684×1216）的灰度图最合适。JS 接口（只有桌面）：`os.wallpaper.get()`、`os.wallpaper.set(name)`，`name` 是 `pictures/` 下的相对路径，`""` 是不用。设壁纸时做好整屏缓存（TF 卡 `TreaderOS/wallpaper.tws`），锁屏只画缓存；开机发现原图大小或修改时间变了会补做。带 `pictures` 权限的应用覆盖了那张图后可以调 `os.wallpaper.refresh()`（0.0.36 起）按已经设好的那张重做，不能换图。
Lock wallpaper: Settings lists the JPEG / PNG files in `pictures/` (top level and one folder down); a tap offers a full-screen preview and "set as wallpaper", or "no wallpaper". Locking draws it filling the screen like a comic page, falling back to TreaderOS when unset, missing or undecodable. Launcher-only JS: `os.wallpaper.get()` and `os.wallpaper.set(name)` with `name` relative to `pictures/`, `""` for none. Setting it builds a full-screen cache (`TreaderOS/wallpaper.tws` on the TF card) that locking only draws; a boot that finds the source size or mtime changed rebuilds it. An app with the `pictures` permission that overwrote that picture can call `os.wallpaper.refresh()` (from 0.0.36) to rebuild from the wallpaper already set; it cannot pick another.

**Wi-Fi 照 Treader 的做法存多个**：列表加密放在卡上 `TreaderOS/wifi.bin`（`read_pico_wifi_vault`，AES-256-GCM），钥匙是 NVS `tos/wkey` 里的 32 字节随机数，单拿卡或单看 NVS 都拿不到密码。联网时按顺序试：TreaderOS 保存的（最近连上的在前）、`config.json` 里手写的、Treader 当前的网络（`rp_wifi/credentials`，只读）、Treader 卡上保存的（`treader/wifi/known.bin`，用 Treader 的 `rp_wifi/card_key` 只读）。保存了不止一个时先扫描，只连在范围里的，最多试 3 个。Wi-Fi 页可以搜索附近的网络、点一下输密码保存（`ui.keyboard`）；点一个保存的网络可以“优先使用”（排到最前，下次联网先用它，正连着别的网络时下个请求前断开换过来；`config.json` 和 Treader 的网络会连密码一起存进自己的列表，原处不动）或忘记自己保存的。JS 接口：`os.wifi.known()`、`os.wifi.scan()`、`os.wifi.save(ssid, password)`、`os.wifi.prefer(ssid)`、`os.wifi.forget(ssid)`，密码只进不出（固件 0.0.9 起有 `prefer`）。

**检查固件更新**（固件 0.0.10 起）：设置 › 版本 › 检查更新。设备直接用 HTTPS 问 GitHub 上的“最新构建”发布（`api.github.com/repos/bidabrain/treaderos/releases/tags/treaderos-latest`，地址写死在固件里，不经宿主、不带令牌，只在用户点的时候查），版本号取发布名，按数字逐段和当前版本比；有新版时显示版本号、发布说明里 `<!-- changelog -->` 标记之间比当前新的几段（`docs/CHANGELOG.md`，CI 用 `tools/release_notes.py` 写进发布说明），以及网页刷机的二维码。只查不装，不做 OTA。JS 接口 `os.firmware.latest()` 只有桌面能用，只交出发布名和说明。

Firmware update check (from 0.0.10): Settings › Version › Check for updates asks GitHub's latest-build release
directly over HTTPS (a fixed address, no host, no token, only when tapped), compares the version in its name number by
number, and when newer shows the version, the changelog sections newer than this one from between the notes'
`<!-- changelog -->` markers (written from `docs/CHANGELOG.md` by `tools/release_notes.py` in CI) and a QR code for the
web flasher. It never downloads or installs; no OTA.

**蓝牙**（0.0.26 之后，板子有蓝牙才显示）：“设置 › 蓝牙”里打开（默认关，存在 `config.json` 的 `bluetooth`）。打开后可以“搜索设备”（遥控器、键盘、鼠标排前面），点一台就连，连上自动记住；配对过的设备点开能连接或断开、设“上一页键”“下一页键”（按一下遥控器上要用的键）、忘记。上下左右、PageUp / PageDown、空格、回车本来就能翻页，认得的几种翻页器（按名字）用专门的解码；蓝牙鼠标按报告映射找出按键和滚轮，左键下一页、右键上一页、滚轮上下翻，移动不管（`nimble/hid_mouse.h`）。遥控器的翻页键交给主循环，和左右滑一样翻页（阅读、看图、列表都认）。开着时会自动连最近用的那台，掉线后按 4 秒起、最长 30 秒的间隔重试；锁屏前停掉蓝牙，醒来再起。配对密钥、配对列表和设过的键存在卡上 `TreaderOS/bt-hid.bin`，和保存的 Wi-Fi 一样 AES-256-GCM 加密（同一个 NVS 设备钥匙，按用途另派生一把），不写 NVS、不写内部 flash；没插卡时不读也不写。连续三次启动后没跑稳（启动失败或启动后崩溃重启，计数放 RTC 内存）就不再自动打开，设置页写明原因，用户再打开一次才重试。**当遥控器**：同一套 NimBLE 还能当 BLE 遥控器（HID over GATT 设备：设备信息、电量、HID 服务，键盘报告 1 加消费类报告 2，键码同 HK1box-AOSP 遥控 App 的蓝牙模式），给应用用（`os.bt.remote`，要 `bluetooth` 权限，`apps/tools.tvremote`）。开始后广播（名字在扫描回应里），电视盒子这类主机在自己的蓝牙设置里配对，用 Just Works 加安全连接、双方交换身份密钥（对方用随机地址也认得回来），密钥和连遥控器的存在同一个卡上文件里；断开后接着广播，配对过的主机自己连回。连遥控器和当遥控器两条连接可以同时在（`MAX_CONNECTIONS=2`）。应用退出时系统停掉，锁屏醒来按原来的名字接着当。实现见 `components/tos_bt`（系统接口和提供者登记）与 `components/tos_bt/nimble/`（NimBLE 的 HID 主机，改编自 read-pico-reader，来源见其 `NOTICE.txt`）。

Bluetooth (after 0.0.26, shown only on boards that have it): switched on in Settings › Bluetooth (off by default,
`bluetooth` in `config.json`). Search lists remotes and keyboards first; a tap connects and remembers the device. A
paired device can be connected or disconnected, given a previous-page and next-page key (press the key to use), or
forgotten. Arrows, PageUp / PageDown, space and enter turn pages out of the box, a few known page turners (by name) get
their own decoder, and a Bluetooth mouse turns pages with left click (next), right click (previous) and the wheel,
ignoring movement (`nimble/hid_mouse.h`). Remote page keys go to the main loop and turn pages like a swipe. While on it reconnects to the
most recent device, retrying from 4 s up to 30 s apart; locking stops Bluetooth and waking brings it back. Bond keys,
the paired list and learned keys live in `TreaderOS/bt-hid.bin` on the card, AES-256-GCM encrypted like the saved
Wi-Fi (the same NVS device key with a key derived per purpose), never in NVS or internal flash, and nothing is read or
written without a card. After three starts in a row that never ran steadily (a failed start or a crash after it,
counted in RTC memory) it stops switching on by itself, Settings says why, and turning it on by hand retries. The same NimBLE stack can also act as a BLE remote
(an HID over GATT device with device information, battery and HID services; keyboard report 1 and consumer report 2,
codes as in the HK1box-AOSP remote app's Bluetooth mode) for apps through `os.bt.remote` (the `bluetooth` permission;
`apps/tools.tvremote`). It advertises (name in the scan response), a host such as a TV box pairs it with Just Works
over Secure Connections and identity keys exchanged both ways, the keys share the card file with the remotes',
advertising resumes after a disconnect so a paired host reconnects, and both links may be up at once
(`MAX_CONNECTIONS=2`). The system stops it when the app exits and restarts it under the same name after a wake. See
`components/tos_bt` (system interface and provider registry) and `components/tos_bt/nimble/` (the NimBLE HID host and
device, the host adapted from read-pico-reader; sources in its `NOTICE.txt`).

键盘：英文布局左下角“ABC / abc”切大小写，数字符号布局左下角“#+= / 123”切第二页符号（`[]{}#%^*+=`、``\|~<>$` ``、引号和下划线），够输入常见的 Wi-Fi 密码。`ui.keyboard({title, value, placeholder, chinese})` 不经输入框直接打开键盘，返回 `Promise<string|null>`，取消得到 `null`。

### 7.14 图片解码和内存 / Picture decoding and memory

解码沿用 Treader 的 `main/book/book_image.c`：普通基线 JPEG 走 JPEGDEC 快速通道（不合格的交给 tjpgd），边解边缩到屏幕大小，只占一两 MB；普通 PNG 一行行流式处理，只占几十 KB；这两种文件不超过 8 MB 就行，分辨率不限。渐进式 JPEG、交错或 16 位 PNG 只能由 stb_image 整张解（JPEG 每像素约 5.5 字节，PNG 约 5 字节），能用的内存是公共 PSRAM 去掉 512 KB 余量，再加上**借用应用区里 JS 堆后面空着的那段**（`book_image_set_borrow`，解完就还）；一般应用（1 MB 堆）时大约能解 80 万像素的渐进式 JPEG。解不开时阅读页写出原因（尺寸、格式、要多少、能用多少），单张图再提示用“Wi-Fi 传图”重新传（上传时会转成小的基准 JPEG）。

Decoding follows Treader's book_image.c: baseline JPEG and plain PNG are scaled while decoding with little memory; progressive JPEG and interlaced or 16-bit PNG decode whole through stb_image, using common PSRAM minus 512 KB plus the borrowed idle part of the app area, given back after the decode. Failures show the reason and suggest re-sending over Wi-Fi.

### 7.13 文件管理 / Files

`apps/library.files`（`files` 权限）：从 TF 卡根目录开始看文件夹和文件（文件夹在前、自然顺序），书、漫画、图片点开用阅读页看；“选择”以后点一项弹出“取消 / 删除 / 复制”，删除再确认一次（文件夹连里面的一起删）；复制以后到别的文件夹点“粘贴到这里”。复制和删除用 `fs.copy` / `fs.removeTree` 在后台做，页面上显示进度。没有上传。

Files (`files` permission) browses the card from its root, opens books, comics and pictures in the reading page, and after "选择" copies (then pastes elsewhere) or deletes (confirmed, folders with their contents) through the background `fs.copy` / `fs.removeTree`, with progress. No uploads.

### 7.12 Wi-Fi 传文件 / Wi-Fi transfer

系统接口，任何应用都能用：`ui.transfer({title, folders: [{path, label, exts}], network})` → `Promise<{count}>`。系统盖上一整屏的传文件页（标题、怎么连、二维码、网址、收哪些目录、状态和进度条、“停止”），手机或电脑用浏览器打开设备地址，在网页上把文件传进给的目录；点“停止”（或返回键、Home）后页面关掉、服务停掉，Promise 交回这次收了几个。

- `path` 和读写文件一样查权限：`books:`（`library`）、`comics:`（`comics`）、`pictures:`（`pictures`）、`data:`（应用自己的）；`inbox:`（`Apps/.inbox`，装应用）和 `fonts:` 只有桌面能用。最多 6 个目录。
- `exts` 是扩展名数组（如 `[".txt", ".epub"]`），点开头、2～6 个小写字母或数字；网页上只收这些。文件名不许带路径、不以点开头、最多 120 字节；同名覆盖；先写 `.part` 收完再改名；一次只收一个。手机网页上传前把文件名截到 90 字节以内（保留扩展名，名字会写进上传地址，中文编码后很长）。不事先算剩余空间（大卡第一次算要扫整张分配表，很慢），卡写满就删掉半个文件、报“TF 卡空间不够”。手机约 60 秒不发数据，设备就放弃这个文件（服务一次只处理一个请求，不能一直等）；地址或请求头太长马上回错误。
- 图片（`.jpg` / `.jpeg` / `.png`，相册里的 HEIC、WebP 这类也收）默认在手机浏览器里先等比缩到设备屏幕大小（小图不放大，屏幕尺寸由设备通过 `/api/info` 告诉网页）、转灰度，存成**基准 JPEG**（目录不收 `.jpg` 才用 PNG）再传：设备解码快，不会因为图太大或是渐进式 JPEG 打不开。目录里写 `convert: false` 就传原图；不收图片的目录（应用包、书、漫画）默认不转，网页的文件选择也不加 `image/*`。
- `network`：默认 `"auto"`，有保存的 Wi-Fi 先连，连不上自动开设备热点（`ReadPico-XXXX`，口令 `readpico`，地址 `http://192.168.4.1`，页面上多一个连热点的码）；`"wifi"` / `"hotspot"` 只用那一种。
- 传的时候 Wi-Fi 不省电、不按空闲断开，电源键短按不锁屏（锁屏会关 Wi-Fi）；应用退出、切走时传文件一起停。
- 实现：`components/tos_transfer`（esp_http_server，网页 `upload.html`），联网由 `tos_net_submit_link` 负责（1 连 Wi-Fi 并保持、2 开热点、0 放开），页面在 `components/tos_ui/tos_xfer.c`。
- 用到的地方：书架“Wi-Fi 传书”（`books/`，TXT / EPUB）、漫画“Wi-Fi 传漫画”（`comics/`，CBZ）、图库“Wi-Fi 传图”（`pictures/`，JPEG / PNG）、桌面“应用”页“Wi-Fi 安装”（`Apps/.inbox`，`.tpk`，停了马上安装）。

Any app can call `ui.transfer`: the system shows a full-screen page with QR codes and the address, a phone uploads into the given folders (permission checked like file access; `inbox:` and `fonts:` for the launcher only) with the given extensions, and "停止" resolves with the count. Saved Wi-Fi first, the device hotspot as a fallback; no power saving, idle disconnect or power-key lock while it runs.

### 7.11 桌面和图标 / Launcher and icons

桌面（0.0.17 起照单色 Material 风格）：标题是按钟点的问候（早上好、下午好……），下面一条今日塔罗横条（和锁屏同一张牌，“设置 › 显示 › 桌面今日塔罗”可以关，开关存在桌面自己的数据里），再下面应用排成一行 4 个的圆角方块图标，名字在下面，一页排不下用底栏上方的翻页条（也可以左右滑）翻页。底栏是贴底的一整条，带图标的按钮：Wi-Fi（保存和搜索网络，已经从设置里分出来）；板子有前光时接着是前光开关（点一下开或关，灯泡空心是关、实心是开，亮度是 0 时开灯先调到 25%，调亮度和冷暖还在“设置 › 显示 › 前光”）；然后是应用管理（卸载、重新检查收件箱；卸载时选“卸载”只删应用、数据留着，选“删除数据”再确认一次后连 `Apps/<id>/` 整个删掉）、设置。顺序在“设置 › 桌面排列”里改：点一个应用往前 / 往后挪，“恢复按名字排”清掉；顺序存在桌面自己的数据里（`Apps/os.launcher/data/`），新装的应用按名字排在后面。刚装好的应用用确认框报一下。

图标风格（0.0.17 起）：浅灰圆角方块，中间一个黑色扁平图形，没有渐变和阴影，墨量少、切页残影少；以前是 Firefox OS 式的深灰圆形图块。manifest 的 `icon` 可以是内置图形名（`book`、`comic`、`scroll`、`picture`、`wifi`、`gear`、`apps`、`check`、`plus`、`bubble`、`heart`、`x`、`tomato`、`quote`、`download`、`app`），或照官方图标做的 `weread`（摊开的书，黑底）、`weibo`（眼睛和信号弧，浅底深图）、`xhs`（“小红书”字标，黑底，官方图标本身就是字）、`x`（黑底）；也可以是包里的图片路径（如 `assets/icon.png`，裁成圆角方块）；都没有就是通用的 `app` 图形，图块上不写字。画好的图块按图标和边长缓存在 PSRAM。底栏按钮只画深色图形。

**屏下三键照安卓**：左键返回（键盘开着时是取消）、中键 Home（回桌面首页，按住 0.5 秒是整屏 GC16 刷新）、右键向下翻页（0.0.22 起：和点底部那条的下一页键一样，翻不了时什么都不做，阅读页里是下一页；以前是“最近”，系统不跑多任务，这一下只会误按，桌面里的“最近”页现在没有入口）。阅读页（看书、漫画、大图）也一样：翻页靠点屏幕左右，左键返回时先收起工具条、目录、菜单，在正文就退出阅读页回到原来的应用。按 Home 离开阅读页时，系统先关掉阅读页、把位置交给应用（和点返回一样），再回桌面。“最近”只存在内存里、只记打开成功的应用、不含桌面；每次重读应用列表（装、卸、换卡）都去掉已经不在的，所以卸掉的应用不会出现；重新装回来的也要打开一次才回到“最近”。桌面排列里卸掉的应用一起去掉。

Keys follow Android: left is Back, middle is Home (hold 0.5 s for a full refresh), right is Recents; in the reading page left and right still turn pages, and leaving it with Home or Recents first hands the position to the app. Recents lives in memory, records only successful launches, never the launcher, and drops apps that are no longer installed on every reread of the app list.

The launcher (monochrome Material style from 0.0.17): an hourly greeting as the title, a daily tarot strip (the lock screen's card, switchable in Settings › Display and kept in the launcher's data), then rounded-square icons four per row with names below, paged with the pager above the dock (or swipes and keys). The dock is a full-width bar with icon buttons: Wi-Fi (moved out of Settings), a frontlight switch on boards with one (a tap turns it on or off, a hollow bulb when off and a solid one when on, 0% brightness goes to 25% when turned on; brightness and warmth stay in Settings › Display › Frontlight), app management and Settings. The order is changed in Settings › desktop order and kept in the launcher's data; new apps follow by name. Icons are light gray rounded squares with a flat black pictogram (no gradient or shadow, less ink and ghosting); a manifest `icon` is a built-in pictogram name (WeRead, Weibo, Xiaohongshu and X follow their official icons) or a package picture, falling back to a generic app pictogram, never text.

## 8. 原生组件 / Native components

性能要求高、已经在 Treader 里用 C 调好的功能做成原生积木，JS 只配置和接收事件：

| 组件 | 来源 | JS 用法 |
| --- | --- | --- |
| `reader` | Treader 的 `main/book`（已做：`components/tos_book` 解析和分页，`components/tos_ui/tos_read.c` 阅读页） | `ui.read({src:"books:x.txt", chapter, offset, px, saveTo, onProgress})` → `Promise<{chapter, offset, pct, px} | {error}>`：整屏打开（TXT、EPUB、CBZ 或单张 JPEG / PNG；给了 `saveTo` 目录时看图工具条有“存图”，当前这张原样存成“包名-页码”），点左边上一页、其余下一页、中间出工具条（照 Treader：第一行“上一章 / 进度条（点哪跳到那附近的章；整本只有一章时——笔记、48 KB 以内没有章节的 TXT、单篇 EPUB——按比例跳到这一章里的对应位置，百分比也按正文算）/ 下一章”，第二行“目录 / A− / A+ / 排版”；目录右上角照 Treader 有“最后一章 / 第一章”跳转按钮（目录不止一页时）；排版面板六项：行距、段距、页边距、首行缩进、下划线、空行，改了马上按当前位置重排，所有书共用，存在卡上 `TreaderOS/reader.cfg`；漫画的工具条是“‹ 上一话 / 页码条 / 下一话 ›”，`rtl: true` 从右往左翻，`prev` / `next` 为真时那两个按钮才亮，点了 Promise 带 `action: "prev" | "next"` 结束），屏下三键照安卓（左键返回），每 10 页 GC16 一次；换章或翻 5 页调一次 `onProgress`。EPUB 插图排在文字中间：分页排到一张图时只读文件头量大小（同一本书里记住），画一页之前才把这一页的图解成显示大小、别的页的先放掉，每张解之前看 PSRAM 最大空闲块够不够（图本身加 320 KB 余量），不够就画一个框，不会把内存用爆。**预读**（照 Treader）：阅读页空闲时，主循环把下一页的正文（书的文字或漫画的图）先画进一块整屏的备用缓冲区（约 416 KB，只在阅读页开着时有，最大连续块不够就不预读），翻过去直接拷过来，页脚和工具条照旧现画；换章、改字号或排版、删图时作废；下一页带插图的书页先不预读。**看图**：基线 JPEG 边解边画，按块、按面板内存的顺序直接写进屏幕缓冲区，不要整张图那么大的内存；只有原图至少是显示尺寸两倍时才缩小解码，不会先缩一半再拉回来丢清晰度。快速翻页档以后再加 |
| `comic` | Treader 的 CBZ 看图、`zip_reader`、`book_image` | `{type:"comic", src, page, onPage}` |
| `keyboard` | `tr_kbd` + `pinyin_ime`（已做，`components/tos_ui/tos_kbd.c`） | 由 `input` 积木自动调起：`{type:"input", text:标题, value, placeholder, chinese, onSubmit(text)}`；`chinese:false` 只开英文键盘（网址、密码）。键盘盖住整页，按确定才把文字交给 `onSubmit`，返回取消、不通知应用 |
| `qr` | 现有二维码生成 | `{type:"qr", text}` |

原生组件显示时接管整屏和翻页按键，系统照旧处理锁屏和中键。

---

## 9. 远程调用与内容 / Remote calls and content

### 9.1 `remote.call`

```js
const r = await remote.call("lookup", { words: ["ephemeral"] });
```

- 只能调用本包 `server.js` 导出且在 `manifest.remote.functions` 里列出的函数。
- 请求自动带上设备令牌、包 id 和**本地包哈希**。
- 返回 JSON。二进制（图片、书、CBZ）不放在 JSON 里，而是返回资源引用（§9.3）。

### 9.2 版本一致

服务器为每个应用保留最近 3 个版本的 `server.js`，按请求里的哈希选对应版本运行。哈希不在里面时回 `409`，设备立即触发更新（§5.2）；在更新完成前，这个应用的远程调用返回“需要更新”，本地功能照常。

### 9.3 资源

`server.js` 用 `ctx.blob.put(...)` 存二进制，返回 `{ "$blob": "<sha256>", "size": …, "type": "image/jpeg" }`。设备在需要显示时 `GET /v1/apps/<id>/blob/<sha256>`，按哈希存进 `Apps/<id>/cache/`，同一资源只下载一次。大文件用 `remote.download(ref, "data:books/x.epub")` 直接写进应用数据目录，带进度和断点续传。

服务器处理图片的约定：缩放到屏幕宽度以内、转 8 位灰度、输出基线 JPEG，设备只解码显示。

### 9.4 缓存与离线

| 情况 | 行为 |
| --- | --- |
| 函数在 `remote.cache` 里，在线 | 调用服务器，结果按“函数名 + 参数”存缓存 |
| 同上，离线 | 返回缓存，`r.$cached = { at: 时间 }`；没有缓存则抛 `Offline` |
| 不可缓存的函数，离线 | 抛 `Offline` |
| `remote.call(fn, args, { queue: true })`，离线 | 写进 `Apps/<id>/queue.jsonl`，立即返回 `{ $queued: true }`；联网后系统按顺序补发，结果通过 `app.onQueueResult` 交回（应用不在前台就存起来，下次打开时交回） |

### 9.5 后台同步（不运行 JS）

manifest 声明了 `sync` 时，系统在后台联网时段（和固件更新检查同一个时机）直接调用该函数，把结果存成 `Apps/<id>/cache/sync.json`，并预取其中引用的资源。应用下次打开时用 `remote.lastSync()` 读取。全程不启动 JS，不占 JS 堆。

---

## 10. 安全 / Security

### 10.1 设备端权限

| 权限 | 开放的接口 |
| --- | --- |
| （默认） | `ui`、`app`、`timer`、`i18n`、读本包 `assets/` |
| `storage` | `storage.*`：只能读写 `Apps/<id>/data/` |
| `remote` | `remote.*`：只能访问配对服务器上本包的函数和资源 |
| `library` | 读写卡上的书库 `books/`（`books:` 路径，书库类应用用） |
| `comics` | 读写卡上的漫画 `comics/`（`comics:` 路径，漫画类应用用） |
| `pictures` | 读写卡上的共享图片 `pictures/`（`pictures:` 路径，存图、壁纸用） |
| `files` | 读写整张卡（`card:` 路径，文件管理器用） |
| `buzzer` | 蜂鸣器 |
| `sensors` | 加速度计事件 |
| `notify` | 在锁屏 / 桌面显示角标和一行通知 |

没有任何接口能读到 Wi-Fi 密码、服务器令牌、其它应用的数据或系统设置。设备不提供通用的 `fetch`；应用要访问网络，就在 `server.js` 里访问（受 `server.hosts` 限制）。

### 10.2 签名

- 应用宿主有一对 Ed25519 密钥，发布时对包哈希签名，签名放在包里的 `signature`。
- 设备配对服务器时记下宿主公钥；从服务器来的包必须验签通过。
- 侧载的包可以没有签名或用别的密钥签名，需要用户在设备上确认一次，之后按该包 id 记住。

### 10.3 服务器端

`server.js` 在宿主里以 worker 运行，按约定只用宿主给的 `ctx`（§11.2），外网请求走 `ctx.fetch`、受 `server.hosts` 限制。但 worker 不是安全沙箱：`server.js` 技术上能直接用 Node 自带的网络和文件功能，`ctx.python`、`ctx.browser` 也不受 `server.hosts` 限制。所以**宿主只运行宿主管理员自己装、信得过的应用**，这一点写进部署说明和应用开发指南 4.1。

---

## 11. 应用宿主（服务器） / App host

### 11.1 协议（`/v1`）

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| `POST` | `/v1/pair` | 设备扫码配对，换取设备令牌和宿主公钥 |
| `GET` | `/v1/catalog` | 应用目录：`id`、`name`、`version`、`hash`、`runtime`、`size`、`icon` |
| `GET` | `/v1/apps/<id>/manifest` | 支持 `If-None-Match`，一样新回 `304` |
| `GET` | `/v1/apps/<id>/pkg/<hash>.tpk` | 下载包，支持 `Range` |
| `POST` | `/v1/apps/<id>/call/<fn>` | 远程调用；请求头 `X-App-Hash`；body `{"args":…}` |
| `GET` | `/v1/apps/<id>/blob/<sha256>` | 资源，支持 `Range` |
| `GET` | `/v1/firmware` | 可选：设备固件版本信息（也可以继续走 GitHub Release） |

鉴权：除 `/v1/pair` 外都要设备令牌。

### 11.2 `server.js` 的样子

```js
export async function lookup(ctx, { words }) {
  const out = [];
  for (const w of words) {
    const html = await ctx.fetch(`https://api.example.com/dict/${encodeURIComponent(w)}`).then(r => r.text());
    out.push({ word: w, meaning: parse(html) });
  }
  return { items: out };
}

export async function sync(ctx) {
  const list = await ctx.kv.get("words") ?? [];
  return { count: list.length };
}
```

`ctx` 提供：

| 接口 | 说明 |
| --- | --- |
| `ctx.fetch` | 只能访问 `server.hosts` 里的域名 |
| `ctx.kv` | 本应用的键值存储（按设备或全局） |
| `ctx.files` | 本应用的文件目录 |
| `ctx.blob.put / ctx.image.toGray(...)` | 存资源；图片缩放、灰度、切屏 |
| `ctx.secret(name)` | 管理员在面板里填的密钥（第三方 cookie、API key），设备永远拿不到 |
| `ctx.device` | 发起调用的设备 id、语言、屏幕尺寸、显示大小 |
| `ctx.browser` | 共享浏览器里本应用的上下文（§11.3） |
| `ctx.settings` | 面板里按 manifest `settings` 声明填写的设置（§11.4） |
| `ctx.log` | 日志，面板可看 |

### 11.3 共享浏览器 / Shared browser

很多内容源只能通过浏览器读取（小红书、微博、X）。宿主统一提供一个浏览器服务，所有应用通过 `ctx.browser` 使用，不再各自打包浏览器。

```
宿主
 └─ 浏览器服务：一个 Chromium 进程（Xvfb 上有界面运行，可 noVNC 查看）
      ├─ 应用 A 的配置目录（cookie、登录状态、本地存储）
      ├─ 应用 B 的配置目录
      └─ …           每个应用一个独立的持久化上下文，互相看不到登录信息
```

```js
export async function feed(ctx) {
  const page = await ctx.browser.open("https://example.com/home");
  // 优先拦截页面自己发出的数据接口，比解析 DOM 稳定
  const data = await page.waitForResponse(r => r.url().includes("/api/feed"), { timeout: 20000 });
  const items = (await data.json()).items;
  await page.close();
  return { items };
}
```

| 设计点 | 做法 |
| --- | --- |
| 隔离 | 每个应用一份自己的浏览器资料（`Apps/<id>/browser/profile`），cookie 和登录状态分开，卸载（不留数据）时一起删；浏览器打开哪些网站**不受** `server.hosts` 限制 |
| 登录 | 面板里点“登录”，用 noVNC 打开该应用的浏览器窗口，由用户本人手动登录；宿主不保存密码，只保留浏览器里的登录状态 |
| 节奏 | 浏览器服务按站点排队：同一站点同时只开 1–2 个页面，请求之间随机间隔，可设睡眠时段；应用不能绕过 |
| 资源 | 一个 Chromium 进程、多个上下文；空闲页面自动关闭，长时间空闲的上下文释放内存；单个页面超时强制关闭 |
| 出错 | 一个站点要求验证或登录失效时，只暂停该应用的浏览器任务并在面板提示，不影响其它应用 |
| 不做 | 不做绕过验证码、Cloudflare 等人机验证的功能；遇到验证就暂停，交给用户在 noVNC 里自己处理 |

### 11.4 应用管理面板（参考 OpenWrt）/ App management panel (OpenWrt-style)

宿主自带一个网页面板，管理方式参考 OpenWrt 的软件包管理和 LuCI：

| 功能 | 说明 |
| --- | --- |
| 已安装 | 列出所有应用：名字、版本、包哈希、运行状态、占用的磁盘和内存、最近一次调用；可停用、启用、卸载 |
| 上传安装 | 网页上传 `.tpk` 包：校验格式和 manifest → 显示要申请的权限和 `server.hosts` → 确认后安装；同 id 的新版本就是升级，旧版本保留最近 3 个，可一键回退 |
| 应用源 | 可选：添加一个或多个应用源地址（一个静态的 `catalog.json` 加包文件），面板里浏览、安装、检查更新，像 `opkg update` / `opkg install` |
| 应用设置 | manifest 里声明 `settings`（分组、单行、多行、数字范围、开关、密码、下拉、时间），面板按声明自动生成设置页，像 LuCI 按配置生成表单；`server.js` 用 `ctx.settings` 读，密钥类字段只存宿主、设备拿不到 |
| 应用面板页 | `server.js` 导出 `panel(ctx)` 返回积木（文字、行、按钮、输入框、下拉、图片），按钮调 `manifest.panel.functions` 里的函数，带上页面上输入框的值；登录、关注列表、用量、备份放这里。应用给的文字只当纯文本显示 |
| 定时任务 | manifest 里声明 `schedule`，宿主按时调（§11.6），面板页上显示下次时间、上次结果，能“立即运行” |
| 共享服务 | 宿主统一提供，所有应用用同一套 `ctx` 接口：浏览器（§11.3）、图片处理、键值存储、文件、定时任务、日志、密钥；面板里能看每个服务的状态和各应用的用量 |
| 日志 | 每个应用单独的日志，可按时间和级别筛选 |
| 设备 | 配对、改名、解除配对；看每台设备装了哪些应用、什么版本 |

所有应用遵守同一套约定：同样的包格式、同样的 `ctx` 接口、同样的 `/v1/apps/<id>/…` 路径。应用之间互相看不到对方的数据、设置和浏览器登录状态。

```json
// manifest.json 里的设置声明示例 / settings declared in manifest.json
"settings": [
  { "key": "interval", "type": "number", "label": "抓取间隔（分钟）", "default": 30 },
  { "key": "cookie", "type": "secret", "label": "登录 cookie" }
]
```

### 11.6 定时任务 / Scheduled jobs

应用在 manifest 的 `schedule` 里声明要宿主按时调的函数：间隔（数字、设置项，或在上下限之间随机）、开关（一个 `bool` 设置）、睡眠时段（开关和起止时间三个设置，可以跨午夜，按容器的 `TZ`，睡醒后随机 0～15 分钟再跑）。宿主每 30 秒看一遍，到点就以 `via: "schedule"` 调用，同一个任务不重叠，函数应当马上返回（活交给 `ctx.background`）。下次时间和上次结果存在 `Apps/<id>/schedule.json`，宿主重启后接着上次的节奏。设备、面板、定时任务各自只能调自己那份函数列表（`remote.functions`、`panel.functions`、`schedule`）。宿主不开机就不拉，设备打开时看到的是最后一次拉到的。

### 11.5 部署

**一个地址、一个端口**：设备只连宿主这一个地址（一个端口，或一条 cloudflared 隧道），所有应用按路径 `/v1/apps/<id>/…` 区分。新增应用只是在面板里装一个包，不开新端口、不改设备设置；设备里也只需要填一次宿主地址并配对。

**局域网直连**（0.0.22 起，`components/tos_net` 的 `lan_check`，宿主 `host/src/lan.js`）：宿主在局域网端口（默认 8091）另开一个只放设备接口的 HTTPS，证书是宿主自己生成的 EC P-256 自签名证书。设备经平常的地址调 `/v1/lan` 拿到局域网地址、端口和这张证书，只试和自己同一网段的地址，`/v1/lan/ping` 通了才换过去，之后所有请求都走它，只认这张证书（地址是 IP，不比对名字）。局域网请求连不上时那一个请求马上改走平常的地址重发，十分钟内不再试；换 Wi-Fi、换宿主、重新配对都重新判断。Docker 宿主的局域网地址由 `LAN_ADDRESS` 给，安卓宿主由 App 每 30 秒写进 `host/lan-addr.txt`。

Docker 一键部署：宿主 + 面板（安装 / 升级 / 删除应用包、看日志、填密钥、配对设备）+ 可选 cloudflared，见 [host/README.md](../host/README.md)。也可以装安卓 App 在手机上跑同一份宿主代码（nodejs-mobile + 内置番茄下载器，浏览器用手机的 WebView，见 [host/android/README.md](../host/android/README.md)）。小红书、微博、X、WEBTOON、微信读书的抓取都在各自应用的 `server.js` 里直接做，不再需要 Treader 的 rednote / weibo / x / webtoon 服务器；番茄书库调用户自己部署的 Tomato-Novel-Downloader（地址填在应用设置里）。

---

## 12. 系统应用 / System apps

嵌在固件里，也是 JS 应用，只是有额外权限，并随固件 OTA 更新：

| 应用 | 职责 |
| --- | --- |
| 桌面 | 应用网格、角标、底部常用栏；KEY3 / 中键行为 |
| 设置 | 显示大小、语言、字体、刷新档、锁屏、睡眠、时间、关于 |
| Wi-Fi | 扫描、保存多个网络、热点配网 |
| 商店 | 配对服务器、应用目录、安装 / 更新 / 卸载、侧载确认 |
| 系统更新 | 固件 OTA |

锁屏、电源键、USB 传书、出厂自检属于系统本身，不是应用。

---

## 13. 从 Treader 复用 / Reuse from Treader

| Treader 组件 | 在 TreaderOS 里 |
| --- | --- |
| `read_pico`（BSP、EPD 时序、SD、蜂鸣器、flash HPM） | 原样复用 |
| `epdiy`、`e0470_epaper_waveform`、`continuous_du` | 原样复用 |
| `cst836u`、`sc7a20h`、`fca9555`、`sy7636a`、`read_pico_pmu` | 原样复用 |
| `read_pico_usb` | 复用，系统功能 |
| `read_pico_cache_pack` | 复用，作为 `Apps/<id>/cache/` 的存储 |
| `read_pico_wifi_vault`、`read_pico_transfer` | 复用，给 Wi-Fi 系统应用和侧载 |
| `pinyin_ime`、`read_pico_search` | 复用，给键盘和搜索 |
| `main/font`（字形缓存、内置字体） | 复用 |
| `main/book`（TXT / EPUB、图片） | 拆成原生组件 `reader` |
| 漫画看图、`zip_reader` | 拆成原生组件 `comic` |
| `components/tomato` 的联网任务、HTTP、OTA | 拆成系统服务（联网、远程调用、固件 OTA） |
| `main/app/app_loop.c`、`main/apps/*`、`tr_ui` | 不复用代码，刷新策略和交互规则作为参考 |
| `read_pico_totp`、`read_pico_weread` | 以后按需做成应用（验证器需要专门的密钥权限，另议） |

复制过来的组件保留原许可证和版权声明。

**Treader 功能 → TreaderOS 应用**

| 应用 | 设备端 | 服务器端 |
| --- | --- | --- |
| 书库 | 列表 / 网格、`reader` 组件、进度 | 可选：WebDAV 同步 |
| 番茄 / 书城 | 搜索、详情、下载进度 | 转发到番茄下载服务器 |
| 漫画 | 我的漫画、`comic` 组件 | 转发到 webtoon 服务器 |
| 小红书 / 微博 / X | 列表、详情、看图 | 转发到各自服务器 |
| 虎扑 | 列表、详情 | 抓取和解析 |
| 贴吧 | 搜吧、列表、详情、楼中楼 | 客户端接口、做 EPUB |
| Joplin | 笔记本、笔记、搜索（只读） | 读 WebDAV / Joplin Server、解密、增量同步 |
| Immich | 时间线、收藏、相册、看大图、存图（只读） | 读 Immich 接口、转灰度、打 CBZ |
| 塔罗、单词卡、待办… | 本地为主 | 可选 |

---

## 14. 开发体验 / Developer experience

- 提供 `treaderos.d.ts`，可以用 TypeScript 写，打包时转成 JS。
- 电脑上的模拟器：用 Treader `tools/page_render` 的思路，把渲染层编成主机程序，加上 QuickJS，在电脑上直接跑应用、出截图，不用真机。
- `tos` 命令行工具：`tos new`、`tos run`（模拟器）、`tos pack`、`tos publish`（推到宿主）。
- 设备开发者模式：串口打 JS 日志和报错堆栈。

---

## 15. 分阶段计划 / Phases

| 阶段 | 内容 | 验收 |
| --- | --- | --- |
| **P0 骨架** | ESP-IDF 工程；搬硬件层；开机显示、触摸、按键、锁屏睡眠 | 真机开机出画面，触摸和按键有日志，能睡眠唤醒 |
| **P1 渲染层** | 积木树 → 排版 → 差异 → 刷新策略；主机渲染工具 | C 写的示例树在真机和主机上画得一样；刷新方式按 §7.3 选 |
| **P2 JS 运行时** | QuickJS 组件、JS 堆预留区、时间上限、`ui` / `storage` / `timer` / `app` | 本地示例应用（计数器、待办）在真机跑；实测内存，修订 §3.2 |
| **P3 本地应用管理** | 包格式、哈希、侧载、桌面、版本切换和回滚 | 拷 `.tpk` 进 inbox 能装、能开、能升、坏包能回滚 |
| **P4 宿主与远程** | 宿主服务、配对、签名、清单 304、`remote.call`、资源、缓存、离线队列、后台同步 | 断网 / 联网 / 版本不一致三种情况都按 §5、§9 表现 |
| **P5 原生组件** | `reader`、`comic`、`keyboard` | 书库应用能看 TXT / EPUB，翻页速度不低于 Treader |
| **P6 系统应用与迁移** | 设置、Wi-Fi、商店、系统更新；迁移番茄、漫画、小红书、微博 | 日常使用可替代 Treader |
| **P7 发布** | CI、文档、英文、示例应用、开发工具 | 公开发布第一个版本 |

**现状**：P0–P5 已完成；P6 除了设备上的固件在线更新，其余都已完成（番茄、微信读书、WEBTOON、小红书、微博、X 和书架、漫画、图库、文件管理都是应用）；P7 的 CI 发布、文档和示例应用已做，英文界面和应用签名校验还没做。

P0–P2 是可行性验证：如果 P2 实测 JS 堆和原生组件在 8 MB PSRAM 里放不下，回到本文档调整（缩小积木集、改用更小的引擎或减少常驻缓存）再往下走。

---

## 16. 待定问题 / Open questions

1. **服务器跑 `server.js` 用什么**：已定 Node.js，每个应用一个 worker（见 §11）。
2. **签名是否必须**：包里预留了 `signature`，设备和宿主暂时都不校验；社区应用靠审 PR 和“只装信得过的”来把关。
3. **分区表是否保持和 Treader 一致**：已定不一致，TreaderOS 用自己的单程序分区表，第一次安装擦除（§3.1）。
4. **语言**：Treader 是中英文两版固件；TreaderOS 建议做成一个固件、设置里切换语言（内置字体已覆盖中英文），应用用 `i18n/` 自带翻译。
5. **验证器这类需要硬件密钥的应用**：是否开放 `keystore` 权限，还是做成系统功能。
6. **许可证**：系统代码和官方应用 Apache-2.0；社区应用随仓库也用 Apache-2.0（见 CONTRIBUTING.md）。
7. **项目名**：TreaderOS 暂作仓库名；对外产品文案写“小纸 Pico / Read Pico 和 Metalio E-Ink4-Plus”。
