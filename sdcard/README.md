# TF 卡 / TF card

固件 0.0.35 起不用准备 TF 卡文件：插一张 FAT32 格式的卡就能用。字体、拼音词库内置在固件里，卡上要的文件夹开机自动建，
应用在应用商店或宿主面板里装。这个文件夹里只剩拼音词库的源文件（`ime/`），编译时打进固件。

From firmware 0.0.35 there are no TF card files to prepare: any FAT32 card works. The font and pinyin lexicon are built
into the firmware, the card folders are created at boot, and apps install from the app store or the host panel. This
folder only keeps the pinyin lexicon (`ime/`), embedded into the firmware at build time.

```
TF 卡根目录/
├── Apps/             装好的应用（Apps/<应用 id>/，代码和数据）；.inbox/ 是收件箱，拷进来的 .tpk 回到桌面时安装
├── fonts/            自己的字体：放 .ttf，在“设置 › 显示 › 系统字体 › 选择字体”里选，重启生效
├── pictures/         共享图片：小红书、微博、X 的“存图”存到这里，锁屏壁纸从这里选；电脑拷 JPEG、PNG 进来也行
├── books/、comics/   共享的书和漫画，第一次下载时建
└── TreaderOS/        设备自己的设置和缓存（见下）
```

- `fonts/`：内置字体是源样圆体（Resource Han Rounded）的中日韩常用字版本，生僻字缺；想用别的字体或完整字库，把 `.ttf`
  放进来再到设置里选。只认 TrueType 轮廓的 `.ttf`。没在设置里选过的话，开机照旧用 Treader 设置里选的字体，再没有就用
  `fonts/` 里按名字排第一个（和老版本一样）。
- `books/`、`comics/`、`pictures/` 哪个应用都能用（要对应权限），卸载应用也不删。
- 设备自己生成、不用拷的：`TreaderOS/config.json`（设置）、`TreaderOS/wifi.bin`（保存的 Wi-Fi，加密，钥匙在这台设备
  里）、`TreaderOS/bt-hid.bin`（配对过的蓝牙遥控器等，同样加密）、`TreaderOS/icons.pack.*` 和 `TreaderOS/thumbs.pack.*`
  （图标和缩略图缓存，删了只是重新生成）。
- 和 Treader 共用一张卡也可以：Treader 的 `books/`、`fonts/`、`ime/` 等照样留着，TreaderOS 只多出 `Apps/` 和
  `TreaderOS/`；Treader 保存的 Wi-Fi 会被只读拿来用。

- `fonts/`: the built-in font is a CJK common-character Resource Han Rounded, lacking rare characters; for another font
  or a complete one, put a `.ttf` (TrueType outlines) here and pick it in Settings. If none was ever picked in
  Settings, boot still uses the font picked in Treader's settings, else the first one in `fonts/` by name (as before).
- `books/`, `comics/` and `pictures/` are shared: any app may use them (with the permission) and uninstalling keeps
  them.
- Made by the device, never copied: `TreaderOS/config.json` (settings), `TreaderOS/wifi.bin` (saved Wi-Fi, encrypted
  under a key held by this device), `TreaderOS/bt-hid.bin` (paired Bluetooth remotes and so on, encrypted the same way),
  `TreaderOS/icons.pack.*` and `TreaderOS/thumbs.pack.*` (icon and thumbnail caches, rebuilt if deleted).
- Sharing one card with Treader works: Treader's `books/`, `fonts/`, `ime/` and so on stay; TreaderOS adds only `Apps/`
  and `TreaderOS/`, and reads Treader's saved Wi-Fi without changing it.

## 来源和许可 / Sources and licences

- 内置字体：源样圆体（Resource Han Rounded，Cyano Hao，派生自 Adobe 的思源黑体），SIL Open Font License 1.1，见
  `components/tos_font/assets/OFL.txt`。/ Built-in font: Resource Han Rounded (Cyano Hao, derived from Adobe's Source
  Han Sans), SIL OFL 1.1; see `components/tos_font/assets/OFL.txt`.
- `ime/pinyin-v1.bin`：由 jieba 0.42.1 和 pypinyin 0.55.0（都是 MIT）生成，另外补了常用口语异读（如“谁” shei），见
  `ime/NOTICE.txt` 和 `ime/licenses/`；生成脚本是 `tools/ime/build_pico_ime_dictionary.py`。/ Generated from jieba
  0.42.1 and pypinyin 0.55.0 (both MIT), plus common spoken readings (such as 谁 shei); see `ime/NOTICE.txt` and
  `ime/licenses/`; built by `tools/ime/build_pico_ime_dictionary.py`.
