// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源规则求值（照 Legado 书源格式的说明自己实现，没有用它的代码）：
// 1. 先按 <js>…</js> 和 @js:（只能在最后）切段，各段串行，前一段的结果是后一段的内容（JS 里是 result）。
// 2. 每段：@put:{…} 存变量；@get:{k}、{{…}}（@ $. $[ // 开头的是规则，其余是 JS）、$1 拼成字符串；## 净化。
// 3. 判断写法：@css:、@@、@XPath: 或 / 开头、@Json: 或 $. $[ 开头、内容本身是 JSON 时没前缀也当 JSONPath、
//    列表规则 : 开头是正则；其余是默认语法。
// 4. &&（合并）、||（取第一个有的）、%%（交错）；列表规则前面的 - 是倒序。
// Evaluating book source rules (implemented from the Legado book source format description, none of its code):
// 1. Split on <js>…</js> and @js: (last only); segments run in turn, each result being the next one's content (result
//    in JS).
// 2. Per segment: @put:{…} stores variables; @get:{k}, {{…}} (a rule when starting @ $. $[ //, JS otherwise) and $1 make
//    a string; ## cleans up.
// 3. The style: @css:, @@, @XPath: or a leading /, @Json: or a leading $. $[, JSONPath for unprefixed rules when the
//    content is JSON, a regex for list rules starting with :, the default syntax otherwise.
// 4. && (join), || (first non-empty), %% (interleave); a leading - reverses a list.

import { cssElements, cssStrings, defaultElements, defaultStrings, isElement, isNode, outerHtml, parseHtml, splitOutside, values } from "./dom.js";
import { jsonList, jsonQuery } from "./jsonpath.js";
import { looseJson, matchClose, str, unescapeHtml } from "./text.js";
import { xpathEval, xpathStrings } from "./xpath.js";

export class Unsupported extends Error {
  constructor(what) {
    super("unsupported: " + what);
    this.unsupported = what;
  }
}

// 正则匹配的一组（AllInOne 的一项）。/ One regex match (an AllInOne item).
export class Groups extends Array {}

// Java 正则 → JS：开头的 (?i)(?s)(?m) 变成标志。编不出来的返回 null。/ Java regex → JS: leading (?i)(?s)(?m) become
// flags. Returns null when it does not compile.
export function javaRegex(src, flags = "g") {
  let s = String(src);
  let f = flags;
  for (;;) {
    const m = /^\(\?([imsx]+)\)/.exec(s);
    if (!m) break;
    for (const c of m[1]) if (c !== "x" && !f.includes(c)) f += c;
    s = s.slice(m[0].length);
  }
  s = s.replace(/\\p\{(Punct|Space|Alpha|Digit)\}/g, (m, k) => ({ Punct: "[!-\\/:-@\\[-`{-~]", Space: "\\s", Alpha: "[A-Za-z]", Digit: "\\d" })[k]);
  try {
    return new RegExp(s, f);
  } catch {
    return null;
  }
}

function replaceJava(s, regex, repl, first) {
  const re = javaRegex(regex, first ? "" : "g");
  const r = String(repl || "").replace(/\\\$/g, "$$$$");
  if (!re) return first ? (s.includes(regex) ? regex.replace(regex, repl) : "") : s.split(regex).join(repl || "");
  if (first) {
    const m = re.exec(s);
    return m ? m[0].replace(re, r) : "";
  }
  return s.replace(re, r);
}

// 切 JS 段。/ Split into JS segments.
function splitJs(rule) {
  const out = [];
  let rest = rule;
  for (;;) {
    const lo = rest.toLowerCase();
    const a = lo.indexOf("<js>");
    const b = lo.indexOf("@js:");
    const w = lo.indexOf("@webjs:");
    if (w >= 0 && (a < 0 || w < a) && (b < 0 || w <= b)) throw new Unsupported("@webjs");
    if (a < 0 && b < 0) {
      if (rest.trim()) out.push({ rule: rest });
      return out;
    }
    if (b >= 0 && (a < 0 || b < a)) {
      if (rest.slice(0, b).trim()) out.push({ rule: rest.slice(0, b) });
      out.push({ js: rest.slice(b + 4) });
      return out;
    }
    const end = lo.indexOf("</js>", a);
    if (rest.slice(0, a).trim()) out.push({ rule: rest.slice(0, a) });
    out.push({ js: rest.slice(a + 4, end < 0 ? rest.length : end) });
    if (end < 0) return out;
    rest = rest.slice(end + 5);
  }
}

