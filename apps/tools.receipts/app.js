// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 收据夹（设备部分）。收据都在宿主上（手机客户端拍了传过去），这里按序号增量同步索引，按月份存成 data:m<年-月>.json；
// 首页按月份看列表或缩略图，点开看详情、整屏看图（宿主切好的 CBZ，存 data:img/<id>.cbz）。缓存：缩略图放打包缓存
// data:thumbs.pack（系统自己轮换），整图最多 200 MB、最久没看的先删；收藏的整图主动下载、不算额度、不会被清，取消
// 收藏后按刚看过回到普通缓存。导出存进 pictures:收据夹/。改信息、删除要联网；收藏离线也能点，联网后交给宿主。
// Receipts (device half). Receipts live on the host (sent by the phone client); this side syncs the index by seq and
// keeps it per month in data:m<year-month>.json. Home lists months as rows or thumbnails; a receipt opens to details
// and a full-screen view (the host's per-screen CBZ, kept as data:img/<id>.cbz). Caching: thumbnails in the pack cache
// data:thumbs.pack (rotated by the system), full pictures up to 200 MB with the least recently viewed going first;
// favorites are fetched ahead, uncounted and never evicted, and rejoin the normal cache as just viewed when
// unfavorited. Export writes to pictures:收据夹/. Edits and removal need the host; favoriting works offline and is
// handed over once online.

// 多语言：界面文字照旧写中文，用 t() 包起来，按系统语言查 i18n/（固件 0.0.28 起有 os.t；老固件原样显示中文）。
// Multilingual: UI text stays in Chinese wrapped in t(), looked up in i18n/ by the system language (os.t from
// firmware 0.0.28; older firmware shows the Chinese as is).
const t = (s, a) => (os.t ? os.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);
const N_ = (s) => s;

const CACHE_MAX = 200 * 1048576;
const FAV_WARN = 500 * 1048576;
const PREFETCH = 20;
const OUT_DIR = "pictures:收据夹";
const APK = "https://github.com/ismoss/mossopen/releases/download/receipts-android-latest/treaderos-receipts.apk";
const WEEK = [N_("周日"), N_("周一"), N_("周二"), N_("周三"), N_("周四"), N_("周五"), N_("周六")];

let seq = storage.get("seq", 0);
let months = storage.get("months", {});     // {ym: {n, sum}}
let favs = storage.get("favs", {});         // {id: ym}
let imgs = storage.get("imgs", {});         // {id: [上次看的秒, 字节]} / {id: [last viewed s, bytes]}
let pend = storage.get("pend", []);         // 离线点的收藏 [{id, fav}] / Favorites set offline
let tags = storage.get("tags", ["买菜", "餐饮", "医疗", "交通", "家居", "其他"]);
let view = storage.get("view", 0);          // 0 列表 1 缩略图 2 收藏 / 0 list, 1 thumbnails, 2 favorites
let lastSync = storage.get("lastSync", 0);

let online = null;      // null 还没试过 / not tried yet
let syncing = false;
let status = "";
let redraw = () => home();
const stack = [];       // 返回时回到的页面 / Pages to go back to

// ---- 小工具 / Helpers ----

const money = (n) => (n === null || n === undefined || n === "" ? "—" : "¥" + Number(n).toFixed(2));
const ymOf = (at) => String(at || "").slice(0, 7);
const md = (at) => String(at).slice(5, 10);
const wd = (at) => t(WEEK[new Date(String(at).slice(0, 10) + "T00:00:00").getDay()]);
const hm = (at) => String(at).slice(11, 16);
const monthName = (ym) => t("{y} 年 {m} 月", { y: ym.slice(0, 4), m: Number(ym.slice(5, 7)) });
const nowS = () => Math.floor(Date.now() / 1000);
const mb = (n) => (n / 1048576).toFixed(n >= 10 * 1048576 ? 0 : 1) + " MB";
const note = (msg) => ui.note && ui.note(msg);
const sortedMonths = () => Object.keys(months).sort().reverse();
const pad = (n) => String(n).padStart(2, "0");
function stamp(ms) {
  const d = new Date(ms);
  return pad(d.getMonth() + 1) + "-" + pad(d.getDate()) + " " + pad(d.getHours()) + ":" + pad(d.getMinutes());
}

