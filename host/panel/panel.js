// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 管理面板前端：登录、应用（上传、设置、应用自己的面板页和定时任务、回退、停用、卸载）、应用商店（列表、安装、
// 检查更新）、设备（批准配对、改名、
// 解除）、远程画面（共享浏览器，noVNC 按需加载）、日志。应用给的文字一律当纯文本放进页面，不当 HTML。
// Panel front end: login, apps (upload, settings, the app's own panel page and scheduled jobs, roll back, disable,
// uninstall), the app store (list, install, check for updates), devices (approve pairing, rename, unpair), the remote screen (the shared browser; noVNC loaded on demand)
// and logs. Text from apps always goes in as plain text, never as HTML.

const $ = (id) => document.getElementById(id);

/* ---- 语言 / Language ---- */

// 界面文字照旧写中文，用 t("中文", {占位}) 包起来，按 i18n-<语言>.json 换成面板语言（没有译文退回英文，再退回中文）；
// N_("…") 只是给 tools/i18n.py 做记号。index.html 里写死的文字启动时整页换一遍。语言存在浏览器里，第一次按浏览器
// 语言选。/ UI text stays in Chinese wrapped in t("Chinese", {placeholders}) and is swapped through i18n-<lang>.json
// into the panel language (falling back to English, then Chinese); N_("…") only marks text for tools/i18n.py. The
// fixed text in index.html is swapped once at start. The language is kept in the browser, chosen from the browser's
// language the first time.
const LANGS = [["zh", "中文"], ["en", "English"], ["ja", "日本語"], ["ko", "한국어"]];
let lang = localStorage.getItem("tos-lang") || "";
if (!LANGS.some((l) => l[0] === lang)) {
  const nav = String(navigator.language || "").slice(0, 2).toLowerCase();
  lang = LANGS.some((l) => l[0] === nav) ? nav : "en";
}
const dicts = {};
const N_ = (s) => s;
function t(s, args) {
  let out = s;
  if (lang !== "zh") out = dicts[lang]?.[s] || (lang !== "en" && dicts.en?.[s]) || s;
  return args ? out.replace(/\{(\w{1,32})\}/g, (m, k) => (args[k] === undefined ? m : String(args[k]))) : out;
}
async function loadDict(l) {
  if (l === "zh" || dicts[l]) return;
  try {
    const r = await fetch("/panel/i18n-" + l + ".json");
    dicts[l] = r.ok ? await r.json() : {};
  } catch {
    dicts[l] = {};
  }
}
// 把 index.html 里的中文换掉：文字节点和 placeholder、title 属性，原文记在节点上，换语言时从原文再换。/ Swap the
// Chinese in index.html: text nodes and placeholder/title attributes, with the original kept on the node so a later
// switch starts from it.
const CJK = /[\u3400-\u9fff]/;
function translateStatic(root = document.body) {
  const walk = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
  for (let n; (n = walk.nextNode());) {
    if (n.parentElement?.closest("[data-dynamic]")) continue;
    if (n.tosOrig === undefined) {
      if (!CJK.test(n.nodeValue)) continue;
      n.tosOrig = n.nodeValue;
    }
    const raw = n.tosOrig, key = raw.trim();
    n.nodeValue = raw.replace(key, t(key));
  }
  for (const e of root.querySelectorAll("[placeholder], [title]")) {
    for (const attr of ["placeholder", "title"]) {
      const v = e.getAttribute(attr);
      if (v == null) continue;
      const orig = e.dataset["orig" + attr] ?? (CJK.test(v) ? (e.dataset["orig" + attr] = v) : null);
      if (orig != null) e.setAttribute(attr, t(orig));
    }
  }
  document.title = t("TreaderOS 宿主");
  document.documentElement.lang = lang === "zh" ? "zh-CN" : lang;
}

async function api(method, path, body, raw) {
  const r = await fetch("/panel/api" + path, {
    method,
    headers: { "x-tos-panel": "1", "x-panel-lang": lang, "content-type": raw ? "application/octet-stream" : "application/json" },
    body: raw ? body : body === undefined ? undefined : JSON.stringify(body),
  });
  const data = r.headers.get("content-type")?.includes("json") ? await r.json() : {};
  if (r.status === 401 && path !== "/login") showLogin();
  if (!r.ok) throw new Error(data.error || r.statusText);
  return data;
}

function el(tag, attrs = {}, ...children) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k.startsWith("on")) e.addEventListener(k.slice(2), v);
    else if (k === "class") e.className = v;
    else e.setAttribute(k, v);
  }
  for (const c of children.flat()) if (c != null && c !== false && c !== "") e.append(c);
  return e;
}

function when(iso) {
  return iso ? new Date(iso).toLocaleString() : t("从未");
}

