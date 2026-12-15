# 官方应用 / Official apps

这里是 TreaderOS 的官方应用，也是写应用时最好的参考：每个都是完整、在真机上用着的应用。接口说明见
[应用开发指南](../docs/APP_GUIDE.md)，想把自己的应用放进仓库见 [community/](../community/README.md)。每个应用都能在[应用商店](https://ismoss.github.io/mossopen/store.html)单独下载 `.tpk`。

These are TreaderOS's official apps and the best references for writing your own: each is complete and in daily use
on real devices. The API reference is the [app guide](../docs/APP_GUIDE.md); to contribute an app, see
[community/](../community/README.md). Each app can be downloaded on its own from the [app store](https://ismoss.github.io/mossopen/store.html).

## 只在设备上跑 / Device only

不需要宿主，装上就能用；`library.*` 五个也随 [TF 卡模板](../sdcard/README.md) 自带。

No host needed. The five `library.*` apps also ship with the [TF card template](../sdcard/README.md).

| 应用 / App | 做什么 / What it does | 可以参考 / Good reference for |
| --- | --- | --- |
| [library.todo](library.todo) 待办 | 记待办事项 / A to-do list | 最小的应用：`storage`、`input`、`tabs`、`row` / The smallest app |
| [library.books](library.books) 书架 | `books/` 里的 TXT、EPUB / TXT and EPUB in `books/` | 封面网格和列表切换、`ui.read` 阅读页、`fs.makeCover`、底栏 / Cover grid, reader, dock |
| [library.comics](library.comics) 漫画 | `comics/` 里的系列和 CBZ；手机扫码经宿主优化后传入 / Series and CBZ in `comics/`; phone uploads optimised by the host | 漫画阅读、逐话进度、后台做封面、`ctx.upload` 上传链接、`ctx.image.comicPages` / Comic reading, per-episode progress, upload links, comic page optimising |
| [library.pictures](library.pictures) 图库 | 看 `pictures/` 里的图、设锁屏壁纸 / Pictures and the lock wallpaper | 图片阅读、长按菜单、`pictures:` 权限 / Picture viewing |
| [library.files](library.files) 文件管理 | 整张卡的文件 / Files on the whole card | `card:` 权限、`fs.copy` / `fs.removeTree` 后台进度 / Background file jobs |
| [tools.tvremote](tools.tvremote) 电视遥控 | 当蓝牙遥控器控制电视盒子 / A Bluetooth remote for a TV box | `os.bt.remote`、`bluetooth` 权限、`stack` 排按键、老固件降级 / `os.bt.remote`, the `bluetooth` permission, keys in `stack` rows, older-firmware fallback |

## 设备 + 宿主 / Device and host

设备端是 `app.js`，宿主端是 `server.js`（宿主部署见 [host/](../host/README.md)）。

`app.js` runs on the device and `server.js` on the host (deployment: [host/](../host/README.md)).

| 应用 / App | 做什么 / What it does | 可以参考 / Good reference for |
| --- | --- | --- |
| [tomato.books](tomato.books) 番茄书库 | 书城、榜单、搜索、下载和追更 / Store, ranks, search, downloads, updates | `server.settingHosts`（调用户自己的下载器）、`remote.save` 下载大文件、封面打包缓存 / A user-supplied server, big downloads |
| [weread.web](weread.web) 微读 | 微信读书网页版：搜书、简介目录，宿主用网页版阅读页把正文下成 TXT；不登录下免费章节，扫码登录（可选）后能下已购章节、同步书架 / WeRead web: search, intros and contents; the host saves text through the web reader as TXT; free chapters signed out, purchased ones and the shelf after an optional QR sign-in | 在共享浏览器里记网页画的字（`capture.js`）、宿主排队分批占浏览器、面板页管下载 / Recording what the page draws in the shared browser, batched browser use from a host queue, downloads managed on the panel |
| [jjwxc.books](jjwxc.books) 晋江文学 | 书城、TOP100、搜索、整本下载和追更，扫码登录 / Store, TOP100, search, whole-book downloads and updates, QR sign-in | 照番茄书库的界面、纯 JS DES（`des.js`）、面板页账号密码登录、分章留在宿主只取新章、官方图标 / Tomato-style layout, plain-JS DES, password sign-in on the panel, incremental chapter downloads, the official icon |
| [qidian.books](qidian.books) 起点中文网 | 榜单（按分类）、搜索、整本下载免费章节、免费章节更新 / Rankings by category, search, whole-book downloads and updates of free chapters | 只用网页里带的数据（普通请求，不登录、不用浏览器）、VIP 章不请求只在书末说明 / Only the data the pages embed (plain requests, no sign-in or browser); VIP chapters are never requested |
| [legado.books](legado.books) 阅读 | 导入 Legado（阅读）格式的书源（网址、粘贴或手机上传，可订阅），多个书源一起搜、合并同名书、换源，宿主并行整本下成 TXT 放进书库、追更；书源 JS 在隔离环境里运行 / Import Legado book sources (URL, paste or phone upload, subscribable), search many at once with merged results and source switching, parallel whole-book TXT downloads into the library and updates; source JS runs in a sandbox |
| [webtoon.comics](webtoon.comics) WEBTOON | 发现、订阅、追更下载 / Discover, subscribe, follow along | 长条图按屏切页（`ctx.image.stripPager`）、两行胶囊标签 / Strip paging, many tabs |
| [hupu.bbs](hupu.bbs) 虎扑 | 推荐、关注专区、帖子和回复、比分和球员评分 / Recommended, followed zones, posts and replies, scores and ratings | 按需取（不定时拉）、宿主把正文做成带插图的 EPUB（`ctx.zip`）、短时缓存和清理、应用自带图标 / On-demand fetching, the host builds a picture EPUB of the body, short-lived cache with cleanup, its own icon |
| [dongqiudi.news](dongqiudi.news) 懂球帝 | 足球新闻分类、文章和评论 / Football news tabs, articles and comments | 按需取、只读页面里带的数据（普通请求，不用浏览器）、带图的正文做成 EPUB、纯文字直接显示 / On demand from embedded page data (plain requests, no browser); EPUB for pictures, plain text shown directly |
| [sspai.posts](sspai.posts) 少数派 | 首页推荐、Matrix 和派早报等栏目的文章、热门评论 / Home picks, Matrix and columns such as the morning brief, hot comments | 照懂球帝：按需取网页自己用的 JSON 接口（普通请求，不登录）、七牛缩图参数省流量、分条文章（`body_extends`）读成小标题 / As Dongqiudi: on demand from the site's own JSON interfaces (plain requests, no sign-in), Qiniu resize parameters to save traffic, itemised articles (`body_extends`) read with subheadings |
| [weather.now](weather.now) 天气 | 保存地点、当前天气、12 小时和 7 天预报 / Saved places, current weather, 12-hour and 7-day forecasts | 应用包自带图片（`app:` 路径，固件 0.0.11 起）、老固件换纯文字、设备上缓存离线可看、底栏 / Package pictures via `app:` (firmware 0.0.11), a text fallback on old firmware, offline cache, dock |
| [tools.calendar](tools.calendar) 日历 | 只读订阅 Google、iCloud 等 ICS 日历，月历和接下来 30 天列表，离线看上次同步的；本地日程只存在设备上 / Read-only ICS calendars (Google, iCloud…) as a month grid and a 30-day list, offline from the last sync; local events stay on the device | 宿主解析 ICS、展开重复和时区换算（`ical.js`）、`canvas` 画月历、打包缓存离线看、定时任务和面板页 / Host-side ICS parsing with repeats and zones, a `canvas` month grid, the pack cache for offline, schedule and panel |
| [tools.map](tools.map) 地图 | 搜地点、查路线（步行、骑车、开车）、看地图（不导航）；收藏存在宿主上，离线保存一片地图到卡上 / Search places, find walking, cycling or driving routes and browse the map (no navigation); favourites on the host, offline saves on the card | 宿主取 OSM 瓦片拼图（纯 JS 解 PNG、放大、调灰度）、Photon 和 OSRM 限速和缓存、宿主画路线、`frame` 平移时用 `copy` 只补新露出的部分、后台任务分屏出离线包、卡上最近画面按数量清理、面板页管理收藏 / Host-side OSM tile stitching (plain-JS PNG, enlarging, gray tuning), paced and cached Photon and OSRM, routes drawn on the host, `frame` panning with `copy`, background offline packs, a capped recent-screen cache on the card, a panel page for favourites |
| [tools.pdf](tools.pdf) PDF 阅读 | 手机或电脑把 PDF 传给宿主，设备按整页、按屏宽或双栏离线读，记位置、目录、跳页 / Send PDFs to the host from a phone or computer and read them offline as whole pages, screen width or two columns, with position, contents and go to page | 宿主浏览器跑随包的 pdf.js（`page.route` 供文件、按需分段读）、按空白行分屏、后台分批画并边画边取、宿主缓存按上限清理、卡上自动留 5 本加手动保留、阅读位置设备和宿主互通、上传页同时给二维码和网址 / pdf.js shipped with the app in the host browser (`page.route` serving files, ranged reads), cuts at blank rows, background batches fetchable as drawn, a capped host cache, five automatic plus kept books on the card, positions shared between device and host, an upload page with both QR code and address |
| [douban.movies](douban.movies) 豆瓣影视 | 豆瓣电影（热映、即将上映、热门、口碑、Top250）和剧集（热门、国产、欧美、韩剧、日剧、动画、综艺、口碑）；详情、短评、影评，搜索，本机想看清单 / Douban films and TV series by list; details, short comments, reviews, search and an on-device watch list | 只在点了的时候现取、不定时拉取、不登录；宿主按日期签名调豆瓣 App 接口，apiKey 和签名密钥可在面板换；海报一批转灰度打成一包（`remote.unpack`）；电影 / 剧集两层 `tabs` / Fetched only on tap, no schedule and no sign-in; the host signs Douban app API calls by date, with the apiKey and secret replaceable in the panel; posters grayed and packed per batch (`remote.unpack`); two levels of `tabs` for films and series |
| [flight.status](flight.status) 航班 | 按航班号或航线查航班状态，画成登机牌；记下的航班离线可看 / Flight status by number or route as a boarding pass; saved flights offline | 用 `canvas` 画卡片（估字宽截短）、用户自己的 API Key 且可选三个来源、按航线查靠读出发机场的航班表、只在点“更新”时联网、宿主短时缓存省额度 / A canvas card (estimated text widths), the user's own API key from three sources, route search from the departure board, online only on tap with a short host cache to save quota |
| [demo.board](demo.board) 画布棋盘 | 8×8 棋盘，点格子放子、撤销、清空 / An 8x8 board: tap to place stones, undo, clear | `canvas` 积木的最小示例：包里的图集、格子坐标、`onTap(x, y)`、局部刷新、`runtime: 2` / The smallest `canvas` example |
| [tieba.forum](tieba.forum) 贴吧 | 搜吧、收藏的吧、吧里帖子（最新回复 / 最新发布 / 精品）、帖子和回复、楼中楼 / Forum search, saved forums, threads (latest reply / newest / featured), posts, replies and sub-floors | 不登录只读、贴吧客户端接口签名、纯文字主楼直接显示、带图的做成 EPUB、应用自带图标 / No sign-in, read only, signed client API, text-only first floors shown inline, pictured ones as an EPUB, its own icon |
| [joplin.notes](joplin.notes) Joplin | 笔记本、最近、搜索、看笔记（只读） / Notebooks, recent, search, reading notes (read only) | 读用户自己的 WebDAV 或 Joplin Server、端到端加密在宿主上解开、增量同步、纯文字直接显示、带图的做成 EPUB、可选打开密码（宿主核对） / Reads the user's own WebDAV or Joplin Server, end-to-end decryption on the host, incremental sync, plain notes inline, pictured ones as an EPUB, an optional host-checked opening PIN |
| [immich.photos](immich.photos) Immich | 时间线、收藏、相册、一屏一张看大图、存图（只读） / Timeline, favorites, albums, one photo per screen, saving pictures (read only) | 读用户自己的 Immich（API Key）、宿主转灰度、一组 12 张打成 CBZ 用阅读页看、缓存有上限、官方图标 / Reads the user's own Immich (API key), grayed on the host, groups of 12 packed as a CBZ for the reader, capped caches, the official icon |
| [tools.receipts](tools.receipts) 收据夹 | 手机客户端拍收据传到宿主（在外面也能传），设备上按月份看、搜索、收藏离线看、导出到图片文件夹；宿主面板查改、WebDAV 备份 / Receipts photographed by the phone client and sent to the host from anywhere; browse by month, search, offline favorites and export to pictures on the device; edit and WebDAV backup on the panel | 配套安卓客户端（[clients/tools.receipts/android](../clients/tools.receipts/android)）像设备一样配对、用 `ctx.upload` 两步上传；按序号增量同步和删除记录；整图打成 CBZ 用阅读页看；收藏不进缓存清理 / A companion Android client that pairs like a device and uploads in two steps through `ctx.upload`; seq-based sync with removal records; per-receipt CBZ for the reader; favorites exempt from cache eviction |
| [xhs.notes](xhs.notes) 小红书 | 关注和推荐、看图、正文和评论 / Following, recommendations, pictures, comments | 共享浏览器、定时拉取、面板页、WebDAV 备份、`post` 卡片、打包缓存 / The fullest example |
| [weibo.posts](weibo.posts) 微博 | 关注和热门 / Following and hot | 用浏览器拿游客身份再走普通请求、特别关注 / Visitor cookies |
| [x.posts](x.posts) X | 为你推荐、正在关注 / For You, Following | 远程画面手动登录、两个定时任务、睡眠时段 / Manual sign-in, schedules |

内容类应用都只读：不发帖、不点赞、不改云端数据；请求少而慢，碰到登录、验证码、限流就停下等人处理。

The content apps are read only: no posting, liking or cloud changes; requests are few and slow, and they pause for a
person on sign-ins, CAPTCHAs or rate limits.
