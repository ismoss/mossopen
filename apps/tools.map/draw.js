// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 地图出图（只在宿主上跑）：经纬度和像素互换、取瓦片（按 OSM 瓦片使用规定：带应用标识、最多 2 路、缓存在宿主上）、
// 把 256 像素的瓦片放大 2 倍拼成一屏（墨水屏点距细，原尺寸的路名太小）、按墨水屏调灰度、画地点标记和比例尺。
// 不用浏览器，纯 JS，安卓宿主上也能跑。
// Map drawing (host only): converting between latitude / longitude and pixels, fetching tiles (following the OSM tile
// usage policy: an app identifier, at most two connections and a cache on the host), enlarging the 256-pixel tiles
// twice into one screen (the e-ink dots are fine and road names at the original size are too small), adjusting the
// gray for e-ink, and drawing place markers and a scale bar. No browser, plain JS, so it runs on the Android host too.

import { createHash } from "node:crypto";
import { pngGray } from "./png.js";

export const TILE = 256;      // 源瓦片边长 / Source tile side
export const ENLARGE = 2;     // 一个源像素画成几个屏幕像素 / Screen pixels per source pixel
export const ZMIN = 3, ZMAX = 18;
const SIDE = TILE * ENLARGE;  // 一块瓦片在屏上的边长 / A tile's side on screen
const EARTH = 40075016.686;   // 赤道周长（米）/ The equator's length (metres)
const MAXLAT = 85.05112878;

export const DEFAULT_TILES = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
export const UA = "TreaderOS-Map/0.1 (+https://github.com/ismoss/mossopen)";

/* ---- 坐标 / Coordinates ---- */

const worldSize = (z) => SIDE * 2 ** z;
const clampLat = (lat) => Math.max(-MAXLAT, Math.min(MAXLAT, lat));
// 经度绕回 -180～180。/ Longitude wrapped into -180..180.
export const wrapLon = (lon) => ((((lon + 180) % 360) + 360) % 360) - 180;

// 经纬度 → 第 z 级的世界像素（Web 墨卡托，屏幕像素）。/ Latitude / longitude → world pixels at zoom z (Web Mercator,
// screen pixels).
export function project(lat, lon, z) {
  const s = Math.sin((clampLat(lat) * Math.PI) / 180);
  const w = worldSize(z);
  return { x: ((lon + 180) / 360) * w, y: (0.5 - Math.log((1 + s) / (1 - s)) / (4 * Math.PI)) * w };
}

export function unproject(x, y, z) {
  const w = worldSize(z);
  const n = Math.PI - (2 * Math.PI * y) / w;
  return { lat: (180 / Math.PI) * Math.atan(Math.sinh(n)), lon: wrapLon((x / w) * 360 - 180) };
}

// 这一级这一纬度一个屏幕像素多少米。/ Metres per screen pixel at this zoom and latitude.
export const metresPerPx = (lat, z) => (EARTH * Math.cos((clampLat(lat) * Math.PI) / 180)) / worldSize(z);

// 把一个范围 [南, 北, 西, 东] 装进 W×H 的最大级别（留一点边）。/ The largest zoom that fits a box [south, north, west,
// east] into W×H (with a small margin).
export function fitZoom(box, W, H, zmax = 17) {
  const [s, n, w, e] = box.map(Number);
  if (![s, n, w, e].every(Number.isFinite)) return zmax;
  for (let z = zmax; z > ZMIN; z--) {
    const a = project(n, w, z), b = project(s, e, z);
    if (Math.abs(b.x - a.x) <= W * 0.8 && Math.abs(b.y - a.y) <= H * 0.8) return z;
  }
  return ZMIN;
}

/* ---- 灰度 / Gray ---- */

