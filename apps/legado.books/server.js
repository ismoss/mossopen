// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 阅读（宿主部分）：用户导入 Legado 格式的书源（宿主面板粘贴、填网址订阅、手机扫码上传），设备上搜书、看详情、整本下载成
// TXT 放进书库、追更。规则引擎在 engine/（照书源格式说明自己实现），书源里的 JS 在 QuickJS 隔离环境里跑（engine/sandbox.js），
// 碰不到宿主的文件、网络功能和 ctx；书源的请求一律不许访问局域网和本机地址。
// Legado (host half): the user imports Legado-format book sources (pasted on the host panel, subscribed by URL or
// uploaded from a phone); the device searches, shows details, downloads whole books as TXT into the library and follows
// updates. The rule engine is in engine/ (written from the format description); source JS runs in a QuickJS sandbox
// (engine/sandbox.js) with no access to the host's files, networking or ctx, and no source request may reach the LAN or
// the host itself.

import { createHash } from "node:crypto";
import { ready, reason, SourceRuntime } from "./engine/book.js";
import { Blocked, request } from "./engine/net.js";
import { mergeSources, parseSources } from "./engine/source.js";
import { Fail } from "./engine/text.js";
import { buildRequest } from "./engine/url.js";

// 多语言：给人看的文字用 tr(ctx, "中文", {占位})。/ Multilingual: text for people goes through tr(ctx, "Chinese", {…}).
const tr = (ctx, s, a) => (ctx.t ? ctx.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);

const hash = (s) => createHash("sha1").update(String(s)).digest("hex").slice(0, 16);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

/* ---- 设置 / Settings ---- */

function conf(ctx) {
  const s = ctx.settings() || {};
  const num = (v, d, lo, hi) => Math.min(hi, Math.max(lo, Number.isFinite(+v) && v !== "" && v != null ? +v : d));
  return {
    gapMs: num(s.gapMs, 0, 0, 10000),
    parallel: num(s.parallel, 6, 1, 16),
    threads: num(s.threads, 8, 1, 16),
    timeoutMs: num(s.timeoutSec, 15, 3, 60) * 1000,
    sourceMs: num(s.searchSec, 30, 5, 120) * 1000,
  };
}

/* ---- 书源列表 / The source list ---- */

let sourcesMem = null;

async function loadSources(ctx) {
  if (sourcesMem) return sourcesMem;
  try {
    sourcesMem = JSON.parse((await ctx.files.read("sources.json")).toString("utf8"));
  } catch {
    sourcesMem = [];
  }
  return sourcesMem;
}

async function saveSources(ctx, list) {
  sourcesMem = list;
  await ctx.files.write("sources.json", JSON.stringify(list));
}

// 测试用：清掉内存里的。/ For tests: drop what is held in memory.
export function _reset() {
  sourcesMem = null;
  storeMem = null;
  searches.clear();
  details.clear();
  progress.clear();
  updateState = null;
}

async function findSource(ctx, url) {
  return (await loadSources(ctx)).find((e) => e.source.bookSourceUrl === url);
}

const ISSUES = (ctx) => ({
  noSearch: tr(ctx, "没有搜索规则"),
  noToc: tr(ctx, "没有目录规则"),
  noContent: tr(ctx, "没有正文规则"),
  searchWebView: tr(ctx, "搜索要 WebView"),
  webView: tr(ctx, "有的网页要 WebView 打开"),
  webJs: tr(ctx, "用了 @webjs"),
  browser: tr(ctx, "要打开浏览器或输验证码"),
  font: tr(ctx, "用了字体反爬"),
  javaClass: tr(ctx, "JS 里用了 Java 类"),
  chinese: tr(ctx, "简繁转换不做"),
  login: tr(ctx, "要登录的内容取不到"),
});
const SKIPS = (ctx) => ({ notText: tr(ctx, "不是文字书源"), noUrl: tr(ctx, "没有书源网址"), notObject: tr(ctx, "不是书源") });

const issueText = (ctx, codes) => (codes || []).map((c) => ISSUES(ctx)[c] || c).join(tr(ctx, "；"));

// 引擎里的“做不了”说成人话。/ The engine's "unsupported" in words.
// 引擎报的错按 code 换成当前语言。/ Engine errors worded in the current language by code.
const FAILS = (ctx, a) => ({
  http: tr(ctx, "网页打不开（{code}）", a),
  emptyToc: tr(ctx, "目录是空的"),
  emptyText: tr(ctx, "正文是空的"),
  scheme: tr(ctx, "只能访问 http 和 https 网址：{u}", a),
  private: tr(ctx, "书源不许访问局域网和本机地址：{h}", a),
  dns: tr(ctx, "找不到网站 {h}", a),
  timeout: tr(ctx, "网站 {h} 超过 {s} 秒没回应", a),
  connect: tr(ctx, "连不上 {h}（{e}）", a),
  redirects: tr(ctx, "网址跳转太多次"),
  tooBig: tr(ctx, "网页太大（超过 12 MB）：{h}", a),
  jsTime: tr(ctx, "书源的 JS 跑太久（超过 {s} 秒），停掉了", a),
  jsMemory: tr(ctx, "书源的 JS 用的内存太多，停掉了"),
  cancelled: tr(ctx, "已取消下载"),
  js: tr(ctx, "书源的 JS 出错：{e}", a),
});

function why(ctx, e) {
  const r = reason(e);
  if (e && e.code && e.zh) return FAILS(ctx, e.args)[e.code] || r.message;
  if (!r.unsupported) return r.message;
  const w = r.unsupported;
  if (w === "webView") return tr(ctx, "这个书源要用 WebView 打开网页，本应用不支持");
  if (w === "@webjs") return tr(ctx, "这个书源用了 @webjs，本应用不支持");
  if (/^(Packages|JavaImporter|Java)$/.test(w)) return tr(ctx, "这个书源的 JS 用了 Java 类（{what}），本应用不支持", { what: w });
  return tr(ctx, "这个书源用了 {what}，本应用不支持", { what: w });
}

