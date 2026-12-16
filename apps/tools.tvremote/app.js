// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 中文：电视遥控。阅读器当蓝牙遥控器（os.bt.remote，要 bluetooth 权限）：打开就开始广播，在要遥控的设备的蓝牙设置里
// 配对；配对过的设备自己连回来，而且平时只让它们连。按键和 HK1box-AOSP 遥控 App 的蓝牙模式一样：方向键、数字按键盘键，
// 确定、返回、主页、菜单、音量、电源按消费类键。方向键是画布上的大圆盘（图集 assets/dial-*.png，由
// tools/gen_tvremote_dial.py 生成）：整块画布按点的角度分四瓣，靠近圆心是确定，没有缝；右下角圆外的“长按确定”
// 圆键按住确定约 1 秒（对方弹长按菜单）。点了只发键、不刷屏（画布是灰度局部刷新，每次几百毫秒，刷屏时下一下点按要排队，
// 连点就慢；刷屏还会让固件晚发“松开”，对方当成按住连发）。“设备”页列出配对过的设备（可忘记）和“配对新设备”；
// 固件没有这些接口时不显示这一页。老固件没有 os.bt.remote，只显示说明。
// English: TV remote. The reader acts as a Bluetooth remote (os.bt.remote, needs the bluetooth permission): opening
// the app starts advertising, and the device to control pairs it in its Bluetooth settings; paired devices reconnect
// by themselves and are the only ones allowed to connect. Keys match the HK1box-AOSP remote app's Bluetooth mode:
// arrows and digits as keyboard keys; OK, back, home, menu, volume and power as consumer keys. The arrows are a big
// disc on a canvas (sheets assets/dial-*.png, made by tools/gen_tvremote_dial.py): the whole canvas splits into four
// petals by the angle of the tap, near the middle is OK, with no gaps; the round "长按确定" key in the bottom-right corner outside
// the circle holds OK for about a second (the other side's long-press menu). A tap only sends the key and draws nothing (the
// canvas refreshes in gray, a few hundred ms each, and taps wait during a refresh, so quick taps would lag; a refresh
// also delays the firmware's release so the other side sees a held key that repeats). The Devices tab lists
// paired devices (to forget) and "pair a new device"; it is hidden on firmware without those calls. Older firmware has
// no os.bt.remote and gets an explanation only.

// 多语言：界面文字照旧写中文，用 t() 包起来，按系统语言查 i18n/（固件 0.0.28 起有 os.t；老固件原样显示中文）。
// Multilingual: UI text stays in Chinese wrapped in t(), looked up in i18n/ by the system language (os.t from
// firmware 0.0.28; older firmware shows the Chinese as is).
const t = (s, a) => (os.t ? os.t(s, a) : a ? s.replace(/\{(\w+)\}/g, (m, k) => (a[k] === undefined ? m : String(a[k]))) : s);
const N_ = (s) => s;

const REMOTE = os.bt && os.bt.remote;
const HOSTS = !!(REMOTE && os.bt.remote.hosts && os.bt.remote.pairNew);
let tab = 0;          // 0 方向键，1 数字键，2 设备 / 0 arrows, 1 digits, 2 devices
let note = "";        // 上一次按键没发出去的说明 / Why the last key did not go out
let sig = "";         // 上次画的状态 / The state last drawn
let forgetting = null; // 等确认要忘记的设备 / The device waiting for forget confirmation

