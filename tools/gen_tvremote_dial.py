#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""生成电视遥控应用的圆形方向键图集（apps/tools.tvremote/assets/dial-<边长>.png），并把块号表写进 app.js。

Generate the TV remote app's round arrow-pad tile sheets (apps/tools.tvremote/assets/dial-<side>.png) and write the
tile tables into app.js.

  python tools/gen_tvremote_dial.py

圆盘有几种边长（屏幕像素），应用按显示大小挑一种：100% 用最大的 560，130%～170% 用 504，175% 以上用 448，每一档
都能和按钮排在一页里。每种四瓣（上、右、下、左）加中间的“确定”，切成 n×n 块，相同的块只存一份。图集存半分辨率，
画布放大 2 倍。块号表写在 app.js 的“<dial-tables>”两行标记之间。“确定”两个字由画布的文字指令画，不在图里。点了
不刷屏，所以只有平时一种样子。
右下角圆外还有一个和瓣同样式的小圆键（长按确定），按画布宽 620 算出能放下的最大半径，圆外透明，贴在角上。
The disc comes in a few sides (screen pixels) and the app picks one by display size: the largest, 560, at 100%; 504
from 130% to 170%; 448 from 175% up, so every size fits on one page with the buttons. Each has four petals (up,
right, down, left) and OK in the middle, cut into n x n tiles, identical tiles stored once. Sheets are half
resolution drawn at scale 2. The tile tables go between the two "<dial-tables>" marker lines in app.js. The word 确定
is drawn by a canvas text op, not in the image. A tap draws nothing, so there is only the idle look.
A small round key in the petals' style (long OK) sits in the bottom-right corner outside the disc: the largest radius
that fits on a 620-wide canvas, transparent outside the circle, against the corner.
"""
import json
import re
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

SIDES = {560: 5, 504: 6, 448: 4}   # 边长：每边几块（半分辨率能整除）/ Side: tiles per side (dividing the half size)
SCALE = 2          # 画布放大倍数 / Canvas enlargement
SS = 4             # 超采样倍数 / Supersampling
FILL = 220         # 瓣平时的浅灰 / Petal idle light gray
LOOKS = ["idle"]
SHEET_COLS = 10
MAX_PIXELS = 1024 * 1024
WIDTH = 620        # 画布宽（屏宽减页边距）/ Canvas width (screen width less the margins)
KEY_GAP = 10       # 圆键和圆盘之间至少空这么多 / Least space between the round key and the disc
KEY_MARGIN = 2     # 圆键离画布边 / Round key to the canvas edge
KEY_MAX = 64       # 圆键半径上限 / Round key radius cap
ROOT = Path(__file__).resolve().parent.parent / "apps" / "tools.tvremote"


def geometry(d):
    # 下面的尺寸按 560 设计，其余边长等比缩。/ Designed at 560; other sides scale in proportion.
    k = d / 560
    return dict(r_out=276 * k, r_in=98 * k, gap=12 * k, line=max(3, 4 * k), ok_r=82 * k, arrow_r=190 * k,
                arrow_w=64 * k, arrow_h=36 * k)


def look(d, pressed):
    g = geometry(d)
    n = d * SS
    c = (n - 1) / 2
    y, x = np.mgrid[0:n, 0:n].astype(np.float32)
    dx, dy = x - c, y - c
    r = np.hypot(dx, dy)
    # 到两条对角线的距离决定白缝；角度决定是哪一瓣。/ Distance to the diagonals makes the gaps; the angle picks the petal.
    d1 = np.abs(dx - dy) / np.sqrt(2)
    d2 = np.abs(dx + dy) / np.sqrt(2)
    edge = np.minimum(np.minimum(d1, d2) - g["gap"] / 2 * SS, np.minimum(g["r_out"] * SS - r, r - g["r_in"] * SS))
    petal = edge >= 0
    rim = petal & (edge < g["line"] * SS)
    which = np.where(np.abs(dy) >= np.abs(dx), np.where(dy < 0, 1, 3), np.where(dx > 0, 2, 4))
    img = np.full((n, n), 255, np.uint8)
    for k in range(1, 5):
        img[petal & (which == k)] = 0 if pressed == k else FILL
    # Material 3：瓣是浅灰实心，不描黑边；只有中间的“确定”是黑的（主按钮）。按下时才描边。/ Material 3: petals are
    # plain light gray with no black rim; only OK in the middle is black (the primary key). The rim shows only when pressed.
    if pressed:
        img[rim] = 0
    ok = r <= g["ok_r"] * SS
    img[ok] = 0
    if pressed == 5:
        img[ok & (r <= (g["ok_r"] - g["line"]) * SS)] = FILL
    im = Image.fromarray(img, "L")
    dr = ImageDraw.Draw(im)
    for k, (ux, uy) in zip(range(1, 5), [(0, -1), (1, 0), (0, 1), (-1, 0)]):
        ax, ay = c + ux * g["arrow_r"] * SS, c + uy * g["arrow_r"] * SS
        h, w = g["arrow_h"] * SS / 2, g["arrow_w"] * SS / 2
        # 尖朝外的三角。/ A triangle pointing outward.
        tip = (ax + ux * h, ay + uy * h)
        b1 = (ax - ux * h - uy * w, ay - uy * h + ux * w)
        b2 = (ax - ux * h + uy * w, ay - uy * h - ux * w)
        dr.polygon([tip, b1, b2], fill=255 if pressed == k else 0)
    return im.resize((d // SCALE, d // SCALE), Image.LANCZOS)


def key_radius(d):
    # 圆键半径：贴角放、离圆盘至少 KEY_GAP 的最大整数。/ The round key radius: the largest integer that fits in the
    # corner at least KEY_GAP from the disc.
    r_out = geometry(d)["r_out"]
    best = 0
    for r in range(8, KEY_MAX + 1):
        cx, cy = WIDTH / 2 - r - KEY_MARGIN, d / 2 - r - KEY_MARGIN
        if (cx * cx + cy * cy) ** 0.5 >= r_out + r + KEY_GAP:
            best = r
    return best


def round_key(d, cell):
    # 圆键放在 n×n 块的右下角，圆外透明；返回半分辨率的灰度加透明图。/ The round key in the bottom-right of n x n
    # tiles, transparent outside; returns a half-resolution gray plus alpha image.
    r = key_radius(d)
    n = -(-(2 * r + KEY_MARGIN) // (cell * SCALE))
    size = n * cell * SCALE * SS
    c = size - (r + KEY_MARGIN) * SS - 0.5
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    dist = np.hypot(x - c, y - c)
    # 圆外先画成白底再缩小，边缘就是平滑过渡到白；透明只从圆外两像素起，挨不到圆盘。/ Outside the circle is white
    # before shrinking, so the edge blends smoothly into white; transparency starts two pixels out, clear of the disc.
    # 和瓣一样浅灰实心，不描边（Material 3）。/ Plain light gray like the petals, no rim (Material 3).
    gray = np.full((size, size), FILL, np.uint8)
    gray[dist > r * SS] = 255
    alpha = np.where(dist <= (r + 2) * SS, 255, 0).astype(np.uint8)
    im = Image.merge("LA", [Image.fromarray(gray, "L"), Image.fromarray(alpha, "L")])
    return r, n, im.resize((n * cell, n * cell), Image.LANCZOS)


def sheet(d, per):
    half = d // SCALE
    assert half % per == 0, f"{d}: {half} does not split into {per}"
    cell = half // per
    tiles, index, table = [], {}, {}

    def cut(im, n):
        ids = []
        for ty in range(n):
            for tx in range(n):
                t = im.crop((tx * cell, ty * cell, (tx + 1) * cell, (ty + 1) * cell))
                if t.getextrema()[1][1] < 128:
                    ids.append(-1)   # 全透明的块不画 / Fully transparent tiles are not drawn
                    continue
                key = t.tobytes()
                if key not in index:
                    index[key] = len(tiles)
                    tiles.append(t)
                ids.append(index[key])
        return ids

    for i, name in enumerate(LOOKS):
        im = look(d, i).convert("LA")
        table[name] = cut(im, per)
    kr, kn, kim = round_key(d, cell)
    # 透明边缘量化成 1 位（固件 alpha 小于一半不画）。/ Alpha to one bit (the firmware skips alpha under half).
    g, a = kim.split()
    kim = Image.merge("LA", [g, a.point(lambda v: 255 if v >= 128 else 0)])
    key_tiles = cut(kim, kn)
    rows = (len(tiles) + SHEET_COLS - 1) // SHEET_COLS
    out = Image.new("LA", (SHEET_COLS * cell, rows * cell), (255, 0))
    for i, t in enumerate(tiles):
        out.paste(t, ((i % SHEET_COLS) * cell, (i // SHEET_COLS) * cell))
    assert out.width * out.height <= MAX_PIXELS, f"{d}: sheet {out.size} is over the canvas limit"
    # 只有 16 级灰：先量化，PNG 也更小。/ Only 16 grays: quantise first, which also shrinks the PNG.
    g, a = out.split()
    out = Image.merge("LA", [g.point(lambda v: round(v / 17) * 17), a])
    path = ROOT / "assets" / f"dial-{d}.png"
    out.save(path, optimize=True)
    print(f"{path.name}: {len(tiles)} tiles of {cell}, {out.size[0]}x{out.size[1]}, {path.stat().st_size} bytes")
    return {"cell": cell, "per": per, "tiles": table["idle"],
            "key": {"r": kr, "m": KEY_MARGIN, "per": kn, "tiles": key_tiles}}


def main():
    tables = {d: sheet(d, per) for d, per in SIDES.items()}
    old = ROOT / "assets" / "dial.png"
    if old.exists():
        old.unlink()
    lines = ["const DIALS = {"]
    for d, t in tables.items():
        tiles = json.dumps(t["tiles"], separators=(", ", ": "))
        k = t["key"]
        lines.append(f"  {d}: {{ cell: {t['cell']}, per: {t['per']}, tiles: {tiles},")
        lines.append(f"    key: {{ r: {k['r']}, m: {k['m']}, per: {k['per']}, tiles: {json.dumps(k['tiles'])} }} }},")
    lines.append("};")
    app = ROOT / "app.js"
    src = app.read_text(encoding="utf-8")
    pat = re.compile(r"(// <dial-tables>[^\n]*\n)(?:.*?\n)?(// </dial-tables>)", re.S)
    assert pat.search(src), "app.js has no <dial-tables> markers"
    app.write_text(pat.sub(lambda m: m.group(1) + "\n".join(lines) + "\n" + m.group(2), src), encoding="utf-8")
    print("app.js tables updated")


if __name__ == "__main__":
    main()
