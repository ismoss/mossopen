// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 少数派应用（宿主部分），对着一个模拟的少数派接口（格式照 2026 年 12 月实测）：分类固定；列表去掉会员文章、按 offset
// 翻页、第一页有短时缓存；带图的文章做成 EPUB（图片走七牛缩图参数、转灰度穿插）、取走就删 blob；派早报这类分条文章从
// body_extends 读出小标题和正文；会员文章说明看不了；热门评论只给文字；坏编号、坏分类、别处的图被拒。
// sspai app (host half) against a fake sspai API (formats as measured in December 2026): tabs are fixed; lists drop
// member-only articles, page by offset and cache the first page briefly; articles with pictures become EPUBs
// (pictures through Qiniu's resize parameters, grayed inline) and blobs go once collected; itemised articles such as
// the morning brief are read from body_extends with subheadings; member-only articles say they cannot be read; hot
// comments are text only; bad ids, tabs and pictures elsewhere are refused.

import assert from "node:assert/strict";
import { test } from "node:test";

const sp = await import("../../apps/sspai.posts/server.js");

const IMG = "https://cdnfile.sspai.com/2026/12/09/a.png?imageView2/2/w/1120/q/90/interlace/1/ignore-error/1";
const ok = (data, extra = {}) => Response.json({ error: 0, msg: "", data, ...extra });

function fakeSspai() {
  const seen = [];
  const fake = { seen };
  fake.fetch = async (url, opts = {}) => {
    const u = new URL(url);
    seen.push(u.hostname + u.pathname + u.search);
    assert.match(opts.headers["user-agent"], /Mobile Safari/);
    const q = u.searchParams;
    if (u.hostname === "sspai.com" && u.pathname === "/api/v1/article/tag/page/get") {
      assert.equal(q.get("tag"), "派早报");
      const off = Number(q.get("offset"));
      if (off === 0)
        return ok(
          [
            { id: 120643, title: "派早报：一", released_time: 1797204704, comment_count: 58, like_count: 18, free: true, belong_to_member: false, is_matrix: false, banner: "12/14/2026/article/a.png", author: { nickname: "少数派编辑部" } },
            { id: 120336, title: "会员文章", free: false, belong_to_member: true, author: { nickname: "鸿苓" } },
            { id: 118271, title: "Matrix 的一篇", released_time: 1797130126, free: true, is_matrix: true, banner: "https://evil.example/x.png", author: { nickname: "纳兰音韵" } },
          ],
          { total: 4 },
        );
      return ok([{ id: 120001, title: "第二页", released_time: 1797000000, free: true, author: { nickname: "甲" } }], { total: 4 });
    }
    if (u.hostname === "sspai.com" && u.pathname === "/api/v1/article/info/get") {
      const id = q.get("id");
      if (id === "120297")
        return ok({ id: 120297, title: "大模型盘点", released_time: 1796964320, comment_count: 24, author: { nickname: "潦草学者" },
          body: '<p>第一段</p><figure><img src="' + IMG + '" alt="" data-original="https://cdnfile.sspai.com/2026/12/09/a.png"/></figure><p>第二段</p><table><tr><th>模型</th><th>价格</th></tr></table>' });
      if (id === "120643")
        return ok({ id: 120643, title: "派早报：一", released_time: 1797204704, author: { nickname: "少数派编辑部" }, body: "",
          body_extends: [{ id: 1, title: "民航局新规", body: "<p>新规一段</p>" }, { id: 2, title: "手机发布", body: "<p>发布一段</p>" }] });
      if (id === "120336") return Response.json({ error: 3001, msg: "", data: { id: 120336, slug: "" } });
      return Response.json({ error: 1, msg: "文章不存在", data: null });
    }
    if (u.hostname === "sspai.com" && u.pathname === "/api/v1/comment/user/article/hot/page/get")
      return ok([
        { id: 1, comment: "好文<p style=\"margin: 0;\"></p>收藏了", likes_count: 3, created_at: 1797213723, user: { nickname: "BlueFish" } },
        { id: 2, comment: "被屏蔽的", blocked: true, user: { nickname: "x" } },
      ], { total: 2 });
    if (u.hostname === "cdnfile.sspai.com") return new Response(Buffer.from("png"), { headers: { "content-type": "image/png" } });
    return new Response("nope", { status: 404 });
  };
  return fake;
}