async function importRaw(ctx, raws) {
  const list = await loadSources(ctx);
  const r = mergeSources(list, raws);
  await saveSources(ctx, r.list);
  const skipped = Object.entries(r.skipped).map(([k, n]) => (SKIPS(ctx)[k] || k) + " " + n).join(tr(ctx, "，"));
  const bad = r.list.filter((e) => e.status === "bad").length;
  let msg = tr(ctx, "新增 {a} 个书源，更新 {u} 个", { a: r.added, u: r.updated });
  if (skipped) msg += tr(ctx, "；跳过：{s}", { s: skipped });
  if (bad) msg += tr(ctx, "；现在有 {n} 个用不了（见列表里的原因）", { n: bad });
  ctx.log && ctx.log(msg);
  return { message: msg, added: r.added, updated: r.updated };
}

// 从网址拉书源（也走局域网拦截）。/ Fetch sources from a URL (behind the LAN block too).
async function fetchSourcesText(ctx, url) {
  const r = await request({ url: String(url).trim(), timeoutMs: 30000 }, { ctx, key: "import", rate: { gap: 0 } });
  if (r.status >= 400) throw new Error(tr(ctx, "网址打不开（{code}）", { code: r.status }));
  return r.body;
}

/* ---- 书源运行时的小存储（Cookie、cache、变量）/ Small per-source stores (cookies, cache, variables) ---- */

let storeMem = null;

async function stores(ctx) {
  if (!storeMem) storeMem = (await ctx.kv.get("stores")) || {};
  return storeMem;
}

async function runtime(ctx, entry, vars) {
  const all = await stores(ctx);
  const key = entry.source.bookSourceUrl;
  const store = (all[key] = all[key] || {});
  const c = conf(ctx);
  await ready();
  return new SourceRuntime(ctx, entry.source, { gapMs: c.gapMs, timeoutMs: c.timeoutMs, store, vars });
}

async function flushStores(ctx, rts) {
  let dirty = false;
  for (const rt of rts) {
    rt.flush();
    if (rt.store.dirty) {
      dirty = true;
      rt.store.dirty = false;
    }
  }
  if (!dirty) return;
  const all = await stores(ctx);
  // 太大就丢掉 cache。/ Drop caches when it grows too big.
  if (JSON.stringify(all).length > 2e6) for (const v of Object.values(all)) delete v.cache;
  await ctx.kv.set("stores", all);
}

const withTimeout = (p, ms, msg) => Promise.race([p, sleep(ms).then(() => Promise.reject(new Error(msg)))]);

/* ---- 搜索 / Search ---- */

const searches = new Map(); // 任务号 → 任务 / job id → job

function mergeHit(job, h, entry) {
  const nk = h.name.replace(/\s+/g, "");
  let item = job.byName.get(nk + "\u0001" + h.author) || (!h.author ? job.byName.get(nk + "\u0001*") : null);
  if (!item) {
    const auth = h.author || "";
    item = { name: h.name, author: auth, kind: h.kind, intro: h.intro, lastChapter: h.lastChapter, wordCount: h.wordCount, srcs: [] };
    job.items.push(item);
    job.byName.set(nk + "\u0001" + auth, item);
    if (!job.byName.has(nk + "\u0001*")) job.byName.set(nk + "\u0001*", item);
  }
  for (const k of ["kind", "intro", "lastChapter", "wordCount"]) if (!item[k] && h[k]) item[k] = h[k];
  if (item.srcs.length < 30 && !item.srcs.some((s) => s.sid === entry.source.bookSourceUrl)) {
    item.srcs.push({ sid: entry.source.bookSourceUrl, sname: entry.source.bookSourceName, bookUrl: h.bookUrl, coverUrl: h.coverUrl || "", lastChapter: h.lastChapter || "" });
  }
}

async function runSearch(ctx, job, list) {
  const c = conf(ctx);
  let i = 0;
  const rts = [];
  const worker = async () => {
    while (i < list.length && !job.stopped) {
      const entry = list[i++];
      const rt = await runtime(ctx, entry);
      rts.push(rt);
      try {
        const hits = await withTimeout(rt.search(job.q, 1), c.sourceMs, tr(ctx, "超过 {s} 秒没搜完", { s: c.sourceMs / 1000 }));
        for (const h of hits) mergeHit(job, h, entry);
      } catch (e) {
        job.errors.push({ name: entry.source.bookSourceName, sid: entry.source.bookSourceUrl, why: why(ctx, e) });
      }
      job.finished++;
    }
  };
  await Promise.all(Array.from({ length: Math.min(c.parallel, list.length) }, worker));
  job.done = true;
  await flushStores(ctx, rts);
  ctx.log && ctx.log(tr(ctx, "搜“{q}”：{n} 个书源，找到 {b} 本，{e} 个出错", { q: job.q, n: list.length, b: job.items.length, e: job.errors.length }));
}

function rank(job) {
  const q = job.q.replace(/\s+/g, "");
  const score = (it) => {
    const n = it.name.replace(/\s+/g, "");
    return (n === q || it.author === job.q ? 0 : n.includes(q) ? 1 : 2) * 1000 - it.srcs.length;
  };
  return job.items.slice().sort((a, b) => score(a) - score(b));
}

export async function searchStart(ctx, { q, sids } = {}) {
  q = String(q || "").trim().slice(0, 60);
  if (!q) throw new Error(tr(ctx, "没写要搜什么"));
  let list = (await loadSources(ctx)).filter((e) => e.source.enabled && e.status !== "bad");
  if (Array.isArray(sids) && sids.length) list = list.filter((e) => sids.includes(e.source.bookSourceUrl));
  if (!list.length) throw new Error(tr(ctx, "还没有能用的书源。请先在宿主面板 › 应用 › 阅读 › 面板里导入书源，或在“书源”页用手机上传"));
  for (const [k, j] of searches) if (j.t < Date.now() - 15 * 60e3) searches.delete(k);
  const id = hash(q + Date.now() + Math.random());
  const job = { id, q, t: Date.now(), total: list.length, finished: 0, items: [], byName: new Map(), errors: [], done: false };
  searches.set(id, job);
  ctx.background("search:" + id, () => runSearch(ctx, job, list));
  return { job: id, total: list.length };
}

