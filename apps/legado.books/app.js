// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 阅读（设备部分）：书架、用导入的书源搜书（宿主同时搜多个书源，结果边出边显示，同名同作者合成一条）、详情和换源、
// 整本下载成 TXT 放进书库（books/书名.txt）用系统阅读页读（ui.read）、检查更新和下载更新、看书源和启用停用、手机扫码
// 上传书源。书源的导入、解析和联网都在宿主的 server.js 里。
// Legado (device half): the shelf, searching the imported book sources (the host searches several at once; results
// appear as they come, merged by title and author), details and switching sources, whole-book downloads as TXT into the
// library (books/<title>.txt) read in the system reading page (ui.read), update checks and update downloads, the source
// list with enabling and disabling, and uploading sources from a phone. Importing, parsing and networking for sources
// all happen in server.js on the host.

// 多语言：界面文字写中文，用 t() 包起来，按系统语言查 i18n/（固件 0.0.28 起有 os.t；老固件原样显示中文）。
// Multilingual: UI text is written in Chinese inside t(), looked up in i18n/ by the system language (os.t from
// firmware 0.0.28; older firmware shows the Chinese).
const t = (s, a) => (os.t ? os.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);

let books = storage.get("books", []); // [{id, title, author, sid, sname, bookUrl, coverUrl, file, chapters, got, remote, seen, pos, note}]
let page = "shelf"; // shelf | search | errors | detail | srcs | book | sources | group | upload
let grid = storage.get("grid", true);
let manage = false;
let busy = "";
let note = "";
let queue = []; // [{id, fresh}]
let working = false;
let nowId = null;
let current = null; // 书架上点开的书 / The shelf book opened
let confirmDelete = false;
let ask = null; // 书源页的确认框 / The confirm dialog on the source pages
let cancelling = null; // 正在取消的书号 / The book id being cancelled

let query = "";
let job = null;
let hits = [];
let errors = [];
let prog = null; // {finished, total, done}
let switchFor = null; // 换源时是给哪本书 / The shelf book a source switch is for

let hit = null; // 详情页的书（搜索结果的一项）/ The book on the detail page (a search result)
let srcIdx = 0;
let info = null;
let infoError = "";
let detailFrom = "search";

let srcInfo = null; // 书源概况 / Source overview
let group = null;
let groupList = null;
let upUrl = null;

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function save() {
  storage.set("books", books);
}

const find = (id) => books.find((b) => b.id === id);

// 书号：书名 + 作者。/ A book id from title and author.
function bookId(name, author) {
  let h = 5381;
  const s = name + "\n" + (author || "");
  for (let i = 0; i < s.length; i++) h = ((h * 33) ^ s.charCodeAt(i)) >>> 0;
  return "b" + h.toString(36);
}