function readMonth(ym) {
  const text = fs.readText("data:m" + ym + ".json");
  if (!text) return [];
  try {
    return JSON.parse(text);
  } catch (e) {
    return [];
  }
}

function writeMonth(ym, list) {
  if (!list.length) {
    fs.remove("data:m" + ym + ".json");
    delete months[ym];
  } else {
    list.sort((a, b) => (a.at < b.at ? 1 : a.at > b.at ? -1 : 0));
    fs.writeText("data:m" + ym + ".json", JSON.stringify(list));
    months[ym] = { n: list.length, sum: Math.round(list.reduce((s, r) => s + (r.amount || 0), 0) * 100) / 100 };
  }
  storage.set("months", months);
}

// 只存设备要用的字段。/ Keep only the fields the device uses.
const slim = (r) => ({ id: r.id, at: r.at, shop: r.shop, amount: r.amount, tag: r.tag, note: r.note, pay: r.pay, fav: !!r.fav, pages: r.pages, from: r.from, added: r.added });

// 宿主说这张已经删掉了（宿主按设备语言翻，和这里的 t 查同一份 i18n/）。/ The host says the receipt is gone (it
// translates by the device language, from the same i18n/ as t here).
const gone = (e) => /删掉/.test(e.message) || e.message === t("这张收据已经删掉了");

function findItem(id) {
  const ym = favs[id];
  if (ym) {
    const hit = readMonth(ym).find((r) => r.id === id);
    if (hit) return hit;
  }
  for (const m of sortedMonths()) {
    const hit = readMonth(m).find((r) => r.id === id);
    if (hit) return hit;
  }
  return null;
}

// ---- 缓存 / Cache ----

const imgPath = (id) => "data:img/" + id + ".cbz";
const covPath = (id) => "data:img/" + id + ".cov";
const thumbPath = (id) => "data:thumbs.pack#" + id;
const cached = (id) => !!imgs[id] && !!fs.stat(imgPath(id));

function thumbOf(r) {
  if (favs[r.id] && fs.stat(covPath(r.id))) return covPath(r.id);
  return thumbPath(r.id);
}

function dropCache(id) {
  fs.remove(imgPath(id));
  fs.remove(covPath(id));
  fs.remove(thumbPath(id));
  delete imgs[id];
  storage.set("imgs", imgs);
}

function cacheBytes() {
  let normal = 0, fav = 0, n = 0;
  for (const id in imgs) {
    n++;
    if (favs[id]) fav += imgs[id][1];
    else normal += imgs[id][1];
  }
  return { normal, fav, n };
}

// 普通缓存超过 200 MB 时删最久没看的；收藏的不动。/ Over 200 MB of normal cache: drop the least recently viewed;
// favorites stay.
function evict() {
  let { normal } = cacheBytes();
  if (normal <= CACHE_MAX) return;
  const old = Object.keys(imgs).filter((id) => !favs[id]).sort((a, b) => imgs[a][0] - imgs[b][0]);
  for (const id of old) {
    if (normal <= CACHE_MAX) break;
    normal -= imgs[id][1];
    fs.remove(imgPath(id));
    fs.remove(covPath(id));
    delete imgs[id];
  }
  storage.set("imgs", imgs);
}

// 从宿主取一张的整图（CBZ）存进缓存；收藏的顺手做一个封面（不怕缩略图被轮换掉）。/ Fetch one receipt's CBZ into the
// cache; a favorite also gets a cover made locally so it never depends on the rotating thumbnail pack.
async function fetchImg(id) {
  const r = await remote.call("pages", { id });
  await remote.save(r.blob, imgPath(id));
  const st = fs.stat(imgPath(id));
  imgs[id] = [nowS(), st ? st.size : r.size || 0];
  storage.set("imgs", imgs);
  if (favs[id]) fs.makeCover(imgPath(id), covPath(id));
  evict();
}

