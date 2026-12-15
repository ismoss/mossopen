// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源常用的那部分 XPath 1.0，在 htmlparser2 的树上求值：路径、// 、轴、谓词（位置、比较、and/or）、常用函数、并集 |。
// The part of XPath 1.0 book sources use, evaluated on the htmlparser2 tree: paths, //, axes, predicates (positions,
// comparisons, and/or), the common functions and the union |.

import { isElement, outerHtml } from "./dom.js";

function tokenize(s) {
  const toks = [];
  let i = 0;
  while (i < s.length) {
    const c = s[i];
    if (/\s/.test(c)) {
      i++;
      continue;
    }
    if (s.startsWith("//", i)) toks.push({ t: "//" }), (i += 2);
    else if (s.startsWith("..", i)) toks.push({ t: ".." }), (i += 2);
    else if (s.startsWith("::", i)) toks.push({ t: "::" }), (i += 2);
    else if (s.startsWith("!=", i) || s.startsWith("<=", i) || s.startsWith(">=", i)) toks.push({ t: s.slice(i, i + 2) }), (i += 2);
    else if ("/[]()@,|=<>+-*".includes(c)) toks.push({ t: c }), i++;
    else if (c === "." && !/\d/.test(s[i + 1] || "")) toks.push({ t: "." }), i++;
    else if (c === '"' || c === "'") {
      const j = s.indexOf(c, i + 1);
      if (j < 0) throw new Error("XPath 引号没配对");
      toks.push({ t: "str", v: s.slice(i + 1, j) });
      i = j + 1;
    } else if (/[\d.]/.test(c)) {
      const m = /^\d*\.?\d+/.exec(s.slice(i));
      toks.push({ t: "num", v: parseFloat(m[0]) });
      i += m[0].length;
    } else {
      const m = /^[\wÀ-￿][\wÀ-￿.-]*(:\*|:[\w-]+)?/.exec(s.slice(i));
      if (!m) throw new Error("XPath 看不懂：" + s.slice(i, i + 10));
      toks.push({ t: "name", v: m[0] });
      i += m[0].length;
    }
  }
  return toks;
}

const AXES = new Set(["child", "descendant", "descendant-or-self", "self", "parent", "ancestor", "ancestor-or-self", "following-sibling", "preceding-sibling", "attribute", "following", "preceding"]);