function safeName(title, suffix) {
  const s = String(title).replace(/[\\/:*?"<>|\x00-\x1f]/g, "_").trim().slice(0, 60) || "book";
  return s + suffix + ".txt";
}

function fileFor(b) {
  if (b.file) return b.file;
  let file = safeName(b.title, "");
  if (fs.stat("books:" + file) && !books.some((x) => x.file === file && x.id === b.id)) file = safeName(b.title, "_" + (b.author || b.id).slice(0, 8));
  return file;
}

const coverOf = (b) => "books:.covers/" + b.file + ".jpg";

// 卡上的文件被删了或改名了（比如在书库里）：这本标成还没下载，可以重新下（宿主上下好的章还在，很快）。最多 5 秒查一次。
// The file on the card was deleted or renamed (in the library, say): mark the book not downloaded so it can be fetched
// again (the host still has its chapters, so it is quick). Checked at most every 5 seconds.
let checkedAt = 0;
function checkFiles(force) {
  if (!force && Date.now() - checkedAt < 5000) return 0;
  checkedAt = Date.now();
  let lost = 0;
  for (const b of books) {
    if (!b.file || isDownloading(b.id) || fs.stat("books:" + b.file)) continue;
    fs.remove(coverOf(b));
    b.file = "";
    b.pos = null;
    b.got = 0;
    b.lost = true;
    b.coverTried = false;
    lost++;
  }
  if (lost) save();
  return lost;
}

/* ---- 下载 / Downloading ---- */

async function downloadOne(q) {
  const b = find(q.id);
  if (!b) return;
  busy = t("《{t}》：宿主准备中…", { t: b.title });
  draw();
  let args = { id: b.id, sid: b.sid, bookUrl: b.bookUrl, name: b.title, author: b.author, coverUrl: b.coverUrl || "", fresh: q.fresh };
  for (let i = 0; i < 20000; i++) {
    const r = await remote.call("download", args);
    args = { id: b.id };
    if (r.state === "failed") throw new Error(r.error);
    if (r.state === "cancelled") throw Object.assign(new Error(t("已取消下载")), { cancelled: true });
    if (r.state === "done") {
      const file = fileFor(b);
      busy = t("《{t}》：存到卡上…", { t: b.title });
      draw();
      await remote.save(r.blob, "books:" + file);
      await remote.call("release", { id: b.id });
      const first = !b.file;
      b.file = file;
      b.chapters = r.chapters;
      b.got = r.got;
      b.note = r.note || "";
      b.lost = false;
      b.remote = Math.max(b.remote || 0, r.chapters);
      if (first) b.seen = b.chapters;
      save();
      return r;
    }
    busy = cancelling === b.id ? t("《{t}》：正在取消…", { t: b.title }) : r.total ? t("《{t}》：下载中 {d}/{n} 章…", { t: b.title, d: r.done, n: r.total }) : t("《{t}》：在取目录…", { t: b.title });
    if (page === "shelf" || page === "book" || page === "detail") draw();
    await sleep(cancelling === b.id ? 1000 : 3000);
  }
  throw new Error(t("等太久了"));
}

async function fetchCover(b) {
  if (!b || !b.file || b.coverTried || fs.stat(coverOf(b))) return;
  b.coverTried = true;
  try {
    const r = await remote.call("cover", { id: b.id });
    if (!r.blob) return;
    await remote.save(r.blob, coverOf(b));
    await remote.call("coverDone", { blob: r.blob });
  } catch {}
}

async function work() {
  if (working) return;
  working = true;
  let done = 0, failed = 0, lastError = "", short = 0, stopped = 0;
  while (queue.length) {
    const q = queue.shift();
    nowId = q.id;
    try {
      const r = await downloadOne(q);
      if (r && r.got < r.chapters) short++;
      await fetchCover(find(q.id));
      done++;
    } catch (e) {
      if (e.cancelled) stopped++;
      else {
        failed++;
        lastError = e.message;
      }
    }
    if (cancelling === q.id) cancelling = null;
  }
  working = false;
  nowId = null;
  busy = "";
  note = failed ? t("下载好 {d} 本，{f} 本失败：{e}", { d: done, f: failed, e: lastError }) : t("下载好 {d} 本", { d: done });
  if (stopped) note += t("；取消了 {n} 本（下好的章留在宿主上，再下载会接着下）", { n: stopped });
  if (short) note += t("；{n} 本有章节没取到，下次“下载更新”再试", { n: short });
  draw();
}

// 取消一本：排着的直接拿掉，正在下的叫宿主停。/ Cancel one book: queued ones are dropped, the running one is told to stop
// on the host.
function cancelDownload(id) {
  queue = queue.filter((q) => q.id !== id);
  if (nowId === id && cancelling !== id) {
    cancelling = id;
    remote.call("cancel", { id }).catch(() => {});
  }
  draw();
}

function cancelAll() {
  queue = [];
  if (nowId) cancelDownload(nowId);
  else draw();
}

const isDownloading = (id) => nowId === id || queue.some((q) => q.id === id);

function enqueue(id, fresh) {
  if (!queue.some((q) => q.id === id) && nowId !== id) queue.push({ id, fresh: !!fresh });
  work();
  draw();
}

async function checkUpdates() {
  const ids = books.filter((b) => b.file).map((b) => b.id);
  if (!ids.length) {
    note = t("书架上还没有下好的书");
    return draw();
  }
  busy = t("正在检查更新…");
  note = "";
  draw();
  try {
    await remote.call("updates", { ids });
    let r;
    for (let i = 0; i < 2000; i++) {
      await sleep(2500);
      r = await remote.call("updates", { poll: true });
      if (r.state !== "working") break;
      busy = t("正在检查更新 {d}/{n}…", { d: r.done, n: r.total });
      draw();
    }
    for (const b of books) if (r.totals && r.totals[b.id]) b.remote = r.totals[b.id];
    save();
    const n = books.filter((b) => b.file && (b.remote || 0) > (b.chapters || 0)).length;
    const bad = Object.keys(r.errors || {}).length;
    note = n ? t("{n} 本有新章节", { n }) : t("都是最新的");
    if (bad) note += t("；{n} 本查不了：{e}", { n: bad, e: Object.values(r.errors)[0] });
  } catch (e) {
    note = t("检查更新失败：{e}", { e: e.message });
  }
  busy = "";
  draw();
}

/* ---- 搜索 / Search ---- */

async function doSearch(q0, forBook) {
  let q = q0;
  if (q == null) {
    q = await ui.keyboard({ title: t("搜书"), value: query, placeholder: t("书名或作者") });
    if (q === null) return draw();
  }
  q = q.trim();
  if (!q) return draw();
  if (job) remote.call("searchStop", { job }).catch(() => {});
  switchFor = forBook || null;
  query = q;
  page = "search";
  hits = [];
  errors = [];
  prog = null;
  note = "";
  busy = t("正在搜“{q}”…", { q });
  draw();
  let mine;
  try {
    const r = await remote.call("searchStart", { q });
    mine = job = r.job;
    prog = { finished: 0, total: r.total, done: false };
    draw();
    for (let i = 0; i < 400; i++) {
      await sleep(2000);
      if (job !== mine) return;
      const p = await remote.call("searchPoll", { job: mine });
      if (job !== mine) return;
      hits = p.items;
      errors = p.errors;
      prog = { finished: p.finished, total: p.total, done: p.done };
      busy = p.done ? "" : t("已搜 {a}/{b} 个书源…", { a: p.finished, b: p.total });
      if (p.done && !hits.length) note = t("没有找到");
      if (page === "search" || page === "errors") draw();
      if (p.done) break;
    }
  } catch (e) {
    note = t("搜索失败：{e}", { e: e.message });
  }
  if (job === mine) busy = "";
  if (page === "search") draw();
}

/* ---- 详情 / Details ---- */

async function showDetail(h, from) {
  hit = h;
  detailFrom = from;
  page = "detail";
  note = "";
  const have = find(bookId(h.name, h.author));
  srcIdx = 0;
  if (switchFor) {
    const i = h.srcs.findIndex((s) => s.sid !== switchFor.sid);
    if (i >= 0) srcIdx = i;
  } else if (have) {
    const i = h.srcs.findIndex((s) => s.sid === have.sid);
    if (i >= 0) srcIdx = i;
  }
  loadInfo();
}

async function loadInfo() {
  const h = hit;
  const s = h.srcs[srcIdx];
  info = null;
  infoError = "";
  draw();
  if (!s) return;
  try {
    for (let i = 0; i < 100; i++) {
      const r = await remote.call("detail", { sid: s.sid, bookUrl: s.bookUrl, name: h.name, author: h.author, coverUrl: s.coverUrl });
      if (hit !== h || h.srcs[srcIdx] !== s) return;
      if (r.state === "done") {
        info = r.info;
        break;
      }
      if (r.state === "failed") {
        infoError = r.error;
        break;
      }
      await sleep(2000);
    }
  } catch (e) {
    infoError = e.message;
  }
  if (hit === h && page === "detail") draw();
}

function addBook() {
  const h = hit;
  const s = h.srcs[srcIdx];
  const id = bookId(h.name, h.author);
  let b = find(id);
  if (!b) {
    b = { id, title: h.name, author: h.author, file: "", chapters: 0, got: 0 };
    books.unshift(b);
  }
  Object.assign(b, { sid: s.sid, sname: s.sname, bookUrl: s.bookUrl, coverUrl: s.coverUrl || b.coverUrl || "" });
  if (info) b.remote = info.chapters;
  save();
  enqueue(id, !!b.file);
  note = t("已加入下载，下好会出现在书架和卡上的 books 文件夹里");
  draw();
}

// 换源：这本书改用详情页选的书源，重新下载。/ Switch source: this book moves to the source chosen on the detail page
// and downloads again.
function switchSource() {
  const b = switchFor;
  const s = hit.srcs[srcIdx];
  Object.assign(b, { sid: s.sid, sname: s.sname, bookUrl: s.bookUrl, coverUrl: s.coverUrl || "" });
  b.coverTried = false;
  save();
  switchFor = null;
  enqueue(b.id, true);
  page = "shelf";
  note = t("《{t}》换成“{s}”，正在重新下载", { t: b.title, s: s.sname });
  draw();
}

/* ---- 阅读 / Reading ---- */

async function openBook(b) {
  if (checkFiles(true) && !b.file) {
    note = t("卡上找不到《{t}》的文件，已标成还没下载，可以重新下载", { t: b.title });
    return draw();
  }
  b.seen = Math.max(b.seen || 0, b.chapters || 0);
  save();
  const pos = b.pos || {};
  const r = await ui.read({
    src: "books:" + b.file,
    chapter: pos.chapter || 0,
    offset: pos.offset || 0,
    px: storage.get("px", 40),
    onProgress(p) {
      b.pos = p;
      save();
    },
  });
  if (r.error) note = t("打不开《{t}》：{e}", { t: b.title, e: r.error });
  else {
    b.pos = r;
    storage.set("px", r.px);
    save();
    note = "";
  }
  draw();
}

/* ---- 书源 / Sources ---- */

async function openSources() {
  page = "sources";
  note = "";
  busy = t("正在取书源…");
  draw();
  try {
    srcInfo = await remote.call("sources", {});
  } catch (e) {
    note = t("取不到书源：{e}", { e: e.message });
  }
  busy = "";
  draw();
}

async function openGroup(g) {
  group = g;
  groupList = null;
  page = "group";
  note = "";
  draw();
  try {
    groupList = (await remote.call("sources", { group: g })).list;
  } catch (e) {
    note = t("取不到书源：{e}", { e: e.message });
  }
  draw();
}

async function toggleOne(s) {
  try {
    await remote.call("sourceToggle", { url: s.url, on: !s.on });
    s.on = !s.on;
  } catch (e) {
    note = e.message;
  }
  draw();
}

async function toggleGroup(g, on) {
  try {
    await remote.call("sourceToggle", { group: g.name, on });
    g.on = on ? g.n : 0;
    if (srcInfo) srcInfo.enabled = srcInfo.groups.reduce((a, x) => a + x.on, 0);
  } catch (e) {
    note = e.message;
  }
  draw();
}

async function showUpload() {
  page = "upload";
  upUrl = null;
  note = "";
  draw();
  try {
    upUrl = await remote.call("uploadLink", {});
  } catch (e) {
    note = t("拿不到上传链接：{e}", { e: e.message });
  }
  draw();
}

// 一个书源：启用或停用，或者删掉。/ One source: enable or disable it, or delete it.
function sourceMenu(s) {
  ask = {
    title: s.name,
    text: s.url,
    buttons: [
      { text: t("取消"), onTap() { ask = null; draw(); } },
      { text: t("删除"), onTap() { confirmAsk(t("删除书源“{n}”？", { n: s.name }), t("删掉的书源要重新导入才能回来。"), { url: s.url }); } },
      { text: s.on ? t("停用") : t("启用"), primary: true, onTap() { ask = null; toggleOne(s); } },
    ],
  };
  draw();
}

function confirmAsk(title, text, what) {
  ask = {
    title,
    text,
    buttons: [
      { text: t("取消"), onTap() { ask = null; draw(); } },
      { text: t("删除"), primary: true, onTap() { ask = null; deleteSources(what); } },
    ],
  };
  draw();
}

async function deleteSources(what) {
  busy = t("正在删除…");
  draw();
  try {
    const r = await remote.call("sourceDelete", what);
    note = t("删掉了 {n} 个书源", { n: r.removed });
    srcInfo = await remote.call("sources", {});
    busy = "";
    if (what.url && page === "group") {
      groupList = groupList.filter((x) => x.url !== what.url);
      if (!groupList.length) page = "sources";
    } else page = "sources";
  } catch (e) {
    busy = "";
    note = t("删除失败：{e}", { e: e.message });
  }
  draw();
}

/* ---- 页面 / Pages ---- */

function status(b) {
  if (queue.some((q) => q.id === b.id) || nowId === b.id) return t("等待下载");
  if (!b.file) return b.lost ? t("文件不见了") : t("还没下载");
  const extra = Math.max(b.remote || 0, b.chapters || 0) - (b.seen != null ? b.seen : b.chapters || 0);
  if (extra > 0) return t("+{n} 章", { n: extra });
  return b.pos ? b.pos.pct + "%" : t("未读");
}

const viewButton = () => ({ text: grid ? t("列表") : t("封面"), icon: grid ? "list" : "grid", onTap() { grid = !grid; storage.set("grid", grid); draw(); } });
const shelfButton = () => ({ text: t("书架"), icon: "book", onTap() { page = "shelf"; note = ""; switchFor = null; draw(); } });

function tapShelf(b) {
  if (b.file && !manage) return openBook(b);
  current = b;
  confirmDelete = false;
  page = "book";
  note = "";
  draw();
}

function shelfPage() {
  if (checkFiles()) note = t("有书的文件在卡上找不到了，已标成还没下载");
  const body = [];
  if (busy) body.push({ type: "text", text: busy });
  if (working && nowId && cancelling !== nowId) {
    const items = [{ text: t("取消这本"), onTap() { cancelDownload(nowId); } }];
    if (queue.length) items.push({ text: t("全部取消（还有 {n} 本等着）", { n: queue.length }), onTap: cancelAll });
    body.push({ type: "buttons", items });
  }
  if (note) body.push({ type: "text", text: note });
  const pending = books.filter((b) => b.file && (b.remote || 0) > (b.chapters || 0));
  if (pending.length && !working) body.push({ type: "button", text: t("下载 {n} 本更新", { n: pending.length }), primary: true, onTap() { for (const b of pending) enqueue(b.id, true); } });
  if (!books.length) body.push({ type: "text", text: t("书架是空的。先在宿主面板 › 应用 › 阅读 › 面板里导入书源（或在“书源”页用手机上传），再点“搜索”找书，在详情页点“加入书架并下载”。") });
  else body.push({ type: "section", text: (manage ? t("点一本看详情、换源或删除") + " · " : "") + t("{n} 本", { n: books.length }) });
  if (grid) {
    body.push({ type: "grid", cells: books.map((b) => ({ text: b.title, badge: manage ? t("管理") : status(b), image: b.file && fs.stat(coverOf(b)) ? coverOf(b) : undefined, onTap() { tapShelf(b); } })) });
  } else {
    for (const b of books) body.push({ type: "row", text: b.title, sub: [b.author, b.sname].filter(Boolean).join(" · "), value: manage ? t("管理") : status(b), chevron: manage || !b.file, onTap() { tapShelf(b); } });
  }
  ui.render({
    title: t("阅读"),
    back: true,
    body,
    dock: [
      { text: t("搜索"), icon: "search", onTap() { doSearch(); } },
      { text: working ? t("下载中") : t("检查更新"), icon: "refresh", onTap() { if (!working && !busy) checkUpdates(); } },
      { text: t("书源"), icon: "store", onTap: openSources },
      viewButton(),
      { text: manage ? t("管理完了") : t("管理书架"), icon: manage ? "check" : "gear", onTap() { manage = !manage; draw(); } },
    ],
  });
}

function searchPage() {
  const body = [];
  if (switchFor) body.push({ type: "text", text: t("给《{t}》换源：点一条结果，在详情页选书源。", { t: switchFor.title }) });
  if (busy) body.push({ type: "text", text: busy });
  if (note) body.push({ type: "text", text: note });
  if (prog && prog.done) body.push({ type: "section", text: t("搜了 {n} 个书源，找到 {b} 本", { n: prog.total, b: hits.length }) });
  if (errors.length) body.push({ type: "row", text: t("{n} 个书源出错", { n: errors.length }), chevron: true, onTap() { page = "errors"; draw(); } });
  for (const h of hits) {
    body.push({
      type: "row",
      text: h.name,
      sub: [h.author, t("{n} 个书源", { n: h.n }), h.lastChapter].filter(Boolean).join(" · "),
      value: find(bookId(h.name, h.author)) ? t("书架") : "",
      chevron: true,
      onTap() { showDetail(h, "search"); },
    });
  }
  ui.render({
    title: t("搜索：{q}", { q: query }),
    back: true,
    body,
    dock: [{ text: t("再搜"), icon: "search", onTap() { doSearch(null, switchFor); } }, shelfButton()],
  });
}

function errorsPage() {
  const body = [{ type: "text", text: t("这些书源这次没搜成。用不了的书源可以在宿主面板里停用或删除。") }];
  for (const e of errors) body.push({ type: "row", text: e.name, sub: e.why });
  ui.render({ title: t("出错的书源"), back: true, body });
}

function detailPage() {
  const h = hit;
  const s = h.srcs[srcIdx] || {};
  const d = info || {};
  const have = find(bookId(h.name, h.author));
  const body = [];
  if (note) body.push({ type: "text", text: note });
  body.push({ type: "row", text: t("作者"), value: h.author || d.author || "—" });
  body.push({ type: "row", text: t("书源"), sub: h.srcs.length > 1 ? t("点这里换（共 {n} 个）", { n: h.n }) : "", value: s.sname, chevron: h.srcs.length > 1, onTap() { if (h.srcs.length > 1) { page = "srcs"; draw(); } } });
  const kind = d.kind || h.kind;
  if (kind) body.push({ type: "row", text: t("分类"), value: kind });
  if (info) {
    body.push({ type: "row", text: t("章节"), value: t("{n} 章", { n: d.chapters }) + (d.vip ? t("（{n} 章要付费，多半取不到）", { n: d.vip }) : "") });
    if (d.lastChapter) body.push({ type: "row", text: t("最新"), value: d.lastChapter });
    if (d.wordCount || h.wordCount) body.push({ type: "row", text: t("字数"), value: d.wordCount || h.wordCount });
    if (d.updateTime) body.push({ type: "row", text: t("更新"), value: d.updateTime });
  } else if (infoError) body.push({ type: "text", text: t("这个书源取不到详情：{e}", { e: infoError }) });
  else body.push({ type: "text", text: t("正在向书源取目录…") });
  const intro = d.intro || h.intro;
  if (intro) {
    body.push({ type: "section", text: t("简介") });
    body.push({ type: "text", text: intro });
  }
  if (switchFor) {
    body.push({ type: "button", text: t("《{t}》换成这个书源", { t: switchFor.title }), primary: true, disabled: !info || s.sid === switchFor.sid, onTap: switchSource });
  } else if (have && have.file && have.sid === s.sid) {
    body.push({ type: "button", text: t("开始阅读") + (have.pos ? "（" + have.pos.pct + "%）" : ""), primary: true, onTap() { openBook(have); } });
  } else if (have && (queue.some((q) => q.id === have.id) || nowId === have.id)) {
    if (busy && nowId === have.id) body.push({ type: "text", text: busy });
    body.push({ type: "button", text: cancelling === have.id ? t("正在取消…") : t("取消下载"), disabled: cancelling === have.id, onTap() { cancelDownload(have.id); } });
  } else {
    body.push({ type: "button", text: have ? t("改用这个书源重新下载") : t("加入书架并下载"), primary: true, disabled: !info, onTap: addBook });
  }
  ui.render({ title: h.name, back: true, body });
}

function srcsPage() {
  const body = [{ type: "text", text: t("同一本书在这些书源里都有。选一个，看它的目录和最新章节。") }];
  hit.srcs.forEach((s, i) => {
    body.push({ type: "row", text: s.sname, sub: s.lastChapter, value: i === srcIdx ? t("当前") : "", check: i === srcIdx, onTap() { srcIdx = i; page = "detail"; loadInfo(); } });
  });
  ui.render({ title: t("选书源"), back: true, body });
}

function bookPage() {
  const b = current;
  const body = [
    { type: "row", text: t("作者"), value: b.author || "—" },
    { type: "row", text: t("书源"), value: b.sname || "—" },
    { type: "row", text: t("章节"), value: b.file ? (b.got != null && b.got < b.chapters ? b.got + " / " : "") + t("{n} 章", { n: b.chapters }) + ((b.remote || 0) > b.chapters ? t("，书源上有 {n} 章", { n: b.remote }) : "") : t("还没下载") },
    { type: "row", text: t("文件"), value: b.file ? "books/" + b.file : "—" },
  ];
  if (b.lost) body.push({ type: "text", text: t("卡上的文件不见了（可能在书库里删掉或改名了）。点“下载”重新下，宿主上下好的章还在，很快。") });
  if (b.note) body.push({ type: "text", text: t("上次下载：{e}", { e: b.note }) });
  if (note) body.push({ type: "text", text: note });
  if (b.file) body.push({ type: "button", text: t("阅读") + (b.pos ? "（" + b.pos.pct + "%）" : ""), primary: true, onTap() { openBook(b); } });
  if (isDownloading(b.id)) {
    if (nowId === b.id && busy) body.push({ type: "text", text: busy });
    body.push({ type: "button", text: cancelling === b.id ? t("正在取消…") : t("取消下载"), disabled: cancelling === b.id, onTap() { cancelDownload(b.id); } });
  } else body.push({ type: "button", text: b.file ? t("下载更新（只取新章）") : t("下载"), onTap() { enqueue(b.id, true); page = "shelf"; draw(); } });
  body.push({ type: "button", text: t("换源"), onTap() { doSearch(b.title, b); } });
  body.push({ type: "button", text: t("从书架删除"), onTap() { confirmDelete = true; draw(); } });
  const dialog = confirmDelete && {
    title: t("删除《{t}》？", { t: b.title }),
    text: t("从书架上拿掉，同时删除卡上的文件和宿主上下好的章节。"),
    buttons: [
      { text: t("取消"), onTap() { confirmDelete = false; draw(); } },
      {
        text: t("删除"),
        primary: true,
        onTap() {
          if (b.file) {
            fs.remove("books:" + b.file);
            fs.remove(coverOf(b));
          }
          books = books.filter((x) => x.id !== b.id);
          save();
          remote.call("remove", { id: b.id }).catch(() => {});
          confirmDelete = false;
          page = "shelf";
          note = t("已删除《{t}》", { t: b.title });
          draw();
        },
      },
    ],
  };
  ui.render({ title: b.title, back: true, body, dialog });
}

function sourcesPage() {
  const body = [];
  if (busy) body.push({ type: "text", text: busy });
  if (note) body.push({ type: "text", text: note });
  const s = srcInfo;
  if (s) {
    body.push({ type: "row", text: t("书源"), value: t("{n} 个，启用 {on} 个", { n: s.total, on: s.enabled }) });
    if (s.total) body.push({ type: "row", text: t("能用 / 部分功能做不了 / 用不了"), value: s.ok + " / " + s.partial + " / " + s.bad });
    if (s.groups.length) body.push({ type: "section", text: t("分组") });
    for (const g of s.groups) body.push({ type: "row", text: g.name, value: t("{on}/{n} 启用", { on: g.on, n: g.n }), chevron: true, onTap() { openGroup(g.name); } });
    if (!s.total) body.push({ type: "text", text: t("还没有书源。") });
    if (s.bad) {
      body.push({
        type: "button",
        text: t("删掉用不了的 {n} 个", { n: s.bad }),
        onTap() { confirmAsk(t("删掉用不了的 {n} 个书源？", { n: s.bad }), t("删掉的书源要重新导入才能回来。"), { bad: true }); },
      });
    }
  }
  body.push({ type: "section", text: t("导入书源") });
  body.push({ type: "text", text: t("在宿主面板 › 应用 › 阅读 › 面板里填书源网址导入（可以订阅，以后自动更新），也可以粘贴书源 JSON，或者用手机扫码上传 JSON 文件。书源是别人写的规则和脚本，只导入信得过的。") });
  body.push({ type: "button", text: t("手机上传书源"), onTap: showUpload });
  ui.render({ title: t("书源"), back: true, body, dialog: ask || undefined, dock: [shelfButton(), { text: t("刷新"), icon: "refresh", onTap: openSources }] });
}

function groupPage() {
  const body = [];
  if (note) body.push({ type: "text", text: note });
  const g = srcInfo && srcInfo.groups.find((x) => x.name === group);
  if (g) {
    const on = g.on < g.n;
    body.push({ type: "row", text: t("整组"), value: t("{on}/{n} 启用", { on: g.on, n: g.n }) });
    body.push({ type: "button", text: on ? t("全部启用") : t("全部停用"), async onTap() { await toggleGroup(g, on); openGroup(group); } });
    body.push({ type: "button", text: t("删掉整组"), onTap() { confirmAsk(t("删掉“{g}”里的 {n} 个书源？", { g: g.name, n: g.n }), t("删掉的书源要重新导入才能回来。"), { group: g.name }); } });
  }
  if (!groupList) body.push({ type: "text", text: t("正在取…") });
  else {
    body.push({ type: "section", text: t("点一行启用、停用或删除") });
    for (const s of groupList) {
      const st = s.status === "bad" ? t("用不了") : s.status === "partial" ? t("部分功能做不了") : "";
      body.push({ type: "row", text: s.name, sub: [st, s.issues].filter(Boolean).join(t("：")), check: !!s.on, onTap() { sourceMenu(s); } });
    }
  }
  ui.render({ title: group, back: true, body, dialog: ask || undefined }, { keepPage: "group" });
}

function uploadPage() {
  const body = [{ type: "text", text: t("手机和宿主连同一个网络（或宿主开了外网访问），扫码打开上传页，粘贴书源网址（可以订阅），或者选书源 JSON 文件。传完回来点“刷新”。") }];
  if (note) body.push({ type: "text", text: note });
  if (upUrl) {
    body.push({ type: "qr", value: upUrl.url, size: 220 });
    body.push({ type: "text", text: t("30 分钟内有效，只能传一次。") });
    body.push({ type: "button", text: t("换一个二维码"), onTap: showUpload });
  } else if (!note) body.push({ type: "text", text: t("正在向宿主要上传链接…") });
  ui.render({ title: t("手机上传书源"), back: true, body, dock: [{ text: t("刷新"), icon: "refresh", onTap: openSources }] });
}

function draw() {
  if (page === "search") searchPage();
  else if (page === "errors") errorsPage();
  else if (page === "detail" && hit) detailPage();
  else if (page === "srcs" && hit) srcsPage();
  else if (page === "book" && current) bookPage();
  else if (page === "sources") sourcesPage();
  else if (page === "group") groupPage();
  else if (page === "upload") uploadPage();
  else shelfPage();
}

app.onBack(() => {
  if (ask) ask = null;
  else if (confirmDelete) confirmDelete = false;
  else if (page === "errors") page = "search";
  else if (page === "srcs") page = "detail";
  else if (page === "detail") page = detailFrom;
  else if (page === "group" || page === "upload") return openSources();
  else if (page === "search" && switchFor) {
    page = "book";
    current = switchFor;
    switchFor = null;
  } else if (page !== "shelf") {
    page = "shelf";
    switchFor = null;
  } else return app.exit();
  note = "";
  draw();
});

draw();
(async () => {
  for (const b of books.slice()) {
    if (working) return;
    await fetchCover(b);
  }
})();
