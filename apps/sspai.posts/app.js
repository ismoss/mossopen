// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 少数派（设备部分），界面照懂球帝应用：顶上分类（推荐、Matrix、派早报、应用推荐……），刷新在标题栏右边，下面是文章
// 卡片（左边灰度题图、标题、作者和时间、评论数和赞数），翻到最后“加载更多”。
// - 宿主不定时去拉：设备点什么，才请宿主去取什么。每个分类的列表存在设备上，离线也能看上次的。
// - 点开一篇：带图的正文由宿主做成一本小 EPUB（图片穿插在文字中间），存进应用缓存（最多 30 篇、48 MB，旧的先删），
//   直接用系统阅读页看，看完回到文章页的评论；只有文字的正文不做 EPUB，直接显示在文章页“正文”这一栏。顶上
//   “正文 | 评论 N”，评论是纯文字，不登录只有热门评论。两小时内再打开直接读卡上的。会员文章宿主取不到，会说明。
// sspai (device half), laid out like the Dongqiudi app: tabs on top (picks, Matrix, the morning brief, app picks,
// ...), refresh in the title bar, then article cards (a gray header picture on the left, the title, author and time,
// comment and like counts) with "加载更多" at the end.
// - The host never pulls on a timer: it fetches only what the device asks for. Each tab's list is kept on the device
//   and readable offline.
// - Opening an article: a body with pictures becomes a small EPUB on the host (pictures inline), kept in the app cache
//   (at most 30 and 48 MB, oldest out first) and opened straight in the system reader, landing on the article's
//   comments afterwards; a text-only body skips the EPUB and shows under "正文" on the article page. "正文 | 评论 N"
//   sits on top; comments are plain text, and signed out only the hot ones are available. Within two hours it opens
//   from the card. Member-only articles cannot be fetched by the host, which says so.

const KEEP = 200;                  // 每个分类在设备上最多留几条 / Most entries kept per tab on the device
const POST_FRESH = 2 * 3600e3;     // 卡上的文章两小时内直接读 / Articles on the card open directly for two hours

let tabs = storage.get("tabs", []);          // [{id, name}]
let tab = storage.get("tab", "");
let lists = storage.get("lists", {});        // tab → [row]
let nexts = storage.get("nexts", {});        // tab → 下一页的 offset / next-page offset
let seen = storage.get("seen", []);
let cached = storage.get("cached", []);      // 卡上的文章 id，新的在前 / Articles on the card, newest first
let cachedAt = storage.get("cachedAt", {});
let busy = "";
let note = "";
let loading = null;      // 正在取的文章 / The article being fetched
let art = null;          // 打开的文章页 {post, tab: 0 正文 | 1 评论, body, comments} / The open article page
let textAt = storage.get("textAt", {});      // 纯文字文章存下的时间 / When text-only articles were kept

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const join = (parts) => parts.filter(Boolean).join(" · ");
const thumbPath = (id) => "data:thumbs.pack#" + id;
const postPath = (id) => "data:cache/" + id + ".epub";
const textPath = (id) => "data:text.pack#" + id;

function save() {
  storage.set("tabs", tabs);
  storage.set("tab", tab);
  storage.set("lists", lists);
  storage.set("nexts", nexts);
  storage.set("seen", seen);
  storage.set("cached", cached);
  storage.set("cachedAt", cachedAt);
  storage.set("textAt", textAt);
}

/* ---- 列表 / Lists ---- */

async function loadTabs() {
  try {
    const r = await remote.call("tabs", {});
    if (r.tabs && r.tabs.length) tabs = r.tabs;
  } catch (e) {
    if (!tabs.length) note = "分类没取到：" + e.message;
  }
  if (!tabs.some((t) => t.id === tab) && tabs.length) tab = tabs[0].id;
  save();
}

// 第一页：新的一批放上面，原来的接在后面；第一次取到的整批算看过。/ The first page: the new batch on top with the old
// entries below; a first fetch counts as seen.
async function loadList(fresh) {
  if (!tab) return draw();
  const here = tab;
  busy = fresh ? "正在请宿主去少数派取…" : "正在取…";
  note = "";
  draw();
  try {
    const r = await remote.call("list", { tab: here, fresh });
    const old = lists[here] || [];
    if (!old.length) seen = [...r.items.map((b) => b.id), ...seen].slice(0, 800);
    const had = new Set(old.map((b) => b.id));
    const ids = new Set(r.items.map((b) => b.id));
    const added = old.length ? r.items.filter((b) => !had.has(b.id)).length : 0;
    lists[here] = [...r.items, ...old.filter((b) => !ids.has(b.id))].slice(0, KEEP);
    if (!old.length || !nexts[here]) nexts[here] = r.next || "";
    if (fresh) note = added ? "新到 " + added + " 条" : "没有新的";
    save();
  } catch (e) {
    note = "没取到：" + e.message;
  }
  busy = "";
  draw();
  fetchThumbs();
}