// 通用对话框：返回 true 表示点了确定。info 为真时只有一个按钮（只是告诉结果）。/ Shared dialog: resolves true when
// OK is pressed. With info set there is a single button (it only reports a result).
function dialog(title, body, okText = t("确定"), info = false) {
  $("dlg-form").querySelector("button[value=cancel]").hidden = info;
  $("dlg-title").textContent = title;
  $("dlg-body").replaceChildren(...[].concat(body));
  $("dlg-ok").textContent = okText;
  $("dlg").showModal();
  return new Promise((resolve) => $("dlg").addEventListener("close", () => resolve($("dlg").returnValue === "ok"), { once: true }));
}

/* ---- 登录 / Login ---- */

function showLogin() {
  $("app").hidden = true;
  $("login").hidden = false;
  $("password").focus();
}

$("login-form").addEventListener("submit", async (e) => {
  e.preventDefault();
  $("login-error").textContent = "";
  try {
    await api("POST", "/login", { password: $("password").value });
    $("password").value = "";
    start();
  } catch (err) {
    $("login-error").textContent = err.message;
  }
});

$("logout").addEventListener("click", async () => {
  await api("POST", "/logout");
  showLogin();
});

/* ---- 标签页 / Tabs ---- */

let current = "apps";
let poll = null;
for (const b of document.querySelectorAll(".tab")) {
  b.addEventListener("click", () => {
    current = b.dataset.tab;
    for (const x of document.querySelectorAll(".tab")) x.classList.toggle("active", x === b);
    for (const tab of ["apps", "store", "devices", "screen", "tunnel", "logs"]) $("tab-" + tab).hidden = tab !== current;
    refresh();
  });
}

function refresh() {
  clearInterval(poll);
  if (current === "apps") pageApp ? loadPage() : loadApps();
  if (current === "store") loadStore();
  if (current === "devices") {
    loadDevices();
    poll = setInterval(loadDevices, 3000);
  }
  if (current === "logs") loadLogs();
  if (current === "tunnel") {
    loadTunnel(true);
    poll = setInterval(() => loadTunnel(false), 3000);
  }
  if (current === "screen") {
    loadBrowser();
    poll = setInterval(loadBrowser, 5000);
  } else {
    closeScreen();
  }
}

/* ---- 应用商店 / App store ---- */

// 商店应用在宿主上的状态 → 按钮和说明。/ A store app's state on this host → its button and note.
const STORE_STATE = {
  none: { text: N_("安装"), note: "" },
  same: { text: N_("已安装"), note: "" },
  update: { text: N_("安装新版"), note: N_("商店有新版") },
  newer: { text: N_("装商店版"), note: N_("宿主上的版本更新（检查更新不会降级）") },
  modified: { text: N_("装商店版"), note: N_("宿主上的和商店同版本但内容不同（检查更新不会覆盖）") },
};
let storeBusy = false;

function storeText(v) {
  return (v && typeof v === "object" ? v[lang] || v.en || v.zh : v) || "";
}

// server.hosts 里的 "*" 表示能访问任何网站。/ "*" in server.hosts means any website.
function hostName(h) {
  return h === "*" ? t("任何网站") : h;
}

// keepMsg：安装或检查更新之后重读列表，保留刚才的结果提示。/ keepMsg: reloading after an install or update check keeps
// the result message.
async function loadStore(keepMsg) {
  if (!keepMsg) $("store-msg").textContent = "";
  $("store-from").textContent = t("正在读商店列表…");
  $("store-list").replaceChildren();
  let data;
  try {
    data = await api("GET", "/store");
  } catch (e) {
    $("store-from").textContent = t("读不到商店列表：") + e.message;
    $("store-source").value = $("store-source").value || "";
    return;
  }
  $("store-source").value = data.source;
  $("store-source").dataset.default = data.defaultSource;
  const installed = data.apps.filter((a) => a.state !== "none").length;
  $("store-from").textContent = t("{n} 个应用 · 宿主上装了其中 {installed} 个 · 来自 {source}", { n: data.apps.length, installed, source: data.source });
  $("store-list").replaceChildren(...data.apps.map(storeCard));
}