// 后台预取：先补收藏的，再补最近的 20 张。一张一张来，离开应用就停。/ Background prefetch: missing favorites first,
// then the latest 20, one at a time; stops when the app is left.
let prefetching = false;
async function prefetch() {
  if (prefetching || !online) return;
  prefetching = true;
  try {
    const want = Object.keys(favs).filter((id) => !cached(id));
    for (const m of sortedMonths()) {
      if (want.length >= Object.keys(favs).length + PREFETCH) break;
      for (const r of readMonth(m)) {
        if (want.length >= Object.keys(favs).length + PREFETCH) break;
        if (!cached(r.id) && want.indexOf(r.id) < 0) want.push(r.id);
      }
    }
    // 最近的不该挤掉更近看过的：只在还有余量时取。/ Recent ones must not push out viewed ones: only with room left.
    for (const id of want) {
      if (!favs[id] && cacheBytes().normal > CACHE_MAX * 0.9) continue;
      try {
        await fetchImg(id);
      } catch (e) {
        if (gone(e)) continue;
        break;
      }
    }
    for (const id in favs) if (cached(id) && !fs.stat(covPath(id))) fs.makeCover(imgPath(id), covPath(id));
  } finally {
    prefetching = false;
  }
}

// 缩略图：没有的按 8 张一批取，取到一批重画一次。/ Thumbnails: missing ones in batches of 8, redrawing after each.
let thumbBusy = false;
async function thumbs(list) {
  if (thumbBusy || !online || !remote.unpack) return;
  const need = list.filter((r) => !(favs[r.id] && fs.stat(covPath(r.id))) && !fs.stat(thumbPath(r.id))).map((r) => r.id);
  if (!need.length) return;
  thumbBusy = true;
  try {
    for (let i = 0; i < need.length; i += 8) {
      const r = await remote.call("thumbs", { ids: need.slice(i, i + 8) });
      if (r.blob) await remote.unpack(r.blob, "data:thumbs.pack");
      redraw();
    }
  } catch (e) {
    console.log("thumbs: " + e.message);
  } finally {
    thumbBusy = false;
  }
}

// ---- 同步 / Sync ----

function applyRemoved(removed) {
  const byYm = {};
  for (const x of removed) (byYm[x.ym] = byYm[x.ym] || []).push(x);
  for (const ym in byYm) {
    const gone = {};
    for (const x of byYm[ym]) gone[x.id] = x;
    if (months[ym]) writeMonth(ym, readMonth(ym).filter((r) => !gone[r.id]));
    for (const x of byYm[ym]) {
      if (x.moved) continue;
      delete favs[x.id];
      dropCache(x.id);
    }
  }
  storage.set("favs", favs);
}

function applyItems(items) {
  const byYm = {};
  for (const r of items) (byYm[ymOf(r.at)] = byYm[ymOf(r.at)] || []).push(slim(r));
  for (const ym in byYm) {
    const list = readMonth(ym);
    for (const r of byYm[ym]) {
      const i = list.findIndex((x) => x.id === r.id);
      if (i >= 0) list[i] = r;
      else list.push(r);
      const wasFav = !!favs[r.id];
      if (r.fav) favs[r.id] = ym;
      else delete favs[r.id];
      // 取消收藏：按刚看过回到普通缓存。/ Unfavorited: back to the normal cache as just viewed.
      if (wasFav && !r.fav && imgs[r.id]) imgs[r.id][0] = nowS();
    }
    writeMonth(ym, list);
  }
  storage.set("favs", favs);
  storage.set("imgs", imgs);
}

// 本地改一条（收藏、编辑后宿主回来的那条）：日期跨月时先从旧月份拿掉。/ Apply one entry locally (a favorite, or the
// one the host returned after an edit); a date moved to another month leaves the old month first.
function upsertLocal(r, oldYm) {
  if (oldYm && oldYm !== ymOf(r.at) && months[oldYm]) writeMonth(oldYm, readMonth(oldYm).filter((x) => x.id !== r.id));
  applyItems([r]);
}

async function flushPending() {
  while (pend.length) {
    const op = pend[0];
    try {
      await remote.call("update", { id: op.id, fav: op.fav });
    } catch (e) {
      if (!gone(e)) throw e;
    }
    pend.shift();
    storage.set("pend", pend);
  }
}