export async function searchPoll(ctx, { job } = {}) {
  const j = searches.get(job);
  if (!j) throw new Error(tr(ctx, "这次搜索已经过期了，请重新搜"));
  const items = rank(j).slice(0, 60).map((it) => ({
    name: it.name,
    author: it.author,
    kind: (it.kind || "").slice(0, 40),
    intro: (it.intro || "").slice(0, 300),
    lastChapter: (it.lastChapter || "").slice(0, 60),
    wordCount: (it.wordCount || "").slice(0, 20),
    srcs: it.srcs.slice(0, 12),
    n: it.srcs.length,
  }));
  return { done: j.done, total: j.total, finished: j.finished, items, errors: j.errors.slice(0, 80) };
}

export async function searchStop(ctx, { job } = {}) {
  const j = searches.get(job);
  if (j) j.stopped = true;
  return { ok: true };
}

/* ---- 书架（宿主这边记着，追更用）/ The shelf (kept on the host for updates) ---- */

async function shelf(ctx) {
  return (await ctx.kv.get("shelf")) || {};
}

const dirOf = (b) => "books/" + hash(b.sid + "\n" + b.bookUrl);

async function removeDir(ctx, dir) {
  for (const n of await ctx.files.list()) {
    const name = String(n).replace(/\\/g, "/");
    if (name.startsWith(dir + "/")) await ctx.files.remove(name).catch(() => {});
  }
}

// 清理：不在书架上的书（只看过详情、换过源、删了的）一天后删掉它的目录和章节；没来取的整本 TXT 过期就忘掉；删掉的书源的
// Cookie 和缓存也丢掉。追更时做，下载时顺手做（最多一小时一次）。/ Cleanup: books not on the shelf (only viewed,
// switched away from, removed) lose their contents and chapters after a day; whole-book TXTs nobody fetched are forgotten
// once expired; deleted sources lose their cookies and caches. Done with updates, and along with downloads (at most
// hourly).
let sweptAt = 0;
export async function sweep(ctx, force = false) {
  if (!force && Date.now() - sweptAt < 3600e3) return { removed: 0 };
  sweptAt = Date.now();
  const sh = await shelf(ctx);
  const keep = new Set(Object.values(sh).map((b) => dirOf(b)));
  const dirs = new Map();
  for (const n of await ctx.files.list()) {
    const m = /^(books\/[0-9a-f]{16})\//.exec(String(n).replace(/\\/g, "/"));
    if (m && !keep.has(m[1])) dirs.set(m[1], true);
  }
  let removed = 0;
  for (const dir of dirs.keys()) {
    const saved = await readJson(ctx, dir + "/toc.json");
    if (saved && saved.t > Date.now() - 24 * 3600e3) continue;
    await removeDir(ctx, dir);
    removed++;
  }
  const readyMap = (await ctx.kv.get("ready")) || {};
  let changed = false;
  for (const [id, r] of Object.entries(readyMap)) {
    if (r.t < Date.now() - 24 * 3600e3) {
      await ctx.blob.remove(r.blob).catch(() => {});
      delete readyMap[id];
      changed = true;
    }
  }
  if (changed) await ctx.kv.set("ready", readyMap);
  const all = await stores(ctx);
  const urls = new Set((await loadSources(ctx)).map((e) => e.source.bookSourceUrl));
  let gone = false;
  for (const k of Object.keys(all)) {
    if (!urls.has(k)) {
      delete all[k];
      gone = true;
    }
  }
  if (gone) await ctx.kv.set("stores", all);
  return { removed };
}

async function readJson(ctx, name) {
  try {
    return JSON.parse((await ctx.files.read(name)).toString("utf8"));
  } catch {
    return null;
  }
}

/* ---- 详情 / Details ---- */

const details = new Map(); // 键 → {state, info, error, t} / key → {state, info, error, t}

async function runDetail(ctx, key, b) {
  const st = details.get(key);
  const entry = await findSource(ctx, b.sid);
  if (!entry) {
    Object.assign(st, { state: "failed", error: tr(ctx, "书源已经删掉了") });
    return;
  }
  const rt = await runtime(ctx, entry);
  try {
    const info = await rt.bookInfo({ name: b.name, author: b.author, bookUrl: b.bookUrl, origin: b.sid, coverUrl: b.coverUrl });
    const toc = await rt.toc(info);
    const dir = dirOf(b);
    await ctx.files.write(dir + "/toc.json", JSON.stringify({ t: Date.now(), info, toc }));
    const chs = toc.filter((c) => !c.volume);
    Object.assign(st, {
      state: "done",
      info: {
        name: info.name, author: info.author, kind: info.kind || "", intro: (info.intro || "").slice(0, 3000), lastChapter: info.lastChapter || (chs.length ? chs[chs.length - 1].name : ""),
        wordCount: info.wordCount || "", updateTime: info.updateTime || "", chapters: chs.length, vip: chs.filter((c) => c.vip || c.pay).length, first: chs.length ? chs[0].name : "",
      },
    });
  } catch (e) {
    Object.assign(st, { state: "failed", error: why(ctx, e) });
  }
  await flushStores(ctx, [rt]);
}

export async function detail(ctx, { sid, bookUrl, name = "", author = "", coverUrl = "", fresh = false } = {}) {
  if (!sid || !bookUrl) throw new Error(tr(ctx, "缺少书源或书的网址"));
  const key = hash(sid + "\n" + bookUrl);
  let st = details.get(key);
  if (st && (fresh || (st.state !== "working" && st.t < Date.now() - 30 * 60e3))) st = null;
  if (!st) {
    st = { state: "working", t: Date.now() };
    details.set(key, st);
    if (details.size > 100) details.delete(details.keys().next().value);
    ctx.background("detail:" + key, () => runDetail(ctx, key, { sid, bookUrl, name, author, coverUrl }));
  }
  return { state: st.state, info: st.info, error: st.error };
}

/* ---- 下载 / Downloading ---- */

const progress = new Map(); // 书号 → {done, total, failed, title} / book id → progress