function storeCard(a) {
  const st = STORE_STATE[a.state] || STORE_STATE.none;
  const btn = el("button", { class: a.state === "none" || a.state === "update" ? "primary" : "" }, a.tooNew ? t("要更新宿主") : t(st.text));
  if (a.state === "same" || a.tooNew) btn.disabled = true;
  btn.addEventListener("click", () => storeInstall(a, btn));
  const icon = el("img", { class: "store-icon", alt: "", src: "/panel/api/store/icon/" + encodeURIComponent(a.id), loading: "lazy" });
  icon.addEventListener("error", () => icon.replaceWith(el("div", { class: "store-icon" })));
  return el("div", { class: "card app store-app" },
    el("div", { class: "app-head" },
      el("div", { class: "row store-title" }, icon,
        el("div", {}, el("h2", {}, storeText(a.name) || a.id),
          el("span", { class: "muted" }, `${a.id} · ${a.version}` + (a.installed && a.state !== "same" ? t(" · 宿主上是 {version}", { version: a.installed }) : "")))),
      el("div", { class: "row" }, a.code && el("a", { class: "button", href: a.code, target: "_blank", rel: "noreferrer" }, t("源码")), btn)),
    storeText(a.description) && el("p", { class: "muted" }, storeText(a.description)),
    el("div", {},
      el("span", { class: "tag" }, a.source === "community" ? t("社区") : t("官方")),
      a.state !== "none" && el("span", { class: "tag" }, a.state === "same" ? t("已安装") : t("已安装 {version}", { version: a.installed })),
      a.host && el("span", { class: "tag" }, t("有服务器部分")),
      ...a.permissions.map((p) => el("span", { class: "tag" }, t("权限 {name}", { name: p }))),
      ...a.hosts.map((h) => el("span", { class: "tag" }, t("访问 {host}", { host: hostName(h) })))),
    st.note && el("p", { class: "muted" }, t(st.note)));
}

async function storeInstall(a, btn) {
  if (storeBusy) return;
  // 社区应用的服务器部分在这台宿主上跑，装之前先看一眼它要什么。/ A community app's server part runs on this host:
  // show what it asks for first.
  if (a.source === "community" || a.state === "newer" || a.state === "modified") {
    const lines = [];
    if (a.state === "newer" || a.state === "modified") lines.push(el("p", {}, t("宿主上现在是 {installed}，会换成商店的 {version}（旧的保留，可以回退）。", { installed: a.installed, version: a.version })));
    if (a.source === "community") {
      const author = a.author ? t("（作者 {name}）", { name: a.author }) : "";
      lines.push(el("p", {}, a.host ? t("这是社区应用{author}，它的服务器部分会在这台宿主上运行。", { author }) : t("这是社区应用{author}。", { author })));
      if (a.permissions.length) lines.push(el("p", { class: "muted" }, t("权限：") + a.permissions.join(t("、"))));
      if (a.hosts.length) lines.push(el("p", { class: "muted" }, t("会访问：") + a.hosts.map(hostName).join(t("、"))));
    }
    if (!(await dialog(t("安装 {name}", { name: storeText(a.name) || a.id }), lines, t("安装")))) return;
  }
  storeBusy = true;
  btn.disabled = true;
  btn.textContent = t("正在安装…");
  $("store-msg").textContent = "";
  try {
    const r = await api("POST", "/store/install", { id: a.id });
    $("store-msg").textContent = t("装好了 {name} {version}。设备上点“从宿主同步应用”就能用。", { name: r.name, version: r.version });
  } catch (e) {
    $("store-msg").textContent = t("安装失败：") + e.message;
  } finally {
    storeBusy = false;
  }
  loadStore(true);
}

$("store-update").addEventListener("click", async () => {
  if (storeBusy) return;
  storeBusy = true;
  const b = $("store-update");
  b.disabled = true;
  b.textContent = t("⟳ 正在检查…");
  $("store-msg").textContent = "";
  try {
    const r = await api("POST", "/store/update");
    const body = [];
    body.push(el("p", {}, r.updated.length ? t("更新了 {n} 个应用：", { n: r.updated.length }) : t("没有要更新的应用。")));
    for (const u of r.updated) body.push(el("p", { class: "muted" }, t("{name}：{from} → {to}", { name: u.name, from: u.from, to: u.to })));
    if (r.upToDate) body.push(el("p", { class: "muted" }, t("{n} 个已经是最新。", { n: r.upToDate })));
    if (r.skipped.length) {
      body.push(el("p", {}, t("跳过 {n} 个：", { n: r.skipped.length })));
      for (const x of r.skipped) body.push(el("p", { class: "muted" }, t("{name}：{reason}", { name: x.name, reason: x.why })));
    }
    if (r.failed.length) {
      body.push(el("p", { class: "error" }, t("{n} 个没更新成（原来的版本没动）：", { n: r.failed.length })));
      for (const x of r.failed) body.push(el("p", { class: "muted" }, t("{name}：{reason}", { name: x.name, reason: x.error })));
    }
    if (r.updated.length) body.push(el("p", { class: "muted" }, t("设备上点“从宿主同步应用”拿到新版。")));
    await dialog(t("检查更新"), body, t("好"), true);
  } catch (e) {
    $("store-msg").textContent = t("检查更新失败：") + e.message;
  } finally {
    storeBusy = false;
    b.disabled = false;
    b.textContent = t("⟳ 检查更新");
  }
  loadStore(true);
});

