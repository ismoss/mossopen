// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 懂球帝应用（宿主部分），对着一个模拟的懂球帝（格式照 2026 年 12 月实测）：页面数据能从后面跟着别的脚本的
// __INITIAL_STATE__ 里取出；分类取首页的、取不到用内置的；列表去掉广告和跳网页的条目、只认分类接口的下一页地址、第一页
// 有短时缓存；文章做成 EPUB（图片转灰度穿插）、视频文章只放封面和提示、取走就删 blob；坏编号、坏地址被拒。
// Dongqiudi app (host half) against a fake Dongqiudi (formats as measured in December 2026): page data comes out of
// an __INITIAL_STATE__ followed by more script; tabs come from the home page with a built-in fallback; lists drop ads
// and web-page jumps, accept only the tab interface's next address and cache the first page briefly; articles become
// EPUBs (pictures grayed inline), video articles get a cover and a note, and blobs go once collected; bad ids and
// addresses are refused.

import assert from "node:assert/strict";
import { test } from "node:test";

const dq = await import("../../apps/dongqiudi.news/server.js");

const state = (o) => '<html><script>window.__INITIAL_STATE__=' + JSON.stringify(o) + ';(function(){var a="}";})();</script></html>';
const IMG = "https://bdimg7.qunliao.info/fastdfs8/M00/1A/68/720x-/-/-/a.jpg?watermark/1";

