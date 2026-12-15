// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源的网络请求：只走 ctx.fetch；重定向自己跟，每一跳都查是不是局域网、本机地址（书源是别人写的，不能让它探用户家里的
// 网）；按书源限速（concurrentRate，没写按设置的间隔）；每个书源自己的 Cookie；超时、大小上限、按字符集解码。
// Book source requests: only through ctx.fetch; redirects are followed here, checking every hop for LAN and loopback
// addresses (sources are written by others and must not probe the user's home network); per-source rate limits
// (concurrentRate, or the gap from settings); per-source cookies; time-outs, a size cap and charset decoding.

import { lookup } from "node:dns/promises";
import { isIP } from "node:net";
import { decodeBody, Fail } from "./text.js";

export const UA = "Mozilla/5.0 (Linux; Android 12; Pixel 6) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Mobile Safari/537.36";
const MAX_BYTES = 12 * 1024 * 1024;

let resolver = async (host) => (await lookup(host, { all: true })).map((a) => a.address);
// 测试用：不查真的 DNS。/ For tests: no real DNS.
export function setResolver(fn) {
  resolver = fn;
}

function v4Private(ip) {
  const p = ip.split(".").map(Number);
  if (p.length !== 4 || p.some((x) => isNaN(x))) return true;
  const [a, b] = p;
  return a === 0 || a === 10 || a === 127 || (a === 100 && b >= 64 && b <= 127) || (a === 169 && b === 254) || (a === 172 && b >= 16 && b <= 31) || (a === 192 && b === 168) || (a === 192 && b === 0 && p[2] === 0) || (a === 198 && (b === 18 || b === 19)) || a >= 224;
}

export function privateIp(ip) {
  if (isIP(ip) === 4) return v4Private(ip);
  const s = ip.toLowerCase().replace(/^\[|\]$/g, "");
  if (s === "::" || s === "::1") return true;
  const m = /^::ffff:(\d+\.\d+\.\d+\.\d+)$/.exec(s);
  if (m) return v4Private(m[1]);
  return /^(fc|fd|fe8|fe9|fea|feb|ff)/.test(s);
}

const hostOk = new Map(); // 主机 → 到期时间 / host → expiry

export class Blocked extends Fail {}

async function checkUrl(u) {
  if (!["http:", "https:"].includes(u.protocol)) throw new Blocked("scheme", "只能访问 http 和 https 网址：{u}", { u: u.href.slice(0, 80) });
  const host = u.hostname.replace(/^\[|\]$/g, "");
  if (isIP(host)) {
    if (privateIp(host)) throw new Blocked("private", "书源不许访问局域网和本机地址：{h}", { h: host });
    return;
  }
  if (/(^|\.)(localhost|local|lan|home|internal|intranet|corp|home\.arpa)$/i.test(host) || !host.includes(".")) throw new Blocked("private", "书源不许访问局域网和本机地址：{h}", { h: host });
  const ok = hostOk.get(host);
  if (ok && ok > Date.now()) return;
  let addrs;
  try {
    addrs = await resolver(host);
  } catch (e) {
    throw new Fail("dns", "找不到网站 {h}", { h: host });
  }
  if (!addrs.length || addrs.some(privateIp)) throw new Blocked("private", "书源不许访问局域网和本机地址：{h}", { h: host });
  if (hostOk.size > 2000) hostOk.clear();
  hostOk.set(host, Date.now() + 10 * 60e3);
}

/* ---- 限速 / Rate limits ---- */

const gates = new Map(); // 书源 → {chain, last, stamps} / source → {chain, last, stamps}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// "1000"：两次至少隔 1000 毫秒；"20/60000"：60 秒最多 20 次。/ "1000": at least 1000 ms apart; "20/60000": at most 20
// in 60 seconds.
export function parseRate(rate, defGap) {
  const s = String(rate || "").trim();
  let m = /^(\d+)\s*\/\s*(\d+)$/.exec(s);
  if (m && +m[1] > 0) return { count: +m[1], window: +m[2], gap: defGap };
  m = /^(\d+)$/.exec(s);
  if (m) return { gap: Math.max(+m[1], defGap) };
  return { gap: defGap };
}

function gate(key, rate) {
  let g = gates.get(key);
  if (!g) gates.set(key, (g = { chain: Promise.resolve(), last: 0, stamps: [] }));
  const turn = g.chain.then(async () => {
    const wait = g.last + rate.gap - Date.now();
    if (wait > 0) await sleep(wait);
    if (rate.count) {
      const now = Date.now();
      g.stamps = g.stamps.filter((t) => t > now - rate.window);
      if (g.stamps.length >= rate.count) await sleep(g.stamps[0] + rate.window - now);
      g.stamps.push(Date.now());
    }
    g.last = Date.now();
  });
  g.chain = turn.catch(() => {});
  return turn;
}

/* ---- Cookie ---- */