async function saveStoreSource(url) {
  try {
    const r = await api("PUT", "/store/source", { source: url });
    $("store-source").value = r.source;
    $("store-msg").textContent = t("商店地址已保存。");
    loadStore(true);
  } catch (e) {
    $("store-msg").textContent = t("商店地址没保存：") + e.message;
  }
}
$("store-source-save").addEventListener("click", () => saveStoreSource($("store-source").value));
$("store-source-reset").addEventListener("click", () => saveStoreSource(""));

/* ---- 外网隧道 / Outside tunnel ---- */

let tunnelMode = "off";

function showTokenRow() {
  const m = document.querySelector("input[name=tmode]:checked")?.value || "off";
  $("token-row").hidden = $("token-help").hidden = m !== "token";
  $("funnel-help").hidden = m !== "funnel";
}

async function loadTunnel(first) {
  const tn = await api("GET", "/tunnel");
  if (first) {
    tunnelMode = tn.mode;
    for (const r of document.querySelectorAll("input[name=tmode]")) r.checked = r.value === tn.mode;
    $("tunnel-token").value = "";
    $("tunnel-token").placeholder = tn.hasToken ? t("已保存令牌（要换就重新贴）") : t("隧道令牌（Cloudflare 后台“安装连接器”里那一长串）");
    showTokenRow();
  }
  const missing = tn.mode === "funnel" ? (tn.funnelAvailable ? "" : t("这个宿主里没有 tos-funnel。")) : tn.available ? "" : t("这个镜像里没有 cloudflared。");
  $("tunnel-status").textContent = missing + t("状态：") + tn.status;
  $("tunnel-url").textContent = tn.url ? t("外网地址：") + tn.url : "";
  const login = $("tunnel-login");
  login.textContent = "";
  if (tn.authURL) {
    const a = document.createElement("a");
    a.href = tn.authURL;
    a.target = "_blank";
    a.rel = "noopener";
    a.textContent = t("打开登录链接，用你的 Tailscale 账号批准");
    login.append(a);
  }
  $("funnel-logout").hidden = !tn.funnelLoggedIn;
  $("tunnel-error").textContent = tn.error || "";
  // 等登录、正在连接时每 3 秒刷新一次。/ Refresh every 3 seconds while waiting for login or connecting.
  clearTimeout(loadTunnel.timer);
  if (current === "tunnel" && tn.mode !== "off" && !tn.url) loadTunnel.timer = setTimeout(() => loadTunnel(false), 3000);
}

for (const r of document.querySelectorAll("input[name=tmode]")) r.addEventListener("change", showTokenRow);

$("tunnel-save").addEventListener("click", async () => {
  const mode = document.querySelector("input[name=tmode]:checked")?.value || "off";
  const token = $("tunnel-token").value.trim();
  try {
    await api("PUT", "/tunnel", token ? { mode, token } : { mode });
    loadTunnel(true);
  } catch (e) {
    $("tunnel-error").textContent = e.message;
  }
});

$("funnel-logout").addEventListener("click", async () => {
  if (!confirm(t("退出 Tailscale 登录？外网地址会失效，要重新登录。"))) return;
  try {
    await api("POST", "/tunnel/logout");
    loadTunnel(true);
  } catch (e) {
    $("tunnel-error").textContent = e.message;
  }
});

/* ---- 远程画面 / Remote screen ---- */

let rfb = null;

let phone = false;

async function loadBrowser() {
  const st = await api("GET", "/browser");
  phone = st.mode === "phone";
  $("browser-status").textContent = !st.available
    ? t("这个宿主镜像里没有浏览器。")
    : (st.running ? t("浏览器开着") : t("浏览器没开（应用要用时会自己打开）"))
      + (st.holder ? t("，{app} 正在用", { app: st.holder }) : "")
      + (st.queued ? t("，还有 {n} 个在排队", { n: st.queued }) : "")
      + (st.profile ? t("（{app} 的资料）", { app: st.profile }) : "")
      + (st.login ? (phone
        ? t("。{app} 的登录模式：登录页已在手机上打开（没打开就点手机通知栏里的提示），登好了在手机上点“登录好了”", { app: st.login.app })
        : t("。{app} 的登录模式：在下面的画面里登录，好了点“登录好了”", { app: st.login.app })) : "");
  // 安卓宿主没有远程画面：登录在手机上进行。/ The Android host has no remote screen: sign-in happens on the phone.
  $("browser-start").hidden = phone;
  $("browser-stop").hidden = phone;
  $("browser-human").replaceChildren(
    ...st.human.map((h) => el("p", { class: "notice" }, el("strong", {}, h.app), t("：") + h.reason,
      h.loginUrl && !st.login ? el("button", { onclick: () => startLogin(h.app, h.loginUrl) }, t("去登录")) : "")),
    st.login ? el("p", {}, el("button", { class: "primary", onclick: endLogin }, t("登录好了"))) : "",
  );
}

