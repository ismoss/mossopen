// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 桌面：打开时先装 TF 卡 Apps/.inbox 里的新包，再把应用排成大图标网格（顺序在“设置 › 桌面 › 桌面排列”里改）；底栏是
// Wi-Fi、前光开关（板子有前光才有）、应用管理（卸载）和设置。“设置”里填宿主地址（连接与时间 › 宿主）、配对和同步、
// 改显示大小、排桌面、在“个性化功能 › 锁屏样式”里选锁屏画面和壁纸（卡上共享图片 pictures/ 里的）、看系统信息、
// 检查并安装固件更新、重启和关机。设置存在卡上 TreaderOS/config.json，Wi-Fi 加密存在
// TreaderOS/wifi.bin，桌面排列存在桌面自己的数据里。
// Launcher: on opening it installs new packages from Apps/.inbox on the TF card, then lays the apps out as a
// large-icon grid (ordered in Settings › Home › Home order); the dock holds Wi-Fi, a frontlight switch (on boards with
// one), app management (uninstall) and Settings. "Settings" sets the host address (Connection & time › Host), pairs and
// syncs, changes the display size, orders the desktop, picks the lock screen and its wallpaper (Features › Lock style,
// from the shared pictures/ on the card), shows system info, checks for and installs firmware
// updates, restarts and powers off. Settings live on the card in TreaderOS/config.json, Wi-Fi encrypted in
// TreaderOS/wifi.bin and the order in the launcher's data.

// 界面文字照旧写中文，用 t() 包起来：不是中文时由系统表换成当前语言（tools/i18n.py）。/ UI text stays in Chinese
// wrapped in t(): for other languages the system table swaps it (tools/i18n.py).
const t = os.t;
// N_("…") 只给工具做记号（常量数组里的文字），用的时候再 t()。/ N_("…") only marks text for the tool (strings in
// constant arrays), translated with t() where used.
const N_ = (s) => s;
// 可选的语言，名字用各自的文字写，不翻译。/ The languages to choose from, each named in its own script, untranslated.
const LANGS = [["zh", "中文"], ["en", "English"], ["ja", "日本語"], ["ko", "한국어"]];

let results = os.install();
// 右键（最近用过的应用）打开桌面时直接到“最近”页。/ Opened by the right key (recent apps), start on Recents.
let page = os.startPage() === "recents" ? "recents" : "home"; // home | recents | manage | settings | wifi | wallpaper | order
let confirming = null;      // 等确认要卸载的应用 / App waiting for uninstall confirmation
let wiping = false;         // 卸载时连数据一起删，等第二次确认 / Uninstalling with its data, awaiting the second confirmation
let forgetting = null;      // 等确认要忘记的 Wi-Fi / Wi-Fi waiting for forget confirmation
let netPick = null;         // 点开的保存网络 {ssid, own, first} / The saved network tapped open
let pairing = null;         // {code, pairId} 配对中 / Pairing in progress
let pollTimer = 0;
let busy = "";              // 正在做的事 / What is in progress
let note = "";              // 上一次操作的结果 / Outcome of the last action
let resetConfirm = false;   // 恢复出厂设置待确认 / Factory reset awaiting confirmation
let pinNew = null;          // 锁屏密码改密码时已验过的当前密码 / Verified current PIN while changing
let backupConfirm = false;  // 恢复配置待确认 / Restore backup awaiting confirmation
let nearby = null;          // 扫描到的网络 / Scanned networks
let scanning = false;
let picking = null;         // 壁纸页上点了的那张 / Picture tapped on the wallpaper page
let moving = null;          // 桌面排列里正在挪的应用 / App being moved on the order page
let btPick = null;          // 点开的配对设备 {addr, name} / The paired device tapped open
let btForget = null;        // 等确认要忘记的蓝牙设备 / Bluetooth device waiting for forget confirmation
let btHostForget = null;    // 等确认要忘记的被遥控设备 / Controlled device waiting for forget confirmation
let btTimer = 0;            // 蓝牙页每秒看一次状态 / The Bluetooth pages check the state every second
let btSig = "";             // 上次画的蓝牙状态 / The Bluetooth state last drawn
let btLearning = 0;         // 正在设的翻页键方向 / The page key direction being set
let monTimer = 0;           // 远程监看页每秒看一次地址 / The monitor page checks for an address every second
let monSig = "";            // 上次画的监看状态 / The monitor state last drawn

// 锁屏三选一，照 Treader。/ The three lock choices, after Treader.
const LOCK_MODES = ["sleep", "deep", "off"];
const LOCK_NAMES = [N_("浅睡"), N_("深睡"), N_("关机")];
const LOCK_NOTES = [N_("短按电源键，回到当前页。"), N_("断电，再短按开机。"), N_("断电，长按约 1 秒开机。")];
// 锁屏样式照 mossread 的六档与顺序；票根、拼贴、透明书封依赖阅读器，这里留着但不可选。
// Lock styles follow mossread's six entries and order; the ticket, shelf collage and transparent cover need the
// reader, so they are listed but not selectable here.
const LOCK_STYLES = [
  [4, N_("关闭锁屏"), N_("不显示锁屏画面 · 短按电源键唤醒"), true],
  [1, N_("壁纸锁屏"), N_("使用 TF 卡中的 JPG / PNG 图片"), true],
  [0, N_("阅读票根"), N_("书封、进度和阅读记录"), false],
  [2, N_("书架拼贴"), N_("真实封面 · 名称与数量 · 系统字体"), false],
  [3, N_("透明 PNG 书封"), N_("当前页面作底 · 白底 PNG 自动去白"), false],
  [5, N_("极简时钟"), N_("大号时间与日期 · 随当前横竖屏"), true],
];
// 书架样式照 mossread 的四档：1 深色书轨、2 亚克力书架、5 列表书架、6 液态玻璃；3、4 在 mossread 已并进 2。
// Shelf styles follow mossread's four entries: 1 dark rails, 2 acrylic, 5 list, 6 glass; 3 and 4 folded into 2.
const SHELF_STYLES = [
  [1, N_("深色书轨"), N_("每页 9 本"), true],
  [2, N_("亚克力书架"), N_("每页 9 本"), true],
  [5, N_("列表书架"), N_("作者与进度 · 每页 4 本"), true],
  [6, N_("液态玻璃"), N_("玻璃拟态 · 每页 9 本"), true],
];
// 阅读手势照 mossread：五个槽位、八个动作，点一下往后循环；默认档保持原来的滑动手感。
// Reading gestures follow mossread: five slots and eight actions, a tap cycles forward; the default entry keeps the
// original swipe behaviour.
const GESTURE_SLOTS = [N_("左滑"), N_("右滑"), N_("上滑"), N_("下滑"), N_("长按")];
const GESTURE_ACTIONS = [
  N_("默认（原行为）"),
  N_("上一页"),
  N_("下一页"),
  N_("阅读工具栏"),
  N_("切换全屏"),
  N_("返回主页"),
  N_("手动全刷"),
  N_("不操作"),
];

function badge(a) {
  if (a.builtin) return t("内置");
  if (a.rolledBack) return t("已退回上一版");
  if (a.trial) return t("{version} 试用中", { version: a.version });
  return a.version || "";
}

function go(p) {
  page = p;
  note = "";
  if (p !== "set_factory") resetConfirm = false;
  if (p !== "set_config") backupConfirm = false;
  if (p === "font") fontPageNo = 0;
  picCache = null;   // 换页面就重新扫图 / A page change rescans the pictures
  picFolder = null;
  draw();
}

// 桌面：Firefox OS 式的大图标网格，一页排不下翻页（底栏上方的翻页条、左右滑或屏下键）；底栏胶囊：Wi-Fi、前光（有才有）、
// 应用管理、设置。刚装的应用用确认框报一下。/ Launcher: a Firefox OS style large-icon grid paged when it does not fit
// (the pager above the dock, swipes or the keys); the dock capsule has Wi-Fi, the frontlight (when present), app
// management and Settings. Fresh installs are reported in a dialog.
// 顶上的问候按钟点换；没对过时就只写“你好”。/ The greeting at the top follows the hour; "你好" when the clock was
// never set.
function greeting() {
  const d = new Date();
  if (d.getFullYear() < 2025) return t("你好");
  const h = d.getHours();
  return h >= 5 && h < 11 ? t("早上好") : h >= 11 && h < 13 ? t("中午好") : h >= 13 && h < 18 ? t("下午好") : t("晚上好");
}

// 桌面今日塔罗和桌面背景不能同时开（塔罗横条让翻页时图标错位、残影很重）：有背景就算关，存的开关也跟着关掉
// （图库长按设的背景不经过桌面，这里补上）。新装默认关。/ The launcher tarot and the desktop background cannot both be
// on (the tarot strip shifts icons between pages and ghosts badly): with a background it counts as off and the saved
// switch is turned off too (a background set by a long press in the gallery bypasses the launcher, so it is caught
// here). Off by default on a fresh install.
function deskName() { return os.wallpaper.desktop ? os.wallpaper.desktop().name : ""; }
function homeTarotOn() {
  if (!storage.get("homeTarot", false)) return false;
  if (!deskName()) return true;
  storage.set("homeTarot", false);
  return false;
}
let clash = "";   // 想同时打开时弹的说明："tarot" 在开塔罗、"desk" 刚设背景关掉了塔罗 / The clash note to show

function clashDialog() {
  if (!clash) return undefined;
  return {
    title: clash === "desk" ? t("已关掉桌面今日塔罗") : t("不能同时打开"),
    text: clash === "desk"
      ? t("桌面背景和桌面今日塔罗不能同时打开，设了背景就把塔罗关了。要用塔罗，先在“桌面背景”里选“不用背景”。")
      : t("桌面背景和桌面今日塔罗不能同时打开：塔罗横条会让翻页时图标错位、残影很重。要打开塔罗，先在“桌面背景”里选“不用背景”。"),
    buttons: [{ text: t("知道了"), primary: true, onTap() { clash = ""; draw(); } }],
  };
}

// 设桌面背景：塔罗开着就关掉，并弹窗说明。/ Set the desktop background: turn the tarot off if on, and say so.
function setDesk(name) {
  const tarot = storage.get("homeTarot", false);
  const ok = os.wallpaper.setDesktop(name);
  if (ok && name && tarot) {
    storage.set("homeTarot", false);
    clash = "desk";
  }
  return ok;
}

function homePage() {
  const apps = orderedApps();
  const body = [];
  // 今日塔罗横条（设置 › 桌面 › 桌面功能 › 今日塔罗可以关）；没抽过牌时系统不画。
  // / The daily tarot strip (switchable in Settings › Home › Home features › Daily tarot); the system draws nothing
  // when there is no card.
  if (homeTarotOn()) body.push({ type: "tarot" });
  if (!apps.length) {
    body.push({ type: "text", text: t("还没有应用。在“设置”里配对宿主后从宿主同步，或者把 .tpk 包放进 TF 卡的 Apps/.inbox 文件夹，再回到桌面就会自动安装。") });
  }
  body.push({
    type: "apps",
    items: apps.map((a) => ({
      text: a.name,
      icon: a.icon,
      badge: a.rolledBack ? t("旧版") : a.trial ? t("新") : undefined,
      onTap: () => os.open(a.id),
    })),
  });
  const dialog = results.length && {
    title: t("刚才安装"),
    text: results.map((r) => (r.ok ? t("{id} {version} 装好了", { id: r.id, version: r.version }) : t("{file} 没装上：{error}", { file: r.file, error: r.error }))).join("\n"),
    buttons: [{ text: t("知道了"), primary: true, onTap() { results = []; draw(); } }],
  };
  // backdrop：铺设置里选的桌面背景（0.0.37 起），没选就照旧白底。/ backdrop: the desktop background picked in
  // Settings (firmware 0.0.37+); plain white when none.
  ui.render({ title: greeting(), body, dock: dock(), dialog, backdrop: true });
}

// 底栏：Wi-Fi、前光（板子有前光才有）、应用、设置。前光点一下开关，灯泡空心是关、实心是开；亮度是 0 时开灯先调到
// 25%，免得开了也不亮。/ The dock: Wi-Fi, the frontlight (only on boards with one), apps and Settings. The frontlight
// toggles on a tap, a hollow bulb when off and a solid one when on; turning it on at 0% brightness goes to 25% so it
// actually lights.
function dock() {
  const items = [{ text: "Wi-Fi", icon: "wifi", onTap() { go("wifi"); } }];
  const fl = os.frontlight && os.frontlight.get();
  if (fl && fl.available) {
    items.push({
      text: t("前光"),
      icon: fl.enabled ? "light_on" : "light",
      onTap() {
        const value = { enabled: !fl.enabled };
        if (value.enabled && !fl.brightness) value.brightness = 25;
        if (!os.frontlight.set(value) && ui.note) ui.note(t("前光未能保存，请检查 TF 卡"));
        draw();
      },
    });
  }
  items.push({ text: t("应用"), icon: "apps", onTap() { go("manage"); } });
  items.push({ text: t("设置"), icon: "gear", onTap() { os.host.reload(); go("settings"); } });
  return items;
}

/* ---- 最近用过 / Recent apps ---- */

// 最近打开过、现在还装着的应用（系统已经去掉卸载了的），新的在前；点一下接着用（应用从自己存的状态恢复）。
// Apps opened lately and still installed (the system already drops uninstalled ones), newest first; a tap resumes
// one (the app restores from its own saved state).
function recentsPage() {
  const list = os.recent();
  const body = [];
  if (!list.length) body.push({ type: "text", text: t("还没有最近用过的应用。") });
  else {
    body.push({ type: "apps", items: list.map((a) => ({ text: a.name, icon: a.icon, onTap: () => os.open(a.id) })) });
    body.push({ type: "button", text: t("清空最近"), onTap() { os.clearRecent(); draw(); } });
  }
  ui.render({ title: t("最近"), back: true, body });
}

/* ---- 桌面排列 / Launcher order ---- */

