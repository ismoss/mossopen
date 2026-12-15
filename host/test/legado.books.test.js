// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 阅读应用（宿主部分），对着几个模拟的小说网站和样例书源（不连真网站）：
// - 规则语法：默认语法的索引、@css:、XPath、JSONPath 过滤、&& || %%、{{}}、@put/@get、## 净化、正则 AllInOne、倒序；
// - 网址规则：GBK 编码搜索词（也试没有完整 ICU 时用包里的表）、POST 表单、<,{{page}}> 页码表、@js 网址；
// - 导入：跳过非文字书源，标出做不了的写法；搜索合并同名同作者、出错的书源说清原因；
// - 目录翻页、正文翻页、整本下载成 TXT、第二次只取新章、追更；
// - 隔离环境：书源 JS 碰不到 process、require、ctx，java.ajax 是同步的，访问局域网和本机（包括跳转过去）被拦，
//   死循环和吃内存被停下，Packages 报“不支持”；AES、DES、MD5、Base64；
// - 面板导入、测试书源，手机上传。
// Legado app (host half) against a few fake novel sites and sample sources (no real sites): rule syntax, URL rules,
// importing, merged search, paged contents and text, whole-book TXT downloads and updates, the sandbox's limits, crypto,
// the panel and phone uploads.

import assert from "node:assert/strict";
import { test } from "node:test";

const lg = await import("../../apps/legado.books/server.js");
const { setResolver } = await import("../../apps/legado.books/engine/net.js");
const { gbkEncode, useGbkTable } = await import("../../apps/legado.books/engine/text.js");
const { Analyzer } = await import("../../apps/legado.books/engine/rule.js");
const { ready, SourceRuntime } = await import("../../apps/legado.books/engine/book.js");
const { LIMITS } = await import("../../apps/legado.books/engine/sandbox.js");
await ready();

// 假 DNS：.test 是外网，evil.test 解析到局域网。/ Fake DNS: .test is public, evil.test resolves into the LAN.
setResolver(async (host) => (host === "evil.test" ? ["192.168.1.5"] : ["93.184.216.34"]));

/* ---- 模拟的网站 / The fake sites ---- */

const html = (s) => ({ body: s, type: "text/html; charset=utf-8" });

function fakeWeb() {
  const seen = [];
  const pages = new Map();
  const web = { seen, pages };
  web.add = (url, v) => pages.set(url, v);
  web.fetch = async (url, opts = {}) => {
    seen.push((opts.method || "GET") + " " + url + (opts.body ? " " + opts.body : ""));
    assert.equal(opts.redirect, "manual", "the app follows redirects itself");
    const p = pages.get((opts.method || "GET") + " " + url) || pages.get(url);
    if (!p) return new Response("not found " + url, { status: 404 });
    if (typeof p === "function") return p(url, opts);
    if (p.redirect) return new Response("", { status: 302, headers: { location: p.redirect } });
    const buf = p.gbk ? gbkEncode(p.body) : Buffer.from(p.body);
    const headers = { "content-type": p.type || "text/html" };
    if (p.cookie) headers["set-cookie"] = p.cookie;
    return new Response(buf, { status: p.status || 200, headers });
  };
  return web;
}

function makeCtx(web, settings = {}) {
  let blobSeq = 0;
  const kv = {}, files = new Map(), blobs = new Map(), bg = new Map(), logs = [];
  const ctx = {
    settings: () => ({ gapMs: 0, ...settings }),
    fetch: web.fetch,
    kv: { get: async (k) => kv[k], set: async (k, v) => { kv[k] = JSON.parse(JSON.stringify(v)); }, delete: async (k) => { delete kv[k]; } },
    files: {
      read: async (n) => { if (!files.has(n)) throw new Error("ENOENT " + n); return files.get(n); },
      write: async (n, d) => { files.set(n, Buffer.from(d)); },
      list: async () => [...files.keys()],
      remove: async (n) => { files.delete(n); },
    },
    blob: {
      put: async (d) => { const k = "b" + ++blobSeq; blobs.set(k, Buffer.from(d)); return { $blob: k }; },
      remove: async (r) => blobs.delete(r.$blob || r),
    },
    image: { gray: async () => Buffer.from("gray-jpeg") },
    upload: { create: async (o) => ({ token: "tok", path: "/v1/apps/legado.books/up/tok", expires: Date.now() + 1800e3, opts: o }) },
    device: { base: "http://host.lan:8090" },
    background(key, fn) { if (bg.has(key)) return false; bg.set(key, Promise.resolve().then(fn).finally(() => bg.delete(key))); return true; },
    isRunning: (k) => bg.has(k),
    log: (m) => logs.push(String(m)),
    warn: (m) => logs.push("WARN " + m),
  };
  return { ctx, kv, files, blobs, bg, logs };
}

const settle = async (bg) => {
  while (bg.size) await Promise.all([...bg.values()]);
};

