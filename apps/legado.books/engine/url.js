// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源的网址规则 → 一个请求：@js / <js> 段，{{JS}}，<,{{page}}> 页码表，“,{选项}”（method、body、headers、charset、
// retry、js、bodyJs、webView…），按字符集编码查询串和表单，相对网址补全。
// A book source URL rule → a request: @js / <js> segments, {{JS}}, <,{{page}}> page lists, ",{options}" (method, body,
// headers, charset, retry, js, bodyJs, webView…), query and form encoding by charset, and relative URL resolution.

import { absUrl, Unsupported } from "./rule.js";
import { encodeComponent, encodeForm, looseJson, matchClose, str } from "./text.js";

function splitUrlJs(rule) {
  const out = [];
  let rest = rule;
  for (;;) {
    const lo = rest.toLowerCase();
    const a = lo.indexOf("<js>");
    const b = lo.indexOf("@js:");
    if (a < 0 && b < 0) {
      if (rest) out.push({ text: rest });
      return out;
    }
    if (b >= 0 && (a < 0 || b < a)) {
      if (rest.slice(0, b).trim()) out.push({ text: rest.slice(0, b) });
      out.push({ js: rest.slice(b + 4) });
      return out;
    }
    const end = lo.indexOf("</js>", a);
    if (rest.slice(0, a).trim()) out.push({ text: rest.slice(0, a) });
    out.push({ js: rest.slice(a + 4, end < 0 ? rest.length : end) });
    if (end < 0) return out;
    rest = rest.slice(end + 5);
  }
}

async function fillBraces(s, js, vars) {
  let out = "";
  let i = 0;
  while (i < s.length) {
    const a = s.indexOf("{{", i);
    if (a < 0) {
      out += s.slice(i);
      break;
    }
    out += s.slice(i, a);
    const b = matchClose(s, a, "{{", "}}");
    if (b < 0) {
      out += s.slice(a);
      break;
    }
    out += str(await js(s.slice(a + 2, b), vars));
    i = b + 2;
  }
  return out;
}

export async function parseOptions(text, js) {
  try {
    return looseJson(text);
  } catch {
    // 写得太随意的选项当 JS 对象字面量（在隔离环境里）求值。/ Options too loose for JSON are evaluated as a JS object
    // literal (in the sandbox).
    const v = await js("(" + text + ")", {});
    if (v && typeof v === "object") return v;
    throw new Error("网址后面的选项写得不对：" + text.slice(0, 60));
  }
}

function headerMap(h) {
  if (!h) return {};
  if (typeof h === "string") {
    try {
      h = looseJson(h);
    } catch {
      return {};
    }
  }
  const out = {};
  for (const [k, v] of Object.entries(h || {})) if (v != null) out[k] = str(v);
  return out;
}

// 编查询串：每个值按字符集编码，已经编码过的不动。/ Encode a query string: each value by charset, already-encoded
// values kept.
function encodeUrl(url, charset) {
  const q = url.indexOf("?");
  if (q < 0) return url;
  const hash = url.indexOf("#", q);
  const query = url.slice(q + 1, hash < 0 ? url.length : hash);
  return url.slice(0, q + 1) + encodeForm(query, charset) + (hash < 0 ? "" : url.slice(hash));
}

// 网址规则 → {url, method, headers, body, charset, retry, bodyJs, type}。ctx: {js(code, vars), baseUrl, key, page,
// headers（书源的 header）, …}。/ URL rule → {url, method, headers, body, charset, retry, bodyJs, type}. ctx:
// {js(code, vars), baseUrl, key, page, headers (the source's header), …}.
export async function buildRequest(rule, { js, baseUrl = "", key, page, headers = {}, vars = {} }) {
  rule = String(rule || "").trim();
  const v = { ...vars, key, page, baseUrl };
  // 1. JS 段 / JS segments
  if (/<js>|@js:/i.test(rule)) {
    let result = "";
    for (const seg of splitUrlJs(rule)) {
      if (seg.js !== undefined) result = str(await js(seg.js, { ...v, result }));
      else result = seg.text.replace(/@result/g, result).trim() || result;
    }
    rule = result.trim();
  }
  // 2. {{…}}
  if (rule.includes("{{")) rule = await fillBraces(rule, js, v);
  // 3. <,{{page}}> 页码表 / page lists
  if (page != null) {
    rule = rule.replace(/<([^<>{}]*,[^<>{}]*)>/g, (m, list) => {
      const items = list.split(",");
      return items[Math.min(Math.max(1, +page || 1), items.length) - 1].trim();
    });
  }
  // 4. 选项 / options
  let opts = {};
  const cut = /\s*,\s*(?=\{)/.exec(rule);
  let urlPart = rule;
  if (cut) {
    const end = matchClose(rule, cut.index + cut[0].length, "{", "}");
    if (end > 0) {
      opts = await parseOptions(rule.slice(cut.index + cut[0].length, end + 1), js);
      urlPart = rule.slice(0, cut.index);
    }
  }
  if (opts.webView && String(opts.webView) !== "false") throw new Unsupported("webView");
  const charset = opts.charset ? String(opts.charset) : "";
  const method = String(opts.method || "GET").toUpperCase();
  const h = { ...headers, ...headerMap(opts.headers) };
  // 5. 网址：先编查询串再补全（不然中文会先被按 UTF-8 编掉）。/ The URL: encode the query, then resolve (otherwise
  // Chinese would be UTF-8 encoded first).
  let url = absUrl(baseUrl, encodeUrl(urlPart.trim(), charset));
  if (!url) throw new Error("网址是空的");
  if (opts.js) url = str(await js(String(opts.js), { ...v, result: url })) || url;
  // 6. 请求体 / The body
  let body;
  if (method !== "GET" && method !== "HEAD" && opts.body != null) {
    if (typeof opts.body === "object") {
      body = JSON.stringify(opts.body);
      if (!Object.keys(h).some((k) => k.toLowerCase() === "content-type")) h["Content-Type"] = "application/json; charset=UTF-8";
    } else {
      body = String(opts.body);
      const t = body.trim();
      const typed = Object.keys(h).some((k) => k.toLowerCase() === "content-type");
      if (t.startsWith("{") || t.startsWith("[")) {
        if (!typed) h["Content-Type"] = "application/json; charset=UTF-8";
      } else if (t.startsWith("<")) {
        if (!typed) h["Content-Type"] = "text/xml; charset=UTF-8";
      } else if (!typed) {
        body = encodeForm(body, charset);
        h["Content-Type"] = "application/x-www-form-urlencoded";
      }
    }
  }
  return {
    url,
    method,
    headers: h,
    body,
    charset,
    retry: Number(opts.retry) || 0,
    bodyJs: opts.bodyJs ? String(opts.bodyJs) : "",
    type: opts.type ? String(opts.type) : "",
  };
}

export { encodeComponent };
