// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 懂球帝（宿主部分）：只读，不登录、不带 Cookie、不用浏览器。宿主不定时去拉，设备点什么才去取什么（照虎扑应用）：
// - 分类：懂球帝手机网页首页里带的新闻分类（热门、头条、各联赛……），一天取一次；取不到用内置的一份。
// - 列表：懂球帝网页自己用的分类接口（api.dongqiudi.com/app/tabs/…json），普通请求，带下一页的地址；第一页缓存几分钟。
// - 文章：在后台打开手机网页的文章页，读页面里带的数据（window.__INITIAL_STATE__ 里的 articleContent）。带图的正文连同
//   转好灰度的图片做成一本小 EPUB；只有文字（不超过 5000 字）的不做 EPUB，段落直接交给设备显示（照虎扑）。设备隔几秒
//   问一次。视频文章只放封面和一句提示。
// - 评论：懂球帝的评论接口（/v2/article/<编号>/comment），只给文字：用户名、赞数、时间、内容，不给 IP 属地。
// 缓存只是短时中转：文章半小时过期，另有条数和大小上限；交给设备的 blob 设备取走就删，没取走的一小时后删。接口和页面
// 都是懂球帝自己的，改版后可能失效。
// Dongqiudi (host half): read only, with no sign-in, cookie or browser. The host never pulls on a timer; it fetches
// only what the device asks for (as the Hupu app does):
// - Tabs: the news tabs embedded in the Dongqiudi mobile home page (hot, headlines, each league, ...), fetched once a
//   day, with a built-in list as the fallback.
// - Lists: the tab interface the Dongqiudi site uses itself (api.dongqiudi.com/app/tabs/...json) with plain requests,
//   carrying the next-page address; the first page is cached for a few minutes.
// - Articles: the mobile article page is opened in the background and its embedded data (articleContent inside
//   window.__INITIAL_STATE__) is read. A body with pictures becomes a small EPUB with them grayed; a text-only one (up
//   to 5000 characters) skips the EPUB and its paragraphs go to the device as is (as Hupu). The device asks every few
//   seconds. Video articles get their cover and a note only.
// - Comments: Dongqiudi's comment interface (/v2/article/<id>/comment), text only: user name, likes, time and text, no
//   IP location.
// The cache is only a short stopover: articles expire in half an hour with a count and size cap; blobs handed to the
// device are deleted once collected, and uncollected ones after an hour. The interfaces and pages are Dongqiudi's own
// and may change.

import { buildPost, htmlBlocks, imageUrl } from "./epub.js";