async function sync(manual) {
  if (syncing) return;
  syncing = true;
  status = t("正在同步…");
  redraw();
  try {
    await flushPending();
    let full = seq === 0;
    for (;;) {
      const r = await remote.call("list", { since: seq });
      if (r.reset) {
        // 太久没同步：整个重来（图片缓存留着，最后再清掉已经删掉的）。/ Too long since the last sync: start over,
        // keeping the picture cache and pruning removed ones at the end.
        for (const m of sortedMonths()) fs.remove("data:m" + m + ".json");
        months = {};
        favs = {};
        storage.set("months", months);
        full = true;
      }
      applyRemoved(r.removed || []);
      applyItems(r.items || []);
      seq = r.cursor;
      storage.set("seq", seq);
      if (r.tags && r.tags.length) tags = r.tags, storage.set("tags", tags);
      if (!r.more) break;
    }
    if (full) {
      const all = {};
      for (const m of sortedMonths()) for (const x of readMonth(m)) all[x.id] = 1;
      for (const id in imgs) if (!all[id]) dropCache(id);
    }
    online = true;
    lastSync = Date.now();
    storage.set("lastSync", lastSync);
    status = manual ? t("同步好了") : "";
  } catch (e) {
    online = false;
    status = t("离线：{error}", { error: e.message });
  }
  syncing = false;
  redraw();
  if (online) prefetch();
}

// ---- 页面 / Pages ----

function go(fn) {
  stack.push(redraw);
  redraw = fn;
  fn();
}

function back() {
  if (!stack.length) return app.exit();
  redraw = stack.pop();
  redraw();
}

app.onBack(back);

function rowOf(r) {
  return {
    type: "row",
    text: (favs[r.id] ? "★ " : "") + (r.shop || r.tag || t("收据")),
    sub: md(r.at) + " " + wd(r.at) + (r.tag ? " · " + r.tag : "") + (r.note ? " · " + r.note : ""),
    value: money(r.amount),
    chevron: true,
    onTap() { go(() => detail(r.id)); },
  };
}

function gridOf(list) {
  return { type: "grid", cells: list.map((r) => ({ text: money(r.amount), badge: (favs[r.id] ? "★ " : "") + md(r.at), image: thumbOf(r), onTap() { go(() => detail(r.id)); } })) };
}

function monthBlocks(ym, list, body, asGrid) {
  const m = months[ym] || { n: list.length, sum: 0 };
  body.push({ type: "section", text: monthName(ym) + " · " + t("{n} 张", { n: m.n }) + " · " + money(m.sum) });
  if (asGrid) body.push(gridOf(list));
  else for (const r of list) body.push(rowOf(r));
}

function footer(body) {
  const c = cacheBytes();
  const bits = [];
  if (status) bits.push(status);
  else if (online === false) bits.push(t("离线，显示的是上次同步的"));
  bits.push(t("已缓存 {n} 张", { n: c.n }));
  if (lastSync) bits.push(t("上次同步 {time}", { time: stamp(lastSync) }));
  body.push({ type: "text", text: bits.join(" · ") });
}

function home() {
  const body = [{ type: "tabs", items: [t("列表"), t("缩略图"), t("收藏")], value: view, onChange(i) { view = i; storage.set("view", i); home(); } }];
  const ms = sortedMonths();
  const shown = [];
  if (!ms.length) {
    body.push({ type: "text", text: syncing ? t("正在从宿主取收据…") : t("还没有收据。用手机客户端拍收据传到宿主，这里同步后就能看。点底栏的“连接手机”看怎么连。") });
  } else if (view === 2) {
    const ids = Object.keys(favs);
    if (!ids.length) body.push({ type: "text", text: t("还没有收藏。收据详情里点底栏的“收藏”：收藏的会下载到设备上，离线也能看，不会被自动清掉。") });
    const c = cacheBytes();
    if (c.fav > FAV_WARN) body.push({ type: "text", text: t("收藏的图已经占 {size}。不会自动清，不需要随身带的可以取消收藏。", { size: mb(c.fav) }) });
    const fm = {};
    for (const id of ids) fm[favs[id]] = 1;
    for (const ym of Object.keys(fm).sort().reverse()) {
      const list = readMonth(ym).filter((r) => favs[r.id]);
      if (!list.length) continue;
      body.push({ type: "section", text: monthName(ym) + " · " + t("收藏 {n} 张", { n: list.length }) });
      for (const r of list) body.push({ ...rowOf(r), value: money(r.amount) + (cached(r.id) ? "" : " · " + t("未下载")) });
    }
  } else {
    for (const ym of ms.slice(0, 2)) {
      const list = readMonth(ym);
      shown.push(...list);
      monthBlocks(ym, list, body, view === 1);
    }
    if (ms.length > 2) {
      body.push({ type: "section", text: t("更早") });
      for (const ym of ms.slice(2)) body.push({ type: "row", text: monthName(ym), value: t("{n} 张", { n: months[ym].n }) + " · " + money(months[ym].sum), chevron: true, onTap() { go(() => month(ym)); } });
    }
  }
  footer(body);
  ui.render({
    title: t("收据夹"),
    back: true,
    body,
    dock: [
      { text: t("搜索"), icon: "search", onTap() { go(search); } },
      { text: t("连接手机"), icon: "plus", onTap() { go(pair); } },
      { text: t("同步"), icon: "refresh", disabled: syncing, onTap() { sync(true); } },
      { text: t("更多"), icon: "apps", onTap() { go(more); } },
    ],
  }, { keepPage: "home-" + view });
  if (view === 1) thumbs(shown);
}