// OSM 标准样式靠颜色分地物，直接按亮度转灰度后：底色、白色小路、黄色主干道、粉色高速都在 210～245 之间，墨水屏上
// 糊成一片。这里按颜色分开处理：
// - 偏暖的浅色（各级道路的填充：粉、橙、黄）→ 纯白，路两边的描边颜色深，会被压黑，路就成了黑边白线；
// - 偏蓝（水面）→ 中灰；偏绿（公园、林地）→ 浅灰；
// - 其余不带颜色的（底色、居住区、建筑、字、铁路、边界）按 NEUTRAL 拉开：底色成白、建筑中灰、描边和字压黑。
// The OSM standard style tells features apart by colour; graying by brightness alone puts the background, white minor
// roads, yellow main roads and pink motorways all within 210-245, a blur on e-ink. Colours are handled apart here:
// - warm light colours (road fills: pink, orange, yellow) become pure white; the darker road casings go black, so roads
//   read as white lines with black edges;
// - blue (water) becomes mid gray; green (parks, woods) light gray;
// - everything else (background, residential areas, buildings, text, railways, borders) is stretched by NEUTRAL: the
//   background to white, buildings to mid gray, casings and text to black.
const NEUTRAL = (() => {
  const pts = [[0, 0], [110, 0], [160, 50], [190, 110], [205, 150], [215, 175], [226, 215], [234, 245], [255, 255]];
  const t = new Uint8Array(256);
  for (let v = 0; v < 256; v++) {
    let i = 1;
    while (pts[i][0] < v) i++;
    const [x0, y0] = pts[i - 1], [x1, y1] = pts[i];
    t[v] = Math.round(y0 + ((v - x0) * (y1 - y0)) / (x1 - x0 || 1));
  }
  return t;
})();

export function mapGray(r, g, b) {
  const l = (r * 299 + g * 587 + b * 114) / 1000;
  const hi = Math.max(r, g, b), lo = Math.min(r, g, b);
  if (hi - lo >= 24 && l >= 150) {
    if (b > r + 20 && b >= g - 10) return 150; // 水 / Water
    if (g > r + 12 && g > b + 12) return 215; // 绿地 / Green
    if (r >= b + 20) return 255; // 道路填充 / Road fills
  }
  return NEUTRAL[Math.max(0, Math.min(255, Math.round(l)))];
}

/* ---- 瓦片 / Tiles ---- */

// 瓦片放大好的样子（512×512 灰度）放内存里，最近用的留着。/ Enlarged tiles (512×512 gray) stay in memory, most
// recently used kept.
const MEM_TILES = 96;
const mem = new Map();
function memGet(k) {
  const v = mem.get(k);
  if (v) {
    mem.delete(k);
    mem.set(k, v);
  }
  return v;
}
function memPut(k, v) {
  mem.set(k, v);
  while (mem.size > MEM_TILES) mem.delete(mem.keys().next().value);
}

// 同时最多 2 个瓦片请求（OSM 规定）。/ At most two tile requests at once (the OSM rule).
let active = 0;
const waiting = [];
async function slot(fn) {
  if (active >= 2) await new Promise((r) => waiting.push(r));
  active++;
  try {
    return await fn();
  } finally {
    active--;
    const next = waiting.shift();
    if (next) next();
  }
}

// 宿主上的瓦片缓存：files/tiles/<来源>/<z>/<x>/<y>.png，加一个索引记取到的时间和大小，超过上限先删最旧的。
// The tile cache on the host: files/tiles/<source>/<z>/<x>/<y>.png with an index of fetch times and sizes; the oldest
// go first past the limit.
const INDEX = "tiles/index.json";
const MAX_AGE = 30 * 86400e3; // 30 天后重取（规定至少缓存 7 天）/ Refetched after 30 days (the rule asks for 7 or more)
let index = null;
let indexDirty = false;
let indexTimer = null;

async function loadIndex(ctx) {
  if (index) return index;
  try {
    index = JSON.parse((await ctx.files.read(INDEX)).toString("utf8"));
  } catch {
    index = {};
  }
  return index;
}

function saveIndexSoon(ctx) {
  indexDirty = true;
  if (indexTimer) return;
  indexTimer = setTimeout(async () => {
    indexTimer = null;
    if (!indexDirty) return;
    indexDirty = false;
    try {
      await ctx.files.write(INDEX, Buffer.from(JSON.stringify(index)));
    } catch (e) {
      ctx.warn("tile index: " + e.message);
    }
  }, 3000);
}