// 圆盘有三种边长，按显示大小挑，三档都和按钮排在一页里。每种样子用图集里的哪些块（从左到右、从上到下）由
// tools/gen_tvremote_dial.py 写在下面两行标记之间，别手改。/ The disc comes in three sides picked by display size so
// every size fits on one page with the buttons. The sheet tiles of each look (left to right, top to bottom) are written
// between the two marker lines below by tools/gen_tvremote_dial.py; do not edit by hand.
// <dial-tables>
const DIALS = {
  560: { cell: 56, per: 5, tiles: [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24],
    key: { r: 53, m: 2, per: 1, tiles: [25] } },
  504: { cell: 42, per: 6, tiles: [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 10, 25, 26, 7, 27, 28, 29, 30, 31, 32, 33],
    key: { r: 57, m: 2, per: 2, tiles: [34, 35, 36, 37] } },
  448: { cell: 56, per: 4, tiles: [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
    key: { r: 62, m: 2, per: 2, tiles: [-1, 16, 17, 18] } },
};
// </dial-tables>
const OK_HIT = 96 / 560;   // 离圆心这么近算确定（按边长比例，比画出来的圆大一圈）/ Within this of the middle is OK (a
                           // share of the side, a ring wider than the drawn circle)

// 按显示大小挑圆盘边长；读不到时当 100%。/ The disc side for the display size; 100% when it cannot be read.
function discSide() {
  let pct = 100;
  try {
    if (os.display && os.display.scale) pct = os.display.scale();
  } catch (e) {}
  return pct >= 175 ? 448 : pct >= 130 ? 504 : 560;
}

// 广播名：设备名加“遥控”，放不下（24 字节）就用通用的。/ The advertised name: the device name plus 遥控, or a generic
// one when it does not fit in 24 bytes.
function remoteName() {
  const device = (os.info().device || "").trim();
  const name = device ? t("{device} 遥控", { device }) : "";
  const bytes = unescape(encodeURIComponent(name)).length;
  return name && bytes <= 24 ? name : t("TreaderOS 遥控");
}

function state() {
  return REMOTE ? os.bt.remote.state() : null;
}

function hosts() {
  return HOSTS ? os.bt.remote.hosts() : [];
}

// 画面签名：配对新设备的倒计时按 10 秒一档，免得每秒都刷屏。/ The screen signature: the pairing countdown in
// 10-second steps so the screen does not refresh every second.
function signature() {
  const s = state();
  if (!s) return "";
  const left = s.pairLeft ? Math.ceil(s.pairLeft / 10) : 0;
  return JSON.stringify(Object.assign({}, s, { pairLeft: left })) + JSON.stringify(hosts());
}

// 长按确定：按住约 1 秒再松开，对方当成长按（比如弹出长按菜单）。老固件没有 press / release 就不显示。
// Long OK: hold about a second, then release, which the other side takes as a long press (a long-press menu, say).
// Hidden on firmware without press / release.
const LONG = !!(REMOTE && os.bt.remote.press && os.bt.remote.release);
const LONG_MS = 1000;
let longTimer = 0;    // 长按确定松开的定时器 / The timer that ends a long OK

function letGo() {
  if (!longTimer) return;
  clearTimeout(longTimer);
  longTimer = 0;
  os.bt.remote.release("ok");
}

function longOk() {
  letGo();
  const ok = os.bt.remote.press("ok");
  if (ok) longTimer = setTimeout(letGo, LONG_MS);
  showNote(ok);
}

function send(key) {
  letGo();
  showNote(os.bt.remote.key(key));
}

function showNote(ok) {
  const was = note;
  note = ok ? "" : t("没发出去：还没连上");
  // 发出去了就不重画（墨水屏少刷）；状态变了才画。/ A key that went out draws nothing (less e-ink refresh); only a
  // change of state redraws.
  if (note !== was) draw();
}

// 画布占满一行宽（屏宽减两边各 32 像素页边距），圆盘居中，两边的空白也能点。/ The canvas takes the full row width
// (the screen width less the 32 px side margins), the disc centred, and the space beside it is tappable too.
function canvasWidth(side) {
  const caps = ui.frameCaps ? ui.frameCaps() : null;
  const w = caps && caps.maxWidth ? caps.maxWidth - 64 : 620;
  return Math.max(side, w);
}

// 右下角圆外的“长按确定”圆键：图块贴画布右下角，圆心、半径按生成器写的表算。/ The round "long OK" key in the
// bottom-right corner outside the disc: tiles against the canvas corner, centre and radius from the generated table.
function longKey(side, width) {
  const k = DIALS[side].key, r = k.r;
  return { cx: width - k.m - r, cy: side - k.m - r, r, ts: Math.round(r * 0.56) };
}

// 点在圆盘画布上的哪里：右下角的圆键是长按确定；离圆心近是确定，否则看角度落在哪一瓣。/ Where a tap on the disc canvas
// lands: the bottom-right round key is a long OK; near the middle is OK, otherwise the petal its angle falls in.
function dialKey(x, y, side, width) {
  const b = longKey(side, width), kx = x - b.cx, ky = y - b.cy, kr = b.r + Math.round(side * 0.02);
  if (LONG && kx * kx + ky * ky <= kr * kr) return "longok";
  const dx = x - width / 2, dy = y - side / 2, ok = OK_HIT * side;
  if (dx * dx + dy * dy <= ok * ok) return "ok";
  if (Math.abs(dy) >= Math.abs(dx)) return dy < 0 ? "up" : "down";
  return dx > 0 ? "right" : "left";
}

// 画布上一行字的大致宽度，好居中：汉字、假名、韩文按一个字号宽，其余按半个多一点。/ The rough width of a line of
// canvas text, for centring: CJK and kana / hangul count one font size each, the rest a little over half.
function textW(s, size) {
  let w = 0;
  for (let i = 0; i < s.length; i++) w += s.charCodeAt(i) >= 0x2e80 ? 1 : 0.55;
  return Math.round(w * size);
}

function dial() {
  const side = discSide();
  const width = canvasWidth(side);
  const ox = Math.floor((width - side) / 2);
  const d = DIALS[side], step = d.cell * 2;
  const ops = d.tiles.map((tile, i) => ({ tile, px: ox + (i % d.per) * step, py: Math.floor(i / d.per) * step }));
  const size = Math.round(side / 12);
  const okText = t("确定");
  ops.push({ text: okText, px: ox + side / 2 - textW(okText, size) / 2, py: Math.round(side / 2 - size * 0.68), size, gray: 15 });
  if (LONG) {
    const k = d.key, kstep = k.per * step, b = longKey(side, width);
    k.tiles.forEach((tile, i) => {
      if (tile >= 0) ops.push({ tile, px: width - kstep + (i % k.per) * step, py: side - kstep + Math.floor(i / k.per) * step });
    });
    // 两行字：“长按”“确定”。/ Two lines: 长按 and 确定.
    const lh = Math.round(b.ts * 1.15), ty = Math.round(b.cy - b.ts * 0.68);
    const hold = t("长按"), ok = t("确定");
    ops.push({ text: hold, px: b.cx - textW(hold, b.ts) / 2, py: ty - Math.round(lh / 2), size: b.ts, gray: 0 });
    ops.push({ text: ok, px: b.cx - textW(ok, b.ts) / 2, py: ty + Math.round(lh / 2), size: b.ts, gray: 0 });
  }
  return {
    type: "canvas",
    width,
    height: side,
    sheet: "app:assets/dial-" + side + ".png",
    cell: d.cell,
    scale: 2,
    ops,
    onTap(x, y) {
      const key = dialKey(x, y, side, width);
      if (key === "longok") longOk();
      else send(key);
    },
  };
}

const btn = (text, key, primary) => ({ type: "button", text, primary: !!primary, onTap() { send(key); } });
const row = (...items) => ({ type: "stack", items });

function connectedName(list) {
  const h = list.find((x) => x.connected);
  return h ? h.name || h.addr : "";
}

function statusLine(s, list) {
  if (s.passkey) return t("配对码 {code}：在对方设备上核对", { code: String(s.passkey).padStart(6, "0") });
  if (s.ready) {
    const who = connectedName(list);
    return who ? t("已连上“{who}”，可以按了", { who }) : t("已连上，可以按了");
  }
  if (s.connected) return t("已连上，等对方准备好…");
  const how = t("在要遥控的设备的蓝牙设置里添加遥控器（或蓝牙设备），选“{name}”。", { name: remoteName() });
  if (s.pairLeft) return t("等新设备来配对（还剩约 {n} 秒）。{how}", { n: Math.ceil(s.pairLeft / 10) * 10, how });
  if (s.advertising) return list.length ? t("等配对过的设备连上来…") : t("等设备来配对。{how}配对过的设备会自己连上。", { how });
  return t("正在准备蓝牙…");
}

function devicesTab(body, s, list) {
  body.push({ type: "section", text: t("配对过的设备") });
  if (!list.length) body.push({ type: "text", text: t("还没有。") });
  for (const h of list) {
    body.push({
      type: "row",
      text: h.name || h.addr,
      sub: h.name ? h.addr : "",
      value: h.connected ? t("已连接") : "",
      onTap() { forgetting = h; draw(); },
    });
  }
  body.push({ type: "text", text: t("配对过设备以后，只有这些设备能连上来。要换一台：点“配对新设备”，会先断开现在连着的，接下来一分钟里新设备可以来配对。") });
  body.push({
    type: "button",
    text: s.pairLeft ? t("正在等新设备…") : t("配对新设备"),
    primary: !s.pairLeft,
    onTap() {
      if (!s.pairLeft) os.bt.remote.pairNew();
      draw();
    },
  });
}

function forgetDialog() {
  if (!forgetting) return null;
  const h = forgetting;
  const label = h.name || h.addr;
  return {
    title: t("忘记“{name}”？", { name: label }),
    text: t("删掉它的配对；以后要遥控它得重新配对。"),
    buttons: [
      { text: t("取消"), onTap() { forgetting = null; draw(); } },
      {
        text: t("忘记"),
        primary: true,
        onTap() {
          note = os.bt.remote.forget(h.addr) ? "" : t("没删掉");
          forgetting = null;
          draw();
        },
      },
    ],
  };
}

function draw() {
  const s = state();
  sig = signature();
  const body = [];
  if (!s) {
    body.push({ type: "text", text: t("这台设备的固件还不能当蓝牙遥控器，请先更新固件。") });
    return ui.render({ title: t("电视遥控"), body });
  }
  if (!s.supported) {
    body.push({ type: "text", text: t("这台设备没有蓝牙，当不了遥控器。") });
    return ui.render({ title: t("电视遥控"), body });
  }
  if (!s.on) {
    body.push({ type: "text", text: t("蓝牙没开。到桌面的“设置 › 连接与时间 › 蓝牙翻页器”里打开“使用蓝牙”，再回来。") });
    return ui.render({ title: t("电视遥控"), body });
  }
  const list = hosts();
  body.push({ type: "text", text: statusLine(s, list) });
  if (s.error) body.push({ type: "text", text: s.error });
  if (note) body.push({ type: "text", text: note });
  const tabs = HOSTS ? [t("方向键"), t("数字键"), t("设备")] : [t("方向键"), t("数字键")];
  if (tab >= tabs.length) tab = 0;
  body.push({ type: "tabs", items: tabs, value: tab, onChange(i) { tab = i; draw(); } });
  if (tab === 1) body.push(row(btn(t("电源"), "power"), btn(t("静音"), "mute")));
  if (tab === 0) {
    // 两排各四个，和圆盘一屏放得下。/ Two rows of four fit on one screen with the disc.
    body.push(row(btn(t("电源"), "power"), btn(t("静音"), "mute"), btn(t("音量 −"), "voldown"), btn(t("音量 +"), "volup")));
    body.push(dial());
    body.push(row(btn(t("返回"), "back"), btn(t("主页"), "home"), btn(t("菜单"), "menu"), btn(t("播放"), "playpause")));
  } else if (tab === 1) {
    body.push(row(btn("1", "1"), btn("2", "2"), btn("3", "3")));
    body.push(row(btn("4", "4"), btn("5", "5"), btn("6", "6")));
    body.push(row(btn("7", "7"), btn("8", "8"), btn("9", "9")));
    body.push(row(btn(t("返回"), "back"), btn("0", "0"), btn(t("确定"), "ok", true)));
  } else {
    devicesTab(body, s, list);
  }
  ui.render({ title: t("电视遥控"), body, dialog: forgetDialog() });
}

// 返回键先关掉确认框。/ Back closes the confirmation first.
app.onBack(() => {
  if (!forgetting) return app.exit();
  forgetting = null;
  draw();
});

// 打开就开始当遥控器（应用退出时系统会停）。/ Start acting as a remote on open (the system stops it on exit).
if (REMOTE) {
  const s = state();
  if (s.supported && s.on && !s.active) os.bt.remote.start(remoteName());
  // 每秒看一次状态，变了才重画；蓝牙后来才打开也会接着开始。/ Check the state every second and redraw only on a
  // change; if Bluetooth is switched on later, start then.
  setInterval(() => {
    const now = state();
    if (now.supported && now.on && !now.active) os.bt.remote.start(remoteName());
    if (signature() !== sig) draw();
  }, 1000);
}
draw();