function month(ym) {
  const list = readMonth(ym);
  const body = [{ type: "tabs", items: [t("列表"), t("缩略图")], value: view === 1 ? 1 : 0, onChange(i) { view = i; storage.set("view", i); month(ym); } }];
  monthBlocks(ym, list, body, view === 1);
  ui.render({
    title: monthName(ym),
    back: true,
    body,
    dock: [
      { text: t("导出这个月"), icon: "download", onTap() { exportMany(list, monthName(ym)); } },
    ],
  }, { keepPage: "month-" + ym });
  if (view === 1) thumbs(list);
}

function detail(id) {
  const r = findItem(id);
  if (!r) return back();
  const fav = !!favs[id];
  const have = cached(id);
  const body = [
    {
      type: "post", author: r.shop || r.tag || t("收据"), avatar: false, lines: 0, imageLeft: true, image: thumbOf(r),
      meta: r.at.slice(0, 10) + " " + wd(r.at) + " " + hm(r.at),
      text: money(r.amount) + (r.pay ? "\n" + r.pay : "") + (r.tag ? "\n" + r.tag : "") + (fav ? "\n" + t("★ 已收藏") : ""),
      onTap() { view1(r); },
    },
    { type: "row", text: t("商家"), value: r.shop || t("（没写）"), chevron: true, onTap() { edit(r, "shop", t("商家"), r.shop); } },
    { type: "row", text: t("金额"), value: money(r.amount), chevron: true, onTap() { edit(r, "amount", t("金额"), r.amount === null ? "" : String(r.amount), false); } },
    { type: "row", text: t("日期"), value: r.at.slice(0, 16).replace("T", " "), chevron: true, onTap() { edit(r, "at", t("日期（2026-12-02 18:03）"), r.at.slice(0, 16).replace("T", " "), false); } },
    { type: "row", text: t("标签"), value: r.tag || t("（无）"), chevron: true, onTap() { go(() => tagPick(r)); } },
    { type: "row", text: t("付款方式"), value: r.pay || t("（没写）"), chevron: true, onTap() { edit(r, "pay", t("付款方式"), r.pay); } },
    { type: "row", text: t("备注"), value: r.note || t("（无）"), chevron: true, onTap() { edit(r, "note", t("备注"), r.note); } },
    { type: "row", text: t("来源"), value: t("{from} · {n} 屏", { from: r.from || t("手机"), n: r.pages || 1 }) },
    { type: "row", text: t("缓存"), value: fav ? (have ? t("收藏，已下载，不会被清") : t("收藏，联网后下载")) : have ? t("已缓存") : t("没缓存，看的时候下载") },
    { type: "button", text: t("看收据（整屏）"), primary: true, onTap() { view1(r); } },
  ];
  ui.render({
    title: r.shop || t("收据"),
    back: true,
    body,
    dock: [
      { text: t("看图"), icon: "picture", onTap() { view1(r); } },
      { text: fav ? t("取消收藏") : t("收藏"), icon: "heart", onTap() { toggleFav(r); } },
      { text: t("导出"), icon: "download", onTap() { exportMany([r], ""); } },
      { text: t("删除"), icon: "trash", onTap() { askRemove(r); } },
    ],
  });
  if (!fs.stat(thumbOf(r))) thumbs([r]);
}

