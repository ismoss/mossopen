// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 一个书源的一次活儿（搜索、取详情、取目录、取正文）：网址规则 → 请求 → 规则取字段。书源 JS 在 sandbox.js 的隔离环境里
// 跑；一段 JS 正在等宿主（比如 java.getString 里又有 JS）时另开一个隔离环境。
// One job for one book source (search, details, contents, chapter text): URL rule → request → fields by rule. Source
// JS runs in the sandbox of sandbox.js; when a JS segment is waiting on the host (say JS inside java.getString) another
// sandbox is opened.

import { CookieJar, parseRate, request } from "./net.js";
import { Analyzer, Unsupported } from "./rule.js";
import { useLibs } from "./dom.js";
import { loadLibs, Sandbox } from "./sandbox.js";
import { Fail, htmlToText, isTrue, looseJson, str } from "./text.js";
import { buildRequest } from "./url.js";

// 先载入网页解析库。/ Load the page parsing libraries first.
export async function ready() {
  useLibs(await loadLibs());
}

export class Vars {
  constructor(init = {}) {
    this.map = { ...init };
    this.changed = false;
  }
  get(k) {
    return this.map[k];
  }
  put(k, v) {
    if (v == null) delete this.map[k];
    else this.map[k] = String(v).slice(0, 100000);
    this.changed = true;
  }
  all() {
    return this.map;
  }
}

const memCache = new Map(); // 书源 JS 的 cache.putMemory / cache.putMemory of source JS
const scriptCache = new Map(); // 网址 → JS 代码 / URL → JS code

// store: {jar, cache, srcVar, save()}，由 server.js 从 ctx.kv 读写。/ store: {jar, cache, srcVar, save()}, kept in
// ctx.kv by server.js.
export class SourceRuntime {
  constructor(ctx, source, { gapMs = 300, timeoutMs = 15000, store = {}, vars = {}, log } = {}) {
    this.ctx = ctx;
    this.source = source;
    this.rate = parseRate(source.concurrentRate, gapMs);
    this.timeoutMs = timeoutMs;
    this.store = store;
    this.jar = new CookieJar(store.jar || {});
    this.vars = new Vars(vars);
    this.logLines = 0;
    this.logFn = log || ((m) => ctx.log && ctx.log(m));
    this.sb = null;
    this.headers = null;
    this.book = null;
    this.chapter = null;
    this.extra = {};
  }

  env() {
    return { js: (code, vars) => this.js(code, vars), vars: this.vars };
  }

  // 分身：并行下载时每个线程一个，当前书、章和 JS 沙盒各用各的；Cookie、变量、缓存、限速共用。/ A fork: one per
  // download thread, with its own current book, chapter and JS sandbox; cookies, variables, cache and the rate limit are
  // shared.
  fork() {
    const f = Object.create(this);
    f.sb = null;
    f.book = null;
    f.chapter = null;
    f.extra = {};
    return f;
  }

  analyzerFor(content, baseUrl, redirectUrl) {
    return new Analyzer(content, { baseUrl: baseUrl || this.source.bookSourceUrl, redirectUrl, env: this.env() });
  }

  log(m) {
    if (this.logLines++ < 30) this.logFn("〔" + this.source.bookSourceName + "〕" + m);
  }

  baseVars() {
    const s = this.source;
    return {
      source: { bookSourceUrl: s.bookSourceUrl, bookSourceName: s.bookSourceName, bookSourceGroup: s.bookSourceGroup || "", bookSourceComment: s.bookSourceComment || "", loginUrl: s.loginUrl || "" },
      book: this.book ? { ...this.book } : null,
      chapter: this.chapter ? { ...this.chapter } : null,
      baseUrl: (this.sb && this.sb.analyzer && this.sb.analyzer.baseUrl) || s.bookSourceUrl,
      ...this.extra,
    };
  }

  async js(code, vars = {}) {
    if (!this.sb || this.sb.dead) this.sb = await Sandbox.create(this);
    if (!this.sb.busy) return this.sb.run(code, vars);
    // 外面那段 JS 正等着宿主：另开一个。/ The outer JS is waiting on the host: open another.
    const child = await Sandbox.create(this);
    return child.run(code, vars);
  }

  async headerMap() {
    if (this.headers) return this.headers;
    let h = this.source.header;
    if (h && typeof h === "string" && /^\s*(@js:|<js>)/i.test(h)) {
      const code = h.trim().replace(/^@js:/i, "").replace(/^<js>/i, "").replace(/<\/js>\s*$/i, "");
      h = str(await this.js(code, {}));
    }
    let map = {};
    if (h) {
      try {
        map = typeof h === "string" ? looseJson(h) : h;
      } catch {
        map = {};
      }
    }
    this.headers = {};
    for (const [k, v] of Object.entries(map || {})) if (k.toLowerCase() !== "proxy" && v != null) this.headers[k] = str(v);
    return this.headers;
  }