// 书的 TXT：书名、作者，每章章名单独一行（阅读页按它分章），正文每段前空两格。/ The book's TXT: title and author,
// each chapter title on its own line (the reader splits chapters on it), paragraphs indented.
async function buildTxt(ctx, b, toc, dir, missing) {
  const parts = [b.name + "\n" + tr(ctx, "作者：{a}", { a: b.author || "—" }) + "\n"];
  let got = 0, count = 0;
  for (const c of toc) {
    if (c.volume) {
      parts.push("\n" + c.name + "\n");
      continue;
    }
    count++;
    let body = null;
    try {
      body = (await ctx.files.read(dir + "/" + hash(c.url) + ".txt")).toString("utf8");
    } catch {}
    if (body !== null) got++;
    const text = body !== null ? body.split("\n").map((l) => "　　" + l).join("\n") : tr(ctx, "（这一章没下载到：{why}）", { why: missing[c.url] || tr(ctx, "还没下载") });
    parts.push("\n" + c.name + "\n\n" + text + "\n");
  }
  if (got < count) parts.push("\n" + tr(ctx, "（还有 {n} 章没下载到，以后“下载更新”会再试。）", { n: count - got }) + "\n");
  return { buf: Buffer.from(parts.join(""), "utf8"), got, count };
}

async function fetchChapters(ctx, rt, b, toc, dir, st, missing, { stopAfterFails = 8, threads = conf(ctx).threads } = {}) {
  const have = new Set();
  for (const n of await ctx.files.list()) {
    const name = String(n).replace(/\\/g, "/");
    if (name.startsWith(dir + "/") && name.endsWith(".txt")) have.add(name.slice(dir.length + 1, -4));
  }
  const chs = toc.filter((c) => !c.volume);
  st.total = chs.length;
  st.done = chs.filter((c) => have.has(hash(c.url))).length;
  // 几个线程同时下（同 Legado 的缓存线程数）；书源写了 concurrentRate 的照它限速。/ Several threads at once (like Legado's
  // cache threads); sources with a concurrentRate are limited by it.
  const todo = [];
  toc.forEach((c, i) => {
    if (!c.volume && !have.has(hash(c.url))) todo.push(i);
  });
  let fails = 0, stop = null, next = 0;
  const worker = async () => {
    const me = rt.fork();
    while (next < todo.length && !stop && !st.stopped) {
      const i = todo[next++];
      const c = toc[i];
      const after = toc.slice(i + 1).find((x) => !x.volume);
      try {
        const r = await me.content(b, { ...c, index: i }, after ? after.url : "");
        await ctx.files.write(dir + "/" + hash(c.url) + ".txt", r.text);
        st.done++;
        fails = 0;
      } catch (e) {
        missing[c.url] = why(ctx, e);
        st.failed = (st.failed || 0) + 1;
        if (reason(e).unsupported || e instanceof Blocked) stop = stop || e;
        else if (++fails >= stopAfterFails) stop = stop || new Error(tr(ctx, "连着 {n} 章取不到，先停下：{why}", { n: fails, why: missing[c.url] }));
      }
      st.beat = Date.now();
    }
  };
  await Promise.all(Array.from({ length: Math.max(1, Math.min(threads, todo.length)) }, worker));
  if (stop) throw stop;
}

async function downloadBook(ctx, id, fresh) {
  const sh = await shelf(ctx);
  const b = sh[id];
  const st = progress.get(id);
  const entry = await findSource(ctx, b.sid);
  if (!entry) throw new Error(tr(ctx, "书源已经删掉了，请换源"));
  const rt = await runtime(ctx, entry, b.vars || {});
  const dir = dirOf(b);
  const missing = {};
  try {
    let saved = await readJson(ctx, dir + "/toc.json");
    if (!saved || fresh || saved.t < Date.now() - 10 * 60e3) {
      const info = saved && saved.info && saved.info.tocUrl ? saved.info : await rt.bookInfo({ name: b.name, author: b.author, bookUrl: b.bookUrl, origin: b.sid });
      const toc = await rt.toc(info);
      saved = { t: Date.now(), info, toc };
      await ctx.files.write(dir + "/toc.json", JSON.stringify(saved));
    }
    const { info, toc } = saved;
    st.title = b.name;
    if (info.coverUrl && !b.coverUrl) b.coverUrl = info.coverUrl;
    ctx.log && ctx.log(tr(ctx, "《{t}》开始下载：{n} 章", { t: b.name, n: toc.filter((c) => !c.volume).length }));
    let err = null;
    try {
      await fetchChapters(ctx, rt, info, toc, dir, st, missing);
    } catch (e) {
      err = e;
    }
    // 取消了：不做 TXT，下好的章留着，下次接着下。/ Cancelled: no TXT; fetched chapters stay for next time.
    if (st.stopped) throw new Fail("cancelled", "已取消下载");
    const txt = await buildTxt(ctx, b, toc, dir, missing);
    if (!txt.got) throw err || new Error(tr(ctx, "一章都没取到"));
    // 设备取走就删（release）；没来取的一天后宿主自动删。/ Removed once the device has it (release); the host drops
    // it by itself after a day if nobody comes.
    const blob = await ctx.blob.put(txt.buf, "text/plain; charset=utf-8", { ttl: 86400 });
    const readyMap = (await ctx.kv.get("ready")) || {};
    if (readyMap[id] && readyMap[id].blob && readyMap[id].blob.$blob !== blob.$blob) await ctx.blob.remove(readyMap[id].blob).catch(() => {});
    readyMap[id] = { blob, title: b.name, chapters: txt.count, got: txt.got, t: Date.now(), note: err ? why(ctx, err) : "" };
    await ctx.kv.set("ready", readyMap);
    const sh2 = await shelf(ctx);
    if (sh2[id]) {
      sh2[id].chapters = txt.count;
      sh2[id].remote = Math.max(sh2[id].remote || 0, txt.count);
      sh2[id].vars = rt.vars.all();
      sh2[id].coverUrl = b.coverUrl || sh2[id].coverUrl || "";
      sh2[id].checked = Date.now();
      await ctx.kv.set("shelf", sh2);
    }
    ctx.log && ctx.log(tr(ctx, "《{t}》下完了：{g}/{n} 章", { t: b.name, g: txt.got, n: txt.count }));
  } finally {
    await flushStores(ctx, [rt]);
  }
}