async function view1(r) {
  if (!cached(r.id)) {
    if (online === false) return note(t("离线，这张还没缓存，联网后可看"));
    note(t("正在取图…"));
    try {
      await fetchImg(r.id);
    } catch (e) {
      online = gone(e) ? online : false;
      return note(t("取不到：{error}", { error: e.message }));
    }
  }
  imgs[r.id][0] = nowS();
  storage.set("imgs", imgs);
  await ui.read({ src: imgPath(r.id), saveTo: OUT_DIR });
  redraw();
}

async function toggleFav(r) {
  const fav = !favs[r.id];
  r.fav = fav;
  upsertLocal(r);
  redraw();
  try {
    await remote.call("update", { id: r.id, fav });
    online = true;
    note(fav ? t("收藏了，图会留在设备上") : t("取消收藏了"));
    if (fav && !cached(r.id)) {
      await fetchImg(r.id);
      redraw();
    } else if (fav) fs.makeCover(imgPath(r.id), covPath(r.id));
  } catch (e) {
    if (gone(e)) return note(e.message);
    online = false;
    pend = pend.filter((x) => x.id !== r.id).concat([{ id: r.id, fav }]);
    storage.set("pend", pend);
    note(t("离线，联网后再告诉宿主"));
  }
}

async function edit(r, key, label, value, chinese) {
  const v = await ui.keyboard({ title: label, value: value || "", chinese: chinese !== false });
  if (v === null || v === undefined) return redraw();
  const old = ymOf(r.at);
  try {
    const res = await remote.call("update", { id: r.id, [key]: v.trim() });
    online = true;
    upsertLocal(res.item, old);
    note(t("改好了"));
  } catch (e) {
    note(online === false || /连|网|宿主/.test(e.message) ? t("要联网才能改：{error}", { error: e.message }) : e.message);
  }
  redraw();
}

function tagPick(r) {
  const items = tags.indexOf(r.tag) < 0 && r.tag ? tags.concat([r.tag]) : tags;
  ui.render({
    title: t("标签"),
    back: true,
    body: [
      { type: "section", text: t("点一个换成它") },
      { type: "tabs", items, value: items.indexOf(r.tag), async onChange(i) {
        const old = ymOf(r.at);
        try {
          const res = await remote.call("update", { id: r.id, tag: items[i] });
          upsertLocal(res.item, old);
          back();
        } catch (e) {
          note(t("要联网才能改：{error}", { error: e.message }));
        }
      } },
      { type: "text", text: t("标签在宿主面板“应用 › 收据夹 › 设置”里改。") },
    ],
  });
}

function askRemove(r) {
  ui.render({
    title: r.shop || t("收据"),
    back: true,
    body: [{ type: "text", text: "" }],
    dialog: {
      title: t("删掉这张收据？"),
      text: t("宿主上的图和原图都删，手机同步时也删，找不回来。导出到图片文件夹的不动。"),
      buttons: [
        { text: t("取消"), onTap() { redraw(); } },
        { text: t("删除"), primary: true, async onTap() {
          try {
            await remote.call("remove", { id: r.id });
            applyRemoved([{ id: r.id, ym: ymOf(r.at) }]);
            note(t("删掉了"));
            back();
          } catch (e) {
            note(t("要联网才能删：{error}", { error: e.message }));
            redraw();
          }
        } },
      ],
    },
  });
}

// 导出：从宿主取处理后的全尺寸图存进 pictures:收据夹/，同名加 (2)。一张一张来，可以停。/ Export: fetch the full
// processed picture into pictures:收据夹/, adding (2) on a name clash; one at a time, can be stopped.
let exporting = null;
async function exportMany(list, label) {
  if (!list.length) return note(t("没有要导出的"));
  if (exporting) return;
  const job = { done: 0, fail: 0, stop: false, total: list.length, label, err: "" };
  exporting = job;
  go(exportPage);
  for (const r of list) {
    if (job.stop) break;
    try {
      const res = await remote.call("image", { id: r.id });
      let name = res.name.replace(/\.jpg$/, "");
      let path = OUT_DIR + "/" + name + ".jpg";
      for (let k = 2; fs.stat(path); k++) path = OUT_DIR + "/" + name + " (" + k + ").jpg";
      await remote.save(res.blob, path);
      job.done++;
    } catch (e) {
      job.fail++;
      job.err = e.message;
      if (!gone(e)) break;
    }
    if (redraw === exportPage) exportPage();
  }
  job.finished = true;
  if (redraw === exportPage) exportPage();
  exporting = null;
}