  // 网址规则 → 网页。/ URL rule → page.
  async fetchText(urlRule, analyzer, extra = {}) {
    const req = await buildRequest(urlRule, {
      js: (code, vars) => this.js(code, vars),
      baseUrl: (analyzer && (analyzer.redirectUrl || analyzer.baseUrl)) || this.source.bookSourceUrl,
      key: extra.key,
      page: extra.page,
      headers: { ...(await this.headerMap()), ...(extra.headers ? looseJson(typeof extra.headers === "string" ? extra.headers : JSON.stringify(extra.headers)) : {}) },
    });
    const res = await request({ ...req, timeoutMs: this.timeoutMs }, { ctx: this.ctx, key: this.source.bookSourceUrl, rate: this.rate, jar: this.jar, cookieJar: this.source.enabledCookieJar !== false });
    if (req.bodyJs) res.body = str(await this.js(req.bodyJs, { result: res.body, baseUrl: res.url }));
    return res;
  }

  async fetchRaw({ url, method = "GET", body, headers = {} }) {
    return request(
      { url, method, body, headers: { ...(await this.headerMap()), ...headers }, timeoutMs: this.timeoutMs },
      { ctx: this.ctx, key: this.source.bookSourceUrl, rate: this.rate, jar: this.jar, cookieJar: this.source.enabledCookieJar !== false },
    );
  }

  async importScript(url) {
    if (!/^https?:/i.test(url)) throw new Error("importScript 只能用网址");
    if (scriptCache.has(url)) return scriptCache.get(url);
    const r = await this.fetchRaw({ url });
    if (scriptCache.size > 50) scriptCache.clear();
    scriptCache.set(url, r.body);
    return r.body;
  }

  cacheOp(op, k, v, t) {
    const key = this.source.bookSourceUrl + "\n" + k;
    const c = (this.store.cache = this.store.cache || {});
    if (op === "put") {
      if (v == null) delete c[k];
      else c[k] = [String(v).slice(0, 200000), t > 0 ? Date.now() + t * 1000 : 0];
      const keys = Object.keys(c);
      if (keys.length > 200) delete c[keys[0]];
      this.store.dirty = true;
      return null;
    }
    if (op === "get") {
      const e = c[k];
      if (!e) return null;
      if (e[1] && e[1] < Date.now()) {
        delete c[k];
        return null;
      }
      return e[0];
    }
    if (op === "delete") {
      delete c[k];
      this.store.dirty = true;
      return null;
    }
    if (op === "mput") {
      if (memCache.size > 500) memCache.clear();
      memCache.set(key, v);
      return null;
    }
    if (op === "mget") return memCache.has(key) ? memCache.get(key) : null;
    if (op === "mdel") memCache.delete(key);
    return null;
  }

  srcVar(v) {
    if (v === undefined) return this.store.srcVar || "";
    this.store.srcVar = v == null ? "" : String(v).slice(0, 100000);
    this.store.dirty = true;
    return null;
  }

  chinese(op, s) {
    if (!this.warnedChinese) {
      this.warnedChinese = true;
      this.log("简繁转换（java." + op + "）本应用不做，原样给回");
    }
    return s;
  }

  // 存 Cookie、变量。/ Save cookies and variables.
  flush() {
    if (this.jar.changed) {
      this.store.jar = this.jar.data;
      this.store.dirty = true;
      this.jar.changed = false;
    }
  }

  /* ---- 搜索 / Search ---- */