export async function download(ctx, { id, sid, bookUrl, name, author, coverUrl, fresh = false } = {}) {
  if (!id) throw new Error(tr(ctx, "缺少书号"));
  const sh = await shelf(ctx);
  if (sid && bookUrl) {
    const old = sh[id];
    const moved = old && (old.sid !== sid || old.bookUrl !== bookUrl);
    sh[id] = { ...(old || {}), id, sid, bookUrl, name: name || (old && old.name) || "", author: author || (old && old.author) || "", coverUrl: coverUrl || (old && !moved && old.coverUrl) || "", t: Date.now() };
    if (moved) {
      delete sh[id].vars;
      await removeDir(ctx, dirOf(old));
    }
    await ctx.kv.set("shelf", sh);
    if (moved) fresh = true;
  }
  if (!sh[id]) throw new Error(tr(ctx, "书架上没有这本书"));
  const readyMap = (await ctx.kv.get("ready")) || {};
  const st = progress.get(id);
  if (st && st.state === "failed" && !fresh) {
    progress.delete(id);
    return st.cancelled ? { state: "cancelled" } : { state: "failed", error: st.error };
  }
  if (ctx.isRunning("dl:" + id)) return { state: "working", done: st ? st.done : 0, total: st ? st.total : 0 };
  // 快过期的整本 TXT 不再交出去，重新做。/ A whole-book TXT near expiry is not handed out; it is built again.
  if (readyMap[id] && readyMap[id].t < Date.now() - 23 * 3600e3) {
    delete readyMap[id];
    await ctx.kv.set("ready", readyMap);
  }
  if (readyMap[id] && !fresh) return { state: "done", ...readyMap[id] };
  sweep(ctx).catch(() => {});
  const p = { state: "working", done: 0, total: 0, t: Date.now() };
  progress.set(id, p);
  ctx.background("dl:" + id, async () => {
    try {
      await downloadBook(ctx, id, fresh);
      progress.delete(id);
    } catch (e) {
      p.state = "failed";
      p.error = why(ctx, e);
      p.cancelled = e && e.code === "cancelled";
      if (p.cancelled) return;
      ctx.warn && ctx.warn(tr(ctx, "《{t}》下载失败：{e}", { t: sh[id].name, e: p.error }));
    }
  });
  return { state: "working", done: 0, total: 0 };
}

// 取消正在下的书：下完手上这几章就停。/ Cancel a running download: it stops after the chapters in hand.
export async function cancel(ctx, { id } = {}) {
  const st = progress.get(id);
  if (st && st.state === "working") st.stopped = true;
  return { ok: true };
}

// 设备存好了：删掉宿主上那份 TXT（分章文件留着，以后追更只取新章）。/ The device has it: drop the host's TXT (chapter
// files stay so later updates fetch only new chapters).
export async function release(ctx, { id } = {}) {
  const readyMap = (await ctx.kv.get("ready")) || {};
  if (readyMap[id]) {
    await ctx.blob.remove(readyMap[id].blob).catch(() => {});
    delete readyMap[id];
    await ctx.kv.set("ready", readyMap);
  }
  return { ok: true };
}

// 从书架拿掉：宿主上的分章文件也删。/ Off the shelf: the host's chapter files go too.
export async function remove(ctx, { id } = {}) {
  await release(ctx, { id });
  const sh = await shelf(ctx);
  const b = sh[id];
  if (b) {
    await removeDir(ctx, dirOf(b));
    delete sh[id];
    await ctx.kv.set("shelf", sh);
  }
  return { ok: true };
}

/* ---- 追更 / Updates ---- */

let updateState = null;

async function runUpdates(ctx, ids, prefetch) {
  const st = updateState;
  const sh = await shelf(ctx);
  const rts = [];
  for (const id of ids) {
    const b = sh[id];
    if (!b) continue;
    const entry = await findSource(ctx, b.sid);
    if (!entry || !entry.source.enabled) continue;
    const rt = await runtime(ctx, entry, b.vars || {});
    rts.push(rt);
    try {
      const dir = dirOf(b);
      const saved = await readJson(ctx, dir + "/toc.json");
      const info = saved && saved.info ? saved.info : await rt.bookInfo({ name: b.name, author: b.author, bookUrl: b.bookUrl, origin: b.sid });
      const toc = await rt.toc(info);
      await ctx.files.write(dir + "/toc.json", JSON.stringify({ t: Date.now(), info, toc }));
      const n = toc.filter((c) => !c.volume).length;
      st.totals[id] = n;
      b.remote = n;
      b.checked = Date.now();
      // 定时追更时顺便把新章取下来，设备“下载更新”就快了。/ Scheduled checks fetch the new chapters too, so the
      // device's update download is quick.
      if (prefetch && n > (b.chapters || 0)) await fetchChapters(ctx, rt, info, toc, dir, { done: 0, total: 0 }, {}, { stopAfterFails: 3 }).catch(() => {});
    } catch (e) {
      st.errors[id] = why(ctx, e);
    }
    st.done++;
  }
  const sh2 = await shelf(ctx);
  for (const [id, n] of Object.entries(st.totals)) if (sh2[id]) Object.assign(sh2[id], { remote: n, checked: Date.now() });
  await ctx.kv.set("shelf", sh2);
  await flushStores(ctx, rts);
  st.state = "done";
}

export async function updates(ctx, { ids, poll = false } = {}) {
  if (poll) {
    if (!updateState) return { state: "idle" };
    return { state: updateState.state, done: updateState.done, total: updateState.total, totals: updateState.totals, errors: updateState.errors };
  }
  const sh = await shelf(ctx);
  ids = (Array.isArray(ids) ? ids : Object.keys(sh)).filter((id) => sh[id]);
  if (ctx.isRunning("updates")) return { state: "working", done: updateState.done, total: updateState.total };
  updateState = { state: "working", done: 0, total: ids.length, totals: {}, errors: {} };
  ctx.background("updates", () => runUpdates(ctx, ids, false));
  return { state: "working", done: 0, total: ids.length };
}