/* ---- 样例书源 / Sample sources ---- */

// 甲站：GBK 网页、默认语法、目录和正文都翻页、## 净化。/ Site A: GBK pages, default syntax, paged contents and text,
// ## cleanup.
const SRC_A = {
  bookSourceUrl: "https://a.test",
  bookSourceName: "甲站",
  bookSourceGroup: "网页",
  searchUrl: "/s.php?q={{key}},{\"charset\":\"gbk\"}",
  ruleSearch: { bookList: "class.item", name: "tag.h3@text", author: "class.au@text##作者：", bookUrl: "tag.a.0@href", lastChapter: "class.last@text", coverUrl: "tag.img@src" },
  ruleBookInfo: { intro: "id.intro@html", kind: "class.tag@text" },
  ruleToc: { chapterList: "id.list@tag.li", chapterName: "tag.a@text", chapterUrl: "tag.a@href", nextTocUrl: "text.下一页@href" },
  ruleContent: { content: "id.txt@html##本站广告[^<]*", nextContentUrl: "text.下一页@href" },
};

function siteA(web, chapters = 3) {
  web.add("https://a.test/s.php?q=%C8%FD%CC%E5", { gbk: true, type: "text/html; charset=gbk", body: '<div class="item"><a href="/b/1"><h3>三体</h3></a><span class="au">作者：刘慈欣</span><span class="last">第三章</span><img src="/c/1.jpg"></div><div class="item"><a href="/b/9"><h3>三体前传</h3></a><span class="au">某人</span></div>' });
  const lis = (from, to) => Array.from({ length: to - from + 1 }, (_, i) => `<li><a href="/r/${from + i}.html">第${from + i}章</a></li>`).join("");
  const half = Math.ceil(chapters / 2);
  web.add("https://a.test/b/1", html(`<h1>三体</h1><div id="intro">地球往事<br>三部曲</div><span class="tag">科幻</span><ul id="list">${lis(1, half)}</ul><a href="/b/1/2">下一页</a>`));
  web.add("https://a.test/b/1/2", html(`<ul id="list">${lis(half + 1, chapters)}</ul>`));
  for (let i = 1; i <= chapters; i++) {
    web.add(`https://a.test/r/${i}.html`, html(`<div id="txt">　　第${i}章正文。本站广告请收藏<br>　　第二段&amp;完</div>` + (i === 1 ? '<a href="/r/1_2.html">下一页</a>' : "")));
  }
  web.add("https://a.test/r/1_2.html", html('<div id="txt">第一章第二页</div><a href="/r/2.html">下一页</a>'));
  web.add("https://a.test/c/1.jpg", { body: "jpg", type: "image/jpeg" });
}

// 乙站：JSON 接口、POST 表单、JSONPath、@js 网址、书源 JS 里同步的 java.ajax。/ Site B: a JSON API, POST forms,
// JSONPath, an @js URL and a synchronous java.ajax in source JS.
const SRC_B = {
  bookSourceUrl: "https://api.b.test",
  bookSourceName: "乙接口",
  bookSourceGroup: "接口",
  header: '{"X-App": "b"}',
  searchUrl: "@js: 'https://api.b.test/search,' + JSON.stringify({method: 'POST', body: 'kw=' + key + '&p=' + page})",
  ruleSearch: { bookList: "$.data.list[?(@.type == 'novel')]", name: "$.title", author: "$.writer", bookUrl: "https://api.b.test/book/{{$.id}}", kind: "$.tags[*]" },
  ruleBookInfo: { init: "$.data", intro: "$.desc", tocUrl: "<js>java.put('bid', java.getString('$.id')); 'https://api.b.test/toc?id=' + java.get('bid')</js>" },
  ruleToc: { chapterList: "$.chapters", chapterName: "$.t", chapterUrl: "@js: 'https://api.b.test/c?id=' + java.get('bid') + '&n=' + java.getString('$.n')", isVip: "$.vip" },
  ruleContent: { content: "@js: var o = JSON.parse(result); var extra = JSON.parse(java.ajax('https://api.b.test/extra?n=' + o.n)); o.text + '\\n' + extra.tail" },
};

function siteB(web) {
  web.add("POST https://api.b.test/search", (url, opts) => {
    assert.equal(opts.headers["X-App"], "b");
    assert.match(opts.headers["Content-Type"], /x-www-form-urlencoded/);
    assert.equal(opts.body, "kw=%E4%B8%89%E4%BD%93&p=1");
    return Response.json({ data: { list: [{ type: "novel", id: 7, title: "三体", writer: "刘慈欣", tags: ["科幻", "硬核"] }, { type: "comic", id: 8, title: "三体漫画" }] } });
  });
  web.add("https://api.b.test/book/7", () => Response.json({ data: { id: 7, desc: "接口简介" } }));
  web.add("https://api.b.test/toc?id=7", () => Response.json({ chapters: [{ t: "一", n: 1 }, { t: "二", n: 2, vip: true }] }));
  for (const n of [1, 2]) {
    web.add(`https://api.b.test/c?id=7&n=${n}`, () => Response.json({ n, text: "接口正文" + n }));
    web.add(`https://api.b.test/extra?n=${n}`, () => Response.json({ tail: "附言" + n }));
  }
}