function parse(src) {
  const toks = tokenize(src);
  let p = 0;
  const peek = (o = 0) => toks[p + o];
  const is = (t, o = 0) => toks[p + o] && toks[p + o].t === t;
  const isName = (v, o = 0) => toks[p + o] && toks[p + o].t === "name" && toks[p + o].v === v;
  const take = (t) => {
    if (!is(t)) throw new Error("XPath 写得不对（" + src + "）");
    return toks[p++];
  };

  function expr() {
    return orExpr();
  }
  function bin(next, ops) {
    let l = next();
    for (;;) {
      const tk = peek();
      if (!tk) return l;
      const op = tk.t === "name" ? tk.v : tk.t;
      if (!ops.includes(op) || (tk.t === "name" && !["and", "or", "div", "mod"].includes(op))) return l;
      p++;
      l = { op, l, r: next() };
    }
  }
  const orExpr = () => bin(andExpr, ["or"]);
  const andExpr = () => bin(eqExpr, ["and"]);
  const eqExpr = () => bin(relExpr, ["=", "!="]);
  const relExpr = () => bin(addExpr, ["<", ">", "<=", ">="]);
  const addExpr = () => bin(mulExpr, ["+", "-"]);
  const mulExpr = () => bin(unary, ["*", "div", "mod"]);
  function unary() {
    if (is("-")) {
      p++;
      return { op: "neg", l: unary() };
    }
    return union();
  }
  function union() {
    let l = pathExpr();
    while (is("|")) {
      p++;
      l = { op: "|", l, r: pathExpr() };
    }
    return l;
  }
  function pathExpr() {
    const tk = peek();
    const isPrimary = tk && (tk.t === "str" || tk.t === "num" || tk.t === "(" || (tk.t === "name" && is("(", 1) && !["text", "node", "comment"].includes(tk.v)));
    if (isPrimary) {
      let e;
      if (tk.t === "str" || tk.t === "num") e = { op: "lit", v: tk.v }, p++;
      else if (tk.t === "(") {
        p++;
        e = expr();
        take(")");
      } else {
        p += 2;
        const args = [];
        if (!is(")")) {
          args.push(expr());
          while (is(",")) p++, args.push(expr());
        }
        take(")");
        e = { op: "fn", name: tk.v, args };
      }
      const preds = predicates();
      if (preds.length) e = { op: "filter", e, preds };
      if (is("/") || is("//")) {
        const steps = relPath();
        return { op: "path", from: e, steps };
      }
      return e;
    }
    return locationPath();
  }
  function locationPath() {
    if (is("/")) {
      p++;
      const tk = peek();
      const more = tk && (tk.t === "name" || tk.t === "*" || tk.t === "@" || tk.t === "." || tk.t === "..");
      return { op: "path", abs: true, steps: more ? relPath(true) : [] };
    }
    if (is("//")) return { op: "path", abs: true, steps: relPath() };
    return { op: "path", steps: relPath(true) };
  }
  function relPath(noLead) {
    const steps = [];
    if (!noLead) {
      if (is("//")) {
        p++;
        steps.push({ axis: "descendant-or-self", test: { node: true }, preds: [] });
      } else if (is("/")) p++;
    }
    steps.push(step());
    for (;;) {
      if (is("//")) {
        p++;
        steps.push({ axis: "descendant-or-self", test: { node: true }, preds: [] });
        steps.push(step());
      } else if (is("/")) {
        p++;
        steps.push(step());
      } else return steps;
    }
  }
  function step() {
    if (is(".")) return p++, { axis: "self", test: { node: true }, preds: [] };
    if (is("..")) return p++, { axis: "parent", test: { node: true }, preds: [] };
    let axis = "child";
    if (is("@")) {
      p++;
      axis = "attribute";
    } else if (is("name") && is("::", 1) && AXES.has(peek().v)) {
      axis = peek().v;
      p += 2;
    }
    let test;
    if (is("*")) {
      p++;
      test = { any: true };
    } else if (is("name") && is("(", 1)) {
      const n = peek().v;
      p += 2;
      take(")");
      test = n === "text" ? { text: true } : n === "comment" ? { comment: true } : { node: true };
    } else test = { name: take("name").v.toLowerCase() };
    return { axis, test, preds: predicates() };
  }
  function predicates() {
    const out = [];
    while (is("[")) {
      p++;
      out.push(expr());
      take("]");
    }
    return out;
  }
  const e = expr();
  if (p < toks.length) throw new Error("XPath 写得不对（" + src + "）");
  return e;
}

/* ---- 求值 / Evaluation ---- */

function attrNodes(n) {
  if (!n.attribs) return [];
  return Object.entries(n.attribs).map(([name, value]) => ({ type: "attr", name, value, parent: n }));
}

function descendants(n, out) {
  for (const c of n.children || []) {
    out.push(c);
    descendants(c, out);
  }
  return out;
}

function axisNodes(n, axis) {
  switch (axis) {
    case "child":
      return n.children || [];
    case "descendant":
      return descendants(n, []);
    case "descendant-or-self":
      return [n, ...descendants(n, [])];
    case "self":
      return [n];
    case "parent":
      return n.parent ? [n.parent] : [];
    case "ancestor":
    case "ancestor-or-self": {
      const out = axis === "ancestor-or-self" ? [n] : [];
      for (let x = n.parent; x; x = x.parent) out.push(x);
      return out;
    }
    case "following-sibling": {
      const sib = n.parent ? n.parent.children : [];
      return sib.slice(sib.indexOf(n) + 1);
    }
    case "preceding-sibling": {
      const sib = n.parent ? n.parent.children : [];
      return sib.slice(0, sib.indexOf(n)).reverse();
    }
    case "attribute":
      return attrNodes(n);
    default:
      return [];
  }
}