async function prune(ctx, limitMB) {
  const keys = Object.keys(index);
  let total = keys.reduce((a, k) => a + (index[k][1] || 0), 0);
  const limit = Math.max(20, Number(limitMB) || 300) * 1048576;
  if (total <= limit) return;
  keys.sort((a, b) => index[a][0] - index[b][0]);
  for (const k of keys) {
    if (total <= limit * 0.9) break;
    total -= index[k][1] || 0;
    delete index[k];
    await ctx.files.remove(k).catch(() => {});
  }
  saveIndexSoon(ctx);
}

export function tileSource(settings) {
  const tpl = String(settings?.tiles || "").trim();
  return /^https?:\/\/.+\{z\}.*\{x\}.*\{y\}/.test(tpl) ? tpl : DEFAULT_TILES;
}

const sourceId = (tpl) => createHash("sha1").update(tpl).digest("hex").slice(0, 8);

// 取一块瓦片的 PNG：先看宿主缓存，没有或太旧再下载。拿不到给 null。/ One tile's PNG: the host cache first, then a
// download when missing or stale. null when it cannot be had.
async function tilePng(ctx, tpl, z, x, y) {
  await loadIndex(ctx);
  const file = "tiles/" + sourceId(tpl) + "/" + z + "/" + x + "/" + y + ".png";
  const rec = index[file];
  if (rec && Date.now() - rec[0] < MAX_AGE) {
    try {
      return await ctx.files.read(file);
    } catch {
      delete index[file];
    }
  }
  const url = tpl.replace("{z}", z).replace("{x}", x).replace("{y}", y).replace("{s}", "abc"[(x + y) % 3]);
  try {
    const body = await slot(async () => {
      const r = await ctx.fetch(url, { headers: { "User-Agent": UA } });
      if (!r.ok) throw new Error("HTTP " + r.status);
      return Buffer.from(await r.arrayBuffer());
    });
    await ctx.files.write(file, body);
    index[file] = [Date.now(), body.length];
    saveIndexSoon(ctx);
    await prune(ctx, ctx.settings().cacheMB);
    return body;
  } catch (e) {
    ctx.warn("tile " + z + "/" + x + "/" + y + ": " + e.message);
    // 下不到时旧的也比没有强。/ An old copy beats nothing when the download fails.
    if (rec) return ctx.files.read(file).catch(() => null);
    return null;
  }
}

// 一块瓦片放大 2 倍（双线性）。/ One tile enlarged twice (bilinear).
function enlarge(src) {
  const out = new Uint8Array(SIDE * SIDE);
  for (let y = 0; y < SIDE; y++) {
    const fy = (y + 0.5) / ENLARGE - 0.5;
    const y0 = Math.max(0, Math.floor(fy)), y1 = Math.min(TILE - 1, y0 + 1), wy = Math.max(0, fy - y0);
    for (let x = 0; x < SIDE; x++) {
      const fx = (x + 0.5) / ENLARGE - 0.5;
      const x0 = Math.max(0, Math.floor(fx)), x1 = Math.min(TILE - 1, x0 + 1), wx = Math.max(0, fx - x0);
      const a = src[y0 * TILE + x0], b = src[y0 * TILE + x1], c = src[y1 * TILE + x0], d = src[y1 * TILE + x1];
      const v = (a * (1 - wx) + b * wx) * (1 - wy) + (c * (1 - wx) + d * wx) * wy;
      out[y * SIDE + x] = v + 0.5;
    }
  }
  return out;
}

async function tileGray(ctx, tpl, z, x, y) {
  const key = tpl + "|" + z + "/" + x + "/" + y;
  const hit = memGet(key);
  if (hit) return hit;
  const png = await tilePng(ctx, tpl, z, x, y);
  if (!png) return null;
  try {
    const g = pngGray(png, mapGray);
    if (g.width !== TILE || g.height !== TILE) throw new Error("tile is " + g.width + "x" + g.height);
    const big = enlarge(g.gray);
    memPut(key, big);
    return big;
  } catch (e) {
    ctx.warn("tile " + z + "/" + x + "/" + y + ": " + e.message);
    return null;
  }
}

