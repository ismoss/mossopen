# TreaderOS 应用开发指南 / App developer guide

这份文档写给想给 TreaderOS（跑在小纸 Pico / Read Pico 和 Metalio E-Ink4-Plus 上）做应用的人：从零开始，做一个应用要写什么、设备上能用哪些界面积木和接口、宿主（NAS 上的 Docker）能提供哪些能力、TF 卡和宿主上的文件放在哪、怎么读写、怎么打包安装。设计背后的理由在开发仓的设计文档里。

This guide is for anyone building apps for TreaderOS on Read Pico and Metalio E-Ink4-Plus, from scratch: what an app consists of, the UI blocks and device APIs, what the host (Docker on a NAS) provides, where files live on the TF card and the host and how to read and write them, and how to package and install. The reasoning behind the design lives in the design document in the development repository. The guide is written in Chinese; the code samples and API names read the same in any language.

完整的例子看 [官方应用](../apps/README.md)（每个都标了适合参考哪方面）；写好了想放进仓库，见 [CONTRIBUTING.md](../CONTRIBUTING.md)。

For complete examples see the [official apps](../apps/README.md), each marked with what it is a good reference for; to
contribute yours, see [CONTRIBUTING.md](../CONTRIBUTING.md).

---

## 1. 先弄清几件事 / The basics

- **一个应用 = 一个 `.tpk` 包**（zip）。同一个包既装到设备上，也装到宿主上：设备跑 `app.js`（界面和本地逻辑），宿主跑 `server.js`（联网、下载、转图、用浏览器这类重活）。两边按包的内容哈希对版本，永远一致。只有 `app.js` 没有 `server.js` 的应用只在设备上跑，不需要宿主。
- **设备一次只跑一个应用（墓碑机制）**。切走（返回桌面、Home 键、打开别的应用）时这个应用的 JS 就停了，内存整块还回去；要留下的东西必须先存进自己的数据（`storage` 或 `data:` 目录），下次打开从那里恢复。设备上没有后台 JS；要在后台跑的事放到宿主的 `server.js` 里。
- **界面是声明式的**：应用不画像素，只交一棵“积木树”（`ui.render({...})`），系统负责排版、分页、墨水屏刷新。书、漫画、图片、键盘、传文件这类整屏的东西由系统提供原生页面（`ui.read`、`ui.keyboard`、`ui.transfer`）。
- **墨水屏**：刷新慢、灰度少（16 级）。少用灰色大块、少频繁重画；状态变化用局部刷新（系统自动比较前后两棵树，只刷变了的地方）。
- **离线优先**：设备经常不在网。应用打开时应该能用上次存下的数据，联网失败给一句能看懂的提示，不能崩。

Key ideas: one `.tpk` per app, installed on both device and host (device runs `app.js`, host runs `server.js`, matched by content hash); one app runs at a time on the device and is fully stopped when you leave (persist state first); the UI is a declarative block tree rendered by the system; e-ink is slow and gray-limited; design offline-first.

---

## 积木总表 / Block index

做应用能用的全部积木和接口，一张表查完；每一项的细节在后面对应的小节。

Every block and API an app can use, in one table; details follow in the sections named.

| 在哪 / Where | 名字 / Name | 做什么 / What | 见 / See |
| --- | --- | --- | --- |
| 设备页面 | `title`、`back` | 标题、左上角返回箭头 | 3.1 |
| 设备页面 | `fullscreen` | 全屏：不画状态栏和标题栏、不留翻页条，底栏照留（固件 0.0.16 起，配 `frame` 用） | 3.1 |
| 设备页面 | `dock` | 贴底的底栏，最多 5 个 `{text, icon, onTap, disabled}`（`disabled` 变灰不能点，固件 0.0.15 起）；**应用的操作按钮都放这里**。固件 0.0.22 起底栏按钮只画图标（右边固定是翻页键），`text` 只在没有图标时显示，所以每个按钮都配一个图标 | 3.1 |
| 设备页面 | `dialog` | 确认框，最多 3 个按钮 | 3.1 |
| 设备页面 | `actions` | 右上角按钮：文字，或写 `icon` 只画图形、`disabled` 变灰（固件 0.0.17 起），刷新这类放这里；常用操作还是放 `dock` | 3.1 |
| 设备积木 | `section` | 小标题 | 3.2 |
| 设备积木 | `text` | 正文段落，自动折行、跨页 | 3.2 |
| 设备积木 | `row` | 列表行（标题、小字、右边的值、箭头、勾选） | 3.2 |
| 设备积木 | `button` | 按钮（`primary` 实心、`disabled`） | 3.2 |
| 设备积木 | `toggle` | 开关行 | 3.2 |
| 设备积木 | `tabs` | 胶囊选择（按文字宽度靠左排），多了自动换行、翻页；`value: -1` 当一排可点的标签用 | 3.2 |
| 设备积木 | `progress` | 进度条 | 3.2 |
| 设备积木 | `input` | 点了打开系统键盘 | 3.2 |
| 设备积木 | `grid` | 三列封面网格（图片或文字封面、角标） | 3.2 |
| 设备积木 | `post` | 帖子卡片：头像、作者、时间、几行正文、缩略图（左边或正文下面）、赞和评论；也当评论用 | 3.2 |
| 设备积木 | `apps` | 四列圆角方块图标 | 3.2 |
| 设备积木 | `tarot` | 今日塔罗横条，和锁屏同一张牌（固件 0.0.17 起，桌面用） | 3.2 |
| 设备积木 | `stack` | 一行并排几个积木 | 3.2 |
| 设备积木 | `qr` | 二维码 | 3.2 |
| 设备积木 | `canvas` | 画布：按坐标贴图块、画矩形、图案和文字，点按给画布坐标；小游戏、棋盘用（runtime 2，固件 0.0.12 起） | 3.2.1 |
| 设备积木 | `frame` | 远程画面：宿主算好画面（TFRM 帧），设备贴图、局部刷新、回传点按和长按；游戏、远程浏览器、看板用（runtime 3，固件 0.0.16 起） | 3.2.2 |
| 设备积木 | `divider`、`spacer` | 分隔线、空白 | 3.2 |
| 系统页面 | `ui.keyboard` | 系统键盘（含拼音） | 3.3 |
| 系统页面 | `ui.read` | 看书、看漫画、看图 | 3.3 |
| 系统页面 | `ui.transfer` | Wi-Fi 传文件到指定目录 | 3.3 |
| 设备数据 | `storage` | 应用自己的小 JSON | 3.4 |
| 设备文件 | `fs.list / stat / remove / copy / removeTree / makeCover` | 卡上文件 | 3.5 |
| 设备联网 | `remote.call / save` | 调自己的 `server.js`、下载它给的文件 | 3.7 |
| 设备其它 | `app.onBack / onKey / exit / id`、`ui.frameCaps`、定时器、`os.now / info / open` | `onKey` 接屏下左右键（固件 0.0.16 起） | 3.8 |
| 多语言 | `os.t / lang`（设备）、`ctx.t / lang`（宿主）、`i18n/<语言>.json` | 界面文字跟系统语言换（固件 0.0.28、宿主 0.4.13 起） | 3.9 |
| 宿主 `ctx` | `fetch`、`settings / secret`、`kv`、`files`、`blob` | 联网、设置、存储 | 5 |
| 宿主 `ctx` | `image.gray / size / stripPager`、`zip` | 转灰度图、切长图、打包 CBZ | 5 |
| 宿主 `ctx` | `frame.session / commit / mapInput / reset`、`blob.put(…, {ttl})` | 给 `frame` 做画面：转灰度、和上一帧比、编码 TFRM；短期 blob 到期自动删 | 5.4 |
| 宿主 `ctx` | `background / isRunning` | 后台任务 | 5 |
| 宿主 `ctx` | `browser.use / needHuman / done` | 共享浏览器、请人登录 | 5 |
| 宿主 `ctx` | `python.run / json`、`log / warn`、`via` | Python、日志、谁在调用 | 5 |
| 宿主面板 | manifest `settings` | 应用设置表单：`section`、`string`、`text`、`number`、`bool`、`secret`、`select`、`time` | 2.2、5.1 |
| 宿主面板 | `panel(ctx)` 积木 | 应用自己的面板页：`section`、`text`、`notice`、`row`、`button`、`buttons`、`input`、`select`、`toggle`、`image`、`divider` | 5.2 |
| 宿主面板 | 按钮的 `login` | 在远程画面里打开网址让人登录 | 5.2 |
| 宿主定时 | manifest `schedule` | 宿主按时调 `server.js` 的函数（间隔、开关、睡眠时段） | 5.3 |

---

## 2. 从零做一个应用 / Your first app

### 2.1 文件夹

```
apps/my.hello/
  manifest.json      ← 必须 / required
  app.js             ← 必须：设备端 / required: device side
  server.js          ← 可选：宿主端 / optional: host side
  assets/            ← 可选：图标、图片、字表 / optional: icon, pictures, tables
  lib/  i18n/        ← 可选 / optional
  *.py  requirements.txt   ← 可选：宿主端 Python / optional: host-side Python
```

设备只解 `manifest.json`、`app.js`、`signature` 和 `lib/`、`assets/`、`i18n/` 下的文件；`server.js`、它引用的模块、Python 脚本只留在宿主上，不占卡。

### 2.2 manifest.json

```json
{
  "id": "my.hello",
  "name": { "zh": "你好", "en": "Hello" },
  "description": { "zh": "一句话说清这个应用做什么", "en": "What the app does, in a sentence" },
  "version": "1.0.0",
  "icon": "bubble",
  "runtime": 1,
  "permissions": ["storage"],
  "memory": "1M"
}
```

