// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源 JS 的隔离环境：每个书源一次活儿一个 QuickJS（WebAssembly）实例，和宿主的 Node 完全隔开——碰不到 fs、net、
// process、require、ctx，也碰不到别的书源。里面只有我们放进去的 java、cookie、cache、source、book、chapter 几个对象，
// 它们都经一个入口 __call 回到宿主，宿主按名字只做规定好的事（取网页走书源自己的限速和局域网拦截）。java.ajax 在书源看来
// 是同步的（Legado 就是这样），靠 asyncify 在背后等宿主取完。限时（不算等网页的时间）和限内存，超了就停。
// The sandbox for book source JS: one QuickJS (WebAssembly) instance per source job, fully apart from the host's Node —
// no fs, net, process, require or ctx, and no other source. Inside there are only the java, cookie, cache, source, book
// and chapter objects we put there; they all come back to the host through one entry, __call, where the host does only
// the named, fixed things (fetching goes through the source's own rate limit and LAN block). java.ajax looks
// synchronous to the source (as in Legado), with asyncify waiting for the host behind the scenes. Time (not counting
// waits for pages) and memory are capped, and the script is stopped past them.

import { randomUUID } from "node:crypto";
import { readFileSync } from "node:fs";
import { gunzipSync } from "node:zlib";
import { isNode, outerHtml, textOf, ownText, textNodes, innerHtml, attr as attrOf, cssSelect, isElement } from "./dom.js";
import { Groups, Unsupported } from "./rule.js";
import { bytesStr, digest, formatTime, hexOrBase64, hmac, strBytes, symmetric, toBuf, toSigned, urlEncode } from "./crypto.js";
import { Fail, htmlToText, str } from "./text.js";
import { UA } from "./net.js";

let libs = null;
let wasmModule = null;

export async function loadLibs() {
  if (!libs) libs = await import("../vendor/libs.mjs");
  return libs;
}

async function newModule() {
  const L = await loadLibs();
  if (!wasmModule) {
    const parts = [];
    for (let k = 0; ; k++) {
      try {
        parts.push(readFileSync(new URL("../vendor/qjs-" + String(k).padStart(2, "0") + ".bin", import.meta.url)));
      } catch {
        break;
      }
    }
    wasmModule = await WebAssembly.compile(gunzipSync(Buffer.concat(parts)));
  }
  return L.newQuickJSAsyncWASMModuleFromVariant(L.newVariant(L.asyncVariant, { wasmModule }));
}

export const LIMITS = { cpuMs: 10000, memory: 48 * 1024 * 1024, stack: 768 * 1024 };