/* ---- 标记 / Markers ---- */

function disc(img, W, H, cx, cy, r, v) {
  const r2 = r * r;
  for (let y = Math.max(0, Math.floor(cy - r)); y <= Math.min(H - 1, Math.ceil(cy + r)); y++) {
    for (let x = Math.max(0, Math.floor(cx - r)); x <= Math.min(W - 1, Math.ceil(cx + r)); x++) {
      const dx = x + 0.5 - cx, dy = y + 0.5 - cy;
      if (dx * dx + dy * dy <= r2) img[y * W + x] = v;
    }
  }
}

// 实心三角形（向下的尖）。/ A filled triangle (the pin's point).
function point(img, W, H, cx, top, bottom, half, v) {
  for (let y = Math.max(0, Math.floor(top)); y <= Math.min(H - 1, bottom); y++) {
    const w = half * (1 - (y - top) / (bottom - top));
    for (let x = Math.max(0, Math.round(cx - w)); x <= Math.min(W - 1, Math.round(cx + w)); x++) img[y * W + x] = v;
  }
}

// 选中的地点：黑色水滴形，白边，中间白点，尖对着那个位置。/ The chosen place: a black teardrop with a white edge and a
// white dot inside, its point on the spot.
export function drawPin(img, W, H, x, y) {
  const r = 22, cy = y - 44;
  disc(img, W, H, x, cy, r + 4, 255);
  point(img, W, H, x, cy, y + 4, r * 0.75 + 4, 255);
  disc(img, W, H, x, cy, r, 0);
  point(img, W, H, x, cy, y, r * 0.75, 0);
  disc(img, W, H, x, cy, 8, 255);
}

// 收藏的地点：小黑圆点加白圈。/ A favourite: a small black dot with a white ring.
export function drawDot(img, W, H, x, y) {
  disc(img, W, H, x, y, 13, 255);
  disc(img, W, H, x, y, 10, 0);
  disc(img, W, H, x, y, 4, 255);
}

// 比例尺：左下角一条黑杠（白底），长度是一个整数距离。返回 {m, px}。/ The scale bar: a black bar on white in the
// bottom-left corner, as long as a round distance. Returns {m, px}.
export function scaleBar(lat, z, W) {
  const mpp = metresPerPx(lat, z);
  const target = (W / 4) * mpp;
  const steps = [5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000, 500000, 1e6];
  let m = steps[0];
  for (const s of steps) if (s <= target) m = s;
  return { m, px: Math.round(m / mpp) };
}

function drawScale(img, W, H, bar) {
  const x0 = 16, y0 = H - 30, h = 8;
  for (let y = y0 - 6; y < y0 + h + 6; y++) for (let x = x0 - 6; x < x0 + bar.px + 6; x++) if (y >= 0 && y < H && x >= 0 && x < W) img[y * W + x] = 255;
  for (let y = y0; y < y0 + h; y++) for (let x = x0; x < x0 + bar.px; x++) if (x < W) img[y * W + x] = 0;
  // 两头的竖线。/ The end ticks.
  for (const tx of [x0, x0 + bar.px - 3]) for (let y = y0 - 6; y < y0 + h; y++) for (let x = tx; x < tx + 3; x++) if (x < W && y >= 0) img[y * W + x] = 0;
}

// 路线：白边粗黑线（压在地图上看得清），起点是白心黑圈。pts 是屏幕坐标。/ A route: a thick black line with a white
// edge (clear over the map); the start is a black ring with a white centre. pts are screen coordinates.
function stroke(img, W, H, pts, r, v) {
  for (let k = 1; k < pts.length; k++) {
    const a = pts[k - 1], b = pts[k];
    if (Math.max(a.x, b.x) < -r || Math.min(a.x, b.x) > W + r || Math.max(a.y, b.y) < -r || Math.min(a.y, b.y) > H + r) continue;
    const n = Math.max(1, Math.ceil(Math.hypot(b.x - a.x, b.y - a.y) / 2));
    for (let i = 0; i <= n; i++) disc(img, W, H, a.x + ((b.x - a.x) * i) / n, a.y + ((b.y - a.y) * i) / n, r, v);
  }
}

