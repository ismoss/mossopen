// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 文字工具：GBK 编解码（Node 没有完整 ICU 时用包里的表）、按字符集解网页、按字符集做网址编码、网页正文转纯文字。
// Text helpers: GBK encoding and decoding (with the packaged table when Node lacks full ICU), decoding pages by charset,
// URL-encoding by charset, and turning page HTML into plain text.

import { readFileSync } from "node:fs";

let gbkTable = null;   // Uint16Array 126×190
let gbkReverse = null; // Map 码点 → 两字节 / code point → two bytes
let nativeGbk;         // TextDecoder 或 null / or null

function table() {
  if (!gbkTable) {
    const b = readFileSync(new URL("../vendor/gbk.bin", import.meta.url));
    gbkTable = new Uint16Array(b.buffer.slice(b.byteOffset, b.byteOffset + b.length));
  }
  return gbkTable;
}

function hasNativeGbk() {
  if (nativeGbk === undefined) {
    try {
      nativeGbk = new TextDecoder("gbk");
      if (nativeGbk.decode(Buffer.from([0xc4, 0xe3])) !== "你") nativeGbk = null;
    } catch {
      nativeGbk = null;
    }
  }
  return nativeGbk;
}

// 测试用：假装没有完整 ICU。/ For tests: pretend there is no full ICU.
export function useGbkTable(on) {
  nativeGbk = on ? null : undefined;
}

export function gbkDecode(bytes) {
  const n = hasNativeGbk();
  if (n) return n.decode(bytes);
  const t = table();
  let out = "";
  for (let i = 0; i < bytes.length; i++) {
    const a = bytes[i];
    if (a < 0x80) out += String.fromCharCode(a);
    else if (a === 0x80 || a === 0xff || i + 1 >= bytes.length) out += "�";
    else {
      const b = bytes[i + 1];
      if (b < 0x40 || b === 0x7f || b === 0xff) out += "�";
      else {
        const cp = t[(a - 0x81) * 190 + b - 0x40 - (b > 0x7f ? 1 : 0)];
        out += cp ? String.fromCharCode(cp) : "�";
        i++;
      }
    }
  }
  return out;
}

export function gbkEncode(str) {
  if (!gbkReverse) {
    const t = table();
    gbkReverse = new Map();
    for (let i = 0; i < t.length; i++) {
      if (!t[i] || gbkReverse.has(t[i])) continue;
      const a = 0x81 + Math.floor(i / 190);
      let b = 0x40 + (i % 190);
      if (b >= 0x7f) b++;
      gbkReverse.set(t[i], [a, b]);
    }
  }
  const out = [];
  for (const ch of str) {
    const c = ch.codePointAt(0);
    if (c < 0x80) out.push(c);
    else {
      const p = gbkReverse.get(c);
      if (p) out.push(p[0], p[1]);
      else out.push(0x3f);
    }
  }
  return Buffer.from(out);
}