async function startLogin(app, url) {
  closeScreen();
  // 手机宿主的登录会排队等浏览器空出来，先说一声。/ The phone host's sign-in queues for the browser; say so first.
  if (phone) $("browser-status").textContent = t("正在进入登录模式（浏览器正被别的应用用着时，会等它这一步用完）…");
  try {
    phone = (await api("POST", "/browser/login", { app, url })).mode === "phone";
  } catch (e) {
    $("browser-status").textContent = t("进不了登录模式：") + e.message;
    return;
  }
  if (phone) return loadBrowser();
  await openScreen();
}

async function endLogin() {
  closeScreen();
  $("browser-status").textContent = t("正在保存登录…");
  try {
    await api("POST", "/browser/login/done");
  } catch (e) {
    $("browser-status").textContent = e.message;
  }
  loadBrowser();
}

async function openScreen() {
  if (rfb) return;
  $("browser-status").textContent = t("正在打开浏览器…");
  try {
    await api("POST", "/browser/start");
  } catch (e) {
    $("browser-status").textContent = t("打不开：") + e.message;
    return;
  }
  const { default: RFB } = await import("/panel/novnc/core/rfb.js");
  const proto = location.protocol === "https:" ? "wss:" : "ws:";
  rfb = new RFB($("screen"), `${proto}//${location.host}/panel/api/vnc`, { wsProtocols: ["binary"] });
  rfb.scaleViewport = true;
  rfb.addEventListener("disconnect", () => {
    rfb = null;
    $("screen").replaceChildren();
  });
  loadBrowser();
}

function closeScreen() {
  if (rfb) rfb.disconnect();
  rfb = null;
}

$("browser-start").addEventListener("click", openScreen);
$("browser-stop").addEventListener("click", async () => {
  closeScreen();
  try {
    await api("POST", "/browser/stop");
  } catch (e) {
    $("browser-status").textContent = e.message;
    return;
  }
  loadBrowser();
});

/* ---- 应用 / Apps ---- */

$("upload").addEventListener("change", async (e) => {
  const file = e.target.files[0];
  e.target.value = "";
  if (!file) return;
  $("upload-msg").textContent = t("正在安装 {name}…", { name: file.name });
  try {
    const r = await api("POST", "/apps", await file.arrayBuffer(), true);
    const info = { name: r.name, version: r.version, short: r.short };
    $("upload-msg").textContent = r.upgraded ? t("已升级：{name} {version}（{short}）", info) : t("已安装：{name} {version}（{short}）", info);
    loadApps();
  } catch (err) {
    $("upload-msg").textContent = t("没装上：") + err.message;
  }
});

async function loadApps() {
  const { apps } = await api("GET", "/apps");
  $("app-list").replaceChildren(
    ...(apps.length ? [] : [el("p", { class: "muted" }, t("还没有应用。上传一个 .tpk 开始。"))]),
    ...apps.map((a) =>
      el("div", { class: "card app" },
        el("div", { class: "app-head" },
          el("div", {}, el("h2", {}, a.name), el("span", { class: "muted" }, `${a.id} · ${a.version} · ${a.short}`)),
          el("div", { class: "row" },
            a.panel && el("button", { class: "primary", onclick: () => openPage(a) }, t("面板")),
            el("button", { onclick: () => editSettings(a) }, t("设置")),
            el("button", { onclick: () => showLogs(a.id) }, t("日志")),
            a.versions.length > 1 && el("button", { onclick: () => rollback(a) }, t("回退")),
            el("button", { onclick: () => toggle(a) }, a.disabled ? t("启用") : t("停用")),
            el("button", { class: "danger", onclick: () => uninstall(a) }, t("卸载")))),
        el("div", {},
          a.disabled && el("span", { class: "tag" }, t("已停用")),
          a.hasServer && el("span", { class: "tag" }, t("有服务器部分")),
          ...a.permissions.map((p) => el("span", { class: "tag" }, t("权限 {name}", { name: p }))),
          ...a.hosts.map((h) => el("span", { class: "tag" }, t("访问 {host}", { host: hostName(h) })))),
        a.hasServer && priorityRow(a),
        a.functions.length ? el("p", { class: "muted" }, t("设备可调用：") + a.functions.join(t("、"))) : null,
        el("p", { class: "muted" }, t("保留的版本：") + a.versions.map((v) => t("{version}（{short}）", { version: v.version || "?", short: v.short })).join(t("，"))))),
  );
}

