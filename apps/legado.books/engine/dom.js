// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 网页树（htmlparser2）和书源的两种网页规则：“默认语法”（class.x@tag.a.0@href 这种，照 Legado 书源格式的说明自己实现）
// 和 @css:。取值方式 text、textNodes、ownText、html、all 和属性名。
// The page tree (htmlparser2) and the two page rule styles of book sources: the "default syntax" (class.x@tag.a.0@href,
// implemented from the Legado book source format description) and @css:. Values: text, textNodes, ownText, html, all
// and attribute names.

let L = null;
export function useLibs(libs) {
  L = libs;
}

export const isNode = (v) => !!v && typeof v === "object" && typeof v.type === "string" && ("parent" in v || "children" in v);
export const isElement = (n) => !!n && (n.type === "tag" || n.type === "script" || n.type === "style");

export function parseHtml(html) {
  return L.parseDocument(String(html), { decodeEntities: true, lowerCaseTags: true, lowerCaseAttributeNames: true });
}

const BLOCK = new Set(["p", "div", "br", "li", "ul", "ol", "tr", "td", "th", "h1", "h2", "h3", "h4", "h5", "h6", "dd", "dt", "dl", "table", "section", "article", "header", "footer", "blockquote", "pre"]);

// jsoup 的 text()：所有文字、空白合并成一个空格、去首尾。/ jsoup's text(): all text, whitespace collapsed, trimmed.
export function textOf(n) {
  const parts = [];
  const walk = (x) => {
    if (x.type === "text") parts.push(x.data);
    else if (isElement(x) || x.type === "root") {
      if (x.name === "script" || x.name === "style") return;
      const block = BLOCK.has(x.name);
      if (block) parts.push(" ");
      for (const c of x.children || []) walk(c);
      if (block) parts.push(" ");
    } else if (x.type === "attr") parts.push(x.value);
  };
  walk(n);
  return parts.join("").replace(/[\s ]+/g, " ").trim();
}

export function ownText(n) {
  return (n.children || []).filter((c) => c.type === "text").map((c) => c.data).join("").replace(/[\s ]+/g, " ").trim();
}

export function textNodes(n) {
  return (n.children || []).filter((c) => c.type === "text").map((c) => c.data.trim()).filter(Boolean).join("\n");
}

export function outerHtml(n) {
  if (n.type === "attr") return n.value;
  if (n.type === "text") return n.data;
  return L.DomUtils.getOuterHTML(n, { decodeEntities: false });
}

export function innerHtml(n) {
  return L.DomUtils.getInnerHTML(n, { decodeEntities: false });
}

export function attr(n, name) {
  return (n.attribs && n.attribs[String(name).toLowerCase()]) || "";
}

// 自己加所有后代元素（jsoup 的 getElementsBy… 包括自己）。/ Self and all descendant elements (jsoup's getElementsBy…
// include the element itself).
function selfAndDescendants(n, test) {
  const out = [];
  if (isElement(n) && test(n)) out.push(n);
  out.push(...L.DomUtils.findAll(test, n.children || []));
  return out;
}

// css-select 不查根自己；jsoup 的 select 会查。/ css-select skips the root itself; jsoup's select includes it.
export function cssSelect(n, sel) {
  const out = [];
  try {
    if (isElement(n) && L.is(n, sel)) out.push(n);
    for (const e of L.selectAll(sel, n)) if (e !== n) out.push(e);
  } catch (e) {
    throw new Error("CSS 选择器写得不对：" + sel);
  }
  return out;
}

// 按不在括号、引号里的分隔符切开。/ Split on a separator outside brackets and quotes.
export function splitOutside(s, sep) {
  const out = [];
  let depth = 0, q = null, last = 0;
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (q) {
      if (c === "\\") i++;
      else if (c === q) q = null;
      continue;
    }
    if (c === '"' || c === "'") q = c;
    else if (c === "[" || c === "(" || c === "{") depth++;
    else if (c === "]" || c === ")" || c === "}") depth--;
    else if (!depth && s.startsWith(sep, i)) {
      out.push(s.slice(last, i));
      last = i + sep.length;
      i += sep.length - 1;
    }
  }
  out.push(s.slice(last));
  return out;
}

