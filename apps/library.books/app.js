// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 书架：卡上 books/ 里所有 TXT 和 EPUB，不管是番茄、微信读书下载的还是用电脑拷进去的，都用系统阅读页看。照 Treader：
// 封面网格（默认）或列表，最上面“继续阅读”，按最近读的或书名排，能搜书名，显示读到百分之几，能删书（先确认），
// “Wi-Fi 传书”用系统传文件页传进 books/。封面放在 books/.covers/<文件名>.jpg（番茄、微信读书下载时带来）或
// .cov（EPUB 自带的封面，这里用 fs.makeCover 在后台一本一本做）；都没有就是文字封面。阅读位置按文件名存在应用
// 数据里。只在设备上跑，不用宿主。
// Books: every TXT and EPUB in books/ on the card, whether downloaded by Tomato or WeRead or copied from a computer,
// read in the system reading page. After Treader: a cover grid (default) or a list, Continue at the top, recent or
// title order, title search, the percentage reached, deletion after a confirmation, and "Wi-Fi 传书" through the system
// transfer page into books/. Covers live in books/.covers/<file>.jpg (brought by Tomato and WeRead) or .cov (the
// EPUB's own cover, made here in the background with fs.makeCover one by one); with neither the grid shows a text
// cover. Reading positions are kept per file name in the app's data. Device only; no host.

// 多语言：界面文字照旧写中文，用 t() 包起来，按系统语言查 i18n/（固件 0.0.28 起有 os.t；老固件原样显示中文）。
// Multilingual: UI text stays in Chinese wrapped in t(), looked up in i18n/ by the system language (os.t from
// firmware 0.0.28; older firmware shows the Chinese as is).
const t = (s, a) => (os.t ? os.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);
const N_ = (s) => s;

let pos = storage.get("pos", {});       // 文件名 → {chapter, offset, pct, px, t} / file name → position
let sort = storage.get("sort", 0);      // 0 最近 1 书名 / 0 recent 1 title
let grid = storage.get("grid", true);   // 封面网格 / Cover grid
let noCover = storage.get("noCover", {}); // 做不出封面的 EPUB（不再试）/ EPUBs without a cover (not retried)
let query = "";
// 上次扫到的书单和封面：打开时先用它画，画完再在后台扫卡核对，有变化才重画。/ The book list and covers from the
// last scan: opening draws from them first, then checks the card in the background and redraws only on a change.
let books = storage.get("shelf", []);
let confirm = null;
let manage = false;
let note = "";
let making = false;
let covers = new Set(storage.get("covers", []));   // books/.covers/ 里有的文件名 / File names in books/.covers/
// 书多时分组显示，一组 GROUP 本：旧固件一页最多 160 个点按回调，超过的书点不开、底栏也点不动；分组后哪个固件都够用。
// Big shelves are shown in groups of GROUP books: older firmware keeps at most 160 tap callbacks per page, leaving
// later books and the dock untappable; with groups every firmware has enough.
const GROUP = 120;
let group = 0;

const SORTS = [N_("最近读的"), N_("书名")];

function save() {
  storage.set("pos", pos);
  storage.set("sort", sort);
  storage.set("grid", grid);
  storage.set("noCover", noCover);
}

function saveShelf() {
  storage.set("shelf", books);
  storage.set("covers", [...covers]);
}