// 共享浏览器排队优先级：高的先轮到，正在用的不打断。/ Shared-browser queue priority: higher goes first; the app using
// it now is not cut off.
function priorityRow(a) {
  const sel = el("select", {},
    el("option", { value: "0" }, t("低（默认）")), el("option", { value: "1" }, t("中")), el("option", { value: "2" }, t("高")));
  sel.value = String(a.priority || 0);
  const msg = el("span", { class: "muted" });
  sel.addEventListener("change", async () => {
    try {
      await api("PUT", `/apps/${a.id}/priority`, { priority: Number(sel.value) });
      a.priority = Number(sel.value);
      msg.textContent = t("已保存，下次排队起生效");
    } catch (e) {
      sel.value = String(a.priority || 0);
      msg.textContent = t("没存上：") + e.message;
    }
  });
  return el("p", { class: "muted" }, t("用浏览器排队的优先级 "), sel, " ", msg);
}

async function editSettings(a) {
  const { fields } = await api("GET", `/apps/${a.id}/settings`);
  if (!fields.length) return dialog(t("{name} 的设置", { name: a.name }), el("p", { class: "muted" }, t("这个应用没有可以设置的项目。")), t("好"));
  const inputs = fields.map((f) => {
    if (f.type === "section") return { f, node: el("h3", { class: "section" }, f.label) };
    let input;
    if (f.type === "text") {
      input = el("textarea", { name: f.key, rows: "5" });
      input.value = f.value ?? "";
    } else if (f.type === "select") {
      input = el("select", { name: f.key }, ...(f.options || []).map((o) => el("option", { value: o.value }, o.label)));
      input.value = f.value ?? "";
    } else input = el("input", { name: f.key });
    if (f.type === "number") {
      input.type = "number";
      if (f.min !== undefined) input.min = f.min;
      if (f.max !== undefined) input.max = f.max;
    }
    if (f.type === "time") input.type = "time";
    if (f.type === "text" || f.type === "select") {
      // 上面已经填好。/ Already filled above.
    } else if (f.type === "bool") {
      input.type = "checkbox";
      input.checked = !!f.value;
      input.style.width = "auto";
    } else if (f.type === "secret") {
      input.type = "password";
      input.placeholder = f.isSet ? t("已填写，留空不改") : t("未填写");
      input.autocomplete = "new-password";
    } else {
      input.value = f.value ?? "";
    }
    return { f, input, node: el("label", { class: "field" }, f.label, input, f.help && el("small", { class: "muted" }, f.help)) };
  });
  if (!(await dialog(t("{name} 的设置", { name: a.name }), inputs.map((i) => i.node), t("保存")))) return;
  const values = {};
  for (const { f, input } of inputs) if (input) values[f.key] = f.type === "bool" ? input.checked : input.value;
  await api("PUT", `/apps/${a.id}/settings`, values);
}

/* ---- 应用面板页 / App panel pages ---- */

// 应用的面板页：上面是定时任务（下次、上次结果、立即运行），下面是应用自己 panel() 给的积木。
// An app's panel page: the scheduled jobs first (next run, last result, run now), then the blocks from the app's
// own panel().
let pageApp = null;
let pageFields = [];

function closePage() {
  pageApp = null;
  $("app-page").hidden = true;
  $("app-home").hidden = false;
  loadApps();
}

async function openPage(a) {
  pageApp = a;
  $("app-home").hidden = true;
  $("app-page").hidden = false;
  $("page-title").textContent = a.name;
  $("page-msg").textContent = "";
  await loadPage();
}

function since(v) {
  return v ? new Date(v).toLocaleString() : "—";
}

async function runJob(a, j, btn) {
  btn.disabled = true;
  try {
    const r = await api("POST", `/apps/${a.id}/schedule/${j.index}/run`);
    $("page-msg").textContent = r.result || "";
  } catch (err) {
    $("page-msg").textContent = err.message;
  }
  loadPage();
}

async function loadPage() {
  const a = pageApp;
  if (!a) return;
  let data;
  try {
    data = await api("GET", `/apps/${a.id}/page`);
  } catch (e) {
    $("page-body").replaceChildren(el("p", { class: "error" }, e.message));
    return;
  }
  const nodes = [];
  if (data.schedule.length) {
    nodes.push(el("h3", { class: "section" }, t("定时任务")));
    for (const j of data.schedule) {
      const run = el("button", {}, j.running ? t("运行中…") : t("立即运行"));
      run.addEventListener("click", () => runJob(a, j, run));
      const when = j.on ? t("每 {every}", { every: j.every }) + (j.sleep ? t("，") + j.sleep : "") + (j.asleep ? t("（现在在睡眠时段）") : "") : t("已关闭（在“设置”里打开）");
      const last = t("下次：{next} · 上次：{last}", { next: j.on ? since(j.next) : "—", last: since(j.last) }) + (j.result ? " · " + (j.ok ? "" : t("出错：")) + j.result : "");
      nodes.push(el("div", { class: "item" },
        el("div", {}, el("strong", {}, j.label), el("div", { class: "muted" }, when), el("div", { class: "muted" }, last)),
        el("div", { class: "row" }, run)));
    }
  }
  const fields = [];
  for (const b of data.blocks) {
    const n = block(b, fields);
    if (n) nodes.push(n);
  }
  pageFields = fields;
  $("page-body").replaceChildren(...nodes);
}