export function drawRoute(img, W, H, pts) {
  if (pts.length < 2) return;
  stroke(img, W, H, pts, 9, 255);
  stroke(img, W, H, pts, 5, 0);
  const s = pts[0];
  disc(img, W, H, s.x, s.y, 18, 255);
  disc(img, W, H, s.x, s.y, 14, 0);
  disc(img, W, H, s.x, s.y, 8, 255);
}

// 地图上画的按钮（系统底栏没有“减号”“定位”图标）：右下角一列“回到地点”、放大、缩小。移动地图靠点一下把那点挪到
// 中间，不另画箭头。设备按同样的位置认点击，离线保存的画面里也有，所以离线时也能用；用不了的画成灰色，没给的不画。
// 位置改了要同步改 app.js 里的 CTRL。
// Buttons drawn on the map (the system dock has no minus or locate icon): a column in the bottom-right corner with
// back-to-place, zoom in and zoom out. Moving is a tap that centres that spot, so there are no arrows. The device
// recognises taps at the same spots and offline screens carry them too, so they work offline; unusable ones are gray
// and ones not given are not drawn. Keep CTRL in app.js in step when they move.
export const CTRL = { size: 84, margin: 16, gap: 12 };
export function ctrlRects(W, H) {
  const { size, margin, gap } = CTRL;
  const x = W - margin - size;
  const zout = { x, y: H - margin - size, w: size, h: size };
  const zin = { x, y: zout.y - gap - size, w: size, h: size };
  const home = { x, y: zin.y - gap - size, w: size, h: size };
  return { home, zin, zout };
}

function fill(img, W, H, x, y, w, h, v) {
  for (let yy = Math.max(0, y); yy < Math.min(H, y + h); yy++) img.fill(v, yy * W + Math.max(0, x), yy * W + Math.min(W, x + w));
}

// 白底方框，边和图形用 ink。/ A white box with its edge and symbol in ink.
function box(img, W, H, r, ink) {
  fill(img, W, H, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 255);
  fill(img, W, H, r.x, r.y, r.w, r.h, ink);
  fill(img, W, H, r.x + 4, r.y + 4, r.w - 8, r.h - 8, 255);
}

function ring(img, W, H, cx, cy, r0, r1, v) {
  for (let y = Math.floor(cy - r1); y <= Math.ceil(cy + r1); y++) {
    for (let x = Math.floor(cx - r1); x <= Math.ceil(cx + r1); x++) {
      const d = Math.hypot(x + 0.5 - cx, y + 0.5 - cy);
      if (d >= r0 && d <= r1 && x >= 0 && x < W && y >= 0 && y < H) img[y * W + x] = v;
    }
  }
}

function drawCtrl(img, W, H, kind, r, on) {
  const ink = on ? 0 : 170;
  box(img, W, H, r, ink);
  const cx = r.x + (r.w >> 1), cy = r.y + (r.h >> 1), t = 4;
  if (kind === "zin" || kind === "zout") {
    fill(img, W, H, cx - 22, cy - t, 44, 2 * t, ink);
    if (kind === "zin") fill(img, W, H, cx - t, cy - 22, 2 * t, 44, ink);
  } else {
    // 准星：圆圈、四个短刺、中间实心点。/ A crosshair: ring, four ticks and a solid centre.
    ring(img, W, H, cx, cy, 14, 19, ink);
    disc(img, W, H, cx, cy, 6, ink);
    fill(img, W, H, cx - 2, cy - 28, 4, 9, ink);
    fill(img, W, H, cx - 2, cy + 19, 4, 9, ink);
    fill(img, W, H, cx - 28, cy - 2, 9, 4, ink);
    fill(img, W, H, cx + 19, cy - 2, 9, 4, ink);
  }
}

