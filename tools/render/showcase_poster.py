#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""介绍页海报：把展示截图（桌面、书架、阅读）放进三台设备，配上标题。只用自带应用和公版内容的截图。

Introduction poster: the showcase screenshots (launcher, shelf, reader) in three device frames under a title. Uses
only screenshots of built-in apps and public-domain content.

  # 先出截图 / Screenshots first (the render tests build the binary):
  TOS_SHOWCASE=1 TOS_FONT=<NotoSerifCJKsc-VF.ttf> build/render-obj/apps build/showcase
  python tools/render/showcase_poster.py build/showcase <NotoSansCJKsc-VF.ttf>
"""
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter

SHOW = (sys.argv[1] if len(sys.argv) > 1 else "build/showcase").rstrip("/") + "/"
FONT = sys.argv[2] if len(sys.argv) > 2 else "NotoSansCJKsc-VF.ttf"
W, H = 1200, 1300
PAPER, INK, MUTED, GREEN = (238, 238, 232), (24, 25, 22), (102, 107, 99), (113, 132, 91)


def font(size, weight):
    f = ImageFont.truetype(FONT, size)
    try:
        f.set_variation_by_axes([weight])
    except Exception:
        pass
    return f


img = Image.new("RGB", (W, H), PAPER)
d = ImageDraw.Draw(img)

# 标题区 / Title block
d.line([(80, 96), (112, 96)], fill=GREEN, width=2)
d.text((124, 84), "OPEN APP SYSTEM · READ PICO", font=font(20, 500), fill=MUTED)
d.text((76, 120), "TreaderOS", font=font(104, 800), fill=INK)
d.text((80, 262), "小纸 Pico 上的开放应用系统", font=font(42, 700), fill=INK)
d.text((80, 326), "装应用不用刷固件 · 谁都能写应用 · 应用商店一键下载", font=font(27, 400), fill=MUTED)

# 三台设备 / Three devices
shots = ["app_showcase_launcher.png", "app_showcase_shelf.png", "app_showcase_reader.png"]
labels = ["桌面", "书架", "阅读"]
sw = 316
sh = round(sw * 1216 / 684)
pad, chin = 14, 34
fw, fh = sw + 2 * pad, sh + pad + chin
gap = (W - 3 * fw) // 4
top = 430
for i, name in enumerate(shots):
    x = gap + i * (fw + gap)
    y = top + (0 if i == 1 else 40)
    # 阴影 / Shadow
    sh_layer = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    ImageDraw.Draw(sh_layer).rounded_rectangle([x + 6, y + 18, x + fw + 6, y + fh + 18], 34, fill=(40, 44, 36, 70))
    img.paste(Image.alpha_composite(img.convert("RGBA"), sh_layer.filter(ImageFilter.GaussianBlur(14))).convert("RGB"))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([x, y, x + fw, y + fh], 30, fill=(36, 38, 36))
    scr = Image.open(SHOW + name).convert("L").resize((sw, sh), Image.LANCZOS).convert("RGB")
    mask = Image.new("L", (sw, sh), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, sw - 1, sh - 1], 14, fill=255)
    img.paste(scr, (x + pad, y + pad), mask)
    cx, cy = x + fw // 2, y + fh - chin // 2
    d.ellipse([cx - 5, cy - 5, cx + 5, cy + 5], fill=(85, 85, 85))
    lw = d.textlength(labels[i], font=font(24, 500))
    d.text((cx - lw / 2, y + fh + 26), labels[i], font=font(24, 500), fill=MUTED)

# 底注 / Footnote
d.text((80, H - 70), "联网应用需要自建 Docker 宿主 · ismoss.github.io/mossopen", font=font(22, 400), fill=MUTED)
img.save(SHOW + "poster.png")
print(img.size)