// 定时：查书架上的书有没有新章，有就先取下来。/ Scheduled: check shelf books for new chapters and fetch them.
export async function autoUpdate(ctx) {
  await sweep(ctx, true).catch(() => {});
  const sh = await shelf(ctx);
  const ids = Object.keys(sh);
  if (!ids.length) return { message: tr(ctx, "书架上没有书") };
  if (ctx.isRunning("updates")) return { message: tr(ctx, "正在查") };
  updateState = { state: "working", done: 0, total: ids.length, totals: {}, errors: {} };
  ctx.background("updates", () => runUpdates(ctx, ids, true));
  return { started: true, message: tr(ctx, "开始查 {n} 本书的更新", { n: ids.length }) };
}

/* ---- 封面 / Covers ---- */

export async function cover(ctx, { id } = {}) {
  const sh = await shelf(ctx);
  const b = sh[id];
  if (!b || !b.coverUrl) return { blob: null };
  const entry = await findSource(ctx, b.sid);
  if (!entry) return { blob: null };
  const rt = await runtime(ctx, entry);
  try {
    const req = await buildRequest(b.coverUrl, { js: (c, v) => rt.js(c, v), baseUrl: b.bookUrl, headers: await rt.headerMap() });
    const r = await request({ ...req, binary: true, timeoutMs: 15000 }, { ctx, key: b.sid, rate: rt.rate, jar: rt.jar });
    if (r.status >= 400 || !r.bytes.length) return { blob: null };
    const jpg = await ctx.image.gray(r.bytes, { width: 300, height: 400, fit: "cover", quality: 80 });
    return { blob: await ctx.blob.put(jpg, "image/jpeg", { ttl: 600 }) };
  } catch (e) {
    return { blob: null, why: why(ctx, e) };
  }
}

export async function coverDone(ctx, { blob } = {}) {
  if (blob) await ctx.blob.remove(blob).catch(() => {});
  return { ok: true };
}

/* ---- 书源（设备上看）/ Sources (for the device) ---- */

export async function sources(ctx, { group } = {}) {
  const list = await loadSources(ctx);
  const groups = new Map();
  for (const e of list) {
    for (const g of (e.source.bookSourceGroup || tr(ctx, "未分组")).split(/[,，;；]/).map((x) => x.trim()).filter(Boolean).slice(0, 1)) {
      const x = groups.get(g) || { name: g, n: 0, on: 0 };
      x.n++;
      if (e.source.enabled) x.on++;
      groups.set(g, x);
    }
  }
  const out = {
    total: list.length,
    enabled: list.filter((e) => e.source.enabled).length,
    ok: list.filter((e) => e.status === "ok").length,
    partial: list.filter((e) => e.status === "partial").length,
    bad: list.filter((e) => e.status === "bad").length,
    groups: [...groups.values()].sort((a, b) => b.n - a.n).slice(0, 60),
  };
  if (group !== undefined) {
    const inGroup = (e) => ((e.source.bookSourceGroup || tr(ctx, "未分组")).split(/[,，;；]/)[0].trim() || tr(ctx, "未分组")) === group;
    out.list = list.filter(inGroup).slice(0, 150).map((e) => ({ url: e.source.bookSourceUrl, name: e.source.bookSourceName.slice(0, 40), on: e.source.enabled, status: e.status, issues: issueText(ctx, e.issues) }));
  }
  return out;
}

export async function sourceToggle(ctx, { url, group, on } = {}) {
  const list = await loadSources(ctx);
  let n = 0;
  for (const e of list) {
    const g = (e.source.bookSourceGroup || tr(ctx, "未分组")).split(/[,，;；]/)[0].trim() || tr(ctx, "未分组");
    if ((url && e.source.bookSourceUrl === url) || (group !== undefined && !url && g === group)) {
      e.source.enabled = !!on;
      n++;
    }
  }
  await saveSources(ctx, list);
  return { changed: n };
}

// 设备上删书源：一个（url）、整组（group）或所有用不了的（bad）。/ Deleting sources on the device: one (url), a whole
// group (group) or every one that won't work (bad).
export async function sourceDelete(ctx, { url, group, bad } = {}) {
  const list = await loadSources(ctx);
  const gone = (e) => {
    if (url) return e.source.bookSourceUrl === url;
    if (bad) return e.status === "bad";
    if (group !== undefined) return ((e.source.bookSourceGroup || tr(ctx, "未分组")).split(/[,，;；]/)[0].trim() || tr(ctx, "未分组")) === group;
    return false;
  };
  const keep = list.filter((e) => !gone(e));
  await saveSources(ctx, keep);
  return { removed: list.length - keep.length };
}

// 手机上传书源：二维码里的链接。/ Uploading sources from a phone: the link in the QR code.
export async function uploadLink(ctx) {
  const u = await ctx.upload.create({
    fn: "ingest",
    minutes: 30,
    maxMB: 30,
    exts: [".json", ".txt"],
    title: tr(ctx, "导入书源"),
    // 宿主 0.4.15 起上传页有文本框和勾选框；老宿主不认这两项，页面只有选文件。/ From host 0.4.15 the upload page has a
    // text box and a checkbox; older hosts ignore both and show only the file picker.
    text: { label: tr(ctx, "书源网址（一般都用这个），也可以直接粘贴书源 JSON"), placeholder: "https://…" },
    check: { label: tr(ctx, "订阅：以后每天自动更新这个网址的书源"), value: true },
  });
  return { url: (ctx.device && ctx.device.base ? ctx.device.base : "") + u.path, expires: u.expires };
}

// 手机传来的：书源 JSON，或者一行一个的书源网址（文本框或 .txt 文件）；check 是“订阅”勾没勾。/ From a phone: source JSON,
// or source URLs one per line (from the text box or a .txt file); check is whether Subscribe was ticked.
export async function ingest(ctx, { file, check } = {}) {
  try {
    const text = (await ctx.files.read(file)).toString("utf8").replace(/^\uFEFF/, "").trim();
    const lines = text.split(/\s*\n\s*/).filter(Boolean);
    if (lines.length && lines.length <= 20 && lines.every((l) => /^https?:\/\/\S+$/i.test(l))) {
      const out = [];
      for (const url of lines) {
        try {
          out.push((await importFromUrl(ctx, { url, sub: check !== false })).message);
        } catch (e) {
          out.push(url + tr(ctx, "：") + why(ctx, e));
        }
      }
      return { message: out.join("\n") };
    }
    const r = await importRaw(ctx, parseSources(text));
    return { message: r.message };
  } finally {
    await ctx.files.remove(file).catch(() => {});
  }
}