// 排列存在桌面自己的数据里：id 的顺序；没排过的（新装的）按名字接在后面。/ The order lives in the launcher's own
// data as a list of ids; apps not in it (new installs) follow by name.
function orderedApps() {
  const apps = os.apps().filter((a) => a.id !== "os.launcher");
  const order = storage.get("order", []);
  const rank = (a) => {
    const i = order.indexOf(a.id);
    return i < 0 ? order.length : i;
  };
  return apps.sort((a, b) => rank(a) - rank(b) || (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
}

function moveApp(id, dir) {
  const ids = orderedApps().map((a) => a.id);
  const i = ids.indexOf(id), j = i + dir;
  if (i < 0 || j < 0 || j >= ids.length) return;
  ids.splice(i, 1);
  ids.splice(j, 0, id);
  storage.set("order", ids);
}

function orderPage() {
  const apps = orderedApps();
  const body = [{ type: "text", text: t("桌面上按这个顺序排，一页 20 个。点一个应用往前或往后挪。") }];
  apps.forEach((a, i) => {
    body.push({
      type: "row",
      icon: a.icon || "app",
      text: a.name,
      sub: t("第 {n} 个 · 桌面第 {page} 页", { n: i + 1, page: Math.floor(i / 20) + 1 }),
      value: moving === a.id ? t("移动中") : "",
      onTap() { moving = a.id; draw(); },
    });
  });
  body.push({ type: "button", text: t("恢复按名字排"), onTap() { storage.set("order", []); note = ""; draw(); } });
  const cur = moving && apps.find((a) => a.id === moving);
  const at = cur ? apps.indexOf(cur) : -1;
  const dialog = cur && {
    title: t("移动“{name}”", { name: cur.name }),
    text: t("现在是第 {n} 个，共 {total} 个。", { n: at + 1, total: apps.length }),
    buttons: [
      { text: t("往前"), onTap() { moveApp(cur.id, -1); draw(); } },
      { text: t("往后"), onTap() { moveApp(cur.id, 1); draw(); } },
      { text: t("好了"), primary: true, onTap() { moving = null; draw(); } },
    ],
  };
  ui.render({ title: t("桌面排列"), back: true, body, dialog });
}

// Wi-Fi 安装：系统传文件页，手机把 .tpk 传进 Apps/.inbox，停了以后马上装。/ Wi-Fi install: the system page takes .tpk
// files into Apps/.inbox from a phone, installed as soon as it stops.
async function wifiInstall() {
  const r = await ui.transfer({ title: t("Wi-Fi 安装应用"), folders: [{ path: "inbox:", label: t("应用包"), exts: [".tpk"] }] });
  if (r.count) {
    results = os.install();
    go("home");
  } else draw();
}

function managePage() {
  const apps = os.apps().filter((a) => !a.builtin);
  // 照 Treader 设置页：每个应用一行，左边它的图标，粗体名字，下面灰字版本和 id，右边“卸载”小胶囊。/ As Treader's
  // settings: one row per app with its icon, the bold name, version and id in gray below, and an "uninstall" capsule.
  const body = [];
  // 从宿主同步的进度和结果显示在最上面。/ Sync progress and results show at the top.
  if (busy) body.push({ type: "text", text: busy });
  if (note) body.push({ type: "text", text: note });
  body.push({ type: "section", text: apps.length ? t("已装的应用 · {n} 个", { n: apps.length }) : t("已装的应用") });
  if (!apps.length) body.push({ type: "text", text: t("TF 卡上还没有装应用。点下面的“Wi-Fi 安装”从手机传，或者把 .tpk 放进 TF 卡的 Apps/.inbox 再点“检查收件箱”。") });
  for (const a of apps) {
    body.push({
      type: "row",
      icon: a.icon || "app",
      text: a.name,
      sub: [a.version ? t("版本 {version}", { version: a.version }) : "", a.id].filter(Boolean).join(" · "),
      pill: t("卸载"),
      onTap() { confirming = a; draw(); },
    });
  }
  // 卸载：先问保留数据还是连数据一起删；连数据删再确认一次。/ Uninstall: first ask whether to keep the data or delete
  // it too; deleting the data asks once more.
  const uninstall = (keep) => {
    const id = confirming.id;
    // 卸掉的应用也从桌面排列里去掉（“最近”由系统去掉）。/ An uninstalled app also leaves the desktop order (the
    // system drops it from Recents).
    if (os.uninstall(id, keep)) storage.set("order", storage.get("order", []).filter((x) => x !== id));
    confirming = null;
    wiping = false;
    draw();
  };
  const dialog =
    confirming &&
    (wiping
      ? {
          title: t("连数据一起删掉{name}？", { name: confirming.name }),
          text: t("应用和它在 TF 卡上的全部数据（进度、记录、缓存）都会删掉，删了找不回来。"),
          buttons: [
            { text: t("取消"), onTap() { confirming = null; wiping = false; draw(); } },
            { text: t("删除"), primary: true, onTap() { uninstall(false); } },
          ],
        }
      : {
          title: t("卸载{name}？", { name: confirming.name }),
          text: t("“卸载”只删应用本身，数据留着，以后装回来接着用；“删除数据”连它的进度、记录和缓存一起删掉。"),
          buttons: [
            { text: t("取消"), onTap() { confirming = null; draw(); } },
            { text: t("删除数据"), onTap() { wiping = true; draw(); } },
            { text: t("卸载"), primary: true, onTap() { uninstall(true); } },
          ],
        });
  ui.render({
    title: t("管理应用"),
    back: true,
    body,
    dialog,
    dock: [
      { text: t("Wi-Fi 安装"), icon: "wifi", onTap: wifiInstall },
      { text: t("检查收件箱"), icon: "download", onTap() { results = os.install(); go("home"); } },
// 没配对宿主时变灰：在“设置 › 连接与时间 › 宿主”里填地址、配对。/ Grayed out until a host is paired in
// Settings › Connection & time › Host.
      { text: t("从宿主同步应用"), icon: "refresh", disabled: !os.host.status().paired || !!busy, onTap: syncApps },
    ],
  });
}

/* ---- 宿主 / Host ---- */

function stopPairing() {
  if (pollTimer) clearInterval(pollTimer);
  pollTimer = 0;
  pairing = null;
}

async function startPairing() {
  busy = t("正在向宿主申请配对…");
  note = "";
  draw();
  try {
    const r = await os.host.request("/v1/pair/start", { name: "Read Pico", model: "TreaderOS" });
    busy = "";
    if (r.status !== 200) {
      note = t("宿主拒绝了配对请求（{status}）", { status: r.status });
      return draw();
    }
    pairing = { code: r.body.code, pairId: r.body.pairId };
    pollTimer = setInterval(pollPairing, 3000);
  } catch (e) {
    busy = "";
    note = t("配对失败：{error}", { error: e.message });
  }
  draw();
}

async function pollPairing() {
  if (!pairing) return;
  try {
    const r = await os.host.request("/v1/pair/poll", { pairId: pairing.pairId });
    const status = r.body && r.body.status;
    if (status === "pending") return;
    stopPairing();
    note = status === "approved" ? t("配对成功，可以从宿主同步应用了") : status === "rejected" ? t("宿主拒绝了配对") : t("配对码过期了，请重新配对");
    draw();
  } catch (e) {
    // 一次没连上就等下一轮。/ A missed poll just waits for the next round.
  }
}

// 从宿主同步：宿主上有、本机没有或版本不同的，下载到收件箱再一起安装。/ Sync from the host: anything on the host
// that is missing here or a different version is downloaded to the inbox and installed together.
async function syncApps() {
  busy = t("正在连接宿主…");
  note = "";
  draw();
  try {
    const cat = await os.host.request("/v1/catalog");
    if (cat.status === 401) throw new Error(t("宿主不认这台设备，请重新配对"));
    if (cat.status !== 200) throw new Error(t("宿主出错（{status}）", { status: cat.status }));
    const local = os.apps();
    // 要更新固件才能装的（runtime 比本机高）先不下，免得每次同步都下了装不上。/ Apps needing newer firmware (a higher
    // runtime than this device) are not downloaded, so a sync does not fetch them only to fail every time.
    const rt = os.info().runtime || 1;
    const later = cat.body.apps.filter((a) => (a.runtime || 1) > rt);
    const todo = cat.body.apps.filter((a) => {
      if ((a.runtime || 1) > rt) return false;
      const mine = local.find((x) => x.id === a.id);
      return !mine || mine.hash !== a.short;
    });
    let n = 0;
    for (const a of todo) {
      n++;
      busy = t("正在下载 {name}（{n}/{total}）", { name: a.name, n, total: todo.length });
      draw();
      await os.host.download(a.id, a.short);
    }
    results = os.install();
    busy = "";
    note = todo.length ? t("装好了 {n} 个应用", { n: results.filter((r) => r.ok).length }) : t("已经是最新的了");
    if (later.length) note += t("；{names} 要先更新固件才能装", { names: later.map((a) => a.name).join("、") });
  } catch (e) {
    busy = "";
    note = t("同步失败：{error}", { error: e.message });
  }
  draw();
}

/* ---- 设置 / Settings ---- */

const DEPTH_NAMES = [N_("柔和"), N_("标准"), N_("清晰"), N_("鲜明"), N_("高对比")];
// 正文字号：所有应用的正文段落跟着变，按钮、标题不变（固件 0.0.36 起）。/ Body text size: body paragraphs in every
// app follow, buttons and titles stay (firmware 0.0.36+).
const VOLUME_NAMES = [N_("低"), N_("中"), N_("高")];

/* ---- 设置：整页滚动 / Settings: one scrolling page ---- */

// 设置改成一整页滚动，分组和顺序照 mossread 的设置主页：连接与时间 / 显示 / 个性化功能 / 桌面 / 升级和恢复。
// 684×1216 的版面：标题栏 132+8，底栏 88+8，中间正文区 980 px（140~1120）。块高：section 60、tabs 72、
// row 80（带 sub 104）、card 114（带 sub 156）、toggle 88（带 sub 104）；一屏约 9 个普通块，这一页二十来个块约两屏，所以用整页滚动。
// 进入时标题变了走 TOS_COMMIT_NAV → 整屏 GL16 一次；一次手势只推一格（tos_ui_scroll_by 差分刷正文区，题头
// 与底栏不动），松手不再补刷。
// Settings is one scrolling page grouped 连接与时间 / 显示 / 个性化功能 / 桌面 / 升级和恢复 after mossread's
// settings home. On 684×1216 the body is 980 px (140~1120); section 60, tabs 72, row 80 (104 with sub), toggle
// 88 (104 with sub): about nine blocks a screen and about two screens here, so it scrolls. Entering (title changes)
// is one full GL16 via TOS_COMMIT_NAV; one gesture moves one notch (tos_ui_scroll_by diffs the body only, header and
// bar untouched) and releasing draws nothing more.
function settingsPage() {
  const st = os.host.status();
  const info = os.info();
  const pw = os.power.get();
  const wp = os.wallpaper.get();
  const host = st.host.replace(/^https?:\/\//, "");
  const body = [];

// 每一组是 mossread 那种一整块圆角卡片：group: true 的连续行合成一块，行高 82、行间内缩细线。
// Each group is one rounded card as in mossread: consecutive rows with group: true form one block, 82 tall per row
// with an inset hairline between them.
  const G = true;

  // 最上面是 mossread 那张资料卡：头像 + 设备名，右边“编辑 ›”，点开能改名字和头像。
  // The mossread profile card sits on top: avatar and device name with 编辑 › on the right; tapping it edits the name and
  // the avatar.
  body.push({
    type: "profile",
    text: os.display.deviceName() || info.device || "TreaderOS",
    avatar: os.display.avatar() || undefined,
    onTap() { go("set_profile"); },
  });

  // ---- 连接与时间 / Connection & time ----
  body.push({ type: "section", text: t("连接与时间") });
  // Wi-Fi 行的值和 mossread 一样：连着就写网络名，存过但没连写“未连接”，没配过写“未配置”。
  // The Wi-Fi row's value follows mossread: the network name when connected, 未连接 when one is saved but not
  // connected, 未配置 otherwise.
  const wifiSaved = os.wifi.known().length > 0;
  body.push({
    type: "row",
    icon: "wifi",
    group: G,
    text: "Wi-Fi",
    value: st.online && st.ssid ? st.ssid : wifiSaved ? t("未连接") : t("未配置"),
    chevron: true,
    onTap() { go("wifi"); },
  });
  if (os.bt && os.bt.supported()) {
    const bt = os.bt.state();
    body.push({
      type: "row",
      icon: "bluetooth",
      group: G,
      text: t("蓝牙翻页器"),
      value: !bt.on ? t("已关闭") : bt.connected ? t("已连接 · {name}", { name: bt.name }) : bt.connecting ? t("正在连接 {name}", { name: bt.name }) : t("已开启"),
      chevron: true,
      onTap() { go("set_bt"); },
    });
  }
  body.push({ type: "row", icon: "clock", group: G, text: t("日期与时间"), value: t("设置"), chevron: true, onTap() { go("set_time"); } });
  // 远程监看照 mossread 放在连接组里、DNS 之前；值写开关状态，开着但还没地址时写“等待联网”。
  // The remote monitor sits in the connection group before DNS as in mossread; the value is the switch state, or
  // 等待联网 while it is on but has no address yet.
  if (os.monitor) {
    const mon = os.monitor.status();
    body.push({
      type: "row",
      icon: "server",
      group: G,
      text: t("远程监看"),
      value: !mon.on ? t("已关闭") : mon.url ? t("已开启") : t("等待联网"),
      chevron: true,
      onTap() { go("set_monitor"); },
    });
  }
  body.push({ type: "row", icon: "globe", group: G, text: t("DNS 设置"), value: dnsValue(), chevron: true, onTap() { go("set_dns"); } });
  body.push({
    type: "row",
    icon: "server",
    group: G,
    text: t("宿主"),
    value: st.paired ? t("已配对") : st.hasHost ? t("未配对") : t("未配置"),
    chevron: true,
    onTap() { go("set_host"); },
  });

  // ---- 显示 / Display ----
  body.push({ type: "section", text: t("显示") });
  if (os.display.fonts) {
    const f = fontChoice();
    const fname = f.want === "builtin" ? t("内置") : fontName(f.want);
    body.push({ type: "row", icon: "type", group: G, text: t("系统字体"), value: fname + " · " + os.display.scale() + "%", chevron: true, onTap() { go("font"); } });
  }
  body.push({ type: "row", icon: "contrast", group: G, text: t("系统对比度"), value: (100 + os.display.textDepth() * 10) + "%", chevron: true, onTap() { go("set_depth"); } });
  const mrCur = os.display.mainRefresh();
  body.push({
    type: "row",
    icon: "sliders",
    group: G,
    text: t("主页刷新模式"),
    value: t(["普通", "快刷", "水波纹"][mrCur] || "普通"),
    chevron: true,
    onTap() { go("set_mainrefresh"); },
  });
  const homeFull = os.display.homeFull ? os.display.homeFull() : false;
  body.push({
    type: "row",
    icon: "refresh",
    group: G,
    text: t("首页强刷"),
    value: homeFull ? t("开启") : t("关闭"),
    chevron: true,
    onTap() { os.display.setHomeFull(!homeFull); draw(); },
  });
  // 和子页一致：只有 1 / 5 / 10 分钟三档，旧设置里的 2 分钟按 1 分钟显示。/ Same steps as the subpage: 1, 5 or 10
  // minutes only, and an old 2-minute value reads as 1.
  const idleMin = pw.idle === 2 ? 1 : pw.idle;
  const idleText = idleMin === 1 ? t("1 分钟") : idleMin === 5 ? t("5 分钟") : idleMin === 10 ? t("10 分钟") : t("关闭");
  body.push({
    type: "row",
    icon: "eye_closed",
    group: G,
    text: t("自动休眠锁屏"),
    value: idleText,
    chevron: true,
    onTap() { go("set_autolock"); },
  });
  body.push({
    type: "toggle",
    icon: "lock",
    group: G,
    text: t("双击解锁"),
    value: pw.wakePresses === 2,
    onChange() { os.power.set({ wakePresses: pw.wakePresses === 2 ? 1 : 2 }); draw(); },
  });
  body.push({
    type: "row",
    icon: "power",
    group: G,
    text: t("关机睡眠"),
    value: pw.stagedShutdown ? t("先浅后深") : t("彻底断电"),
    chevron: true,
    onTap() { go("set_powersleep"); },
  });
  const bookImages = os.display.bookImages ? os.display.bookImages() : true;
  body.push({
    type: "row",
    icon: "no_picture",
    group: G,
    text: t("关闭书内图片"),
    value: bookImages ? t("关闭") : t("开启"),
    chevron: true,
    onTap() { os.display.setBookImages(!bookImages); draw(); },
  });
  if (os.frontlight && os.frontlight.get().available) {
    const fl = os.frontlight.get();
    body.push({ type: "row", icon: "light", group: G, text: t("前光"), value: fl.enabled ? fl.brightness + "%" : t("关闭"), chevron: true, onTap() { go("frontlight"); } });
  }
  const smooth = os.display.smooth();
  body.push({
    type: "toggle",
    icon: "wave",
    group: G,
    text: t("文字平滑"),
    value: smooth,
    onChange() { os.display.setSmooth(!smooth); draw(); },
  });

  // ---- 个性化功能 / Personalisation ----
  body.push({ type: "section", text: t("个性化功能") });
  body.push({
    type: "row",
    icon: "library",
    group: G,
    text: t("书架样式"),
    value: t((SHELF_STYLES.find((x) => x[0] === os.display.shelfStyle()) || SHELF_STYLES[1])[1]),
    chevron: true,
    onTap() { go("set_shelfstyle"); },
  });
  body.push({
    type: "row",
    icon: "ticket",
    group: G,
    text: t("锁屏样式"),
    value: t((LOCK_STYLES.find((x) => x[0] === os.display.lockStyle()) || LOCK_STYLES[0])[1]),
    chevron: true,
    onTap() { go("set_lockstyle"); },
  });
  body.push({ type: "row", icon: "lock", group: G, text: t("锁屏密码"), value: os.display.lockPin() ? t("已开启") : t("已关闭"), chevron: true, onTap() { pinNew = null; go("set_lockpin"); } });
  body.push({ type: "row", icon: "text_align", group: G, text: t("状态栏签名"), value: os.display.signature() || t("未设置"), chevron: true, onTap() { go("set_signature"); } });
  body.push({ type: "row", icon: "text_align", group: G, text: t("阅读"), value: t("2 项"), chevron: true, onTap() { go("set_reading"); } });
  if (os.wallpaper.desktop) {
    const dk = os.wallpaper.desktop().name;
    body.push({ type: "row", icon: "display", group: G, text: t("桌面背景"), value: dk ? dk.split("/").pop() : t("默认"), chevron: true, onTap() { go("desk"); } });
  }

  // ---- 桌面 / Desktop ----
  body.push({ type: "section", text: t("桌面") });
  body.push({ type: "row", icon: "grid", group: G, text: t("桌面排列"), value: t("{n} 个应用", { n: orderedApps().length }), chevron: true, onTap() { go("order"); } });
  body.push({ type: "row", icon: "display", group: G, text: t("桌面功能"), value: t("2 项"), chevron: true, onTap() { go("set_deskfunc"); } });

  // ---- 升级和恢复 / Update & restore ----
  body.push({ type: "section", text: t("升级和恢复") });
  if (info.firmwareUpdates !== false) {
    body.push({ type: "row", icon: "download", group: G, text: t("系统升级"), value: t("OTA / TF 卡"), chevron: true, onTap() { go("update"); } });
  }
  body.push({ type: "row", icon: "copy", group: G, text: t("维护与恢复"), value: t("5 项"), chevron: true, onTap() { go("set_maint"); } });

  // ---- 系统 / System ----
  body.push({ type: "section", text: t("系统") });
  if (os.sound && os.sound.supported()) {
    const parts = [];
    parts.push(t("应用提示音{state}", { state: os.sound.enabled() ? t("开") : t("关") }));
    parts.push(t("触摸音{state}", { state: os.sound.touch() ? t("开") : t("关") }));
    parts.push(t("音量{level}", { level: t(VOLUME_NAMES[os.sound.volume() - 1]) }));
    body.push({ type: "row", icon: "sound", group: G, text: t("声音"), value: parts.join(" · "), chevron: true, onTap() { go("set_sound"); } });
  }
  body.push({
    type: "row",
    icon: "globe",
    group: G,
    text: t("语言"),
    value: (LANGS.find((l) => l[0] === os.lang()) || LANGS[0])[1],
    chevron: true,
    onTap() { go("set_lang"); },
  });
  body.push({
    type: "row",
    icon: "info",
    group: G,
    text: t("关于 TreaderOS"),
    value: t("版本 {version}", { version: info.version }),
    chevron: true,
    onTap() { go("set_about"); },
  });

  ui.render({ title: t("设置"), back: true, body, dialog: clashDialog() }, { scroll: true, keepPage: "settings" });
}

// 阅读：把阅读相关的两行收进一个二级页，设置主页只留一个入口。/ Reading: a second-level page holding the two
// reading rows; the settings home keeps a single entry.
function readingHubPage() {
  const body = [
    { type: "row", icon: "sliders", group: true, text: t("阅读手势"), value: t("{n} 项自定义", { n: os.display.readerGestures().filter((v) => v !== 0).length }), chevron: true, onTap() { go("set_gesture"); } },
    { type: "row", icon: "text_align", group: true, text: t("阅读设置"), value: t(READER_FULL_NAMES[Math.max(0, READER_FULL_PAGES.indexOf(os.display.readerFullPages()))]), chevron: true, onTap() { go("set_reader"); } },
  ];
  ui.render({ title: t("阅读"), back: true, body });
}

// 维护与恢复：升级和恢复里的五项收进一个二级页。/ Maintenance & restore: the five maintenance rows in one subpage.
function maintPage() {
  const body = [
    { type: "row", icon: "copy", group: true, text: t("保存与恢复"), value: t("配置"), chevron: true, onTap() { go("set_config"); } },
    { type: "row", icon: "rotate", group: true, text: t("屏幕修复"), value: t("清除条纹"), chevron: true, onTap() { go("set_repair"); } },
    { type: "row", icon: "chip", group: true, text: t("BOOT 刷机"), value: t("电脑刷机"), chevron: true, onTap() { go("set_boot"); } },
    { type: "row", icon: "refresh", group: true, text: t("恢复出厂设置"), value: t("重置系统"), chevron: true, onTap() { go("set_factory"); } },
    { type: "row", icon: "memory", group: true, text: t("内存诊断"), value: t("RAM / PSRAM 峰值"), chevron: true, onTap() { go("set_mem"); } },
  ];
  ui.render({ title: t("维护与恢复"), back: true, body });
}

// 桌面功能（桌面组的二级页）：今日塔罗、桌面今日塔罗；以后桌面相关的小开关也放这里。
// Desktop features (a subpage of the Desktop group): daily tarot and home tarot; more desktop toggles go here too.
function deskFuncPage() {
  const tarot = os.display.tarot();
  const desk = deskName();
  const homeTarot = homeTarotOn();
  const body = [
    { type: "toggle", icon: "heart", group: true, text: t("今日塔罗"), value: tarot, onChange() { os.display.setTarot(!tarot); draw(); } },
    {
      type: "toggle",
      icon: "tomato",
      group: true,
      text: t("桌面今日塔罗"),
      value: homeTarot,
      locked: !!desk,
      onChange() {
        if (deskName()) clash = "tarot";
        else storage.set("homeTarot", !homeTarot);
        draw();
      },
    },
  ];
  ui.render({ title: t("桌面功能"), back: true, body });
}

// 状态栏签名：状态栏中间显示的那行字，留空则隐藏。/ Status-bar signature: the centred text, empty to hide.
function signaturePage() {
  const body = [
    { type: "text", text: t("状态栏中间显示，留空则隐藏") },
    {
      type: "input",
      text: t("状态栏签名"),
      value: os.display.signature(),
      placeholder: t("留空则隐藏"),
      chinese: true,
      onSubmit(v) { note = os.display.setSignature(v.trim()) ? t("已保存") : t("写不进 TF 卡"); draw(); },
    },
  ];
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("状态栏签名"), back: true, body });
}

// 阅读手势：五槽位一列卡片，点一下往后循环（照 mossread 的八档顺序），马上生效并存进 config.json。
// Reading gestures: five slots as one card column; a tap cycles forward through mossread's eight entries, effective
// at once and saved to config.json.
function gesturePage() {
  const cur = os.display.readerGestures();
  const body = [{ type: "section", text: t("选择每个手势在阅读正文里的动作") }];
  body.push(...GESTURE_SLOTS.map((name, i) => ({
    type: "row",
    text: t(name),
    sub: t(GESTURE_ACTIONS[cur[i]] || GESTURE_ACTIONS[0]),
    card: true,
    onTap() {
      os.display.setReaderGesture(i, (cur[i] + 1) % GESTURE_ACTIONS.length);
      draw();
    },
  })));
  body.push({ type: "text", text: t("仅阅读正文生效；默认 = 保持原行为") });
  ui.render({ title: t("阅读手势"), back: true, body });
}

// 阅读按键控制：三键（左 / 中 / 右）一列卡片，点一下往后循环（照 mossread 的八档顺序），马上生效并存进 config.json。
// Reading key controls: the three keys (left / middle / right) as one card column; a tap cycles forward through
// mossread's eight entries, effective at once and saved to config.json.
const READER_KEYS = [N_("左键"), N_("中键"), N_("右键")];

// 三键动作表：阅读正文和系统各一套，卡片里显示的动作名一样。/ One table of key actions for both the reader and
// the system; the cards show the same action names.
// 系统页用不上阅读工具条和阅读全屏，只循环有意义的档位：默认 / 上一页 / 下一页 / 返回主页 / 手动全刷 / 不操作。
// A system page has no reading toolbar or reader full screen, so it cycles only the entries that mean something:
// default / previous / next / home / manual full refresh / nothing.
// 系统页面没有「上一页 / 下一页」的概念（那是阅读正文的）；这里只留对系统有意义的档位。
// System pages have no previous/next-page concept (that belongs to the reader body); keep only useful entries.
const SYSTEM_ACTIONS = [0, 5, 6, 7];

function keySlotsPage(title, read, write, hint, actions) {
  const cur = read();
  const body = [{ type: "section", text: t("选择每个按键的动作") }];
  body.push(...READER_KEYS.map((name, i) => ({
    type: "row",
    text: t(name),
    sub: t(GESTURE_ACTIONS[cur[i]] || GESTURE_ACTIONS[0]),
    card: true,
    onTap() {
      const list = actions || GESTURE_ACTIONS.map((_, n) => n);
      const at = list.indexOf(cur[i]);
      write(i, list[(at < 0 ? 0 : at + 1) % list.length]);
      draw();
    },
  })));
  body.push({ type: "text", text: t(hint) });
  ui.render({ title: t(title), back: true, body });
}

function readerKeysPage() {
  keySlotsPage("阅读按键", () => os.display.readerKeys(), (i, a) => os.display.setReaderKey(i, a),
    "仅阅读正文生效；默认 = 保持原行为", null);
}

// 系统按键控制：阅读正文以外的三键动作，默认就是内置行为（左返回、中主页、右翻页）。
// System key controls: the three keys outside the reader; the default is the built-in behaviour (back, home, next
// page).
function systemKeysPage() {
  keySlotsPage("系统按键", () => os.display.systemKeys(), (i, a) => os.display.setSystemKey(i, a),
    "阅读正文以外生效；默认 = 保持原行为", SYSTEM_ACTIONS);
}

// 阅读设置照 mossread：自动全刷间隔和电源键翻页。自动全刷点一下往后循环（不强制 / 每 5 / 10 / 15 / 30 页）。
// Reading settings follow mossread: the auto full-refresh interval and power-key page turn. The interval cycles
// through off / every 5 / 10 / 15 / 30 pages.
const READER_FULL_PAGES = [0, 5, 10, 15, 30];
const READER_FULL_NAMES = [N_("不强制"), N_("每 5 页"), N_("每 10 页"), N_("每 15 页"), N_("每 30 页")];

function readerSettingsPage() {
  const idx = Math.max(0, READER_FULL_PAGES.indexOf(os.display.readerFullPages()));
  const turn = os.display.readerPowerTurn();
  const body = [
    { type: "section", text: t("翻页") },
    {
      type: "row",
      text: t("自动全刷"),
      sub: t(READER_FULL_NAMES[idx]),
      card: true,
      onTap() {
        os.display.setReaderFullPages(READER_FULL_PAGES[(idx + 1) % READER_FULL_PAGES.length]);
        draw();
      },
    },
    {
      type: "toggle",
      text: t("电源键翻页"),
      value: turn,
      onChange() { os.display.setReaderPowerTurn(!turn); draw(); },
    },
    { type: "text", text: t("自动全刷：阅读正文翻到设定页数时整屏刷新一次清残影。") },
    { type: "text", text: t("电源键翻页：正文里短按电源键翻下一页，长按仍打开电源菜单。") },
    { type: "section", text: t("按键") },
    {
      type: "row",
      text: t("阅读按键"),
      value: t("三键动作"),
      chevron: true,
      onTap() { go("set_reader_keys"); },
    },
    {
      type: "row",
      text: t("系统按键"),
      value: t("三键动作"),
      chevron: true,
      onTap() { go("set_system_keys"); },
    },
  ];
  ui.render({ title: t("阅读设置"), back: true, body });
}

// 资料卡（照 mossread）：设备名称和更换头像两行；名字在下面的输入页改，头像在 pictures 里选。
// The profile card (after mossread): a device name and a change-avatar row; the name is edited on the input page below
// and the avatar picked from pictures.
function profilePage() {
  const name = os.display.deviceName() || os.info().device || "";
  const av = os.display.avatar();
  const body = [
    { type: "text", text: t("自定义名称与头像") },
    { type: "row", text: t("设备名称"), value: name, chevron: true, onTap() { go("set_name"); } },
    {
      type: "row",
      text: t("更换头像"),
      value: av ? t("已选择图片") : t("默认图标"),
      chevron: true,
      onTap() { go("set_avatar"); },
    },
  ];
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("个人资料"), back: true, body });
}

