#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""发布前核对两块板的固件文件：都在、版本号相同、芯片对得上、全量包的引导程序在该在的位置。

Check both boards' firmware files before publishing: all present, one version, the right chip, and the full image's
bootloader where that chip expects it.

  python tools/check_release_files.py <out dir> <version>
"""

import struct
import sys
from pathlib import Path

# 文件名前缀 → (芯片 ID, 全量包里引导程序的位置)。ESP32-S3 是 9、在 0x0；ESP32-S31 是 32、在 0x2000，前面 8 KB 是 0xFF。
# File prefix → (chip ID, bootloader offset in the full image). ESP32-S3 is 9 at 0x0; ESP32-S31 is 32 at 0x2000, with
# 8 KB of 0xFF before it.
BOARDS = {"treaderos-{v}": (9, 0x0), "treaderos-metalio-e-ink4-plus-{v}": (32, 0x2000)}
# 双槽分区：主程序在 ota_0（0x20000），0x10000 是 otadata。/ Dual-slot table: the app lives in ota_0 (0x20000);
# 0x10000 is otadata.
APP_OFFSET = 0x20000


def app(data, at, name):
    """镜像头里的芯片 ID 和应用描述里的版本号。/ The chip ID from the image header and the version from the app
    description."""
    if len(data) < at + 0x100 or data[at] != 0xE9:
        sys.exit(f"{name}: no ESP image at 0x{at:x}")
    if struct.unpack_from("<I", data, at + 0x20)[0] != 0xABCD5432:
        sys.exit(f"{name}: no app description at 0x{at:x}")
    return struct.unpack_from("<H", data, at + 12)[0], data[at + 0x30:at + 0x50].split(b"\0")[0].decode()


def main():
    out, ver = Path(sys.argv[1]), sys.argv[2]
    for pattern, (chip, boot) in BOARDS.items():
        prefix = pattern.format(v=ver)
        up_name, full_name = f"{prefix}-upgrade.bin", f"{prefix}-full.bin"
        up, full = (out / up_name).read_bytes(), (out / full_name).read_bytes()
        for name, data, at in ((up_name, up, 0), (full_name, full, APP_OFFSET)):
            got = app(data, at, name)
            if got != (chip, ver):
                sys.exit(f"{name}: chip {got[0]} version {got[1]}, expected chip {chip} version {ver}")
        if full[boot] != 0xE9 or struct.unpack_from("<H", full, boot + 12)[0] != chip:
            sys.exit(f"{full_name}: no bootloader for chip {chip} at 0x{boot:x}")
        if any(b != 0xFF for b in full[:boot]):
            sys.exit(f"{full_name}: the bytes before the bootloader are not blank")
        print(f"{prefix}: chip {chip}, version {ver}, bootloader at 0x{boot:x}")


if __name__ == "__main__":
    main()