// 隔离环境里的那一半（纯 JS，没有任何宿主能力，只有 __call）。/ The half inside the sandbox (plain JS with no host
// powers, only __call).
const PRELUDE = String.raw`
(function (G) {
  var C = G.__call;
  delete G.__call;
  function enc(v) {
    if (v === undefined || typeof v === "function") return null;
    if (v === null || typeof v !== "object") return v;
    if (v.__el !== undefined) return { __el: v.__el };
    if (v.__resp !== undefined) return v.__body;
    if (Array.isArray(v)) return v.map(enc);
    var o = {};
    for (var k in v) if (Object.prototype.hasOwnProperty.call(v, k) && typeof v[k] !== "function") o[k] = enc(v[k]);
    return o;
  }
  function dec(v) {
    if (v === null || typeof v !== "object") return v;
    if (v.__el !== undefined) return new El(v.__el);
    if (v.__resp) return resp(v.__resp);
    if (Array.isArray(v)) {
      var a = v.map(dec);
      if (a.length && a.every(function (x) { return x instanceof El; })) return els(a);
      return a;
    }
    var o = {};
    for (var k in v) o[k] = dec(v[k]);
    return o;
  }
  function call(name) {
    var args = Array.prototype.slice.call(arguments, 1);
    var r = JSON.parse(C(name, JSON.stringify(enc(args))));
    if (r.e !== undefined) throw new Error(r.e);
    return dec(r.v);
  }
  G.__host = call;
  function El(id) { this.__el = id; }
  var elOps = ["text", "ownText", "html", "outerHtml", "attr", "select", "selectFirst", "children", "parent", "tagName", "id", "className", "hasClass", "hasAttr", "textNodes", "absUrl", "nextElementSibling", "previousElementSibling", "getElementsByTag", "getElementsByClass", "getElementById", "child", "data", "val"];
  elOps.forEach(function (op) { El.prototype[op] = function () { return call.apply(null, ["el", this.__el, op].concat(Array.prototype.slice.call(arguments))); }; });
  El.prototype.toString = function () { return this.outerHtml(); };
  El.prototype.nodeName = function () { return this.tagName(); };
  function els(a) {
    a.size = function () { return a.length; };
    a.get = function (i) { return a[i]; };
    a.first = function () { return a[0] || null; };
    a.last = function () { return a[a.length - 1] || null; };
    a.isEmpty = function () { return !a.length; };
    a.text = function () { return a.map(function (e) { return e.text(); }).join(" "); };
    a.html = function () { return a.map(function (e) { return e.html(); }).join("\n"); };
    a.outerHtml = function () { return a.map(function (e) { return e.outerHtml(); }).join("\n"); };
    a.attr = function (n) { for (var i = 0; i < a.length; i++) { var v = a[i].attr(n); if (v) return v; } return ""; };
    a.eachText = function () { return a.map(function (e) { return e.text(); }); };
    a.eachAttr = function (n) { return a.map(function (e) { return e.attr(n); }); };
    a.select = function (s) { var out = []; a.forEach(function (e) { out = out.concat(e.select(s)); }); return els(out); };
    a.toString = a.outerHtml;
    return a;
  }
  G.__els = els;
  function resp(r) {
    var o = { __resp: true, __body: r.body };
    o.body = function () { return r.body; };
    o.code = o.statusCode = function () { return r.code; };
    o.url = function () { return r.url; };
    o.headers = function () { return r.headers; };
    o.header = function (n) { n = String(n).toLowerCase(); for (var k in r.headers) if (k.toLowerCase() === n) return r.headers[k]; return null; };
    o.cookies = function () { return r.cookies || {}; };
    o.raw = function () { return { request: function () { return { url: function () { return r.url; } }; }, code: o.code, headers: o.headers }; };
    o.message = function () { return ""; };
    o.toString = function () { return r.body; };
    return o;
  }
  function bytesOut(v) { return v; }
  var java = {
    headerMap: {},
    ajax: function (u) { return call("ajax", String(Array.isArray(u) ? u[0] : u)); },
    ajaxAll: function (us) { return call("ajaxAll", us.map(String)); },
    connect: function (u, h) { return call("connect", String(u), h == null ? null : String(h)); },
    get: function (u, h) { return call("http", "GET", String(u), null, h || {}); },
    head: function (u, h) { return call("http", "HEAD", String(u), null, h || {}); },
    post: function (u, b, h) { return call("http", "POST", String(u), b == null ? "" : String(b), h || {}); },
    getString: function (r, c, isUrl) { return call("getString", String(r), c === undefined ? undefined : c, !!isUrl); },
    getStringList: function (r, c, isUrl) { return call("getStringList", String(r), c === undefined ? undefined : c, !!isUrl); },
    getElements: function (r) { return call("getElements", String(r)); },
    getElement: function (r) { return call("getElement", String(r)); },
    setContent: function (c, b) { return call("setContent", c, b == null ? null : String(b)); },
    put: function (k, v) { call("put", String(k), v == null ? null : String(v)); return v; },
    get: function (k) { return call("get", String(k)); },
    log: function (m) { call("log", String(m)); return m; },
    logType: function (m) { call("log", typeof m); },
    toast: function (m) { call("log", String(m)); },
    longToast: function (m) { call("log", String(m)); },
    base64Encode: function (s) { return call("b64enc", s); },
    base64Decode: function (s, cs) { return call("b64dec", String(s), cs || null); },
    base64DecodeToByteArray: function (s) { return call("b64bytes", String(s)); },
    hexEncodeToString: function (s) { return call("hexenc", s); },
    hexDecodeToString: function (s) { return call("hexdec", String(s)); },
    hexDecodeToByteArray: function (s) { return call("hexbytes", String(s)); },
    strToBytes: function (s, cs) { return call("strToBytes", String(s), cs || null); },
    bytesToStr: function (b, cs) { return call("bytesToStr", b, cs || null); },
    encodeURI: function (s, cs) { return call("urlEncode", String(s), cs || null); },
    md5Encode: function (s) { return call("digest", "md5", s, "hex"); },
    md5Encode16: function (s) { return call("digest", "md5", s, "hex").substring(8, 24); },
    digestHex: function (s, a) { return call("digest", a, s, "hex"); },
    digestBase64Str: function (s, a) { return call("digest", a, s, "base64"); },
    HMacHex: function (s, a, k) { return call("hmac", a, k, s, "hex"); },
    HMacBase64: function (s, a, k) { return call("hmac", a, k, s, "base64"); },
    timeFormat: function (t) { return call("time", Number(t), "yyyy/MM/dd HH:mm", null); },
    timeFormatUTC: function (t, f, z) { return call("time", Number(t), String(f), z == null ? 0 : Number(z)); },
    htmlFormat: function (s) { return call("htmlFormat", String(s)); },
    t2s: function (s) { return call("chinese", "t2s", String(s)); },
    s2t: function (s) { return call("chinese", "s2t", String(s)); },
    randomUUID: function () { return call("uuid"); },
    androidId: function () { return "f2c1a7b3e4d5c6b7"; },
    getWebViewUA: function () { return call("ua"); },
    toURL: function (u, b) { return call("toURL", String(u), b == null ? null : String(b)); },
    importScript: function (p) { var code = call("importScript", String(p)); (0, eval)(code); return code; },
    cacheFile: function (u, t) { return call("importScript", String(u)); },
    getCookie: function (t, k) { return cookie.getKey(t, k); },
    createSymmetricCrypto: function (tr, key, iv) {
      function f(op, fmt) { return function (d) { return call("crypt", op, tr, key, iv == null ? null : iv, d, fmt); }; }
      var o = { decrypt: f("dec", "bytes"), decryptStr: f("dec", "str"), encrypt: f("enc", "bytes"), encryptBase64: f("enc", "base64"), encryptHex: f("enc", "hex") };
      o.setIv = function (v) { iv = v; return o; };
      return o;
    }
  };
  [["aes", "AES"], ["des", "DES"]].forEach(function (p) {
    var n = p[0], A = p[1];
    function t(tr) { return tr || A + "/ECB/PKCS5Padding"; }
    java[n + "DecodeToString"] = function (s, k, tr, iv) { return call("crypt", "dec", t(tr), k, iv, s, "str"); };
    java[n + "Base64DecodeToString"] = function (s, k, tr, iv) { return call("crypt", "dec", t(tr), k, iv, call("b64bytes", String(s)), "str"); };
    java[n + "DecodeToByteArray"] = function (s, k, tr, iv) { return call("crypt", "dec", t(tr), k, iv, s, "bytes"); };
    java[n + "Base64DecodeToByteArray"] = function (s, k, tr, iv) { return call("crypt", "dec", t(tr), k, iv, call("b64bytes", String(s)), "bytes"); };
    java[n + "EncodeToString"] = function (s, k, tr, iv) { return call("crypt", "enc", t(tr), k, iv, s, "latin1"); };
    java[n + "EncodeToBase64String"] = function (s, k, tr, iv) { return call("crypt", "enc", t(tr), k, iv, s, "base64"); };
    java[n + "EncodeToByteArray"] = function (s, k, tr, iv) { return call("crypt", "enc", t(tr), k, iv, s, "bytes"); };
    java[n + "EncodeToBase64ByteArray"] = function (s, k, tr, iv) { return call("strToBytes", call("crypt", "enc", t(tr), k, iv, s, "base64"), null); };
  });
  java.tripleDESDecodeStr = function (d, k, mode, pad, iv) { return call("crypt", "dec", "DESede/" + mode + "/" + pad, k, iv, d, "str"); };
  java.tripleDESDecodeArgsBase64Str = function (d, k, mode, pad, iv) { return call("crypt", "dec", "DESede/" + mode + "/" + pad, call("b64bytes", String(k)), iv == null ? null : call("b64bytes", String(iv)), d, "str"); };
  java.tripleDESEncodeBase64Str = function (d, k, mode, pad, iv) { return call("crypt", "enc", "DESede/" + mode + "/" + pad, k, iv, d, "base64"); };
  java.tripleDESEncodeArgsBase64Str = function (d, k, mode, pad, iv) { return call("crypt", "enc", "DESede/" + mode + "/" + pad, call("b64bytes", String(k)), iv == null ? null : call("b64bytes", String(iv)), d, "base64"); };
  ["webView", "webViewGetSource", "webViewGetOverrideUrl", "startBrowser", "startBrowserAwait", "getVerificationCode", "queryTTF", "queryBase64TTF", "replaceFont", "openUrl", "showBrowser", "downloadFile", "unzipFile", "un7zFile", "unrarFile", "unArchiveFile", "getTxtInFolder", "readFile", "readTxtFile", "deleteFile", "getZipStringContent", "getZipByteArrayContent", "openVideoPlayer"].forEach(function (n) {
    java[n] = function () { return call("unsupported", "java." + n); };
  });
  var cookie = {
    getCookie: function (u) { return call("cookie", "get", String(u)); },
    getKey: function (u, k) { var s = call("cookie", "get", String(u)); var m = new RegExp("(?:^|;\\s*)" + String(k).replace(/[.*+?^$()|[\]\\]/g, "\\$&") + "=([^;]*)").exec(s); return m ? m[1] : ""; },
    setCookie: function (u, c) { call("cookie", "set", String(u), c == null ? "" : String(c)); },
    replaceCookie: function (u, c) { call("cookie", "replace", String(u), c == null ? "" : String(c)); },
    removeCookie: function (u) { call("cookie", "remove", String(u)); }
  };
  var cache = {
    put: function (k, v, t) { call("cache", "put", String(k), v == null ? null : String(v), t == null ? 0 : Number(t)); },
    get: function (k) { return call("cache", "get", String(k)); },
    "delete": function (k) { call("cache", "delete", String(k)); },
    putMemory: function (k, v) { call("cache", "mput", String(k), v); },
    getFromMemory: function (k) { return call("cache", "mget", String(k)); },
    deleteMemory: function (k) { call("cache", "mdel", String(k)); },
    putFile: function (k, v, t) { call("cache", "put", String(k), v == null ? null : String(v), t == null ? 0 : Number(t)); },
    getFile: function (k) { return call("cache", "get", String(k)); }
  };
  G.java = java;
  G.cookie = cookie;
  G.cache = cache;
  function noJava(n) { return function () { throw new Error("__unsupported__:" + n); }; }
  Object.defineProperty(G, "Packages", { get: noJava("Packages"), configurable: false });
  Object.defineProperty(G, "JavaImporter", { get: noJava("JavaImporter"), configurable: false });
  Object.defineProperty(G, "Java", { get: noJava("Java"), configurable: false });
  if (!String.prototype.contains) String.prototype.contains = function (s) { return this.indexOf(s) >= 0; };
  if (!String.prototype.equals) String.prototype.equals = function (s) { return String(this) === String(s); };
  if (!String.prototype.equalsIgnoreCase) String.prototype.equalsIgnoreCase = function (s) { return String(this).toLowerCase() === String(s).toLowerCase(); };
  if (!String.prototype.isEmpty) String.prototype.isEmpty = function () { return !this.length; };
  if (!String.prototype.matches) String.prototype.matches = function (re) { return new RegExp("^(?:" + re + ")$").test(this); };
  function withVars(o) {
    if (!o) return o;
    o.getVariable = function (k) { return k === undefined ? call("varsJson") : call("get", String(k)); };
    o.putVariable = function (k, v) { call("put", String(k), v == null ? null : String(v)); };
    o.get = function (k) { return call("get", String(k)); };
    o.put = function (k, v) { call("put", String(k), v == null ? null : String(v)); return v; };
    return o;
  }
  G.__vars = function (json) {
    var v = dec(JSON.parse(json));
    for (var k in v) {
      if (k === "book" || k === "chapter") G[k] = withVars(v[k]);
      else if (k === "source") {
        var s = v[k];
        s.getKey = function () { return s.bookSourceUrl; };
        s.getVariable = function () { return call("srcvar", "get"); };
        s.setVariable = function (x) { call("srcvar", "set", x == null ? null : String(x)); };
        s.put = function (k2, v2) { call("put", String(k2), v2 == null ? null : String(v2)); return v2; };
        s.get = function (k2) { return call("get", String(k2)); };
        s.getLoginHeader = function () { return null; };
        s.getLoginHeaderMap = function () { return {}; };
        s.getLoginInfo = function () { return null; };
        s.getLoginInfoMap = function () { return {}; };
        s.putLoginHeader = function () {};
        s.removeLoginHeader = function () {};
        G.source = s;
      } else G[k] = v[k];
    }
  };
  G.__out = function (v) {
    if (typeof v === "number" && Math.floor(v) === v && isFinite(v)) return JSON.stringify({ v: String(v) });
    return JSON.stringify({ v: enc(v) });
  };
})(globalThis);
function __evalUser(__code__) { return eval(__code__); }
`;