// 设备名称：输入页，留空回到板子给的名字。/ Device name: an input page; empty goes back to the board's name.
function namePage() {
  const body = [
    { type: "text", text: t("显示在设置页的资料卡") },
    {
      type: "input",
      text: t("设备名称"),
      value: os.display.deviceName(),
      placeholder: os.info().device || "",
      chinese: true,
      onSubmit(v) { note = os.display.setDeviceName(v.trim()) ? t("已保存") : t("写不进 TF 卡"); draw(); },
    },
  ];
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("设备名称"), back: true, body });
}

// 换头像：照 mossread 的选择头像页，第一行“使用默认图标”，下面列 pictures 里的图，当前那张在值上写“当前”。
// Change avatar: after mossread's picker — 使用默认图标 first, then the pictures, the chosen one marked 当前.
function avatarPage() {
  const cur = os.display.avatar();
  const list = pictures();
  const body = [];
  body.push({ type: "text", text: t("TF 卡 pictures 文件夹中的 JPG / PNG 图片") });
  body.push({
    type: "row",
    text: t("使用默认图标"),
    value: cur ? t("选择") : t("当前"),
    chevron: !cur,
    onTap() {
      if (!cur) return;
      note = os.display.setAvatar("") ? t("已换回默认图标") : t("写不进 TF 卡");
      draw();
    },
  });
  if (!list.length) {
    body.push({ type: "text", text: t("卡上的 pictures 文件夹里还没有图。点下面“手机上传”用手机浏览器传上来；也可以在小红书、微博、X 看图时点“存图”，或者用电脑把 JPEG、PNG 拷进去。") });
  } else {
    for (const n of list) {
      const on = cur && cur === "pictures:" + n;
      body.push({
        type: "row",
        text: n.split("/").pop().replace(PIC, ""),
        value: on ? t("当前") : undefined,
        check: on,
        onTap() { note = os.display.setAvatar("pictures:" + n) ? t("头像已换好") : t("写不进 TF 卡"); draw(); },
      });
    }
  }
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("选择头像"), back: true, body, dock: [{ text: t("手机上传"), icon: "wifi", onTap: uploadPictures }] });
}

