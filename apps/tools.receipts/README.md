# 收据夹 / Receipts

用手机拍收据，传到自己的宿主上整理保存；墨水屏设备上按月份看、搜索、收藏后离线看，还能导出到图片文件夹。
在外面也能传：手机客户端像设备一样和宿主配对，走宿主的外网隧道。

Photograph receipts with a phone and keep them on your own host; browse by month, search, keep favorites offline and
export to pictures on the e-ink device. Uploads work away from home: the phone client pairs with the host like a
device and uses the host's tunnel.

## 三个部分 / Three parts

| 部分 | 在哪 | 做什么 |
| --- | --- | --- |
| 手机客户端（安卓） | [`clients/tools.receipts/android`](../../clients/tools.receipts/android) | 拍照、找纸张四角、拉正、去阴影、转灰度；填金额、标签、备注；离线排队上传；查看、收藏、导出分享 |
| 宿主 | `server.js`（本文件夹） | 收图，做设备用图（按屏切页的 CBZ）和缩略图，保存全部收据；面板页查、改、收藏、删；WebDAV 备份和恢复 |
| 设备 | `app.js`（本文件夹） | 按月份看列表或缩略图、收藏、详情、整屏看图、搜索、统计、导出到 `pictures/收据夹/`、显示“连接手机”二维码 |

宿主只用 Docker 和安卓宿主都有的接口（`ctx.image`、`ctx.zip`、`ctx.upload`），两种宿主都能跑。不用改宿主，也不用发新固件。

## 用法 / Using it

1. 在宿主面板上装收据夹（应用商店，或上传 `.tpk`），设备上从宿主同步应用。
2. 手机装客户端：设备上打开“收据夹 › 连接手机”，扫最下面的码下载 APK；或者到[应用商店](https://ismoss.github.io/mossopen/store.html)的收据夹详情里下载。
3. 手机客户端扫“连接手机”页上面的码填好宿主地址，手机上显示配对码；在宿主面板“设备”页对上配对码，点“批准”。面板只在局域网打开，所以第一次配对要在家里做，以后在外面也能传。
4. 拍收据、上传。设备打开收据夹自动同步。

## 数据放在哪 / Where data lives

宿主是唯一的正本，保存全部收据，不会自动删；设备和手机上的都是缓存。

- 宿主：`Apps/tools.receipts/data/files/` 下 `index.json`（索引）、`clean/`（处理后的图）、`orig/`（原图，设置里可以不留）、`dev/`（设备用 CBZ）、`thumb/`（缩略图）。
- 设备：索引按月份存在 `data:m<年-月>.json`；缩略图在打包缓存 `data:thumbs.pack`；整图 `data:img/<id>.cbz`，普通缓存最多 200 MB、先删最久没看的。
- **收藏**：记在宿主上，设备和手机共用。收藏的整图主动下载，不算进缓存额度，不会被自动清；取消收藏后按刚看过回到普通缓存。
- 同步：每改一次宿主序号加一，设备和手机按序号要增量；删除留一条记录（180 天），更久没同步的拿全量。

## 导出 / Export

- 设备：详情页底栏“导出”、月份页底栏“导出这个月”、“更多”里的“导出收藏”，存进卡上 `pictures/收据夹/`（宿主上处理好的全尺寸图，要联网）；看图时工具条上的“存图”离线也能存。
- 手机：客户端“导出并分享”，宿主现做一个 zip（图片按月份分文件夹，加 Excel 能开的 `receipts.csv`）。
- 宿主面板：WebDAV 备份（手动或每天自动），电脑上从 WebDAV 那边下载。

## 测试 / Tests

`host/test/receipts.test.js`：上传和去重、补原图、设备图和缩略图、增量同步（改日期跨月、删除、分页、过期重来）、导出 zip、统计、面板页、WebDAV 备份和恢复。

```
cd host && node --test test/receipts.test.js
```