let nextId = 1;

export class Sandbox {
  // host: {source, vars, jar, cache, memCache, fetchText(urlRule, analyzer) → {body, url, code, headers}, log,
  // chinese, analyzerFor(content, baseUrl), srcVar}
  constructor(host) {
    this.host = host;
    this.handles = new Map();
    this.busy = false;
    this.dead = false;
    this.id = nextId++;
  }

  static async create(host) {
    const sb = new Sandbox(host);
    await sb.init();
    return sb;
  }

  async init() {
    const mod = await newModule();
    const rt = mod.newRuntime();
    rt.setMemoryLimit(LIMITS.memory);
    rt.setMaxStackSize(LIMITS.stack);
    this.rt = rt;
    this.vm = rt.newContext();
    this.waited = 0;
    this.started = 0;
    rt.setInterruptHandler(() => this.started > 0 && Date.now() - this.started - this.waited > LIMITS.cpuMs);
    const fn = this.vm.newAsyncifiedFunction("__call", async (nameH, argsH) => {
      const name = this.vm.getString(nameH);
      const args = JSON.parse(this.vm.getString(argsH));
      const t0 = Date.now();
      let out;
      try {
        out = { v: this.encode(await this.call(name, args.map((a) => this.decode(a)))) };
      } catch (e) {
        if (e instanceof Fail) this.lastFail = e;
        out = { e: e instanceof Unsupported ? "__unsupported__:" + e.unsupported : String((e && e.message) || e) };
      }
      this.waited += Date.now() - t0;
      return this.vm.newString(JSON.stringify(out === undefined ? { v: null } : out));
    });
    this.vm.setProp(this.vm.global, "__call", fn);
    fn.dispose();
    await this.evalRaw(PRELUDE, "prelude");
    const lib = this.host.source && this.host.source.jsLib;
    if (lib) await this.loadJsLib(lib);
  }

