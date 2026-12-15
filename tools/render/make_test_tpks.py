#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Treader contributors
# SPDX-License-Identifier: Apache-2.0
"""给电脑上的安装测试造包：apps/ 里的示例应用，加上升级版、会崩溃的新版本和几个坏包，写到 build/tpk-test/。

Build packages for the host install test: the sample apps in apps/, plus an upgrade, a crashing new version and a few
broken packages, into build/tpk-test/.
"""
import json
import struct
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from tpk import content_hash, pack  # noqa: E402

OUT = Path("build/tpk-test")


def write(name, files):
    OUT.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(OUT / name, "w", zipfile.ZIP_DEFLATED) as z:
        for k, v in files.items():
            z.writestr(k, v)
    print(f"{OUT / name}  {content_hash(files)[:16]}")


def manifest(app_id, version, name="Test"):
    return json.dumps({"id": app_id, "name": name, "version": version, "runtime": 1}).encode()


# apps/ 里的应用，加上只给测试用的示例（tools/render/test-apps：计数器、限制、你好服务器）。/ The apps in apps/ plus the
# test-only samples (tools/render/test-apps: counter, limits, hello server).
# 先清空，免得旧版本的包留在里面被测到。/ Clear it first so packages from old versions are not tested.
for old_pkg in OUT.glob("*.tpk"):
    old_pkg.unlink()
for d in sorted([*Path("apps").iterdir(), *Path("tools/render/test-apps").iterdir()]):
    if d.is_dir():
        pack(d, OUT)
# 测试用到的官方应用另存一份不带版本号的，测试按名字取，升版本不用改测试。/ Official apps the test uses also get a copy
# without the version, which the test opens by name, so a version bump needs no test change.
for app_id in ("douban.movies", "xhs.notes", "weibo.posts", "x.posts", "hupu.bbs", "tomato.books", "webtoon.comics", "jjwxc.books", "qidian.books", "legado.books", "dongqiudi.news", "sspai.posts", "arxiv.papers", "weread.web", "weather.now", "tools.calendar", "tools.map", "tools.pdf", "flight.status", "demo.board",
               "library.books", "library.comics", "library.pictures", "library.files", "library.todo", "tools.tvremote"):
    (OUT / f"{app_id}-current.tpk").write_bytes(next(OUT.glob(f"{app_id}-[0-9]*.tpk")).read_bytes())

# 豆瓣影视的宿主回答：仓库里的样例（只留片名、评分这类事实，简介、短评、影评都是测试文字）拷到 build/tpk-test/douban-test，
# 海报包里每部都放同一张占位图（只用存储方式，和 ctx.zip 一样）。/ Host answers for Douban Movies & TV: the samples in the
# repository (facts such as titles and ratings only; intros, comments and reviews are test text) copied to
# build/tpk-test/douban-test, and a poster pack with the same placeholder for every title (stored entries, as ctx.zip).
DB_SRC, DB_OUT = Path("tools/render/fixtures/douban"), OUT / "douban-test"
DB_OUT.mkdir(exist_ok=True)
db_ids = []
for f in sorted(DB_SRC.glob("*.json")):
    (DB_OUT / f.name).write_bytes(f.read_bytes())
    r = json.loads(f.read_text(encoding="utf-8"))["result"]
    db_ids += [x["id"] for x in r.get("items", [])] + ([r["id"]] if "id" in r else [])
with zipfile.ZipFile(DB_OUT / "posters.zip", "w", zipfile.ZIP_STORED) as z:
    for i in dict.fromkeys(db_ids):
        z.writestr(f"{i}.jpg", (DB_SRC / "poster.jpg").read_bytes())

todo = Path("apps/library.todo")
m = json.loads((todo / "manifest.json").read_text(encoding="utf-8"))
m["version"] = "1.1.0"
write("library.todo-1.1.0.tpk", {"manifest.json": json.dumps(m).encode(), "app.js": (todo / "app.js").read_bytes(),
                                 **{f"i18n/{p.name}": p.read_bytes() for p in sorted((todo / "i18n").glob("*.json"))}})

ok_js = b'ui.render({title: "Crashy", back: true, body: [{type: "text", text: "v1 works"}]});'
bad_js = b'throw new Error("v2 is broken");'
write("crashy-1.tpk", {"manifest.json": manifest("demo.crashy", "1.0.0"), "app.js": ok_js})
write("crashy-2.tpk", {"manifest.json": manifest("demo.crashy", "2.0.0"), "app.js": bad_js})

# 锁屏壁纸刷新：同一段代码，一个带 pictures 权限、一个不带。/ Lock wallpaper refresh: the same code with and without
# the pictures permission.
wall_js = (b'var r;\ntry { r = "refresh " + os.wallpaper.refresh(); } catch (e) { r = "refused"; }\n'
           b'ui.render({title: "Wall", back: true, body: [{type: "text", text: r}]});')
