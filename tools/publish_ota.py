#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""Publish a firmware image into site/ota/ and rewrite update.json.

中文：把 build/TreaderOS.bin 复制成 site/ota/TreaderOS-<版本>.bin，算 SHA-256 与大小，从 docs/CHANGELOG.md 取这个
版本的几行当更新说明，写 update.json。设备先读清单、把版本和说明摆给用户看，点了才下载。
它只准备静态文件；推送和 Pages 工作流仍由人跑（git push + gh workflow run pages.yml）。

English: Copy build/TreaderOS.bin to site/ota/TreaderOS-<version>.bin, hash it, take that version's lines from
docs/CHANGELOG.md as the release notes, and write update.json. The device reads the manifest first and shows the version
and its notes; the download starts only when the user asks. It only prepares files; pushing and the Pages workflow stay
manual.
"""
import argparse
import hashlib
import json
import pathlib
import re
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_ORIGIN = "https://ismoss.github.io/mossopen/ota"


def project_version() -> str:
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r'^set\(PROJECT_VER "([^"]+)"\)', text, re.M)
    if not m:
        sys.exit("CMakeLists.txt: PROJECT_VER not found")
    return m.group(1)


def notes_for(ver: str) -> str:
    """这个版本在更新记录里的几条，一行一条；没有这一节就是空串。

    This version's bullet lines from the changelog, one per line; empty when the section is missing.
    """
    text = (ROOT / "docs" / "CHANGELOG.md").read_text(encoding="utf-8")
    m = re.search(rf"^## {re.escape(ver)}\s*$(.*?)(?=^## |\Z)", text, re.M | re.S)
    if not m:
        return ""
    lines = [ln.strip() for ln in m.group(1).splitlines() if ln.strip().startswith("- ")]
    return "\n".join(ln[2:].strip() for ln in lines)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", required=True, help="release version, e.g. 0.0.43")
    ap.add_argument("--bin", default=str(ROOT / "build" / "TreaderOS.bin"))
    ap.add_argument("--origin", default=DEFAULT_ORIGIN, help="OTA base URL")
    args = ap.parse_args()

    ver = args.version
    current = project_version()
    if current != ver:
        sys.exit(f"PROJECT_VER is {current}, not {ver}; bump CMakeLists.txt first")

    src = pathlib.Path(args.bin)
    if not src.is_file():
        sys.exit(f"missing firmware: {src}")

    out_dir = ROOT / "site" / "ota"
    out_dir.mkdir(parents=True, exist_ok=True)
    name = f"TreaderOS-{ver}.bin"
    dst = out_dir / name
    if src.resolve() != dst.resolve():
        shutil.copyfile(src, dst)

    data = dst.read_bytes()
    manifest = {
        "version": ver,
        "notes": notes_for(ver),
        "url": f"{args.origin.rstrip('/')}/{name}",
        "sha256": hashlib.sha256(data).hexdigest(),
        "size": len(data),
    }
    (out_dir / "update.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    # 清单已经落盘，这里只是回显；Windows 控制台默认 GBK，遇到「›」这类字符会抛异常，看起来像发布失败。
    # The manifest is already written; this only echoes it, and a GBK Windows console raises on characters such as
    # “›”, which looks like a failed publish.
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, ValueError):
        pass
    print(json.dumps(manifest, ensure_ascii=False))


if __name__ == "__main__":
    main()
