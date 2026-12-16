# IT之家 / IT Home

看 IT之家（ithome.com）的“最新”和“热榜”：列表、正文、图片、评论都在小纸 Pico 上，不用登录、不用手机。

Read IT Home's "Latest" and "Ranking" lists on Read Pico — lists, article text, pictures and comments, with no
sign-in and no phone.

## 功能 / What it does

- 只有“最新”和“热榜”两个列表，切换按钮在标题栏、刷新图标旁边，翻到第几页都能切。列表是新闻卡片：左边缩略图（宿主转成灰度），
  右边标题、时间和评论数。
- “最新”能一页页往后翻；“热榜”是站点给的固定名单。缩略图一张张在后台取，取到的先画，不用等一整屏。
- 正文照手机上的新闻页一页往下翻：标题、时间作者、第一张图、正文段落、评论。正文和评论一次就回来，不排队、不轮询。
  看过的正文存在卡上，下次打开不再联网。
- 点第一张图进系统看图页，左右翻完整篇；宿主把这些图转成灰度、按一屏一页打成一册 CBZ，下到卡上后翻页不再请求宿主。
- 每一档显示大小（100%～200%，每十位一档）都放得下；页面只在进列表、点刷新、进文章时联网，不在后台定时拉。
- 卡上的缓存有上限：正文、评论和缩略图放在打包缓存里（卡上只有几个段文件，旧的自动轮换掉，没了再向宿主要）；大图包
  最多留 30 篇、合计 48 MB，旧的先删。

- Only two lists, "Latest" and "Ranking", switched from the header next to the refresh icon, so the switch is there on
  any page. Each entry is a news card: cover on the left (grayed by the host), title, time and comment count on the right.
- "Latest" turns pages; "Ranking" is a fixed list from the site. Covers arrive one by one in the background and are drawn
  as they come instead of waiting for a full screen.
- The article scrolls like the phone news page: title, time and author, the first picture, body paragraphs, then comments.
  Body and comments come back in one go — no queue, no polling. A body read once stays on the card and needs no network
  next time.
- Tapping the first picture opens the system reader to turn through the whole set; the host grays those pictures and packs
  them into one CBZ at a screen per page, so later page turns need no host call.
- Fits every display size from 100% to 200% (ten points a step). The app goes online only when a list is opened, refreshed or
  an article is opened — never on a timer in the background.
- Card caches are capped: bodies, comments and covers sit in pack caches (a few segment files on the card; old entries
  rotate out and are fetched again when needed); picture packs keep at most 30 articles and 48 MB, oldest out first.

## 需要宿主 / Needs the host

联网都在宿主上（`server.js`），设备只调用它：列表、正文、评论由宿主用普通请求取（不带 Cookie、不用浏览器、不登录），
图片由宿主转灰度打包。在宿主面板上传 `.tpk` 后，设备“应用 › 管理应用”底栏的“从宿主同步应用”。

All networking runs on the host (`server.js`); the device only calls it. The host fetches lists, articles and comments
with plain requests (no cookies, no browser, no sign-in) and gray-packs the pictures. Upload the `.tpk` in the host panel,
then "Apps › Manage apps" (bottom bar, "Sync apps from host") on the device.

宿主上留一份短时缓存：文章半小时，列表几分钟（可调）；超过条数上限的老文章连同它的图包一起清掉。面板上的“清空”可以把
这些缓存和旧图包一次删掉。某篇的图包没做成（图取不到、转不了）时，宿主记下原因，十分钟内设备再点直接显示原因，不会一遍遍
重新下图。

The host keeps a short-lived cache: articles for half an hour and lists for a few minutes (both adjustable). Old articles
beyond the count cap are dropped together with their picture packs. "清空" on the host panel deletes all of it. When an
article's picture pack fails (pictures unreachable or unconvertible), the host keeps the reason for ten minutes and the
device shows it at once instead of the pictures being fetched again and again.

## 登录 / Sign-in

不需要，也不带 Cookie：取的都是公开的列表、文章页和评论接口。

None, and no cookies are sent: everything comes from the public lists, article pages and comment interface.

## 设置 / Settings

| 设置 / Setting | 默认 / Default | 说明 / Meaning |
| --- | --- | --- |
| 每次取几条 / Entries per fetch | 40 | 10～80，一次向 IT之家要多少条列表 / how many entries one list request asks for |
| 列表在宿主上缓存几分钟 / List cache on the host | 3 | 1～60 分钟 / minutes |
| 每篇显示几条评论 / Comments per article | 20 | 0～60，0 就是不显示 / 0 hides them |
| 每篇最多几张图（看大图时）/ Pictures per article | 12 | 1～40，进“看大图”时最多转几张 / most pictures converted for the reader |
| 宿主上最多留几篇 / Articles kept on the host | 200 | 20～1000，超过就从最老的开始删（连图包）/ oldest dropped first, with their picture packs |

## 礼节 / Manners

只读；请求按需发，列表和文章都在宿主上短时缓存，翻页才取下一页，不在后台定时拉，不做批量下载。

Read only; requests go out on demand, lists and articles are briefly cached on the host, the next page is fetched only
when asked for, nothing runs on a timer, and nothing is bulk-downloaded.
