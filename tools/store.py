#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""生成应用商店的数据：把 apps/（官方）和 community/（社区）里每个应用打成 .tpk，写出 apps.json 给商店网页用。
Pages 的工作流每次发布网页时跑它，所以官方应用改了、社区应用合并了，商店自动更新。

Build the app store data: pack every app in apps/ (official) and community/ (community) into a .tpk and write
apps.json for the store page. The Pages workflow runs it on every publish, so the store follows official app changes
and merged community apps by itself.

  python tools/store.py -o _site/store

输出 / Output:
  <out>/apps.json            应用列表 / the app list
  <out>/tpk/<id>-<版本>.tpk   安装包 / packages
  <out>/icons/<id>.<扩展名>    应用自带的图标（内置图标用 site/img/icons/<名字>.png）/ bundled icons (built-in ones
                              use site/img/icons/<name>.png)

简介取 manifest 的 description（{"zh", "en"} 或一个字符串）；没写就用应用 README.md 的第一段。
The blurb comes from the manifest's description ({"zh", "en"} or one string); without it, the first paragraph of the
app's README.md.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import tpk  # noqa: E402

REPO = "https://github.com/ismoss/mossopen"
ICONS = ROOT / "site" / "img" / "icons"
PICTURE = re.compile(r"\.(png|jpe?g)$", re.I)


def text(v, lang):
    if isinstance(v, str):
        return v.strip()
    if isinstance(v, dict):
        return str(v.get(lang) or v.get("zh") or v.get("en") or "").strip()
    return ""


# README 的第一段正文：跳过标题、徽章、空行，去掉 Markdown 记号。/ The first body paragraph of a README: headings,
# badges and blank lines skipped, Markdown marks removed.
def readme_blurb(d):
    p = d / "README.md"
    if not p.is_file():
        return ""
    para = []
    for line in p.read_text(encoding="utf-8", errors="replace").splitlines():
        s = line.strip()
        if not s:
            if para:
                break
            continue
        if s.startswith(("#", "!", "|", "```", "<", ">")):
            if para:
                break
            continue
        para.append(s)
    t = " ".join(para)
    t = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", t)
    t = re.sub(r"[*_`]", "", t)
    return t[:300]


# 应用自带的图标转成灰阶（设备是墨水屏，商店里看到的要和设备上一样），缩到 200×200。/ A bundled icon goes gray (the
# device is e-ink, so the store shows what the device shows), scaled to 200x200.
def gray_icon(src, dest):
    from PIL import Image

    im = Image.open(src)
    alpha = im.getchannel("A") if "A" in im.getbands() else None
    g = im.convert("L")
    if alpha is not None:
        g = Image.merge("LA", (g, alpha))
    g.thumbnail((200, 200), Image.LANCZOS)
    g.save(dest, optimize=True)


def last_change(d):
    try:
        out = subprocess.run(["git", "log", "-1", "--format=%cs", "--", str(d)], cwd=ROOT, capture_output=True, text=True, timeout=30)
        return out.stdout.strip()
    except Exception:
        return ""


# 入库时间：这个文件夹第一次进仓库的那次提交（Unix 秒）；还没提交的当成现在（本机预览时排最新）。/ When the app
# arrived: the first commit that brought in its folder (Unix seconds); an uncommitted one counts as now (newest in a
# local preview).
def first_added(d):
    try:
        out = subprocess.run(["git", "log", "--reverse", "--format=%ct", "--", str(d)], cwd=ROOT, capture_output=True, text=True, timeout=30)
        first = out.stdout.split()
        if first:
            return int(first[0])
    except Exception:
        pass
    return int(datetime.now(timezone.utc).timestamp())


def describe(d, source, out):
    m = json.loads((d / "manifest.json").read_text(encoding="utf-8"))
    app_id = m["id"]
    if app_id != d.name:
        sys.exit(f"{d}: folder name and id differ")
    pkg, digest = tpk.pack(d, out / "tpk")
    icon = str(m.get("icon") or "app")
    if PICTURE.search(icon) and (d / icon).is_file():
        dest = out / "icons" / (app_id + ".png")
        dest.parent.mkdir(parents=True, exist_ok=True)
        gray_icon(d / icon, dest)
        icon_url, round_icon = "store/icons/" + dest.name, True
    else:
        name = icon if (ICONS / (icon + ".png")).is_file() else "app"
        icon_url, round_icon = "img/icons/" + name + ".png", False
    desc = m.get("description")
    blurb = {"zh": text(desc, "zh"), "en": text(desc, "en")} if desc else {}
    if not blurb.get("zh") and not blurb.get("en"):
        b = readme_blurb(d)
        blurb = {"zh": b, "en": b}
    remote = m.get("remote") or {}
    host = (d / "server.js").is_file() or bool(remote.get("functions"))
    server = m.get("server") or {}
    hosts = [str(h) for h in (server.get("hosts") or [])]
    # 配套的手机客户端（manifest 的 clients，比如 {"android": "<APK 地址>"}），只收 https 地址。/ A companion phone
    # client (manifest clients, such as {"android": "<APK address>"}); https addresses only.
    clients = {k: str(v) for k, v in (m.get("clients") or {}).items() if k in ("android",) and str(v).startswith("https://")}
    return {
        "id": app_id,
        "name": {"zh": text(m.get("name"), "zh") or app_id, "en": text(m.get("name"), "en") or app_id},
        "description": blurb,
        "version": str(m.get("version", "")),
        # 宿主“应用商店”标签用：要的运行时比宿主高就先不装。/ For the host's App store tab: skip apps needing a newer
        # runtime than the host has.
        "runtime": int(m.get("runtime", 1) or 1),
        "author": text(m.get("author"), "zh"),
        "source": source,
        "host": host,
        "permissions": [str(p) for p in (m.get("permissions") or [])],
        "hosts": hosts,
        "userHosts": bool(server.get("settingHosts")),
        "icon": icon_url,
        "iconRound": round_icon,
        "size": pkg.stat().st_size,
        "hash": digest[:16],
        "updated": last_change(d),
        "added": first_added(d),
        "download": "store/tpk/" + pkg.name,
        **({"clients": clients} if clients else {}),
        "code": f"{REPO}/tree/main/{source if source == 'community' else 'apps'}/{app_id}",
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--out", default="build/store")
    a = ap.parse_args()
    out = Path(a.out)
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    apps = []
    for base, source in (("apps", "official"), ("community", "community")):
        root = ROOT / base
        if not root.is_dir():
            continue
        for d in sorted(root.iterdir()):
            if d.is_dir() and not d.name.startswith(".") and (d / "manifest.json").is_file():
                apps.append(describe(d, source, out))
    data = {"generated": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"), "apps": apps}
    (out / "apps.json").write_text(json.dumps(data, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"{len(apps)} apps -> {out / 'apps.json'}")


if __name__ == "__main__":
    main()