function matches(n, test, axis) {
  if (test.node) return true;
  if (test.text) return n.type === "text";
  if (test.comment) return n.type === "comment";
  if (axis === "attribute") return n.type === "attr" && (test.any || n.name === test.name);
  if (!isElement(n)) return false;
  return test.any || n.name === test.name;
}

export function stringValue(n) {
  if (n == null) return "";
  if (n.type === "attr") return n.value;
  if (n.type === "text" || n.type === "comment") return n.data;
  let s = "";
  const walk = (x) => {
    if (x.type === "text") s += x.data;
    for (const c of x.children || []) walk(c);
  };
  walk(n);
  return s;
}

const toStr = (v) => (Array.isArray(v) ? (v.length ? stringValue(v[0]) : "") : typeof v === "number" ? (Number.isInteger(v) ? String(v) : String(v)) : String(v));
const toNum = (v) => (Array.isArray(v) || typeof v === "string" ? (toStr(v).trim() === "" ? NaN : Number(toStr(v))) : Number(v));
const toBool = (v) => (Array.isArray(v) ? v.length > 0 : typeof v === "string" ? v.length > 0 : typeof v === "number" ? v !== 0 && !isNaN(v) : !!v);

function compare(op, a, b) {
  const cmp = (x, y) => {
    if (op === "=" || op === "!=") {
      const eq = typeof x === "boolean" || typeof y === "boolean" ? toBool(x) === toBool(y) : typeof x === "number" || typeof y === "number" ? toNum(x) === toNum(y) : toStr(x) === toStr(y);
      return op === "=" ? eq : !eq;
    }
    const nx = toNum(x), ny = toNum(y);
    return op === "<" ? nx < ny : op === ">" ? nx > ny : op === "<=" ? nx <= ny : nx >= ny;
  };
  if (Array.isArray(a)) return a.some((n) => (Array.isArray(b) ? b.some((m) => cmp(stringValue(n), stringValue(m))) : cmp(typeof b === "number" ? toNum(stringValue(n)) : stringValue(n), b)));
  if (Array.isArray(b)) return b.some((m) => cmp(a, typeof a === "number" ? toNum(stringValue(m)) : stringValue(m)));
  return cmp(a, b);
}

function uniq(list) {
  const seen = new Set();
  return list.filter((n) => (seen.has(n) ? false : (seen.add(n), true)));
}

function evalPreds(nodes, preds) {
  for (const pr of preds) {
    const size = nodes.length;
    nodes = nodes.filter((n, i) => {
      const v = ev(pr, { node: n, pos: i + 1, size });
      return typeof v === "number" ? v === i + 1 : toBool(v);
    });
  }
  return nodes;
}

function evalSteps(start, steps) {
  let cur = start;
  for (const st of steps) {
    const next = [];
    for (const n of cur) next.push(...evalPreds(axisNodes(n, st.axis).filter((x) => matches(x, st.test, st.axis)), st.preds));
    cur = uniq(next);
  }
  return cur;
}