function exportPage() {
  const j = exporting || { done: 0, total: 0, finished: true };
  const body = [
    { type: "section", text: (j.label ? j.label + " · " : "") + t("导出到图片文件夹") },
    { type: "progress", text: j.done + " / " + j.total, value: j.total ? Math.round((j.done * 100) / j.total) : 100 },
  ];
  if (j.finished) {
    body.push({
      type: "text",
      text: (j.stop ? t("停下了。") : "") + t("存好了 {n} 张，在卡上的 pictures/收据夹/，系统的“图库”里就能看。", { n: j.done }) +
        (j.fail ? "\n" + t("有 {n} 张没存成：{error}", { n: j.fail, error: j.err }) : ""),
    });
    body.push({ type: "button", text: t("好"), primary: true, onTap: back });
  } else body.push({ type: "button", text: t("停止"), onTap() { j.stop = true; } });
  ui.render({ title: t("导出"), back: true, body });
}

function search(q) {
  q = q || "";
  const body = [{ type: "input", text: t("搜索"), value: q, placeholder: t("商家、标签、备注或金额"), onSubmit(v) { redraw = () => search(v.trim()); redraw(); } }];
  if (q) {
    const hits = [];
    for (const m of sortedMonths()) {
      for (const r of readMonth(m)) {
        if ((r.shop + " " + r.tag + " " + r.note + " " + r.pay + " " + (r.amount === null ? "" : Number(r.amount).toFixed(2))).indexOf(q) >= 0) hits.push(r);
        if (hits.length >= 200) break;
      }
      if (hits.length >= 200) break;
    }
    const sum = hits.reduce((s, r) => s + (r.amount || 0), 0);
    body.push({ type: "section", text: t("“{q}” · {n} 张", { q, n: hits.length + (hits.length >= 200 ? "+" : "") }) + " · " + money(sum) });
    for (const r of hits) body.push({ ...rowOf(r), sub: r.at.slice(0, 10) + (r.tag ? " · " + r.tag : "") + (r.note ? " · " + r.note : "") });
  }
  body.push({ type: "section", text: t("按标签") });
  body.push({ type: "tabs", items: tags, value: tags.indexOf(q), onChange(i) { redraw = () => search(tags[i]); redraw(); } });
  ui.render({ title: t("搜索"), back: true, body }, { keepPage: "search" });
}

let pairInfo = storage.get("pairInfo", null);

function pair() {
  const p = pairInfo;
  const body = [{ type: "text", text: t("手机装“收据夹”客户端，拍收据传到宿主；在外面也能传。客户端只访问收据夹，不碰别的应用。") }];
  if (!p) body.push({ type: "text", text: online === false ? t("离线，连上宿主才能显示地址。") : t("正在问宿主地址…") });
  else {
    const host = p.public || p.lan;
    body.push({ type: "section", text: t("第一步：手机客户端扫这个码，填好宿主地址") });
    if (host) {
      body.push({ type: "qr", value: "treaderos-receipts://pair?host=" + encodeURIComponent(host) + (p.lan && p.lan !== host ? "&lan=" + encodeURIComponent(p.lan) : ""), size: 300 });
      body.push({ type: "text", text: t("宿主地址：{host}", { host }) + (p.public ? "" : "\n" + t("这是家里局域网的地址。设备经外网连过宿主以后，这里会换成外网地址（也可以在宿主面板的收据夹设置里填）。")) });
    } else body.push({ type: "text", text: t("宿主还没见过可以给手机用的地址。") });
    body.push({ type: "section", text: t("第二步：在宿主面板“设备”页批准") });
    body.push({ type: "text", text: t("手机上会显示配对码，在面板上对一下再点“批准”，和配对这台设备一样。第一次要在家里的局域网做（面板只在局域网打开），以后在外面也能传。") });
    body.push({ type: "section", text: t("已连接的手机") });
    if (!p.phones || !p.phones.length) body.push({ type: "text", text: t("还没有手机传过收据。") });
    else for (const ph of p.phones) body.push({ type: "row", text: ph.name, sub: t("上次上传 {time} · 共 {n} 张", { time: stamp(ph.last), n: ph.count }), value: t("在面板解除") });
  }
  body.push({ type: "section", text: t("还没装客户端：扫码下载（安卓）") });
  body.push({ type: "qr", value: APK, size: 260 });
  ui.render({ title: t("连接手机"), back: true, body });
  if (!pair.asked) {
    pair.asked = true;
    remote.call("info", {}).then((r) => {
      pairInfo = r;
      storage.set("pairInfo", r);
      online = true;
      if (redraw === pair) pair();
    }, () => {
      online = false;
      if (redraw === pair) pair();
    });
  }
}