// 锁屏密码：4 位数字，只存加盐哈希（TF 卡 TreaderOS/lock_pin.txt）。/ Lock-screen PIN: 4 digits, salted hash only.
function lockPinSave(oldPin, v) {
  if (!/^[0-9]{4}$/.test(v)) return t("要 4 位数字");
  return os.display.setLockPin(oldPin, v) ? t("已保存") : t("保存失败");
}
function lockPinPage() {
  const on = os.display.lockPin();
  const body = [];
  if (!on) {
    body.push({ type: "text", text: t("设置 4 位数字密码，锁屏后要输入才能解锁。") });
    body.push({ type: "input", text: t("新密码"), value: "", placeholder: t("4 位数字"), chinese: false, onSubmit(v) {
      note = lockPinSave("", v); draw();
    } });
  } else if (!pinNew) {
    body.push({ type: "text", text: t("已开启。输入当前密码后可修改或关闭。") });
    body.push({ type: "input", text: t("当前密码"), value: "", placeholder: t("4 位数字"), chinese: false, onSubmit(v) {
      if (os.display.setLockPin(v, v)) { pinNew = v; note = ""; draw(); }
      else { note = t("密码不对"); draw(); }
    } });
  } else {
    body.push({ type: "text", text: t("当前密码已确认。") });
    body.push({ type: "input", text: t("新密码"), value: "", placeholder: t("4 位数字"), chinese: false, onSubmit(v) {
      note = lockPinSave(pinNew, v); pinNew = null; draw();
    } });
    body.push({ type: "button", text: t("关闭锁屏密码"), onTap() {
      note = os.display.setLockPin(pinNew, "") ? t("已关闭") : t("操作失败"); pinNew = null; draw();
    } });
  }
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("锁屏密码"), back: true, body });
}

// 屏幕修复：整屏 GC16 重画一次。/ Panel repair: one full-screen GC16 redraw.
function repairPage() {
  const body = [
    { type: "text", text: t("整屏重画清残影，约需几秒。若条纹仍在可再做一次。") },
    { type: "button", text: t("开始屏幕修复"), primary: true, onTap() { note = os.display.panelRepair() ? t("屏幕修复中…") : t("屏幕修复没成功"); draw(); } },
  ];
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("屏幕修复"), back: true, body });
}

// 内存诊断：照 mossread 分内部 SRAM 与 PSRAM 两段，各报空闲、最大连续、当前状态。/ Memory diagnostics:
// mossread's two blocks, internal SRAM and PSRAM, each with free, largest block and a verdict.
function memPage() {
  const m = os.mem();
  const kb = (n) => Math.round((n || 0) / 1024);
  const dramState = m.dramMin < 8 * 1024 ? t("历史最低危险") : m.dramFree < 24 * 1024 ? t("偏紧") : t("健康");
  const psramState = m.psramLargest < 128 * 1024 ? t("最大连续偏小") : t("健康");
  const body = [
    { type: "section", text: t("内部 SRAM（DIRAM）") },
    { type: "row", text: t("空闲"), value: kb(m.dramFree) + " KB", group: true },
    { type: "row", text: t("最大连续"), value: kb(m.dramLargest) + " KB", group: true },
    { type: "row", text: t("当前状态"), value: dramState, group: true },
    { type: "text", text: t("空闲过低易缺字/闪退；历史最低接近 0 表示曾有页面几乎耗尽") },
    { type: "text", text: t("参考：空闲 < 24 KB 偏紧，> 60 KB 健康") },
    { type: "section", text: "PSRAM" },
    { type: "row", text: t("空闲"), value: kb(m.psramFree) + " KB", group: true },
    { type: "row", text: t("最大连续"), value: kb(m.psramLargest) + " KB", group: true },
    { type: "row", text: t("当前状态"), value: psramState, group: true },
    { type: "text", text: t("PSRAM 通常充裕；最大连续偏小会限制大图/封面解码") },
    { type: "text", text: t("数值为当前运行态，进出不同页面后再看会变化") },
  ];
  ui.render({ title: t("内存诊断"), back: true, body });
}

// BOOT 刷机：进 BOOT 模式跑 USB 完整刷机。/ BOOT mode for a full USB flash.
function bootPage() {
  const body = [
    { type: "text", text: t("进入 BOOT 模式，用于官网完整刷机或故障恢复。") },
    { type: "button", text: t("进入 BOOT 模式"), primary: true, onTap() { note = t("正在进入 BOOT 模式…"); draw(); os.bootloader(); } },
  ];
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("BOOT 刷机"), back: true, body });
}

// 恢复出厂设置：删掉 config.json 再重启，回到初始状态。/ Factory reset: drop config.json and restart to defaults.
function factoryResetPage() {
  const body = [
    { type: "text", text: t("清除全部设置并重启。确认后无法撤销。") },
  ];
  if (resetConfirm) {
    body.push({ type: "button", text: t("确认恢复并重启"), primary: true, onTap() {
      note = os.fs.remove("/sdcard/TreaderOS/config.json") ? t("正在恢复出厂设置…") : t("清除设置失败");
      draw();
      if (note === t("正在恢复出厂设置…")) os.restart();
    } });
  } else {
    body.push({ type: "button", text: t("恢复出厂设置"), onTap() { resetConfirm = true; draw(); } });
  }
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("恢复出厂设置"), back: true, body });
}

// 保存与恢复：整份 config.json 存到 TF 卡根目录，换机后再读回来。/ Config backup to the card root and back.
function configBackupPage() {
  const path = "/sdcard/TreaderOS-config-backup.json";
  const body = [
    { type: "text", text: t("换机或刷机后，快速恢复个性化设置。") },
    { type: "button", text: t("保存当前配置到 TF 卡"), onTap() {
      const s = os.fs.readText("/sdcard/TreaderOS/config.json");
      note = s && os.fs.writeText(path, s) ? t("已保存到 TF 卡") : t("保存失败");
      draw();
    } },
    { type: "button", text: backupConfirm ? t("再次点按，确认恢复配置") : t("从 TF 卡恢复配置"), onTap() {
      if (!backupConfirm) { backupConfirm = true; draw(); return; }
      const s = os.fs.readText(path);
      if (!s) { note = t("TF 卡上没有备份"); draw(); return; }
      note = os.fs.writeText("/sdcard/TreaderOS/config.json", s) ? t("正在恢复配置…") : t("恢复失败");
      draw();
      if (note === t("正在恢复配置…")) os.restart();
    } },
    { type: "text", text: t("包含阅读记录、设备资料和已存 WiFi。") },
    { type: "text", text: t("备份含 WiFi 密码，请妥善保管 TF 卡。") },
  ];
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("保存与恢复"), back: true, body });
}

// 主页刷新模式：照 mossread 的三档（普通 / 快刷 / 水波纹）。/ Main refresh mode: mossread's three options.
function mainRefreshPage() {
  const cur = os.display.mainRefresh();
  const modes = [[0, "普通", "保留灰阶层次，兼顾画面清晰度"], [1, "快刷", "黑白快刷，亚克力用细棋盘格"], [2, "水波纹", "以水波纹切换页面，保留灰阶"]];
  const body = [{ type: "section", text: t("首页 · 书架 · 文件管理 · 设置") }];
  body.push(...modes.map(([v, name, sub]) => ({
    type: "row",
    text: t(name),
    sub: t(sub),
    card: true,
    check: cur === v,
    onTap() { os.display.setMainRefresh(v); draw(); },
  })));
  ui.render({ title: t("主页刷新模式"), back: true, body });
}

// 锁屏样式：照 mossread 的六档一列卡片，本系统支持其中三档（其余置灰、点不了）。
// Lock style: mossread's six entries as one card column; three are supported here and the rest are grayed out.
function lockStylePage() {
  const cur = os.display.lockStyle();
  const body = [{ type: "section", text: t("选择电源键锁屏后的画面") }];
  body.push(...LOCK_STYLES.map(([v, name, sub, ok]) => ({
    type: "row",
    text: t(name),
    sub: t(sub),
    card: true,
    check: cur === v,
    disabled: !ok,
    onTap() {
      if (v === 1) { if (cur !== 1) os.display.setLockStyle(1); go("wallpaper"); }
      else { os.display.setLockStyle(v); draw(); }
    },
  })));
  body.push({ type: "text", text: t("透明书封放入 pictures · 推荐 684 × 1216") });
  const wp = os.wallpaper.get();
  if (wp) body.push({ type: "row", text: t("当前壁纸"), value: wp });
  body.push({ type: "text", text: t("阅读票根、书架拼贴、透明 PNG 书封依赖阅读器，本系统未提供。") });
  ui.render({ title: t("锁屏样式"), back: true, body });
}

// 书架样式：照 mossread 的四档一列卡片，选中即存进 config.json，书架下次打开按新档画。
// Shelf style: mossread's four entries as one card column; picking one saves it to config.json and the shelf draws
// with it the next time it opens.
function shelfStylePage() {
  const cur = os.display.shelfStyle();
  const body = [{ type: "section", text: t("选择书架外观与排列方式") }];
  body.push(...SHELF_STYLES.map(([v, name, sub]) => ({
    type: "row",
    text: t(name),
    sub: t(sub),
    card: true,
    check: cur === v,
    onTap() { os.display.setShelfStyle(v); draw(); },
  })));
  body.push({ type: "text", text: t("列表书架按作者与进度排一列；其余三档按封面九宫格。") });
  ui.render({ title: t("书架样式"), back: true, body });
}

// 语言：四选一，选了马上生效（系统界面立刻换，打开的应用下次打开时换）。/ Language: one of four, effective at once
// (the system UI switches now, apps on their next opening).
function langPage() {
  const cur = os.lang();
  const body = LANGS.map(([code, name]) => ({
    type: "row",
    text: name,
    card: true,
    check: code === cur,
    onTap() { if (code !== cur) os.setLang(code); draw(); },
  }));
  body.push({ type: "text", text: t("应用跟着系统语言显示；还没翻译的应用照旧显示中文。") });
  ui.render({ title: t("语言"), back: true, body });
}

/* ---- 蓝牙 / Bluetooth ---- */

// 状态变了才重画（墨水屏，不每秒刷）。/ Redraw only when the state changed (e-ink: no refresh every second).
function btSignature() {
  const st = os.bt.state();
  const devs = page === "bt_scan" ? os.bt.devices().map((d) => d.addr + d.name + d.bonded).join() : "";
  return JSON.stringify(st) + os.bt.bonds().map((b) => b.addr + b.name).join() + devs +
    JSON.stringify(btHosts());
}

// 用遥控功能配对过的设备（老固件没有这个接口时是空的）。/ Devices paired through the remote feature (empty on
// older firmware without the call).
function btHosts() {
  return os.bt.remote && os.bt.remote.hosts ? os.bt.remote.hosts() : [];
}

function btWatch(on) {
  if (on && !btTimer) {
    btSig = btSignature();
    btTimer = setInterval(() => {
      const sig = btSignature();
      if (sig !== btSig) draw();
    }, 1000);
  } else if (!on && btTimer) {
    clearInterval(btTimer);
    btTimer = 0;
  }
}

function btStatusText(st) {
  if (st.passkey) return t("配对码 {code}：请在对方设备上核对", { code: String(st.passkey).padStart(6, "0") });
  if (st.learning) return t("按一下遥控器上当作“{key}”的键", { key: st.learning < 0 ? t("上一页") : t("下一页") });
  if (st.connected) return t("已连接 {name}，翻页键可以翻页", { name: st.name });
  if (st.connecting) return t("正在连接 {name}…", { name: st.name });
  return "";
}

// 蓝牙：开关、配对过的设备（点开可连接、断开、设置翻页键、忘记）、搜索新设备。/ Bluetooth: the switch, paired
// devices (tap for connect, disconnect, page keys, forget) and searching for new ones.
function btPage() {
  const st = os.bt.state();
  btSig = btSignature();
  const body = [];
  body.push({
    type: "toggle",
    text: t("使用蓝牙"),
    sub: t("连蓝牙翻页器、遥控器、键盘或鼠标，用它翻页"),
    card: true,
    value: st.on,
    onChange() {
      busy = st.on ? "" : t("正在打开蓝牙…");
      draw();
      os.bt.setEnabled(!st.on);
      busy = "";
      draw();
    },
  });
  if (busy) body.push({ type: "text", text: busy });
  if (st.error) body.push({ type: "text", text: st.error });
  if (note) body.push({ type: "text", text: note });
  if (st.on) {
    const line = btStatusText(st);
    if (line) body.push({ type: "text", text: line });
    const bonds = os.bt.bonds().slice().reverse();
    body.push({ type: "section", text: t("配对过的设备") });
    if (!bonds.length) body.push({ type: "text", text: t("还没有。点下面的“搜索设备”，把遥控器调到配对状态后选它。") });
    for (const b of bonds) {
      const here = st.addr === b.addr;
      body.push({
        type: "row",
        text: b.name,
        value: here && st.connected ? t("已连接") : here && st.connecting ? t("连接中") : "",
        chevron: true,
        onTap() { btPick = b; go("bt_dev"); },
      });
    }
    body.push({ type: "button", text: t("搜索设备"), primary: !bonds.length, onTap() { note = ""; os.bt.scan(true); go("bt_scan"); } });
    // 把这台当遥控器配对过的设备：点一下可以忘记。/ Devices paired with this one as their remote: a tap offers to
    // forget.
    const hosts = btHosts();
    if (hosts.length) {
      body.push({ type: "section", text: t("被遥控的设备") });
      body.push({ type: "text", text: t("用遥控功能配对过的设备，只有它们能连上来。") });
      for (const h of hosts) {
        body.push({
          type: "row",
          text: h.name || h.addr,
          sub: h.name ? h.addr : "",
          value: h.connected ? t("已连接") : "",
          onTap() { btHostForget = h; draw(); },
        });
      }
    }
  }
  let dialog = null;
  if (btHostForget) {
    const h = btHostForget;
    const label = h.name || h.addr;
    dialog = {
      title: t("忘记“{name}”？", { name: label }),
      text: t("删掉它的配对；以后要遥控它得重新配对。"),
      buttons: [
        { text: t("取消"), onTap() { btHostForget = null; draw(); } },
        {
          text: t("忘记"),
          primary: true,
          onTap() {
            note = os.bt.remote.forget(h.addr) ? t("已忘记“{name}”", { name: label }) : t("没删掉");
            btHostForget = null;
            draw();
          },
        },
      ],
    };
  } else if (st.learning) {
    dialog = {
      title: st.learning < 0 ? t("设上一页键") : t("设下一页键"),
      text: t("按一下遥控器上要用的那个键。"),
      buttons: [{ text: t("取消"), onTap() { os.bt.learn(0); draw(); } }],
    };
  }
  ui.render({ title: t("蓝牙"), back: true, body, dialog });
}