async function importSources(ctx, list) {
  return lg.importText(ctx, { values: { json: JSON.stringify(list) } });
}

/* ---- 规则语法 / Rule syntax ---- */

const env = (vars = {}) => ({ js: async () => { throw new Error("no js here"); }, vars: { get: (k) => vars[k], put: (k, v) => { vars[k] = v; } } });

test("default syntax, @css:, XPath, JSONPath and operators pick the right things", async () => {
  const page = `<div class="list"><ul><li class="c">一</li><li class="c">二</li><li class="c">三</li><li class="c">四</li></ul>
    <a id="n" href="/n?p=2">下一页</a><p class="x">甲 <b>乙</b></p><p class="y">丙</p></div>`;
  const a = new Analyzer(page, { baseUrl: "https://x.test/book/1", env: env() });
  assert.equal(await a.getString("class.c.0@text"), "一");
  assert.equal(await a.getString("class.c.-1@text"), "四");
  assert.equal(await a.getString("tag.li!0:1@text"), "三\n四");
  assert.equal(await a.getString("tag.li[1:2]@text"), "二\n三");
  assert.equal(await a.getString("tag.li[-1:0]@text"), "四\n三\n二\n一");
  assert.equal(await a.getString("@css:li.c:nth-child(2)@text"), "二");
  assert.equal(await a.getString("text.下一页@href", { isUrl: true }), "https://x.test/n?p=2");
  assert.equal(await a.getString("class.x@ownText"), "甲");
  assert.equal(await a.getString("class.x@text##乙##丁"), "甲 丁");
  assert.equal(await a.getString("class.x@text##(甲)\\s*(乙)##$2$1###"), "乙甲");
  assert.equal(await a.getString("class.nope@text||class.y@text"), "丙");
  assert.equal(await a.getString("class.x@ownText&&class.y@text"), "甲\n丙");
  assert.equal(await a.getString("tag.li.0@text%%class.y@text"), "一\n丙");
  assert.equal(await a.getString("//li[@class='c'][last()]/text()"), "四");
  assert.equal(await a.getString("//li[contains(text(),'三')]/text() | //p[@class='y']/text()"), "三\n丙");
  assert.equal(await a.getString("//a[starts-with(@href,'/n')]/@href"), "/n?p=2");
  assert.equal(await a.getString("@xpath:count(//li)"), "4");
  assert.deepEqual((await a.getElements("-tag.li")).length, 4);
  assert.equal(await a.child((await a.getElements("-tag.li"))[0]).getString("text"), "四");

  const j = new Analyzer('{"data":{"list":[{"n":"甲","v":1,"tags":["x","y"]},{"n":"乙","v":3}]},"next":"/p2"}', { baseUrl: "https://x.test/", env: env() });
  assert.equal(await j.getString("$.data.list[0].n"), "甲");
  assert.equal(await j.getString("$.data.list[?(@.v > 2)].n"), "乙");
  assert.equal(await j.getString("$..tags[*]"), "x\ny");
  assert.equal(await j.getString("data.list[-1].n"), "乙");
  assert.equal(await j.getString("$.next", { isUrl: true }), "https://x.test/p2");
  const items = await j.getElements("$.data.list[*]");
  assert.equal(items.length, 2);
  assert.equal(await j.child(items[1]).getString("n"), "乙");
  assert.equal(await j.child(items[0]).getString("https://x.test/b/{{$.v}}/{$.n}"), "https://x.test/b/1/{$.n}");

  // 正则 AllInOne 和 $1；@put / @get。/ Regex AllInOne with $1; @put / @get.
  const vars = {};
  const r = new Analyzer('<a href="/b/11">书一</a><a href="/b/22">书二</a>', { baseUrl: "https://x.test/", env: env(vars) });
  const groups = await r.getElements(':<a href="([^"]+)">([^<]+)</a>');
  assert.equal(groups.length, 2);
  assert.equal(await r.child(groups[1]).getString("$2"), "书二");
  assert.equal(await r.child(groups[1]).getString("$1", { isUrl: true }), "https://x.test/b/22");
  assert.equal(await r.getString('@put:{"first":"tag.a.0@href"}tag.a.1@text'), "书二");
  assert.equal(vars.first, "/b/11");
  assert.equal(await r.getString("https://x.test@get:{first}"), "https://x.test/b/11");
});

