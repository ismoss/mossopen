// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 少数派（宿主部分）：只读，不登录、不带 Cookie、不用浏览器。宿主不定时去拉，设备点什么才去取什么（照懂球帝应用）：
// - 分类：固定的几栏——首页推荐、Matrix 社区，和几个标签（派早报、应用推荐、效率工具、生活方式、游戏、硬件）。
// - 列表：少数派网页自己用的接口（sspai.com/api/v1/article/…/page/get），普通请求，按 offset 翻页；第一页缓存几分钟。
//   会员文章（不登录看不了）不列出来。
// - 文章：/api/v1/article/info/get 给的正文 HTML。带图的正文连同转好灰度的图片做成一本小 EPUB；只有文字（不超过
//   5000 字）的不做 EPUB，段落直接交给设备显示。设备隔几秒问一次。
// - 评论：不登录只拿得到热门评论（/api/v1/comment/user/article/hot/page/get），只给文字：用户名、赞数、时间、内容。
// 缓存只是短时中转：文章半小时过期，另有条数和大小上限；交给设备的 blob 设备取走就删，没取走的一小时后删。接口是
// 少数派网页自己用的，改版后可能失效。文章版权归作者和少数派，这里只是替设备取来自己看。
// sspai (host half): read only, with no sign-in, cookie or browser. The host never pulls on a timer; it fetches only
// what the device asks for (as the Dongqiudi app does):
// - Tabs: a fixed set: the home page picks, the Matrix community and a few tags (派早报, 应用推荐, 效率工具, 生活方式,
//   游戏, 硬件).
// - Lists: the interfaces the sspai site uses itself (sspai.com/api/v1/article/.../page/get) with plain requests,
//   paged by offset; the first page is cached for a few minutes. Member-only articles (unreadable without signing
//   in) are left out.
// - Articles: the body HTML from /api/v1/article/info/get. A body with pictures becomes a small EPUB with them grayed;
//   a text-only one (up to 5000 characters) skips the EPUB and its paragraphs go to the device as is. The device asks
//   every few seconds.
// - Comments: signed out only the hot comments are available (/api/v1/comment/user/article/hot/page/get), as text:
//   user name, likes, time and text.
// The cache is only a short stopover: articles expire in half an hour with a count and size cap; blobs handed to the
// device are deleted once collected, and uncollected ones after an hour. The interfaces are the sspai site's own and
// may change. Articles belong to their authors and sspai; this only fetches them for the device's owner to read.

import { buildPost, htmlBlocks, imageUrl } from "./epub.js";

const API = "https://sspai.com/api/v1";
const CDN = "https://cdnfile.sspai.com/";
const UA = "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36";
const CFG = { listTtl: 5, postTtl: 30, maxImages: 30, keepPosts: 100, keepMB: 200 };
const READY_TTL = 3600e3;     // 设备没取走的文章 blob 留一小时 / Uncollected article blobs stay an hour
const PAGE = 20;
// 只有文字、不超过这么多字的文章不做 EPUB（照懂球帝）。/ Text-only articles up to this many characters skip the EPUB
// (as Dongqiudi).
const TEXT_MAX = 5000;
const COMMENTS_MAX = 30;
// 分类：id 是给设备的编号，path 是列表接口。/ Tabs: id is what the device sends, path the list interface.
const TABS = [
  ["index", "推荐", "/article/index/page/get?"],
  ["matrix", "Matrix", "/article/matrix/page/get?"],
  ...["派早报", "应用推荐", "效率工具", "生活方式", "游戏", "硬件"].map((t) => ["tag:" + t, t, "/article/tag/page/get?tag=" + encodeURIComponent(t) + "&"]),
];

function useSettings(ctx) {
  const s = (ctx.settings && ctx.settings()) || {};
  for (const k of Object.keys(CFG)) {
    const v = Number(s[k]);
    if (s[k] !== undefined && s[k] !== "" && Number.isFinite(v) && v > 0) CFG[k] = v;
  }
}