  async loadJsLib(lib) {
    const t = String(lib).trim();
    if (t.startsWith("{")) {
      let map;
      try {
        map = JSON.parse(t);
      } catch {
        map = null;
      }
      if (map) {
        for (const u of Object.values(map)) await this.evalRaw(await this.host.importScript(String(u)), "jsLib");
        return;
      }
    }
    await this.evalRaw(t, "jsLib");
  }

  // 宿主值 → 交给隔离环境的 JSON。/ Host value → JSON for the sandbox.
  encode(v) {
    if (v === undefined || v === null) return null;
    if (isNode(v)) {
      if (this.handles.size > 20000) throw new Error("书源一次拿的网页元素太多");
      const id = this.handles.size + 1;
      this.handles.set(id, v);
      return { __el: id };
    }
    if (v instanceof Groups) return Array.from(v);
    if (Buffer.isBuffer(v)) return toSigned(v);
    if (Array.isArray(v)) return v.map((x) => this.encode(x));
    if (typeof v === "object") {
      if (v.__resp) return v;
      const o = {};
      for (const [k, x] of Object.entries(v)) o[k] = this.encode(x);
      return o;
    }
    return v;
  }

  decode(v) {
    if (v === null || typeof v !== "object") return v;
    if (v.__el !== undefined) return this.handles.get(v.__el) || null;
    if (Array.isArray(v)) return v.map((x) => this.decode(x));
    const o = {};
    for (const [k, x] of Object.entries(v)) o[k] = this.decode(x);
    return o;
  }

