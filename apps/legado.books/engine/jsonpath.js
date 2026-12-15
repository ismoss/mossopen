// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书源常用的 JSONPath：$.a.b、['a']、[0]、[-1]、[*]、.*、..a、[0,2]、[1:3]、[?(@.x == 'y')]、.length()。过滤条件自己
// 解析求值，不用 eval（书源是别人写的）。
// The JSONPath book sources use: $.a.b, ['a'], [0], [-1], [*], .*, ..a, [0,2], [1:3], [?(@.x == 'y')], .length().
// Filters are parsed and evaluated here, never with eval (sources are written by others).

function parsePath(src) {
  let s = src.trim();
  let i = 0;
  const steps = [];
  if (s[0] === "$" || s[0] === "@") i = 1;
  let definite = true;
  while (i < s.length) {
    if (s.startsWith("..", i)) {
      i += 2;
      definite = false;
      if (s[i] === "[") {
        steps.push({ deep: true });
        continue;
      }
      const m = /^(\*|[^.[\s]+)/.exec(s.slice(i));
      if (!m) throw new Error("JSONPath 写得不对：" + src);
      steps.push({ deep: true, key: m[1] === "*" ? null : m[1] });
      i += m[1].length;
    } else if (s[i] === ".") {
      i++;
      if (s.startsWith("length()", i)) {
        steps.push({ length: true });
        i += 8;
        continue;
      }
      const m = /^(\*|[^.[\s]+)/.exec(s.slice(i));
      if (!m) throw new Error("JSONPath 写得不对：" + src);
      if (m[1] === "*") {
        steps.push({ all: true });
        definite = false;
      } else steps.push({ key: m[1] });
      i += m[1].length;
    } else if (s[i] === "[") {
      const j = closeBracket(s, i);
      const inner = s.slice(i + 1, j).trim();
      i = j + 1;
      if (inner === "*") {
        steps.push({ all: true });
        definite = false;
      } else if (inner.startsWith("?")) {
        let f = inner.slice(1).trim();
        if (f.startsWith("(") && f.endsWith(")")) f = f.slice(1, -1);
        steps.push({ filter: parseFilter(f) });
        definite = false;
      } else if (/^-?\d*:-?\d*(:-?\d+)?$/.test(inner)) {
        const [a, b, c] = inner.split(":");
        steps.push({ slice: [a === "" ? null : +a, b === "" ? null : +b, c ? +c : 1] });
        definite = false;
      } else {
        const parts = splitTop(inner, ",").map((p) => p.trim());
        const keys = parts.map((p) => (/^['"]/.test(p) ? p.slice(1, -1) : /^-?\d+$/.test(p) ? +p : p));
        if (keys.length > 1) definite = false;
        steps.push({ keys });
      }
    } else if (/\s/.test(s[i])) i++;
    else {
      // 没写 $ 的路径（比如 data.list）。/ A path written without $ (say data.list).
      const m = /^[^.[\s]+/.exec(s.slice(i));
      steps.push({ key: m[0] });
      i += m[0].length;
    }
  }
  return { steps, definite };
}

function closeBracket(s, i) {
  let depth = 0, q = null;
  for (let j = i; j < s.length; j++) {
    const c = s[j];
    if (q) {
      if (c === "\\") j++;
      else if (c === q) q = null;
    } else if (c === "'" || c === '"') q = c;
    else if (c === "[") depth++;
    else if (c === "]" && !--depth) return j;
  }
  throw new Error("JSONPath 方括号没配对：" + s);
}

function splitTop(s, sep) {
  const out = [];
  let q = null, depth = 0, last = 0;
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (q) {
      if (c === "\\") i++;
      else if (c === q) q = null;
    } else if (c === "'" || c === '"') q = c;
    else if (c === "(" || c === "[") depth++;
    else if (c === ")" || c === "]") depth--;
    else if (c === sep && !depth) {
      out.push(s.slice(last, i));
      last = i + 1;
    }
  }
  out.push(s.slice(last));
  return out;
}

/* ---- 过滤条件 / Filters ---- */

function parseFilter(src) {
  const toks = [];
  let i = 0;
  while (i < src.length) {
    const c = src[i];
    if (/\s/.test(c)) {
      i++;
      continue;
    }
    const two = src.slice(i, i + 2);
    if (["==", "!=", "<=", ">=", "&&", "||", "=~"].includes(two)) toks.push({ t: two }), (i += 2);
    else if ("<>!()".includes(c)) toks.push({ t: c }), i++;
    else if (c === "'" || c === '"') {
      let j = i + 1, v = "";
      while (j < src.length && src[j] !== c) {
        if (src[j] === "\\") j++;
        v += src[j++];
      }
      toks.push({ t: "lit", v });
      i = j + 1;
    } else if (c === "/" ) {
      const m = /^\/((?:\\.|[^/])+)\/([a-z]*)/.exec(src.slice(i));
      if (!m) throw new Error("JSONPath 过滤条件写得不对：" + src);
      toks.push({ t: "lit", v: new RegExp(m[1], m[2].replace(/[^gimsuy]/g, "")) });
      i += m[0].length;
    } else if (c === "@" || c === "$") {
      let j = i + 1;
      while (j < src.length) {
        if (src[j] === "[") j = closeBracket(src, j) + 1;
        else if (/[\w.À-￿*-]/.test(src[j]) && !(src[j] === "-" && /\s/.test(src[j - 1]))) j++;
        else if (src.startsWith("()", j)) j += 2;
        else break;
      }
      toks.push({ t: "path", v: src.slice(i, j) });
      i = j;
    } else {
      const m = /^(-?\d+(\.\d+)?|true|false|null)/.exec(src.slice(i));
      if (!m) throw new Error("JSONPath 过滤条件写得不对：" + src);
      toks.push({ t: "lit", v: JSON.parse(m[0]) });
      i += m[0].length;
    }
  }
  let p = 0;
  const is = (t) => toks[p] && toks[p].t === t;
  function or() {
    let l = and();
    while (is("||")) p++, (l = { op: "||", l, r: and() });
    return l;
  }
  function and() {
    let l = cmp();
    while (is("&&")) p++, (l = { op: "&&", l, r: cmp() });
    return l;
  }
  function cmp() {
    const l = unary();
    const tk = toks[p];
    if (tk && ["==", "!=", "<", ">", "<=", ">=", "=~"].includes(tk.t)) {
      p++;
      return { op: tk.t, l, r: unary() };
    }
    return l;
  }
  function unary() {
    if (is("!")) {
      p++;
      return { op: "!", l: unary() };
    }
    if (is("(")) {
      p++;
      const e = or();
      if (!is(")")) throw new Error("JSONPath 过滤条件括号没配对");
      p++;
      return e;
    }
    const tk = toks[p++];
    if (!tk) throw new Error("JSONPath 过滤条件不完整");
    if (tk.t === "lit") return { op: "lit", v: tk.v };
    if (tk.t === "path") return { op: "path", v: tk.v };
    throw new Error("JSONPath 过滤条件写得不对");
  }
  const e = or();
  if (p < toks.length) throw new Error("JSONPath 过滤条件写得不对");
  return e;
}

function evalFilter(e, item, root) {
  switch (e.op) {
    case "lit":
      return e.v;
    case "path": {
      const base = e.v[0] === "$" ? root : item;
      const r = run(base, root, e.v);
      return r.definite ? r.values[0] : r.values;
    }
    case "!":
      return !evalFilter(e.l, item, root);
    case "&&":
      return !!evalFilter(e.l, item, root) && !!evalFilter(e.r, item, root);
    case "||":
      return !!evalFilter(e.l, item, root) || !!evalFilter(e.r, item, root);
  }
  const a = evalFilter(e.l, item, root), b = evalFilter(e.r, item, root);
  switch (e.op) {
    case "==":
      return a == b; // eslint-disable-line eqeqeq
    case "!=":
      return a != b; // eslint-disable-line eqeqeq
    case "<":
      return a < b;
    case ">":
      return a > b;
    case "<=":
      return a <= b;
    case ">=":
      return a >= b;
    case "=~":
      return b instanceof RegExp && b.test(String(a == null ? "" : a));
  }
  return false;
}

/* ---- 求值 / Evaluation ---- */

function children(v) {
  if (Array.isArray(v)) return v;
  if (v && typeof v === "object") return Object.values(v);
  return [];
}

function deepAll(v, out) {
  out.push(v);
  for (const c of children(v)) deepAll(c, out);
  return out;
}

const parsed = new Map();

function run(value, root, src) {
  let p = parsed.get(src);
  if (!p) {
    p = parsePath(src);
    if (parsed.size > 500) parsed.clear();
    parsed.set(src, p);
  }
  let cur = [value];
  for (const st of p.steps) {
    const next = [];
    for (const v of cur) {
      if (st.deep) {
        for (const d of deepAll(v, [])) {
          if (st.key === undefined) next.push(d);
          else if (st.key === null) next.push(...children(d));
          else if (d && typeof d === "object" && !Array.isArray(d) && st.key in d) next.push(d[st.key]);
        }
      } else if (st.length) {
        if (v != null && (Array.isArray(v) || typeof v === "string")) next.push(v.length);
        else if (v && typeof v === "object") next.push(Object.keys(v).length);
      } else if (st.all) next.push(...children(v));
      else if (st.key !== undefined) {
        if (v != null && typeof v === "object" && st.key in v) next.push(v[st.key]);
      } else if (st.keys) {
        for (const k of st.keys) {
          if (typeof k === "number" && Array.isArray(v)) {
            const i = k < 0 ? v.length + k : k;
            if (i >= 0 && i < v.length) next.push(v[i]);
          } else if (v != null && typeof v === "object" && k in v) next.push(v[k]);
        }
      } else if (st.slice) {
        if (!Array.isArray(v)) continue;
        let [a, b, step] = st.slice;
        const n = v.length;
        a = a == null ? 0 : a < 0 ? Math.max(0, n + a) : a;
        b = b == null ? n : b < 0 ? n + b : Math.min(b, n);
        for (let i = a; i < b; i += step || 1) next.push(v[i]);
      } else if (st.filter) {
        for (const c of children(v)) if (evalFilter(st.filter, c, root)) next.push(c);
      }
    }
    cur = next;
  }
  return { values: cur, definite: p.definite };
}

// 取值：定的路径给一个值（是数组就是数组），不定的给列表。/ Values: a definite path gives one value (an array stays an
// array), an indefinite one gives a list.
export function jsonQuery(data, src) {
  const r = run(data, data, src);
  if (r.definite) return r.values.length ? r.values[0] : undefined;
  return r.values;
}

// 列表：结果是数组就拆开。/ A list: an array result is spread.
export function jsonList(data, src) {
  const r = run(data, data, src);
  if (r.definite) {
    const v = r.values[0];
    return v === undefined || v === null ? [] : Array.isArray(v) ? v : [v];
  }
  return r.values.length === 1 && Array.isArray(r.values[0]) ? r.values[0] : r.values;
}