function fail(message, code = 502) {
  return Object.assign(new Error(message), { code });
}
const STRUCT = "少数派接口变了，暂时取不到";
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const str = (v) => (v === undefined || v === null ? "" : String(v));
const idOk = (id) => /^\d{1,9}$/.test(id);

async function get(ctx, url, as = "text") {
  let r;
  try {
    r = await ctx.fetch(url, { headers: { "user-agent": UA, referer: "https://sspai.com/" } });
  } catch (e) {
    throw fail("连不上少数派（" + String(e.message || e).slice(0, 60) + "）");
  }
  if (!r.ok) throw fail("少数派返回 " + r.status, r.status === 404 ? 404 : 502);
  if (as === "bytes") return Buffer.from(await r.arrayBuffer());
  return r.text();
}

// 少数派的接口都是 {error, msg, data}，error 不是 0 就是出错（3001 没有权限、3004 要登录）。/ sspai's interfaces
// answer {error, msg, data}; a non-zero error is a failure (3001 no access, 3004 sign-in needed).
async function api(ctx, path) {
  let d;
  try {
    d = JSON.parse(await get(ctx, API + path));
  } catch (e) {
    if (e.code) throw e;
    throw fail(STRUCT);
  }
  if (!d || typeof d !== "object") throw fail(STRUCT);
  if (d.error === 3001 || d.error === 3004) throw fail("这篇是会员文章，不登录看不了", 403);
  if (d.error) throw fail("少数派说：" + str(d.msg || d.error).slice(0, 60));
  return d;
}

// 发布时间：北京时间 年-月-日 时:分。/ Release time in Beijing time, year-month-day hour:minute.
export function when(sec) {
  const t = Number(sec);
  if (!Number.isFinite(t) || t <= 0) return "";
  return new Date((t + 8 * 3600) * 1000).toISOString().slice(0, 16).replace("T", " ");
}