  async evalRaw(code, what) {
    this.started = Date.now();
    this.waited = 0;
    let r;
    try {
      r = await this.vm.evalCodeAsync(code, what + ".js");
    } finally {
      this.started = 0;
    }
    if (r.error) {
      const err = this.vm.dump(r.error);
      r.error.dispose();
      throw this.jsError(err);
    }
    const v = this.vm.dump(r.value);
    r.value.dispose();
    return v;
  }

  jsError(err) {
    const msg = String((err && (err.message || err)) || "");
    const m = /__unsupported__:([\w.$]+)/.exec(msg);
    if (m) return new Unsupported(m[1]);
    const f = this.lastFail;
    this.lastFail = null;
    if (f && msg.includes(f.message)) return f;
    if (/interrupted/.test(msg)) {
      this.dead = true;
      return new Fail("jsTime", "书源的 JS 跑太久（超过 {s} 秒），停掉了", { s: LIMITS.cpuMs / 1000 });
    }
    if (/out of memory|string too long|stack overflow|InternalError/i.test(msg) || (err && err.name === "InternalError")) {
      this.dead = true;
      return new Fail("jsMemory", "书源的 JS 用的内存太多，停掉了");
    }
    return new Fail("js", "书源的 JS 出错：{e}", { e: msg.slice(0, 300) });
  }