// 扫卡上的书和封面；返回书单或封面有没有变。/ Scan the card's books and covers; returns whether either changed.
function scan() {
  const before = JSON.stringify(books) + "|" + [...covers].join("/");
  // 封面一次列出来放进集合，画网格时不用每本书去卡上查（书多时卡上一个个查要好几秒，会超时闪退）。/ List the covers
  // once into a set so drawing the grid does not check the card book by book (with many books that took seconds and
  // timed the app out).
  covers = new Set(fs.list("books:.covers").filter((e) => !e.dir).map((e) => e.name));
  books = fs
    .list("books:")
    .filter((e) => !e.dir && /\.(txt|epub)$/i.test(e.name))
    .map((e) => ({ file: e.name, title: e.name.replace(/\.(txt|epub)$/i, ""), size: e.size, epub: /\.epub$/i.test(e.name) }));
  // 删掉已经不在卡上的书的进度。/ Drop positions of books no longer on the card.
  // 先把书名放进集合再查，书多时不用每条进度把整个书单比一遍（会超过执行时限）。/ Put the names in a set first so a
  // big shelf does not compare every position against the whole list (which runs past the time limit).
  const have = new Set(books.map((b) => b.file));
  let changed = false;
  for (const f of Object.keys(pos))
    if (!have.has(f)) {
      delete pos[f];
      changed = true;
    }
  if (changed) save();
  const moved = JSON.stringify(books) + "|" + [...covers].join("/") !== before;
  if (moved) saveShelf();
  return moved;
}

/* ---- 封面 / Covers ---- */

function coverOf(b) {
  for (const ext of [".jpg", ".cov"]) if (covers.has(b.file + ext)) return "books:.covers/" + b.file + ext;
  return undefined;
}

// EPUB 自带的封面在后台一本一本做，做完重画一次。/ EPUB covers are made in the background one by one, redrawing
// once done.
async function makeCovers() {
  if (making) return;
  making = true;
  let made = 0;
  for (const b of books) {
    if (!b.epub || noCover[b.file] || coverOf(b)) continue;
    await new Promise((r) => setTimeout(r, 30));
    let ok = false;
    try {
      ok = fs.makeCover("books:" + b.file, "books:.covers/" + b.file + ".cov");
    } catch (e) {
      console.log("books: " + e.message);
    }
    if (ok) {
      covers.add(b.file + ".cov");
      saveShelf();
      made++;
    }
    else noCover[b.file] = true;
  }
  making = false;
  save();
  if (made) draw();
}

function removeCovers(b) {
  for (const ext of [".jpg", ".cov"]) {
    try {
      fs.remove("books:.covers/" + b.file + ext);
    } catch {}
    covers.delete(b.file + ext);
  }
  delete noCover[b.file];
}

/* ---- 列表 / Listing ---- */

function size(n) {
  return n >= 1048576 ? (n / 1048576).toFixed(1) + " MB" : Math.max(1, Math.round(n / 1024)) + " KB";
}

function shown() {
  const q = query.trim().toLowerCase();
  const list = q ? books.filter((b) => b.title.toLowerCase().includes(q)) : books.slice();
  // 书名、或最近读的在前（时间倒过来补零），都交给引擎自带的排序。/ By title, or most recently read first (time
  // inverted and padded), both through the engine's own sort.
  if (sort === 1) return sortBy(list, (b) => b.title);
  return sortBy(list, (b) => String(1e14 - ((pos[b.file] && pos[b.file].t) || 0)).padStart(15, "0") + b.title);
}

// 自然顺序的大列表排序：数字补到 10 位做成键，交给引擎自带的排序（按普通字符串比就是自然顺序）。不用 JS 比较函数：
// 几百上千项要比几千次，每次调一个 JS 函数，在设备上会超过执行时限，应用被结束。/ Sorting big lists naturally: digits
// padded to 10 places make keys for the engine's own sort (plain string order is then natural order). No JS
// comparator: hundreds or thousands of items take thousands of comparisons, each a JS call, which runs past the time
// limit on the device and ends the app.
const natKey = (s) => String(s).replace(/\d+/g, (d) => d.padStart(10, "0"));
function sortBy(arr, keyOf) {
  const keyed = arr.map((x, i) => keyOf(x) + "\u0000" + String(i).padStart(7, "0"));
  keyed.sort();
  return keyed.map((k) => arr[Number(k.slice(k.lastIndexOf("\u0000") + 1))]);
}

function progress(b) {
  const p = pos[b.file];
  return p ? (p.pct >= 100 ? t("读完") : p.pct + "%") : t("未读");
}