// ctrl：{home, zin, zout}，true 能用、false 灰色、不写不画。/ ctrl: {home, zin, zout}; true usable, false gray,
// missing not drawn.
export function drawCtrls(img, W, H, ctrl) {
  const r = ctrlRects(W, H);
  for (const k of Object.keys(r)) if (ctrl[k] !== undefined) drawCtrl(img, W, H, k, r[k], !!ctrl[k]);
}

/* ---- 一屏 / One screen ---- */

// 画以 (lat, lon) 为中心、z 级、W×H 的地图：瓦片、路线（route 是 [[lon, lat], ...]）、收藏点、选中点、比例尺，给了
// ctrl 再画地图上的按钮（见 drawCtrls）。返回 {gray, missing, scale}。
// Draw a W×H map centred on (lat, lon) at zoom z: tiles, the route (route is [[lon, lat], ...]), favourites, the
// chosen place, the scale bar and, with ctrl, the on-map buttons (see drawCtrls). Returns {gray, missing, scale}.
export async function renderMap(ctx, { lat, lon, z, W, H, pin, dots = [], ctrl = null, route = null }) {
  const tpl = tileSource(ctx.settings());
  const c = project(lat, lon, z);
  const x0 = Math.round(c.x - W / 2), y0 = Math.round(c.y - H / 2);
  const n = 2 ** z;
  const img = new Uint8Array(W * H).fill(255);
  const jobs = [];
  for (let ty = Math.floor(y0 / SIDE); ty <= Math.floor((y0 + H - 1) / SIDE); ty++) {
    for (let tx = Math.floor(x0 / SIDE); tx <= Math.floor((x0 + W - 1) / SIDE); tx++) {
      if (ty < 0 || ty >= n) continue;
      jobs.push({ tx, ty, get: tileGray(ctx, tpl, z, ((tx % n) + n) % n, ty) });
    }
  }
  let missing = 0;
  for (const j of jobs) {
    const t = await j.get;
    const ox = j.tx * SIDE - x0, oy = j.ty * SIDE - y0;
    const xa = Math.max(0, ox), xb = Math.min(W, ox + SIDE), ya = Math.max(0, oy), yb = Math.min(H, oy + SIDE);
    if (!t) {
      // 没取到的瓦片画浅灰斜线，看得出是缺的。/ A missing tile gets light gray stripes so the gap shows.
      missing++;
      for (let y = ya; y < yb; y++) for (let x = xa; x < xb; x++) img[y * W + x] = (x + y) % 24 < 3 ? 190 : 245;
      continue;
    }
    for (let y = ya; y < yb; y++) {
      const s = (y - oy) * SIDE + (xa - ox);
      img.set(t.subarray(s, s + (xb - xa)), y * W + xa);
    }
  }
  // 经度绕回时选离中心最近的那一份。/ Across the date line, use the copy nearest the centre.
  const at = (p) => {
    const q = project(p.lat, p.lon, z);
    const w = worldSize(z);
    let x = q.x - x0;
    while (x - W / 2 > w / 2) x -= w;
    while (W / 2 - x > w / 2) x += w;
    return { x: Math.round(x), y: Math.round(q.y - y0) };
  };
  // 路线在收藏点和大头针下面。/ The route goes under favourites and the pin.
  if (route && route.length > 1) {
    const first = at({ lat: route[0][1], lon: route[0][0] });
    const q0 = project(route[0][1], route[0][0], z);
    const shift = first.x - Math.round(q0.x - x0);
    drawRoute(img, W, H, route.map(([lo, la]) => {
      const q = project(la, lo, z);
      return { x: q.x - x0 + shift, y: q.y - y0 };
    }));
  }
  for (const d of dots) {
    const p = at(d);
    if (p.x > -20 && p.x < W + 20 && p.y > -20 && p.y < H + 20) drawDot(img, W, H, p.x, p.y);
  }
  if (pin) {
    const p = at(pin);
    if (p.x > -30 && p.x < W + 30 && p.y > -10 && p.y < H + 60) drawPin(img, W, H, p.x, p.y);
  }
  const scale = scaleBar(lat, z, W);
  drawScale(img, W, H, scale);
  if (ctrl) drawCtrls(img, W, H, ctrl);
  return { gray: img, missing, scale };
}
