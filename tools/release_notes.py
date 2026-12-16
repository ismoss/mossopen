#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""写固件发布说明：固定的刷机说明，末尾带 docs/CHANGELOG.md 最新的几段（夹在 <!-- changelog --> 标记之间）。

设备“设置 › 升级和恢复 › 系统升级”只读“最新构建”这一个发布，从标记之间挑出比自己新的版本显示。

Write the firmware release notes: the fixed flashing notes, ending with the newest sections of docs/CHANGELOG.md
between <!-- changelog --> markers. The device's update check reads only the latest build's release and shows the
versions newer than itself from between the markers.

  python tools/release_notes.py <version> <commit> <out dir>   → <out>/latest.md, <out>/version.md
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEEP = 12   # 带最新的几段 / How many of the newest sections to carry


def changelog():
    text = (ROOT / "docs" / "CHANGELOG.md").read_text(encoding="utf-8")
    parts = re.split(r"(?m)^## ", text)[1:]
    body = "\n\n".join("## " + p.strip() for p in parts[:KEEP])
    return "\n\n## 更新记录 / Changelog\n\n<!-- changelog -->\n" + body + "\n<!-- /changelog -->\n"


def main():
    ver, sha, out = sys.argv[1], sys.argv[2], Path(sys.argv[3])
    out.mkdir(parents=True, exist_ok=True)
    latest = f"""main 上最新的 TreaderOS（{ver}，提交 {sha}），一有改动就自动替换。网页刷机（https://ismoss.github.io/mossopen/#flash）先选设备，会核对文件和连上的芯片；刷机方法见 docs/INSTALL.md。

**小纸 Pico（ESP32-S3）**
- `treaderos-{ver}-full.bin`：全量包。**第一次装 TreaderOS 必须擦除设备后写全量包**（网页刷机选“完整安装”并勾“擦除设备”），TreaderOS 的分区表和其他固件不同。
- `treaderos-{ver}-upgrade.bin`：升级包，写到 0x20000（`ota_0`）；设置、Wi-Fi 和卡上数据都保留。

**Metalio E-Ink4-Plus（ESP32-S31）**
- `treaderos-metalio-e-ink4-plus-{ver}-full.bin`：全量包，**从 0x0 写**（引导程序在包里 0x2000 处）。第一次装先备份整片 Flash，网页刷机选“完整安装”并勾“擦除设备”；不要整片擦除。
- `treaderos-metalio-e-ink4-plus-{ver}-upgrade.bin`：升级包，写到 0x20000（`ota_0`）；设置、Wi-Fi 和卡上数据都保留。

**两块板通用**
- `treaderos-{ver}-apps.zip`：官方应用包，每个应用最新的 `.tpk`（宿主和设备用同一个包）：在宿主面板上传，或拷进 TF 卡 `Apps/.inbox/`。

The latest TreaderOS on main, replaced on every change. The web flasher (https://ismoss.github.io/mossopen/#flash)
asks for the device first and checks the file and the connected chip; see docs/INSTALL.md. Read Pico (ESP32-S3):
`treaderos-{ver}-full.bin` (the first install must erase the device, then write the full image; TreaderOS has its own
partition table) and `treaderos-{ver}-upgrade.bin` (at 0x20000, `ota_0`, settings and data kept). Metalio E-Ink4-Plus
(ESP32-S31): `treaderos-metalio-e-ink4-plus-{ver}-full.bin`, written from 0x0 (the bootloader sits at 0x2000 inside it;
back up the whole flash first and do not erase the whole chip) and `treaderos-metalio-e-ink4-plus-{ver}-upgrade.bin`
(at 0x20000, `ota_0`). For both: `-apps.zip`, the
official app packages (one `.tpk` serves host and device), uploaded in the host panel or copied into Apps/.inbox/."""
    fixed = f"""TreaderOS {ver} 第一次构建。之后同一版本号上的修改只更新“最新构建”（treaderos-latest）。刷机方法见 docs/INSTALL.md。
First build of TreaderOS {ver}; later changes under the same version only update
the latest build (treaderos-latest). See docs/INSTALL.md."""
    tail = changelog()
    (out / "latest.md").write_text(latest + tail, encoding="utf-8")
    (out / "version.md").write_text(fixed + tail, encoding="utf-8")


if __name__ == "__main__":
    main()