async function loadMore() {
  const here = tab;
  if (!nexts[here]) return;
  busy = "正在取更早的…";
  note = "";
  draw();
  try {
    const r = await remote.call("list", { tab: here, next: nexts[here] });
    const have = new Set((lists[here] || []).map((b) => b.id));
    const got = r.items.filter((b) => !have.has(b.id));
    lists[here] = [...(lists[here] || []), ...got].slice(0, KEEP);
    nexts[here] = lists[here].length >= KEEP ? "" : r.next || "";
    note = got.length ? "又取到 " + got.length + " 条" : "没有更早的了";
    save();
  } catch (e) {
    note = "没取到：" + e.message;
  }
  busy = "";
  draw();
  fetchThumbs();
}

// 后台一张张取封面，每到三张重画。/ Fetch covers one by one in the background, redrawing every three.
const thumbTried = new Set();
let fetching = false;
// 一批批取缩略图（固件有 remote.unpack 时）：先取眼前这一页附近的，每批 8 张一个包，取到一批重画一次；没取完的（老
// 固件、批量出错）交给下面一张张取的老办法。/ Fetch thumbnails in batches (when the firmware has remote.unpack): those
// near the page in view first, 8 per bundle, redrawing after each; whatever is left (older firmware, a failed batch)
// goes to the old one-by-one loop below.
async function fetchThumbs() {
  if (fetching || !remote.unpack) return fetchThumbsOne();
  fetching = true;
  const here = tab;
  try {
    for (;;) {
      if (!(tab === here && !loading && !art)) break;
      const span = (lists[here] || []).slice(0, 150);
      const todo = nearView(span.filter((b) => b.img && !thumbTried.has(b.id) && !fs.stat(thumbPath(b.id))), span).slice(0, 8);
      if (!todo.length) break;
      for (const b of todo) thumbTried.add(b.id);
      let got = 0;
      try {
        const r = await remote.call("thumbs", { items: todo.map((b) => ({ id: b.id, url: b.img })) });
        if (r.blob) got = await remote.unpack(r.blob, "data:thumbs.pack");
        if (r.missing && r.missing.length) console.log("thumbs: none for " + r.missing.join(","));
      } catch (e) {
        console.log("thumbs: " + e.message);
        for (const b of todo) thumbTried.delete(b.id);
        break;
      }
      if (got && (tab === here && !loading && !art)) draw();
    }
  } finally {
    fetching = false;
  }
  return fetchThumbsOne();
}

// 按眼前这一页排：这一页上的先，后面的接着，前面的最后（ui.page 固件 0.0.22 起才有，按页数平分估一下位置）。
// Order by the page in view: those on it first, then those after, those before last (ui.page exists from firmware
// 0.0.22; the position is estimated by splitting the list evenly over the pages).
function nearView(todo, span) {
  const pg = ui.page ? ui.page() : null;
  if (!pg || pg.pages <= 1 || !span.length) return todo;
  const lo = Math.floor((span.length * pg.page) / pg.pages);
  const at = new Map(span.map((b, i) => [b.id, i]));
  const rank = (b) => {
    const i = at.get(b.id);
    return i >= lo ? i - lo : span.length + lo - i;
  };
  return todo.slice().sort((a, b) => rank(a) - rank(b));
}

async function fetchThumbsOne() {
  if (fetching) return;
  fetching = true;
  const here = tab;
  let fresh = 0;
  try {
    for (const b of (lists[here] || []).slice(0, 150)) {
      if (tab !== here || loading || art) break;
      if (!b.img || thumbTried.has(b.id) || fs.stat(thumbPath(b.id))) continue;
      thumbTried.add(b.id);
      try {
        const r = await remote.call("thumb", { id: b.id, url: b.img });
        if (!r.blob) continue;
        await remote.save(r.blob, thumbPath(b.id));
        await remote.call("thumbDone", { id: b.id });
      } catch (e) {
        console.log("thumb " + b.id + ": " + e.message);
        continue;
      }
      if (++fresh % 3 === 0) draw();
    }
  } finally {
    fetching = false;
  }
  if (fresh % 3 && !loading && !art) draw();
}

