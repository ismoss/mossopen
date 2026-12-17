# 安装与刷机 / Install and flash

TreaderOS 跑在小纸 Pico（Read Pico，ESP32-S3）和 Metalio E-Ink4-Plus（ESP32-S31）上，两种设备用同一个版本号一起发布，
但全量包和升级包各是各的（文件名带 `metalio-e-ink4-plus` 的是 Metalio 的）。网页刷机先选设备，会核对文件和连上的芯片。
Metalio 的引导程序在 0x2000、全量包从 0x0 写、不要整片擦除，细节和 esptool 命令见[它的说明](../boards/metalio-e-ink4-plus/README.md)；
从 CrossMux 迁移还涉及分区布局变更。

装好需要三样东西：**固件**、**TF 卡**，以及可选的**宿主**（番茄、微信读书、小红书、
微博、X、WEBTOON 这些联网应用要它）。

TreaderOS runs on Read Pico (ESP32-S3) and Metalio E-Ink4-Plus (ESP32-S31), published together under one version
with separate full and upgrade images (Metalio's have `metalio-e-ink4-plus` in the name). The web flasher asks for the
device and checks the file and the connected chip. Metalio's bootloader is at 0x2000, its full image is written from
0x0 and the chip must not be erased whole; see [its notes](../boards/metalio-e-ink4-plus/README.md) for esptool
commands. You need the **firmware**, a **TF card** and, optionally, the **host** (needed by the
online apps: Tomato, WeRead, Xiaohongshu, Weibo, X and WEBTOON).

## 1. 下载 / Download

到 [Releases](https://github.com/ismoss/mossopen/releases) 下载“最新构建”（`treaderos-latest`）或某个版本：

| 文件 / File | 用途 / Use |
| --- | --- |
| `treaderos-<版本>-full.bin` | 小纸 Pico 的全量包，第一次装用 / Read Pico full image for a first install |
| `treaderos-<版本>-upgrade.bin` | 小纸 Pico 的升级包 / Read Pico upgrade |
| `treaderos-metalio-e-ink4-plus-<版本>-full.bin` | Metalio 的全量包，第一次装用，从 0x0 写 / Metalio full image for a first install, written from 0x0 |
| `treaderos-metalio-e-ink4-plus-<版本>-upgrade.bin` | Metalio 的升级包 / Metalio upgrade |
| `treaderos-<版本>-apps.zip` | 官方应用包（宿主和设备用同一个 `.tpk`），两种设备通用 / Official app packages (one `.tpk` serves host and device), for both devices |

## 2. 刷固件 / Flash the firmware

设备用 USB-C 连电脑，**保持亮屏**（深睡时 USB 是断开的，电脑看不到设备）。

Connect over USB-C and **keep the screen awake** (USB is off in deep sleep).

有没有新固件可以在设备上查：设置 › 升级和恢复 › 系统升级（要连着 Wi-Fi）。点「检查更新」先看有没有新的，有的话会把版本号和更新内容列出来，点「开始更新」才下载，装好可以选重启或关机；设置和数据都保留。同一页也有网页刷机的二维码。每版的变化见 [CHANGELOG.md](CHANGELOG.md)。

To see whether newer firmware exists, open Settings › Update & restore › System update on the device (Wi-Fi needed). “Check for
updates” tells you whether there is one; a newer version shows its number and notes, and the download starts on “Start
update”. Afterwards you choose restart or power off, with settings and data kept. The same page carries the web flasher QR
code. See [CHANGELOG.md](CHANGELOG.md) for each version.

### 网页刷机（推荐）/ In the browser (recommended)

用电脑上的 Chrome 或 Edge 打开 [项目主页](https://ismoss.github.io/mossopen/#flash)，先选设备，拖入下载的固件，选一种方式：
/ Open the [project page](https://ismoss.github.io/mossopen/#flash) in desktop Chrome or Edge, pick the device, drop
the firmware and choose a mode:

| 方式 / Mode | 写什么 / Writes | 设置 / Settings | 用全量包还是升级包 / File |
| --- | --- | --- | --- |
| 升级 / Upgrade | 只有主程序 / The app only | 保留 / Kept | 两个都行 / Either |
| 完整安装 / Full install | 引导程序、分区表、主程序，跳过设置区 / Bootloader, partition table, app; skips settings | 保留 / Kept | 全量包 / Full image |
| 擦除设备 / Erase the device | 小纸 Pico：先清空整片 Flash，再写全量包；Metalio：从 0x0 写入整个全量包，设置区一起清空 / Read Pico: clears the whole flash, then the full image; Metalio: the whole full image from 0x0, clearing the settings area | **全部删除** / **All removed** | 全量包 / Full image |

**第一次刷 TreaderOS 必须用全量包、选“完整安装”并勾选“擦除设备”。** TreaderOS 有自己的分区表（见下），和 Treader 等其他
固件不一样，不擦除直接刷可能起不来。以后升级只用升级包；系统出问题时也可以再擦除重装。TF 卡上的文件都不受影响。

**The first time you flash TreaderOS, use the full image, choose "Full install" and tick "Erase the device".**
TreaderOS has its own partition table (below), different from Treader and other firmware, and may not boot without
erasing. Later upgrades use the upgrade file only; erasing and reinstalling also fixes a broken system. Files on the TF
card are never touched.

| 地址 / Offset | 大小 / Size | 内容 / Contents |
| --- | --- | --- |
| 0x0（Metalio 是 0x2000）/ 0x0 (0x2000 on Metalio) | 到 0x8000 / up to 0x8000 | 引导程序 / Bootloader |
| 0x8000 | 4 KB | 分区表 / Partition table |
| 0x9000 | 28 KB | NVS：配对令牌、Wi-Fi 钥匙等设置 / NVS: settings such as the pairing token and Wi-Fi key |
| 0x10000 | 8 KB | otadata：OTA 槽位选择与回滚状态 / otadata: slot selection and rollback state |
| 0x20000 | 7 MB | 主程序槽 A（`ota_0`）/ app slot A (`ota_0`) |
| 0x720000 | 7 MB | 主程序槽 B（`ota_1`）/ app slot B (`ota_1`) |

**双槽分区表从 2026-12-14 起启用**（两块板共用 `partitions_16M.csv`）。从旧单分区固件（factory 从 0x10000 一直到 16 MB 末尾）升级到本版，**必须整片擦除重装**，不能只写升级包。
/ **The dual-slot table ships from 2026-12-14** (shared by both boards). Upgrading from the old single-partition layout
(factory from 0x10000 to the end of 16 MB) to this version **requires a full erase and reinstall**, not an upgrade-only
write.

### 用 esptool / With esptool

[esptool](https://docs.espressif.com/projects/esptool/)（`pip install esptool`），`COM6` 换成你电脑上的串口。
**建议先整片备份一次**（16 MB，几分钟），出了问题可以整片写回：

With [esptool](https://docs.espressif.com/projects/esptool/) (`pip install esptool`); replace `COM6` with your port.
**Back up the whole flash first** (16 MB, a few minutes):

**小纸 Pico / Read Pico：**

```
python -m esptool --chip esp32s3 -p COM6 read-flash 0 0x1000000 backup.bin
```

第一次安装：擦除设备后写全量包（所有设置和原来的固件都会删掉）/ First install: erase, then write the full image (removes all settings and the old firmware):

```
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash --erase-all 0x0 treaderos-<版本>-full.bin
```

升级（设置、Wi-Fi、配对都保留；写进 `ota_0`）/ Upgrade (settings, Wi-Fi and pairing stay; writes into `ota_0`):

```
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash 0x20000 treaderos-<版本>-upgrade.bin
```

**Metalio E-Ink4-Plus：** 芯片写 `esp32s31`；全量包写到 0x0，**不要加 `--erase-all`**（引导程序在包里 0x2000 处，包里的设置区
是空白，写进去就清空了原厂设置）。先备份，原厂分区表不同，只有这份备份能恢复原厂固件。/ Use chip `esp32s31`; write the
full image to 0x0 **without `--erase-all`** (the bootloader sits at 0x2000 inside it, and its blank settings area clears
the stock settings). Back up first: the stock partition table differs and only this backup restores the stock firmware.

```
python -m esptool --chip esp32s31 -p COM6 read-flash 0 0x1000000 metalio-backup.bin
python -m esptool --chip esp32s31 -p COM6 -b 460800 write-flash 0x0 treaderos-metalio-e-ink4-plus-<版本>-full.bin
python -m esptool --chip esp32s31 -p COM6 -b 460800 write-flash 0x20000 treaderos-metalio-e-ink4-plus-<版本>-upgrade.bin
```

（第二条是第一次安装，第三条是以后升级。/ The second line is the first install, the third a later upgrade.）

用 esptool 时不要把全量包当升级写：全量包里设置区是空白，从 0x0 整个写进去等于清空设置。两种设备的文件不能混用。

Do not write the full image from 0x0 to upgrade with esptool: its settings area is blank, so writing it whole clears
the settings. Never mix the two devices' files.

> 想换回 Treader：用 Treader 自己的刷机方式擦除后重装，它的分区表会一起写回。
> To go back to Treader, erase and reinstall with Treader's own flasher, which writes its partition table back.

## 3. TF 卡 / TF card

插一张 FAT32 格式的 TF 卡就行，不用先拷文件：中文字体、拼音词库都内置在固件里，卡上要的文件夹（`fonts/`、
`pictures/`、`Apps/` 等）开机自动建。书架、漫画、图库、待办、文件管理这些应用在[应用商店](https://ismoss.github.io/mossopen/store.html)
或宿主面板里装。

想用自己的字体：把 `.ttf` 放进卡上的 `fonts/` 文件夹，在“设置 › 显示 › 系统字体 › 选择字体”里选，重启后生效（固件 0.0.35 起；更早
的固件开机用 `fonts/` 里按名字排第一个）。卡上各个文件夹的说明见 [sdcard/README.md](../sdcard/README.md)。

**不联网升级**（固件 0.0.54 起）：把升级包改名成 `treaderos-upgrade.bin`（也认 `TreaderOS.bin`）放到 TF 卡根目录，
插卡后进“设置 › 升级和恢复 › 系统升级 › TF 卡升级”，点“检查”看认到的版本和大小，点“安装”才写进备用槽，重启生效。
包和板型对不上（小纸 Pico / Metalio 的文件不能混刷）、比更新槽还大、或者版本和现在这版一样，都会在“检查”这一步报出来，
不写任何分区。
TF 卡升级只换应用，不动引导程序和分区表；要从别的系统换过来或卡刷坏了，仍走上面的 USB 完整刷机。

Any FAT32 TF card will do, with nothing to copy first: the font and pinyin lexicon are built into the firmware, and
the folders the card needs (`fonts/`, `pictures/`, `Apps/` and so on) are created at boot. Install Books, Comics,
Gallery, To-do, Files and the rest from the [app store](https://ismoss.github.io/mossopen/store.html) or the host
panel.

To use your own font, put a `.ttf` in `fonts/` on the card and pick it in Settings › Display › System font › Font; it applies after
a restart (firmware 0.0.35+; earlier firmware uses the first one in `fonts/` by name). The card folders are described in
[sdcard/README.md](../sdcard/README.md).

**Upgrading without a network** (firmware 0.0.54+): rename the upgrade image to `treaderos-upgrade.bin` (or
`TreaderOS.bin`) and put it at the card root, then open Settings › Updates and recovery › System update › TF card
upgrade. "Check" shows the version and size it found and writes nothing; "Install" writes it into the inactive slot and
reboots. A package for the other board, a wrong size or a version not newer than the running one is reported by
"Check" before anything is written. A TF card upgrade replaces the application only, never the bootloader or the
partition table; switching from another system or recovering a broken TF card upgrade still needs the full USB flash above.

## 4. 宿主（可选）/ Host (optional)

联网应用要一个宿主：在 NAS 或任何能跑 Docker 的机器上部署，见 [host/README.md](../host/README.md)（在中国大陆用国内版 `docker-compose.cn.yml`，见其中“在中国大陆”一节）；没有 NAS 或服务器，装一个 App 把安卓手机变成宿主，见 [host/android/README.md](../host/android/README.md)。部署好以后：

1. 设备上 **设置 › 连接与时间 › 宿主** 填宿主地址，点 **配对**，在宿主面板上批准；
2. 在宿主面板上传 `-apps.zip` 里的应用包（或单独的 `.tpk`），设备上点 **从宿主同步应用**。

The online apps need a host on a NAS or any Docker machine (see [host/README.md](../host/README.md); in mainland China use
the China edition `docker-compose.cn.yml`, see its "In mainland China" section), or, without one, an
Android phone running the host app (see [host/android/README.md](../host/android/README.md)). Then enter the host
address under **Settings › Connection & time › Host** on the device, pair and approve it in the host panel, upload the app packages from
`-apps.zip` in the panel and sync apps on the device.

## 常见问题 / Troubleshooting

- **电脑看不到串口**：设备睡着了，短按电源键唤醒到桌面再刷；换一根能传数据的线。/ No serial port: wake the device to the
  desktop first; try a data-capable cable.
- **刷完起不来或还是旧固件**：第一次安装没擦除。用全量包、勾“擦除设备”重刷一次。/ Does not boot, or still the old
  firmware: the first install was not erased. Flash the full image again with "Erase the device" ticked.
- **网页提示文件或芯片对不上**：设备选错了，或者下载的是另一种设备的固件（Metalio 的文件名带 `metalio-e-ink4-plus`）。
  改选设备或换对应的文件；两种设备的固件不能混刷。/ The web flasher says the file or chip does not match: the wrong
  device is chosen, or the firmware is for the other device (Metalio's files have `metalio-e-ink4-plus` in the name).
  Pick the right device or file; the two devices' firmware must never be mixed.
- **缺字、不能输入中文**：TF 卡文件没复制，或复制的是 `sdcard` 文件夹本身而不是里面的内容。/ Missing glyphs or no
  Chinese input: the card files are missing or nested one folder too deep.