test("URL rules: GBK keywords (with and without full ICU), POST forms, page lists", async () => {
  const web = fakeWeb();
  siteA(web);
  web.add("https://a.test/list_2.html", html("<p>2</p>"));
  const { ctx } = makeCtx(web);
  for (const table of [false, true]) {
    useGbkTable(table);
    const rt = new SourceRuntime(ctx, SRC_A, { gapMs: 0 });
    const hits = await rt.search("三体");
    assert.deepEqual(hits.map((h) => [h.name, h.author, h.bookUrl]), [["三体", "刘慈欣", "https://a.test/b/1"], ["三体前传", "某人", "https://a.test/b/9"]]);
    assert.equal(hits[0].coverUrl, "https://a.test/c/1.jpg");
  }
  useGbkTable(false);
  const rt = new SourceRuntime(ctx, { ...SRC_A, searchUrl: "/list<,_{{page}}>.html" }, { gapMs: 0 });
  web.seen.length = 0;
  await rt.search("x", 2).catch(() => {});
  assert.deepEqual(web.seen, ["GET https://a.test/list_2.html"]);
});

/* ---- 导入 / Importing ---- */

test("importing skips non-text sources and marks what cannot be done", async () => {
  const { ctx } = makeCtx(fakeWeb());
  lg._reset();
  const r = await importSources(ctx, [
    SRC_A,
    { ...SRC_B, ruleSearch: JSON.stringify(SRC_B.ruleSearch) },
    { bookSourceUrl: "https://audio.test", bookSourceName: "听书", bookSourceType: 1 },
    { bookSourceUrl: "https://w.test", bookSourceName: "要浏览器", searchUrl: "/s?k={{key}},{\"webView\":true}", ruleSearch: { bookList: "li" }, ruleToc: { chapterList: "li" }, ruleContent: { content: "p" } },
    { bookSourceUrl: "https://p.test", bookSourceName: "部分", searchUrl: "/s", ruleSearch: { bookList: "li" }, ruleToc: { chapterList: "li" }, ruleContent: { content: "p", webJs: "x" }, loginUrl: "https://p.test/login" },
  ]);
  assert.match(r.message, /新增 4 个书源/);
  assert.match(r.message, /不是文字书源 1/);
  const s = await lg.sources(ctx, {});
  assert.equal(s.total, 4);
  assert.deepEqual([s.ok, s.partial, s.bad], [2, 1, 1]);
  const g = await lg.sources(ctx, { group: "未分组" });
  const p = g.list.find((x) => x.name === "部分");
  assert.equal(p.status, "partial");
  assert.match(p.issues, /WebView/);
  assert.match(p.issues, /登录/);
  // 再导入同一个：更新，不重复；停用的保持停用。/ Importing again updates without duplicating; disabled stays disabled.
  await lg.sourceToggle(ctx, { url: "https://a.test", on: false });
  const r2 = await importSources(ctx, [{ ...SRC_A, bookSourceName: "甲站新" }]);
  assert.match(r2.message, /更新 1 个/);
  const a = (await lg.sources(ctx, { group: "网页" })).list[0];
  assert.deepEqual([a.name, a.on], ["甲站新", false]);
});

/* ---- 搜索 / Search ---- */

test("search runs every usable source, merges the same book and explains failures", async () => {
  const web = fakeWeb();
  siteA(web);
  siteB(web);
  const { ctx, bg } = makeCtx(web);
  lg._reset();
  await importSources(ctx, [
    SRC_A,
    SRC_B,
    { bookSourceUrl: "https://down.test", bookSourceName: "坏站", searchUrl: "/s?k={{key}}", ruleSearch: { bookList: "li", name: "text" }, ruleToc: { chapterList: "li" }, ruleContent: { content: "p" } },
    { bookSourceUrl: "https://j.test", bookSourceName: "要Java", searchUrl: "@js: var x = Packages.java.lang.System; 'https://j.test/'", ruleSearch: { bookList: "li", name: "text" }, ruleToc: { chapterList: "li" }, ruleContent: { content: "p" } },
  ]);
  const { job, total } = await lg.searchStart(ctx, { q: "三体" });
  assert.equal(total, 4);
  await settle(bg);
  const r = await lg.searchPoll(ctx, { job });
  assert.equal(r.done, true);
  assert.equal(r.items[0].name, "三体");
  assert.equal(r.items[0].author, "刘慈欣");
  assert.deepEqual(r.items[0].srcs.map((s) => s.sname).sort(), ["乙接口", "甲站"]);
  assert.equal(r.items[0].kind, "科幻,硬核");
  assert.ok(r.items.some((i) => i.name === "三体前传"));
  assert.ok(!r.items.some((i) => i.name === "三体漫画"), "the JSONPath filter drops comics");
  const errs = Object.fromEntries(r.errors.map((e) => [e.name, e.why]));
  assert.equal(errs["坏站"], "网页打不开（404）");
  assert.match(errs["要Java"], /Java 类（Packages）/);
});

/* ---- 详情、下载、追更 / Details, downloads, updates ---- */