const compiledRules = new Map();
function compile(rule) {
  let c = compiledRules.get(rule);
  if (!c) {
    c = splitJs(rule);
    if (compiledRules.size > 2000) compiledRules.clear();
    compiledRules.set(rule, c);
  }
  return c;
}

function isJsonText(s) {
  if (typeof s !== "string") return false;
  const t = s.trim();
  if (!(t.startsWith("{") && t.endsWith("}")) && !(t.startsWith("[") && t.endsWith("]"))) return false;
  try {
    JSON.parse(t);
    return true;
  } catch {
    return false;
  }
}

export class Analyzer {
  // env: {js(code, vars), vars: {get, put}, chapter, book, …}
  constructor(content, { baseUrl = "", redirectUrl = "", env } = {}) {
    this.env = env;
    this.setContent(content, baseUrl);
    this.redirectUrl = redirectUrl || baseUrl;
  }

  setContent(content, baseUrl) {
    this.content = content;
    if (baseUrl !== undefined && baseUrl !== null) this.baseUrl = String(baseUrl);
    this._dom = null;
    this._json = undefined;
    return this;
  }

  child(content) {
    const a = new Analyzer(content, { baseUrl: this.baseUrl, redirectUrl: this.redirectUrl, env: this.env });
    return a;
  }

  // 把内容变成能下规则的形状：网页树、JSON 或字符串。/ Shape content for a rule: a page tree, JSON or a string.
  static asDom(c) {
    if (isNode(c)) return [c];
    if (Array.isArray(c) && c.length && c.every(isNode)) return c;
    return [parseHtml(c == null ? "" : typeof c === "string" ? c : str(c))];
  }

  static asJson(c) {
    if (typeof c === "string") {
      const t = c.trim();
      try {
        return JSON.parse(t);
      } catch {
        return looseJson(t);
      }
    }
    return c;
  }

  static isJsonContent(c) {
    if (c == null) return false;
    if (isNode(c) || c instanceof Groups) return false;
    if (Array.isArray(c)) return !c.length || !c.every(isNode);
    if (typeof c === "object") return true;
    return isJsonText(c);
  }

  // ---- 一段非 JS 规则 / One non-JS rule segment ----

