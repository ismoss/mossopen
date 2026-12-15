// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源 JS 里 java.* 的编码和加解密，在宿主用 Node 的 crypto 算（隔离环境里只拿到结果）。Java 的写法
// "AES/CBC/PKCS5Padding" 换成 Node 的算法名；单 DES 用三重 DES 三把同样的钥匙算（OpenSSL 3 默认不给单 DES）。
// Encoding and crypto for java.* in source JS, computed on the host with Node's crypto (the sandbox only gets results).
// Java names like "AES/CBC/PKCS5Padding" map to Node algorithms; single DES runs as triple DES with the same key thrice
// (OpenSSL 3 offers no single DES by default).

import { createCipheriv, createDecipheriv, createHash, createHmac } from "node:crypto";
import { decodeBytes, gbkEncode } from "./text.js";

// 隔离环境里的字节是 Java 那样的有符号数数组。/ Bytes in the sandbox are signed number arrays, as in Java.
export const toSigned = (buf) => Array.from(buf, (b) => (b > 127 ? b - 256 : b));
export function toBuf(v, charset) {
  if (v == null) return Buffer.alloc(0);
  if (Array.isArray(v)) return Buffer.from(v.map((b) => b & 0xff));
  if (Buffer.isBuffer(v)) return v;
  return strBytes(String(v), charset);
}

export function strBytes(s, charset) {
  const cs = String(charset || "utf-8").toLowerCase();
  if (["gbk", "gb2312", "gb18030"].includes(cs)) return gbkEncode(s);
  if (cs === "iso-8859-1" || cs === "latin1") return Buffer.from(s, "latin1");
  if (cs === "utf-16" || cs === "utf-16le") return Buffer.from(s, "utf16le");
  return Buffer.from(s, "utf8");
}

export const bytesStr = (buf, charset) => decodeBytes(buf, charset || "utf-8");

function cipherName(transformation, keyLen) {
  const [alg0, mode0 = "ECB", pad0 = "PKCS5Padding"] = String(transformation || "AES").split("/");
  const alg = alg0.toUpperCase();
  const mode = mode0.toUpperCase();
  const pad = !/^nopadding$/i.test(pad0);
  if (alg === "AES") {
    const bits = keyLen * 8;
    if (![128, 192, 256].includes(bits)) throw new Error("AES 钥匙长度不对（" + keyLen + " 字节）");
    return { name: "aes-" + bits + "-" + mode.toLowerCase(), pad, mode, block: 16 };
  }
  if (alg === "DES") return { name: "des-ede3-" + mode.toLowerCase(), pad, mode, block: 8, single: true };
  if (alg === "DESEDE" || alg === "TRIPLEDES" || alg === "3DES") return { name: "des-ede3-" + mode.toLowerCase(), pad, mode, block: 8 };
  throw new Error("不支持的加密算法：" + transformation);
}

function keyFor(c, key) {
  if (c.single) return Buffer.concat([key.subarray(0, 8), key.subarray(0, 8), key.subarray(0, 8)]);
  if (c.block === 8 && key.length === 16) return Buffer.concat([key, key.subarray(0, 8)]);
  if (c.block === 8) return key.subarray(0, 24);
  return key;
}

export function symmetric(encrypt, transformation, key, iv, data) {
  key = toBuf(key);
  const c = cipherName(transformation, key.length);
  const k = keyFor(c, key);
  let ivb = c.mode === "ECB" ? null : toBuf(iv).subarray(0, c.block);
  if (ivb && ivb.length < c.block) ivb = Buffer.concat([ivb, Buffer.alloc(c.block - ivb.length)]);
  const f = encrypt ? createCipheriv(c.name, k, ivb) : createDecipheriv(c.name, k, ivb);
  f.setAutoPadding(c.pad);
  let input = toBuf(data);
  if (!c.pad && encrypt && input.length % c.block) input = Buffer.concat([input, Buffer.alloc(c.block - (input.length % c.block))]);
  return Buffer.concat([f.update(input), f.final()]);
}

// hutool 的 decryptStr：输入是十六进制或 Base64 都认。/ hutool's decryptStr: hex or Base64 input.
export function hexOrBase64(s) {
  if (Array.isArray(s)) return toBuf(s);
  s = String(s).trim();
  if (/^[0-9a-fA-F]+$/.test(s) && s.length % 2 === 0) return Buffer.from(s, "hex");
  return Buffer.from(s.replace(/-/g, "+").replace(/_/g, "/"), "base64");
}

export function digest(alg, data) {
  const a = String(alg || "MD5").toLowerCase().replace(/^sha-?/, "sha").replace(/-/g, "");
  return createHash(a === "sha" ? "sha1" : a).update(toBuf(data)).digest();
}

export function hmac(alg, key, data) {
  const a = String(alg || "HmacSHA256").toLowerCase().replace(/^hmac/, "").replace(/-/g, "");
  return createHmac(a, toBuf(key)).update(toBuf(data)).digest();
}

// Java URLEncoder.encode：空格变 +。/ Java URLEncoder.encode: spaces become +.
export function urlEncode(s, charset) {
  const bytes = strBytes(String(s), charset);
  let out = "";
  for (const b of bytes) {
    const c = String.fromCharCode(b);
    if (/[A-Za-z0-9.\-*_]/.test(c)) out += c;
    else if (c === " ") out += "+";
    else out += "%" + b.toString(16).toUpperCase().padStart(2, "0");
  }
  return out;
}

// Java SimpleDateFormat 常用的几个字母。/ The common letters of Java's SimpleDateFormat.
export function formatTime(ms, fmt = "yyyy/MM/dd HH:mm", offsetHours) {
  const d0 = new Date(Number(ms));
  if (isNaN(d0)) return "";
  const off = offsetHours == null ? -d0.getTimezoneOffset() : Number(offsetHours) * 60;
  const d = new Date(d0.getTime() + off * 60e3);
  const p = (n, w = 2) => String(n).padStart(w, "0");
  const map = { yyyy: d.getUTCFullYear(), yy: p(d.getUTCFullYear() % 100), MM: p(d.getUTCMonth() + 1), M: d.getUTCMonth() + 1, dd: p(d.getUTCDate()), d: d.getUTCDate(), HH: p(d.getUTCHours()), H: d.getUTCHours(), mm: p(d.getUTCMinutes()), m: d.getUTCMinutes(), ss: p(d.getUTCSeconds()), s: d.getUTCSeconds(), SSS: p(d.getUTCMilliseconds(), 3) };
  return String(fmt).replace(/yyyy|yy|MM|M|dd|d|HH|H|mm|m|ss|s|SSS/g, (k) => String(map[k]));
}

export { bytesStr as bytesToStr };
