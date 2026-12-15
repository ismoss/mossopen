// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源导入：认单个书源、书源数组，规则对象是字符串化的 JSON 也认；只收文字书源；检查用到了哪些本应用做不了的写法，
// 标成“能用”“部分功能做不了”“用不了”。
// Importing book sources: a single source or an array, with rule objects given as stringified JSON too; text sources
// only; checks which features this app cannot do and marks each "works", "partly" or "won't work".

const RULES = ["ruleSearch", "ruleExplore", "ruleBookInfo", "ruleToc", "ruleContent"];

function objectOf(v) {
  if (!v) return {};
  if (typeof v === "string") {
    try {
      const o = JSON.parse(v);
      return o && typeof o === "object" ? o : {};
    } catch {
      return {};
    }
  }
  return typeof v === "object" ? v : {};
}

// 文本 → 书源对象数组。/ Text → an array of source objects.
export function parseSources(text) {
  let data;
  const t = String(text || "").replace(/^﻿/, "").trim();
  if (!t) throw new Error("没有内容");
  try {
    data = JSON.parse(t);
  } catch (e) {
    throw new Error("不是书源 JSON（" + e.message.slice(0, 80) + "）");
  }
  if (data && !Array.isArray(data) && Array.isArray(data.sources)) data = data.sources;
  if (data && !Array.isArray(data) && Array.isArray(data.data)) data = data.data;
  if (!Array.isArray(data)) data = [data];
  return data.filter((x) => x && typeof x === "object");
}

// 做不了的写法：[代码, 正则]。代码在设备和面板上翻成人话。/ Features this app cannot do: [code, regex]. Codes become
// words on the device and the panel.
const SOFT = [
  ["webView", /["']?webView["']?\s*:\s*(true|["']?1|["']?true)|java\.webView|webViewGetSource|webViewGetOverrideUrl/],
  ["webJs", /@webjs:/i],
  ["browser", /startBrowser|showBrowser|getVerificationCode/],
  ["font", /queryTTF|queryBase64TTF|replaceFont/],
  ["javaClass", /\bPackages\.|JavaImporter|\bJava\.type/],
  ["chinese", /java\.(t2s|s2t)\(/],
];

function str(v) {
  return typeof v === "string" ? v : v == null ? "" : JSON.stringify(v);
}

// 整理一个书源，返回 {source, status, issues} 或 {skip: 原因}。/ Tidy one source, returning {source, status, issues}
// or {skip: reason}.
export function normalizeSource(raw) {
  if (!raw || typeof raw !== "object") return { skip: "notObject" };
  const url = String(raw.bookSourceUrl || "").trim();
  if (!url) return { skip: "noUrl" };
  const type = Number(raw.bookSourceType || 0);
  if (type !== 0) return { skip: "notText", name: raw.bookSourceName || url };
  const s = { ...raw, bookSourceUrl: url, bookSourceName: String(raw.bookSourceName || url).trim(), bookSourceGroup: String(raw.bookSourceGroup || "").trim() };
  for (const k of RULES) s[k] = objectOf(raw[k]);
  if (s.ruleExplore && !Object.keys(s.ruleExplore).length) delete s.ruleExplore;
  s.enabled = raw.enabled !== false;
  const issues = [];
  const hard = [];
  if (!String(s.searchUrl || "").trim() || !String(s.ruleSearch.bookList || "").trim()) hard.push("noSearch");
  if (!String(s.ruleToc.chapterList || "").trim()) hard.push("noToc");
  if (!String(s.ruleContent.content || "").trim()) hard.push("noContent");
  const paths = [s.searchUrl, s.header, s.jsLib, s.ruleSearch, s.ruleBookInfo, s.ruleToc, s.ruleContent].map(str).join("\n");
  for (const [code, re] of SOFT) if (re.test(paths)) issues.push(code);
  if (String(s.ruleContent.webJs || "").trim() && !issues.includes("webView")) issues.push("webView");
  if (String(s.loginUrl || "").trim()) issues.push("login");
  // 搜索就要 WebView 的，搜都搜不了。/ A source whose search needs WebView cannot search at all.
  if (/webView/i.test(str(s.searchUrl)) && /["']?webView["']?\s*:\s*(true|["']?1)/.test(str(s.searchUrl))) hard.push("searchWebView");
  const status = hard.length ? "bad" : issues.length ? "partial" : "ok";
  return { source: s, status, issues: [...hard, ...issues] };
}

// 合并导入：同一个 bookSourceUrl 新的盖掉旧的（保留用户的启用状态）。/ Merge an import: a newer source replaces the
// older one with the same bookSourceUrl (keeping the user's enabled choice).
export function mergeSources(list, raws, { keepEnabled = true } = {}) {
  const byUrl = new Map(list.map((e) => [e.source.bookSourceUrl, e]));
  let added = 0, updated = 0;
  const skipped = {};
  for (const raw of raws) {
    const r = normalizeSource(raw);
    if (r.skip) {
      skipped[r.skip] = (skipped[r.skip] || 0) + 1;
      continue;
    }
    const old = byUrl.get(r.source.bookSourceUrl);
    if (old) {
      if (keepEnabled) r.source.enabled = old.source.enabled;
      updated++;
    } else added++;
    byUrl.set(r.source.bookSourceUrl, { source: r.source, status: r.status, issues: r.issues });
  }
  return { list: [...byUrl.values()], added, updated, skipped };
}