  async prepare(rule, content) {
    let r = rule;
    // @put:{…}
    for (;;) {
      const i = r.toLowerCase().indexOf("@put:{");
      if (i < 0) break;
      const j = matchClose(r, i + 5, "{", "}");
      if (j < 0) break;
      const map = looseJson(r.slice(i + 5, j + 1));
      r = r.slice(0, i) + r.slice(j + 1);
      for (const [k, sub] of Object.entries(map)) this.env.vars.put(k, await this.child(content).getString(String(sub)));
    }
    // @get:{k}
    // 有 @get 的规则是拼出来的字符串，不再当规则查（同 Legado）。/ A rule with @get is a built string, not looked up as a
    // rule (as in Legado).
    let literal = false;
    r = r.replace(/@get:\{([^}]+)\}/gi, (m, k) => {
      literal = true;
      return str(this.env.vars.get(k.trim()));
    });
    // ##
    let purge = null;
    const parts = splitOutside(r, "##");
    if (parts.length > 1) {
      r = parts[0];
      purge = { regex: parts[1], repl: parts[2] || "", first: parts.length > 3 };
    }
    return { r, purge, literal };
  }

  // {{…}} 和 $1 拼字符串；没有就返回 null。/ Build the string for {{…}} and $1; null when there are none.
  async template(r, content) {
    const hasGroup = content instanceof Groups && /\$\d/.test(r);
    if (!r.includes("{{") && !hasGroup) return null;
    let out = "";
    let i = 0;
    while (i < r.length) {
      const a = r.indexOf("{{", i);
      if (a < 0) {
        out += r.slice(i);
        break;
      }
      out += r.slice(i, a);
      const b = matchClose(r, a, "{{", "}}");
      if (b < 0) {
        out += r.slice(a);
        break;
      }
      const inner = r.slice(a + 2, b).trim();
      if (/^(@|\$\.|\$\[|\/\/)/.test(inner)) out += await this.child(content).getString(inner);
      else out += str(await this.env.js(inner, { result: content, analyzer: this.child(content) }));
      i = b + 2;
    }
    if (content instanceof Groups) out = out.replace(/\$(\d+)/g, (m, n) => (content[+n] === undefined ? m : content[+n] || ""));
    return out;
  }

  modeOf(r, content, list) {
    const lo = r.slice(0, 7).toLowerCase();
    if (lo.startsWith("@css:")) return ["css", r.slice(5)];
    if (r.startsWith("@@")) return ["default", r.slice(2)];
    if (lo.startsWith("@xpath:")) return ["xpath", r.slice(7)];
    if (lo.startsWith("@json:")) return ["json", r.slice(6)];
    if (r.startsWith("/")) return ["xpath", r];
    if (r.startsWith("$.") || r.startsWith("$[")) return ["json", r];
    if (list && r.startsWith(":")) return ["regex", r.slice(1)];
    if (Analyzer.isJsonContent(content)) return ["json", r];
    return ["default", r];
  }

  // 按 && || %% 切开（只认第一种出现的）。/ Split on && || %% (whichever comes first).
  static ops(r) {
    for (const op of ["&&", "||", "%%"]) {
      const parts = splitOutside(r, op);
      if (parts.length > 1) return { op, parts: parts.map((p) => p.trim()).filter(Boolean) };
    }
    return { op: null, parts: [r.trim()] };
  }

  static combine(op, lists) {
    if (!op) return lists[0] || [];
    if (op === "||") return lists.find((l) => l.length) || [];
    if (op === "&&") return lists.flat();
    const out = [];
    const n = Math.max(0, ...lists.map((l) => l.length));
    for (let i = 0; i < n; i++) for (const l of lists) if (i < l.length) out.push(l[i]);
    return out;
  }

  // 一段规则取字符串列表。/ One rule segment to a list of strings.
  stringsOf(mode, r, content) {
    const { op, parts } = Analyzer.ops(r);
    const lists = parts.map((p) => {
      if (mode === "json") {
        const data = Analyzer.asJson(content);
        // {$.x} 嵌在字符串里。/ {$.x} inside a string.
        if (/\{\$\./.test(p) && !/^\$/.test(p)) return [p.replace(/\{(\$\.[^}]+)\}/g, (m, q) => str(jsonQuery(data, q)))];
        const v = jsonQuery(data, /^[$@]/.test(p) ? p : "$." + p);
        if (v === undefined || v === null) return [];
        return Array.isArray(v) ? v.map(str) : [str(v)];
      }
      const roots = Analyzer.asDom(content);
      if (mode === "xpath") return xpathStrings(roots, p);
      if (mode === "css") return cssStrings(roots, p);
      return defaultStrings(roots, p);
    });
    return Analyzer.combine(op, lists).filter((s) => s !== "");
  }

  elementsOf(mode, r, content) {
    const { op, parts } = Analyzer.ops(r);
    const lists = parts.map((p) => {
      if (mode === "json") return jsonList(Analyzer.asJson(content), /^[$@]/.test(p) ? p : "$." + p);
      if (mode === "regex") return regexAll(typeof content === "string" ? content : isNode(content) ? outerHtml(content) : str(content), p);
      const roots = Analyzer.asDom(content);
      if (mode === "xpath") return xpathEval(roots, p).filter(isElement);
      if (mode === "css") return cssElements(roots, p);
      return defaultElements(roots, p);
    });
    return Analyzer.combine(op, lists);
  }

  // ---- 对外 / Public ----

  async getString(rule, { isUrl = false, unescape = true } = {}) {
    if (rule == null || !String(rule).trim()) return isUrl ? this.baseUrl : "";
    let result = this.content;
    for (const seg of compile(String(rule))) {
      if (seg.js !== undefined) {
        result = await this.env.js(seg.js, { result, analyzer: this.child(result) });
        continue;
      }
      const { r, purge, literal } = await this.prepare(seg.rule, result);
      let s = await this.template(r, result);
      if (s === null && literal) s = r;
      if (s === null) {
        if (!r.trim()) s = str(result instanceof Groups ? result[0] : isNode(result) ? outerHtml(result) : result);
        else {
          const [mode, body] = this.modeOf(r.trim(), result, false);
          const list = mode === "regex" ? [] : this.stringsOf(mode, body, result);
          s = isUrl ? list[0] || "" : list.join("\n");
        }
      }
      if (purge) s = replaceJava(s, purge.regex, purge.repl, purge.first);
      result = s;
    }
    let s = Array.isArray(result) && !(result instanceof Groups) ? result.map((x) => (isNode(x) ? outerHtml(x) : str(x))).join("\n") : isNode(result) ? outerHtml(result) : str(result);
    if (unescape && s.includes("&")) s = unescapeHtml(s);
    if (isUrl) return s.trim() ? absUrl(this.redirectUrl || this.baseUrl, s.trim()) : this.baseUrl;
    return s;
  }

  async getStringList(rule, { isUrl = false } = {}) {
    if (rule == null || !String(rule).trim()) return [];
    let result = this.content;
    const segs = compile(String(rule));
    let list = null;
    for (let k = 0; k < segs.length; k++) {
      const seg = segs[k];
      list = null;
      if (seg.js !== undefined) {
        result = await this.env.js(seg.js, { result, analyzer: this.child(result) });
        continue;
      }
      const { r, purge } = await this.prepare(seg.rule, result);
      const s = await this.template(r, result);
      if (s !== null) list = [s];
      else {
        const [mode, body] = this.modeOf(r.trim(), result, false);
        list = mode === "regex" ? [] : this.stringsOf(mode, body, result);
      }
      if (purge) list = list.map((x) => replaceJava(x, purge.regex, purge.repl, purge.first));
      result = list.join("\n");
    }
    if (!list) {
      if (Array.isArray(result)) list = result.map((x) => (isNode(x) ? outerHtml(x) : str(x)));
      else list = str(result).split("\n");
    }
    list = list.map((s) => (s.includes("&") ? unescapeHtml(s) : s)).map((s) => s.trim()).filter(Boolean);
    if (isUrl) list = [...new Set(list.map((s) => absUrl(this.redirectUrl || this.baseUrl, s)))];
    return list;
  }

  async getElements(rule) {
    if (rule == null || !String(rule).trim()) return [];
    let rr = String(rule).trim();
    let reverse = false;
    if (rr.startsWith("-")) {
      reverse = true;
      rr = rr.slice(1);
    } else if (rr.startsWith("+")) rr = rr.slice(1);
    let result = this.content;
    let out = null;
    for (const seg of compile(rr)) {
      out = null;
      if (seg.js !== undefined) {
        result = await this.env.js(seg.js, { result, analyzer: this.child(result) });
        continue;
      }
      const { r } = await this.prepare(seg.rule, result);
      const [mode, body] = this.modeOf(r.trim(), result, true);
      out = this.elementsOf(mode, body, result);
      result = out;
    }
    if (!out) {
      if (typeof result === "string") {
        const t = result.trim();
        if (isJsonText(t)) {
          const v = JSON.parse(t);
          out = Array.isArray(v) ? v : [v];
        } else out = t ? [result] : [];
      } else if (Array.isArray(result)) out = result;
      else out = result == null ? [] : [result];
    }
    // 同一个元素只留一次。/ Keep each element once.
    const seen = new Set();
    out = out.filter((x) => (x && typeof x === "object" ? (seen.has(x) ? false : (seen.add(x), true)) : x !== "" && x != null));
    return reverse ? out.reverse() : out;
  }

  async getElement(rule) {
    return (await this.getElements(rule))[0];
  }
}