function makeCtx(fake) {
  const kv = {}, files = new Map(), blobs = new Map(), bg = new Map(), zipped = [];
  const ctx = {
    settings: () => ({}),
    fetch: fake.fetch,
    kv: { get: async (k) => kv[k], set: async (k, v) => { kv[k] = v; } },
    files: {
      read: async (n) => { if (!files.has(n)) throw new Error("ENOENT"); return files.get(n); },
      write: async (n, d) => { files.set(n, Buffer.from(d)); },
      list: async () => [...files.keys()],
      remove: async (n) => { files.delete(n); },
    },
    blob: {
      put: async (d) => { const k = String(blobs.size + 1 + Math.random()).padStart(64, "0"); blobs.set(k, Buffer.from(d)); return { $blob: k }; },
      remove: async (r) => blobs.delete(r.$blob || r),
    },
    image: { gray: async () => Buffer.from("gray"), size: async () => ({ width: 720, height: 480 }) },
    zip: (entries) => { zipped.push(entries); return Buffer.from(entries.map(([n, d]) => n + ":" + (typeof d === "string" ? d : "<bin>")).join("\n")); },
    background(key, fn) { if (bg.has(key)) return false; bg.set(key, fn().finally(() => bg.delete(key))); return true; },
    isRunning: (k) => bg.has(k),
    log: () => {},
    warn: () => {},
  };
  return { ctx, kv, files, blobs, bg, zipped };
}

async function articleDone(ctx, bg, id) {
  let r = await sp.article(ctx, { id });
  while (r.state === "working") {
    await Promise.all([...bg.values()]);
    r = await sp.article(ctx, { id });
  }
  return r;
}

test("tabs are fixed and times are Beijing time", async () => {
  const t = (await sp.tabs()).tabs;
  assert.deepEqual(t.slice(0, 3).map((x) => x.name), ["推荐", "Matrix", "派早报"]);
  assert.equal(sp.when(1797204704), "2026-12-14 07:31");
  assert.equal(sp.when(0), "");
});

test("lists drop member-only articles, page by offset, and cache the first page", async () => {
  const fake = fakeSspai();
  const { ctx } = makeCtx(fake);
  const r = await sp.list(ctx, { tab: "tag:派早报" });
  assert.deepEqual(r.items.map((b) => b.id), ["120643", "118271"]);
  assert.deepEqual(r.items[0], { id: "120643", title: "派早报：一", author: "少数派编辑部", time: "2026-12-14 07:31", comments: 58, likes: 18, matrix: false, img: "https://cdnfile.sspai.com/12/14/2026/article/a.png" });
  assert.equal(r.items[1].matrix, true);
  assert.equal(r.items[1].img, "", "pictures off sspai's CDN are dropped");
  assert.equal(r.next, 3);
  const p2 = await sp.list(ctx, { tab: "tag:派早报", next: r.next });
  assert.deepEqual(p2.items.map((b) => b.id), ["120001"]);
  assert.equal(p2.next, 0);
  const before = fake.seen.length;
  await sp.list(ctx, { tab: "tag:派早报" });
  assert.equal(fake.seen.length, before, "the first page is cached");
  await assert.rejects(sp.list(ctx, { tab: "tag:别的" }));
  await assert.rejects(sp.list(ctx, { tab: "index", next: -5 }));
});