// 索引：.0、!0、.-1:2（旧写法，列出位置）；[1,3:-2:2]、[!0]、[-1:0]（新写法，区间含两头）。/ Indexes: .0, !0, .-1:2
// (old style, listed positions); [1,3:-2:2], [!0], [-1:0] (new style, ranges inclusive at both ends).
function parseIndex(seg) {
  let m = /^(.*)\[(!?)([-\d:,\s]*)\]$/.exec(seg);
  if (m && m[3].trim() && /\d/.test(m[3])) {
    const parts = m[3].split(",").map((p) => p.trim()).filter(Boolean).map((p) => {
      if (!p.includes(":")) return { i: parseInt(p, 10) };
      const [a, b, c] = p.split(":").map((x) => x.trim());
      return { range: [a === "" ? null : parseInt(a, 10), b === "" || b == null ? null : parseInt(b, 10), c ? parseInt(c, 10) : 1] };
    });
    return { name: m[1], exclude: !!m[2], parts };
  }
  m = /^(.*?)([.!])(-?\d+(?::-?\d+)*)$/.exec(seg);
  if (m && m[1]) return { name: m[1], exclude: m[2] === "!", parts: m[3].split(":").map((x) => ({ i: parseInt(x, 10) })) };
  return { name: seg, exclude: false, parts: null };
}

function applyIndex(list, idx) {
  if (!idx.parts) return list;
  const n = list.length;
  const pos = [];
  for (const p of idx.parts) {
    if (p.range) {
      let [a, b, step] = p.range;
      a = a == null ? 0 : a < 0 ? n + a : a;
      b = b == null ? n - 1 : b < 0 ? n + b : b;
      step = Math.abs(step || 1);
      if (a <= b) for (let i = a; i <= b; i += step) pos.push(i);
      else for (let i = a; i >= b; i -= step) pos.push(i);
    } else pos.push(p.i < 0 ? n + p.i : p.i);
  }
  if (idx.exclude) {
    const drop = new Set(pos);
    return list.filter((_, i) => !drop.has(i));
  }
  return pos.filter((i) => i >= 0 && i < n).map((i) => list[i]);
}

function selectOne(n, seg) {
  const idx = parseIndex(seg.trim());
  const name = idx.name;
  let found;
  const dot = name.indexOf(".");
  const type = dot > 0 ? name.slice(0, dot) : name;
  const arg = dot > 0 ? name.slice(dot + 1) : "";
  if (name === "children") found = (n.children || []).filter(isElement);
  else if (type === "class" && arg) {
    const want = arg.split(/[\s.]+/).filter(Boolean);
    found = selfAndDescendants(n, (e) => {
      const cls = ` ${(e.attribs && e.attribs.class) || ""} `.replace(/\s+/g, " ");
      return want.every((w) => cls.includes(` ${w} `));
    });
  } else if (type === "tag" && arg) {
    const t = arg.toLowerCase();
    found = selfAndDescendants(n, (e) => e.name === t);
  } else if (type === "id" && arg) {
    found = selfAndDescendants(n, (e) => e.attribs && e.attribs.id === arg).slice(0, 1);
  } else if (type === "text" && arg) {
    found = selfAndDescendants(n, (e) => ownText(e).includes(arg));
  } else found = cssSelect(n, name);
  return applyIndex(found, idx);
}

// 默认语法取元素：一段段往下选。/ Default syntax to elements: select segment by segment.
export function defaultElements(roots, rule) {
  let cur = roots;
  for (const seg of splitOutside(rule, "@")) {
    if (!seg.trim()) continue;
    const next = [];
    for (const n of cur) next.push(...selectOne(n, seg));
    cur = next;
  }
  return cur;
}

// 一个元素按取值方式变成字符串。/ One node to a string by the value name.
export function valueOf(n, how) {
  if (n.type === "attr") return n.value;
  if (n.type === "text") return n.data;
  switch (how) {
    case "text":
      return textOf(n);
    case "textNodes":
      return textNodes(n);
    case "ownText":
      return ownText(n);
    case "html":
      return outerHtml(n).replace(/<(script|style)\b[\s\S]*?<\/\1>/gi, "");
    case "all":
      return outerHtml(n);
    default:
      return attr(n, how);
  }
}

export function values(nodes, how) {
  const out = [];
  const seen = new Set();
  const isAttr = !["text", "textNodes", "ownText", "html", "all"].includes(how);
  for (const n of nodes) {
    const v = valueOf(n, how);
    if (!v) continue;
    if (isAttr) {
      if (seen.has(v)) continue;
      seen.add(v);
    }
    out.push(v);
  }
  return out;
}

// 默认语法取字符串：最后一段是取值方式。/ Default syntax to strings: the last segment names the value.
export function defaultStrings(roots, rule) {
  const segs = splitOutside(rule, "@");
  const how = segs.pop().trim();
  const nodes = segs.length ? defaultElements(roots, segs.join("@")) : roots;
  return values(nodes, how);
}

// @css:选择器@取值方式（取元素时整个是选择器）。/ @css:selector@value (all selector when picking elements).
export function cssElements(roots, sel) {
  const out = [];
  for (const n of roots) out.push(...cssSelect(n, sel.trim()));
  return out;
}

export function cssStrings(roots, rule) {
  const segs = splitOutside(rule, "@");
  if (segs.length < 2) return values(cssElements(roots, rule), "text");
  const how = segs.pop().trim();
  return values(cssElements(roots, segs.join("@")), how);
}