// 正则 AllInOne：&& 串起来，前一个的匹配拼起来给下一个。/ Regex AllInOne: chained by &&, each feeding its joined
// matches to the next.
function regexAll(text, rule) {
  const res = rule.split("&&");
  let cur = String(text);
  for (let i = 0; i < res.length; i++) {
    const re = javaRegex(res[i], "g");
    if (!re) throw new Error("正则写得不对：" + res[i]);
    const ms = [...cur.matchAll(re)];
    if (i === res.length - 1) return ms.map((m) => Groups.from(m.map((x) => (x == null ? "" : x))));
    cur = ms.map((m) => m[0]).join("");
  }
  return [];
}

// Java URL(base, rel) 的意思：base 后面的 ,{…} 先去掉；javascript: 不算。/ Java URL(base, rel): drop ,{…} from base
// first; javascript: links count as none.
export function absUrl(base, rel) {
  rel = String(rel).trim();
  if (!rel || /^javascript:/i.test(rel)) return "";
  if (/^(data|blob):/i.test(rel)) return rel;
  const opt = /\s*,\s*(?=\{)/.exec(rel);
  const tail = opt ? rel.slice(opt.index) : "";
  const head = opt ? rel.slice(0, opt.index) : rel;
  const b = String(base || "").split(/\s*,\s*(?=\{)/)[0];
  try {
    return new URL(head, b || undefined).href + tail;
  } catch {
    return rel;
  }
}

export { values };