test("details, a whole-book TXT, a second download fetching only new chapters, and updates", async () => {
  const web = fakeWeb();
  siteA(web, 3);
  const { ctx, bg, kv, blobs } = makeCtx(web);
  lg._reset();
  await importSources(ctx, [SRC_A]);
  let d = await lg.detail(ctx, { sid: "https://a.test", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣" });
  assert.equal(d.state, "working");
  await settle(bg);
  d = await lg.detail(ctx, { sid: "https://a.test", bookUrl: "https://a.test/b/1" });
  assert.equal(d.state, "done");
  assert.deepEqual([d.info.chapters, d.info.intro, d.info.kind, d.info.first], [3, "地球往事\n三部曲", "科幻", "第1章"]);

  const args = { id: "b1", sid: "https://a.test", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣", coverUrl: "https://a.test/c/1.jpg" };
  let r = await lg.download(ctx, args);
  assert.equal(r.state, "working");
  await settle(bg);
  r = await lg.download(ctx, { id: "b1" });
  assert.equal(r.state, "done");
  assert.deepEqual([r.chapters, r.got], [3, 3]);
  const txt = blobs.get(r.blob.$blob).toString("utf8");
  assert.ok(txt.startsWith("三体\n作者：刘慈欣\n"));
  assert.match(txt, /\n第1章\n\n　　第1章正文。\n　　第二段&完\n　　第一章第二页\n/);
  assert.ok(!txt.includes("广告"));
  assert.ok(!txt.includes("第2章正文。\n　　第二段&完\n　　第一章第二页"), "next page stops at the next chapter");
  await lg.release(ctx, { id: "b1" });
  assert.deepEqual([...blobs.keys()], []);
  const cv = await lg.cover(ctx, { id: "b1" });
  assert.equal(blobs.get(cv.blob.$blob).toString(), "gray-jpeg");
  await lg.coverDone(ctx, { blob: cv.blob });

  // 书源上多了两章：追更看得出来，下载只取新章。/ Two more chapters at the source: updates see them and the download
  // fetches only those.
  siteA(web, 5);
  await lg.updates(ctx, { ids: ["b1"] });
  await settle(bg);
  const u = await lg.updates(ctx, { poll: true });
  assert.deepEqual([u.state, u.totals.b1], ["done", 5]);
  assert.equal(kv.shelf.b1.remote, 5);
  web.seen.length = 0;
  await lg.download(ctx, { id: "b1", fresh: true });
  await settle(bg);
  r = await lg.download(ctx, { id: "b1" });
  assert.deepEqual([r.chapters, r.got], [5, 5]);
  const chapterGets = web.seen.filter((s) => /\/r\/\d+\.html/.test(s)).sort();
  assert.deepEqual(chapterGets, ["GET https://a.test/r/4.html", "GET https://a.test/r/5.html"]);

  await lg.remove(ctx, { id: "b1" });
  assert.equal(kv.shelf.b1, undefined);
  assert.equal(blobs.size, 0);
});

test("the JSON source: init, tocUrl from JS with java.put/get, synchronous java.ajax in the text rule", async () => {
  const web = fakeWeb();
  siteB(web);
  const { ctx, bg, blobs } = makeCtx(web);
  lg._reset();
  await importSources(ctx, [SRC_B]);
  await lg.download(ctx, { id: "b2", sid: "https://api.b.test", bookUrl: "https://api.b.test/book/7", name: "三体", author: "刘慈欣" });
  await settle(bg);
  const r = await lg.download(ctx, { id: "b2" });
  assert.equal(r.state, "done", JSON.stringify(r));
  const txt = blobs.get(r.blob.$blob).toString("utf8");
  assert.match(txt, /\n一\n\n　　接口正文1\n　　附言1\n/);
  assert.match(txt, /\n二\n\n　　接口正文2\n　　附言2\n/);
});

test("a chapter that fails keeps its title with the reason; WebView at run time stops with a clear reason", async () => {
  const web = fakeWeb();
  siteA(web, 3);
  web.pages.delete("https://a.test/r/2.html");
  const { ctx, bg, blobs } = makeCtx(web);
  lg._reset();
  await importSources(ctx, [SRC_A, { ...SRC_A, bookSourceUrl: "https://a.test#wv", bookSourceName: "要WebView", ruleContent: { content: "@js: java.webView('', baseUrl, '')" } }]);
  await lg.download(ctx, { id: "x", sid: "https://a.test", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣" });
  await settle(bg);
  const r = await lg.download(ctx, { id: "x" });
  assert.deepEqual([r.chapters, r.got], [3, 2]);
  assert.match(blobs.get(r.blob.$blob).toString("utf8"), /\n第2章\n\n（这一章没下载到：/);
  await lg.download(ctx, { id: "y", sid: "https://a.test#wv", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣" });
  await settle(bg);
  const f = await lg.download(ctx, { id: "y" });
  assert.equal(f.state, "failed");
  assert.match(f.error, /java\.webView，本应用不支持/);
});

test("chapters download in parallel, and a cancelled download resumes where it stopped", async () => {
  const web = fakeWeb();
  siteA(web, 40);
  let inFlight = 0, peak = 0, release;
  let gate = new Promise((r) => (release = r));
  for (let i = 2; i <= 40; i++) {
    const page = web.pages.get(`https://a.test/r/${i}.html`);
    web.add(`https://a.test/r/${i}.html`, async () => {
      inFlight++;
      peak = Math.max(peak, inFlight);
      await gate;
      inFlight--;
      return new Response(page.body, { headers: { "content-type": "text/html" } });
    });
  }
  const { ctx, bg, blobs, files } = makeCtx(web, { threads: 6 });
  lg._reset();
  await importSources(ctx, [SRC_A]);
  await lg.download(ctx, { id: "p", sid: "https://a.test", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣" });
  for (let i = 0; i < 50 && peak < 6; i++) await new Promise((r) => setTimeout(r, 10));
  assert.equal(peak, 6, "six chapters are fetched at once");
  // 取消：手上这几章下完就停，不做 TXT。/ Cancel: it stops after the chapters in hand and makes no TXT.
  await lg.cancel(ctx, { id: "p" });
  release();
  await settle(bg);
  assert.deepEqual(await lg.download(ctx, { id: "p" }), { state: "cancelled" });
  assert.equal(blobs.size, 0);
  const saved = [...files.keys()].filter((n) => n.endsWith(".txt")).length;
  assert.ok(saved >= 6 && saved < 40, "some chapters were kept: " + saved);
  // 再下载接着下，前面下好的不再取。/ Downloading again continues; chapters already fetched are not fetched again.
  web.seen.length = 0;
  await lg.download(ctx, { id: "p", fresh: true });
  await settle(bg);
  const r = await lg.download(ctx, { id: "p" });
  assert.deepEqual([r.state, r.chapters, r.got], ["done", 40, 40]);
  assert.equal(web.seen.filter((x) => /\/r\/\d+\.html/.test(x)).length, 40 - saved);
});

test("sources can be deleted from the device: one, a group, or every one that won't work", async () => {
  const { ctx } = makeCtx(fakeWeb());
  lg._reset();
  const broken = { bookSourceUrl: "https://w.test", bookSourceName: "坏", bookSourceGroup: "乙组", searchUrl: "/s", ruleSearch: {}, ruleToc: { chapterList: "li" }, ruleContent: { content: "p" } };
  await importSources(ctx, [SRC_A, { ...SRC_A, bookSourceUrl: "https://a3.test", bookSourceGroup: "乙组" }, SRC_B, broken]);
  assert.equal((await lg.sources(ctx, {})).bad, 1);
  assert.deepEqual(await lg.sourceDelete(ctx, { bad: true }), { removed: 1 });
  assert.deepEqual(await lg.sourceDelete(ctx, { url: "https://api.b.test" }), { removed: 1 });
  assert.deepEqual(await lg.sourceDelete(ctx, { group: "乙组" }), { removed: 1 });
  const left = await lg.sources(ctx, {});
  assert.deepEqual([left.total, left.groups.map((g) => g.name)], [1, ["网页"]]);
});

test("cleanup: old detail caches, the old source's chapters after a switch, unfetched TXTs and deleted sources' cookies", async () => {
  const web = fakeWeb();
  siteA(web, 3);
  web.add("https://a.test/b/9", html('<ul id="list"><li><a href="/r/1.html">第1章</a></li></ul>'));
  const { ctx, bg, kv, files, blobs } = makeCtx(web);
  lg._reset();
  await importSources(ctx, [SRC_A, { ...SRC_A, bookSourceUrl: "https://a.test#2", bookSourceName: "甲站二" }]);
  const dirs = () => new Set([...files.keys()].map((n) => n.split("/").slice(0, 2).join("/")).filter((n) => n.startsWith("books/")));
  // 只看了详情的书：一天内留着，过了一天删。/ A book only viewed: kept for a day, then removed.
  await lg.detail(ctx, { sid: "https://a.test", bookUrl: "https://a.test/b/9", name: "三体前传", author: "某人" });
  await settle(bg);
  assert.equal(dirs().size, 1);
  assert.deepEqual(await lg.sweep(ctx, true), { removed: 0 });
  const [viewed] = dirs();
  const old = JSON.parse(files.get(viewed + "/toc.json"));
  files.set(viewed + "/toc.json", Buffer.from(JSON.stringify({ ...old, t: Date.now() - 25 * 3600e3 })));
  assert.deepEqual(await lg.sweep(ctx, true), { removed: 1 });
  assert.equal(dirs().size, 0);
  // 书架上的书换源：旧书源下好的章马上删。/ A shelf book switching source: the old source's chapters go at once.
  await lg.download(ctx, { id: "s", sid: "https://a.test", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣" });
  await settle(bg);
  const first = [...dirs()];
  assert.equal(first.length, 1);
  await lg.download(ctx, { id: "s", sid: "https://a.test#2", bookUrl: "https://a.test/b/1", name: "三体", author: "刘慈欣" });
  await settle(bg);
  assert.ok(!dirs().has(first[0]), "the old source's folder is gone");
  assert.equal(dirs().size, 1);
  // 没来取的整本 TXT：一天后忘掉，blob 也删。/ A whole-book TXT nobody fetched: forgotten after a day, blob removed.
  const r = await lg.download(ctx, { id: "s" });
  assert.equal(r.state, "done");
  kv.ready.s.t = Date.now() - 25 * 3600e3;
  await lg.sweep(ctx, true);
  assert.equal(kv.ready.s, undefined);
  assert.equal(blobs.has(r.blob.$blob), false);
  // 删掉的书源，Cookie 和缓存也丢掉。/ A deleted source loses its cookies and caches.
  kv.stores = { ...(kv.stores || {}), "https://gone.test": { jar: { "gone.test": { a: "1" } } } };
  lg._reset();
  await lg.sweep(ctx, true);
  assert.equal(kv.stores["https://gone.test"], undefined);
});

/* ---- 隔离环境 / The sandbox ---- */

async function runJs(code, web = fakeWeb()) {
  const { ctx } = makeCtx(web);
  const rt = new SourceRuntime(ctx, { bookSourceUrl: "https://a.test", bookSourceName: "测" }, { gapMs: 0 });
  return rt.js(code, { result: "r" });
}

test("source JS cannot reach Node, the host or the LAN", async () => {
  assert.equal(await runJs("typeof process + typeof require + typeof ctx + typeof fetch + typeof __call + typeof globalThis.os"), "undefinedundefinedundefinedundefinedundefinedundefined");
  assert.equal(await runJs("(function(){ try { return (0, eval)('this.constructor.constructor(\"return typeof process\")()'); } catch (e) { return 'err'; } })()"), "undefined");
  for (const url of ["http://127.0.0.1/", "http://localhost:8090/v1", "http://192.168.1.1/", "http://[::1]/", "http://10.0.0.2/", "http://evil.test/", "file:///etc/passwd"]) {
    await assert.rejects(runJs(`java.ajax(${JSON.stringify(url)})`), /局域网|本机|http/, url);
  }
  const web = fakeWeb();
  web.add("https://jump.test/go", { redirect: "http://192.168.0.1/admin" });
  await assert.rejects(runJs("java.ajax('https://jump.test/go')", web), /局域网/);
  await assert.rejects(runJs("Packages.java.io.File"), (e) => e.unsupported === "Packages");
  await assert.rejects(runJs("java.startBrowser('https://a.test', '')"), (e) => e.unsupported === "java.startBrowser");
});

test("runaway source JS is stopped: endless loops and memory hogs", async () => {
  const old = LIMITS.cpuMs;
  LIMITS.cpuMs = 300;
  try {
    await assert.rejects(runJs("while (true) {}"), /跑太久/);
    await assert.rejects(runJs("var a = []; while (true) a.push(new Array(100000).join('x'));"), /内存|跑太久/);
  } finally {
    LIMITS.cpuMs = old;
  }
  assert.equal(await runJs("1 + 1"), "2", "a fresh sandbox works after a stopped one");
});

test("java.ajax is synchronous to the source, with cookies, and crypto helpers match Java", async () => {
  const web = fakeWeb();
  web.add("https://a.test/set", { body: "ok", cookie: "sid=abc; Path=/" });
  web.add("https://a.test/echo", (url, opts) => new Response("cookie=" + (opts.headers.Cookie || "")));
  assert.equal(await runJs("java.ajax('https://a.test/set') + '|' + java.ajax('https://a.test/echo')", web), "ok|cookie=sid=abc");
  assert.equal(await runJs("java.md5Encode('abc')"), "900150983cd24fb0d6963f7d28e17f72");
  assert.equal(await runJs("java.md5Encode16('abc')"), "3cd24fb0d6963f7d");
  assert.equal(await runJs("java.base64Decode(java.base64Encode('中文'))"), "中文");
  assert.equal(await runJs("java.hexDecodeToString(java.hexEncodeToString('ab'))"), "ab");
  assert.equal(await runJs("var k='1234567890abcdef', iv='abcdef1234567890', t='AES/CBC/PKCS5Padding'; java.aesBase64DecodeToString(java.aesEncodeToBase64String('秘密', k, t, iv), k, t, iv)"), "秘密");
  assert.equal(await runJs("var c = java.createSymmetricCrypto('DES/CBC/PKCS5Padding', '12345678', '87654321'); c.decryptStr(c.encryptBase64('段落'))"), "段落");
  assert.equal(await runJs("java.HMacHex('data', 'HmacSHA256', 'key')"), "5031fe3d989c6d1537a013fa6e739da23463fdaec3b70137d828e36ace221bd0");
  assert.equal(await runJs("java.encodeURI('三 体', 'gbk')"), "%C8%FD+%CC%E5");
  assert.equal(await runJs("java.timeFormatUTC(0, 'yyyy-MM-dd HH:mm', 8)"), "1970-01-01 08:00");
  assert.equal(await runJs("java.getString('tag.b@text', '<b>粗</b>')"), "粗");
  assert.equal(await runJs("java.getElements('tag.li').map(function (e) { return e.text(); }).join()", fakeWeb()).catch(() => ""), "");
});

/* ---- 面板和上传 / Panel and uploads ---- */

test("the panel warns about sources, imports, tests a source; phone uploads import too", async () => {
  const web = fakeWeb();
  siteA(web, 2);
  web.add("https://list.test/s.json", { body: JSON.stringify([SRC_A]), type: "application/json" });
  const { ctx, files } = makeCtx(web);
  lg._reset();
  let p = await lg.panel(ctx);
  assert.equal(p.blocks[0].type, "notice");
  assert.match(p.blocks[0].text, /只导入你信得过的/);
  const r = await lg.importUrl(ctx, { values: { url: "https://list.test/s.json", sub: true } });
  assert.match(r.message, /新增 1 个书源/);
  await assert.rejects(lg.importUrl(ctx, { values: { url: "http://192.168.1.2/s.json" } }), /局域网/);
  p = await lg.panel(ctx);
  assert.ok(p.blocks.some((b) => b.type === "notice" && /^✗ .*局域网/.test(b.text)), "the failed import shows in the import section");
  // 网址粘进 JSON 框也能导入。/ A URL pasted into the JSON box imports too.
  web.add("https://list.test/more.json", { body: JSON.stringify([{ ...SRC_A, bookSourceUrl: "https://a2.test", bookSourceName: "甲站二" }]), type: "text/plain" });
  const r2 = await lg.importText(ctx, { values: { json: " https://list.test/more.json\n" } });
  assert.match(r2.message, /新增 1 个书源/);
  p = await lg.panel(ctx);
  assert.ok(p.blocks.some((b) => b.type === "notice" && /^✓ 新增 1 个书源/.test(b.text)));
  p = await lg.panel(ctx);
  assert.ok(p.blocks.some((b) => b.type === "row" && b.text === "https://list.test/s.json"));
  assert.ok(p.blocks.some((b) => b.type === "row" && b.text === "甲站" && b.value === "能用"));
  const t = await lg.testSource(ctx, { url: "https://a.test", values: { q: "三体" } });
  assert.match(t.message, /搜索：2 本.*目录：2 章.*第一章：/);
  p = await lg.panel(ctx);
  assert.ok(p.blocks.some((b) => b.type === "notice" && /^✓ 甲站：搜“三体”/.test(b.text)), "the test result shows next to the source list");
  // 没填书名：用书源的 checkKeyWord。/ No title typed: the source's checkKeyWord is used.
  await importSources(ctx, [{ ...SRC_A, ruleSearch: { ...SRC_A.ruleSearch, checkKeyWord: "三体" } }]);
  const t2 = await lg.testSource(ctx, { url: "https://a.test", values: { q: "" } });
  assert.match(t2.message, /搜“三体”；搜索：2 本/);
  const up = await lg.uploadLink(ctx);
  assert.equal(up.url, "http://host.lan:8090/v1/apps/legado.books/up/tok");
  files.set("uploads/tok.json", Buffer.from(JSON.stringify({ ...SRC_B })));
  const ing = await lg.ingest(ctx, { file: "uploads/tok.json" });
  assert.match(ing.message, /新增 1 个书源/);
  assert.equal(files.has("uploads/tok.json"), false);
  const s = await lg.sources(ctx, {});
  assert.equal(s.total, 3);
  // 手机文本框里填的网址（一行一个），勾没勾“订阅”照办。/ URLs typed in the phone's text box (one per line); Subscribe
  // is honoured either way.
  web.add("https://list.test/phone.json", { body: JSON.stringify([{ ...SRC_A, bookSourceUrl: "https://a4.test", bookSourceName: "甲站四" }]), type: "text/plain" });
  const subsBefore = (await ctx.kv.get("subs")).length;
  files.set("uploads/t1.txt", Buffer.from("https://list.test/phone.json\n"));
  assert.match((await lg.ingest(ctx, { file: "uploads/t1.txt", text: true, check: false })).message, /新增 1 个书源/);
  assert.equal((await ctx.kv.get("subs")).length, subsBefore, "not subscribed when unticked");
  files.set("uploads/t2.txt", Buffer.from("https://list.test/phone.json"));
  assert.match((await lg.ingest(ctx, { file: "uploads/t2.txt", text: true, check: true })).message, /更新 1 个/);
  assert.ok((await ctx.kv.get("subs")).some((x) => x.url === "https://list.test/phone.json"), "subscribed when ticked");
  const up2 = await lg.uploadLink(ctx);
  assert.ok(up2.url);
});