/* ---- 订阅 / Subscriptions ---- */

async function pullSub(ctx, url) {
  const subs = (await ctx.kv.get("subs")) || [];
  const s = subs.find((x) => x.url === url);
  try {
    const r = await importRaw(ctx, parseSources(await fetchSourcesText(ctx, url)));
    if (s) Object.assign(s, { t: Date.now(), n: r.added + r.updated, error: "" });
    await ctx.kv.set("subs", subs);
    return r.message;
  } catch (e) {
    if (s) Object.assign(s, { t: Date.now(), error: e.message });
    await ctx.kv.set("subs", subs);
    throw e;
  }
}

export async function pullSubs(ctx) {
  const subs = (await ctx.kv.get("subs")) || [];
  if (!subs.length) return { message: tr(ctx, "没有订阅") };
  const msgs = [];
  for (const s of subs) {
    try {
      msgs.push(await pullSub(ctx, s.url));
    } catch (e) {
      msgs.push(s.url + "：" + e.message);
    }
  }
  return { message: msgs.join("\n") };
}

/* ---- 面板 / Panel ---- */

const STATUS = (ctx) => ({ ok: tr(ctx, "能用"), partial: tr(ctx, "部分功能做不了"), bad: tr(ctx, "用不了") });

export async function panel(ctx) {
  const list = await loadSources(ctx);
  const subs = (await ctx.kv.get("subs")) || [];
  const filter = (await ctx.kv.get("panelFilter")) || "";
  const note = await ctx.kv.get("panelNote");
  const counts = { ok: 0, partial: 0, bad: 0 };
  for (const e of list) counts[e.status]++;
  const blocks = [
    { type: "notice", text: tr(ctx, "书源是别人写的规则和脚本，只导入你信得过的。书源里的 JS 在隔离环境里运行，碰不到宿主上的文件、别的应用的数据和登录信息，也不许访问局域网和宿主本机；但它能访问任何网站，用的是这个书源自己的 Cookie。") },
    { type: "section", text: tr(ctx, "导入书源") },
    ...(note && note.where !== "test" && Date.now() - note.t < 10 * 60e3 ? [{ type: "notice", text: (note.ok ? "✓ " : "✗ ") + note.message }] : []),
    { type: "input", key: "url", label: tr(ctx, "书源网址（别人分享的书源链接，一般都用这个）"), placeholder: "https://…/shuyuan.json" },
    { type: "toggle", key: "sub", label: tr(ctx, "订阅：以后每天自动更新这个网址的书源"), value: true },
    { type: "button", text: tr(ctx, "从网址导入"), primary: true, fn: "importUrl" },
    { type: "section", text: tr(ctx, "或者粘贴书源 JSON") },
    { type: "input", key: "json", label: tr(ctx, "书源 JSON（一个或一组）"), multiline: true, placeholder: '[{"bookSourceUrl": "…", "bookSourceName": "…", …}]' },
    { type: "button", text: tr(ctx, "导入粘贴的内容"), fn: "importText" },
    { type: "text", muted: true, text: tr(ctx, "也可以在设备上打开“阅读 › 书源 › 手机上传”，用手机扫码传 JSON 文件。只收文字书源；音频、漫画、视频、文件类书源会跳过。") },
  ];
  if (subs.length) {
    blocks.push({ type: "section", text: tr(ctx, "订阅（{n}）", { n: subs.length }) });
    for (const s of subs) {
      blocks.push({
        type: "row",
        text: s.url,
        sub: s.error ? tr(ctx, "上次失败：{e}", { e: s.error }) : s.t ? tr(ctx, "上次更新 {t}，{n} 个书源", { t: new Date(s.t).toLocaleString(), n: s.n || 0 }) : "",
        buttons: [
          { text: tr(ctx, "更新"), fn: "pullSubOne", args: { url: s.url } },
          { text: tr(ctx, "取消订阅"), danger: true, fn: "removeSub", args: { url: s.url } },
        ],
      });
    }
  }
  blocks.push({ type: "section", text: tr(ctx, "书源（{n} 个：能用 {ok}，部分功能做不了 {p}，用不了 {b}）", { n: list.length, ok: counts.ok, p: counts.partial, b: counts.bad }) });
  if (counts.bad) blocks.push({ type: "button", text: tr(ctx, "删掉用不了的 {n} 个", { n: counts.bad }), danger: true, fn: "removeBad", confirm: tr(ctx, "删掉所有用不了的书源？") });
  blocks.push({ type: "input", key: "filter", label: tr(ctx, "找书源（名字、网址或分组）"), value: filter });
  blocks.push({ type: "input", key: "q", label: tr(ctx, "测试用的书名或作者（不填就用书源自带的测试词）"), value: (await ctx.kv.get("panelQ")) || "" });
  if (note && note.where === "test" && Date.now() - note.t < 10 * 60e3) blocks.push({ type: "notice", text: (note.ok ? "✓ " : "✗ ") + note.message });
  blocks.push({ type: "buttons", items: [{ text: tr(ctx, "找"), fn: "setFilter" }, { text: tr(ctx, "全部列出"), fn: "setFilter", args: { all: true } }] });
  const f = filter.toLowerCase();
  const shown = list.filter((e) => !f || [e.source.bookSourceName, e.source.bookSourceUrl, e.source.bookSourceGroup].some((x) => String(x || "").toLowerCase().includes(f)));
  for (const e of shown.slice(0, 80)) {
    const s = e.source;
    blocks.push({
      type: "row",
      text: s.bookSourceName + (s.enabled ? "" : tr(ctx, "（停用）")),
      sub: [s.bookSourceUrl, s.bookSourceGroup, issueText(ctx, e.issues)].filter(Boolean).join(" · "),
      value: STATUS(ctx)[e.status],
      buttons: [
        { text: s.enabled ? tr(ctx, "停用") : tr(ctx, "启用"), fn: "toggleSource", args: { url: s.bookSourceUrl, on: !s.enabled } },
        { text: tr(ctx, "测试"), fn: "testSource", args: { url: s.bookSourceUrl } },
        { text: tr(ctx, "删除"), danger: true, fn: "removeSource", args: { url: s.bookSourceUrl }, confirm: tr(ctx, "删除书源“{n}”？", { n: s.bookSourceName }) },
      ],
    });
  }
  if (shown.length > 80) blocks.push({ type: "text", muted: true, text: tr(ctx, "只列出前 80 个，共 {n} 个。用上面的“找书源”缩小范围。", { n: shown.length }) });
  return { blocks };
}