for wall_id, wall_perms in (("demo.wallrefresh", ["pictures"]), ("demo.wallnoperm", [])):
    write(f"{wall_id}.tpk", {"manifest.json": json.dumps({"id": wall_id, "name": "Wall", "version": "1.0.0", "runtime": 1,
                                                          "permissions": wall_perms}).encode(), "app.js": wall_js})

write("bad-noapp.tpk", {"manifest.json": manifest("demo.noapp", "1.0.0")})
write("bad-id.tpk", {"manifest.json": manifest("Bad ID", "1.0.0"), "app.js": ok_js})
write("bad-path.tpk", {"manifest.json": manifest("demo.path", "1.0.0"), "app.js": ok_js, "../escape.js": ok_js})
write("bad-runtime.tpk", {"manifest.json": json.dumps({"id": "demo.future", "runtime": 9}).encode(), "app.js": ok_js})
(OUT / "bad-notzip.tpk").write_bytes(b"this is not a zip file")
print(f"{OUT / 'bad-notzip.tpk'}")


# 看漫画测试用的 CBZ：三张灰度 PNG（每张写着不同的条纹），名字故意乱序考自然排序。
# A CBZ for the comic viewer test: three gray PNGs (different stripes each), named out of order to test natural sorting.
def gray_png(w, h, stripe):
    import struct
    import zlib
    rows = b"".join(b"\x00" + bytes((0 if (x // stripe) % 2 else 255) for x in range(w)) for _ in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


write("comic-test.cbz", {"10.png": gray_png(120, 200, 40), "2.png": gray_png(120, 200, 20), "1.png": gray_png(120, 200, 10)})

# 图库测试用的图片：三张不同条纹的灰度 PNG。/ Pictures for the gallery test: three gray PNGs with different stripes.
(OUT / "pics").mkdir(parents=True, exist_ok=True)
for i, stripe in enumerate((12, 30, 60), 1):
    (OUT / "pics" / f"pic-{i}.png").write_bytes(gray_png(300, 400, stripe))
print(f"{OUT / 'pics'}")

# 带封面的 EPUB（EPUB 3：manifest 里 properties="cover-image"），书架测试做封面用。/ An EPUB with a cover (EPUB 3:
# properties="cover-image" in the manifest) for the shelf's cover test.
container = b'<?xml version="1.0"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'
opf = ('<?xml version="1.0" encoding="utf-8"?><package xmlns="http://www.idpf.org/2007/opf" version="3.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>封面书</dc:title></metadata>'
       '<manifest><item id="c" href="images/cover.png" media-type="image/png" properties="cover-image"/><item id="t" href="text/1.xhtml" media-type="application/xhtml+xml"/></manifest>'
       '<spine><itemref idref="t"/></spine></package>').encode()
chap = '<html xmlns="http://www.w3.org/1999/xhtml"><body><h1>第一章</h1><p>封面测试正文。</p></body></html>'.encode()
with zipfile.ZipFile(OUT / "cover-test.epub", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/epub+zip")
    z.writestr("META-INF/container.xml", container)
    z.writestr("OEBPS/content.opf", opf)
    z.writestr("OEBPS/images/cover.png", gray_png(240, 320, 24))
    z.writestr("OEBPS/text/1.xhtml", chap)
print(f"{OUT / 'cover-test.epub'}")

# arXiv 阅读页用的测试帧：684×1136 的关键帧，白底加几条黑横杠（第几屏就几条）。/ Test frames for the arXiv reader:
# 684x1136 keyframes, white with black bars (as many as the screen number).
def tfrm(w, h, bars):
    chunks = []
    def fill(x, y, cw, ch, g):
        data = struct.pack("<HHHHB", x, y, cw, ch, g)
        chunks.append(struct.pack("<BBBBI", 0x05, 0, 0, 0, len(data)) + data)
    fill(0, 0, w, h, 15)
    for i in range(bars):
        fill(40, 60 + i * 90, w - 80, 40, 0)
    head = b"TFRM" + struct.pack("<BBHHHIIHH", 1, 1, 0, w, h, 1, 0, len(chunks), 0)
    return head + b"".join(chunks)
for i in range(3):
    (OUT / f"arxiv-screen-{i}.tfrm").write_bytes(tfrm(684, 1136, i + 1))
# 地图用的测试帧：三档显示大小下地图的高度（100% 1052、115% 1028、130% 1003），白底两条黑杠。/ Test frames for the
# map: the map's height at the three display sizes (1052 at 100%, 1028 at 115%, 1003 at 130%), white with two bars.
for h in (1052, 1028, 1003):
    (OUT / f"map-{h}.tfrm").write_bytes(tfrm(684, h, 2))
# 微读取回的测试书：两章。/ The test book WeRead Web collects: two chapters.
(OUT / "weread-web-book.txt").write_text("第1章 【001】第一章\n\n山门外的雪下了一夜。\n\n第2章 【002】第二章\n\n第二天天亮了。\n", encoding="utf-8")
