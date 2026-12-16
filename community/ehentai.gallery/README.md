# E-Hentai

> **成人内容提示**：E-Hentai / ExHentai 上的内容可能包含成人（NSFW）内容，仅限成年人使用。请遵守你所在地的法律。
>
> **Adult content**: E-Hentai / ExHentai may include adult (NSFW) material. For adults only; follow the laws where you live.

浏览、搜索 E-Hentai（表站）和 ExHentai（里站）的画廊，下载后在小纸 Pico 上看。

Browse and search E-Hentai and ExHentai galleries and read downloads on Read Pico.

## 功能 / What it does

- 顶上“首页 | 热门 | 收藏 | 书架”；浏览时切表站 / 里站、搜索关键词或标签，作品是封面网格，点开看页数、分类、评分、标签。
- 下载由宿主做：一页页取图、转成灰度整屏，每 100 页打成一卷 CBZ 传到设备，存在本应用自己的空间（不进共享漫画库）。书架、阅读进度、删除都在应用里。
- 下载队列存在卡上，重开应用接着下；看图额度用完（509）就停，第二天点“继续下载”。
- 只有搜索和下载，没有订阅和定时检查更新；列表按需取，不在后台定时拉。

- "首页 | 热门 | 收藏 | 书架" on top; while browsing, switch between E-Hentai and ExHentai and search keywords or tags.
  Galleries are a cover grid; open one for pages, category, rating and tags.
- The host downloads: it fetches page images one by one, converts them to gray full screens and sends a CBZ volume per
  100 pages to the device, kept in this app's own space (not the shared comics library). The shelf, reading progress
  and deletion live in the app.
- The download queue is kept on the card and resumes when the app reopens; when the image quota runs out (509) it
  stops, and "继续下载" continues the next day.
- Search and download only: no subscriptions or timed update checks; lists are fetched on demand, never on a timer.

## 需要宿主 / Needs the host

联网都在宿主上（`server.js`），设备只调用它。在宿主面板上传 `.tpk` 后，设备“应用 › 管理应用”底栏的“从宿主同步应用”。

All networking runs on the host (`server.js`); the device only calls it. Upload the `.tpk` in the host panel, then
"Apps › Manage apps" (bottom bar, "Sync apps from host") on the device.

## 登录 / Sign-in

不登录也能看表站。收藏和里站要登录：宿主面板 › 应用 › E-Hentai › 面板，填账号密码登录一次（密码不保存，只留登录后的
Cookie）；要验证码时，把 `ipb_member_id`、`ipb_pass_hash`、`igneous` 三个 Cookie 粘贴进去。里站需要账号本身有里站权限。

E-Hentai works without signing in; favourites and ExHentai need it. In the host panel › Apps › E-Hentai › panel, log in
once with the account (the password is not kept, only the resulting cookies), or paste the `ipb_member_id`,
`ipb_pass_hash` and `igneous` cookies when a CAPTCHA blocks the login. ExHentai needs an account that has access.

## 设置 / Settings

| 设置 / Setting | 默认 / Default | 说明 / Meaning |
| --- | --- | --- |
| 网页走域前置 / Domain fronting | 开 / on | 网页和接口按 IP 连接、握手不带域名（证书照样核对），所在网络打不开 E-Hentai 时用；IP 列表来自 JHenTai。图片始终直连。/ Pages and the API connect by IP with no host name in the handshake (the certificate is still checked), for networks where E-Hentai does not open; the IP list comes from JHenTai. Pictures always go direct. |
| 下载时每张图之间等几秒 / Seconds between images | 3 | 1～30 |
| 列表在宿主上缓存多久 / List cache on the host | 5 分钟 / min | 1～60 |

## 礼节 / Manners

只读；请求按需发，下载时每张图之间等几秒；额度用完就停，不硬刷，不绕过验证码。

Read only; requests go out on demand, with a few seconds between images while downloading; it stops when the quota
runs out instead of pushing on, and never bypasses CAPTCHAs.