const cdn = (p) => {
  p = str(p).trim();
  if (!p) return "";
  if (/^https?:\/\//.test(p)) return /^https:\/\/cdnfile\.sspai\.com\//.test(p) ? p : "";
  return /^[\w./-]+$/.test(p) ? CDN + p.replace(/^\/+/, "") : "";
};

/* ---- 短时缓存 / Short-lived cache ---- */

async function cached(ctx, key, ttlMs, fresh, make) {
  const name = "c_" + key + ".json";
  let old = null;
  try {
    old = JSON.parse((await ctx.files.read(name)).toString("utf8"));
  } catch {}
  // 设备点“刷新”时也至少隔一分钟才真去少数派。/ Even a device refresh reaches sspai at most once a minute.
  const age = old ? Date.now() - old.t : Infinity;
  if (old && age < (fresh ? 60e3 : ttlMs)) return { ...old.v, at: old.t };
  const v = await make();
  await ctx.files.write(name, JSON.stringify({ t: Date.now(), v }));
  return { ...v, at: Date.now() };
}

/* ---- 分类和列表 / Tabs and lists ---- */

export async function tabs() {
  return { tabs: TABS.map(([id, name]) => ({ id, name })) };
}

// 列表里的一条。会员文章、没有编号或标题的不要。/ One list entry; member-only ones and those without an id or title
// are dropped.
function row(a) {
  const id = str(a && a.id);
  if (!idOk(id) || (a.belong_to_member && !a.free)) return null;
  const title = str(a.title).trim();
  if (!title) return null;
  return {
    id,
    title: title.slice(0, 120),
    author: str(a.author && a.author.nickname).slice(0, 20),
    time: when(a.released_time),
    comments: Number(a.comment_count) || 0,
    likes: Number(a.like_count) || 0,
    matrix: !!a.is_matrix,
    img: cdn(a.banner),
  };
}

// 一个分类的一页：next 是上一页给的 offset。/ One page of a tab: next is the offset the previous page gave.
export async function list(ctx, { tab, next = 0, fresh = false } = {}) {
  useSettings(ctx);
  const t = TABS.find(([id]) => id === str(tab));
  if (!t) throw fail("分类不对", 400);
  const offset = Number(next) || 0;
  if (!Number.isInteger(offset) || offset < 0 || offset > 100000) throw fail("下一页不对", 400);
  const load = async () => {
    const d = await api(ctx, t[2] + "limit=" + PAGE + "&offset=" + offset);
    if (!Array.isArray(d.data)) throw fail(STRUCT);
    const seen = new Set();
    const items = d.data.map(row).filter((b) => b && !seen.has(b.id) && seen.add(b.id));
    const more = d.data.length > 0 && offset + d.data.length < (Number(d.total) || 0);
    return { items, next: more ? offset + d.data.length : 0 };
  };
  return offset ? { ...(await load()), at: Date.now() } : cached(ctx, "tab" + TABS.indexOf(t),CFG.listTtl * 60e3, fresh, load);
}

/* ---- 文章 / Articles ---- */

async function fetchArticle(ctx, id) {
  const d = await api(ctx, "/article/info/get?id=" + id + "&view=second");
  const a = d.data;
  if (!a || typeof a !== "object" || str(a.id) !== id) throw fail("文章不存在或接口变了", 404);
  return {
    id,
    title: str(a.title) || "少数派文章",
    author: str(a.author && a.author.nickname),
    time: when(a.released_time),
    zone: "少数派",
    replies: Number(a.comment_count) || 0,
    blocks: bodyBlocks(a),
  };
}

// 正文：一般文章在 body；派早报这类分条的文章 body 是空的，每条在 body_extends 里（标题和正文），标题做成小标题。
// The body: ordinary articles have it in body; itemised ones such as the morning brief leave body empty and put
// each item in body_extends (a title and a body), the title becoming a subheading.
export function bodyBlocks(a) {
  const out = htmlBlocks(str(a.body));
  for (const x of Array.isArray(a.body_extends) ? a.body_extends : []) {
    if (!x || typeof x !== "object") continue;
    const h = str(x.title).replace(/\s+/g, " ").trim();
    if (h) out.push({ h: h.slice(0, 120) });
    out.push(...htmlBlocks(str(x.body)));
  }
  return out;
}

// 宿主上的文章缓存：files 里 p_<id>.epub（纯文字是 t_<id>.json），kv "posts" 记时间和大小。超过半小时、超出条数或
// 大小上限（最久没用的先删）的都删掉；设备没取走的 blob 一小时后删。/ Host article cache: p_<id>.epub in files
// (t_<id>.json for text only) with times and sizes in kv "posts". Articles past half an hour or beyond the count or
// size cap (least recently used first) go; uncollected blobs go after an hour.
async function sweep(ctx) {
  const posts = (await ctx.kv.get("posts")) || {};
  let changed = false, total = 0;
  Object.keys(posts)
    .sort((a, b) => (posts[b].used || 0) - (posts[a].used || 0))
    .forEach((id, i) => {
      total += posts[id].size || 0;
      const stale = Date.now() - (posts[id].t || 0) > CFG.postTtl * 60e3;
      if (stale || i >= CFG.keepPosts || total > CFG.keepMB * 1048576) {
        ctx.files.remove("p_" + id + ".epub").catch(() => {});
        ctx.files.remove("t_" + id + ".json").catch(() => {});
        delete posts[id];
        changed = true;
      }
    });
  if (changed) await ctx.kv.set("posts", posts);
  const ready = (await ctx.kv.get("ready")) || {};
  let rc = false;
  for (const [id, v] of Object.entries(ready)) {
    if (Date.now() - (v.t || 0) < READY_TTL) continue;
    await ctx.blob.remove(v.blob).catch(() => {});
    delete ready[id];
    rc = true;
  }
  if (rc) await ctx.kv.set("ready", ready);
  // 每篇的评论缓存（c_cm<id>.json）过一天删掉，最多留 200 篇；没人来取的出错记录最多留 50 条。/ Per-article comment
  // caches (c_cm<id>.json) go after a day, 200 at most; unclaimed error notes are capped at 50.
  const cms = (await ctx.kv.get("cms")) || {};
  let cc = false;
  Object.keys(cms)
    .sort((a, b) => cms[b] - cms[a])
    .forEach((id, i) => {
      if (i < 200 && Date.now() - cms[id] < 86400e3) return;
      ctx.files.remove("c_cm" + id + ".json").catch(() => {});
      delete cms[id];
      cc = true;
    });
  if (cc) await ctx.kv.set("cms", cms);
  const errs = (await ctx.kv.get("errors")) || {};
  const ek = Object.keys(errs);
  if (ek.length > 50) {
    for (const id of ek.slice(0, ek.length - 50)) delete errs[id];
    await ctx.kv.set("errors", errs);
  }
}

// 把宿主缓存里的文章做成给设备下载的 blob。/ Turn a cached article into a blob for the device to download.
async function hand(ctx, id) {
  const posts = (await ctx.kv.get("posts")) || {};
  const p = posts[id];
  const blob = await ctx.blob.put(await ctx.files.read("p_" + id + ".epub"), "application/epub+zip");
  const ready = (await ctx.kv.get("ready")) || {};
  if (ready[id]) await ctx.blob.remove(ready[id].blob).catch(() => {});
  ready[id] = { blob, t: Date.now(), title: p.title, images: p.images };
  await ctx.kv.set("ready", ready);
  p.used = Date.now();
  await ctx.kv.set("posts", posts);
}

async function build(ctx, id) {
  let d;
  try {
    d = await fetchArticle(ctx, id);
  } catch (e) {
    if (e.code === 404 || e.code === 403) throw e;
    // 偶尔一次连不上就再试一次。/ Try once more after an occasional failed fetch.
    await sleep(1500);
    d = await fetchArticle(ctx, id);
  }
  const chars = d.blocks.reduce((n, b) => n + (b.t || b.h || "").length, 0);
  if (d.blocks.length && d.blocks.every((b) => !b.i) && chars <= TEXT_MAX) {
    // 小标题前后加“【】”，设备上纯文字段落也看得出来。/ Subheadings get 【】 so they stand out among plain paragraphs
    // on the device too.
    const body = d.blocks.map((b) => (b.h ? "【" + b.h + "】" : b.t));
    const json = JSON.stringify({ title: d.title, author: d.author, time: d.time, body });
    await ctx.files.write("t_" + id + ".json", json);
    const posts = (await ctx.kv.get("posts")) || {};
    posts[id] = { t: Date.now(), used: Date.now(), size: json.length, title: d.title, text: true };
    await ctx.kv.set("posts", posts);
    await sweep(ctx);
    return;
  }
  const { epub, images } = await buildPost(ctx, d, { maxImages: CFG.maxImages, get: (url) => get(ctx, url, "bytes") });
  await ctx.files.write("p_" + id + ".epub", epub);
  const posts = (await ctx.kv.get("posts")) || {};
  posts[id] = { t: Date.now(), used: Date.now(), size: epub.length, title: d.title, images };
  await ctx.kv.set("posts", posts);
  await hand(ctx, id);
  await sweep(ctx);
}

async function takeError(ctx, id) {
  const errs = (await ctx.kv.get("errors")) || {};
  const e = errs[id] || "";
  if (e) {
    delete errs[id];
    await ctx.kv.set("errors", errs);
  }
  return e;
}

// 设备每隔几秒调一次：working 还在做，done 给 blob（设备存好后调 release）；纯文字的 done 直接带 text 和 body
// （段落），不用下载；failed 给原因。fresh 为真时不用宿主缓存。/ The device calls every few seconds: working while in
// progress, done with the blob (the device calls release after saving), or for a text-only article done carrying
// text and body (paragraphs) with nothing to download; failed with the reason. fresh skips the host cache.
export async function article(ctx, { id, fresh = false } = {}) {
  useSettings(ctx);
  id = str(id);
  if (!idOk(id)) throw fail("文章编号不对", 400);
  await sweep(ctx);
  const key = "article:" + id;
  if (ctx.isRunning(key)) return { state: "working" };
  const ready = ((await ctx.kv.get("ready")) || {})[id];
  if (ready && !fresh) return { state: "done", ...ready };
  const err = await takeError(ctx, id);
  if (err) return { state: "failed", error: err };
  const kept = ((await ctx.kv.get("posts")) || {})[id];
  if (kept && kept.text && !fresh) {
    try {
      return { state: "done", text: true, ...JSON.parse((await ctx.files.read("t_" + id + ".json")).toString("utf8")) };
    } catch {}
  }
  if (kept && !kept.text && !fresh) {
    try {
      await hand(ctx, id);
      return { state: "done", ...((await ctx.kv.get("ready")) || {})[id] };
    } catch {}
  }
  ctx.background(key, async () => {
    try {
      await build(ctx, id);
    } catch (e) {
      ctx.warn("文章 " + id + " 没做成：" + String((e && e.stack) || e).slice(0, 300));
      const errs = (await ctx.kv.get("errors")) || {};
      errs[id] = String(e.message || e).slice(0, 120);
      await ctx.kv.set("errors", errs);
    }
  });
  return { state: "working" };
}

/* ---- 评论 / Comments ---- */

// 热门评论（文字）：最多 30 条，按少数派给的顺序。缓存几分钟。/ Hot comments (text): at most 30 in sspai's order.
// Cached for a few minutes.
export async function comments(ctx, { id } = {}) {
  useSettings(ctx);
  id = str(id);
  if (!idOk(id)) throw fail("文章编号不对", 400);
  await sweep(ctx);
  const cms = (await ctx.kv.get("cms")) || {};
  if (!cms[id]) {
    cms[id] = Date.now();
    await ctx.kv.set("cms", cms);
  }
  return cached(ctx, "cm" + id, CFG.listTtl * 60e3, false, async () => {
    const d = await api(ctx, "/comment/user/article/hot/page/get?limit=" + COMMENTS_MAX + "&offset=0&article_id=" + id);
    if (!Array.isArray(d.data)) throw fail(STRUCT);
    const list = d.data
      .filter((c) => c && !c.blocked && !c.hide)
      .slice(0, COMMENTS_MAX)
      .map((c) => ({
        u: str(c.user && c.user.nickname) || "少数派用户",
        n: Number(c.likes_count) || 0,
        t: when(c.created_at).slice(5),
        c: htmlBlocks(str(c.comment), false).map((b) => b.t).join("\n").slice(0, 1000),
      }))
      .filter((c) => c.c);
    return { total: list.length, hot: true, list };
  });
}

export async function release(ctx, { id } = {}) {
  id = str(id);
  const ready = (await ctx.kv.get("ready")) || {};
  if (ready[id]) {
    await ctx.blob.remove(ready[id].blob).catch(() => {});
    delete ready[id];
    await ctx.kv.set("ready", ready);
  }
  return { ok: true };
}

/* ---- 列表缩略图 / List thumbnails ---- */

// 一张缩略图的灰度 JPEG（铺满裁成 300×400）；不是少数派的图给 null。/ One thumbnail as a gray JPEG (fill-cropped to
// 300x400); null for a picture not on sspai's CDN.
async function thumbJpg(ctx, it) {
  if (!idOk(str(it.id)) || !/^https:\/\/cdnfile\.sspai\.com\//.test(str(it.url))) return null;
  return ctx.image.gray(await get(ctx, imageUrl(str(it.url), 600), "bytes"), { width: 300, height: 400, fit: "cover", quality: 80 });
}

// 列表左边的封面，一张张取（老固件没有 remote.unpack）。设备存好后调 thumbDone 删掉；一天没取走的下次清掉。
// The cover on the left of list entries, one at a time (older firmware lacks remote.unpack). thumbDone removes it
// once the device saved it; copies left for a day are cleared on a later call.
export async function thumb(ctx, { id, url } = {}) {
  id = str(id);
  const thumbs = (await ctx.kv.get("thumbs")) || {};
  for (const [k, v] of Object.entries(thumbs)) {
    if (Date.now() - (v.t || 0) > 86400e3) {
      await ctx.blob.remove(v.blob).catch(() => {});
      delete thumbs[k];
    }
  }
  let jpg = null;
  try {
    jpg = await thumbJpg(ctx, { id, url });
  } catch (e) {
    await ctx.kv.set("thumbs", thumbs);
    return { blob: null, why: String((e && e.message) || e).slice(0, 80) };
  }
  if (!jpg) {
    await ctx.kv.set("thumbs", thumbs);
    return { blob: null, why: "没有图" };
  }
  const blob = await ctx.blob.put(jpg, "image/jpeg");
  if (thumbs[id] && thumbs[id].blob.$blob !== blob.$blob) await ctx.blob.remove(thumbs[id].blob).catch(() => {});
  thumbs[id] = { blob, t: Date.now() };
  await ctx.kv.set("thumbs", thumbs);
  return { blob };
}

// 一批缩略图（最多 8 张，三路同时取、转灰度）打成一个 zip，条目名 <id>.jpg；设备用 remote.unpack 一次存进打包缓存。
// 包是十分钟的短期 blob，宿主到期自己删；没取到的放在 missing 里。/ A batch of thumbnails (at most 8, three fetched
// and grayed at a time) packed as one zip with entries named <id>.jpg, stored by the device in its pack cache in one
// go with remote.unpack. The zip is a ten-minute blob the host deletes by itself; those not fetched go in missing.
export async function thumbs(ctx, { items = [] } = {}) {
  const list = (Array.isArray(items) ? items : []).slice(0, 8);
  const files = [];
  const missing = [];
  let next = 0;
  async function worker() {
    while (next < list.length) {
      const it = list[next++] || {};
      const id = str(it.id);
      try {
        const jpg = await thumbJpg(ctx, it);
        if (jpg) files.push([id + ".jpg", jpg]);
        else missing.push(id);
      } catch (e) {
        missing.push(id);
        ctx.warn("缩略图 " + id + " 没取到：" + String((e && e.message) || e).slice(0, 80));
      }
    }
  }
  await Promise.all([worker(), worker(), worker()]);
  if (!files.length) return { blob: null, missing };
  return { blob: await ctx.blob.put(ctx.zip(files), "application/zip", { ttl: 600 }), missing };
}

export async function thumbDone(ctx, { id } = {}) {
  id = str(id);
  const thumbs = (await ctx.kv.get("thumbs")) || {};
  if (thumbs[id]) {
    await ctx.blob.remove(thumbs[id].blob).catch(() => {});
    delete thumbs[id];
    await ctx.kv.set("thumbs", thumbs);
  }
  return { ok: true };
}

/* ---- 面板 / Panel ---- */

export async function panel(ctx) {
  useSettings(ctx);
  await sweep(ctx);
  const posts = (await ctx.kv.get("posts")) || {};
  const ids = Object.keys(posts);
  const mb = ids.reduce((n, id) => n + (posts[id].size || 0), 0) / 1048576;
  return {
    blocks: [
      { type: "text", muted: true, text: "少数派是按需取的：设备点开什么，宿主才去取什么，不会定时拉，也不用浏览器、不登录（会员文章看不了，评论只有热门的）。下面是宿主上的短时缓存，过期和超出上限的自动删。" },
      { type: "row", text: "缓存的文章", sub: ids.length + " 篇，" + mb.toFixed(1) + " MB（最多 " + CFG.keepPosts + " 篇、" + CFG.keepMB + " MB，" + CFG.postTtl + " 分钟后过期）" },
      { type: "button", text: "清空缓存", fn: "clearCache", confirm: "清空宿主上少数派的缓存？设备上的不受影响。" },
    ],
  };
}

export async function clearCache(ctx) {
  const ready = (await ctx.kv.get("ready")) || {};
  for (const v of Object.values(ready)) await ctx.blob.remove(v.blob).catch(() => {});
  for (const f of await ctx.files.list()) {
    const n = String(f).replace(/\\/g, "/");
    if (/^(p_\d+\.epub|[ct]_.*\.json)$/.test(n)) await ctx.files.remove(n).catch(() => {});
  }
  await ctx.kv.set("ready", {});
  await ctx.kv.set("posts", {});
  await ctx.kv.set("cms", {});
  return { ok: true, message: "缓存已清空" };
}