function values() {
  const out = {};
  for (const { key, input, type } of pageFields) out[key] = type === "toggle" ? input.checked : input.value;
  return out;
}

async function press(b, btn) {
  const a = pageApp;
  if (b.login) {
    // 去登录：远程画面里用登录模式打开这个网址。/ Sign in: open the address in login mode on the remote screen.
    document.querySelector('[data-tab="screen"]').click();
    startLogin(a.id, String(b.login));
    return;
  }
  if (b.confirm && !(await dialog(String(b.text || ""), el("p", {}, String(b.confirm)), String(b.text || t("确定"))))) return;
  btn.disabled = true;
  $("page-msg").textContent = "…";
  try {
    const r = await api("POST", `/apps/${a.id}/page/${encodeURIComponent(b.fn)}`, { args: b.args || {}, values: values() });
    $("page-msg").textContent = r.message || t("好了");
  } catch (e) {
    $("page-msg").textContent = e.message;
  }
  loadPage();
}

function buttonOf(b) {
  const btn = el("button", { class: b.primary ? "primary" : b.danger ? "danger" : "" }, String(b.text || ""));
  btn.addEventListener("click", () => press(b, btn));
  return btn;
}

const str = (x) => (x === undefined || x === null ? "" : String(x));

// 一个积木变成页面元素；输入类的记进 fields，按钮调用时一起交上去。/ One block to page elements; inputs are kept in
// fields and sent along with any button press.
function block(b, fields) {
  if (!b || typeof b !== "object") return null;
  switch (b.type) {
    case "section": return el("h3", { class: "section" }, str(b.text));
    case "text": return el("p", { class: b.muted ? "muted" : "" }, str(b.text));
    case "notice": return el("p", { class: "notice" }, str(b.text));
    case "row":
      return el("div", { class: "item" },
        el("div", {}, el("strong", {}, str(b.text)), b.sub && el("div", { class: "muted" }, str(b.sub))),
        el("div", { class: "row" }, b.value !== undefined && b.value !== "" && el("span", { class: "muted" }, str(b.value)), ...(b.buttons || []).map(buttonOf)));
    case "buttons": return el("div", { class: "row" }, ...(b.items || []).map(buttonOf));
    case "button": return el("div", { class: "row" }, buttonOf(b));
    case "input": {
      const input = b.multiline ? el("textarea", { rows: "4" }) : el("input", { type: b.secret ? "password" : "text" });
      input.value = str(b.value);
      if (b.placeholder) input.placeholder = str(b.placeholder);
      fields.push({ key: str(b.key), input, type: "input" });
      return el("label", { class: "field" }, str(b.label), input);
    }
    case "select": {
      const input = el("select", {}, ...(b.options || []).map((o) =>
        o && typeof o === "object" ? el("option", { value: str(o.value) }, str(o.label ?? o.value)) : el("option", { value: str(o) }, str(o))));
      input.value = str(b.value);
      fields.push({ key: str(b.key), input, type: "select" });
      return el("label", { class: "field" }, str(b.label), input);
    }
    case "toggle": {
      const input = el("input", { type: "checkbox" });
      input.checked = !!b.value;
      input.style.width = "auto";
      fields.push({ key: str(b.key), input, type: "toggle" });
      return el("label", { class: "row" }, input, str(b.label));
    }
    case "image": {
      // 只认 data:image/ 开头的图（比如二维码截图）。/ Only data:image/ pictures (a QR screenshot, say).
      if (!/^data:image\/(png|jpeg|gif|webp);base64,/.test(str(b.src))) return null;
      const img = el("img", { src: b.src, alt: str(b.alt) });
      img.style.maxWidth = (Number(b.width) || 280) + "px";
      return el("p", {}, img);
    }
    case "divider": return el("hr");
    default: return null;
  }
}

$("page-back").addEventListener("click", closePage);
$("page-refresh").addEventListener("click", loadPage);

async function rollback(a) {
  if (!(await dialog(t("回退 {name}？", { name: a.name }), el("p", {}, t("退回上一个保留的版本。设备下次联网会自动换回那个版本。")), t("回退")))) return;
  await api("POST", `/apps/${a.id}/rollback`);
  loadApps();
}

async function toggle(a) {
  await api("POST", `/apps/${a.id}/${a.disabled ? "enable" : "disable"}`);
  loadApps();
}