// 一台配对过的设备：连接或断开、设翻页键、忘记。/ One paired device: connect or disconnect, set page keys, forget.
function btDevPage() {
  const st = os.bt.state();
  btSig = btSignature();
  const pick = btPick;
  if (!pick) { page = "set_bt"; return btPage(); }
  const here = st.addr === pick.addr;
  // 学完了（不是取消的）：报一声。/ Learning finished (not cancelled): say so.
  if (btLearning && !st.learning) {
    note = t("“{key}”键设好了", { key: btLearning < 0 ? t("上一页") : t("下一页") });
    btLearning = 0;
  }
  const body = [];
  body.push({ type: "row", text: t("状态"), value: here && st.connected ? t("已连接") : here && st.connecting ? t("连接中") : t("没连着") });
  const line = btStatusText(st);
  if (here && line && !st.learning) body.push({ type: "text", text: line });
  if (st.error) body.push({ type: "text", text: st.error });
  if (note) body.push({ type: "text", text: note });
  if (here && st.connected) {
    body.push({ type: "section", text: t("翻页键") });
    body.push({ type: "text", text: t("上下左右、PageUp/PageDown、空格、回车本来就能翻页，鼠标是左键下一页、右键上一页、滚轮上下翻；别的键可以在这里设。") });
    body.push({ type: "row", text: t("设上一页键"), chevron: true, onTap() { btLearning = os.bt.learn(-1) ? -1 : 0; note = btLearning ? "" : t("没连着，设不了"); draw(); } });
    body.push({ type: "row", text: t("设下一页键"), chevron: true, onTap() { btLearning = os.bt.learn(1) ? 1 : 0; note = btLearning ? "" : t("没连着，设不了"); draw(); } });
    body.push({ type: "button", text: t("断开"), onTap() { os.bt.disconnect(); note = t("已断开，不会再自动连它"); draw(); } });
  } else if (!(here && st.connecting)) {
    body.push({ type: "button", text: t("连接"), primary: true, onTap() { note = os.bt.connect(pick.addr) ? "" : t("连不上，再试一次"); draw(); } });
  }
  body.push({ type: "button", text: t("忘记这台设备"), onTap() { btForget = pick; draw(); } });
  let dialog = null;
  if (btForget) {
    const f = btForget;
    dialog = {
      title: t("忘记“{name}”？", { name: f.name }),
      text: t("删掉它的配对和设过的翻页键；以后要用得重新配对。"),
      buttons: [
        { text: t("取消"), onTap() { btForget = null; draw(); } },
        {
          text: t("忘记"),
          primary: true,
          onTap() {
            note = os.bt.forget(f.addr) ? t("已忘记“{name}”", { name: f.name }) : t("没删掉");
            btForget = null;
            btPick = null;
            page = "set_bt";
            draw();
          },
        },
      ],
    };
  } else if (st.learning) {
    dialog = {
      title: st.learning < 0 ? t("设上一页键") : t("设下一页键"),
      text: t("按一下遥控器上要用的那个键。"),
      buttons: [{ text: t("取消"), onTap() { btLearning = 0; os.bt.learn(0); draw(); } }],
    };
  }
  ui.render({ title: pick.name, back: true, body, dialog });
}

// 搜索设备：遥控器、键盘、鼠标排前面；点一下就连，连上自动记住。/ Searching: remotes and keyboards first; a tap connects,
// and a connected device is remembered.
function btScanPage() {
  const st = os.bt.state();
  btSig = btSignature();
  const devs = os.bt.devices().slice().sort((a, b) => (b.hid - a.hid) || (b.named - a.named) || (b.rssi - a.rssi));
  const body = [{ type: "text", text: st.scanning ? t("正在搜索。把遥控器调到配对状态（多半是长按某个键几秒）。") : t("没在搜索。") }];
  for (const d of devs) {
    if (!d.named && !d.hid) continue;
    body.push({
      type: "row",
      text: d.name,
      sub: (d.hid ? t("遥控器 / 键盘 / 鼠标") : t("其他设备")) + (d.bonded ? " · " + t("配对过") : ""),
      onTap() {
        os.bt.scan(false);
        note = os.bt.connect(d.addr) ? "" : t("连不上，再试一次");
        go("set_bt");
      },
    });
  }
  const actions = st.scanning ? [] : [{ text: t("搜索"), icon: "refresh", onTap() { os.bt.scan(true); draw(); } }];
  ui.render({ title: t("搜索蓝牙设备"), back: true, body, actions });
}

// 宿主：地址、配对、同步。/ Host: the address, pairing and sync.
function hostPage() {
  const st = os.host.status();
  const body = [];
  body.push({
    type: "input",
    text: t("宿主地址"),
    value: st.host,
    placeholder: t("例如 http://NAS 地址:8090"),
    chinese: false,
    onSubmit(v) {
      v = v.trim();
      if (v && !/^https?:\/\//.test(v)) v = "http://" + v;
      const changed = v !== st.host;
      note = os.host.configure({ host: v }) ? (changed && st.paired ? t("地址已保存，换了宿主要重新配对") : t("地址已保存")) : t("写不进 TF 卡");
      draw();
    },
  });
  body.push({ type: "row", text: t("配对"), value: st.paired ? t("已配对") : st.hasHost ? t("未配对") : t("先填地址") });
  if (busy) body.push({ type: "text", text: busy });
  if (note) body.push({ type: "text", text: note });
  if (st.hasHost && !st.paired) body.push({ type: "button", text: t("配对"), primary: true, onTap: startPairing });
  if (st.paired) body.push({ type: "button", text: t("解除配对"), onTap() { os.host.unpair(); note = t("已解除配对"); draw(); } });
  const dialog = pairing && {
    title: t("配对码 {code}", { code: pairing.code }),
    text: t("打开宿主面板的“设备”页，核对配对码一致后点“批准”。批准后这里会自动完成。"),
    buttons: [{ text: t("取消"), onTap() { stopPairing(); draw(); } }],
  };
  ui.render({ title: t("宿主"), back: true, body, dialog });
}

// 声音：应用提示音（os.sound 的总开关）、触摸音（全局，系统放）、音量三档。打开开关或换音量时响一声试听。
// Sound: app sounds (the os.sound master switch), the touch click (global, played by the system) and three volume
// levels. Switching on or changing the volume gives a short preview beep.
function soundPage() {
  const apps = os.sound.enabled();
  const touch = os.sound.touch();
  const body = [];
  body.push({
    type: "toggle",
    text: t("应用提示音"),
    sub: t("闹钟、计时、游戏等应用发出的声音"),
    value: apps,
    onChange() {
      os.sound.setEnabled(!apps);
      if (!apps) os.sound.beep(2000, 80);
      draw();
    },
  });
  body.push({
    type: "toggle",
    text: t("触摸音"),
    sub: t("每次点屏幕或屏下按键都轻响一声，在应用里也响"),
    value: touch,
    onChange() { os.sound.setTouch(!touch); draw(); },
  });
  body.push({ type: "section", text: t("音量") });
  body.push({
    type: "tabs",
    items: VOLUME_NAMES.map((s) => t(s)),
    value: os.sound.volume() - 1,
    onChange(i) {
      os.sound.setVolume(i + 1);   // 系统按新音量响一声试听 / The system previews the new volume
      draw();
    },
  });
  ui.render({ title: t("声音"), back: true, body });
}

// 睡眠与锁屏（照 Treader）：多久不碰自动锁屏；按电源键（和自动锁屏）是浅睡、深睡还是关机；抬起唤醒。/ Sleep and
// lock (after Treader): how long idle before an automatic lock; whether the power key (and the automatic lock)
// light-sleeps, deep-sleeps or powers off; lift to wake.
function frontlightPage() {
  const fl = os.frontlight.get();
  if (!fl.available) { go("settings"); return; }
  const levels = [0, 10, 25, 50, 75, 100];
  const warmth = [0, 25, 50, 75, 100];
  // 自定义百分比选最近档，行文字仍显示实际值。/ Select the closest preset while the row shows the actual percentage.
  function nearest(values, current) {
    let best = 0;
    values.forEach((v, i) => { if (Math.abs(v - current) < Math.abs(values[best] - current)) best = i; });
    return best;
  }
  function change(value) {
    note = os.frontlight.set(value) ? "" : t("前光未能保存，请检查 TF 卡");
    draw();
  }
  ui.render({ title: t("前光"), back: true, body: [
    { type: "toggle", text: t("开启前光"), value: fl.enabled, onChange() { change({ enabled: !fl.enabled }); } },
    { type: "row", text: t("亮度"), value: fl.brightness + "%" },
    { type: "tabs", items: levels.map(v => v + "%"), value: nearest(levels, fl.brightness), onChange(i) { change({ brightness: levels[i] }); } },
    { type: "row", text: t("冷暖"), value: fl.warmth === 0 ? t("冷光") : fl.warmth === 100 ? t("暖光") : t("{n}% 暖光", { n: fl.warmth }) },
    { type: "tabs", items: [t("冷"), t("偏冷"), t("均衡"), t("偏暖"), t("暖")], value: nearest(warmth, fl.warmth), onChange(i) { change({ warmth: warmth[i] }); } },
    { type: "text", text: note || t("锁屏时自动熄灭，唤醒后恢复。") },
  ] });
}

// 自动休眠锁屏（照 mossread 的四张选项卡：1/5/10 分钟与关闭），底部保留「锁屏时」的三种方式与抬起唤醒。
// Auto lock, after mossread's four option cards (1/5/10 minutes and off), keeping the three lock styles and
// lift-to-wake at the bottom.
function autoLockPage() {
  const pw = os.power.get();
  const levels = [1, 5, 10, 0];
  const names = [N_("1 分钟"), N_("5 分钟"), N_("10 分钟"), N_("关闭")];
  // 旧设置里的 2 分钟不在 mossread 的四档里，按 1 分钟显示选中。/ The old 2-minute value is not one of mossread's
  // four steps, so it reads as 1 minute selected.
  const cur = pw.idle === 2 ? 1 : pw.idle;
  const body = [{ type: "section", text: t("无操作后自动锁屏") }];
  for (let i = 0; i < levels.length; i++) {
    body.push({
      type: "row",
      text: t(names[i]),
      card: true,
      check: cur === levels[i],
      onTap() { os.power.set({ idle: levels[i] }); draw(); },
    });
  }
  // 说明照 mossread 分两句、各占一行，不并成一段。/ The notes stay two separate lines as in mossread, not one paragraph.
  body.push({ type: "text", text: t("操作后重新计时，传输和升级期间暂停。") });
  body.push({ type: "text", text: t("锁屏先浅睡，10 分钟后进入深睡。") });
  // 「锁屏时」的三种方式留在本页底部（mossread 把它放在睡眠演示页；设置主页只保留它那一行「关机睡眠」）。
  // The three lock styles stay at the bottom of this page (mossread keeps them on the sleep demo page; the settings
  // home keeps only the 关机睡眠 row).
  body.push({ type: "section", text: t("锁屏时") });
  body.push({
    type: "tabs",
    items: LOCK_NAMES.map((s) => t(s)),
    value: Math.max(0, LOCK_MODES.indexOf(pw.mode)),
    onChange(i) { os.power.set({ mode: LOCK_MODES[i] }); draw(); },
  });
  body.push({ type: "text", text: t(LOCK_NOTES[Math.max(0, LOCK_MODES.indexOf(pw.mode))]) + t("传文件、下载的时候不会自动锁屏。") });
  // 抬起唤醒（照 Treader，默认关）：只在浅睡锁屏时有效，深睡和关机时设备断电，拿起没反应。/ Lift to wake (after
  // Treader, off by default): only for the light-sleep lock; in deep sleep and power-off the device has no power.
  body.push({
    type: "toggle",
    text: t("抬起唤醒"),
    sub: pw.mode === "sleep" ? t("锁屏后拿起设备就亮屏，放着不动不会醒") : t("只在“锁屏时”选浅睡时有效"),
    value: !!pw.pickup,
    onChange() { os.power.set({ pickup: !pw.pickup }); draw(); },
  });
  ui.render({ title: t("自动休眠锁屏"), back: true, body });
}

// 关机睡眠（照 mossread 的两张卡）：电源菜单里的「关机」是彻底断电，还是先浅睡十分钟再深睡。
// Shutdown sleep, after mossread's two cards: whether "Power off" in the power menu cuts the host at once or
// light-sleeps for ten minutes first.
function powerSleepPage() {
  const pw = os.power.get();
  const body = [{ type: "section", text: t("选择电源菜单中“关机”的方式") }];
  const staged = !!pw.stagedShutdown;
  body.push({
    type: "row",
    text: t("彻底关机"),
    sub: t("完全断电，长按电源键开机"),
    card: true,
    check: !staged,
    onTap() { os.power.set({ stagedShutdown: false }); draw(); },
  });
  body.push({
    type: "row",
    text: t("先浅睡，10 分钟后深睡"),
    sub: t("锁屏画面保留；深睡后短按电源键开机"),
    card: true,
    check: staged,
    onTap() { os.power.set({ stagedShutdown: true }); draw(); },
  });
  body.push({ type: "text", text: t("浅睡时按键直接返回，深睡时会重新开机。") });
  body.push({ type: "text", text: t("锁屏样式同时适用于壁纸与阅读票根。") });
  ui.render({ title: t("关机睡眠"), back: true, body });
}

/* ---- 时间与时区（照 Treader）/ Time and zone (after Treader) ---- */

function pad2(n) { return (n < 10 ? "0" : "") + n; }

function timeSummary() {
  const tm = os.time.get();
  const z = tm.zones[tm.zone] || { name: "", offset: "" };
  const d = new Date(tm.now);
  return (tm.valid ? pad2(d.getHours()) + ":" + pad2(d.getMinutes()) : t("时间没设置")) + " · " + z.name + " " + z.offset +
    (tm.auto ? " · " + t("自动校时") : "");
}

function timePage() {
  const tm = os.time.get();
  const z = tm.zones[tm.zone] || { name: "", offset: "" };
  const d = new Date(tm.now);
  const shown = tm.valid
    ? d.getFullYear() + "-" + pad2(d.getMonth() + 1) + "-" + pad2(d.getDate()) + "  " + pad2(d.getHours()) + ":" + pad2(d.getMinutes())
    : t("未设置");
  const body = [];
  body.push({ type: "section", text: t("当前时间 · 北京时间") });
  body.push({ type: "row", text: shown });
  body.push({
    type: "row",
    text: t("通过 WiFi 对时"),
    value: t("立即同步 ›"),
    onTap() { note = os.time.sync() ? t("已对上时间") : t("没对上，检查网络再试"); draw(); },
  });
  body.push({
    type: "toggle",
    text: t("自动校时"),
    sub: t("联网时自动对时"),
    value: tm.auto,
    onChange() { os.time.set({ auto: !tm.auto }); draw(); },
  });
  body.push({ type: "row", text: t("时区"), value: z.name + " " + z.offset, chevron: true, onTap() { go("set_tz"); } });
  body.push({
    type: "row",
    text: t("手动设置时间"),
    value: tm.auto ? t("关掉自动校时后可调") : tm.valid ?
      d.getFullYear() + "-" + pad2(d.getMonth() + 1) + "-" + pad2(d.getDate()) + " " + pad2(d.getHours()) + ":" + pad2(d.getMinutes()) : t("没设置"),
    chevron: !tm.auto,
    onTap: tm.auto ? undefined : () => { tset = null; go("set_tset"); },
  });
  body.push({ type: "text", text: t("对时成功后由内部时钟持续走时，无需保持联网。") });
  body.push({ type: "text", text: t("长时间离线可能产生误差，建议定期重新对时。") });
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("日期与时间"), back: true, body });
}