let statsData = null;

function more() {
  const c = cacheBytes();
  const ms = sortedMonths();
  const body = [];
  const year = String(new Date().getFullYear());
  body.push({ type: "section", text: t("{y} 年", { y: year }) });
  const s = statsData;
  if (s && s.year === year) {
    body.push({ type: "row", text: t("共 {n} 张", { n: s.n }), value: money(s.sum) });
    const ts = Object.keys(s.tags).sort((a, b) => s.tags[b].sum - s.tags[a].sum);
    for (const tag of ts) body.push({ type: "row", text: tag === "未分类" ? t("未分类") : tag, sub: t("{n} 张", { n: s.tags[tag].n }), value: money(s.tags[tag].sum) });
  } else {
    let n = 0, sum = 0;
    for (const m of ms) if (m.slice(0, 4) === year) (n += months[m].n), (sum += months[m].sum);
    body.push({ type: "row", text: t("共 {n} 张", { n }), value: money(sum) });
    if (online !== false) body.push({ type: "text", text: t("正在问宿主按标签的合计…") });
  }
  for (const m of ms) if (m.slice(0, 4) === year) body.push({ type: "row", text: t("{m} 月", { m: Number(m.slice(5)) }), sub: t("{n} 张", { n: months[m].n }), value: money(months[m].sum), chevron: true, onTap() { go(() => month(m)); } });

  body.push({ type: "section", text: t("导出到图片文件夹") });
  if (ms.length) body.push({ type: "row", text: t("导出这个月（{month}）", { month: monthName(ms[0]) }), chevron: true, onTap() { exportMany(readMonth(ms[0]), monthName(ms[0])); } });
  body.push({ type: "row", text: t("导出收藏（{n} 张）", { n: Object.keys(favs).length }), chevron: true, onTap() {
    const list = [];
    for (const id in favs) {
      const r = readMonth(favs[id]).find((x) => x.id === id);
      if (r) list.push(r);
    }
    exportMany(list, t("收藏"));
  } });
  body.push({ type: "text", text: t("存到卡上 pictures/收据夹/，是宿主上处理好的全尺寸图，要联网。看图时工具条上的“存图”离线也能存当前这页。别的月份在月份页的底栏导出。") });

  body.push({ type: "section", text: t("缓存") });
  body.push({ type: "row", text: t("普通缓存"), sub: t("最多 200 MB，满了先删最久没看的"), value: mb(c.normal) });
  body.push({ type: "row", text: t("收藏"), sub: t("{n} 张，不会被清", { n: Object.keys(favs).length }), value: mb(c.fav) });
  body.push({ type: "button", text: t("清空普通缓存"), onTap() {
    for (const id of Object.keys(imgs)) if (!favs[id]) dropCache(id);
    note(t("清好了，收藏的没动"));
    more();
  } });
  body.push({ type: "section", text: t("同步") });
  body.push({ type: "row", text: t("上次同步"), value: lastSync ? stamp(lastSync) : t("还没有") });
  if (pend.length) body.push({ type: "row", text: t("等着交给宿主的收藏"), value: t("{n} 条", { n: pend.length }) });
  body.push({ type: "button", text: t("全部重新同步"), onTap() {
    for (const m of sortedMonths()) fs.remove("data:m" + m + ".json");
    months = {};
    favs = {};
    seq = 0;
    storage.set("months", months);
    storage.set("seq", 0);
    back();
    sync(true);
  } });
  ui.render({ title: t("更多"), back: true, body }, { keepPage: "more" });
  if (!more.asked && online !== false) {
    more.asked = true;
    remote.call("stats", { year }).then((r) => {
      statsData = r;
      if (redraw === more) more();
    }, () => {});
  }
}

// 刚装好时数据目录要等第一次写 storage 才建出来，月份文件才写得进去：先存一下。/ A fresh install gets its data folder
// only when storage is first written, and month files need it: write once now.
storage.set("opened", Date.now());
home();
sync(false);