/* ---- 文章 / Articles ---- */

// 卡上最多留 30 篇、合计 48 MB，旧的先删。/ Keep at most 30 articles and 48 MB on the card, oldest out first.
function trimCache() {
  let total = 0;
  cached = cached.filter((id, i) => {
    const st = fs.stat(postPath(id));
    total += st ? st.size : 0;
    const keep = st && i < 30 && (i === 0 || total <= 48 * 1024 * 1024);
    if (!keep) {
      fs.remove(postPath(id));
      delete cachedAt[id];
    }
    return keep;
  });
}

function keptText(id) {
  if (Date.now() - (textAt[id] || 0) > POST_FRESH) return null;
  try {
    return JSON.parse(fs.readText(textPath(id)) || "null");
  } catch {
    return null;
  }
}

async function openArticle(b) {
  seen = [b.id, ...seen.filter((x) => x !== b.id)].slice(0, 800);
  const page = { post: b, tab: 0, body: null, comments: null };
  const file = postPath(b.id);
  const have = !!fs.stat(file);
  if (have && Date.now() - (cachedAt[b.id] || 0) < POST_FRESH) return readArticle(page);
  const text = keptText(b.id);
  if (text) {
    page.body = text.body;
    art = page;
    draw();
    return loadComments(page);
  }
  const me = { post: b };
  loading = me;
  busy = "宿主正在取文章和图片…";
  note = "";
  draw();
  let err = "";
  try {
    let r;
    for (let i = 0; i < 90; i++) {
      r = await remote.call("article", { id: b.id, fresh: have });
      if (loading !== me) return;   // 返回了：不等了 / Backed out: stop waiting
      if (r.state !== "working") break;
      await sleep(2000);
      if (loading !== me) return;
    }
    if (r.state === "failed") throw new Error(r.error || "宿主没说原因");
    if (r.state === "done" && r.text && Array.isArray(r.body)) {
      // 纯文字：不下载，直接显示在文章页。/ Text only: nothing to download; shown on the article page.
      fs.writeText(textPath(b.id), JSON.stringify({ body: r.body }));
      textAt[b.id] = Date.now();
      for (const id of Object.keys(textAt).sort((x, y) => textAt[y] - textAt[x]).slice(100)) delete textAt[id];
      save();
      loading = null;
      busy = "";
      page.body = r.body;
      art = page;
      draw();
      return loadComments(page);
    }
    if (r.state !== "done" || !r.blob) throw new Error(r.state === "done" ? "宿主没给文件" : "等太久了");
    busy = "存到卡上…";
    draw();
    await remote.save(r.blob, file);
    await remote.call("release", { id: b.id }).catch(() => {});
    cached = [b.id, ...cached.filter((x) => x !== b.id)];
    cachedAt[b.id] = Date.now();
    trimCache();
    save();
  } catch (e) {
    err = e.message;
  }
  if (loading !== me) return;
  loading = null;
  busy = "";
  // 取不到时有旧的就读旧的。/ When it fails, read the old copy if there is one.
  if (err && !have) {
    note = "文章没取到：" + err;
    return draw();
  }
  if (err) note = "没取到最新的（" + err + "），显示的是之前存的";
  return readArticle(page);
}

// 用阅读页看正文；看完回到文章页的评论。/ Read the body in the reader; back from it lands on the article's comments.
async function readArticle(page) {
  const b = page.post, file = postPath(b.id);
  save();
  const r = await ui.read({ src: file, px: storage.get("px", 44) });
  if (r.error) {
    // 打不开就删掉卡上这份，再点会重新取。/ When it will not open, drop the card copy so the next tap fetches again.
    fs.remove(file);
    cached = cached.filter((x) => x !== b.id);
    delete cachedAt[b.id];
    note = "打不开：" + r.error + "（再点一次会重新取）";
    save();
    return draw();
  }
  if (r.px) storage.set("px", r.px);
  page.tab = 1;
  art = page;
  draw();
  await loadComments(page);
}

async function loadComments(page) {
  if (page.comments) return draw();
  busy = "正在取评论…";
  draw();
  try {
    page.comments = await remote.call("comments", { id: page.post.id });
  } catch (e) {
    note = "评论没取到：" + e.message;
  }
  if (art !== page) return;
  busy = "";
  draw();
}