  async search(key, page = 1) {
    const s = this.source;
    const rs = s.ruleSearch || {};
    this.extra = { key, page };
    const res = await this.fetchText(s.searchUrl, null, { key, page });
    const an = this.analyzerFor(res.body, res.url, res.url);
    if (s.bookUrlPattern && safeTest(s.bookUrlPattern, res.url)) {
      const b = await this.infoFrom(an, { bookUrl: res.url, origin: s.bookSourceUrl });
      return b.name ? [b] : [];
    }
    const list = await an.getElements(rs.bookList);
    if (!list.length) {
      if (!s.bookUrlPattern && s.ruleBookInfo && s.ruleBookInfo.name) {
        const b = await this.infoFrom(an, { bookUrl: res.url, origin: s.bookSourceUrl });
        if (b.name) return [b];
      }
      if (res.status >= 400) throw new Fail("http", "网页打不开（{code}）", { code: res.status });
      return [];
    }
    const out = [];
    for (const el of list.slice(0, 60)) {
      const c = an.child(el);
      const b = {
        name: cleanName(await c.getString(rs.name)),
        author: cleanAuthor(await c.getString(rs.author)),
        kind: cleanLine(await c.getStringList(rs.kind).then((l) => l.join(","))),
        lastChapter: cleanLine(await c.getString(rs.lastChapter)),
        updateTime: cleanLine(await c.getString(rs.updateTime)),
        intro: rs.intro ? htmlToText(await c.getString(rs.intro)).slice(0, 2000) : "",
        wordCount: cleanLine(await c.getString(rs.wordCount)),
        coverUrl: rs.coverUrl ? await c.getString(rs.coverUrl, { isUrl: true }) : "",
        bookUrl: await c.getString(rs.bookUrl, { isUrl: true }),
        origin: s.bookSourceUrl,
      };
      if (b.coverUrl === an.baseUrl) b.coverUrl = "";
      if (b.name) out.push(b);
    }
    return out;
  }

  /* ---- 详情 / Details ---- */

  async infoFrom(an, book) {
    const r = this.source.ruleBookInfo || {};
    if (r.init) {
      const el = await an.getElement(r.init);
      if (el != null) an.setContent(el);
    }
    const reName = isTrue(r.canReName);
    const name = cleanName(await an.getString(r.name));
    const author = cleanAuthor(await an.getString(r.author));
    const b = { ...book };
    if (name && (reName || !b.name)) b.name = name;
    if (author && (reName || !b.author)) b.author = author;
    const kind = r.kind ? cleanLine((await an.getStringList(r.kind)).join(",")) : "";
    if (kind) b.kind = kind;
    const last = r.lastChapter ? cleanLine(await an.getString(r.lastChapter)) : "";
    if (last) b.lastChapter = last;
    const up = r.updateTime ? cleanLine(await an.getString(r.updateTime)) : "";
    if (up) b.updateTime = up;
    const intro = r.intro ? htmlToText(await an.getString(r.intro)).slice(0, 4000) : "";
    if (intro) b.intro = intro;
    const wc = r.wordCount ? cleanLine(await an.getString(r.wordCount)) : "";
    if (wc) b.wordCount = wc;
    if (r.coverUrl) {
      const c = await an.getString(r.coverUrl, { isUrl: true });
      if (c && c !== an.baseUrl) b.coverUrl = c;
    }
    b.tocUrl = r.tocUrl ? await an.getString(r.tocUrl, { isUrl: true }) : "";
    if (!b.tocUrl) b.tocUrl = b.bookUrl;
    return b;
  }

  async bookInfo(book) {
    this.book = { ...book };
    const res = await this.fetchText(book.bookUrl, this.analyzerFor("", this.source.bookSourceUrl));
    const an = this.analyzerFor(res.body, res.url, res.url);
    const b = await this.infoFrom(an, { ...book, bookUrl: book.bookUrl });
    if (b.tocUrl === book.bookUrl || b.tocUrl === res.url) this.tocPage = { url: res.url, body: res.body };
    this.book = { ...b };
    return b;
  }

  /* ---- 目录 / Contents ---- */

  async parseToc(an, chapters) {
    const r = this.source.ruleToc;
    const list = await an.getElements(r.chapterList);
    for (const el of list) {
      const c = an.child(el);
      const name = cleanLine(await c.getString(r.chapterName));
      if (!name) continue;
      const vol = isTrue(await c.getString(r.isVolume));
      let url = r.chapterUrl ? await c.getString(r.chapterUrl, { isUrl: true }) : "";
      if (!url || url === an.baseUrl) url = vol ? "vol:" + name + chapters.length : url || an.baseUrl;
      chapters.push({
        name,
        url,
        volume: vol || undefined,
        vip: isTrue(await c.getString(r.isVip)) || undefined,
        pay: isTrue(await c.getString(r.isPay)) || undefined,
        time: r.updateTime ? cleanLine(await c.getString(r.updateTime)) || undefined : undefined,
      });
    }
    return r.nextTocUrl ? (await an.getStringList(r.nextTocUrl, { isUrl: true })).filter(Boolean) : [];
  }