test("an article becomes an EPUB with resized pictures, and the blob goes once collected", async () => {
  const fake = fakeSspai();
  const { ctx, bg, blobs, zipped } = makeCtx(fake);
  const r = await articleDone(ctx, bg, "120297");
  assert.equal(r.state, "done");
  assert.equal(r.images, 1);
  const html = zipped[0].find(([n]) => n === "OEBPS/c1.xhtml")[1];
  assert.match(html, /<h1>大模型盘点<\/h1>/);
  assert.match(html, /<p>第一段<\/p>\n<div><img src="i\/001.jpg" alt=""\/><\/div>\n<p>第二段<\/p>\n<p>模型 价格<\/p>/);
  assert.ok(fake.seen.includes("cdnfile.sspai.com/2026/12/09/a.png?imageView2/2/w/640/q/85/ignore-error/1"), "the picture is fetched resized");
  await sp.release(ctx, { id: "120297" });
  assert.equal(blobs.size, 0);
  const before = fake.seen.length;
  assert.equal((await sp.article(ctx, { id: "120297" })).state, "done", "kept on the host");
  assert.equal(fake.seen.length, before);
  await assert.rejects(sp.article(ctx, { id: "1/2" }));
});

test("the morning brief reads its items, member-only articles explain, missing ones fail", async () => {
  const { ctx, bg, zipped } = makeCtx(fakeSspai());
  const r = await articleDone(ctx, bg, "120643");
  assert.equal(r.state, "done");
  assert.equal(r.text, true);
  assert.deepEqual(r.body, ["【民航局新规】", "新规一段", "【手机发布】", "发布一段"]);
  assert.equal(zipped.length, 0, "no EPUB for text only");
  const m = await articleDone(ctx, bg, "120336");
  assert.equal(m.state, "failed");
  assert.match(m.error, /会员文章/);
  assert.equal((await articleDone(ctx, bg, "999")).state, "failed");
});

test("hot comments are text, blocked ones dropped", async () => {
  const { ctx } = makeCtx(fakeSspai());
  const c = await sp.comments(ctx, { id: "120643" });
  assert.equal(c.hot, true);
  assert.deepEqual(c.list, [{ u: "BlueFish", n: 3, t: "12-14 10:02", c: "好文\n收藏了" }]);
  await assert.rejects(sp.comments(ctx, { id: "x" }));
});

test("per-article comment caches and error notes do not pile up", async () => {
  const { ctx, kv, files } = makeCtx(fakeSspai());
  await sp.comments(ctx, { id: "120643" });
  assert.ok(files.has("c_cm120643.json"));
  kv.cms["120643"] -= 2 * 86400e3;
  kv.errors = Object.fromEntries(Array.from({ length: 60 }, (_, i) => [String(i), "x"]));
  await sp.comments(ctx, { id: "120297" });
  assert.ok(!files.has("c_cm120643.json"), "a day-old comment cache is removed");
  assert.ok(files.has("c_cm120297.json"));
  assert.equal(Object.keys(kv.errors).length, 50);
});

test("thumbnails accept only sspai's picture host", async () => {
  const fake = fakeSspai();
  const { ctx, blobs, zipped } = makeCtx(fake);
  assert.equal((await sp.thumb(ctx, { id: "120643", url: "https://evil.example/a.png" })).blob, null);
  const r = await sp.thumb(ctx, { id: "120643", url: "https://cdnfile.sspai.com/12/14/2026/article/a.png" });
  assert.ok(r.blob);
  assert.ok(fake.seen.includes("cdnfile.sspai.com/12/14/2026/article/a.png?imageView2/2/w/600/q/85/ignore-error/1"));
  await sp.thumbDone(ctx, { id: "120643" });
  assert.equal(blobs.size, 0);
  const b = await sp.thumbs(ctx, { items: [{ id: "1", url: "https://cdnfile.sspai.com/a.png" }, { id: "2", url: "https://evil.example/b.png" }] });
  assert.ok(b.blob);
  assert.deepEqual(b.missing, ["2"]);
  assert.deepEqual(zipped.at(-1).map(([n]) => n), ["1.jpg"]);
});