export class CookieJar {
  constructor(data = {}) {
    this.data = data; // 域名 → {名字: 值} / domain → {name: value}
    this.changed = false;
  }
  forUrl(url) {
    let host;
    try {
      host = new URL(url).hostname;
    } catch {
      return "";
    }
    const out = {};
    for (const [d, kv] of Object.entries(this.data)) if (host === d || host.endsWith("." + d)) Object.assign(out, kv);
    return Object.entries(out).map(([k, v]) => k + "=" + v).join("; ");
  }
  setFromHeader(url, line) {
    const host = new URL(url).hostname;
    const parts = String(line).split(";").map((s) => s.trim());
    const [nv, ...attrs] = parts;
    const i = nv.indexOf("=");
    if (i <= 0) return;
    let domain = host;
    let expired = false;
    for (const a of attrs) {
      const [k, v = ""] = a.split("=");
      if (/^domain$/i.test(k) && v) {
        const d = v.replace(/^\./, "").toLowerCase();
        if (host === d || host.endsWith("." + d)) domain = d;
      }
      if (/^max-age$/i.test(k) && +v <= 0) expired = true;
      if (/^expires$/i.test(k) && Date.parse(v) < Date.now()) expired = true;
    }
    const name = nv.slice(0, i).trim();
    const value = nv.slice(i + 1).trim();
    const kv = (this.data[domain] = this.data[domain] || {});
    if (expired) delete kv[name];
    else kv[name] = value;
    this.changed = true;
  }
  // 书源 JS 的 cookie.setCookie(url, "a=1; b=2")。/ cookie.setCookie(url, "a=1; b=2") from source JS.
  setString(url, s, replace) {
    let host;
    try {
      host = new URL(url).hostname;
    } catch {
      host = String(url);
    }
    const kv = replace ? {} : this.data[host] || {};
    for (const p of String(s || "").split(";")) {
      const i = p.indexOf("=");
      if (i > 0) kv[p.slice(0, i).trim()] = p.slice(i + 1).trim();
    }
    this.data[host] = kv;
    this.changed = true;
  }
  remove(url) {
    let host;
    try {
      host = new URL(url).hostname;
    } catch {
      host = String(url);
    }
    for (const d of Object.keys(this.data)) if (host === d || host.endsWith("." + d) || d.endsWith("." + host)) delete this.data[d];
    this.changed = true;
  }
}

function setCookies(headers) {
  if (typeof headers.getSetCookie === "function") return headers.getSetCookie();
  const raw = headers.get("set-cookie");
  return raw ? raw.split(/,(?=\s*[^;,=\s]+=)/) : [];
}

// 发一个请求。req: {url, method, headers, body, charset, timeoutMs, retry}；opt: {ctx, key（限速用）, rate, jar}。
// Send one request. req: {url, method, headers, body, charset, timeoutMs, retry}; opt: {ctx, key (for rate limits),
// rate, jar}.
export async function request(req, { ctx, key, rate, jar, cookieJar = true }) {
  const tries = Math.max(1, Math.min(4, (Number(req.retry) || 0) + 1));
  let last;
  for (let t = 0; t < tries; t++) {
    try {
      return await requestOnce(req, { ctx, key, rate, jar, cookieJar });
    } catch (e) {
      last = e;
      if (e instanceof Blocked) throw e;
    }
  }
  throw last;
}

async function requestOnce(req, { ctx, key, rate, jar, cookieJar }) {
  let url = req.url;
  let method = (req.method || "GET").toUpperCase();
  let body = method === "GET" || method === "HEAD" ? undefined : req.body;
  const headers = {};
  for (const [k, v] of Object.entries(req.headers || {})) if (v != null) headers[k] = String(v);
  if (!Object.keys(headers).some((k) => k.toLowerCase() === "user-agent")) headers["User-Agent"] = UA;
  const timeout = req.timeoutMs || 15000;
  for (let hop = 0; ; hop++) {
    const u = new URL(url);
    await checkUrl(u);
    await gate(key || u.host, rate || { gap: 0 });
    const h = { ...headers };
    const given = Object.keys(h).find((k) => k.toLowerCase() === "cookie");
    const jarCookie = jar ? jar.forUrl(url) : "";
    if (jarCookie) h[given || "Cookie"] = given ? h[given] + "; " + jarCookie : jarCookie;
    let r;
    try {
      r = await ctx.fetch(url, { method, headers: h, body, redirect: "manual", signal: AbortSignal.timeout(timeout) });
    } catch (e) {
      if (e.name === "TimeoutError" || e.name === "AbortError") throw new Fail("timeout", "网站 {h} 超过 {s} 秒没回应", { h: u.host, s: Math.round(timeout / 1000) });
      throw new Fail("connect", "连不上 {h}（{e}）", { h: u.host, e: e.cause && e.cause.code ? e.cause.code : e.message });
    }
    if (jar && cookieJar) for (const c of setCookies(r.headers)) jar.setFromHeader(url, c);
    const loc = r.headers.get("location");
    if ([301, 302, 303, 307, 308].includes(r.status) && loc) {
      if (hop >= 6) throw new Fail("redirects", "网址跳转太多次");
      url = new URL(loc, url).href;
      if (r.status === 303 || ((r.status === 301 || r.status === 302) && method === "POST")) {
        method = "GET";
        body = undefined;
      }
      continue;
    }
    const chunks = [];
    let size = 0;
    if (method !== "HEAD" && r.body) {
      for await (const c of r.body) {
        size += c.length;
        if (size > MAX_BYTES) throw new Fail("tooBig", "网页太大（超过 12 MB）：{h}", { h: u.host });
        chunks.push(Buffer.from(c));
      }
    }
    const bytes = Buffer.concat(chunks);
    const hs = {};
    r.headers.forEach((v, k) => {
      hs[k] = v;
    });
    return {
      url,
      status: r.status,
      headers: hs,
      bytes,
      body: req.binary ? "" : decodeBody(bytes, req.charset, hs["content-type"]),
    };
  }
}
