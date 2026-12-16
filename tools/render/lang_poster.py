#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""多语言海报：同一个画面的中、英、日、韩四张截图放进四台设备，配上标题；另出一张英文读书页。

Language poster: the same screen in Chinese, English, Japanese and Korean in four device frames under a title, plus a
poster of an English book page.

  # 先出截图 / Screenshots first (the render tests build the binary):
  TOS_SHOWCASE=lang build/render-obj/apps build/showcase-lang
  python tools/render/lang_poster.py build/showcase-lang <a CJK variable font, such as NotoSerifCJKsc-VF.ttf>
"""
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter

SHOW = (sys.argv[1] if len(sys.argv) > 1 else "build/showcase-lang").rstrip("/") + "/"
FONT = sys.argv[2] if len(sys.argv) > 2 else "NotoSerifCJKsc-VF.ttf"
PAPER, INK, MUTED, GREEN = (238, 238, 232), (24, 25, 22), (102, 107, 99), (113, 132, 91)
LANGS = [("zh", "中文"), ("en", "English"), ("ja", "日本語"), ("ko", "한국어")]


def font(size, weight):
    f = ImageFont.truetype(FONT, size)
    try:
        f.set_variation_by_axes([weight])
    except Exception:
        pass
    return f


def device(img, shot, x, y, w):
    """一台设备：圆角黑框、灰白屏、柔和阴影，截图缩到屏幕里。/ One device: a rounded black body, the screenshot
    scaled into its screen, with a soft shadow."""
    s = Image.open(shot).convert("RGB")
    sw = w - 36
    sh = round(s.height * sw / s.width)
    h = sh + 36 + 44
    shadow = Image.new("L", img.size, 0)
    ImageDraw.Draw(shadow).rounded_rectangle([x + 8, y + 14, x + w + 8, y + h + 14], 34, fill=90)
    img.paste((0, 0, 0), mask=shadow.filter(ImageFilter.GaussianBlur(16)))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([x, y, x + w, y + h], 34, fill=(40, 41, 38))
    img.paste(s.resize((sw, sh), Image.LANCZOS), (x + 18, y + 18))
    return h


def title(d, w, kicker, head, sub):
    d.line([(80, 86), (112, 86)], fill=GREEN, width=2)
    d.text((124, 74), kicker, font=font(20, 500), fill=MUTED)
    d.text((76, 104), head, font=font(76, 800), fill=INK)
    d.text((80, 214), sub, font=font(30, 400), fill=MUTED)


def four(kind, out, head, sub):
    W, dw, gap = 1920, 400, 40
    x0 = (W - 4 * dw - 3 * gap) // 2
    H = 1260
    img = Image.new("RGB", (W, H), PAPER)
    d = ImageDraw.Draw(img)
    title(d, W, "TREADEROS 0.0.28 · READ PICO", head, sub)
    for i, (code, name) in enumerate(LANGS):
        x = x0 + i * (dw + gap)
        h = device(img, SHOW + "app_lang_%s_%s.png" % (code, kind), x, 300, dw)
        d = ImageDraw.Draw(img)
        tw = d.textlength(name, font=font(32, 700))
        d.text((x + (dw - tw) / 2, 300 + h + 28), name, font=font(32, 700), fill=INK)
    img.save(out)
    print(out)


def reader(out):
    W, H, dw = 1200, 1380, 560
    img = Image.new("RGB", (W, H), PAPER)
    d = ImageDraw.Draw(img)
    title(d, W, "TREADEROS 0.0.28 · READ PICO", "English books", "按单词折行 · Lines break between words")
    device(img, SHOW + "app_lang_en_reader.png", (W - dw) // 2, 290, dw)
    img.save(out)
    print(out)


four("home", SHOW + "poster_home.png", "中文 · English · 日本語 · 한국어",
     "系统语言随时切换，应用跟着一起换 · Switch the system language at any time; apps follow")
four("settings", SHOW + "poster_settings.png", "设置 › 升级和恢复 › 语言 · Settings › Update & restore › Language",
     "一个固件，四种语言 · One firmware, four languages")
reader(SHOW + "poster_reader.png")