function zonePage() {
  const tm = os.time.get();
  const body = tm.zones.map((z, i) => ({
    type: "row",
    text: z.name,
    value: z.offset + (i === tm.zone ? " · " + t("当前") : ""),
    onTap() { os.time.set({ zone: i }); go("set_time"); },
  }));
  ui.render({ title: t("时区"), back: true, body });
}

/* ---- DNS / DNS servers ---- */

// 照 mossread 的内置六项：第一项跟随路由器，其余是常见公共 DNS。/ mossread's six built-in entries: the first
// follows the router, the rest are common public resolvers.
const DNS_LIST = [
  { name: N_("跟随路由器 DNS"), main: "", backup: "" },
  { name: N_("公共 DNS 默认"), main: "223.5.5.5", backup: "119.29.29.29" },
  { name: N_("阿里公共 DNS"), main: "223.5.5.5", backup: "223.6.6.6" },
  { name: N_("腾讯公共 DNS"), main: "119.29.29.29", backup: "119.28.28.28" },
  { name: N_("114 公共 DNS"), main: "114.114.114.114", backup: "114.114.115.115" },
  { name: N_("谷歌公共 DNS"), main: "8.8.8.8", backup: "8.8.4.4" },
];

// 设置主页那一行显示现在选的是哪一项：认不出来就直接显示主 DNS 地址。
// The settings row shows which entry is picked; an unknown pair shows its main address.
function dnsValue() {
  const d = os.host.dns();
  for (let i = 0; i < DNS_LIST.length; i++)
    if (DNS_LIST[i].main === d.main && DNS_LIST[i].backup === d.backup) return t(DNS_LIST[i].name);
  return d.main || t("跟随路由器 DNS");
}

// 远程监看（照 mossread）：一个开关、二维码、服务地址与本次密钥。开关不存盘，重启就回到关闭；十分钟没人访问也会
// 自己关。地址和密钥都是空的时候说明网络还没连上，这里明说是网络的事，免得像坏了。
// Remote monitor (after mossread): a switch, a QR code, the service address and this session's token. The switch is not
// saved and a restart returns to off; ten idle minutes also turn it off. When the address and token are empty the
// network is not up yet, and this says so rather than looking broken.
function monitorPage() {
  const m = os.monitor.status();
  const body = [];
  body.push({
    type: "toggle",
    text: t("远程监看"),
    sub: t("在电脑或手机浏览器里看这块屏，也能点它"),
    value: m.on,
    onChange() { os.monitor.set(!m.on); note = ""; draw(); },
  });
  if (!m.on) {
    body.push({ type: "text", text: t("打开后显示访问地址；密钥只这一次开机有效，重启即关闭，十分钟无人访问也会关闭。") });
  } else if (!m.url) {
    body.push({ type: "section", text: t("网络未连接") });
    body.push({ type: "text", text: t("先在「连接与时间 → Wi-Fi」连上网络，再回到这里查看地址和二维码。") });
  } else {
    body.push({ type: "qr", value: m.url, size: 260 });
    body.push({ type: "text", text: m.base });
    body.push({ type: "text", text: t("本次密钥 {token}", { token: m.token }) });
    body.push({ type: "text", text: t("扫码打开，或在地址后加 #k=密钥；页面每秒刷新。") });
    body.push({ type: "text", text: t("密钥只这一次开机有效；重启即关闭，十分钟无人访问也会关闭。") });
  }
  if (note) body.push({ type: "text", text: note });
  ui.render({ title: t("远程监看"), back: true, body });
}

// 监看页每秒看一次状态：地址是联网后才有的，开着等地址时页面上得自己变出来。
// The monitor page checks every second: the address only appears once the network is up, so the page has to update by
// itself while waiting.
function monSignature() {
  const m = os.monitor.status();
  return JSON.stringify([m.on, m.url, m.token]);
}

function monWatch(on) {
  if (on && !monTimer) {
    monSig = monSignature();
    monTimer = setInterval(() => {
      const sig = monSignature();
      if (sig !== monSig) draw();
    }, 1000);
  } else if (!on && monTimer) {
    clearInterval(monTimer);
    monTimer = 0;
  }
}

function dnsPage() {
  const d = os.host.dns();
  const body = [{ type: "section", text: t("DNS 解析") }];
  DNS_LIST.forEach((e) => {
    const on = e.main === d.main && e.backup === d.backup;
    body.push({
      type: "row",
      text: t(e.name),
      sub: e.main ? e.main + (e.backup ? " / " + e.backup : "") : t("不修改 · 用路由器下发"),
      card: true,
      check: on,
      onTap() { os.host.setDns(e.main, e.backup); draw(); },
    });
  });
  body.push({ type: "text", text: t("选择后立即生效；切换运营商 DNS 遇问题时可回到跟随路由器。") });
  ui.render({ title: t("DNS 设置"), back: true, body });
}

// 手动设置时间：年月日时分五栏，每栏上下各一个加减（照 Treader）。/ Setting the time by hand: five columns for year,
// month, day, hour and minute, each with plus and minus (after Treader).
let tset = null;
const TSET_UNITS = [N_("年"), N_("月"), N_("日"), N_("时"), N_("分")];

function tsetPage() {
  if (!tset) {
    const tm = os.time.get();
    const d = tm.valid ? new Date(tm.now) : new Date(2026, 0, 1, 8, 0);
    tset = [d.getFullYear(), d.getMonth() + 1, d.getDate(), d.getHours(), d.getMinutes()];
  }
  const days = new Date(tset[0], tset[1], 0).getDate();
  if (tset[2] > days) tset[2] = days;
  const LIMITS = [[2025, 2099], [1, 12], [1, days], [0, 23], [0, 59]];
  const step = (k, by) => {
    const [lo, hi] = LIMITS[k];
    let v = tset[k] + by;
    if (v > hi) v = lo;
    if (v < lo) v = hi;
    tset[k] = v;
    draw();
  };
  const tm = os.time.get();
  const z = tm.zones[tm.zone] || { name: "", offset: "" };
  const body = [];
  body.push({ type: "stack", items: TSET_UNITS.map((u, k) => ({ type: "button", text: "+", onTap() { step(k, 1); } })) });
  body.push({
    type: "stack",
    items: TSET_UNITS.map((u, k) => ({ type: "button", text: (k === 0 ? tset[k] : pad2(tset[k])) + " " + t(u) })),
  });
  body.push({ type: "stack", items: TSET_UNITS.map((u, k) => ({ type: "button", text: "−", onTap() { step(k, -1); } })) });
  body.push({
    type: "button",
    text: t("保存"),
    primary: true,
    onTap() {
      note = os.time.setLocal(tset[0], tset[1], tset[2], tset[3], tset[4]) ? "" : t("没设上，换个时间再试");
      if (!note) go("set_time");
      else draw();
    },
  });
  if (note) body.push({ type: "text", text: note });
  body.push({ type: "text", text: t("按{zone}的本地时间填写，保存后立刻生效。", { zone: z.name + " " + z.offset }) });
  ui.render({ title: t("手动设置时间"), back: true, body });
}

// 关于：版本、字体、拼音词库，重启和关机。升级不在这里，它是设置里独立的一行。/ About: version, font, pinyin lexicon,
// restart and power off. Updating is not here; it is a row of its own in Settings.
function aboutPage() {
  const info = os.info();
  const body = [];
  if (info.device) body.push({ type: "row", text: t("设备"), value: info.device });
  body.push({ type: "row", text: t("版本"), value: info.version });
  body.push({ type: "row", text: t("字体"), value: info.font || t("内置") });
  body.push({ type: "row", text: t("拼音词库"), value: t("内置") });
  body.push({ type: "text", text: t("换 TF 卡或拷完应用后，关机或重启再开。") });
  body.push({
    type: "stack",
    items: [
      { type: "button", text: t("重启"), onTap() { os.restart(); } },
      { type: "button", text: t("关机"), onTap() { os.powerOff(); } },
    ],
  });
  ui.render({ title: t("关于 TreaderOS"), back: true, body });
}

/* ---- 固件更新 / Firmware updates ---- */

// 在线更新（OTA）：读清单、比版本、下到备用分区、校验通过才切过去；新版本起不来时下次开机会自动退回现在这版。网页刷机
// 留着应付没 Wi-Fi 和救砖。/ Online updates: read the manifest, compare versions, write the spare partition and switch
// only after verification; a build that fails to start rolls back on the next boot. The web flasher stays for the
// offline and recovery cases.
// 本仓库自己的网页刷机页（GitHub Pages 从 site/ 出）。/ This repository's own flasher page (Pages serves site/).
const FLASH_URL = "https://ismoss.github.io/mossopen/#flash";
let otaTimer = 0;           // 轮询安装进度 / Polls the install progress
let ota = null;             // 最近一次 os.firmware.status() / The last os.firmware.status()
let otaShownStep = -1;      // Progress step (5% each) already painted
let otaShownState = "";    // State already painted
let otaRate = 0;            // 下载速度（字节/秒）/ Download speed in bytes per second
let otaRateDone = -1, otaRateMs = 0;
let tf = null;              // 最近一次 os.firmware.tfCheck() / The last os.firmware.tfCheck()

// 卡上的升级包：只在进页和点按钮时看一次，不轮询（卡慢，每次都读头会卡住界面）。
// The package on the card: checked once on entry and on the button, never polled (the card is slow and reading the
// header every time would stall the page).
function tfRefresh() {
  try {
    tf = os.firmware.tfCheck();
  } catch (e) {
    tf = { ok: false, message: e.message };
  }
}

function otaStop() {
  if (otaTimer) clearInterval(otaTimer);
  otaTimer = 0;
}

// 装完、已是最新或失败就停表；正在读清单或下载时接着盯。/ Stop once installed, up to date or failed; keep watching
// while reading the manifest or downloading.
function otaPoll() {
  ota = os.firmware.status();
  if (ota.state === "running") {
    const nowMs = Date.now();
    if (otaRateDone >= 0 && nowMs > otaRateMs)
      otaRate = Math.max(0, Math.round(((ota.done || 0) - otaRateDone) * 1000 / (nowMs - otaRateMs)));
    otaRateDone = ota.done || 0;
    otaRateMs = nowMs;
  } else {
    otaRate = 0;
    otaRateDone = -1;
  }
  // E-ink flashes on a full-page repaint every second: redraw only when the state or the 5% step moves.
  if (page === "update" && (ota.state !== otaShownState || otaStep(ota) !== otaShownStep)) {
    otaShownState = ota.state;
    otaShownStep = otaStep(ota);
    draw();
  }
  if (ota.state !== "checking" && ota.state !== "running") otaStop();
}

// 只问清单，不动下载槽。/ Ask the manifest only; the update slot is untouched.
function otaCheck() {
  ota = null;
  try {
    os.firmware.check();
  } catch (e) {
    otaStop();
    ota = { state: "failed", error: e.message, done: 0, total: 0 };
    if (page === "update") draw();
    return;
  }
  otaStop();
  otaTimer = setInterval(otaPoll, 800);
  otaPoll();
}

// 装检查到的那一版：到这一步才开始下载。/ Install the version the check found; the download starts here.
function otaInstall() {
  ota = null;
  try {
    os.firmware.apply();
  } catch (e) {
    otaStop();
    ota = { state: "failed", error: e.message, done: 0, total: 0 };
    if (page === "update") draw();
    return;
  }
  otaStop();
  otaTimer = setInterval(otaPoll, 800);
  otaPoll();
}

// 进度按 MB 写，看得懂就够。/ Progress in MB; that is enough to read it.
// Progress step in percent, rounded down to 5% steps.
function otaStep(st) {
  if (!st || !st.total) return 0;
  return Math.floor(Math.min(100, Math.round((st.done / st.total) * 100)) / 5);
}

function megabytes(n) {
  return ((n || 0) / 1048576).toFixed(1);
}

// 装卡上那一包：先重查一次（卡可能刚换过），通过了才写备用槽；进度沿用 otaPoll 的轮询。
// Install the card's package: re-check first (the card may have changed), write the spare slot only when it passes;
// progress uses the same otaPoll.
function otaTfInstall() {
  tfRefresh();
  if (!tf || !tf.ok) {
    draw();
    return;
  }
  ota = null;
  try {
    os.firmware.tfInstall();
  } catch (e) {
    otaStop();
    ota = { state: "failed", error: e.message, done: 0, total: 0 };
    draw();
    return;
  }
  otaStop();
  otaTimer = setInterval(otaPoll, 800);
  otaPoll();
}