// 固件拒绝过长路径时抛 bad path：旧固件限 160 字节（约 50 个汉字），新固件放宽到一百多个汉字。/ The firmware throws
// "bad path" for an over-long path: older firmware caps it at 160 bytes (about 50 Chinese characters), newer firmware
// allows over a hundred.
function why(e) {
  return /bad path/.test(e && e.message) ? t("文件名太长。把文件名改短一点再试，或者先升级固件") : (e && e.message) || t("未知原因");
}

async function open(b) {
  const p = pos[b.file] || {};
  // 文件名太长（超出固件的路径上限）时 ui.read 会抛错，接住，不让应用被结束。/ ui.read throws on a name over the
  // firmware's path limit; catch it so the app is not ended.
  const r = await ui.read({
    src: "books:" + b.file,
    chapter: p.chapter || 0,
    offset: p.offset || 0,
    px: storage.get("px", 40),
    onProgress(x) {
      pos[b.file] = { ...x, t: Date.now() };
      save();
    },
  }).catch((e) => ({ error: why(e) }));
  if (r.error) note = t("打不开《{title}》：{error}", { title: b.title, error: r.error });
  else {
    pos[b.file] = { ...r, t: Date.now() };
    storage.set("px", r.px);
    save();
    note = "";
  }
  draw();
}

async function search() {
  const q = await ui.keyboard({ title: t("搜书名"), value: query, placeholder: t("书名里的字") });
  if (q !== null) {
    query = q;
    group = 0;
  }
  draw(true);
}

// Wi-Fi 传书：系统传文件页，手机把 TXT / EPUB 传进 books/。/ Wi-Fi transfer: the system page takes TXT / EPUB into
// books/ from a phone.
async function wifi() {
  const r = await ui.transfer({ title: t("Wi-Fi 传书"), folders: [{ path: "books:", label: t("书"), exts: [".txt", ".epub"] }] });
  note = r.count ? t("收到 {n} 本书", { n: r.count }) : "";
  scan();
  draw();
  makeCovers();
}

function tap(b) {
  if (manage) {
    confirm = b;
    draw();
  } else open(b);
}