  // 跑一段书源 JS。vars 里的 result 可以是网页元素。返回宿主值。/ Run a piece of source JS. result in vars may be page
  // elements. Returns a host value.
  async run(code, vars = {}) {
    if (this.dead) throw new Error("书源的 JS 环境已经停了");
    this.analyzer = vars.analyzer || this.analyzer;
    const v = { ...this.host.baseVars(), ...vars };
    delete v.analyzer;
    const json = JSON.stringify(this.encode(v));
    const text = "__vars(" + JSON.stringify(json) + "); __out(__evalUser(" + JSON.stringify(String(code)) + "))";
    this.busy = true;
    let out;
    try {
      out = await this.evalRaw(text, "source");
    } finally {
      this.busy = false;
    }
    const r = JSON.parse(out);
    return this.decode(r.v);
  }

  // 隔离环境里调回来的事。/ Calls coming back out of the sandbox.
  async call(name, a) {
    const h = this.host;
    const an = () => this.analyzer || h.analyzerFor("", "");
    switch (name) {
      case "ajax":
        return (await h.fetchText(a[0], an())).body;
      case "ajaxAll": {
        const out = [];
        for (const u of a[0].slice(0, 30)) {
          try {
            const r = await h.fetchText(u, an());
            out.push({ __resp: { body: r.body, code: r.status, url: r.url, headers: r.headers } });
          } catch {
            out.push(null);
          }
        }
        return out;
      }
      case "connect": {
        const r = await h.fetchText(a[0], an(), a[1] ? { headers: a[1] } : undefined);
        return { __resp: { body: r.body, code: r.status, url: r.url, headers: r.headers } };
      }
      case "http": {
        const [method, url, body, headers] = a;
        const r = await h.fetchRaw({ url, method, body, headers });
        const cookies = {};
        for (const c of [].concat(r.headers["set-cookie"] || [])) {
          const m = /^([^=;]+)=([^;]*)/.exec(c);
          if (m) cookies[m[1].trim()] = m[2];
        }
        return { __resp: { body: r.body, code: r.status, url: r.url, headers: r.headers, cookies } };
      }
      case "getString": {
        const x = a[1] === undefined || a[1] === null ? an() : h.analyzerFor(a[1], an().baseUrl);
        return x.getString(a[0], { isUrl: a[2] });
      }
      case "getStringList": {
        const x = a[1] === undefined || a[1] === null ? an() : h.analyzerFor(a[1], an().baseUrl);
        return x.getStringList(a[0], { isUrl: a[2] });
      }
      case "getElements":
        return an().getElements(a[0]);
      case "getElement":
        return an().getElement(a[0]);
      case "setContent":
        an().setContent(a[0], a[1] == null ? undefined : a[1]);
        return null;
      case "put":
        h.vars.put(a[0], a[1]);
        return a[1];
      case "get": {
        const v = h.vars.get(a[0]);
        return v == null ? "" : v;
      }
      case "varsJson":
        return JSON.stringify(h.vars.all());
      case "srcvar":
        if (a[0] === "set") return h.srcVar(a[1]);
        return h.srcVar();
      case "log":
        h.log(String(a[0]).slice(0, 500));
        return null;
      case "b64enc":
        return toBuf(a[0]).toString("base64");
      case "b64dec":
        return bytesStr(Buffer.from(String(a[0]).replace(/-/g, "+").replace(/_/g, "/"), "base64"), a[1]);
      case "b64bytes":
        return toSigned(Buffer.from(String(a[0]).replace(/-/g, "+").replace(/_/g, "/"), "base64"));
      case "hexenc":
        return toBuf(a[0]).toString("hex");
      case "hexdec":
        return Buffer.from(a[0], "hex").toString("utf8");
      case "hexbytes":
        return toSigned(Buffer.from(a[0], "hex"));
      case "strToBytes":
        return toSigned(strBytes(a[0], a[1]));
      case "bytesToStr":
        return bytesStr(toBuf(a[0]), a[1]);
      case "urlEncode":
        return urlEncode(a[0], a[1]);
      case "digest": {
        const d = digest(a[0], a[1]);
        return a[2] === "base64" ? d.toString("base64") : d.toString("hex");
      }
      case "hmac": {
        const d = hmac(a[0], a[1], a[2]);
        return a[3] === "base64" ? d.toString("base64") : d.toString("hex");
      }
      case "crypt": {
        const [op, tr, key, iv, data, fmt] = a;
        const input = op === "dec" && !Array.isArray(data) ? hexOrBase64(data) : toBuf(data);
        const out = symmetric(op === "enc", tr, key, iv, input);
        if (fmt === "str") return out.toString("utf8");
        if (fmt === "base64") return out.toString("base64");
        if (fmt === "hex") return out.toString("hex");
        if (fmt === "latin1") return out.toString("latin1");
        return toSigned(out);
      }
      case "time":
        return formatTime(a[0], a[1], a[2]);
      case "htmlFormat":
        return htmlToText(a[0]);
      case "chinese":
        return h.chinese(a[0], a[1]);
      case "uuid":
        return randomUUID();
      case "ua":
        return UA;
      case "toURL": {
        const u = new URL(a[0], a[1] || undefined);
        const searchParams = {};
        u.searchParams.forEach((v, k) => (searchParams[k] = v));
        return { href: u.href, host: u.host, hostname: u.hostname, origin: u.origin, pathname: u.pathname, protocol: u.protocol, port: u.port, search: u.search, hash: u.hash, searchParams };
      }
      case "importScript":
        return h.importScript(a[0]);
      case "cookie": {
        const [op, url, val] = a;
        if (op === "get") return h.jar.forUrl(url);
        if (op === "set") h.jar.setString(url, val, false);
        else if (op === "replace") h.jar.setString(url, val, true);
        else if (op === "remove") h.jar.remove(url);
        return null;
      }
      case "cache":
        return h.cacheOp(a[0], a[1], a[2], a[3]);
      case "el":
        return elOp(this.handles.get(a[0]), a[1], a.slice(2), an().baseUrl);
      case "unsupported":
        throw new Unsupported(a[0]);
    }
    throw new Error("书源调用了不存在的功能 " + name);
  }
}