function updatePage() {
  const info = os.info();
  const st = ota || os.firmware.status();
  if (tf === null) tfRefresh();
  // 照 mossread 分段：当前版本 / 联网 OTA / TF 卡升级 / 手动刷机。分组行（group）连成整块圆角卡。
  // Three cards as in mossread: the running version, online updates, and the card upgrade. Group rows join into one
  // rounded card.
  const body = [
    { type: "section", text: t("当前版本") },
    { type: "row", group: true, text: info.version, sub: t("这台设备正在用的版本") },
  ];
  if (st.source === "backup") body.push({ type: "text", text: t("主清单没读到，这次用的是备用源。") });
  if (st.state === "checking") {
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "text", text: t("正在读更新清单…") });
  } else if (st.state === "available") {
    // 查到了新版本：先把版本和更新内容摆出来，点「开始更新」才下载。/ Found one: show the version and its notes
    // first; the download starts on 「开始更新」.
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "row", group: true, text: t("最新版本"), value: st.version || "" });
    body.push({ type: "section", text: t("本次更新") });
    body.push({ type: "text", text: st.notes || t("（没有写更新内容）") });
    body.push({ type: "button", text: t("开始更新"), primary: true, onTap: otaInstall });
    body.push({ type: "text", text: t("装好之前别关机。万一新版本起不来，下次开机会自动退回现在这版。") });
  } else if (st.state === "running") {
    const pct = st.total ? Math.min(100, Math.round((st.done / st.total) * 100)) : 0;
    body.push({ type: "section", text: t("联网 OTA") });
    // 进度条是定高的积木：百分比变了只有它和下面那行 MB 变，脏区落在进度条上，不会整屏重刷。
    // The progress bar has a fixed height: when the percentage moves only it and the MB line below change, so the
    // dirty area stays on the bar instead of repainting the whole screen.
    body.push({ type: "progress", text: t("正在下载新固件"), value: pct });
    body.push({ type: "text", text: "{done} / {total} MB".replace("{done}", megabytes(st.done)).replace("{total}", megabytes(st.total)) });
    if (otaRate > 0) body.push({ type: "text", text: t("下载速度 {rate} KB/s", { rate: Math.max(1, Math.round(otaRate / 1024)) }) });
    body.push({ type: "text", text: t("装好之前别关机。") });
    body.push({ type: "button", text: t("取消联网更新"), onTap() { os.firmware.abort(); draw(); } });
  } else if (st.state === "ready") {
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "row", group: true, text: t("已装好"), value: st.version || info.version });
    body.push({ type: "text", text: t("关机再开最稳：长按电源键约 1 秒开机。万一新版本起不来，下次开机会自动退回现在这版。") });
    body.push({
      type: "stack",
      items: [
        { type: "button", text: t("关机"), primary: true, onTap() { os.powerOff(); } },
        { type: "button", text: t("重启"), onTap() { os.restart(); } },
      ],
    });
  } else if (st.state === "upToDate") {
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "row", group: true, text: t("最新版本"), value: st.version || info.version });
    body.push({ type: "text", text: t("已经是最新。") });
    body.push({ type: "button", text: t("再查一次"), onTap: otaCheck });
  } else if (st.state === "failed") {
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "text", text: t("没装成：{error}", { error: st.error || t("原因不明") }) });
    body.push({ type: "button", text: t("重试"), primary: true, onTap: otaCheck });
  } else if (info.firmwareUpdates === false) {
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "text", text: t("此设备目前使用测试固件，尚未提供正式更新。请使用对应板型的测试安装包。") });
  } else {
    body.push({ type: "section", text: t("联网 OTA") });
    body.push({ type: "button", text: t("检查更新"), primary: true, onTap: otaCheck });
    body.push({ type: "text", text: t("连上 Wi-Fi 后先比版本。查到新的会先摆出更新内容，你点了才下到备用区，校验通过再切过去；不用连电脑。") });
  }
  // TF 卡升级：升级包放在 TF 卡根目录，点「检查」看包、点「安装」才写备用槽。
  // TF card upgrade: the package sits in the card root; 「检查」 reads it and 「安装」 writes the spare slot.
  body.push({ type: "section", text: t("TF 卡升级") });
  if (tf && tf.ok) {
    body.push({ type: "row", group: true, text: t("卡上的升级包"), value: tf.version || "", sub: t("{size} MB · {path}", { size: megabytes(tf.size), path: tf.path || "" }) });
    body.push({ type: "button", text: t("安装"), primary: true, onTap: otaTfInstall });
  } else {
    body.push({ type: "text", text: (tf && tf.message) || t("TF 卡根目录没有升级包") });
    body.push({ type: "button", text: t("检查"), onTap() { tfRefresh(); draw(); } });
  }
  body.push({ type: "section", text: t("手动刷机") });
  body.push({ type: "text", text: t("没 Wi-Fi，或者更新后起不来时，在电脑上打开下面的网页刷一次。") });
  body.push({ type: "qr", value: FLASH_URL, size: 260 });
  body.push({ type: "text", text: "ismoss.github.io/mossopen" });
  body.push({ type: "text", text: t("首次安装或修复，请通过官网完整刷机") });
  ui.render({ title: t("系统升级"), back: true, body });
}

/* ---- Wi-Fi ---- */

const SOURCE_NAMES = { own: N_("TreaderOS 保存"), config: N_("config.json 里写的"), treader: N_("Treader 的（只读）") };

function signal(rssi) {
  return rssi > -60 ? t("信号强") : rssi > -75 ? t("信号中") : t("信号弱");
}

async function scanNearby() {
  scanning = true;
  note = "";
  draw();
  try {
    nearby = await os.wifi.scan();
  } catch (e) {
    note = t("搜索失败：{error}", { error: e.message });
  }
  scanning = false;
  draw();
}

async function addNetwork(n) {
  let password = "";
  if (n.secure) {
    password = await ui.keyboard({ title: t("“{ssid}”的密码", { ssid: n.ssid }), placeholder: t("Wi-Fi 密码"), chinese: false });
    if (password === null) return draw();
  }
  note = os.wifi.save(n.ssid, password) ? t("已保存“{ssid}”，下次联网先试它", { ssid: n.ssid }) : t("没存上（卡写不进，或者密码太长）");
  draw();
}

// 「前往传输」照 mossread 进系统传文件页：手机把 .tpk 放进 Apps/.inbox、图片放进 pictures/，停了以后装包并让图片列表重扫。
// 收完留在 Wi-Fi 页；装的包留在 results 里，回桌面时照旧弹“刚才安装”。
// "Go to transfer" opens the system transfer page as mossread does: the phone drops .tpk packages into Apps/.inbox and
// pictures into pictures/; when it stops, packages install and the picture list rescans. It stays on the Wi-Fi page; the
// install results stay in `results`, so the "刚才安装" dialog still shows back on the home page.
async function wifiTransfer() {
  const r = await ui.transfer({
    title: t("Wi-Fi 传文件"),
    folders: [
      { path: "inbox:", label: t("应用包"), exts: [".tpk"] },
      { path: "pictures:", label: t("图片"), exts: [".jpg", ".jpeg", ".png"] },
    ],
  });
  if (r.count) {
    results = os.install();
    picCache = null;
    note = t("收到 {n} 个文件", { n: r.count });
  }
  draw();
}

// Wi-Fi 页照 mossread 的设置子页：没有卡片也没有图标，就是几行平铺的「名字 · 值」，行间一道内缩细线；先一段「当前网络 /
// 已保存网络」的行，再「连接或更改网络」「附近网络」「自动连接」，最后一行说明。「前往传输」照 mossread 进系统传文件页；
// 扫描列表单开一页（wifiNetPage），由「附近网络」那行进去。
// The Wi-Fi page follows mossread's settings sub-page: no cards and no icons, just flat "name · value" rows with an inset
// hairline between them — a current/saved network row, then 连接或更改网络, 附近网络 and 自动连接, then one note line.
// "Go to transfer" opens the system transfer page as mossread does; the scan list lives on its own page (wifiNetPage),
// reached from the 附近网络 row.
function wifiPage() {
  const known = os.wifi.known();
  const st = os.host.status();
  const live = !!(st.online && st.ssid);
  const saved = known.length ? known[0].ssid : "";
  const body = [];
  body.push({ type: "section", text: live ? t("当前网络") : t("已保存网络") });
  body.push({
    type: "row",
    flat: true,
    text: live ? st.ssid : saved || t("尚未配置"),
    value: live ? t("已连接") : saved ? t("未连接") : "",
    onTap() { if (!live && saved) { netPick = { ssid: saved, own: known[0].source === "own", first: true }; draw(); } },
  });
  body.push({ type: "row", flat: true, chevron: true, text: t("连接或更改网络"), value: t("前往传输"), onTap: wifiTransfer });
  body.push({ type: "row", flat: true, chevron: true, text: t("附近网络"), onTap() { go("wifi_net"); } });
  body.push({
    type: "row",
    flat: true,
    text: t("自动连接"),
    value: st.wifiAlways ? t("开启") : t("关闭"),
    onTap() {
      note = os.host.configure({ wifiAlways: !st.wifiAlways }) ? t("已保存") : t("写不进 TF 卡");
      draw();
    },
  });
  body.push({ type: "text", text: t("配网后可在日期与时间中对时；关闭后不再后台重连。") });
  if (note) body.push({ type: "text", text: note });
  const choose = netPick && {
    title: t("“{ssid}”", { ssid: netPick.ssid }),
    text: netPick.first ? t("已经排在最前，联网时先试它。") : t("优先使用：排到最前，下次联网先用它；正连着别的网络时会换过来。"),
    buttons: [
      { text: t("取消"), onTap() { netPick = null; draw(); } },
      ...(netPick.own ? [{ text: t("忘记"), onTap() { forgetting = netPick.ssid; netPick = null; draw(); } }] : []),
      ...(netPick.first ? [] : [{
        text: t("优先使用"),
        primary: true,
        onTap() {
          note = os.wifi.prefer(netPick.ssid) ? t("“{ssid}”排到最前了，下次联网先用它", { ssid: netPick.ssid }) : t("没改成（卡写不进）");
          netPick = null;
          draw();
        },
      }]),
    ],
  };
  ui.render({ title: "Wi-Fi", back: true, body, dialog: choose || forgetDialog() });
}

function forgetDialog() {
  if (!forgetting) return undefined;
  return {
    title: t("忘记“{name}”？", { name: forgetting }),
    text: t("从卡上的列表里删掉这个网络和它的密码。"),
    buttons: [
      { text: t("取消"), onTap() { forgetting = null; draw(); } },
      {
        text: t("忘记"),
        primary: true,
        onTap() { note = os.wifi.forget(forgetting) ? t("已忘记“{name}”", { name: forgetting }) : t("没删掉"); forgetting = null; draw(); },
      },
    ],
  };
}

function wifiNetPage() {
  // 进页自动扫一次并缓存；之后只有点右上角「重新扫描」才刷新。/ Scan once on entering and cache; after that only the
  // refresh action re-scans.
  if (!nearby && !scanning) { scanNearby(); return; }
  const known = os.wifi.known();
  const st = os.host.status();
  const body = [];
  // 点一个网络：优先使用（排到最前，下次联网先用它）或忘记（只有自己保存的能忘记）。/ Tapping a network: prefer it
  // (to the front, used first next time) or forget it (only our own can be forgotten).
  const pick = (k, i) => () => { netPick = { ssid: k.ssid, own: k.source === "own", first: i === 0 }; draw(); };
  // 连着的网络单独放最上面。/ The connected network goes on top by itself.
  const on = st.online ? known.findIndex((k) => k.ssid === st.ssid) : -1;
  if (on >= 0) {
    const k = known[on];
    body.push({ type: "section", text: t("已连接") });
    body.push({
      type: "row", icon: "wifi", text: k.ssid, sub: t(SOURCE_NAMES[k.source]) + (on === 0 ? " · " + t("最先试") : ""),
      chevron: true, onTap: pick(k, on),
    });
  }
  body.push({ type: "section", text: t("保存的网络（联网时按这个顺序试）") });
  if (!known.length) body.push({ type: "text", text: t("还没有保存的 Wi-Fi。点右上角的刷新图标搜索附近的网络，点一下输入密码。") });
  known.forEach((k, i) => {
    if (i === on) return;
    body.push({
      type: "row", icon: "wifi", text: k.ssid, sub: t(SOURCE_NAMES[k.source]), value: i === 0 ? t("最先试") : "",
      chevron: true, onTap: pick(k, i),
    });
  });
  if (note) body.push({ type: "text", text: note });
  body.push({ type: "section", text: scanning ? t("附近的网络 · 正在搜索…") : t("附近的网络") });
  if (!nearby && !scanning) body.push({ type: "text", text: t("点右上角的刷新图标搜索附近的网络。") });
  if (nearby) {
    if (!nearby.length) body.push({ type: "text", text: t("附近没有找到 Wi-Fi。") });
    for (const n of nearby) {
      const saved = known.some((k) => k.ssid === n.ssid);
      body.push({
        type: "row",
        icon: n.secure ? "lock" : "wifi",
        text: n.ssid,
        sub: signal(n.rssi) + " · " + (n.secure ? t("有密码") : t("开放")),
        value: saved ? t("已保存") : t("添加"),
        onTap() { addNetwork(n); },
      });
    }
  }
  const choose = netPick && {
    title: t("“{ssid}”", { ssid: netPick.ssid }),
    text: netPick.first ? t("已经排在最前，联网时先试它。") : t("优先使用：排到最前，下次联网先用它；正连着别的网络时会换过来。"),
    buttons: [
      { text: t("取消"), onTap() { netPick = null; draw(); } },
      ...(netPick.own ? [{ text: t("忘记"), onTap() { forgetting = netPick.ssid; netPick = null; draw(); } }] : []),
      ...(netPick.first ? [] : [{
        text: t("优先使用"),
        primary: true,
        onTap() {
          note = os.wifi.prefer(netPick.ssid) ? t("“{ssid}”排到最前了，下次联网先用它", { ssid: netPick.ssid }) : t("没改成（卡写不进）");
          netPick = null;
          draw();
        },
      }]),
    ],
  };
  const dialog = choose || forgetDialog();
  // 搜索在标题栏右边的刷新图标；正在搜时不放，避免连点。/ Scanning is the refresh icon at the right of the title
  // bar, left out while a scan runs so it cannot be tapped twice.
  const actions = scanning ? [] : [{ text: nearby ? t("重新扫描") : t("搜索"), icon: "refresh", onTap: scanNearby }];
  ui.render({ title: t("附近网络"), back: true, body, dialog, actions });
}

/* ---- 字体 / Font ---- */

// 设置里选的字体（没选过就当是现在用的）和现在用的；换了要重启才生效。/ The font picked in Settings (the one in use
// when none was ever picked) and the one in use; a change applies after a restart.
function fontChoice() {
  const f = os.display.font();
  return { want: f.picked || f.current, current: f.current };
}

function fontName(path) {
  return String(path).split("/").pop().replace(/\.ttf$/i, "");
}

// 选了“自动”、重启后会换字体时为真（“自动”存成空，fontChoice 看不出来）。/ True after picking Automatic when a
// restart will change the font (Automatic is saved as empty, which fontChoice cannot tell apart).
let fontAutoRestart = false;
let fontPageNo = 0;

function fontPage() {
  const f = fontChoice();
  const picked = os.display.font().picked;
  const list = os.display.fonts();
  // 自动：回到没选过，用 fonts 里排第一的，没有就用内置。/ Automatic: back to never picked, the first font in
  // fonts/, or the built-in one when there is none.
  const sz = os.display.scale();
  const fontRows = [
    { type: "row", text: t("思源黑体（内建）"), check: picked === "builtin", card: true, onTap() { pickFont("builtin"); } },
    ...list.map((x) => ({ type: "row", text: x.name, check: picked === x.path, card: true, onTap() { pickFont(x.path); } })),
  ];
  const per = 4;
  const pages = Math.max(1, Math.ceil(fontRows.length / per));
  if (fontPageNo >= pages) fontPageNo = 0;
  // 字号并入系统字体（mossread 同样这么做）：只有系统字号一档，正文大小在阅读页里调。
  // / Text size lives in the font page as in mossread: one system size step only; body size is set in the reader.
  const body = [
    { type: "row", text: t("系统字号"), value: sz + "%", sub: t("轻点切换，最大 200%"), card: true, onTap() { go("set_scale"); } },
    { type: "section", text: t("效果预览") },
    { type: "row", text: t("阅读，让时间慢下来"), sub: "Aa 123", card: true },
    { type: "section", text: t("选择字体") },
    { type: "row", text: t("自动（fonts 里排第一的）"), check: !picked, card: true, onTap() { pickFont(""); } },
  ];
  const first = fontPageNo * per;
  for (let i = first; i < Math.min(first + per, fontRows.length); i += 2) body.push({ type: "stack", items: fontRows.slice(i, i + 2) });
  if (pages > 1) body.push({ type: "row", text: t("{n} / {total} 页", { n: fontPageNo + 1, total: pages }), chevron: true, onTap() { fontPageNo = (fontPageNo + 1) % pages; draw(); } });
  if (!list.length) body.push({ type: "text", text: t("TF 卡的 fonts 文件夹里还没有字体。") });
  if (note) body.push({ type: "text", text: note });
  body.push({ type: "text", text: t("想用自己的字体：把 .ttf 文件放进 TF 卡的 fonts 文件夹，再回到这里选。") });
  if (f.want !== f.current || (!picked && fontAutoRestart)) {
    body.push({ type: "text", text: t("重启后换成新字体。") });
    body.push({ type: "button", text: t("现在重启"), primary: true, onTap() { os.restart(); } });
  }
  ui.render({ title: t("系统字体"), back: true, body });
}