// 导入的结果也记下来，显示在面板“导入书源”那一节里（面板顶上那行字容易看不到）。/ The import result is also kept
// and shown in the panel's import section (the line at the top of the panel is easy to miss).
async function noted(ctx, fn, where = "import") {
  let message, ok = true;
  try {
    message = (await fn()).message;
  } catch (e) {
    message = why(ctx, e);
    ok = false;
  }
  await ctx.kv.set("panelNote", { message, ok, where, t: Date.now() });
  if (!ok) throw new Error(message);
  return { message };
}

export async function importText(ctx, { values = {} } = {}) {
  const text = String(values.json || "").trim();
  // 粘进来的是网址：照网址导入（不订阅）。/ A pasted URL: import from it (no subscription).
  if (/^https?:\/\/\S+$/i.test(text)) return importUrl(ctx, { values: { url: text, sub: false } });
  return noted(ctx, async () => importRaw(ctx, parseSources(text)));
}

export async function importUrl(ctx, { values = {} } = {}) {
  return noted(ctx, () => importFromUrl(ctx, values));
}

async function importFromUrl(ctx, values) {
  const url = String(values.url || "").trim();
  if (!/^https?:\/\//i.test(url)) throw new Error(tr(ctx, "请填 http 或 https 网址"));
  const r = await importRaw(ctx, parseSources(await fetchSourcesText(ctx, url)));
  if (values.sub !== false && values.sub !== "false") {
    const subs = (await ctx.kv.get("subs")) || [];
    if (!subs.some((s) => s.url === url)) subs.push({ url, t: Date.now(), n: r.added + r.updated, error: "" });
    await ctx.kv.set("subs", subs);
  }
  return { message: r.message };
}

export async function pullSubOne(ctx, { url } = {}) {
  return { message: await pullSub(ctx, url) };
}

export async function removeSub(ctx, { url } = {}) {
  await ctx.kv.set("subs", ((await ctx.kv.get("subs")) || []).filter((s) => s.url !== url));
  return { message: tr(ctx, "已取消订阅（导入的书源还在）") };
}

export async function setFilter(ctx, { values = {}, all = false } = {}) {
  await ctx.kv.set("panelFilter", all ? "" : String(values.filter || "").trim().slice(0, 100));
  await ctx.kv.set("panelQ", String(values.q || "").trim().slice(0, 60));
  return {};
}

export async function toggleSource(ctx, { url, on } = {}) {
  await sourceToggle(ctx, { url, on });
  return { message: on ? tr(ctx, "已启用") : tr(ctx, "已停用") };
}

export async function removeSource(ctx, { url } = {}) {
  await saveSources(ctx, (await loadSources(ctx)).filter((e) => e.source.bookSourceUrl !== url));
  return { message: tr(ctx, "已删除") };
}

export async function removeBad(ctx) {
  const list = await loadSources(ctx);
  const keep = list.filter((e) => e.status !== "bad");
  await saveSources(ctx, keep);
  return { message: tr(ctx, "删掉了 {n} 个", { n: list.length - keep.length }) };
}

// 面板上测一个书源：搜一下，取第一本的目录和第一章。/ Test one source on the panel: search, then the first book's
// contents and first chapter.
export async function testSource(ctx, { url, values = {} } = {}) {
  return noted(ctx, () => runTest(ctx, url, values), "test");
}

// 搜一下、取第一本的目录和第一章；三步一共不超过 50 秒（宿主给面板函数 60 秒）。/ Search, then the first book's contents
// and first chapter; at most 50 seconds for all three (the host gives panel functions 60).
async function runTest(ctx, url, values) {
  const typed = String(values.q || "").trim();
  if (values.q !== undefined) await ctx.kv.set("panelQ", typed.slice(0, 60));
  const entry = await findSource(ctx, url);
  if (!entry) throw new Error(tr(ctx, "书源已经删掉了"));
  const q = typed || String((entry.source.ruleSearch && entry.source.ruleSearch.checkKeyWord) || "").trim() || "我的";
  const rt = await runtime(ctx, entry);
  const end = Date.now() + 50000;
  const step = (p) => withTimeout(p, Math.max(1000, end - Date.now()), tr(ctx, "测试超过 50 秒，停在这一步"));
  const steps = [tr(ctx, "搜“{q}”", { q })];
  try {
    const hits = await step(rt.search(q, 1));
    steps.push(tr(ctx, "搜索：{n} 本", { n: hits.length }) + (hits[0] ? "（" + hits[0].name + (hits[0].author ? " / " + hits[0].author : "") + "）" : ""));
    if (hits[0]) {
      const info = await step(rt.bookInfo(hits[0]));
      const toc = await step(rt.toc(info, { maxPages: 5 }));
      const chs = toc.filter((c) => !c.volume);
      steps.push(tr(ctx, "目录：{n} 章", { n: chs.length }));
      if (chs[0]) {
        const c = await step(rt.content(info, chs[0], chs[1] ? chs[1].url : ""));
        steps.push(tr(ctx, "第一章：{n} 字（{s}…）", { n: c.text.length, s: c.text.slice(0, 30).replace(/\n/g, " ") }));
      }
    }
  } catch (e) {
    steps.push(tr(ctx, "出错：{e}", { e: why(ctx, e) }));
  }
  await flushStores(ctx, [rt]);
  return { message: entry.source.bookSourceName + "：" + steps.join(tr(ctx, "；")) };
}