const M = "https://m.dongqiudi.com";
const API = "https://api.dongqiudi.com";
const UA = "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36";
const CFG = { listTtl: 5, postTtl: 30, maxImages: 30, keepPosts: 100, keepMB: 200 };
const READY_TTL = 3600e3;     // 设备没取走的文章 blob 留一小时 / Uncollected article blobs stay an hour
const TABS_TTL = 86400e3;
// 只有文字、不超过这么多字的文章不做 EPUB（照虎扑）。/ Text-only articles up to this many characters skip the EPUB
// (as Hupu).
const TEXT_MAX = 5000;
const COMMENTS_MAX = 50;
// 首页取不到分类时用这一份（2026 年 12 月懂球帝手机网页上的）。/ Used when the home page's tabs cannot be read (as
// on the Dongqiudi mobile site in December 2026).
const TABS = [
  ["104", "热门"], ["1", "头条"], ["3", "英超"], ["5", "西甲"], ["4", "意甲"], ["6", "德甲"], ["55", "法甲"],
  ["56", "中超"], ["12", "国际"], ["58", "深度"], ["241", "中甲"], ["248", "篮球"], ["249", "电竞"],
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
const STRUCT = "懂球帝页面结构变了，暂时取不到";
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const str = (v) => (v === undefined || v === null ? "" : String(v));

async function get(ctx, url, as = "text") {
  let r;
  try {
    r = await ctx.fetch(url, { headers: { "user-agent": UA, referer: M + "/" } });
  } catch (e) {
    throw fail("连不上懂球帝（" + String(e.message || e).slice(0, 60) + "）");
  }
  if (!r.ok) throw fail("懂球帝返回 " + r.status, r.status === 404 ? 404 : 502);
  if (as === "json") {
    try {
      return await r.json();
    } catch {
      throw fail(STRUCT);
    }
  }
  if (as === "bytes") return Buffer.from(await r.arrayBuffer());
  return r.text();
}

// 页面里带的数据：window.__INITIAL_STATE__={…}（后面可能紧跟别的脚本）。/ The page's embedded data:
// window.__INITIAL_STATE__={...} (possibly followed by more script).
export function pageState(html) {
  const key = "window.__INITIAL_STATE__=";
  const i = String(html).indexOf(key);
  if (i < 0) throw fail(STRUCT);
  const s = html.slice(i + key.length);
  // 按括号配对找到对象的结尾（引号里的不算）。/ Find the object's end by matching braces (ignoring those in strings).
  let depth = 0, quote = false, esc = false;
  for (let k = 0; k < s.length; k++) {
    const c = s[k];
    if (quote) {
      if (esc) esc = false;
      else if (c === "\\") esc = true;
      else if (c === '"') quote = false;
      continue;
    }
    if (c === '"') quote = true;
    else if (c === "{") depth++;
    else if (c === "}" && --depth === 0) {
      try {
        return JSON.parse(s.slice(0, k + 1));
      } catch {
        throw fail(STRUCT);
      }
    }
  }
  throw fail(STRUCT);
}

/* ---- 短时缓存 / Short-lived cache ---- */

async function cached(ctx, key, ttlMs, fresh, make) {
  const name = "c_" + key + ".json";
  let old = null;
  try {
    old = JSON.parse((await ctx.files.read(name)).toString("utf8"));
  } catch {}
  // 设备点“刷新”时也至少隔一分钟才真去懂球帝。/ Even a device refresh reaches Dongqiudi at most once a minute.
  const age = old ? Date.now() - old.t : Infinity;
  if (old && age < (fresh ? 60e3 : ttlMs)) return { ...old.v, at: old.t };
  const v = await make();
  await ctx.files.write(name, JSON.stringify({ t: Date.now(), v }));
  return { ...v, at: Date.now() };
}

/* ---- 分类和列表 / Tabs and lists ---- */

export async function tabs(ctx) {
  try {
    return await cached(ctx, "tabs", TABS_TTL, false, async () => {
      const st = pageState(await get(ctx, M + "/"));
      const news = st?.initStore?.appInit?.menus?.news;
      const list = (Array.isArray(news) ? news : [])
        .map((t) => ({ id: str(t.id), name: str(t.label).slice(0, 8) }))
        .filter((t) => /^\d{1,6}$/.test(t.id) && t.name);
      if (!list.length) throw fail(STRUCT);
      return { tabs: list };
    });
  } catch {
    return { tabs: TABS.map(([id, name]) => ({ id, name })), builtIn: true };
  }
}

// 列表里的一条。广告、跳到别处网页的、没有编号的不要。/ One list entry; ads, entries that jump to other web pages and
// ones without an id are dropped.
function row(a) {
  const id = str(a.id);
  if (!/^\d{3,12}$/.test(id) || a.is_business_ad || a.is_redirect_h5 || a.redirect_url) return null;
  const title = str(a.title).trim();
  if (!title) return null;
  return {
    id,
    title: title.slice(0, 120),
    time: str(a.published_at).slice(0, 16),
    comments: Number(a.comments_total) || 0,
    video: !!(a.is_video || a.has_video),
    label: str(a.label).slice(0, 10),
    img: /^https:\/\/[\w.-]+\.qunliao\.info\//.test(str(a.thumb)) ? str(a.thumb) : "",
  };
}

const nextOk = (u) => /^https:\/\/api\.dongqiudi\.com\/app\/tabs\/iphone\/\d{1,6}\.json\?/.test(str(u));

// 一个分类的一页：next 是上一页给的“下一页”地址（只认懂球帝分类接口的）。/ One page of a tab: next is the next-page
// address from the previous page (only Dongqiudi's tab interface is accepted).
export async function list(ctx, { tab, next = "", fresh = false } = {}) {
  useSettings(ctx);
  tab = str(tab);
  if (!/^\d{1,6}$/.test(tab)) throw fail("分类不对", 400);
  if (next && !nextOk(next)) throw fail("下一页地址不对", 400);
  const load = async () => {
    const d = await get(ctx, next || API + "/app/tabs/iphone/" + tab + ".json?mark=gif&version=576", "json");
    // 一般分类是 articles 一个列表；“热门”按天分组：contents: [{day, articles}]。/ Most tabs give one articles list;
    // "热门" groups by day: contents: [{day, articles}].
    const groups = Array.isArray(d?.contents) ? d.contents.filter((g) => g && Array.isArray(g.articles)) : [];
    if (!d || (!Array.isArray(d.articles) && !groups.length)) throw fail(STRUCT);
    const all = Array.isArray(d.articles) ? d.articles : groups.flatMap((g) => g.articles);
    const seen = new Set();
    const items = all.map(row).filter((b) => b && !seen.has(b.id) && seen.add(b.id));
    return { items, next: nextOk(d.next) ? str(d.next) : "" };
  };
  return next ? { ...(await load()), at: Date.now() } : cached(ctx, "tab" + tab, CFG.listTtl * 60e3, fresh, load);
}

/* ---- 文章 / Articles ---- */

async function fetchArticle(ctx, id) {
  const st = pageState(await get(ctx, M + "/article/" + id + ".html"));
  const a = st?.articleContent?.[id];
  if (!a || typeof a !== "object") throw fail("文章不存在或页面结构变了", 404);
  let blocks = htmlBlocks(str(a.body));
  if (a.is_video) blocks = [...(a.thumb ? [{ i: str(a.thumb) }] : []), { t: "[视频，请在懂球帝 App 观看]" }, ...blocks];
  return {
    id,
    title: str(a.title) || "懂球帝文章",
    author: str(a.writer),
    time: str(a.time),
    zone: "懂球帝",
    replies: Number(a.comments_total) || 0,
    blocks,
  };
}

// 宿主上的文章缓存：files 里 p_<id>.epub，kv "posts" 记时间和大小。超过半小时、超出条数或大小上限（最久没用的先删）
// 的都删掉；设备没取走的 blob 一小时后删。/ Host article cache: p_<id>.epub in files with times and sizes in kv
// "posts". Articles past half an hour or beyond the count or size cap (least recently used first) go; uncollected
// blobs go after an hour.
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
    if (e.code === 404) throw e;
    // 偶尔一次连不上就再试一次。/ Try once more after an occasional failed fetch.
    await sleep(1500);
    d = await fetchArticle(ctx, id);
  }
  const chars = d.blocks.reduce((n, b) => n + (b.t ? b.t.length : 0), 0);
  if (d.blocks.length && d.blocks.every((b) => b.t) && chars <= TEXT_MAX) {
    const json = JSON.stringify({ title: d.title, author: d.author, time: d.time, body: d.blocks.map((b) => b.t) });
    await ctx.files.write("t_" + id + ".json", json);
    const posts = (await ctx.kv.get("posts")) || {};
    posts[id] = { t: Date.now(), used: Date.now(), size: json.length, title: d.title, text: true };
    await ctx.kv.set("posts", posts);
    await sweep(ctx);
    return;
  }
  const { epub, images } = await buildPost(ctx, d, { maxImages: CFG.maxImages, get: (url) => get(ctx, imageUrl(url), "bytes") });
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
  if (!/^\d{3,12}$/.test(id)) throw fail("文章编号不对", 400);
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