// 系统字号：照 mossread 的 11 格页（100%..200%）。/ System font size: mossread's 11-cell page.
function systemSizePage() {
  const sz = os.display.scale();
  const levels = [100, 110, 120, 130, 140, 150, 160, 170, 180, 190, 200];
  const cell = (v) => ({ type: "row", text: v + "%", card: true, check: v === sz, onTap() { os.display.setScale(v); draw(); } });
  const body = [{ type: "section", text: t("界面文字大小") }];
  for (let i = 0; i < levels.length; i += 2) body.push({ type: "stack", items: levels.slice(i, i + 2).map(cell) });
  ui.render({ title: t("系统字号"), back: true, body });
}

function textDepthPage() {
  const v = os.display.textDepth();
  const body = [{ type: "section", text: t("调整系统界面的灰阶层次与清晰度") }].concat(
    DEPTH_NAMES.map((s, i) => ({ type: "row", text: t(s), value: (100 + i * 10) + "%", card: true, check: i === v, onTap() { os.display.setTextDepth(i); draw(); } })));
  ui.render({ title: t("系统对比度"), back: true, body });
}

function pickFont(path) {
  const ok = os.display.setFont(path);
  note = ok ? "" : t("没存上（字体不在了，或者卡写不进）");
  if (ok) {
    const first = os.display.fonts()[0];
    fontAutoRestart = !path && (first ? first.path : "builtin") !== os.display.font().current;
  }
  draw();
}

/* ---- 锁屏壁纸 / Lock wallpaper ---- */

const PIC = /\.(jpe?g|png)$/i;

// 卡上 pictures/ 里的图：根上的和下一层文件夹里的（应用存图各用一个文件夹）。/ Pictures in pictures/ on the card: at
// the top and one folder down (each app saves into its own folder).
// 进页面扫一次就记住，点格子、换淡化不再重扫；上传、删除后作废。/ Scanned once per page visit and kept, so taps and
// fade changes do not rescan; uploads and deletes drop it.
let picCache = null;
// 图多时先选文件夹：null 是文件夹列表（或图少时全部），"" 是直接放在 pictures 里的，其余是文件夹名。/ With many
// pictures a folder is picked first: null is the folder list (or everything when few), "" the ones directly in
// pictures, anything else a folder name.
let picFolder = null;
const PIC_FOLDERS_AT = 120;

function pictures() {
  if (!picCache) picCache = scanPictures();
  return picCache;
}

function picDir(name) {
  const i = name.lastIndexOf("/");
  return i < 0 ? "" : name.slice(0, i);
}

// 图少时整个网格；图多时没选文件夹就列文件夹（带张数），选了只建这个文件夹的格子，JS 里不会一次堆上千个格子。
// Few pictures: one grid. Many: without a folder picked, list the folders (with counts); with one, build cells for
// that folder only, so the JS heap never holds thousands of cells at once.
function pictureChoices(body, cell) {
  const list = pictures();
  if (list.length > PIC_FOLDERS_AT && picFolder === null) {
    const counts = new Map();
    for (const n of list) counts.set(picDir(n), (counts.get(picDir(n)) || 0) + 1);
    body.push({ type: "text", text: t("一共 {n} 张图，先选文件夹。", { n: list.length }) });
    for (const [dir, n] of [...counts].sort((a, b) => (a[0] === "" ? 1 : b[0] === "" ? -1 : a[0] < b[0] ? -1 : 1)))
      body.push({ type: "row", text: dir || t("其它"), value: t("{n} 张", { n }), chevron: true, onTap() { picFolder = dir; draw(); } });
    return;
  }
  const shown = picFolder === null ? list : list.filter((n) => picDir(n) === picFolder);
  body.push({ type: "grid", cells: shown.map(cell) });
}

function scanPictures() {
  const out = [];
  for (const e of fs.list("pictures:")) {
    if (e.dir) {
      for (const f of fs.list("pictures:" + e.name)) if (!f.dir && PIC.test(f.name)) out.push(e.name + "/" + f.name);
    } else if (PIC.test(e.name)) out.push(e.name);
  }
  return out.sort();
}

// 照 Treader 的壁纸页：上面是当前壁纸和“不用壁纸”，下面是卡上 pictures 里所有图的封面网格；点一张弹出
// 取消 / 删除 / 设为壁纸，删除要再点一次“确认删除”；底栏“手机上传”用系统传文件页把图传进 pictures。
// After Treader's wallpaper page: the current wallpaper and "不用壁纸" on top, then a cover grid of every picture in
// pictures/ on the card; a tap offers cancel / delete / set, a delete needs a second tap on "确认删除", and the dock's
// "手机上传" takes pictures into pictures/ through the system transfer page.
let delArm = false;   // 删除点过一次，等确认 / Delete tapped once, waiting for the confirm

async function uploadPictures() {
  const r = await ui.transfer({ title: t("手机上传壁纸"), folders: [{ path: "pictures:", label: t("图片"), exts: [".jpg", ".jpeg", ".png"] }] });
  note = r.count ? t("收到 {n} 张图，点一张设为壁纸", { n: r.count }) : "";
  picCache = null;
  draw();
}

function deletePicture(name) {
  const wasCurrent = name === os.wallpaper.get();
  if (!fs.remove("pictures:" + name)) note = t("删不掉（图不在了，或者卡写不进）");
  else if (wasCurrent) note = os.wallpaper.set("") ? t("已删除，锁屏改回 TreaderOS") : t("已删除");
  else note = t("已删除");
  // 删的是桌面背景：桌面改回白底。/ The desktop background was deleted: back to white.
  if (name === deskName()) os.wallpaper.setDesktop("");
  picCache = null;
  if (picFolder !== null && !pictures().some((n) => picDir(n) === picFolder)) picFolder = null;
}

function wallpaperPage() {
  const cur = os.wallpaper.get();
  const list = pictures();
  const body = [];
  body.push({
    type: "row",
    text: t("当前壁纸"),
    sub: cur ? cur.split("/").pop() : t("不用壁纸（锁屏显示 TreaderOS）"),
    pill: cur ? t("不用壁纸") : undefined,
    onTap() {
      if (!cur) return;
      note = os.wallpaper.set("") ? t("锁屏不用壁纸了") : t("写不进 TF 卡");
      draw();
    },
  });
  if (note) body.push({ type: "text", text: note });
  if (!list.length)
    body.push({ type: "text", text: t("卡上的 pictures 文件夹里还没有图。点下面“手机上传”用手机浏览器传上来；也可以在小红书、微博、X 看图时点“存图”，或者用电脑把 JPEG、PNG 拷进去。竖的、和屏幕一样大（684×1216）的图最合适。") });
  else
    pictureChoices(body, (name) => ({
      text: name.split("/").pop().replace(PIC, ""),
      badge: name === cur ? t("当前") : undefined,
      image: "pictures:" + name,
      onTap() { picking = name; delArm = false; draw(); },
    }));
  const dialog = picking && {
    title: picking.split("/").pop(),
    text: (picking === cur ? t("这是现在的锁屏壁纸。") : "") +
      (picking.includes("/") ? t("在 pictures/{folder} 里。", { folder: picking.slice(0, picking.lastIndexOf("/")) }) : t("在 pictures 里。")),
    buttons: [
      { text: t("取消"), onTap() { picking = null; delArm = false; draw(); } },
      {
        text: delArm ? t("确认删除") : t("删除"),
        primary: delArm,
        onTap() {
          if (!delArm) { delArm = true; draw(); return; }
          deletePicture(picking);
          picking = null;
          delArm = false;
          draw();
        },
      },
      {
        text: t("设为壁纸"),
        primary: !delArm,
        onTap() { note = os.wallpaper.set(picking) ? t("锁屏壁纸已换好") : t("没设上（图不在了，或者卡写不进）"); picking = null; delArm = false; draw(); },
      },
    ],
  };
  ui.render({ title: t("锁屏壁纸"), back: true, body, dialog, dock: [{ text: t("手机上传"), icon: "wifi", onTap: uploadPictures }] });
}

/* ---- 桌面背景（0.0.37 起）/ Desktop background (firmware 0.0.37+) ---- */

const FADE_NAMES = [N_("不淡化"), N_("淡一些"), N_("很淡")];

// 上面是当前背景和“不用背景”、淡化程度，下面是 pictures 里的图，点一张直接设上。/ The current background with "no
// background" and the fade on top, then the pictures; a tap sets one straight away.
function deskPage() {
  const d = os.wallpaper.desktop();
  const list = pictures();
  const body = [];
  body.push({
    type: "row",
    text: t("当前背景"),
    sub: d.name ? d.name.split("/").pop() : t("不用背景（白底）"),
    pill: d.name ? t("不用背景") : undefined,
    onTap() {
      if (!d.name) return;
      note = os.wallpaper.setDesktop("") ? t("桌面改回白底了") : t("写不进 TF 卡");
      draw();
    },
  });
  body.push({ type: "section", text: t("淡化") });
  body.push({
    type: "tabs",
    items: FADE_NAMES.map((s) => t(s)),
    value: d.fade,
    onChange(i) { os.wallpaper.setDesktop(undefined, i); draw(); },
  });
  body.push({ type: "text", text: t("背景只铺在桌面首页，状态栏和底栏留白；淡一些图标和名字更清楚。") });
  if (note) body.push({ type: "text", text: note });
  if (!list.length)
    body.push({ type: "text", text: t("卡上的 pictures 文件夹里还没有图。点下面“手机上传”用手机浏览器传上来；也可以在小红书、微博、X 看图时点“存图”，或者用电脑把 JPEG、PNG 拷进去。竖的、和屏幕一样大（684×1216）的图最合适。") });
  else
    pictureChoices(body, (name) => ({
      text: name.split("/").pop().replace(PIC, ""),
      badge: name === d.name ? t("当前") : undefined,
      image: "pictures:" + name,
      onTap() { note = setDesk(name) ? t("桌面背景已换好") : t("没设上（图不在了，或者卡写不进）"); draw(); },
    }));
  ui.render({ title: t("桌面背景"), back: true, body, dialog: clashDialog(), dock: [{ text: t("手机上传"), icon: "wifi", onTap: uploadPictures }] });
}

function draw() {
  // 离开蓝牙的两页就不再盯状态；离开搜索页就停止搜索。/ Leaving the two Bluetooth pages stops watching; leaving the
  // search page stops searching.
  if (os.bt) {
    btWatch(page === "set_bt" || page === "bt_scan" || page === "bt_dev");
    if (page !== "bt_scan" && os.bt.state().scanning) os.bt.scan(false);
  }
  if (os.monitor) monWatch(page === "set_monitor");
  if (page === "manage") managePage();
  else if (page === "settings") settingsPage();
  else if (page === "set_host") hostPage();
  else if (page === "set_lang") langPage();
  else if (page === "frontlight") frontlightPage();
  else if (page === "set_autolock") autoLockPage();
  else if (page === "set_powersleep") powerSleepPage();
  else if (page === "set_sound") soundPage();
  else if (page === "set_bt") btPage();
  else if (page === "bt_scan") btScanPage();
  else if (page === "bt_dev") btDevPage();
  else if (page === "set_about") aboutPage();
  else if (page === "set_signature") signaturePage();
  else if (page === "set_gesture") gesturePage();
  else if (page === "set_reader") readerSettingsPage();
  else if (page === "set_reading") readingHubPage();
  else if (page === "set_maint") maintPage();
  else if (page === "set_deskfunc") deskFuncPage();
  else if (page === "set_reader_keys") readerKeysPage();
  else if (page === "set_system_keys") systemKeysPage();
  else if (page === "set_profile") profilePage();
  else if (page === "set_name") namePage();
  else if (page === "set_avatar") avatarPage();
  else if (page === "set_lockpin") lockPinPage();
  else if (page === "set_mem") memPage();
else if (page === "set_repair") repairPage();
else if (page === "set_config") configBackupPage();
else if (page === "set_lockstyle") lockStylePage();
 else if (page === "set_shelfstyle") shelfStylePage();
 else if (page === "set_mainrefresh") mainRefreshPage();
else if (page === "set_boot") bootPage();
else if (page === "set_factory") factoryResetPage();
  else if (page === "set_time") timePage();
  else if (page === "set_tz") zonePage();
  else if (page === "set_dns") dnsPage();
  else if (page === "set_monitor") monitorPage();
  else if (page === "set_tset") tsetPage();
  else if (page === "wifi") wifiPage();
  else if (page === "wifi_net") wifiNetPage();
  else if (page === "update") updatePage();
  else if (page === "wallpaper") wallpaperPage();
  else if (page === "desk") deskPage();
  else if (page === "font") fontPage();
  else if (page === "set_scale") systemSizePage();
  else if (page === "set_depth") textDepthPage();
  else if (page === "order") orderPage();
  else if (page === "recents") recentsPage();
  else homePage();
}

app.onBack(() => {
  if (wiping) wiping = false;
  else if (confirming) confirming = null;
  else if (netPick) netPick = null;
  else if (forgetting) forgetting = null;
  else if (picking) { picking = null; delArm = false; }
  else if (clash) clash = "";
  else if ((page === "wallpaper" || page === "desk") && picFolder !== null) picFolder = null;
  else if (moving) moving = null;
  else if (pairing) stopPairing();
  else if (btForget) btForget = null;
  else if (btHostForget) btHostForget = null;
  else if ((page === "set_bt" || page === "bt_dev") && os.bt.state().learning) { btLearning = 0; os.bt.learn(0); }
  else if (page === "bt_scan" || page === "bt_dev") { page = "set_bt"; btPick = null; }
  else if (page === "wallpaper" || page === "desk" || page === "font" || page === "order" || page === "frontlight" || page === "update") page = "settings";
  else if (page === "wifi_net") page = "wifi";
  else if (page === "wifi") page = "settings";
  // 资料页下面两层退回资料页，其余设置子页回设置主页。/ The two pages under 个人资料 return there; other sub-pages
  // return to Settings.
  else if (page === "set_name" || page === "set_avatar") page = "set_profile";
  else if (page === "set_profile") page = "settings";
  else if (page === "set_tz" || page === "set_tset") page = "set_time";
  // 二级页的下一层回二级页，再往上回设置主页。/ A level below a hub returns to the hub, then to Settings.
  else if (page === "set_reader_keys" || page === "set_system_keys") page = "set_reader";
  else if (page === "set_gesture" || page === "set_reader") page = "set_reading";
  else if (page === "set_config" || page === "set_repair" || page === "set_boot" || page === "set_factory" || page === "set_mem") page = "set_maint";
  else if (page.startsWith("set_")) page = "settings";
  else if (page !== "home") page = "home";
  note = "";
  draw();
});

draw();