function fakeDqd() {
  const seen = [];
  const fake = { seen, homeBroken: false };
  fake.fetch = async (url, opts = {}) => {
    const u = new URL(url);
    seen.push(u.hostname + u.pathname);
    assert.match(opts.headers["user-agent"], /Mobile Safari/);
    if (u.hostname === "m.dongqiudi.com" && u.pathname === "/") {
      if (fake.homeBroken) return new Response("<html>no data</html>");
      return new Response(state({ initStore: { appInit: { menus: { news: [{ id: "104", label: "热门" }, { id: "3", label: "英超" }, { id: "x", label: "坏" }] } } } }));
    }
    // “热门”按天分组。/ "热门" groups by day.
    if (u.hostname === "api.dongqiudi.com" && u.pathname === "/app/tabs/iphone/104.json")
      return Response.json({
        contents: [
          { day: "今天", articles: [{ id: 501, title: "今天热门一" }, { id: 502, title: "今天热门二" }] },
          { day: "昨天", articles: [{ id: 502, title: "重复的" }, { id: 503, title: "昨天热门" }] },
        ],
        next: "https://api.dongqiudi.com/app/tabs/iphone/104.json?after=4768.8&page=2&mark=gif&version=576",
      });
    if (u.hostname === "api.dongqiudi.com" && u.pathname === "/app/tabs/iphone/3.json") {
      const page2 = u.searchParams.get("page") === "2";
      return Response.json({
        articles: page2
          ? [{ id: 303, title: "第二页", published_at: "2026-12-02 10:00:00" }]
          : [
              { id: 301, title: "热刺赢球", published_at: "2026-12-02 15:12:37", comments_total: 12, label: "英超", thumb: "https://bdimg7.qunliao.info/fastdfs7/a/280x210/crop/" },
              { id: 302, title: "视频集锦", is_video: true, published_at: "2026-12-02 15:00:00" },
              { id: 399, title: "广告", is_business_ad: true },
              { id: 398, title: "跳网页", is_redirect_h5: true },
            ],
        next: page2 ? null : "https://api.dongqiudi.com/app/tabs/iphone/3.json?after=1&page=2&mark=gif&version=576",
      });
    }
    if (u.hostname === "m.dongqiudi.com" && u.pathname === "/article/301.html")
      return new Response(state({ articleContent: { 301: { title: "热刺赢球", writer: "记者甲", time: "2026-12-02 15:12", body: '<p>第一段</p><p><img data-src="' + IMG + '" /></p><p>第二段</p>' } } }));
    if (u.hostname === "m.dongqiudi.com" && u.pathname === "/article/304.html")
      return new Response(state({ articleContent: { 304: { title: "快讯", writer: "记者乙", time: "2026-12-02 16:00", body: "<p>只有文字的第一段</p><p>第二段</p>" } } }));
    if (u.hostname === "api.dongqiudi.com" && u.pathname === "/v2/article/301/comment")
      return Response.json({ errCode: 0, data: { comment_total: 2, user_list: [{ id: "7", username: "球迷甲" }], comment_list: [
        { id: "1", user_id: "7", up: "5", created_at: "2026-12-02 15:03:14", content: "好球<br>真好", iptext: "广东" },
        { id: "2", user_id: "8", up: "0", created_at: "2026-12-02 15:04:00", content: "" },
      ] } });
    if (u.hostname === "m.dongqiudi.com" && u.pathname === "/article/302.html")
      return new Response(state({ articleContent: { 302: { title: "视频集锦", is_video: true, thumb: IMG, body: "" } } }));
    if (u.hostname.endsWith("qunliao.info")) return new Response(Buffer.from("jpg"), { headers: { "content-type": "image/jpeg" } });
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
  let r = await dq.article(ctx, { id });
  while (r.state === "working") {
    await Promise.all([...bg.values()]);
    r = await dq.article(ctx, { id });
  }
  return r;
}

test("page data is read from __INITIAL_STATE__ with script after it", () => {
  assert.deepEqual(dq.pageState('<script>window.__INITIAL_STATE__={"a":"x}y","b":{"c":1}};var z=1;</script>'), { a: "x}y", b: { c: 1 } });
  assert.throws(() => dq.pageState("<html></html>"));
});

test("tabs come from the home page, with a built-in fallback", async () => {
  const fake = fakeDqd();
  const { ctx } = makeCtx(fake);
  assert.deepEqual((await dq.tabs(ctx)).tabs, [{ id: "104", name: "热门" }, { id: "3", name: "英超" }]);
  const broken = fakeDqd();
  broken.homeBroken = true;
  const r = await dq.tabs(makeCtx(broken).ctx);
  assert.ok(r.builtIn && r.tabs.length > 5);
});

test("lists drop ads and web jumps, page on, and cache the first page", async () => {
  const fake = fakeDqd();
  const { ctx } = makeCtx(fake);
  const r = await dq.list(ctx, { tab: "3" });
  assert.deepEqual(r.items.map((b) => b.id), ["301", "302"]);
  assert.deepEqual(r.items[0], { id: "301", title: "热刺赢球", time: "2026-12-02 15:12", comments: 12, video: false, label: "英超", img: "https://bdimg7.qunliao.info/fastdfs7/a/280x210/crop/" });
  assert.equal(r.items[1].video, true);
  const p2 = await dq.list(ctx, { tab: "3", next: r.next });
  assert.deepEqual(p2.items.map((b) => b.id), ["303"]);
  assert.equal(p2.next, "");
  const before = fake.seen.length;
  await dq.list(ctx, { tab: "3" });
  assert.equal(fake.seen.length, before, "the first page is cached");
  await assert.rejects(dq.list(ctx, { tab: "../x" }));
  await assert.rejects(dq.list(ctx, { tab: "3", next: "https://evil.example/app/tabs/iphone/3.json?x" }));
});

test("an article becomes an EPUB with its pictures, and the blob goes once collected", async () => {
  const fake = fakeDqd();
  const { ctx, bg, blobs, zipped } = makeCtx(fake);
  const r = await articleDone(ctx, bg, "301");
  assert.equal(r.state, "done");
  assert.equal(r.images, 1);
  const html = zipped[0].find(([n]) => n === "OEBPS/c1.xhtml")[1];
  assert.match(html, /<h1>热刺赢球<\/h1>/);
  assert.match(html, /<p>第一段<\/p>\n<div><img src="i\/001.jpg" alt=""\/><\/div>\n<p>第二段<\/p>/);
  assert.ok(fake.seen.some((x) => x.endsWith("qunliao.info/fastdfs8/M00/1A/68/720x-/-/-/a.jpg")));
  await dq.release(ctx, { id: "301" });
  assert.equal(blobs.size, 0);
  // 半小时内再要：用宿主缓存，不再请求。/ Asked again within half an hour: from the host cache, no request.
  const before = fake.seen.length;
  const again = await dq.article(ctx, { id: "301" });
  assert.equal(again.state, "done");
  assert.equal(fake.seen.length, before);
  const v = await articleDone(ctx, bg, "302");
  assert.match(zipped.at(-1).find(([n]) => n === "OEBPS/c1.xhtml")[1], /视频，请在懂球帝 App 观看/);
  assert.equal(v.state, "done");
  const missing = await articleDone(ctx, bg, "300");
  assert.equal(missing.state, "failed");
  await assert.rejects(dq.article(ctx, { id: "1/2" }));
});

test("thumbnails accept only Dongqiudi's picture host", async () => {
  const { ctx, blobs } = makeCtx(fakeDqd());
  assert.equal((await dq.thumb(ctx, { id: "301", url: "https://evil.example/a.jpg" })).blob, null);
  const r = await dq.thumb(ctx, { id: "301", url: "https://bdimg7.qunliao.info/x.jpg" });
  assert.ok(r.blob);
  await dq.thumbDone(ctx, { id: "301" });
  assert.equal(blobs.size, 0);
});

test("a text-only article skips the EPUB, and comments are text without IP", async () => {
  const fake = fakeDqd();
  const { ctx, bg, blobs, zipped } = makeCtx(fake);
  const r = await articleDone(ctx, bg, "304");
  assert.equal(r.state, "done");
  assert.equal(r.text, true);
  assert.deepEqual(r.body, ["只有文字的第一段", "第二段"]);
  assert.equal(zipped.length, 0, "no EPUB");
  assert.equal(blobs.size, 0, "nothing to download");
  const before = fake.seen.length;
  assert.deepEqual((await dq.article(ctx, { id: "304" })).body, ["只有文字的第一段", "第二段"], "kept on the host");
  assert.equal(fake.seen.length, before);
  const c = await dq.comments(ctx, { id: "301" });
  assert.equal(c.total, 2);
  assert.deepEqual(c.list, [{ u: "球迷甲", n: 5, t: "12-02 15:03", c: "好球\n真好" }]);
  assert.ok(!JSON.stringify(c).includes("广东"), "no IP location");
  await assert.rejects(dq.comments(ctx, { id: "x" }));
});

test("per-article comment caches and error notes do not pile up", async () => {
  const { ctx, kv, files } = makeCtx(fakeDqd());
  await dq.comments(ctx, { id: "301" });
  assert.ok(files.has("c_cm301.json"));
  kv.cms["301"] -= 2 * 86400e3;
  kv.errors = Object.fromEntries(Array.from({ length: 60 }, (_, i) => [String(i), "x"]));
  await dq.comments(ctx, { id: "301" });
  assert.equal(Object.keys(kv.errors).length, 50);
  // 过期的那份删掉后重新取了一份，记录的时间是新的。/ The stale copy was removed and fetched again with a new time.
  assert.ok(Date.now() - kv.cms["301"] < 60e3);
});

test("the hot tab's day groups are read as one list", async () => {
  const { ctx } = makeCtx(fakeDqd());
  const r = await dq.list(ctx, { tab: "104" });
  assert.deepEqual(r.items.map((b) => b.id), ["501", "502", "503"], "flattened, duplicates dropped");
  assert.match(r.next, /104\.json\?after=/);
});