// 评论（文字）：第一页最多 50 条，按懂球帝给的顺序；用户名从同一次回复里的用户表查。缓存几分钟。/ Comments (text):
// at most 50 from the first page in Dongqiudi's order, with user names looked up in the same reply's user list.
// Cached for a few minutes.
export async function comments(ctx, { id } = {}) {
  useSettings(ctx);
  id = str(id);
  if (!/^\d{3,12}$/.test(id)) throw fail("文章编号不对", 400);
  await sweep(ctx);
  const cms = (await ctx.kv.get("cms")) || {};
  if (!cms[id]) {
    cms[id] = Date.now();
    await ctx.kv.set("cms", cms);
  }
  return cached(ctx, "cm" + id, CFG.listTtl * 60e3, false, async () => {
    const r = await get(ctx, API + "/v2/article/" + id + "/comment", "json");
    const d = r && r.data;
    if (!d || !Array.isArray(d.comment_list)) throw fail(STRUCT);
    const names = new Map((Array.isArray(d.user_list) ? d.user_list : []).map((u) => [str(u.id), str(u.username)]));
    const list = d.comment_list.slice(0, COMMENTS_MAX).map((c) => ({
      u: names.get(str(c.user_id)) || "懂球帝用户",
      n: Number(c.up) || 0,
      t: str(c.created_at).slice(5, 16),
      c: htmlBlocks(str(c.content), false).map((b) => b.t).join("\n").slice(0, 1000),
    })).filter((c) => c.c);
    return { total: Number(d.comment_total) || list.length, list };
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

// 列表左边的封面：铺满裁成 300×400 灰度基准 JPEG，尽力而为。设备存好后调 thumbDone 删掉；一天没取走的下次清掉。
// The cover on the left of list entries: fill-cropped to a 300x400 gray baseline JPEG, best effort. thumbDone removes
// it once the device saved it; copies left for a day are cleared on a later call.
export async function thumb(ctx, { id, url } = {}) {
  id = str(id);
  const thumbs = (await ctx.kv.get("thumbs")) || {};
  for (const [k, v] of Object.entries(thumbs)) {
    if (Date.now() - (v.t || 0) > 86400e3) {
      await ctx.blob.remove(v.blob).catch(() => {});
      delete thumbs[k];
    }
  }
  if (!/^\d{3,12}$/.test(id) || !/^https:\/\/[\w.-]+\.qunliao\.info\//.test(str(url))) {
    await ctx.kv.set("thumbs", thumbs);
    return { blob: null, why: "没有图" };
  }
  let jpg;
  try {
    jpg = await ctx.image.gray(await get(ctx, str(url), "bytes"), { width: 300, height: 400, fit: "cover", quality: 80 });
  } catch (e) {
    await ctx.kv.set("thumbs", thumbs);
    return { blob: null, why: String((e && e.message) || e).slice(0, 80) };
  }
  const blob = await ctx.blob.put(jpg, "image/jpeg");
  if (thumbs[id] && thumbs[id].blob.$blob !== blob.$blob) await ctx.blob.remove(thumbs[id].blob).catch(() => {});
  thumbs[id] = { blob, t: Date.now() };
  await ctx.kv.set("thumbs", thumbs);
  return { blob };
}

/* ---- 一批缩略图 / Thumbnail batches ---- */

// 一批缩略图（最多 8 张，三路同时取、转灰度）打成一个 zip，条目名 <id>.jpg；设备用 remote.unpack 一次存进打包缓存，
// 不再每张来回三趟（thumb、下载、thumbDone）。包是十分钟的短期 blob，宿主到期自己删，不用设备再来说一声；没取到的
// 放在 missing 里。老固件没有 remote.unpack，照旧一张张调 thumb。
// A batch of thumbnails (at most 8, three fetched and grayed at a time) packed as one zip with entries named
// <id>.jpg; the device stores them in its pack cache in one go with remote.unpack instead of three round trips each
// (thumb, download, thumbDone). The zip is a ten-minute blob the host deletes by itself, with no call back from the
// device; those not fetched go in missing. Older firmware lacks remote.unpack and still calls thumb one by one.
export async function thumbs(ctx, { items = [] } = {}) {
  const list = (Array.isArray(items) ? items : []).slice(0, 8);
  const st = null;
  const files = [];
  const missing = [];
  let next = 0;
  async function worker() {
    while (next < list.length) {
      const it = list[next++] || {};
      const id = String(it.id ?? "");
      try {
        const jpg = /^[\w.-]{1,60}$/.test(id) ? await thumbJpg(ctx, it, st) : null;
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

// 一张缩略图的灰度 JPEG；这条没有图时给 null，取不到抛错。/ One thumbnail as a gray JPEG; null when the item has no
// picture, an error when it cannot be fetched.
async function thumbJpg(ctx, it, st) {
  if (!/^\d{3,12}$/.test(str(it.id)) || !/^https:\/\/[\w.-]+\.qunliao\.info\//.test(str(it.url))) return null;
  return ctx.image.gray(await get(ctx, str(it.url), "bytes"), { width: 300, height: 400, fit: "cover", quality: 80 });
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
      { type: "text", muted: true, text: "懂球帝是按需取的：设备点开什么，宿主才去取什么，不会定时拉，也不用浏览器。下面是宿主上的短时缓存，过期和超出上限的自动删。" },
      { type: "row", text: "缓存的文章", sub: ids.length + " 篇，" + mb.toFixed(1) + " MB（最多 " + CFG.keepPosts + " 篇、" + CFG.keepMB + " MB，" + CFG.postTtl + " 分钟后过期）" },
      { type: "button", text: "清空缓存", fn: "clearCache", confirm: "清空宿主上懂球帝的缓存？设备上的不受影响。" },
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