const norm = (cs) => String(cs || "").trim().toLowerCase().replace(/^["']|["']$/g, "");
const isGbk = (cs) => ["gbk", "gb2312", "gb18030", "x-gbk", "cp936"].includes(norm(cs));

export function decodeBytes(bytes, charset) {
  if (isGbk(charset)) return gbkDecode(bytes);
  const cs = norm(charset) || "utf-8";
  if (cs === "utf-8" || cs === "utf8") return Buffer.from(bytes).toString("utf8");
  try {
    return new TextDecoder(cs).decode(bytes);
  } catch {
    return Buffer.from(bytes).toString("utf8");
  }
}

// 网页解码：书源指定的字符集 > Content-Type 里的 > 网页 meta 里的 > UTF-8。/ Decoding a page: the source's charset,
// then Content-Type's, then the page's meta, then UTF-8.
export function decodeBody(bytes, given, contentType) {
  if (given) return decodeBytes(bytes, given);
  const ct = /charset\s*=\s*["']?([\w-]+)/i.exec(contentType || "");
  if (ct) return decodeBytes(bytes, ct[1]);
  const head = Buffer.from(bytes.subarray(0, 2048)).toString("latin1");
  const meta = /<meta[^>]+charset\s*=\s*["']?([\w-]+)/i.exec(head) || /<\?xml[^>]+encoding\s*=\s*["']([\w-]+)/i.exec(head);
  if (meta) return decodeBytes(bytes, meta[1]);
  const utf = Buffer.from(bytes).toString("utf8");
  // 没说字符集又不是合法 UTF-8 的，多半是 GBK。/ No charset given and invalid UTF-8: most likely GBK.
  if (utf.includes("�") && !Buffer.from(utf, "utf8").equals(Buffer.from(bytes))) return gbkDecode(bytes);
  return utf;
}

// 按字符集编码网址的一段（已经编码过的不再编码）。/ URL-encode one part by charset (already-encoded text is kept).
export function encodeComponent(str, charset) {
  str = String(str);
  if (/%[0-9a-fA-F]{2}/.test(str) && !/%(?![0-9a-fA-F]{2})/.test(str) && !/[^\x21-\x7e]/.test(str)) return str;
  const cs = norm(charset);
  if (cs === "escape") return escape(str);
  if (isGbk(cs)) {
    let out = "";
    for (const b of gbkEncode(str)) {
      const c = String.fromCharCode(b);
      out += /[A-Za-z0-9\-_.~*]/.test(c) ? c : "%" + b.toString(16).toUpperCase().padStart(2, "0");
    }
    return out;
  }
  return encodeURIComponent(str).replace(/[!'()*]/g, (c) => "%" + c.charCodeAt(0).toString(16).toUpperCase());
}

export function encodeForm(str, charset) {
  return String(str)
    .split("&")
    .map((kv) => {
      const i = kv.indexOf("=");
      if (i < 0) return encodeComponent(kv, charset);
      return encodeComponent(kv.slice(0, i), charset) + "=" + encodeComponent(kv.slice(i + 1), charset);
    })
    .join("&");
}

const ENT = { nbsp: " ", lt: "<", gt: ">", amp: "&", quot: '"', apos: "'", ldquo: "“", rdquo: "”", lsquo: "‘", rsquo: "’", hellip: "…", mdash: "—", middot: "·", emsp: "　", ensp: " ", thinsp: " " };

export function unescapeHtml(s) {
  return String(s).replace(/&(#x[0-9a-f]+|#\d+|[a-z]+);?/gi, (m, e) => {
    if (e[0] === "#") {
      const n = e[1] === "x" || e[1] === "X" ? parseInt(e.slice(2), 16) : parseInt(e.slice(1), 10);
      return n > 0 && n < 0x110000 ? String.fromCodePoint(n) : m;
    }
    const v = ENT[e.toLowerCase()];
    return v === undefined ? m : v;
  });
}

// 网页正文 → 纯文字：块级标签和 <br> 换行，其它标签去掉，图片写成“[图]”，每段去首尾空白，空行合并。/ Page HTML →
// plain text: block tags and <br> break lines, other tags go, images become "[图]", each paragraph is trimmed and empty
// lines collapse.
export function htmlToText(html) {
  let s = String(html == null ? "" : html);
  s = s.replace(/<!--[\s\S]*?-->/g, "").replace(/<(script|style)\b[\s\S]*?<\/\1>/gi, "");
  s = s.replace(/<img\b[^>]*>/gi, "\n[图]\n");
  s = s.replace(/<br\s*\/?>/gi, "\n").replace(/<\/?(p|div|h[1-6]|li|tr|section|article|blockquote|dd|dt)\b[^>]*>/gi, "\n");
  s = s.replace(/<[^>]+>/g, "");
  s = unescapeHtml(s).replace(/\r\n?/g, "\n");
  return s
    .split("\n")
    .map((l) => l.replace(/^[\s　 ]+|[\s　 ]+$/g, ""))
    .filter((l, i, a) => l || (i > 0 && a[i - 1]))
    .join("\n")
    .trim();
}

// Legado 的“真”：非空、不是 null，也不是 false/no/not/0。/ Legado's truthiness: non-empty, not null and not
// false/no/not/0.
export function isTrue(v) {
  if (v == null) return false;
  const s = String(v).trim();
  return !!s && !/^(null|false|no|not|0|0\.0)$/i.test(s);
}

// 数字转字符串：整数不带小数点（Rhino 的数都是 double）。/ Numbers to strings, integers without a decimal point.
export function str(v) {
  if (v == null) return "";
  if (typeof v === "number") return Number.isInteger(v) ? String(v) : String(v);
  if (typeof v === "string") return v;
  if (Array.isArray(v)) return v.map(str).join("\n");
  if (typeof v === "object") return JSON.stringify(v);
  return String(v);
}

// 宽松 JSON：单引号、没加引号的键、结尾逗号都认。/ Lenient JSON: single quotes, unquoted keys and trailing commas.
export function looseJson(text) {
  text = String(text).trim();
  try {
    return JSON.parse(text);
  } catch {}
  let i = 0;
  const ws = () => {
    while (i < text.length && /\s/.test(text[i])) i++;
  };
  const fail = () => {
    throw new Error("JSON 写得不对：" + text.slice(Math.max(0, i - 10), i + 20));
  };
  function string() {
    const q = text[i++];
    let s = "";
    while (i < text.length && text[i] !== q) {
      if (text[i] === "\\") {
        const c = text[i + 1];
        i += 2;
        if (c === "n") s += "\n";
        else if (c === "t") s += "\t";
        else if (c === "r") s += "\r";
        else if (c === "u") {
          s += String.fromCharCode(parseInt(text.slice(i, i + 4), 16));
          i += 4;
        } else s += c;
      } else s += text[i++];
    }
    if (text[i] !== q) fail();
    i++;
    return s;
  }
  function value() {
    ws();
    const c = text[i];
    if (c === "{") {
      i++;
      const o = {};
      for (;;) {
        ws();
        if (text[i] === "}") {
          i++;
          return o;
        }
        let k;
        if (text[i] === '"' || text[i] === "'") k = string();
        else {
          const m = /^[\w$一-鿿-]+/.exec(text.slice(i));
          if (!m) fail();
          k = m[0];
          i += k.length;
        }
        ws();
        if (text[i] !== ":") fail();
        i++;
        o[k] = value();
        ws();
        if (text[i] === ",") i++;
        else if (text[i] !== "}") fail();
      }
    }
    if (c === "[") {
      i++;
      const a = [];
      for (;;) {
        ws();
        if (text[i] === "]") {
          i++;
          return a;
        }
        a.push(value());
        ws();
        if (text[i] === ",") i++;
        else if (text[i] !== "]") fail();
      }
    }
    if (c === '"' || c === "'") return string();
    const m = /^(-?\d+(\.\d+)?([eE][+-]?\d+)?|true|false|null)/.exec(text.slice(i));
    if (!m) fail();
    i += m[0].length;
    return JSON.parse(m[0]);
  }
  const v = value();
  ws();
  if (i < text.length) fail();
  return v;
}

// 找和 open 配对的结束位置（跳过引号里的）。/ Find the close matching open at i, skipping quoted text.
export function matchClose(s, i, open, close) {
  let depth = 0, q = null;
  for (; i < s.length; i++) {
    const c = s[i];
    if (q) {
      if (c === "\\") i++;
      else if (c === q) q = null;
    } else if (c === '"' || c === "'") q = c;
    else if (s.startsWith(open, i)) {
      depth++;
      i += open.length - 1;
    } else if (s.startsWith(close, i)) {
      depth--;
      if (!depth) return i;
      i += close.length - 1;
    }
  }
  return -1;
}

// 给用户看的错误：code 让 server.js 按语言换说法，args 是填进去的值；message 是中文原文。
// Errors meant for users: code lets server.js word them per language, args fill them in; message is the Chinese.
export class Fail extends Error {
  constructor(code, zh, args = {}) {
    super(zh.replace(/\{(\w+)\}/g, (m, k) => (args[k] === undefined ? m : String(args[k]))));
    this.code = code;
    this.zh = zh;
    this.args = args;
  }
}