// nav：换了一组，从这组的第一屏看起。/ nav: a different group, shown from its first screen.
function draw(nav) {
  const all = shown();
  const groups = Math.max(1, Math.ceil(all.length / GROUP));
  if (group >= groups) group = groups - 1;
  const from = group * GROUP;
  const list = all.slice(from, from + GROUP);
  const range = (g) => t("第 {from}–{to} 本", { from: g * GROUP + 1, to: Math.min(all.length, (g + 1) * GROUP) });
  const body = [];
  if (note) body.push({ type: "text", text: note });
  // 继续阅读：最近读过的那本。/ Continue: the book read most recently.
  let last = null;
  for (const b of books) if (pos[b.file] && (!last || (pos[b.file].t || 0) > (pos[last.file].t || 0))) last = b;
  if (last && !query && !manage) {
    body.push({ type: "section", text: t("继续阅读") });
    body.push({ type: "row", text: last.title, value: pos[last.file].pct + "%", chevron: true, onTap() { open(last); } });
  }
  body.push({ type: "tabs", items: SORTS.map((x) => t(x)), value: sort, onChange(i) { sort = i; group = 0; save(); draw(true); } });
  if (query) body.push({ type: "row", text: t("搜索：{q}", { q: query }), value: t("清除"), onTap() { query = ""; group = 0; draw(true); } });
  body.push({ type: "section", text: (manage ? t("点一本删除") + " · " : "") + t("{n} 本", { n: all.length }) + (groups > 1 ? " · " + range(group) : "") });
  if (group > 0) body.push({ type: "row", text: t("上一组"), value: range(group - 1), onTap() { group--; draw(true); } });
  if (!books.length) body.push({ type: "text", text: t("卡上的 books 文件夹里还没有书。点下面的“Wi-Fi 传书”用手机传，或者用番茄书库、微信读书下载，也可以用电脑拷进去。") });
  if (grid) {
    // 书架样式由桌面设置决定：0 不画装饰、1 深色书轨、2 亚克力、5 列表书架、6 液态玻璃。列表书架把灰字
    // 作者/格式和进度文字交给系统排版。/ The shelf style comes from the launcher's settings: 0 no furniture, 1 dark
    // rails, 2 acrylic, 5 list, 6 glass. The list shelf hands the gray author/format line and the progress label to
    // the system to lay out.
    const style = os.display && os.display.shelfStyle ? os.display.shelfStyle() : 0;
    body.push({
      type: "grid",
      style,
      cells: list.map((b) => {
        const p = pos[b.file];
        const pct = p ? Math.min(100, p.pct || 0) : 0;
        const label = pct >= 100 ? t("已读完 · 100%") : pct ? t("已读 {p}%", { p: pct }) : t("未开始 · 0%");
        return {
          text: b.title,
          badge: manage ? t("删除") : style === 5 ? label : progress(b),
          note: style === 5 ? (b.epub ? "EPUB" : "TXT") + " · " + size(b.size) : undefined,
          image: coverOf(b),
          onTap() { tap(b); },
        };
      }),
    });
  } else {
    for (const b of list)
      body.push({
        type: "row",
        text: b.title,
        sub: (b.epub ? "EPUB" : "TXT") + " · " + size(b.size),
        value: manage ? t("删除") : progress(b),
        onTap() { tap(b); },
      });
  }
  if (group < groups - 1) body.push({ type: "row", text: t("下一组"), value: range(group + 1), chevron: true, onTap() { group++; draw(true); } });
  const dialog = confirm && {
    title: t("删掉《{title}》？", { title: confirm.title }),
    text: t("从卡上的 books 文件夹删掉这个文件和它的封面，删了找不回来。番茄书库、微信读书里还能重新下载。"),
    buttons: [
      { text: t("取消"), onTap() { confirm = null; draw(); } },
      {
        text: t("删除"),
        primary: true,
        onTap() {
          const b = confirm;
          confirm = null;
          // 删不掉时说出原因，书留在书架上（以前照样从列表拿掉，下次扫卡又冒出来）。/ When the delete fails, say why
          // and keep the book on the shelf (it used to drop off the list anyway and reappear on the next scan).
          let gone = false, err = "";
          try {
            gone = fs.remove("books:" + b.file);
          } catch (e) {
            err = why(e);
          }
          if (!gone) {
            note = err ? t("没删掉《{title}》：{err}", { title: b.title, err }) : t("没删掉《{title}》", { title: b.title });
            draw();
            return;
          }
          note = t("已删除《{title}》", { title: b.title });
          removeCovers(b);
          books = books.filter((x) => x.file !== b.file);
          delete pos[b.file];
          save();
          saveShelf();
          draw();
        },
      },
    ],
  };
  ui.render({
    title: t("书架"),
    back: true,
    body,
    dock: [
      { text: t("搜索"), icon: "search", onTap: search },
      { text: grid ? t("列表") : t("封面"), icon: grid ? "list" : "grid", onTap() { grid = !grid; save(); draw(); } },
      { text: t("Wi-Fi 传书"), icon: "wifi", onTap: wifi },
      { text: manage ? t("删完了") : t("删书"), icon: manage ? "check" : "trash", onTap() { manage = !manage; draw(); } },
    ],
    dialog,
  }, nav ? { nav: true } : undefined);
}

app.onBack(() => {
  if (confirm) confirm = null;
  else if (manage) manage = false;
  else if (query) {
    query = "";
    group = 0;
  } else return app.exit();
  draw();
});

// 有上次的书单就先画出来，再在后台扫卡核对；第一次打开没有书单，先扫再画。/ With a list from last time, draw it
// first and check the card in the background; the very first open has none, so it scans before drawing.
if (books.length) {
  draw();
  setTimeout(() => {
    if (scan()) draw();
    makeCovers();
  }, 50);
} else {
  scan();
  draw();
  makeCovers();
}