const FN = {
  last: (c) => c.size,
  position: (c) => c.pos,
  count: (c, a) => (Array.isArray(a) ? a.length : 0),
  string: (c, a) => (a === undefined ? stringValue(c.node) : toStr(a)),
  "normalize-space": (c, a) => (a === undefined ? stringValue(c.node) : toStr(a)).replace(/\s+/g, " ").trim(),
  concat: (c, ...a) => a.map(toStr).join(""),
  contains: (c, a, b) => toStr(a).includes(toStr(b)),
  "starts-with": (c, a, b) => toStr(a).startsWith(toStr(b)),
  "ends-with": (c, a, b) => toStr(a).endsWith(toStr(b)),
  "substring-before": (c, a, b) => {
    const s = toStr(a), i = s.indexOf(toStr(b));
    return i < 0 ? "" : s.slice(0, i);
  },
  "substring-after": (c, a, b) => {
    const s = toStr(a), t = toStr(b), i = s.indexOf(t);
    return i < 0 ? "" : s.slice(i + t.length);
  },
  substring: (c, a, b, d) => {
    const s = toStr(a), st = Math.round(toNum(b)) - 1;
    return d === undefined ? s.slice(Math.max(0, st)) : s.slice(Math.max(0, st), Math.max(0, st + Math.round(toNum(d))));
  },
  "string-length": (c, a) => (a === undefined ? stringValue(c.node) : toStr(a)).length,
  translate: (c, a, b, d) => {
    const from = toStr(b), to = toStr(d);
    return [...toStr(a)].map((ch) => {
      const i = from.indexOf(ch);
      return i < 0 ? ch : to[i] || "";
    }).join("");
  },
  not: (c, a) => !toBool(a),
  true: () => true,
  false: () => false,
  boolean: (c, a) => toBool(a),
  number: (c, a) => toNum(a === undefined ? stringValue(c.node) : a),
  name: (c, a) => {
    const n = Array.isArray(a) ? a[0] : c.node;
    return n ? n.name || "" : "";
  },
  "local-name": (c, a) => FN.name(c, a),
  sum: (c, a) => (Array.isArray(a) ? a.reduce((s, n) => s + toNum(stringValue(n)), 0) : 0),
  floor: (c, a) => Math.floor(toNum(a)),
  ceiling: (c, a) => Math.ceil(toNum(a)),
  round: (c, a) => Math.round(toNum(a)),
};

function rootOf(n) {
  while (n.parent) n = n.parent;
  return n;
}

function ev(e, c) {
  switch (e.op) {
    case "lit":
      return e.v;
    case "path": {
      let start;
      if (e.from) {
        start = ev(e.from, c);
        if (!Array.isArray(start)) throw new Error("XPath：/ 前面不是节点");
      } else start = e.abs ? [rootOf(c.node)] : [c.node];
      return e.steps.length ? evalSteps(start, e.steps) : start;
    }
    case "filter":
      return evalPreds(ev(e.e, c), e.preds);
    case "fn": {
      const f = FN[e.name];
      if (!f) throw new Error("XPath 不支持函数 " + e.name + "()");
      return f(c, ...e.args.map((a) => ev(a, c)));
    }
    case "|":
      return uniq([...ev(e.l, c), ...ev(e.r, c)]);
    case "or":
      return toBool(ev(e.l, c)) || toBool(ev(e.r, c));
    case "and":
      return toBool(ev(e.l, c)) && toBool(ev(e.r, c));
    case "=":
    case "!=":
    case "<":
    case ">":
    case "<=":
    case ">=":
      return compare(e.op, ev(e.l, c), ev(e.r, c));
    case "+":
      return toNum(ev(e.l, c)) + toNum(ev(e.r, c));
    case "-":
      return toNum(ev(e.l, c)) - toNum(ev(e.r, c));
    case "*":
      return toNum(ev(e.l, c)) * toNum(ev(e.r, c));
    case "div":
      return toNum(ev(e.l, c)) / toNum(ev(e.r, c));
    case "mod":
      return toNum(ev(e.l, c)) % toNum(ev(e.r, c));
    case "neg":
      return -toNum(ev(e.l, c));
  }
  throw new Error("XPath 求值出错");
}

const cache = new Map();
function compiled(src) {
  let e = cache.get(src);
  if (!e) {
    e = parse(src);
    if (cache.size > 500) cache.clear();
    cache.set(src, e);
  }
  return e;
}

// 对每个起点求值，节点合在一起；不是节点（比如 count()）的结果当字符串。/ Evaluate from each start, joining node
// results; non-node results (say count()) become strings.
export function xpathEval(roots, src) {
  const e = compiled(src.trim());
  const out = [];
  for (const r of roots) {
    const v = ev(e, { node: r, pos: 1, size: 1 });
    if (Array.isArray(v)) out.push(...v);
    else out.push({ type: "text", data: toStr(v) });
  }
  return uniq(out);
}

// 字符串：文字和属性给值，元素给整段 HTML（Legado 也是这样）。/ Strings: text and attributes give their values,
// elements their outer HTML (as Legado does).
export function xpathStrings(roots, src) {
  return xpathEval(roots, src).map((n) => (isElement(n) ? outerHtml(n) : stringValue(n))).filter((s) => s !== "");
}