| 字段 | 说明 |
| --- | --- |
| `id` | 3～64 个字符，小写字母、数字和 `. _ -`；设备和宿主上唯一，**发布后不要改**（改了就是另一个应用，数据不会跟过去） |
| `name` | 字符串或 `{"zh", "en", "ja", "ko"}`，桌面上显示的名字；按系统语言取，没有就用英文，再没有用中文（固件 0.0.28 起；老固件只认 zh、en） |
| `description` | **必填**。字符串或 `{"zh", "en"}`，一两句话说清应用做什么（每种语言 200 字以内）；[应用商店](https://ismoss.github.io/mossopen/store.html)用它当简介，自动检查没写就不通过。设备和宿主不读它，旧固件也不受影响 |
| `author` | 可选。作者名（40 字以内），应用商店里显示；社区应用建议写上 |
| `version` | 版本号。同一个 id 内容变了就要升版本（宿主和设备按内容哈希识别，但人看版本号） |
| `icon` | 内置图形名（见 2.3）或包里的图片路径（如 `assets/icon.png`，会裁成圆）；不写就是通用图标 |
| `runtime` | 应用要的运行时版本：`1` 是普通积木；用了 `canvas` 写 `2`（固件 0.0.12 起支持）；用了 `frame`、`fullscreen`、`app.onKey` 写 `3`（固件 0.0.16 起支持）。设备支持不了更高的版本就不装 |
| `permissions` | 见第 4 节 |
| `memory` | JS 堆大小，如 `"1M"`、`"1.5M"`、`"768K"`；不写是 1.5 MB。一般 1M 够用 |
| `remote.functions` | `server.js` 里允许设备调用的函数名（不在列表里的调不到） |
| `remote.cache` | `{"函数名": "7d"}`：这些函数的结果在设备上缓存，离线时 `remote.call` 用缓存回答 |
| `server.hosts` | `server.js` 能访问的外网域名（含子域名），其它一律拦住；写 `"*"` 是任何网站（只给事先不知道要访问哪些网站的应用）；规则、换了图床怎么办、它管不到的地方见 4.1 |
| `server.settingHosts` | 设置里填地址的键名：那个地址的主机也放行（比如用户自己的下载器地址） |
| `settings` | 宿主面板“设置”里的字段：`{key, type, label, default, help}`，类型见 5.1 |
| `panel.functions` | 应用在宿主面板上有自己的一页：`server.js` 导出 `panel(ctx)` 给积木，这里列按钮能调的函数（见 5.2） |
| `schedule` | 宿主按时调的函数（见 5.3） |
| `upload.functions` | 手机上传的文件收完后宿主调的函数（见 `ctx.upload`） |
| `clients` | 可选。配套的手机客户端，比如 `{"android": "<APK 的 https 地址>"}`：应用商店详情页多一个“下载安卓客户端”按钮。设备和宿主不读它。手机客户端怎么做见 5.5 |

### 2.2.1 应用商店 / App store

网页上的[应用商店](https://ismoss.github.io/mossopen/store.html)列出 `apps/`（官方）和 `community/`（社区）里的每个应用：图标、名字、`description`、版本、权限、`server.hosts` 里的域名、要不要宿主，以及单独的 `.tpk` 下载。它由 Pages 工作流在每次推到 `main` 时用 `tools/store.py` 生成，所以官方应用改了、社区应用的 PR 合并了，商店自动更新，不用另外申请上架。本地预览：

```
python tools/store.py -o build/site/store     # 先把 site/ 拷到 build/site
```

宿主面板也有“应用商店”标签（宿主 0.4.12 起），读的就是这份 `store/apps.json`：用户点“安装”直接装到宿主，点“检查更新”把装着的商店应用更新到商店里的新版。所以要让用户拿到新版，**改了应用就要升 `version`**：检查更新只在商店版本更高时才装，版本一样内容不同会被当成用户改过的版本跳过。列表里的 `runtime` 比宿主支持的高时，宿主先不装。

图标在商店里按设备上的样子显示：内置图形名用 `site/img/icons/` 里画好的图块，包里的图片转成灰阶、裁成圆。内置图标增加时，用 `TOS_ICONS=site/img/icons build/render-obj/render` 重画（先跑一遍渲染测试编好）。

The web [app store](https://ismoss.github.io/mossopen/store.html) lists every app in `apps/` (official) and `community/` (community): icon, name,
`description`, version, permissions, the domains in `server.hosts`, whether it needs a host, and its own `.tpk`
download. The Pages workflow builds it with `tools/store.py` on every push to `main`, so official changes and merged
community pull requests show up by themselves; there is no separate listing step. `description` is required (the
check fails without it); `author` is optional. Icons show as on the device: built-in names use the tiles in
`site/img/icons/`, bundled pictures are grayed and cropped round.

### 2.3 内置图标名

按用途分四组，表里每个名字都能直接写进 `icon`：

| 用途 | 名字 |
| --- | --- |
| 内容 | `book`（书）、`comic`（漫画）、`scroll`（卷轴）、`picture`（图片）、`library`（书架）、`ticket`（票根）、`wave`（波形） |
| 底栏动作 | `search`（搜索）、`refresh`（刷新、检查更新）、`trash`（删除）、`store`（书城、发现）、`list`（列表）、`grid`（封面网格）、`download`（下载）、`plus`（新增）、`copy`（复制）、`rotate`（旋转） |
| 设置分组（固件 0.0.15 起，本轮补齐到与系统设置同款） | `server`（服务器）、`display`（显示器）、`lock`（锁）、`info`（信息）、`clock`（时钟）、`globe`（网络）、`wifi`、`bluetooth`、`sound`（声音）、`light` / `light_on`（前光）、`type`（字体）、`contrast`（对比度）、`sliders`（滑杆）、`eye_closed`（休眠）、`power`（电源）、`text_align`（排版）、`chip` / `memory`（内存）、`radio`（无线）、`no_picture`（关闭图片）、`zap`（充电） |
| 品牌与杂项 | `gear`、`apps`、`check`、`bubble`、`heart`、`tomato`、`quote`、`app`、`folder`，以及照官方图标做的 `x`、`weread`、`weibo`、`xhs` |

图标是单色 Material 风格的浅灰圆角方块加黑色扁平图形（`x`、`xhs`、`weread` 是黑底白图形，固件 0.0.17 起；以前是圆形深灰图块）；想要自己的图标，放一张正方形 PNG / JPEG 到 `assets/` 并在 `icon` 里写路径。新增内置图形要同时改 `components/tos_ui/tos_icons.c` 的图形数组和 `GLYPHS[]` 一行，再用 `TOS_ICONS=site/img/icons build/render-obj/render` 重画商店图块（见 2.2 末）。

### 2.4 最小的 app.js（官方样板）

```js
// 一个小书签本：列表或封面网格，操作都在底栏。/ A small bookmark list: a list or a cover grid, actions in the dock.
let items = storage.get("items", []);
let grid = storage.get("grid", false);
let manage = false;

async function add() {
  const t = await ui.keyboard({ title: "加一条", placeholder: "写点什么" });
  if (t && t.trim()) {
    items.unshift({ text: t.trim(), at: Date.now() });
    storage.set("items", items);
  }
  draw();
}

function tap(it) {
  if (!manage) return;
  items = items.filter((x) => x !== it);
  storage.set("items", items);
  draw();
}

function draw() {
  const body = [{ type: "section", text: (manage ? "点一条删掉 · " : "") + items.length + " 条" }];
  if (!items.length) body.push({ type: "text", text: "还没有。点下面的“添加”。" });
  if (grid) body.push({ type: "grid", cells: items.map((it) => ({ text: it.text, badge: manage ? "删除" : "", onTap() { tap(it); } })) });
  else for (const it of items) body.push({ type: "row", text: it.text, value: manage ? "删除" : "", onTap() { tap(it); } });
  ui.render({
    title: "书签",
    back: true,
    body,
    dock: [
      { text: "添加", icon: "plus", onTap: add },
      { text: grid ? "列表" : "封面", icon: grid ? "list" : "grid", onTap() { grid = !grid; storage.set("grid", grid); draw(); } },
      { text: manage ? "完成" : "删除", icon: manage ? "check" : "trash", onTap() { manage = !manage; draw(); } },
    ],
  });
}

app.onBack(() => {
  if (manage) { manage = false; return draw(); }
  app.exit();
});
draw();
```

样板的规矩，所有官方应用都照这个来：

- **操作按钮放底栏 `dock`**（搜索、刷新、检查更新、封面 / 列表、管理、Wi-Fi 传、书城 / 发现），最多 5 个，每个配一个图标；标题栏只留返回和标题，右上角不放按钮。
- **正文只放内容**：列表、网格、选项。确认用 `dialog`，详情页的主要动作（下载、阅读）用一个 `primary` 按钮。
- **一屏放不下系统会翻页**：`text`、列表、`grid`、`tabs` 排不下都会自动分页，底部那条（底栏按钮和翻页键）每页都在。不要自己截断（比如只显示前 6 个标签）。
- **显示大小每一档都要排得下**（设置 › 显示 › 系统字体 › 系统字号，100%～200%，每 10% 一档）：长度都由系统按显示大小放大，应用不写像素；短标签、短按钮文字在 200% 也放得下。用 2.6 的电脑测试在 100%、130%、200% 各截一次图看看。
- 返回键先退出“管理”这类模式，再退出应用。

### 2.5 打包、安装

```
python tools/tpk.py pack apps/my.hello -o build/tpk
```

三种装法：

1. **Wi-Fi 安装**：设备桌面底栏中间“应用” › 底栏“Wi-Fi 安装”，手机扫码打开网页把 `.tpk` 传上去，点“停止”就装好。
2. **宿主面板**：面板“应用”页上传 `.tpk`，设备桌面“应用”页底栏点“从宿主同步应用”（固件 0.0.15 起；更早的版本在“设置”里）。有 `server.js` 的应用必须走这条（宿主要装它的服务器端）。
3. **TF 卡**：把 `.tpk` 拷进卡上的 `Apps/.inbox/`，回到桌面自动安装。

升级：同一个 id、新版本照样装，数据保留；新版本在“试用期”内连续崩溃会自动退回上一版。

### 2.6 在电脑上测

仓库里有一套主机渲染测试（`tools/render/`）：用和设备同一份渲染层、QuickJS 和包管理在电脑上跑应用、截图、断言。照着 `tools/render/apps.c` 里现有应用的测试段落加一段，就能在电脑上点按钮、翻页、看截图：

```
python tools/render/make_test_tpks.py
docker run --rm -v "$PWD:/w" -w /w -v "$PWD/sdcard/ime:/sdcard/ime:ro" gcc:14 bash tools/render/run.sh
```

截图在 `build/render/app_*.png`。宿主端的 `server.js` 用 Node 的测试跑（`host/test/*.test.js`，可以像 `covers.test.js` 那样给一个假的 `ctx`）。

---

## 3. 设备端接口 / Device APIs

设备端是 QuickJS（ES2020）。全局对象：`ui`、`storage`、`app`、`fs`、`remote`、`console`、`os`、定时器。

**限制**：每次进入 JS（启动、一次点按的回调、一个定时器）最多 2 秒，超时应用被结束；内存超过 `memory` 也会被结束；未捕获的错误只结束这个应用。长活儿拆成小段（`setTimeout`）或交给宿主。

### 3.1 页面：`ui.render(page, opts)`

```js
ui.render({
  title: "标题",            // 空字符串且没有 back / actions 的页面（比如桌面）只留状态栏
  back: true,               // 左上角返回箭头（触发 app.onBack）
  actions: [{ text: "刷新", icon: "refresh", disabled, onTap }],   // 右上角按钮，最多 3 个；写了内置图标名只画图形，disabled 变灰不能点（都是 0.0.17 起，老固件照样画文字、能点）
  body: [ /* 积木 */ ],
  dialog: { title, text, buttons: [{ text, primary, onTap }] },   // 确认框，最多 3 个按钮；出现时只有它能点
  dock: [{ text, icon, onTap, disabled }], // 贴底的底栏，最多 5 个（桌面那种），应用的常用操作都放这里；disabled 变灰不能点（0.0.15 起）
});
```

`fullscreen: true`（固件 0.0.16 起）：整页给内容用，不画状态栏和标题栏，不留翻页条（这种页面要一页放得下），也没有左上角返回，退出靠屏下返回键（`app.onBack`）；底栏照常可以放。配 `frame` 做游戏、远程画面。

标题变了系统当作“换页”（整屏刷新）；标题不变只刷变了的地方。`opts.nav: true` 强制当换页。正文太长会自动分页，用户左右滑或点翻页条翻。

`opts.keepPage` 让系统记住这个页面停在第几页：离开（点进详情、打开阅读页）再回来时翻回那一页，不跳回第一页。写 `true` 按标题记，写字符串按这个名字记（同一个标题下有几个分段时用，比如 `"list-" + seg`）。记下的页码在应用重新打开时清空。

页面自己的阅读设置（固件 0.0.36 起，每次 `ui.render` 各管各的，不写就是系统默认，不影响别的页面和别的应用）：

```js
ui.render(page, {
  keepPage: "read",
  tapTurn: true,                  // 点正文左边三分之一上一页、右边三分之一下一页（中间不翻）；按钮、行这些能点的照常是点它们
  text: { size: 1, lead: 3 },     // 这一页的 text 积木：size 比系统正文字号大几档（-3～12，一档 4 像素，0 跟系统默认档）；
                                  // lead 行距档位：0 默认（1.5 倍），1 紧凑、2 适中（1.5 倍）、3 宽松、4 很宽
  openAt: 5,                      // 第一次显示时（这个 keepPage 名字还没记过页码）翻到 body[5] 所在的页，前面的照样能往回翻
});
ui.page();   // → {page, pages, at: {block, offset}}：at 是这一页最上面是 body 第几块、从这一块文字的第几个字开始
```

- `openAt`：body 的下标（从 0 数，和你传的 `body` 数组对得上；类型写错、固件不认的积木会被跳过，下标就错开了）。只在这个页面**第一次显示**时起作用：`keepPage` 换了个新名字、或者没写 `keepPage` 的整页换新时；同一个名字接着重画（往后面接内容、刷新）照旧停在原来那页，不会被拉回去。
- `ui.page().at`：`block` 是这一页最上面那块的 body 下标；`offset` 是这一页从那块文字的第几个字开始（JS 字符串下标，只有 `text` 积木会大于 0，其他积木是 0）。页面没有正文时没有 `at`。

`openAt` 和 `ui.page().at` 配着用，就能做“从上次读到的地方打开、前面还能往回翻”的阅读页，做法见 7.1。

`text` 只管 `text` 积木（正文段落），按钮、标题、行这些不变（它们跟着系统的显示大小）。固件 0.0.47 起设置里没有单独的正文字号入口了（照 mossread 的做法）：正文跟着“设置 › 显示 › 系统字体 › 系统字号”的显示大小一起放大，页面的 `size` 在系统这一档上面再加减。`os.display.textSize()` 读系统这一档（0～3，1 是标准）、`setTextSize()` 改它，两个都还在，只为老应用保留；系统设置不再提供改它的入口，所以读到的是默认值 1。换了字号、行距后分页跟着变，原来的页码对不上：用 `at` 记下读到的字，换个 `keepPage` 名字、`openAt` 指到那个段落重开（见 7.1）。

老固件不认 `tapTurn`、`text`、`openAt`，照常显示（从第一页开始），`ui.page()` 也没有 `at`；要放调字号的按钮、或者靠 `openAt` 才能往回翻的写法，先用 `os.info().version` 判断是不是 0.0.36 起。

### 3.2 积木

| 积木 | 属性 | 说明 |
| --- | --- | --- |
| `section` | `text` | 灰色小标题 |
| `text` | `text`、`style` | 正文段落，自动折行、跨页。`style: "heading"`（固件 0.0.36 起）当章名、小节名：粗体、正文的 1.3 倍、跟着正文字号和页面的 `text.size` 走，不会单独落在页底；老固件当普通正文画。一个页面最多 32 块 `text`（0.0.36 以前是 16 块），多了的不画 |
| `row` | `text`、`sub`、`value`、`chevron`、`check`、`icon`、`pill`、`group`、`card`、`flat`、`onTap` | 列表行：标题、下面一行小字、右边的值、右箭头、勾选框（`check: true/false`）。写了 `icon`（内置图形名，见 2.3）就画成设置页那种大行：左边黑色图形（照官方配色的图标画成它的小图块），名字加粗，下面灰字；`pill` 是右边的小胶囊按钮文字（如“卸载”），点整行触发 `onTap`。`group: true` 把相邻的几行并成一块圆角卡片（行间一条内缩细线，像系统设置的分组）；`card: true` 是 mossread 那种圆角选项卡（选中画浅灰底、不画勾选框，见“系统字号”的 11 档）；`flat: true` 是不画卡片底色的平铺行（Wi-Fi 这类子页用） |
| `button` | `text`、`primary`、`disabled`、`onTap` | 按钮，`primary` 是实心 |
| `toggle` | `text`、`value`、`onChange(v)` | 开关行 |
| `tabs` | `items`、`value`、`onChange(i)` | 胶囊选择：按文字宽度从左排（选中的黑底，其余白底细框，固件 0.0.17 起；以前一行放得下时等分一行）；放不下（比如几十个分类）就排成两行，第二行最后一格是“更多 ›”，点了换下一批（系统自己换、不调 `onChange`，下面的内容不动），最多 64 个；`value: -1` 时没有选中项，当一排可点的标签用（比如书城分类） |
| `progress` | `text`、`value` | 进度条（0～100） |
| `input` | `text`、`value`、`placeholder`、`chinese`、`onSubmit(v)` | 点了打开系统键盘（含拼音）；`chinese: false` 只开英文键盘（网址、密码） |
| `grid` | `cells: [{text, badge, image, onTap}]` | 三列封面网格；`image` 是卡上图片路径（见 3.6，JPEG / PNG 或 `fs.makeCover` 做的 `.cov`），没有就画文字封面；缩略图系统缓存最近 12 张 |
| `apps` | `items: [{text, icon, badge, onTap}]` | 桌面那种四列圆角方块图标 |
| `tarot` | （无） | 今日塔罗横条：小牌面、牌名、一句讯息和日期，和锁屏是同一张牌（按日期和设备算，不联网）；时钟从没对过时不占地方。固件 0.0.17 起，老固件不认识会跳过 |
| `stack` | `items: [积木…]` | 一行里并排几个（等宽），常放两个按钮 |
| `post` | `author`、`meta`、`text`、`lines`、`image`、`imageLeft`、`avatar`、`dot`、`foot`、`onTap` | 帖子卡片（小红书、微博、X 这类内容流）：头像（名字第一个字）加粗体 `author`，下面一行灰字 `meta`（时间、图数）；`text` 正文最多 `lines` 行（默认 4，`0` 是一页放得下的全部），多出来的用省略号；`image` 是卡上缩略图路径（见 3.6），`imageLeft: true` 放左边（3:4 封面），不写放在正文下面；还没下好的图画浅灰块；`foot` 底边灰字（赞、评论）；`dot: true` 头像上画黑点（没看过）；`avatar: false` 不画头像，当评论用。一张卡总在一页里，放不下就少画几行正文 |
| `qr` | `value`、`size` | 二维码 |
| `divider` / `spacer` | `height` | 分隔线 / 空白 |

要按坐标自由画（棋盘、小游戏）用下面的 `canvas`。

#### 3.2.1 画布 `canvas`（runtime 2，固件 0.0.12 起）

```js
ui.render({
  title: "画布棋盘",
  body: [{
    type: "canvas",
    width: 512, height: 572,          // 画布大小（屏幕像素）；不写就占满
    sheet: "app:assets/tiles.png",    // 图集：一般放在应用包里（见 3.6 的 app:）
    cell: 32, scale: 2,               // 图集按 32×32 切块，画的时候放大 2 倍（一块占 64 像素）
    bg: 15,                           // 背景灰度 0（黑）～15（白）
    ops: [
      { tile: 0, x: 3, y: 4 },                              // 贴第 0 块，x、y 是格子坐标（乘 cell×scale）
      { tile: 1, px: 100, py: 37 },                         // 也可以用 px、py 给像素坐标
      { rect: [96, 128, 64, 64], gray: 8 },                 // 填充矩形 [x, y, 宽, 高]
      { rect: [96, 128, 64, 64], stroke: 0, width: 3 },     // 只画边框
      { rect: [96, 128, 64, 64], pattern: "dots", gray: 0 },// 图案：dots 抖点、lines 斜线，底下的还看得见
      { text: "HP 8", px: 100, py: 200, size: 24, gray: 0 },// 文字
    ],
    onTap(x, y) { /* 点在画布里的位置（画布坐标） */ },
  }],
  dock: [{ text: "清空", icon: "trash", onTap: clear }],
});
```

| 属性 | 说明 |
| --- | --- |
| `width`、`height` | 画布大小，屏幕像素。宽度最多正文宽（约 620），高度最多一页正文（约 970，固件 0.0.21 及以前有底栏时约 850）；不写就占满。当前页剩下的放不下就从下一页开始，画布本身不分页，超出的部分裁掉 |
| `sheet` | 图集路径（`app:`、`data:` 等，见 3.6），JPEG 或 PNG；整张解成灰度加透明缓存在系统内存里（不占 JS 堆），打开别的应用时放掉。最多约 100 万像素（比如 1024×1024）、文件 4 MB |
| `cell`、`scale` | 图集按 `cell×cell` 切块，块号从左到右、从上到下数，从 0 开始；`scale` 是放大倍数（1～4，最近邻，像素风不糊） |
| `bg` | 背景灰度 0～15，默认 15（白） |
| `ops` | 绘制指令，按顺序画，后画的盖住先画的，最多 2048 条（多的不画，串口日志里有警告） |
| `onTap(x, y)` | 点在画布里时调，`x`、`y` 相对画布左上角 |

指令：

| 指令 | 写法 | 说明 |
| --- | --- | --- |
| 图块 | `{tile, x, y}` 或 `{tile, px, py}` | `x`、`y` 是格子坐标，`px`、`py` 是像素坐标。PNG 的 alpha 小于一半的地方不画（1 位透明），单位能叠在地形上。块号越界或图集打不开时画一个占位框，应用不会崩 |
| 填充 | `{rect: [x, y, w, h], gray, radius}` | `gray` 0～15；`radius` 圆角半径（像素，可不写；固件 0.0.35 起，老固件画直角） |
| 边框 | `{rect: [x, y, w, h], stroke, width, radius}` | `stroke` 是边框灰度，`width` 粗细（像素），`radius` 同上 |
| 图案 | `{rect: [x, y, w, h], pattern, gray}` | `pattern: "dots"` 抖点、`"lines"` 斜线；墨水屏上比浅灰更容易看出“可移动范围”这类高亮 |
| 文字 | `{text, px, py, size, gray}` | 系统字体，`size` 12～96 像素；整行在画布里才画 |

要点：

- **坐标是屏幕像素，不跟“显示大小”缩放**（画布内容是应用自己排的）。
- **手指点的格子别太小**：屏幕宽约 59 毫米、684 像素，32 像素只有 2.8 毫米，点不准。可点的格子至少 64 像素（约 5.5 毫米），一屏放不下的地图做成能平移。
- **局部刷新**：每次 `ui.render` 系统拿新旧两份 `ops` 比较（按内容配对，顺序不算），只刷变了的指令占的那块；画的是灰度，用灰度局部刷新，比按钮那种黑白快刷慢一些（约几百毫秒），残影多了按中键长按整屏刷。
- **绘制不占 JS 的 2 秒**：`ui.render` 只交出指令，解码和画都在系统里做；但几千条指令的对象也是在 JS 里建的，别每次都重建一份很大的数组再改一点，能复用就复用。
- **要在清单里写 `"runtime": 2`**。老固件（0.0.11 及以前）不认 `canvas`，会拒绝安装（宿主同步也会先跳过、提示要更新固件），不会装上以后白屏。
- 同一页面只放一个 `canvas`。完整示例见 `apps/demo.board`（8×8 棋盘：点格子放子，底栏撤销、清空）。

#### 3.2.2 远程画面 `frame`（runtime 3，固件 0.0.16 起）

宿主负责算画面，设备只负责贴图、局部刷新和回传点按：画面数据是 TFRM 帧（一个帧头加若干块），在 C 里下载、解码、贴进这个 frame 自己的缓冲，**像素不进 JS**。宿主端用 `ctx.frame`（见 5.4）把一张图变成 TFRM，应用不用管灰度、比较和编码。

```js
let blob = null, seq = 0, busy = false;
const caps = ui.frameCaps();

function draw() {
  ui.render({
    fullscreen: true,
    body: [{
      type: "frame", id: "main", width: 684, height: 1100,
      src: blob ? { blob } : null,          // 宿主 ctx.frame.commit 给的 blob
      busy,                                  // 右上角忙碌标记
      gestures: ["tap", "long"], feedback: "invert",
      onInput: (ev) => send(ev),             // {type: "tap" | "long", x, y, t}，逻辑坐标
      onApplied: (i) => { seq = i.seq; },    // {seq, chunks, bytes, ms, keyframe, idle}
      onError: () => send({ type: "refresh" }),   // {code, message}
    }],
  }, { keepPage: true });
}

async function send(ev) {
  busy = true; draw();
  const r = await remote.call("input", { ev, seq, caps });
  if (r.blob) blob = r.blob;
  busy = !!r.busy; draw();
}

app.onKey((k) => send({ type: "key", key: k }));   // "key1" / "key3"
send({ type: "refresh" });
```

| 属性 | 说明 |
| --- | --- |
| `id` | 必填。同一个 `id` 跨多次 `render` 是同一个 frame，缓冲留着；一页最多 4 个 frame |
| `width`、`height` | 屏幕上的大小（像素），最大到整屏宽、页面剩下的高度（不受 `canvas` 那种 620×850 的限制）；页面放不下时超出的部分裁掉 |
| `scale` | 整数放大 1～4。逻辑尺寸是 `width/scale × height/scale`，TFRM 帧按逻辑尺寸画；像素风内容用 2，数据量约少四分之三 |
| `bg` | 还没数据时的底色 0～15，默认 15 |
| `src` | 数据来源，变了才去拿（和上次一样什么都不做）：`{blob: "<sha>"}` 是 `server.js` 存的 blob（`ctx.frame.commit` 返回的 `blob`，`{$blob}` 那种引用也行），设备在 C 里直接下载；字符串是卡上或包里的 `.tfrm`（`data:`、`app:` 等，见 3.6），离线内容、启动画面、调试回放用 |
| `gestures` | 要哪些手势：`"tap"`、`"long"`（按住 0.5 秒），默认只有 `tap`。开了 `long` 以后长按不再给 `tap` |
| `feedback` | 手指按下时设备自己马上画的反馈（不等宿主）：`"invert"`（默认，按下点周围一小块反成黑白）、`"box"`（一圈框）、`"none"`；松手恢复 |
| `busy` | `true` 时右上角画忙碌标记（只刷那一小块） |
| `ghostEvery` | 局部刷新这么多次以后整个 frame 做一次全刷清残影，默认 20，`0` 不做 |
| `onInput(ev)` | 手势：`{type, x, y, t}`，`x`、`y` 是逻辑坐标（已经除过 `scale`），`t` 是设备毫秒时间 |
| `onApplied(info)` | 一帧贴完：`{seq, chunks, bytes, ms, keyframe, idle}` |
| `onError(err)` | `{code, message}`，`code` 是 `SEQ_MISMATCH`（差分帧接不上，让宿主发关键帧）、`BAD_FORMAT`、`SIZE_MISMATCH`（帧尺寸和逻辑尺寸不一样）、`UNSUPPORTED`（有设备不认识的必需块）、`NETWORK`、`NO_MEMORY`。出错时旧画面留着 |

行为：

- **只刷变了的地方**：一帧里所有块贴完才刷，刷的是它们合起来的那块；纯黑纯白的填色用 DU，其他用灰阶局部刷新；关键帧整个 frame 全刷（GC16）；累计 `ghostEvery` 次局部刷新后整个 frame 全刷一次。
- **确认框、键盘、阅读页盖着时**收到的帧只贴进缓冲，盖着的东西关掉时整页重画就带上了，不重新拉数据；中键长按的整屏刷新也一样。
- **在 frame 上滑不翻页**，触摸都给 frame。
- 帧数据一次最多 512 KB（`ui.frameCaps().maxBytes`）。换应用时缓冲全部放掉。
- **要在清单里写 `"runtime": 3`**，老固件不认 `frame`，会拒绝安装。

`ui.frameCaps()` 同步返回设备能力，原样交给宿主（`ctx.frame.commit` 的 `caps`），宿主按它选编码：

```js
{ version: 1, gray: 16, color: false, maxWidth: 684, maxHeight: 1216,
  encodings: ["g4", "g4z", "fill", "copy"], maxBytes: 524288 }
```

**TFRM 帧格式 v1**（小端序；宿主的 `ctx.frame` 会帮你生成，自己写编码器时才要看）：

| 部分 | 内容 |
| --- | --- |
| 帧头（24 字节） | `"TFRM"`、版本 `1`（u8）、标记（u8：bit0 关键帧，bit1 idle）、保留 u16、逻辑宽 u16、逻辑高 u16、`seq` u32、`base_seq` u32、块数 u16、保留 u16 |
| 块头（8 字节） | 类型 u8、标记 u8（bit0 必需：设备不认识就整帧报 `UNSUPPORTED`；不带的未知块跳过）、刷新提示 u8（0 自动，1 DU，2 GL16，3 GC16）、保留 u8、数据长度 u32 |
| `0x01 g4` | 矩形 `x, y, w, h`（u16，逻辑坐标）加 4 位灰度像素，每行 `ceil(w/2)` 字节，高四位是左边的点，0 黑 15 白 |
| `0x02 g4z` | 矩形加 zlib 压缩（带 zlib 头）的 `g4` 像素 |
| `0x05 fill` | 矩形加灰度 u8，整块填色 |
| `0x06 copy` | 矩形加源坐标 `sx, sy`（u16）：把缓冲里那块搬过来，源和目标可以重叠（滚动、平移用） |

序号：关键帧总是贴，贴完设备的序号变成 `seq`；差分帧只在 `base_seq` 等于设备当前序号时贴，否则丢掉并报 `SEQ_MISMATCH`。设备先整帧检查（尺寸、序号、每块的长度和矩形、未知的必需块），全对才动画面。

调试：`node tools/frame/tfrm.js gen` 生成一组示例帧（`tools/frame/samples`，关键帧、差分、滚动、填色、放大 2 倍、序号对不上、未知块），`dump` 看一个 `.tfrm` 里有什么，`apply` 把几帧按顺序贴成一张 PGM 图。电脑上的渲染测试用这些示例帧逐像素核对设备解码（`tools/render/test-apps/demo.frame`）。

### 3.3 系统页面

**`ui.keyboard({title, value, placeholder, chinese})` → `Promise<string | null>`**：直接打开系统键盘，确定给文字，取消给 `null`。

**`ui.read({src, chapter, offset, px, saveTo, rtl, prev, next, onProgress})` → `Promise<{chapter, offset, pct, px, action} | {error}>`**：整屏打开系统阅读页。

- `src` 是卡上路径：TXT / EPUB 是看书（EPUB 里的插图排在文字中间，只解当前这一页的图，内存不够时画一个框），CBZ 是看漫画（一屏一页），单张 JPEG / PNG 或一个图片文件夹是看图（`offset` 是第几张，左右翻）。
- 看书：工具条有上一章 / 进度条 / 下一章 / 目录 / 字号 / 排版（行距、段距、页边距、首行缩进、下划线、空行，所有书共用）。位置用 `chapter` + `offset`（章内字节偏移）恢复。
- 看漫画：`rtl: true` 从右往左翻；`prev` / `next` 为真时工具条的“‹ 上一话 / 下一话 ›”才亮，点了 Promise 带 `action: "prev" | "next"` 结束，应用接着打开相邻那话；`saveTo`（如 `"pictures:我的应用"`）给了就有“存图”。
- 看 `pictures/` 里的图时长按：系统自己弹“删除 / 设为壁纸”。
- `onProgress(pos)` 在换章或每翻几页时调一次，用来随时存进度（应用可能随时被切走）。

**`ui.transfer({title, folders, network})` → `Promise<{count}>`**：系统的 Wi-Fi 传文件页。

```js
const r = await ui.transfer({
  title: "Wi-Fi 传书",
  folders: [{ path: "books:", label: "书", exts: [".txt", ".epub"] }],
});
// r.count：这次收了几个 / how many arrived
```

手机或电脑用浏览器打开设备地址上传；收图片的目录（扩展名里有 `.jpg` `.png` 这类）默认在手机上先把图片缩到屏幕大小、转成灰度基准 JPEG 再传，也收手机相册里的 HEIC 等（`convert: false` 传原图）；不收图片的目录默认不转（0.0.29 及以前的固件对所有目录都默认转，选文件时会被安卓浏览器当成选图片）。网络默认先连保存的 Wi-Fi，连不上开设备热点（`network: "wifi" | "hotspot"` 只用一种）。传的时候不锁屏；应用退出传文件也停。文件名太长会在手机上先截短（保留扩展名）；不事先检查剩余空间，卡写满了就放弃那个文件并报错。目录按第 4 节的权限检查，最多 6 个。

### 3.4 数据：`storage`

```js
const list = storage.get("list", []);   // 没有时给默认值 / default when missing
storage.set("list", list);              // 这次回调结束时写卡 / written to the card when this callback ends
```

整个 `storage` 是一个 JSON 文件（`Apps/<id>/data/store.json`），适合放设置、列表、进度这类**小而结构化**的数据（几十 KB 以内）。大东西（下载的书、图包、缓存）放文件（3.5）。一次回调（启动、点按、定时器、一个 Promise 接着跑）里不管 `set` 几次，结束时只整份写一次卡，写卡的时间不算进 2 秒限制；文件超过 1 MB 下次打开读不出来。

### 3.5 文件：`fs`

```js
fs.list("data:cache")            // → [{name, size, dir}]，不含以点开头的文件
fs.stat("books:某书.txt")         // → {size, dir} 或 null
fs.remove("data:cache/x.cbz")    // 删一个文件 → 是否删掉
fs.readText("data:posts.pack#123")          // 读一段文字 → 字符串或 null（打包缓存或普通文件，最多 256 KB）
fs.writeText("data:posts.pack#123", text)   // 写一段文字 → 是否写好（普通文件先写临时文件再改名）
await fs.copy("card:a", "card:b", { onProgress })     // 复制文件或整个文件夹进 b（同名改成“名字 (2)”）
await fs.removeTree("card:old", { onProgress })      // 删文件或整个文件夹
fs.makeCover("books:x.epub", "books:.covers/x.epub.cov")   // 做 300×400 封面缓存 → 是否做成
```

`fs.copy` / `fs.removeTree` 在系统后台一点点做，不卡界面，同一时间只能有一个；`fs.makeCover` 同步执行，可能几百毫秒，最好用 `setTimeout` 一本一本做。

### 3.6 路径前缀和权限

| 前缀 | 卡上位置 | 需要的权限 |
| --- | --- | --- |
| `data:` | `Apps/<id>/data/`（应用自己的） | 无 |
| `books:` | `books/`（共享书库） | `library` |
| `comics:` | `comics/`（共享漫画） | `comics` |
| `pictures:` | `pictures/`（共享图片） | `pictures` |
| `card:` | 整张卡（文件管理器用） | `files` |
| `app:` | 应用自己包里的文件（只读，只给积木的图片用，固件 0.0.11 起） | 无 |

路径里不许有 `..`、`\` 和空段。

**应用自带的图片：`app:`（固件 0.0.11 起）**。积木里的图片（`grid` 格子、`post` 卡片的 `image`）可以直接用应用包里的文件，写成 `app:` 加包里的路径，比如 `image: "app:assets/sun.png"`。图片随 `.tpk` 一起装到卡上，不用联网、不用先复制进 `data:`，适合天气图标、固定插图这类不变的东西。
- 只读，只给积木的图片用；`fs`、`remote.save`、`ui.read` 不认 `app:`。
- 包里的文件就是 `.tpk` 里的相对路径（和 `manifest.json` 同级算起），同样不许 `..`、`\`、空段。
- 图片和别的图一样会转灰度、按格子大小缩放；JPEG、PNG 都行，做成灰度、尺寸接近显示大小最省事（`grid` 格子是 3:4，铺满裁中间）。
- 0.0.11 以前的固件不认 `app:`：图片当成没有，不报错，积木的其余部分照常显示。要在老固件上也好看，用 `os.info().version` 判断（见下面的例子），老固件换成纯文字的写法。

```js
// 固件够新才用包里的图。/ Use package pictures only on new enough firmware.
const ver = os.info().version.split(".").map(Number);
const appImages = ver[0] > 0 || ver[1] > 0 || ver[2] >= 11;
body.push({ type: "grid", cells: days.map((d) => ({ text: d.label, image: appImages ? "app:assets/" + d.icon + ".png" : undefined })) });
```

**打包缓存**：很多小东西（列表缩略图、头像这类）不要一个一个存成小文件。TF 卡上建、删小文件很慢，会拖慢整个系统。路径写成 `<名字>.pack#<key>`（如 `data:thumbs.pack#123`），系统把它们追加进两个大的段文件（`thumbs.pack.0` / `.1`），写满一段（3 MB）就清空另一段接着写，旧的自动作废，卡上永远只有两个文件。
- `remote.save(blob, "data:thumbs.pack#123")` 直接存进去（单条最多 2 MB）。
- `image: "data:thumbs.pack#123"` 直接能画。
- `fs.stat` 看有没有。
- `fs.remove` 删一条。
- `fs.readText` / `fs.writeText` 读写一段文字（比如帖子正文和评论的 JSON），按条缓存的文字也放这里。

key 最长 47 个字符、不能有 `/`。内容可能被轮换掉，要当缓存用：没有了就再取。

### 3.7 宿主：`remote`

```js
const r = await remote.call("search", { q: "三体" });   // 调 server.js 的 search(ctx, {q})，返回它的返回值
await remote.save(r.blob, "books:三体.txt");           // 把 server.js 存的 blob 下载到卡上（先 .part 再改名）
```

- `remote.save(blob, dest, { onProgress })`：下载中大约每半秒调一次 `onProgress({done, total})`（字节；宿主没给长度时 `total` 是 0），用来显示进度条。（固件 0.0.7 起）
- `remote.unpack(blob, "data:thumbs.pack")` → `Promise<条数>`：把 `server.js` 用 `ctx.zip` 打的一包（只用存储方式，条目名 `<key>.jpg`，最多 2 MB）一次下到内存，每个条目存进这个打包缓存，键是条目名去掉扩展名。一批缩略图一次取完，不用每张都“调函数、下载、说取完了”三趟。条目名只能用字母、数字、点、横线、下划线。老固件没有，写 `if (remote.unpack)`，没有就退回一张张 `remote.save`。（固件 0.0.22 起）
- 应用被结束（切到别的应用、锁屏深睡）时，它还没做完的请求全部作废：正在下的停下、临时文件删掉，网络马上让给下一个应用。下次打开要重新下。（固件 0.0.7 起）

- 设备和宿主之间的地址、配对令牌由系统管，应用不用也拿不到。
- 离线、没配对、宿主出错时 Promise 拒绝，`e.message` 是一句能给人看的中文；`remote.cache` 里的函数离线时用上次的结果（结果上带 `$cachedAt`）。
- 一次调用最多等约 60 秒（Cloudflare 隧道约 100 秒断开）。慢活儿要拆：先调一个函数开始（`server.js` 里用 `ctx.background`），再每隔几秒调另一个函数查进度，好了再取结果。
- 同一时间最多 8 个请求在路上。

### 3.8 其它

| 接口 | 说明 |
| --- | --- |
| `app.onBack(fn)` | 返回键、左上角返回箭头时调；自己处理就不退出，`return app.exit()` 退出 |
| `ui.note(text)` | 当前页下方马上亮一个黑底小提示（比如点了要等宿主的东西时写“正在打开…”），页面下次重画时消失。老固件没有，写 `ui.note && ui.note(...)`（固件 0.0.22 起） |
| `ui.page()` → `{page, pages}` | 现在显示的是第几页（从 0 数）、一共几页；列表应用用它先取眼前这页的缩略图（固件 0.0.22 起） |
| `app.onKey(fn)` | 设了以后屏下左键、右键交给应用：`fn("key1")`（左，原来是返回）、`fn("key3")`（右，原来是向下翻页，固件 0.0.21 及以前是最近用过）；中键（Home、长按整屏刷新）还归系统。阅读页、键盘、传文件页开着时照旧。固件 0.0.16 起 |
| `ui.frameCaps()` | `frame` 的设备能力，见 3.2.2（固件 0.0.16 起） |
| `app.exit()` | 回桌面 |
| `app.id` | 自己的 id |
| `setTimeout` / `setInterval` / `clear…` | 最多 16 个；应用退出全部取消 |
| `console.log` | 写到串口日志 |
| `os.now()` | 开机以来的毫秒数（不是日期，重启归零），适合量时长；要日期、跨重启比新旧用 `Date.now()`（对时之前也不准） |
| `os.info()` | `{version, font, ime, bt, runtime, device, firmwareUpdates}`：`version` 固件版本，`runtime` 设备支持的应用运行时版本（固件 0.0.12 起有，没有就是 1）；新增 `device` 是设备名，`firmwareUpdates=false` 表示该板尚无正式固件更新通道；`ime` 表示键盘能打拼音（0.0.26 之后的固件看内置词库，0.0.26 及以前只看卡上有没有 `ime/pinyin-v1.bin`，没插卡时会误报 `false`）；`bt` 是设备有的蓝牙能力名数组（`ble-central`、`ble-peripheral`、`hid-ble`、`hid-classic`、`audio-out`、`spp`、`hid-device`），没有蓝牙是 `[]`，0.0.26 及以前的固件没有这一项，用 `os.info().bt \|\| []` |
| `os.open(id)` | 打开另一个应用 |
| `os.sound.available()` | 能不能发声：板子有发声硬件、设置里“声音”开着。为假时其它发声调用什么也不做、返回 `false`。固件 0.0.20 起（老固件没有 `os.sound`，先判断 `os.sound &&`） |
| `os.sound.beep(hz, ms)` | 响一声，默认 2000 Hz、120 ms，马上返回 |
| `os.sound.play([[hz, ms], ...])` | 在后台按顺序放，`hz` 为 0 是休止；最多 64 个音，每个最长 2000 ms；新的会顶掉正在放的 |
| `os.sound.stop()` | 停下。应用退出、锁屏时系统也会停 |

`os.sound` 示例（闹钟到点）/ Example:

```js
if (os.sound && os.sound.available()) {
  os.sound.play([[1760, 150], [0, 80], [1760, 150], [0, 80], [2093, 300]]);
}
```

`os.sound.supported()`、`enabled()` / `setEnabled(bool)`（应用提示音）、`touch()` / `setTouch(bool)`（触摸音）、`volume()` / `setVolume(1..3)`（音量，触摸音和应用提示音共用）给设置页用，改设置只有桌面能做。触摸音由系统自己放，应用不用管；应用正在放声音时触摸音不打断它。

蓝牙（0.0.26 之后的固件）：蓝牙遥控器、翻页器、键盘和鼠标由系统接管，按“上一页 / 下一页”和左右滑一样翻页，应用不用写代码。应用只能读状态：

| 接口 | 说明 |
| --- | --- |
| `os.bt.supported()` | 这块板有没有蓝牙 |
| `os.bt.state()` | `{on, running, scanning, connecting, connected, name, addr, learning, passkey, error}`：`on` 设置里开着，`connected` 连着一台遥控器（`name`、`addr` 是它），`error` 最近一次失败的原因 |
| `os.bt.bonds()` | 配对过的设备 `[{addr, name}]`，最近用的在最后；蓝牙没开时是 `[]` |

`os.bt.setEnabled`、`scan`、`devices`、`connect`、`disconnect`、`forget`、`learn` 给“设置 › 连接与时间 › 蓝牙翻页器”用，只有桌面能调。老固件没有 `os.bt`，先判断 `os.bt &&`。

**当遥控器**（`os.bt.remote`，要 `bluetooth` 权限）：阅读器自己当 BLE 遥控器（HID over GATT，键盘报告加消费类报告），让电视盒子这类设备在它的蓝牙设置里搜到、配对；配对过的会自己连回来。蓝牙要先在设置里打开；应用退出时系统自动停，锁屏醒来自动接着当。参考 `apps/tools.tvremote`。

| 接口 | 说明 |
| --- | --- |
| `os.bt.remote.start(name)` | 开始广播，`name` 是对方看到的名字（最多 24 字节，不写是“TreaderOS 遥控”）；蓝牙没开返回 `false` |
| `os.bt.remote.key(k)` | 按一下就松开；`k` 是 `up` `down` `left` `right` `ok` `back` `home` `menu` `power` `mute` `volup` `voldown` `playpause` `next` `prev` `enter` `backspace` `0`～`9`；没连上返回 `false` |
| `os.bt.remote.press(k)` / `release(k)` | 按住、松开（按住时对方自己连发） |
| `os.bt.remote.state()` | `{supported, on, active, advertising, connected, ready, peer, passkey, error, pairLeft}`：`supported` 这块板能当遥控器，`on` 蓝牙开着，`ready` 对方已经能收键，`pairLeft` 配对新设备还开着几秒（0 表示只让配对过的设备连） |
| `os.bt.remote.hosts()` | 配对过的设备 `[{addr, name, connected}]`，最近用的在前；`name` 是对方的设备名，可能为空。配对过至少一台以后，平时只有这些设备能连上来 |
| `os.bt.remote.pairNew()` | 配对新设备：断开现在连着的，接下来一分钟谁都能来配对（配对过的设备这时来连会被断开），新设备配上就结束 |
| `os.bt.remote.forget(addr)` | 忘掉一台：删掉配对，连着就断开；它再来得重新配对 |
| `os.bt.remote.stop()` | 不当了 |

方向键和数字按键盘键发，`ok`（Menu Pick）、`back`（AC Back）、`home`（AC Home）、`menu`、音量、电源等按消费类键发，安卓盒子按通用键位表认。没有 `bluetooth` 权限的应用调用会抛错；老固件没有 `os.bt.remote`，先判断 `os.bt && os.bt.remote`；`hosts`、`pairNew`、`forget` 是后加的，用前先判断有没有。

Acting as a remote (`os.bt.remote`, needs the `bluetooth` permission): the reader becomes a BLE remote (HID over GATT
with keyboard and consumer reports) that a TV box or the like finds and pairs in its own Bluetooth settings; a paired
one reconnects by itself. Bluetooth must be on in Settings; the system stops it when the app exits and carries it on
after a wake. See `apps/tools.tvremote`. Older firmware has no `os.bt.remote`, so check `os.bt && os.bt.remote`.
Once a device is paired, only paired devices may connect; `hosts()` lists them (most recent first), `pairNew()` drops
the current one and lets a new device pair for a minute, and `forget(addr)` removes one. These three came later, so
check they exist; `state().pairLeft` is the seconds left for pairing a new device.

Bluetooth (firmware after 0.0.26): remotes and page turners belong to the system; their previous / next keys turn
pages like a swipe, with no app code. Apps can only read the state through `os.bt.supported()`, `os.bt.state()` and
`os.bt.bonds()`; the rest is for Settings and launcher only. Older firmware has no `os.bt`, so check `os.bt &&`.

`os.host`、`os.wifi`、`os.display`、`os.wallpaper`、`os.time`（固件 0.0.15 起）、`os.power`、`os.install`、`os.uninstall`、`os.recent`、`os.monitor`（0.0.49 起）、`os.firmware`（0.0.45 起）这些只有桌面能用。例外：`os.display.scale()`、`os.display.textSize()`（0.0.36 起）只读，哪个应用都能调。`scale()` 返回显示大小的百分比，现在能设 100～200 的每十位一档（0.0.46 及更早只有 100、115、130 三档）；画布不跟显示大小缩放，应用可以按它挑画布尺寸，好和按钮排在一页里（见 `apps/tools.tvremote`）。`textSize()` 返回正文字号 0～3（0 小、1 标准、2 大、3 特大）；系统设置里现在没有单独的正文字号入口，字号跟着显示大小统一放大，这个函数只为老应用保留。另一个只读例外是 `os.firmware.status()` 和 `os.monitor.status()`：前者返回 `{state, version, notes, done, total, error, source}`（`state` 是 `idle` / `checking` / `available` / `running` / `upToDate` / `ready` / `failed`），后者返回 `{on, url, base, token}`（远程监看开着时的手机访问地址与一次性口令），应用只读不改；`os.firmware` 的 `latest` / `check` / `apply` / `install` / `abort` / `tfCheck` / `tfInstall` 和 `os.monitor.set(on)` 改状态，只有桌面能调。

`os.host`, `os.wifi`, `os.display`, `os.wallpaper`, `os.time` (from 0.0.15), `os.power`, `os.install`, `os.uninstall`, `os.recent`, `os.monitor` (from 0.0.49) and `os.firmware` (from 0.0.45) are launcher only. The read-only exceptions any app may call are `os.display.scale()` and `os.display.textSize()` (from 0.0.36), plus `os.firmware.status()` — `{state, version, notes, done, total, error, source}`, where `state` is `idle` / `checking` / `available` / `running` / `upToDate` / `ready` / `failed` — and `os.monitor.status()` — `{on, url, base, token}`, the phone address and one-time token while remote viewing is on. Everything that changes state, namely `os.firmware.latest` / `check` / `apply` / `install` / `abort` / `tfCheck` / `tfInstall` and `os.monitor.set(on)`, stays launcher only.

另一个例外是 `os.wallpaper.refresh()`（0.0.36 起，要 `pictures` 权限）：锁屏画的是设壁纸时做好的整屏缓存，应用覆盖了用户设成壁纸的那张图以后，调一次它，系统按 `config.json` 里已经设好的那张重做缓存，下次锁屏就是新图（不调要到下次开机才换）。不收路径，换不了用户选的是哪张；没设壁纸、没卡或图解不开返回 `false`。重做要解一次整图，内容变了再调，别每秒都调。做法：应用先往自己的 `pictures:<应用名>/` 里写一张固定名字的 JPEG，让用户在看图时长按设成壁纸一次，以后每次换内容都覆盖这同一张再调 `refresh()`；`os.wallpaper.get()` 返回的路径和自己那张一样，才说明用户设的是它。老固件没有这个函数，先判断 `os.wallpaper.refresh`。

> **注意：壁纸图要控制大小，不然内存不够，`refresh()` 会失败。** 调用时应用还开着，PSRAM 里很少有大块连续空闲。
> - 存成**普通（基线）JPEG**：边解边写进缓存，只多要几十 KB。**不要用 PNG 或渐进 JPEG**：解码器要整张解，得要一块整屏大小（约 830 KB）的连续内存，应用开着时常常要不到。
> - 宽高**不要超过屏幕**（小纸 Pico / Read Pico 是 684×1216），竖图最好就是屏幕大小，不用裁也不用缩。
> - 文件**尽量小**（一两百 KB 以内）：整个文件要先读进内存再解，几 MB 的图光读进来就要一大块；超过 8 MB 直接不解。
> - 失败时 `refresh()` 返回 `false`。图已经被覆盖、缓存又没重做成的话，锁屏会退回默认画面（大小和修改时间碰巧没变时是旧图），直到下次重做成功。可以在返回 `false` 时提示用户，或者换一张更小的图再调。

Another exception is `os.wallpaper.refresh()` (from 0.0.36, needs the `pictures` permission). The lock screen draws a full-screen cache made when the wallpaper was set; after an app overwrites the picture the user chose as wallpaper, one call rebuilds the cache from the wallpaper already set in `config.json`, so the next lock shows the new picture (without it, only the next boot does). It takes no path and cannot change which picture is chosen; it returns `false` with no wallpaper set, no card or a picture that cannot be decoded. A rebuild decodes the whole picture, so call it when the content changes, not every second. Pattern: write a fixed-name JPEG under the app's own `pictures:<app name>/`, have the user hold it in the viewer and set it as wallpaper once, then overwrite that same file and call `refresh()` for each new content; only when `os.wallpaper.get()` returns that path is it the user's wallpaper. Older firmware lacks the function, so check `os.wallpaper.refresh` first.

> **Note: keep the wallpaper picture small, or memory runs short and `refresh()` fails.** The app is still open during the call, and PSRAM rarely has a large free block then.
> - Save a **baseline JPEG**: it is written into the cache while decoding with only a few dozen KB on top. **Avoid PNG and progressive JPEG**: their decoders need the whole picture, one full-screen block (about 830 KB) that is often unavailable while an app runs.
> - Keep width and height **within the screen** (684×1216 on Read Pico); a portrait picture of exactly the screen size needs no crop or scaling.
> - Keep the file **small** (a couple of hundred KB at most): the whole file is read into memory before decoding, so a picture of several MB needs a large block just to load; over 8 MB is not decoded at all.
> - On failure `refresh()` returns `false`. If the picture was already overwritten and the cache could not be rebuilt, the lock screen falls back to the default face (or the old picture when size and mtime happen to match) until a later rebuild succeeds. Tell the user when it returns `false`, or retry with a smaller picture.

前光为可选新增能力：`os.frontlight.get()` 返回 `{available, enabled, brightness, warmth}`，亮度和暖色比例均为 0..100。
只有桌面能调用 `os.frontlight.set({enabled?, brightness?, warmth?})`；省略字段保留原值，成功返回 true，
不支持或硬件/配置写入失败返回 false，非法类型/范围抛错。旧固件可能没有 `os.frontlight`，先判断接口是否存在；
没有前光的板型返回 `available:false`。偏好存于 TF 卡 `TreaderOS/config.json`，睡眠临时关灯不改偏好。

---

### 3.9 多语言 / Languages

固件 0.0.28 起系统语言可以在“设置 › 升级和恢复 › 语言”里换：中文、English、日本語、한국어。系统界面马上换；应用跟着系统语言显示自己的文字，下次打开时生效。没做翻译的应用照旧显示中文。

From firmware 0.0.28 the system language is chosen in Settings › Update & restore › Language (Chinese, English, Japanese, Korean). The system UI switches at once; apps show their own text in the system language from their next opening. Apps without translations keep showing Chinese.

**做法**：界面文字照旧写中文，用 `t()` 包起来；翻译放在包里的 `i18n/en.json`、`i18n/ja.json`、`i18n/ko.json`，内容是 `{"中文原文": "译文"}`。查不到时依次退回：这个语言 → 系统表 → 英文 → 中文原文。

```js
// 老固件没有 os.t：原样显示中文（不用提高 runtime，老设备照样能装）。
const t = (s, a) => (os.t ? os.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);
const N_ = (s) => s;   // 只做记号：常量数组里的文字，用的时候再 t()

const SORTS = [N_("最新"), N_("最热")];
ui.render({
  title: t("我的书架"),
  body: [
    { type: "row", text: t("共 {n} 本", { n: books.length }) },
    { type: "tabs", items: SORTS.map((s) => t(s)), value: 0 },
  ],
});
```

| 接口 | 说明 |
| --- | --- |
| `os.t(中文, {占位})` | 当前语言的文字；`{名字}` 换成第二个参数里的值。中文系统原样返回 |
| `os.lang()` | `"zh"`、`"en"`、`"ja"`、`"ko"` |
| `ctx.t(中文, {占位})`、`ctx.lang` | 宿主上（宿主 0.4.13 起）：按调用方的语言查同一份 `i18n/`。设备调用用设备的系统语言，面板页和面板按钮用面板的语言 |

`server.js` 给设备看的文字（报错、提示）也要翻译时，照样写个兼容老宿主的小函数：

```js
const tr = (ctx, s, a) => (ctx.t ? ctx.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);
throw Object.assign(new Error(tr(ctx, "先在宿主面板里填地址")), { code: 400 });
```

要点：

- **只翻自己写的字**：标题、按钮、提示、报错、空页面说明。从网上或文件里拿来的内容（帖子、书名、作者、新闻）原样显示。
- **一句话一个键**：文字里夹着变量时用 `{占位}` 写成整句（`t("共 {n} 章", { n })`），别拼成 `"共 " + n + " 章"`，不然别的语言没法调语序。
- **工具只认字面量**：`t("…")`、`N_("…")`、`tr(ctx, "…")`、`ctx.t("…")` 的第一个文字参数必须是一个普通字符串，不能是模板字符串或拼接。
- **生成和检查**：`python tools/i18n.py app apps/<id>` 把新出现的文字加进 `i18n/*.json`（没翻的值是空串）并报告漏译；`python tools/i18n.py app-check` 检查所有应用的占位是否一致、设备字体有没有这些字（日文用 JIS X 0208、韩文用 KS X 1001 里的常用字）。
- **名字、设置和定时任务**：`manifest.name` 写成 `{"zh", "en", "ja", "ko"}`；`settings` 里的 `label`、`help` 和选项的 `label`，`schedule` 里每个任务的 `label`，也可以写成这样的对象，宿主面板按面板语言显示。缺的语言退回英文、再退回中文。
- **只面向中文网站的应用**（内容全是中文，比如抓中文论坛、书城）可以不翻界面，但最好把 `name` 写出英文（`{"zh": "番茄书库", "en": "Tomato"}`），换成别的语言时桌面上还认得出来。
- **什么时候生效**：应用第一次调用 `t()` 时读这个语言的 `i18n/*.json`，退出时释放；换了系统语言，下次打开应用才变。中文系统什么都不读，不多占内存。字典不是越大越好：大应用的译文解析后会占几十 KB 的 JS 堆。
- **canvas 应用**：自己排版、截短文字时按译文估宽度，别按中文字数算：中日韩字和符号算一个字号宽，拉丁字母、数字大约 0.56 个（写法见 `apps/tools.calendar/app.js` 的 `fit()`）；按钮、表头留出英文的长度，放不下就换短一点的译文。
- **版本**：加或改翻译要升应用的 `version`，让已装的设备收到更新；`runtime` 不用动，老固件、老宿主用上面的兼容函数照样显示中文。
- **自己试一遍**：设备上“设置 › 升级和恢复 › 语言”换成 English、日本語、한국어 各看一遍，特别是标题、按钮会不会被截断；宿主面板右上角也能换语言，看设置页和定时任务的名字。
- 设备字体小、屏幕窄，译文尽量短；英文一般比中文长一半到一倍，长句子留好折行。
- 完整写法见 `apps/library.todo`、`apps/weather.now`。

Key points: wrap your own UI text in `t()` (Chinese stays the key) and ship `i18n/{en,ja,ko}.json`; use `{placeholders}` for whole sentences; content from the network is never translated; the extraction tool only sees plain string literals; `tools/i18n.py app` and `app-check` generate and check the dictionaries; `manifest.name`, settings labels and schedule labels may be `{zh, en, ja, ko}` objects. Apps about Chinese-only sites may skip translating but should give `name` an English form. Dictionaries load on the first `t()` call and are freed when the app stops (nothing loads on a Chinese system), so a language change shows on the next opening; canvas apps should estimate the translated text's width (CJK about one em, Latin about 0.56; see `fit()` in `apps/tools.calendar/app.js`) rather than count Chinese characters. Bump `version` when adding translations and try each language on the device and in the panel. On firmware or hosts without `os.t` / `ctx.t` the small fallback helpers above keep showing Chinese, so no `runtime` bump is needed.

## 4. 权限 / Permissions

| 权限 | 开放 |
| --- | --- |
| （默认） | `ui`、`app`、定时器、`console`、`data:` |
| `storage` | `storage.*` |
| `remote` | `remote.*`（调自己的 `server.js`） |
| `library` | `books:` |
| `comics` | `comics:` |
| `pictures` | `pictures:`（存图、壁纸用）、`os.wallpaper.refresh()`（0.0.36 起） |
| `files` | `card:`（整张卡；只给文件管理器这类应用） |
| `bluetooth` | `os.bt.remote`（当蓝牙遥控器，0.0.26 之后的固件） |

没有任何接口能读到 Wi-Fi 密码、配对令牌、别的应用的数据或系统设置。设备不提供通用的 `fetch`：访问外网一律写在 `server.js` 里，受 `server.hosts` 限制（见 4.1）。

### 4.1 外网访问：`server.hosts` / Network access

**规则**

- 应用在 `manifest.json` 的 `server.hosts` 里列出宿主端要访问的外网域名，例如 `["xhscdn.com", "xiaohongshu.com"]`。写一个域名就包含它所有的子域名：写 `rednotecdn.com`，`sns-web-i10.rednotecdn.com` 也能访问。
- `ctx.fetch` 只放行这些域名，加上 `server.settingHosts` 里列出的设置项填的地址（比如用户自己填的 WebDAV 或下载器地址）。别的一律拦住。
- 重定向由宿主自己跟，最多 5 跳，每一跳都重新检查域名：跳到没声明的域名也会被拦。
- 只认 `http` 和 `https`。

**事先不知道网站的应用：`"*"`**（宿主 0.4.14、安卓宿主 0.1.19 起）

- 有的应用要访问哪些网站由用户决定，开发时没法列出来，比如用户自己导入书源的阅读类应用：一个书源一个网站，随时会加新的。这种应用写 `"hosts": ["*"]`，`ctx.fetch` 就放行任何网站（仍只认 `http` 和 `https`）。
- 应用商店和宿主面板会把它标成“任何网站”，社区应用安装前的确认框里也写着。
- 只在确实列不出来时用。网站固定的应用照样如实列域名，不要图省事写 `"*"`。
- 写了 `"*"` 不等于什么都不用管：这类应用往往要运行别人写的规则或脚本（比如书源里的 JS）。这些代码要放在应用自己做的隔离环境里跑，只给它规定好的几个函数（取网页、解析、存取变量），不能让它碰到 Node 的文件、网络功能和 `ctx`，否则一个恶意书源就能读到宿主上的数据。

**被拦住时**

`ctx.fetch` 抛错，信息是 `fetch blocked: <域名> is not in manifest.server.hosts`。建议在 `catch` 里用 `ctx.warn` 记下来，再把原因带给设备（比如 `{ blob: null, why: e.message }`），设备上 `console.log` 一下，串口日志里就能直接看到是哪个域名。

**网站换了图床、换了 CDN 域名**

这是最常见的情况。比如小红书把封面从 `xhscdn.com` 换到 `rednotecdn.com` 以后，所有取图都会被拦，列表全是灰块。处理办法：
1. 看日志里被拦的域名；
2. 把它的主域名（不是带编号的子域名）加进 `server.hosts`；
3. 升 `version`，重新打包，在宿主面板上传。

一开始就把这个网站已知的几个图床、CDN 主域名都写上，能少踩这个坑。

**为什么要有这条规则**

宿主上放着各网站的登录 Cookie、用户的 WebDAV 账号，还连着用户家里的局域网。声明了域名，应用要访问哪些网站一目了然；写漏、写错的请求会马上报错，不会悄悄发到别处。

**它管不到的地方（请如实了解）**

这条规则只管 `ctx.fetch`，它不是沙箱：
- `server.js` 在宿主上是普通的 Node 代码，每个应用一个 Worker 线程，技术上能直接用 Node 自带的网络和文件功能，绕过 `ctx.fetch`；
- `ctx.python` 跑的 Python 脚本、`ctx.browser` 的共享浏览器，也不受 `server.hosts` 限制。

所以它能防的是写错和漏声明，防不住故意绕过的恶意应用。**只装你信得过来源的应用**；装之前看一眼它的 `manifest.json` 和 `server.js`。写应用时，所有外网请求都请走 `ctx.fetch` 并如实声明域名。

---

## 5. 宿主端：`server.js` / Host side

```js
// server.js：导出的函数就是 remote.functions 里列的那些。/ Exports are the functions listed in remote.functions.
export async function search(ctx, { q }) {
  const r = await ctx.fetch("https://api.example.com/search?q=" + encodeURIComponent(q));
  if (!r.ok) throw new Error("搜索失败（" + r.status + "）");   // 设备上的 e.message
  return { items: (await r.json()).items.slice(0, 20) };
}
```

每个应用在宿主上一个独立的 Worker 线程，抛错或超时只影响自己（超时的 Worker 会被重启）。`ctx` 能用的：

| 接口 | 说明 |
| --- | --- |
| `ctx.fetch(url, opts)` | 和 `fetch` 一样，只许 `server.hosts` 和设置地址里的主机（`hosts` 里有 `"*"` 时任何网站都行）；重定向自己跟，每一跳都查（见 4.1） |
| `ctx.settings()` / `ctx.secret(key)` | 面板里填的应用设置 |
| `ctx.kv.get / set / delete / keys` | 应用自己的小 JSON 存储（`Apps/<id>/data/kv.json`） |
| `ctx.files.read / write / list / remove` | 应用自己的文件夹 `Apps/<id>/data/files/` |
| `ctx.blob.put(data, type, {ttl})` → `{$blob}` / `ctx.blob.remove(ref)` | 存一个给设备下载的文件（按内容去重）；设备用 `remote.save` 取。**设备取走以后要删**（典型做法：设备存好再调一个 `release` 函数），没取走的也要有过期清理。给了 `ttl`（秒）就是短期 blob，到期宿主自动删（引用上多一个 `expires`），`frame` 的帧数据就是这样存的；同一份内容不带 `ttl` 存过的一直留着 |
| `ctx.frame.session(key, opts)` | 给 `frame` 做画面的会话，见 5.4 |
| `ctx.image.gray(data, {width, height, fit, quality})` | 任意图片转灰度**基准 JPEG**；`fit` 是 `inside`（装进去）或 `cover`（铺满裁边） |
| `ctx.image.size(data)` / `ctx.image.stripPager(opts)` | 图片尺寸；长条图按屏切开（漫画、长截图） |
| `ctx.image.comicPages(data, {width, height, split, trim})` | 一张漫画图变成设备页：灰度、切白边（`trim`）、横的双页图拆成两页（`split`：`ltr` 先左后右、`rtl` 先右后左、`none` 不拆）、缩进屏幕；返回 JPEG 数组 |
| `ctx.zip(files)` | 打一个不压缩的 zip（比如 CBZ） |
| `ctx.unzipFile(name)` | 按需读 `files/` 下的大 zip：`{entries: [{name, size}], read(条目), close()}`，不整个读进内存 |
| `ctx.upload.create({fn, minutes, maxMB, exts, title, text, check})` | 手机上传链接：一次性口令（默认 30 分钟、1 GB、`.cbz`），返回 `{token, path, expires}`；设备把 `ctx.device.base + path` 做成二维码。手机传完文件在 `files/uploads/<口令><扩展名>`，宿主调 `fn(ctx, {file, name, size})`（`ctx.via` 是 `"upload"`），`fn` 要列在 `manifest.upload.functions`。从 Cloudflare 隧道传一次最多 100 MB。可选 `text: {label, placeholder}`（宿主 0.4.15 起）：上传页上面多一个文本框，手机提交的文字存成 `uploads/<口令>.txt`（最多 1 MB），`fn` 多收到 `text: true`；可选 `check: {label, value}`：多一个勾选框，`fn` 收到 `check: true/false`。两项都不写的页面照旧（只有选文件） |
| `ctx.background(key, fn)` / `ctx.isRunning(key)` | 后台任务（同一个 key 只跑一个），配合“开始 / 查进度 / 取结果”三步 |
| `ctx.browser.use(async (page, context) => …)` | 用宿主共享的 Chromium（Playwright 的 page），登录状态一直留着；排队使用，队里按宿主面板上给应用设的优先级（低 / 中 / 高，默认低）先后，同级先来先用，正在用的不打断 |
| `ctx.browser.needHuman(reason, {loginUrl})` / `done()` | 要人登录、过验证码时在面板“远程画面”上提示 |
| `ctx.python.run(script, args, {input})` / `ctx.python.json(script, value)` | 跑包里的 Python 脚本；有 `requirements.txt` 就自动建这个应用自己的虚拟环境 |
| `ctx.log` / `ctx.warn` | 写到面板“日志”里这个应用那一栏 |
| `ctx.via` | 谁在调：`"device"`（设备）、`"panel"`（面板页按钮）、`"schedule"`（定时任务）、`"upload"`（手机上传完） |
| `ctx.device` | 设备调用时是哪台设备；`base` 是设备连宿主用的地址（局域网或隧道），拼给手机的链接用 |

外网礼节：照着现有的小红书、微博、X 应用做——请求要少、要慢（随机间隔、每天上限），碰到登录、验证码、限流就暂停等人处理，不绕过验证码，只读不写。

### 5.1 应用设置 / Settings

`manifest.settings` 里每一项在宿主面板“应用 › 设置”里变成一个输入框，`server.js` 用 `ctx.settings()` 读（`secret` 用 `ctx.secret(key)`）。设置只在宿主上，设备拿不到。

| `type` | 面板里 | 值 |
| --- | --- | --- |
| `section` | 分组小标题（没有值） | — |
| `string` | 单行输入 | 字符串，最多 4000 字 |
| `text` | 多行输入（关注列表、批量导入） | 字符串，最多 20000 字 |
| `number` | 数字，可带 `min` / `max`（超出按边界存） | 数字 |
| `bool` | 勾选框 | `true` / `false` |
| `secret` | 密码框，不回显，留空不改 | 字符串（`ctx.secret(key)`） |
| `select` | 下拉，`options` 是字符串或 `{value, label}` | 选中的 `value` |
| `time` | 时间 | `"HH:MM"` |

每项可以加 `help`（下面一行小字）和 `default`。

```json
"settings": [
  { "key": "s1", "type": "section", "label": "自动拉取" },
  { "key": "auto", "type": "bool", "label": "宿主按时自动拉", "default": true },
  { "key": "everyMin", "type": "number", "label": "间隔下限（分钟）", "default": 60, "min": 10 },
  { "key": "sleepStart", "type": "time", "label": "夜里从", "default": "01:00" },
  { "key": "mode", "type": "select", "label": "清晰度", "options": [{ "value": "s", "label": "省流" }, { "value": "h", "label": "高清" }], "default": "s" }
]
```

### 5.2 面板页 / Panel page

应用可以在宿主面板上有自己的一页（面板“应用”里这个应用的“面板”按钮），放登录、关注列表、用量、备份这类要在电脑上做的事。`server.js` 导出 `panel(ctx)` 返回 `{blocks: [...]}`；按钮写 `fn`（要在 `manifest.panel.functions` 里），点了宿主调这个函数，参数是按钮的 `args` 加上 `values`（这一页所有输入框的值，按 `key`）。函数返回 `{message}` 显示在页面上方，然后整页重新取一次。

```js
export async function panel(ctx) {
  const list = (await ctx.kv.get("follows")) || [];
  return {
    blocks: [
      { type: "section", text: "关注（" + list.length + "）" },
      { type: "input", key: "uid", label: "uid 或主页链接" },
      { type: "button", text: "添加", primary: true, fn: "addFollow" },
      ...list.map((u) => ({ type: "row", text: u.name, sub: u.uid, buttons: [{ text: "删除", danger: true, fn: "removeFollow", args: { uid: u.uid }, confirm: "确定不再关注？" }] })),
      { type: "button", text: "去登录", login: "https://example.com/login" },
    ],
  };
}
export async function addFollow(ctx, { values }) { /* values.uid */ return { message: "已添加" }; }
```

```json
"panel": { "functions": ["addFollow", "removeFollow"] }
```

| 积木 | 属性 | 说明 |
| --- | --- | --- |
| `section` | `text` | 小标题 |
| `text` | `text`、`muted` | 一段文字（`muted` 是灰色说明） |
| `notice` | `text` | 醒目的提示（暂停、出错） |
| `row` | `text`、`sub`、`value`、`buttons` | 一行，右边可以有几个按钮 |
| `button` | `text`、`fn`、`args`、`primary`、`danger`、`confirm`、`login` | 按钮；`confirm` 给了先弹确认；`login` 是网址时不调函数，而是在“远程画面”里用登录模式打开它让人登录 |
| `buttons` | `items: [按钮…]` | 一排按钮 |
| `input` | `key`、`label`、`value`、`placeholder`、`multiline`、`secret` | 输入框，值随按钮交上去 |
| `select` | `key`、`label`、`value`、`options` | 下拉 |
| `toggle` | `key`、`label`、`value` | 勾选框 |
| `image` | `src`、`alt`、`width` | 图片，只收 `data:image/...;base64,`（比如二维码截图） |
| `divider` | | 分隔线 |

面板页的文字一律按纯文本显示，不能塞 HTML。面板只在局域网打开，从外网隧道进不来。设备不能调面板函数，面板也不能调设备函数。

### 5.3 定时任务 / Scheduled jobs

宿主开着就按时调 `server.js` 的函数，不用等设备连上（比如按时拉新内容，设备打开就是新的）。在 manifest 里声明：

```json
"schedule": [
  {
    "fn": "pull",
    "args": { "seg": "follow" },
    "label": "拉关注",
    "every": { "min": "everyMin", "max": "everyMax" },
    "on": "auto",
    "sleep": { "on": "sleepOn", "start": "sleepStart", "end": "sleepEnd" }
  }
]
```

| 字段 | 说明 |
| --- | --- |
| `fn`、`args` | 调哪个函数、带什么参数（这个函数只给定时任务和“立即运行”调，设备调不到，除非也列在 `remote.functions`） |
| `label` | 面板上显示的名字 |
| `every` | 间隔分钟：数字、设置项的 key，或 `{min, max}`（每次在中间随机取，像人）；最少 5 分钟 |
| `on` | 设置里一个 `bool` 的 key，关了就不跑 |
| `sleep` | 三个设置项的 key：开关和起止时间（`time` 类型，可以跨午夜，按宿主的 `TZ`）；这段时间不跑，睡醒后随机 0～15 分钟再跑 |

最多 8 个任务。同一个任务不会重叠；函数要很快返回（把活交给 `ctx.background`，返回 `{started, message}`），一次调用最多 60 秒。面板页上方自动列出每个任务的间隔、下次时间、上次结果，带“立即运行”（不看睡眠时段）。结果和下次时间存在宿主 `Apps/<id>/schedule.json`。

---

### 5.4 远程画面：`ctx.frame` / Remote frames

`frame` 积木（3.2.2）的宿主那一半：应用交一张图，`ctx.frame` 转灰度、抖动、和上一帧按块比较、挑编码、写 TFRM、存成短期 blob。

```js
// server.js
export async function input(ctx, { ev, seq, caps }) {
  const s = ctx.frame.session(ctx.device.id, { width: 684, height: 1100, scale: 1 });
  const local = s.mapInput(ev);               // 旋转过的话换回内容源的坐标
  await source.handle(local);                 // 交给游戏、浏览器等
  const rgba = await source.capture();        // RGBA 或灰度（每点一字节）的 Buffer，逻辑尺寸
  return s.commit(rgba, { seq, caps });       // → { blob, seq, keyframe, bytes, busy?, idle? }
}
```

| 接口 | 说明 |
| --- | --- |
| `ctx.frame.session(key, {width, height, scale, gray, rotate, tile})` | 按 `key`（一般是 `ctx.device.id`）留着上一帧和序号；选项变了就重建（下一帧是关键帧），最多留 32 个、最久没用的先丢。`width`、`height` 是 frame 积木在屏上的大小，要能被 `scale` 整除；`gray: {gamma, contrast, dither}`，`dither` 是 `"none"`、`"ordered"`（4×4）或 `"fs"`；`rotate` 是 0、90、180、270（横屏内容在宿主转）；`tile` 是比较的粒度，默认 32 |
| `s.commit(image, {seq, caps, hint, keyframe, idle, busy, ttl})` | 交一帧，返回 `{blob, seq, keyframe, bytes}`（没变化时 `blob` 是 `null`）。`image` 是逻辑尺寸（`rotate` 90、270 时宽高对调）的 RGBA 或灰度 Buffer。传了设备的 `seq` 而且和会话记的对不上就发关键帧；`hint.scrolled: [dx, dy]` 是内容挪了多少，用 `copy` 块代替重传；`caps` 是设备的 `ui.frameCaps()`，超过 `maxBytes` 的差分帧改发关键帧，还超就抛 `TOO_LARGE`；blob 默认 `ttl` 600 秒 |
| `s.encode(image, opts)` | 同上但只编码、不存 blob，返回 `{tfrm, seq, …}` |
| `s.mapInput(ev)` | 把设备的输入事件换回内容源的坐标（反着转 `rotate`） |
| `s.reset()` | 下一帧发关键帧 |

### 5.5 手机客户端 / Companion phone apps

有些事墨水屏不擅长：拍照、在外面随手记、打一大段字。这时可以给应用配一个手机客户端：**手机采集，宿主存着、做重活，墨水屏翻看**。三端说的是同一个应用，宿主是唯一的正本。完整的例子是 `apps/tools.receipts`（收据夹）和它的安卓客户端 `clients/tools.receipts/android/`：手机拍收据、拉正、去阴影后传到宿主，设备上按月份翻看。

Some jobs suit a phone better than e-ink: taking photos, jotting things down on the go, typing a lot. An app can come with a companion phone client: **the phone captures, the host keeps the data and does the heavy work, the e-ink device browses**. All three are one app, and the host holds the only master copy. The full example is `apps/tools.receipts` and its Android client in `clients/tools.receipts/android/`.

**宿主不用改。** 手机客户端走的就是设备用的那套接口（`/v1`），宿主分不出来这是手机还是墨水屏。

**放在哪**：应用还是 `apps/<id>/`；客户端放 `clients/<id>/android/`（以后有 iOS 就是 `clients/<id>/ios/`），自己的构建、自己的版本号，和固件、宿主、应用包都不相干。manifest 里写 `"clients": {"android": "<APK 的 https 地址>"}`，应用商店详情页就多一个“下载安卓客户端”按钮；设备上也可以把这个地址做成二维码。

#### 配对

和墨水屏设备一样配对，在宿主面板“设备”页批准：

1. 设备上的应用显示一个二维码，里面是宿主地址（设备调宿主时 `ctx.device.base` 给的就是它连宿主用的地址；收据夹用自定义链接 `treaderos-receipts://pair?host=…&lan=…`，手机扫了直接打开客户端）。
2. 手机 `POST /v1/pair/start`，body `{name, model}`，回 `{pairId, code, …}`，把 `code` 显示出来让人去面板上对。
3. 手机每隔两三秒 `POST /v1/pair/poll`，body `{pairId}`：202 是还在等，200 是批准了（回 `token` 和设备 id），410 是被拒或过期。
4. 以后每个请求带 `Authorization: Bearer <token>`。回 401 说明在面板上被解除配对了，让用户重新配对。

令牌要加密存（安卓用 Android Keystore 的密钥加密），不进系统备份。

#### 只碰自己的应用

宿主发给手机的是**完整的设备令牌**：拿着它能调这台宿主上任何应用的设备函数。宿主不会替你限制，所以客户端自己要守住边界：所有请求发出前和白名单比一遍，应用 id 写死，名单外的直接拦下。收据夹的白名单（`Api.kt`）：

```
/v1/pair/start   /v1/pair/poll
/v1/lan          /v1/lan/ping
/v1/apps/tools.receipts/call/<函数>
/v1/apps/tools.receipts/up/<口令>
/v1/apps/tools.receipts/blob/<sha>
```

在说明里也要讲清楚：这条限制只在客户端里，手机丢了要去面板上解除配对。

The host hands the phone a full device token that could call any app's device functions. The host does not narrow it, so the client must: check every request against a hard-coded allow-list for its own app id, and tell users to unpair a lost phone in the panel.

#### 调用、上传、下载

| 做什么 | 怎么做 |
| --- | --- |
| 调函数 | `POST /v1/apps/<id>/call/<fn>`，body `{args}`，回 `{result}`；出错回 `{error}`（就是 `server.js` 抛的 `e.message`）。函数要列在 `remote.functions`。宿主那边 `ctx.via` 是 `"device"`，`ctx.device.id` 是这台手机 |
| 传文件 | 两步。先调自己的函数（比如 `newUpload`），里面 `ctx.upload.create({fn: "ingest", exts: [".jpg"], …})` 拿一次性口令，返回 `path`；再 `POST <path>?name=<文件名>`，body 是文件本身。宿主收完调 `ingest(ctx, {file, name, size})` |
| 取文件 | 函数返回 `ctx.blob.put(…)` 的 `{$blob}`，手机 `GET /v1/apps/<id>/blob/<sha>`，要带令牌 |
| 局域网直连 | 配对后 `GET /v1/lan` 拿 `{port, addrs, cert}`，**只认这张自签名证书**（钉住），`GET /v1/lan/ping` 通了就走局域网，失败马上退回外网地址 |

上传有几个坑：

- **上传接口不回你的 id**：`POST /up/…` 只回 `{ok, message}`（`message` 是 `ingest` 返回的 `message`）。要拿到新记录的 id，客户端给每个文件一个自己的唯一号（收据夹叫 `cid`），`newUpload` 时带上；传完再用同一个唯一号调一次 `newUpload`，宿主认出已经收过，回 `{exists, id}`。这也顺便解决了重传：断网重试不会多出一条。
- **`ingest` 不知道是哪台手机传的**：它被调时 `ctx.via` 是 `"upload"`，没有设备信息。要带过去的东西（唯一号、手机填的备注）在 `newUpload` 里按口令存进 `ctx.kv`，`ingest` 按文件名里的口令取出来。
- **口令是一次性的、会过期**：开始收就作废。传到一半断了，重新调 `newUpload` 拿新口令；`POST` 回 410 也是重新拿。
- **从外网隧道一次最多 100 MB**：照片在手机上先缩好再传。收据夹的原图是第二次单独传（`kind: "orig"`），默认只在 Wi-Fi 下传。

#### 手机端的数据

和设备一样离线优先：列表、缩略图、看过的整图都缓存在手机上，打开先显示缓存，再去宿主取新的。多端怎么同步见第 7 节“多端同步”。拍好的东西先进 App 私有目录的上传队列，宿主确认收到前不删（安卓用 WorkManager，有网就传、断了按退避重试）。

#### 发布

每个客户端一个签名密钥，丢了以后的版本就没法覆盖安装，要另外备份。仓库里的写法见 `.github/workflows/client-receipts-android.yml`：打 tag `<名字>-android-v<版本>` 时编签名的 APK，发这个版本的 Release，同时把固定 tag `<名字>-android-latest` 换成它、文件名固定——manifest 的 `clients.android` 填这个固定地址，就永远指向最新版。新加一个客户端：复制这个工作流，改目录、tag 前缀、APK 文件名和 Secret 名；生成自己的 keystore，base64 后放进 Secret（用 `base64 -w0 <文件> | gh secret set <名字>`，别用 PowerShell 5.1 管道，会带进多余字符）；再把新工作流加进 `firmware.yml` 的 `paths-ignore`。**先发 APK 再合并应用**，不然商店里的下载按钮会先 404 一阵。

## 6. 文件放在哪 / Where files live

### 6.1 TF 卡

```
TF 卡根目录/
├── Apps/
│   ├── .inbox/              ← 待安装的 .tpk（装好就移走；坏包改名 .failed）
│   └── <应用 id>/
│       ├── code/<哈希>/     ← 解开的包（只读，系统管）
│       ├── data/            ← 应用自己的数据：store.json（storage）和 data: 路径
│       └── cache/           ← 系统给 remote.cache 用
├── books/                   ← 共享书库（TXT / EPUB）
│   └── .covers/             ← 书的封面：<书文件名>.jpg（下载带来，或自己放）或 .cov（fs.makeCover 做的）
├── comics/                  ← 共享漫画：一个文件夹一个系列（每话一个 CBZ），或单本 CBZ
│   └── .covers/             ← 漫画封面 <系列或单本名>.cov
├── pictures/                ← 共享图片：每个应用存图用自己的子文件夹（如 pictures/小红书/）
├── fonts/  ime/             ← 字体、拼音词库（系统用）
└── TreaderOS/               ← 系统设置（config.json、wifi.bin、bt-hid.bin、reader.cfg）和崩溃记录 crash.log，应用碰不到
```

书的封面按完整文件名找：`books/三体.txt` 的封面是 `books/.covers/三体.txt.jpg`（基准 JPEG，3:4，比如 300×400；灰度最好）。自己拷进去的 TXT 想要封面，就照这个名字放一张；没有封面的显示文字封面。EPUB 自带的封面书架会自己做成 `.cov`。

**读写规范**：

1. 自己的东西放 `data:`。往共享目录（`books/`、`comics/`、`pictures/`）放东西时，用户应该能看懂、别的应用也能用：书就是一本完整的 TXT / EPUB，漫画就是 CBZ，图片就是 JPEG。存图用自己名字的子文件夹。
2. **不要产生大量小文件**。TF 卡上建、删小文件非常慢（几千个小文件能让卡卡住很久）。缓存要么打包（比如一条帖子的所有图打成一个 CBZ），要么合进一个大文件。
3. **要有上限**。缓存按条数和总大小都设上限，旧的先删（参考小红书：最多 30 条、48 MB）。用户的书、漫画、图片不算缓存，不要替用户删。
4. 写文件先写 `.part` 再改名（`remote.save`、`fs.copy`、系统都是这么做的），断电不会留下半个文件。
5. 卸载应用：用户可以选保留数据（只删 `code/`）或连数据一起删（整个 `Apps/<id>/`）。共享目录里的东西不随应用删。
6. 以点开头的文件和文件夹（`.covers`、`.inbox`）`fs.list` 不列出，放内部用的东西。

### 6.2 宿主

```
data/                        ← compose 里挂进容器的 /data
├── Apps/<应用 id>/
│   ├── code/                ← 应用包（宿主管，保留最近几个版本，可以回退）
│   ├── data/
│   │   ├── kv.json          ← ctx.kv
│   │   ├── files/           ← ctx.files，也是 Python 脚本的工作目录
│   │   └── blobs/           ← ctx.blob（设备取走后要删）
│   ├── settings.json        ← 面板里填的应用设置
│   ├── schedule.json        ← 定时任务的上次结果和下次时间
│   ├── logs/app.log         ← ctx.log（超过 1 MB 轮换）
│   ├── browser/             ← 这个应用用登录模式时的浏览器资料
│   └── python/venv/         ← 这个应用的 Python 环境
└── host/                    ← 宿主自己的：配对的设备、签名密钥、隧道设置、日志
```

宿主上同样要有上限：抓下来的数据保留条数有上限，blob 取走就删、没取走的定时过期（参考小红书 6 小时）。

---

## 7. 常见做法 / Patterns

- **离线列表**：联网拿到的列表存进 `storage`，打开时先画存着的，再在后台刷新；刷新失败只写一行提示。
- **长任务**：设备调 `start` → 宿主 `ctx.background` 干活 → 设备每 3 秒调 `status` → 好了交回 blob → 设备 `remote.save` → 调 `release` 删宿主那份。用户离开应用就停止查询（应用已经停了），下次打开接着查。
- **图片**：宿主一律转成屏幕大小的灰度基准 JPEG（`ctx.image.gray`），设备解得快、省内存。设备看图解码时能用的内存有限，渐进式 JPEG、大 PNG 尽量别直接交给设备。
- **进度**：看书看漫画用 `onProgress` 随时存，不要只在返回时存（应用随时可能被切走）。
- **删东西要确认**：删书、删漫画、卸载都先弹 `dialog`，说清楚删了找不回来。
- **按时拉内容**：放进 `schedule`，间隔、开关、睡眠时段做成设置项让用户改；设备上的“刷新”只是立刻多拉一次。
- **内容流列表**：用 `post` 卡片。缩略图让宿主裁好转灰度（`ctx.image.gray`，`fit: "cover"`；左边封面 300×400，正文下面的图 480×310），设备后台取、存进打包缓存 `data:thumbs.pack#<id>`（见 3.6，不要一张一个文件），每取到一批重画一次。固件有 `remote.unpack` 时一批 8 张：`server.js` 的 `thumbs({items})` 三路同时取图、打成一个 zip 存成十分钟的短期 blob（`ctx.blob.put(zip, type, {ttl: 600})`，宿主到期自己删，设备不用再来说一声），设备 `remote.unpack` 一次存完，先取眼前这一页附近的（`ui.page()`）；老固件退回一张张 `thumb` / `thumbDone`。**缩略图在定时拉取时就做好**（这时图片地址还新鲜，有的网站的图片地址几天后就失效），存成 `ctx.files` 里的 `thumbs/<id>.jpg`，跟着条目一起删；设备要时直接打包给它，不用现去下载，没做到的再现做并存下。完整写法见 `apps/xhs.notes`。点开一条照样用 `tabs` 分“图片 N | 正文 | 评论 N”，评论用 `post` 加 `avatar: false`。
- **多端同步**（设备、手机、面板都能改同一批数据时）：宿主是正本，每条改动发一个递增的序号；各端存着自己同步到哪个序号，调 `list({since})` 只取之后的。删除不能直接没了，要留一条删除记录（id 加序号），留一段时间（收据夹 180 天），各端先应用删除再应用新数据；某一端太久没同步、删除记录已经清掉了，就回 `reset` 让它整个重取。收藏这类标记也存在宿主上，各端读同一份；离线时点的先排队，联网再交。缓存各端自己管（设备卡小、手机大，上限不一样），但都按“最久没看的先删、收藏的不删”。完整写法见 `apps/tools.receipts`。
- **边读边拉的长内容**：见 7.1。
- **关注列表、登录**：放在宿主面板页（5.2），列表存在 `ctx.kv`；用 WebDAV 备份的写法见 `apps/xhs.notes/dav.js`（小红书、微博的备份文件和 Treader 同名同格式，能互相恢复）。

### 7.1 边读边拉的长内容（自己的阅读页）/ Long content fetched while reading

内容是**一个完整的文件**（书、整篇文章、漫画）就用系统阅读器 `ui.read`：翻页、进度、字号它都管好了。内容要**一段段从宿主拉、边读边往后接**（宿主的浏览器正在一页页抓、总长不知道、一次给不完）时，系统阅读器接不了，就用 `ui.render` 自己画阅读页。固件 0.0.36 起有一套积木专门给这种页面用：

| 要做的 | 用什么 |
| --- | --- |
| 点左右翻页 | `opts.tapTurn: true` |
| 这一页的字号、行距（只管这一页，不改系统） | `opts.text: {size, lead}` |
| 从读到的地方打开，前面还能往回翻 | `opts.openAt` + 新的 `keepPage` 名字 |
| 准确知道读到哪个字（记进度、换字号后回到原处） | `ui.page().at` |
| 章名（大一号的粗体，跟着字号走） | `{type: "text", style: "heading"}` |
| 往后接内容时停在原来那页 | 同一个 `keepPage` 名字接着 `ui.render` |

做法：

1. **窗口**：页面里放的是一个“窗口”——读到的地方前面一点（往回翻用，几千字就够）加后面一些（往后读用，多些）。整页正文控制在三四万字以内，排版快。内容按段（几千字一段）存在打包缓存里（`data:<名字>.pack#<键>`，见 3.6），窗口从缓存里拼。
2. **打开**：把读到的那段在**段落开头**处切成两块 `text`，前一块放前面的文字，`openAt` 指后一块；`keepPage` 用一个新名字（比如 `"rd-" + win`，每开一次新窗口 `win` 加一）。这一页就从读到的段落开始，往回翻能看到前面那块。
3. **往后接**：每秒看一次 `ui.page()`，快到最后几页时把下一段接在后面，用**同一个** `keepPage` 名字重画，停在原处；缓存里没有就向宿主要（一次一个请求，宿主还没下好就过几秒再问）。
4. **记进度**：`ui.page().at` 的 `block` 对回你记下的“这块是哪一段从第几个字起”，加上 `offset` 就是读到的字。自己给段落加了缩进之类的，换算时减掉。进度随时存，不要只在离开时存。
5. **窗口太长了、换了字号行距**：按第 2 步在读到的地方重开一个窗口（新 `keepPage` 名字），前面的段只留一点。

```js
// 窗口：segs 是拼进来的段，head 是读到的那段，cut 是读到的段落在那段里的开头。/ The window: segs are the pieces
// in it, head the piece being read, cut the start of the paragraph being read within it.
let blocks = [];   // body 下标 → 哪一段、从第几个字起 / Body index → which piece, from which character
function readPage() {
  const body = [];
  blocks = [];
  let openAt = -1;
  const block = (j, from, to) => {
    blocks[body.length] = { j, from };
    body.push({ type: "text", text: segs[j].text.slice(from, to) });
  };
  segs.forEach((seg, j) => {
    if (j === head && cut > 0) {
      block(j, 0, cut - 1);        // 读到的段落前面 / Before the paragraph being read
      openAt = body.length;
      block(j, cut);               // 从读到的段落起 / From the paragraph being read
    } else {
      if (j === head) openAt = body.length;
      block(j, 0);
    }
  });
  ui.render({ title, back: true, body }, { keepPage: "rd-" + win, openAt, tapTurn: true, text: { size, lead } });
}
// 读到哪：/ Where the reader is:
const at = ui.page().at;
const m = at && blocks[at.block];
const spot = m && { seg: segs[m.j], off: m.from + at.offset };
```

完整写法（向宿主一段段要、前后各备多少、换字号、老固件退回只从读到的段落显示）见 `apps/weread.web` 的在线看（`app.js` 里的 `placeAt`、`where`、`tick`、`readPage`，宿主那边是 `server.js` 的 `segments`）。

---

## 8. 发布 / Publishing

1. 升 `version`，`python tools/tpk.py pack apps/<id> -o build/tpk` 打包。
2. 有 `server.js` 的：在宿主面板上传；设备同步。只有设备端的：也可以直接发 `.tpk`，用户 Wi-Fi 安装或拷进 `Apps/.inbox/`。
3. 官方应用合进 main 后，CI 会把它放进应用商店和 `-apps.zip`，用户在商店或宿主面板里装。

仓库里的现成应用都是很好的例子：`apps/library.books`（书架、封面、Wi-Fi 传书）、`apps/library.comics`（封面网格、上一话 / 下一话）、`apps/library.files`（后台复制删除）、`apps/library.pictures`（看图、壁纸）、`apps/tomato.books`（宿主下载 + blob + 封面）、`apps/weread.web`（共享浏览器里记网页画的字、宿主下载队列分批用浏览器、面板页管下载）、`apps/xhs.notes`（共享浏览器、防风控、缓存上限、面板页、定时任务、WebDAV 备份）、`apps/x.posts`（Cookie 导入、两个定时任务）、`apps/webtoon.comics`（后台转图打包 CBZ）、`apps/hupu.bbs`（按需取、宿主把正文做成带插图的 EPUB、应用自带图标）、`apps/tools.receipts`（安卓手机客户端、多端同步和收藏、面板改数据、WebDAV 备份）。