/* ---- 页面 / Pages ---- */

function card(b) {
  return {
    type: "post",
    author: b.author || "少数派",
    meta: join([b.time, b.matrix ? "Matrix" : ""]),
    text: b.title,
    lines: 3,
    image: b.img ? thumbPath(b.id) : undefined,
    imageLeft: true,
    dot: !seen.includes(b.id),
    foot: join([b.comments ? "评论 " + b.comments : "", b.likes ? "赞 " + b.likes : ""]) || undefined,
    onTap() { openArticle(b); },
  };
}

function mainPage() {
  const body = [];
  if (tabs.length) {
    body.push({
      type: "tabs",
      items: tabs.map((t) => t.name),
      value: Math.max(0, tabs.findIndex((t) => t.id === tab)),
      onChange(i) {
        tab = tabs[i].id;
        note = "";
        save();
        if (!(lists[tab] || []).length) loadList(false);
        else {
          draw();
          fetchThumbs();
        }
      },
    });
  }
  if (busy) body.push({ type: "text", text: busy });
  if (note) body.push({ type: "text", text: note });
  const items = lists[tab] || [];
  if (!items.length && !busy) body.push({ type: "text", text: "还没有内容，点“刷新”。" });
  for (const b of items) body.push(card(b));
  if (items.length && !busy) {
    if (nexts[tab]) body.push({ type: "button", text: "加载更多", onTap: loadMore });
    else body.push({ type: "section", text: "没有更早的了" });
  }
  // 看完文章回来停在刚才那页。/ Back from an article lands on the same page.
  // 刷新在标题栏右边（刷新图标，正在刷新时变灰）；老固件不认图标，照样显示“刷新”两个字。/ Refresh sits at the right
  // of the title bar (a refresh icon, grayed while busy); older firmware ignores the icon and shows the word.
  const actions = [{ text: "刷新", icon: "refresh", disabled: !!busy, onTap: () => loadList(true) }];
  ui.render({ title: "少数派", back: true, body, actions }, { keepPage: "list-" + tab });
}

function loadingPage() {
  const body = [{ type: "post", avatar: false, author: loading.post.author || "少数派", text: loading.post.title, lines: 3 }];
  if (busy) body.push({ type: "text", text: busy });
  ui.render({ title: "文章", back: true, body });
}

function articlePage() {
  const b = art.post;
  const c = art.comments;
  const body = [{
    type: "tabs",
    items: ["正文", "评论 " + (b.comments || (c ? c.total : 0))],
    value: art.tab,
    onChange(i) {
      // 有 EPUB 的文章点“正文”回到阅读页。/ For an article with an EPUB, "正文" goes back to the reader.
      if (i === 0 && !art.body) return readArticle(art);
      art.tab = i;
      draw();
    },
  }];
  if (busy) body.push({ type: "text", text: busy });
  if (note) body.push({ type: "text", text: note });
  if (art.tab === 0 && art.body) {
    body.push({ type: "post", avatar: false, author: b.author || "少数派", meta: b.time, text: b.title, lines: 3 });
    for (const p of art.body) body.push({ type: "text", text: p });
  } else if (c) {
    // 不登录只拿得到热门评论，比文章的评论数少时说一声。/ Signed out only the hot comments come back; say so when
    // there are fewer than the article's count.
    if (c.hot && (b.comments || 0) > c.list.length) body.push({ type: "text", text: c.list.length ? "不登录只看得到热门评论。" : "还没有热门评论（不登录只看得到热门的）。" });
    else if (!c.list.length) body.push({ type: "text", text: "还没有评论。" });
    for (const x of c.list) {
      body.push({ type: "post", avatar: false, author: x.u, meta: x.t, text: x.c, lines: 8, foot: x.n ? "赞 " + x.n : undefined });
    }
  }
  ui.render({ title: "文章", back: true, body });
}

function draw() {
  if (loading) loadingPage();
  else if (art) articlePage();
  else mainPage();
}

app.onBack(() => {
  if (loading || art) {
    loading = null;
    art = null;
    busy = "";
    note = "";
    draw();
    fetchThumbs();
  } else app.exit();
});

draw();
(async () => {
  await loadTabs();
  if (!(lists[tab] || []).length) await loadList(false);
  else {
    draw();
    fetchThumbs();
  }
})();