async function uninstall(a) {
  const keep = el("input", { type: "checkbox", checked: "" });
  keep.style.width = "auto";
  const body = [
    el("p", {}, t("会删掉应用包和它在服务器上运行的代码。")),
    el("label", { class: "row" }, keep, t("保留服务器上的应用数据（kv、文件、资源）")),
  ];
  if (!(await dialog(t("卸载 {name}？", { name: a.name }), body, t("卸载")))) return;
  await api("DELETE", `/apps/${a.id}?keepData=${keep.checked ? 1 : 0}`);
  loadApps();
}

/* ---- 设备 / Devices ---- */

async function loadDevices() {
  const { devices, pending } = await api("GET", "/devices");
  $("pending").replaceChildren(
    ...(pending.length ? [] : [el("p", { class: "muted" }, t("现在没有等待配对的设备。"))]),
    ...pending.map((p) =>
      el("div", { class: "item" },
        el("div", {}, el("div", { class: "code" }, p.code), el("span", { class: "muted" }, `${p.name} ${p.model} · ${when(new Date(p.createdAt).toISOString())}`)),
        el("div", { class: "row" },
          el("button", { onclick: async () => { await api("POST", `/pairs/${p.pairId}/reject`); loadDevices(); } }, t("拒绝")),
          el("button", { class: "primary", onclick: async () => { await api("POST", `/pairs/${p.pairId}/approve`); loadDevices(); } }, t("批准"))))),
  );
  $("device-list").replaceChildren(
    ...(devices.length ? [] : [el("p", { class: "muted" }, t("还没有配对的设备。"))]),
    ...devices.map((d) =>
      el("div", { class: "item" },
        el("div", {}, el("strong", {}, d.name), el("div", { class: "muted" }, t("{id} · 配对于 {paired} · 最近联系 {seen}", { id: d.id, paired: when(d.pairedAt), seen: when(d.lastSeen) }))),
        el("div", { class: "row" },
          el("button", { onclick: () => rename(d) }, t("改名")),
          el("button", { class: "danger", onclick: () => unpair(d) }, t("解除配对"))))),
  );
}

async function rename(d) {
  const input = el("input", { value: d.name, maxlength: "40" });
  if (!(await dialog(t("给设备改名"), input, t("保存")))) return;
  await api("PUT", `/devices/${d.id}`, { name: input.value });
  loadDevices();
}

async function unpair(d) {
  if (!(await dialog(t("解除配对 {name}？", { name: d.name }), el("p", {}, t("这台设备的令牌立即失效，要用的话得重新配对。")), t("解除")))) return;
  await api("DELETE", `/devices/${d.id}`);
  loadDevices();
}

/* ---- 日志 / Logs ---- */

async function loadLogs() {
  const { apps } = await api("GET", "/apps");
  const sel = $("log-app");
  const keep = sel.value;
  sel.replaceChildren(el("option", { value: "_host" }, t("宿主")), ...apps.map((a) => el("option", { value: a.id }, a.name)));
  if (keep) sel.value = keep;
  const { lines } = await api("GET", `/apps/${sel.value}/logs`);
  $("log-lines").textContent = lines.map((l) => `${l.t}  ${l.level.toUpperCase().padEnd(5)} ${l.msg}`).join("\n") || t("（没有日志）");

}

function showLogs(id) {
  document.querySelector('[data-tab="logs"]').click();
  $("log-app").value = id;
  loadLogs();
}

$("log-app").addEventListener("change", loadLogs);
$("log-refresh").addEventListener("click", loadLogs);

/* ---- 启动 / Start ---- */

function start() {
  $("login").hidden = true;
  $("app").hidden = false;
  // 标题旁显示宿主版本（/healthz 不用登录）。/ Show the host version beside the title (/healthz needs no login).
  fetch("/healthz")
    .then((r) => r.json())
    .then((h) => { $("version").textContent = "v" + h.version; })
    .catch(() => {});
  refresh();
}

// 语言选择放在页眉和登录框里；换了重画整页。/ The language picker sits in the header and the login box; a switch
// redraws the page.
function langPicker() {
  const sel = el("select", { class: "lang", "aria-label": "Language", onchange: async () => {
    lang = sel.value;
    localStorage.setItem("tos-lang", lang);
    await loadDict(lang);
    if (lang !== "en") await loadDict("en");
    for (const p of document.querySelectorAll("select.lang")) p.value = lang;
    translateStatic();
    if (!$("app").hidden) refresh();
  } }, ...LANGS.map(([code, name]) => el("option", { value: code }, name)));
  sel.value = lang;
  return sel;
}

(async () => {
  await loadDict(lang);
  if (lang !== "en") await loadDict("en");
  translateStatic();
  $("logout").before(langPicker());
  $("login-form").append(langPicker());
  api("GET", "/me").then(start, showLogin);
})();