function elOp(n, op, args, baseUrl) {
  if (!n) return null;
  switch (op) {
    case "text":
      return textOf(n);
    case "ownText":
      return ownText(n);
    case "textNodes":
      return textNodes(n);
    case "html":
      return isElement(n) ? innerHtml(n) : str(n.data);
    case "outerHtml":
      return outerHtml(n);
    case "attr":
      return attrOf(n, args[0]);
    case "hasAttr":
      return !!(n.attribs && String(args[0]).toLowerCase() in n.attribs);
    case "absUrl": {
      const v = attrOf(n, args[0]);
      try {
        return v ? new URL(v, baseUrl).href : "";
      } catch {
        return v;
      }
    }
    case "select":
      return cssSelect(n, String(args[0]));
    case "selectFirst":
      return cssSelect(n, String(args[0]))[0] || null;
    case "getElementsByTag":
      return cssSelect(n, String(args[0]));
    case "getElementsByClass":
      return cssSelect(n, "." + String(args[0]).trim().split(/\s+/).join("."));
    case "getElementById":
      return cssSelect(n, "#" + String(args[0]))[0] || null;
    case "children":
      return (n.children || []).filter(isElement);
    case "child":
      return (n.children || []).filter(isElement)[Number(args[0]) || 0] || null;
    case "parent":
      return n.parent && n.parent.type !== "root" ? n.parent : null;
    case "nextElementSibling": {
      let x = n.next;
      while (x && !isElement(x)) x = x.next;
      return x || null;
    }
    case "previousElementSibling": {
      let x = n.prev;
      while (x && !isElement(x)) x = x.prev;
      return x || null;
    }
    case "tagName":
      return n.name || "";
    case "id":
      return attrOf(n, "id");
    case "className":
      return attrOf(n, "class");
    case "hasClass":
      return ` ${attrOf(n, "class")} `.includes(` ${args[0]} `);
    case "data":
      return (n.children || []).filter((c) => c.type === "text").map((c) => c.data).join("");
    case "val":
      return attrOf(n, "value");
  }
  return null;
}