  // 返回章节数组 [{name, url, volume, vip, pay}]。/ Returns chapters [{name, url, volume, vip, pay}].
  async toc(book, { maxPages = 300, onPage } = {}) {
    this.book = { ...book };
    const r = this.source.ruleToc || {};
    if (r.preUpdateJs) await this.js(r.preUpdateJs, {});
    const tocUrl = book.tocUrl || book.bookUrl;
    let page = this.tocPage && this.tocPage.url === tocUrl ? this.tocPage : await this.fetchText(tocUrl, this.analyzerFor("", book.bookUrl));
    const chapters = [];
    const seen = new Set([tocUrl, page.url]);
    let next = await this.parseToc(this.analyzerFor(page.body, page.url, page.url), chapters);
    next = next.filter((u) => !seen.has(u));
    if (next.length > 1) {
      for (const u of next.slice(0, maxPages)) {
        seen.add(u);
        const p = await this.fetchText(u, this.analyzerFor("", page.url));
        await this.parseToc(this.analyzerFor(p.body, p.url, p.url), chapters);
        if (onPage) onPage(chapters.length);
      }
    } else {
      for (let n = 0; next.length === 1 && n < maxPages; n++) {
        const u = next[0];
        seen.add(u);
        page = await this.fetchText(u, this.analyzerFor("", page.url));
        seen.add(page.url);
        next = (await this.parseToc(this.analyzerFor(page.body, page.url, page.url), chapters)).filter((x) => !seen.has(x));
        if (onPage) onPage(chapters.length);
      }
    }
    // 同一个网址的章只留一次（卷除外）。/ One chapter per URL (volumes aside).
    const urls = new Set();
    let out = chapters.filter((c) => c.volume || (urls.has(c.url) ? false : (urls.add(c.url), true)));
    if (r.formatJs) {
      let gInt = 0;
      for (let i = 0; i < out.length; i++) {
        const c = out[i];
        this.chapter = { title: c.name, url: c.url, index: i };
        const t = await this.js(r.formatJs, { index: i + 1, title: c.name, gInt });
        if (t != null && str(t).trim()) c.name = str(t).trim();
      }
    }
    if (!out.length) throw new Fail("emptyToc", "目录是空的");
    return out;
  }

  /* ---- 正文 / Chapter text ---- */

  async content(book, chapter, nextUrl, { maxPages = 60 } = {}) {
    const rc = this.source.ruleContent || {};
    this.book = { ...book };
    this.chapter = { title: chapter.name, url: chapter.url, index: chapter.index || 0 };
    this.extra = { title: chapter.name, nextChapterUrl: nextUrl || "" };
    const base = this.analyzerFor("", book.tocUrl || book.bookUrl);
    let page = await this.fetchText(chapter.url, base);
    const parts = [];
    const seen = new Set([chapter.url, page.url]);
    let title = "";
    for (let n = 0; n < maxPages; n++) {
      const an = this.analyzerFor(page.body, page.url, page.url);
      this.extra.src = page.body.length < 200000 ? page.body : "";
      parts.push(await an.getString(rc.content, { unescape: false }));
      if (!n && rc.title) title = cleanLine(await an.getString(rc.title));
      if (!rc.nextContentUrl) break;
      const next = (await an.getStringList(rc.nextContentUrl, { isUrl: true })).filter((u) => u && !seen.has(u) && u !== nextUrl);
      if (!next.length) break;
      if (next.length > 1) {
        for (const u of next.slice(0, maxPages)) {
          seen.add(u);
          const p = await this.fetchText(u, base);
          parts.push(await this.analyzerFor(p.body, p.url, p.url).getString(rc.content, { unescape: false }));
        }
        break;
      }
      seen.add(next[0]);
      page = await this.fetchText(next[0], base);
      seen.add(page.url);
    }
    let text = htmlToText(parts.join("\n"));
    if (rc.replaceRegex) {
      const lines = text.split("\n").map((l) => l.trim()).join("\n");
      text = await this.analyzerFor(lines, page.url).getString(rc.replaceRegex, { unescape: false });
    }
    text = text.split("\n").map((l) => l.replace(/^[\s　 ]+|[\s　 ]+$/g, "")).filter(Boolean).join("\n");
    if (!text) throw new Fail("emptyText", "正文是空的");
    return { text, title };
  }
}

function safeTest(re, s) {
  try {
    return new RegExp(re).test(s);
  } catch {
    return false;
  }
}

export function cleanLine(s) {
  return htmlToText(String(s || "")).replace(/\s+/g, " ").trim().slice(0, 300);
}
export function cleanName(s) {
  return cleanLine(s).replace(/^《(.*)》$/, "$1").slice(0, 100);
}
export function cleanAuthor(s) {
  return cleanLine(s).replace(/^\s*(作\s*者|author)\s*[:：]?\s*/i, "").replace(/\s*(著|作品)$/, "").slice(0, 60);
}

// 出错原因说给人听。/ An error reason for people.
export function reason(e) {
  if (e instanceof Unsupported) return { unsupported: e.unsupported, message: "unsupported:" + e.unsupported };
  return { message: String((e && e.message) || e).slice(0, 300) };
}
