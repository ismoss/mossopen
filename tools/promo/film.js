// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 中文：宣传片的分镜（约 3 分钟）。每个场景是 draw(ctx, 场内秒数)；场景之间用一页纸翻过去转场。设备屏幕用
// tools/render 画出来的真实页面（先跑 tools/render/run.sh）。
// English: The promo storyboard (about three minutes). Each scene is draw(ctx, seconds into the scene); scenes change
// with a sheet folding over. Device screens are real pages drawn by tools/render (run tools/render/run.sh first).
"use strict";

/* ---- 开场 / Opening (0–15) ---- */
const HX = 1370, HY = 545, HALO_R = 240 * K;
const AREA = { x: HX - 240 * K, y: HY - 270 * K };
const PICO_END = { x: AREA.x + 480 * K - 0.02 * 480 * K - PICO.w / 2, y: AREA.y + 10 * K + PICO.h / 2, a: 7 };
const MET_END = { x: AREA.x + 0.02 * 480 * K + MET.w / 2, y: AREA.y + 64 * K + MET.h / 2, a: -5 };
const SHEET = { w: 720, h: 660, x: HX, y: HY + 20 };

// 光圈：折成 16 瓣的圆纸。/ The halo: a round sheet folded into 16 petals.
function halo(ctx, x, y, R, p, spin = 0) {
  if (p <= 0) return;
  const r = R * back(p), n = 16;
  ctx.save(); ctx.translate(x, y); ctx.rotate((1 - out(p)) * -0.6 + spin);
  for (let i = 0; i < n; i++) {
    ctx.beginPath(); ctx.moveTo(0, 0); ctx.arc(0, 0, r, (i / n) * Math.PI * 2, ((i + 1) / n) * Math.PI * 2); ctx.closePath();
    ctx.fillStyle = i % 2 ? C.halo : C.halo2; ctx.fill();
  }
  ctx.restore();
}

// 片中只用通用图形，不用任何平台的标志。/ Generic shapes only, no platform marks.
const OPEN_ICONS = ["book", "comic", "download", "picture", "bubble", "quote", "scroll", "heart", "check"];
function sceneOpening(ctx, t) {
  halo(ctx, HX, HY, HALO_R, seg(t, 0.15, 1.45));
  const land = out(seg(t, 0.7, 1.9)), crease = seg(t, 1.9, 2.6), split = inOut(seg(t, 2.6, 3.2));
  const flip = inOut(seg(t, 3.2, 4.3)), morph = inOut(seg(t, 4.2, 6.4));
  const float = t > 6.4 ? Math.sin((t - 6.4) * Math.PI * 2 / 5) : 0;
  if (land > 0) {
    const half = SHEET.w / 2, yOff = (1 - land) * -80, rotIn = (1 - land) * -5;
    ctx.save(); ctx.globalAlpha = clamp(land * 2);
    if (split <= 0) {
      card(ctx, { x: SHEET.x, y: SHEET.y + yOff, w: SHEET.w, h: SHEET.h, a: rotIn, r: 2, lift: 0.3 * (1 - land) });
      if (crease > 0) {
        ctx.save(); ctx.translate(SHEET.x, SHEET.y + yOff); ctx.setLineDash([10, 9]); ctx.lineWidth = 2; ctx.strokeStyle = "rgba(113,132,91,0.8)";
        ctx.beginPath(); ctx.moveTo(0, -SHEET.h / 2 + 18); ctx.lineTo(0, -SHEET.h / 2 + 18 + (SHEET.h - 36) * out(crease)); ctx.stroke(); ctx.restore();
      }
    } else {
      const L = { x: lerp(SHEET.x - half / 2 - split * 24, MET_END.x, morph), y: lerp(SHEET.y + yOff, MET_END.y, morph) + float * 4 };
      const R = { x: lerp(SHEET.x + half / 2 + split * 24, PICO_END.x, morph), y: lerp(SHEET.y + yOff, PICO_END.y, morph) - float * 4 };
      const detail = seg(t, 5.9, 6.4);
      // 纸飞机落进 Pico 后黑闪一次，换成社交动态。/ After the plane lands in the Pico, one black flash to the feed.
      device(ctx, t, {
        kind: "pico", x: R.x, y: R.y, a: lerp(rotIn, PICO_END.a, morph), w: lerp(half, PICO.w, morph), h: lerp(SHEET.h, PICO.h, morph),
        r: lerp(2, PICO.r, morph), sx: Math.cos(Math.PI * flip), lift: Math.sin(Math.PI * flip) * 0.8, detail,
        screen: { unfold: seg(t, 6.9, 7.8), ...pages(t, [{ img: "app_promo_home" }, { at: 10.0, img: "app_promo_feed" }]) },
      });
      device(ctx, t, {
        kind: "metalio", x: L.x, y: L.y, a: lerp(rotIn, MET_END.a, morph), w: lerp(half, MET.w, morph), h: lerp(SHEET.h, MET.h, morph),
        r: lerp(2, MET.r, morph), detail, keys: seg(t, 5.9, 6.6), pop: back(seg(t, 5.7, 6.3)), screen: { unfold: seg(t, 6.5, 7.4), img: "app_promo_reader" },
      });
    }
    ctx.restore();
  }
  flyPlane(ctx, [[-120, 300], [560, 40], [1180, 120], [PICO_END.x, PICO_END.y - 40]], seg(t, 7.9, 10.05), 1.25, 0.35);
  // 标题。/ The title.
  const X = 150;
  eyebrow(ctx, "OPEN SOURCE · E-INK · ESP32-S3 / S31", X, 325, seg(t, 8.9, 9.8));
  ctx.save(); ctx.letterSpacing = "-9px";
  const font = `500 158px ${SERIF}`;
  strip(ctx, "A quieter", X - 6, 480, font, C.ink, seg(t, 9.4, 10.3));
  ctx.font = font;
  const kw = ctx.measureText("kind of ").width;
  strip(ctx, "kind of ", X - 6, 628, font, C.ink, seg(t, 9.9, 10.8));
  strip(ctx, "OS.", X - 6 + kw, 628, font, C.olive, seg(t, 10.4, 11.3));
  ctx.restore();
  const c = seg(t, 11.3, 12.1);
  if (c > 0) {
    ctx.save(); ctx.globalAlpha = c; ctx.translate(0, 16 * (1 - out(c))); ctx.font = `30px ${SANS}`; ctx.fillStyle = C.copy;
    ctx.fillText("运行在小纸 Pico 和 Metalio E-Ink4-Plus 上的", X, 730); ctx.fillText("嵌入式开放应用系统", X, 780); ctx.restore();
  }
  OPEN_ICONS.forEach((n, i) => {
    const q = seg(t, 12.1 + i * 0.12, 12.55 + i * 0.12);
    if (q > 0) iconCard(ctx, n, X + 30 + i * 74, 872, 58, { sx: Math.cos(Math.PI * (1 - inOut(q))) });
  });
  const cap = seg(t, 12.8, 13.6);
  if (cap > 0) {
    ctx.save(); ctx.globalAlpha = cap * 0.8; ctx.font = `15px ${MONO}`; ctx.fillStyle = C.muted; ctx.letterSpacing = "3px"; ctx.textAlign = "center";
    ctx.fillText("TREADEROS / READ PICO · METALIO E-INK4-PLUS", HX, 1010); ctx.restore();
  }
}

/* ---- 01 系统小，应用多 / Small core (23 s) ---- */
const CORE_APPS = [["book", "书库"], ["comic", "漫画"], ["download", "小说"], ["picture", "相册"], ["bubble", "社交"], ["quote", "资讯"],
  ["scroll", "论文"], ["heart", "影视"], ["check", "待办"], ["folder", "文件"], ["gear", "设置"]];
function slot(i) { return [1390 + (i % 3) * 165, 330 + Math.floor(i / 3) * 170]; }
function sceneCore(ctx, lt) {
  heading(ctx, lt, { x: 120, y: 300, num: "01 — SMALL CORE", title: "Less system.\nMore possibility.", size: 84,
    zh: "固件只管显示、触摸、阅读和联网，\n功能都是能单独安装、更新、卸载的应用，\n加功能不用重刷固件。" });
  const dev = { kind: "metalio", x: 1010, y: 600, scale: 0.8, a: -2 };
  const enter = out(seg(lt, 0.3, 1.3));
  device(ctx, lt, { ...dev, y: dev.y + 60 * (1 - enter), alpha: enter, screen: { unfold: seg(lt, 1.0, 1.8), img: "app_promo_home" } });
  const [sx0, sy0] = screenCenter(dev);
  const label = (i, a) => {
    const [x, y] = slot(i); ctx.save(); ctx.globalAlpha *= a; ctx.font = `18px ${SANS}`; ctx.fillStyle = C.copy; ctx.textAlign = "center";
    ctx.fillText(CORE_APPS[i] ? CORE_APPS[i][1] : "天气", x, y + 86); ctx.restore();
  };
  CORE_APPS.forEach(([icon], i) => {
    const p = seg(lt, 2.2 + i * 0.18, 3.2 + i * 0.18);
    if (p <= 0) return;
    const [x1, y1] = slot(i), e = inOut(p);
    let x = lerp(sx0, x1, e), y = lerp(sy0, y1, e) - Math.sin(Math.PI * e) * 120, sx = Math.cos(Math.PI * (1 - e)), sy = 1, alpha = 1, s = lerp(0.3, 1, e);
    // 更新：原地翻两圈。/ Update: two turns in place.
    if (i === 0) sx = p < 1 ? sx : Math.cos(Math.PI * 4 * inOut(seg(lt, 14, 15.3)));
    // 卸载：对折起来往上飘走。/ Uninstall: folds in half and drifts up.
    if (i === 6) { const u = seg(lt, 17, 18.2); sy = 1 - inOut(u); y -= 80 * inOut(u); alpha = 1 - seg(lt, 17.6, 18.2); }
    if (alpha <= 0) return;
    ctx.save(); ctx.translate(x, y); ctx.scale(s, s);
    iconCard(ctx, icon, 0, 0, 120, { sx, sy, lift: Math.sin(Math.PI * e) * 0.6, alpha });
    ctx.restore();
    label(i, seg(lt, 3.0 + i * 0.18, 3.5 + i * 0.18) * alpha * (p >= 1 ? 1 : 0));
  });
  // 空出来的格子画一个虚线框。/ The freed slot gets a dashed outline.
  const freed = seg(lt, 18, 18.6);
  if (freed > 0) {
    const [x, y] = slot(6); ctx.save(); ctx.globalAlpha = freed; ctx.setLineDash([8, 8]); ctx.strokeStyle = C.line; ctx.lineWidth = 2;
    rr(ctx, x - 60, y - 60, 120, 120, 20); ctx.stroke(); ctx.restore();
  }
  // 安装：新卡片从右边飞进最后一格。/ Install: a new card flies into the last slot from the right.
  const ins = seg(lt, 11, 12.4);
  if (ins > 0) {
    const [x1, y1] = slot(11), e = inOut(ins);
    const [x, y] = bezier([[2050, 150], [1900, 120], [x1 + 120, y1 - 200], [x1, y1]], e);
    iconCard(ctx, "app", x, y, 120, { sx: Math.cos(Math.PI * (1 - e)), lift: Math.sin(Math.PI * e) * 0.7, a: (1 - e) * 20 });
    label(11, seg(lt, 12.3, 12.8));
  }
  const [x11, y11] = slot(11), [x0, y0] = slot(0), [x6, y6] = slot(6);
  // 标签像贴纸一样贴在卡片右上角。/ Tags sit on the card's top-right corner like stickers.
  tag(ctx, "安装", x11 + 58, y11 - 58, life(lt, 12.2, 16, 0.4), { bg: C.sageDeep });
  tag(ctx, "更新", x0 + 58, y0 - 58, life(lt, 14, 17.5, 0.4), { bg: C.sageDeep });
  tag(ctx, "卸载", x6 + 58, y6 - 58, life(lt, 17, 20.5, 0.4), { bg: C.orange });
}

/* ---- 02 一个应用，两半 / Two halves (24 s) ---- */
function nas(ctx, x, y, p) {
  if (p <= 0) return;
  const e = out(p);
  ctx.save(); ctx.globalAlpha *= clamp(p * 2); ctx.translate(x, y + 60 * (1 - e));
  // 顶面（斜着的平行四边形）让它像个纸盒。/ A slanted top face makes it a paper box.
  ctx.beginPath(); ctx.moveTo(-130, -160); ctx.lineTo(-90, -200); ctx.lineTo(170, -200); ctx.lineTo(130, -160); ctx.closePath();
  ctx.fillStyle = "#f3f3ee"; ctx.fill();
  ctx.beginPath(); ctx.moveTo(130, -160); ctx.lineTo(170, -200); ctx.lineTo(170, 130); ctx.lineTo(130, 170); ctx.closePath();
  ctx.fillStyle = "#d9dad1"; ctx.fill();
  card(ctx, { x: 0, y: 5, w: 260, h: 330, r: 6, facet: false });
  for (let i = 0; i < 4; i++) {
    rr(ctx, -100, -130 + i * 62, 200, 46, 6); ctx.fillStyle = "#ecece6"; ctx.fill(); ctx.strokeStyle = "#d6d7cf"; ctx.lineWidth = 1.5; ctx.stroke();
    ctx.beginPath(); ctx.arc(80, -107 + i * 62, 5, 0, Math.PI * 2); ctx.fillStyle = i % 2 ? C.sageDeep : C.sage; ctx.fill();
  }
  ctx.font = `600 18px ${MONO}`; ctx.fillStyle = C.muted; ctx.textAlign = "center"; ctx.fillText("TREADEROS HOST", 0, 140);
  ctx.restore();
}
function halfCard(ctx, x, y, w, h, side, text, sub, a = 0, s = 1, alpha = 1) {
  if (alpha <= 0) return;
  ctx.save(); ctx.globalAlpha *= alpha; ctx.translate(x, y); ctx.rotate(a * Math.PI / 180); ctx.scale(s, s);
  card(ctx, { x: 0, y: 0, w, h, r: 4, facet: false, front: side === "L" ? C.white : "#f1f4ea" });
  ctx.textAlign = "center"; ctx.fillStyle = C.ink; ctx.font = `600 30px ${MONO}`; ctx.fillText(text, 0, -10);
  ctx.font = `22px ${SANS}`; ctx.fillStyle = C.copy; ctx.fillText(sub, 0, 34);
  ctx.restore();
}
function sceneHalves(ctx, lt) {
  heading(ctx, lt, { x: 120, y: 120, num: "02 — ONE APP, TWO HALVES", title: "One app. Two halves.", size: 80,
    zh: "设备上管界面和离线，宿主上干重活：抓取、登录、转图、打包。" });
  const dev = { kind: "metalio", x: 400, y: 690, scale: 0.6, a: -3 };
  const de = out(seg(lt, 0.8, 1.8));
  device(ctx, lt, { ...dev, y: dev.y + 60 * (1 - de), alpha: de,
    screen: { unfold: seg(lt, 1.4, 2.2), ...pages(lt, [{ img: "app_promo_home" }, { at: 7.0, img: "app_promo_store" }, { at: 9.9, img: "app_promo_detail" }, { at: 12.9, img: "app_promo_reader" }, { at: 15.9, img: "app_promo_feed" }]) } });
  const NX = 1480, NY = 640;
  nas(ctx, NX, NY, seg(lt, 1.4, 2.4));
  tag(ctx, "NAS · Docker", NX, NY + 225, seg(lt, 2.2, 2.7), { bg: C.white, fg: C.ink });
  // 连线：局域网直连或外网隧道。/ The link: LAN direct or the tunnel.
  const link = seg(lt, 6.6, 7.6);
  if (link > 0) {
    ctx.save(); ctx.setLineDash([10, 10]); ctx.lineDashOffset = -lt * 30; ctx.strokeStyle = "rgba(113,132,91,0.55)"; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(560, 560); ctx.bezierCurveTo(800, 420 + 200 * (1 - link), 1150, 420, NX - 150, 520); ctx.stroke();
    ctx.globalAlpha = link; ctx.setLineDash([]); ctx.font = `17px ${MONO}`; ctx.fillStyle = C.muted; ctx.letterSpacing = "2px"; ctx.textAlign = "center";
    ctx.fillText("LAN 直连 · 外网隧道", 960, 440); ctx.restore();
  }
  // 应用卡片：落下、画撕线、分成两半飞走。/ The app card drops in, gets a tear line, then splits and flies off.
  const appIn = out(seg(lt, 2.0, 2.8)), tear = seg(lt, 3.4, 4.2), sp = inOut(seg(lt, 5.0, 6.8));
  if (appIn > 0 && sp < 1) {
    const cx = 960, cy = 680, hw = 230, hh = 280;
    const [dx, dy] = screenCenter(dev);
    const L = [lerp(cx - hw / 2 - 6 * clamp(sp * 6), dx, sp), lerp(cy, dy, sp) - Math.sin(Math.PI * sp) * 140];
    const R = [lerp(cx + hw / 2 + 6 * clamp(sp * 6), NX, sp), lerp(cy, NY - 20, sp) - Math.sin(Math.PI * sp) * 140];
    const yIn = (1 - appIn) * -70;
    halfCard(ctx, L[0], L[1] + yIn, hw, hh, "L", "app.js", "界面 · 离线", -sp * 12, lerp(1, 0.25, sp), clamp(appIn * 2) * (1 - seg(sp, 0.8, 1)));
    halfCard(ctx, R[0], R[1] + yIn, hw, hh, "R", "server.js", "抓取 · 登录 · 打包", sp * 12, lerp(1, 0.25, sp), clamp(appIn * 2) * (1 - seg(sp, 0.8, 1)));
    if (sp <= 0) {
      iconCard(ctx, "download", cx, cy - 200 + yIn, 84, { alpha: clamp(appIn * 2) });
      ctx.save(); ctx.globalAlpha = clamp(appIn * 2); ctx.font = `600 26px ${SANS}`; ctx.fillStyle = C.ink; ctx.textAlign = "center";
      ctx.fillText("书城", cx, cy - 126 + yIn); ctx.restore();
      if (tear > 0) {
        ctx.save(); ctx.setLineDash([9, 8]); ctx.strokeStyle = C.sageDeep; ctx.lineWidth = 2.5;
        ctx.beginPath(); ctx.moveTo(cx, cy - hh / 2 + 10 + yIn); ctx.lineTo(cx, cy - hh / 2 + 10 + (hh - 20) * out(tear) + yIn); ctx.stroke(); ctx.restore();
      }
    }
  }
  // 纸飞机从宿主送内容到设备。/ Paper planes carry content from the host to the device.
  const [dx, dy] = screenCenter(dev);
  for (const s of [8.0, 11.0, 14.0]) flyPlane(ctx, [[NX - 120, NY - 120], [1250, 280], [800, 300], [dx + 30, dy - 60]], seg(lt, s, s + 1.9), 0.8, 0.3);
  // 或者一台安卓手机。/ Or an Android phone.
  const ph = { kind: "pico", x: 1760, y: 820, scale: 0.42, a: 8 };
  const pe = out(seg(lt, 16.5, 17.4));
  device(ctx, lt, { ...ph, y: ph.y + 50 * (1 - pe), alpha: pe, screen: { unfold: seg(lt, 17.0, 17.7), img: "host:android-main.png" } });
  tag(ctx, "或者一台安卓手机", 1760, 610, seg(lt, 17.6, 18.1), { bg: C.sageDeep });
  caption(ctx, lt, "没有 NAS？装一个 App，安卓手机就是宿主。只看本地书和漫画不需要宿主。", 17.8, 22);
}

/* ---- 03 宿主面板和应用商店 / Host panel and app store (20 s) ---- */
// 面板照真实的标签画，应用名一律用通用叫法。/ The panel follows the real tabs; app names are generic.
const PANEL_TABS = ["应用", "应用商店", "设备", "远程画面", "外网", "日志"];
const PANEL_APPS = [["book", "书库", "1.0.10"], ["comic", "漫画", "1.1.3"], ["picture", "相册", "1.0.4"], ["bubble", "社交动态", "0.3.0"], ["download", "小说下载", "0.3.7"]];
const STORE_APPS = [["app", "天气", "地点、未来 7 天", 0], ["quote", "资讯", "宿主抓取，离线看", 1], ["heart", "影视", "榜单、短评、想看", 1],
  ["scroll", "论文", "每日新论文", 2], ["check", "待办", "离线清单", 1], ["folder", "文件", "卡上文件管理", 1]];
function panelWin(ctx, lt) {
  const p = out(seg(lt, 1.0, 1.8));
  if (p <= 0) return;
  const x = 120, y = 450, w = 1000, h = 520;
  ctx.save(); ctx.globalAlpha *= clamp(p * 2); ctx.translate(0, 50 * (1 - p));
  card(ctx, { x: x + w / 2, y: y + h / 2, w, h, r: 14, facet: false });
  ctx.fillStyle = "#e7e8e1"; rr(ctx, x, y, w, 52, 14); ctx.fill(); ctx.fillRect(x, y + 38, w, 14);
  ["#d9786a", "#e3b04f", "#8fb06a"].forEach((c, i) => { ctx.beginPath(); ctx.arc(x + 28 + i * 22, y + 26, 7, 0, Math.PI * 2); ctx.fillStyle = c; ctx.fill(); });
  rr(ctx, x + 110, y + 11, 420, 30, 15); ctx.fillStyle = C.white; ctx.fill();
  ctx.font = `17px ${MONO}`; ctx.fillStyle = C.muted; ctx.fillText("nas.local:8090 · TreaderOS 宿主", x + 128, y + 32);
  // 标签行：5.6 秒切到“应用商店”。/ Tab row: switches to 应用商店 at 5.6 s.
  const store = lt >= 5.6;
  let tx = x + 30;
  ctx.font = `20px ${SANS}`;
  PANEL_TABS.forEach((t, i) => {
    const on = store ? i === 1 : i === 0, tw = ctx.measureText(t).width;
    ctx.fillStyle = on ? C.ink : C.muted; ctx.fillText(t, tx, y + 92);
    if (on) { ctx.fillStyle = C.sageDeep; ctx.fillRect(tx, y + 102, tw, 3); }
    tx += tw + 34;
  });
  ctx.fillStyle = C.line; ctx.fillRect(x + 20, y + 112, w - 40, 1);
  if (!store) {
    PANEL_APPS.forEach(([icon, name, ver], i) => {
      const ry = y + 150 + i * 70, a = seg(lt, 1.6 + i * 0.15, 2.1 + i * 0.15);
      if (a <= 0) return;
      ctx.save(); ctx.globalAlpha *= a;
      iconCard(ctx, icon, x + 58, ry + 6, 44);
      ctx.font = `600 22px ${SANS}`; ctx.fillStyle = C.ink; ctx.fillText(name, x + 100, ry + 2);
      ctx.font = `17px ${MONO}`; ctx.fillStyle = C.muted; ctx.fillText(ver + " · 运行中", x + 100, ry + 28);
      ["设置", "日志", "回退"].forEach((b, k) => { const bx = x + w - 320 + k * 96; rr(ctx, bx, ry - 18, 80, 36, 18); ctx.strokeStyle = C.line; ctx.lineWidth = 1.5; ctx.stroke();
        ctx.font = `17px ${SANS}`; ctx.fillStyle = C.copy; ctx.textAlign = "center"; ctx.fillText(b, bx + 40, ry + 6); ctx.textAlign = "left"; });
      ctx.restore();
    });
  } else {
    ctx.font = `17px ${SANS}`; ctx.fillStyle = C.muted; ctx.fillText("来自项目应用商店 · 装之前核对内容哈希", x + 30, y + 146);
    rr(ctx, x + w - 170, y + 124, 140, 38, 19); ctx.strokeStyle = C.ink; ctx.lineWidth = 1.5; ctx.stroke();
    ctx.fillStyle = C.ink; ctx.textAlign = "center"; ctx.fillText("检查更新", x + w - 100, y + 149); ctx.textAlign = "left";
    STORE_APPS.forEach(([icon, name, desc, st], i) => {
      const cx = x + 30 + (i % 3) * 318, cy = y + 182 + Math.floor(i / 3) * 160, a = seg(lt, 5.7 + i * 0.1, 6.2 + i * 0.1);
      if (a <= 0) return;
      ctx.save(); ctx.globalAlpha *= a;
      rr(ctx, cx, cy, 298, 140, 12); ctx.fillStyle = "#f4f4ef"; ctx.fill(); ctx.strokeStyle = "#e1e2da"; ctx.lineWidth = 1; ctx.stroke();
      iconCard(ctx, icon, cx + 44, cy + 46, 52);
      ctx.font = `600 22px ${SANS}`; ctx.fillStyle = C.ink; ctx.fillText(name, cx + 84, cy + 40);
      ctx.font = `16px ${SANS}`; ctx.fillStyle = C.muted; ctx.fillText(desc, cx + 84, cy + 66);
      // 天气那张：点“安装”，转一会儿，变成“已安装”。/ The weather card: 安装 is pressed, spins, then reads 已安装.
      let label = st === 0 ? "安装" : st === 1 ? "已安装" : "安装", filled = st === 0;
      if (i === 0) {
        if (lt >= 8.2 && lt < 9.6) { label = "核对中…"; filled = false; }
        else if (lt >= 9.6) { label = "已安装 ✓"; filled = false; }
      }
      const press = i === 0 ? Math.max(0, 1 - Math.abs(lt - 8.1) / 0.15) * 0.08 : 0;
      ctx.save(); ctx.translate(cx + 150, cy + 108); ctx.scale(1 - press, 1 - press);
      rr(ctx, -130, -20, 260, 40, 20); ctx.fillStyle = filled ? C.ink : "transparent"; ctx.fill();
      if (!filled) { ctx.strokeStyle = st === 1 || (i === 0 && lt >= 9.6) ? C.sageDeep : C.line; ctx.lineWidth = 1.5; ctx.stroke(); }
      ctx.font = `600 18px ${SANS}`; ctx.fillStyle = filled ? C.white : (st === 1 || (i === 0 && lt >= 9.6) ? C.sageDeep : C.copy);
      ctx.textAlign = "center"; ctx.fillText(label, 0, 6); ctx.restore();
      if (i === 0 && lt >= 8.2 && lt < 9.6) {
        rr(ctx, cx + 20, cy + 132, 258 * seg(lt, 8.2, 9.5), 4, 2); ctx.fillStyle = C.sageDeep; ctx.fill();
      }
      ctx.restore();
    });
  }
  ctx.restore();
  // 光标：先点“应用商店”标签，再点天气的“安装”。/ The cursor clicks the 应用商店 tab, then the weather card's 安装.
  const c1 = inOut(seg(lt, 4.4, 5.5)), c2 = inOut(seg(lt, 6.6, 8.0));
  if (lt > 4.2 && lt < 9) {
    const tabX = x + 30 + 20 + 34 + 40, cx = lt < 6.6 ? lerp(700, tabX, c1) : lerp(tabX, x + 30 + 150, c2), cy = lt < 6.6 ? lerp(960, y + 86, c1) : lerp(y + 86, y + 182 + 108, c2);
    ctx.save(); ctx.translate(cx, cy); ctx.rotate(-0.35); ctx.shadowColor = C.shadow; ctx.shadowBlur = 10; ctx.shadowOffsetY = 6;
    ctx.beginPath(); ctx.moveTo(0, 0); ctx.lineTo(16, 44); ctx.lineTo(24, 26); ctx.lineTo(42, 20); ctx.closePath(); ctx.fillStyle = C.white; ctx.fill();
    ctx.shadowColor = "transparent"; ctx.strokeStyle = C.ink; ctx.lineWidth = 2; ctx.stroke(); ctx.restore();
  }
}
function scenePanel(ctx, lt) {
  heading(ctx, lt, { x: 120, y: 110, num: "03 — HOST PANEL", title: "Your host.\nYour app store.", size: 76,
    zh: "在宿主面板里管应用、设备和外网访问；\n应用商店一键安装，设备上一点就同步过来。" });
  panelWin(ctx, lt);
  const dev = { kind: "metalio", x: 1530, y: 640, scale: 0.68, a: 3 };
  const de = out(seg(lt, 1.6, 2.5));
  device(ctx, lt, { ...dev, y: dev.y + 60 * (1 - de), alpha: de,
    screen: { unfold: seg(lt, 2.2, 3.0), ...pages(lt, [{ img: "app_promo_apps_before" }, { at: 13.6, img: "app_promo_apps_after" }]) } });
  // 同步：一架纸飞机从面板飞到设备。/ Sync: a paper plane flies from the panel to the device.
  const [dx, dy] = screenCenter(dev);
  flyPlane(ctx, [[1080, 520], [1250, 300], [1400, 320], [dx, dy - 40]], seg(lt, 11.4, 13.4), 0.9, 0.35);
  tag(ctx, "从宿主同步应用", dev.x, dev.y + MET.h * dev.scale / 2 + 48, seg(lt, 11.0, 11.5), { bg: C.ink });
  tag(ctx, "已同步", dev.x + 110, dev.y - MET.h * dev.scale / 2 + 10, life(lt, 14.2, 20, 0.4), { bg: C.sageDeep });
  caption(ctx, lt, "装好或更新后，设备上点“从宿主同步应用”就装上了；旧版本保留三个，随时能回退。", 15.0, 20);
}

/* ---- 04 开发架构 / For developers (22 s) ---- */
// 片中的代码和 tools/promo/screens.js 的 hello 页一字不差，设备上显示的就是它画出来的样子。/ The code shown matches the
// hello page in tools/promo/screens.js exactly, and the device shows what it draws.
const CODE = [
  ["ui.", "render", "({"],
  ["  title: ", "\"今天\"", ","],
  ["  body: ["],
  ["    { type: ", "\"section\"", ", text: ", "\"上海 · 晴\"", " },"],
  ["    { type: ", "\"text\"", ","],
  ["      text: ", "\"23° 微风，适合出门走走。\"", " },"],
  ["    { type: ", "\"button\"", ", text: ", "\"刷新\"", ","],
  ["      primary: ", "true", ", onTap: refresh },"],
  ["  ],"],
  ["});"],
];
const LAYERS = [
  { name: "你的应用", sub: "app.js 在设备上 · server.js 在宿主上", bg: C.white, fg: C.ink },
  { name: "JS 引擎", sub: "每个应用独立的内存和时限，崩了不影响系统", bg: C.sage, fg: C.ink },
  { name: "TreaderOS", sub: "排版分页 · 刷新方式 · 字体 · 输入法 · 睡眠 · 联网", bg: C.sageDeep, fg: C.white },
  { name: "硬件", sub: "墨水屏 · 触摸 · 电源 · TF 卡 · Wi-Fi", bg: C.pico, fg: C.white },
];
function codeCard(ctx, lt) {
  const p = out(seg(lt, 1.8, 2.6));
  if (p <= 0) return;
  const x = 120, y = 470, w = 640, h = 460;
  ctx.save(); ctx.globalAlpha *= clamp(p * 2); ctx.translate(0, 50 * (1 - p));
  card(ctx, { x: x + w / 2, y: y + h / 2, w, h, r: 12, facet: false });
  ctx.fillStyle = "#e7e8e1"; rr(ctx, x, y, w, 50, 12); ctx.fill(); ctx.fillRect(x, y + 36, w, 14);
  ctx.font = `18px ${MONO}`; ctx.fillStyle = C.muted; ctx.fillText("app.js", x + 24, y + 32);
  // 逐字打出来。/ Typed out character by character.
  const total = CODE.reduce((n, l) => n + l.join("").length, 0);
  let left = Math.floor(total * seg(lt, 2.6, 7.0));
  ctx.font = `22px ${MONO}`;
  CODE.forEach((parts, row) => {
    let cx = x + 28; const cy = y + 88 + row * 35;
    parts.forEach((t, k) => {
      if (left <= 0) return;
      const shown = t.slice(0, left); left -= t.length;
      const isStr = t.startsWith("\"") || t === "true", isFn = row === 0 && k === 1;
      ctx.fillStyle = isStr ? C.sageDeep : isFn ? C.orange : C.ink;
      ctx.fillText(shown, cx, cy); cx += ctx.measureText(shown).width;
    });
  });
  ctx.restore();
}
function sceneArch(ctx, lt) {
  heading(ctx, lt, { x: 120, y: 110, num: "04 — FOR DEVELOPERS", title: "Write JavaScript.\nSkip the hardware.", size: 76,
    zh: "应用是一段跑在设备 JS 引擎里的代码，只描述界面；\n屏幕驱动、刷新、触摸、睡眠，都交给系统。" });
  codeCard(ctx, lt);
  // 运行：一条虚线箭头指到设备。/ Run: a dashed arrow to the device.
  const run = seg(lt, 7.2, 7.9);
  if (run > 0) {
    ctx.save(); ctx.setLineDash([8, 8]); ctx.lineDashOffset = -lt * 30; ctx.strokeStyle = C.sageDeep; ctx.lineWidth = 2.5;
    ctx.beginPath(); ctx.moveTo(770, 700); ctx.lineTo(770 + 40 * run, 700); ctx.stroke(); ctx.restore();
  }
  const dev = { kind: "pico", x: 893, y: 700, scale: 0.5, a: 3 };
  const de = out(seg(lt, 7.4, 8.2));
  device(ctx, lt, { ...dev, y: dev.y + 50 * (1 - de), alpha: de, screen: { unfold: seg(lt, 8.0, 8.8), img: "app_promo_hello" } });
  // 右边四层：从下往上一层层折出来。/ Four layers on the right, folding out from the bottom up.
  const LX = 1015, LW = 745, LH = 98, GAP = 14, top = 470;
  LAYERS.forEach((L, i) => {
    const p = seg(lt, 1.2 + (3 - i) * 0.45, 2.0 + (3 - i) * 0.45);
    if (p <= 0) return;
    const y = top + i * (LH + GAP), s = Math.max(inOut(p), 0.02);
    ctx.save(); ctx.translate(0, y); ctx.scale(1, s); ctx.translate(0, -y);
    ctx.shadowColor = C.shadow; ctx.shadowBlur = 20; ctx.shadowOffsetY = 10;
    rr(ctx, LX, y, LW, LH, 8); ctx.fillStyle = L.bg; ctx.fill(); ctx.shadowColor = "transparent";
    ctx.fillStyle = grainPat; ctx.fill();
    if (i === 0) { ctx.strokeStyle = C.line; ctx.lineWidth = 1.5; ctx.stroke(); }
    ctx.fillStyle = `rgba(20,22,18,${0.25 * (1 - s)})`; ctx.fill();
    ctx.globalAlpha *= Math.pow(s, 2);
    ctx.fillStyle = L.fg; ctx.font = `600 30px ${SANS}`; ctx.fillText(L.name, LX + 28, y + 60);
    ctx.font = `21px ${SANS}`; ctx.globalAlpha *= 0.85; ctx.fillText(L.sub, LX + 210, y + 58);
    ctx.restore();
  });
  // 你写的只有最上面一层：绿框一闪，下面三层“系统替你做”。/ Only the top layer is yours: a green outline, and the
  // three below are done for you.
  const mine = life(lt, 9.0, 22, 0.5, 0.1);
  if (mine > 0) {
    ctx.save(); ctx.globalAlpha = mine; ctx.strokeStyle = C.orange; ctx.lineWidth = 4; ctx.setLineDash([12, 8]);
    rr(ctx, LX - 10, top - 10, LW + 20, LH + 20, 12); ctx.stroke(); ctx.restore();
  }
  tag(ctx, "你只写这一层", LX + LW - 90, top - 14, seg(lt, 9.3, 9.8), { bg: C.orange });
  const sys = seg(lt, 10.6, 11.4);
  if (sys > 0) {
    ctx.save(); ctx.globalAlpha = sys; ctx.strokeStyle = C.sageDeep; ctx.lineWidth = 3;
    const y0 = top + (LH + GAP) + 6, y1 = top + 4 * (LH + GAP) - GAP - 6;
    ctx.beginPath(); ctx.moveTo(LX + LW + 26, y0); ctx.lineTo(LX + LW + 40, y0); ctx.lineTo(LX + LW + 40, y1); ctx.lineTo(LX + LW + 26, y1); ctx.stroke();
    ctx.restore();
  }
  tag(ctx, "系统全包", LX + LW + 40, top + 2.5 * (LH + GAP), seg(lt, 11.0, 11.5), { bg: C.sageDeep });
  caption(ctx, lt, "写好打成一个 .tpk 包，应用商店一键装到设备；电脑上用同一个引擎就能先测好。", 13.0, 22);
}

/* ---- 04–07 应用展示 / App showcase ---- */
// 文字一律不点名具体平台，屏幕是 TOS_PROMO 画的演示页。/ No text names a specific platform; the screens are TOS_PROMO
// demo pages.
const GROUPS = [
  { num: "05 — READING", title: "Read anything.", zh: "本地书 · 小说网站 · 公版书城\nTXT、EPUB 系统自己排版分页，\n字号、行距、段距随手调。",
    apps: [{ name: "书库", screens: ["app_promo_shelf", "app_promo_reader"] }, { name: "书城", screens: ["app_promo_store", "app_promo_detail"] },
      { name: "大字号", screens: ["app_promo_reader_big", "app_promo_reader"] }] },
  { num: "06 — COMICS & PHOTOS", title: "Pictures, too.", zh: "漫画 · 相册\n一屏一页看漫画，手机扫码传上来，\n喜欢的照片存成锁屏壁纸。",
    apps: [{ name: "漫画", screens: ["app_promo_comics", "app_promo_comic_series", "app_promo_comic_page"] }, { name: "一屏一页", screens: ["app_promo_comic_page2", "app_promo_comic_page3"] },
      { name: "相册", screens: ["app_promo_albums", "app_promo_album"] }] },
  { num: "07 — FEEDS", title: "The feed,\nslowed down.", zh: "社交媒体 · 资讯 · 影视 · 论文\n宿主替你抓取、去广告、转成灰度，\n在墨水屏上安静地刷。",
    apps: [{ name: "社交动态", screens: ["app_promo_feed", "app_promo_post"] }, { name: "帖子与评论", screens: ["app_promo_post", "app_promo_feed"] },
      { name: "资讯", screens: ["app_promo_news"] }] },
  { num: "08 — EVERYDAY", title: "Small, useful\nthings.", zh: "天气 · 待办 · 文件\n离线拼音输入法，选过的词会记住；\n桌面上的应用顺序自己排。",
    apps: [{ name: "天气", screens: ["app_weather_main", "app_weather_places"] }, { name: "待办 · 输入法", screens: ["app_todo_after_kbd", "app_kbd_pinyin"] },
      { name: "文件", screens: ["app_files_root", "app_files_pasted"] }] },
];
// d 是这一组的秒数：第二、三屏在 35%、65% 处换上。/ d is the group's length in seconds: the second and third
// screens swap in at 35% and 65%.
function sceneGroup(g, d = 17) {
  return (ctx, lt) => {
    const lines = g.title.split("\n").length;
    heading(ctx, lt, { x: 120, y: lines > 1 ? 250 : 300, num: g.num, title: g.title, size: 84, zh: g.zh });
    g.apps.forEach((app, i) => {
      const kind = i === 1 ? "pico" : "metalio", D = kind === "pico" ? PICO : MET;
      const o = { kind, x: 930 + i * 345, y: 545, scale: 0.72, a: [-3, 2, -2][i] };
      const e = out(seg(lt, 0.8 + i * 0.3, 1.7 + i * 0.3));
      const list = app.screens.map((img, k) => ({ img, at: k === 0 ? 0 : d * (k === 1 ? 0.35 : 0.65) + i * (d < 12 ? 0.3 : 0.6) }));
      device(ctx, lt, { ...o, y: o.y + 70 * (1 - e) + Math.sin((lt + i) * 1.2) * 3, alpha: e, screen: { unfold: seg(lt, 1.6 + i * 0.3, 2.4 + i * 0.3), ...pages(lt, list) } });
      tag(ctx, app.name, o.x, o.y + D.h * o.scale / 2 + 52, seg(lt, 2.2 + i * 0.3, 2.7 + i * 0.3), { bg: C.white, fg: C.ink });
    });
  };
}

/* ---- 07 墨水屏与离线 / E-ink and offline (18 s) ---- */
function cloud(ctx, x, y, p) {
  if (p <= 0) return;
  ctx.save(); ctx.globalAlpha *= p; ctx.translate(x, y);
  ctx.shadowColor = C.shadow; ctx.shadowBlur = 20; ctx.shadowOffsetY = 10; ctx.fillStyle = C.white;
  for (const [cx, cy, r] of [[-60, 10, 45], [0, -15, 60], [60, 10, 45], [0, 25, 45]]) { ctx.beginPath(); ctx.arc(cx, cy, r, 0, Math.PI * 2); ctx.fill(); }
  ctx.restore();
}
function tfCard(ctx, x, y, p, fill) {
  if (p <= 0) return;
  const e = out(p);
  ctx.save(); ctx.globalAlpha *= clamp(p * 2); ctx.translate(x, y + 50 * (1 - e));
  ctx.shadowColor = C.shadow; ctx.shadowBlur = 30; ctx.shadowOffsetY = 16;
  ctx.beginPath(); ctx.moveTo(-110, -150); ctx.lineTo(60, -150); ctx.lineTo(110, -100); ctx.lineTo(110, 150); ctx.lineTo(-110, 150); ctx.closePath();
  ctx.fillStyle = C.sageDeep; ctx.fill(); ctx.shadowColor = "transparent";
  ctx.fillStyle = grainPat; ctx.fill();
  ctx.fillStyle = "rgba(255,255,255,0.12)"; ctx.beginPath(); ctx.moveTo(-110, -150); ctx.lineTo(60, -150); ctx.lineTo(-110, 40); ctx.closePath(); ctx.fill();
  for (let i = 0; i < 6; i++) { ctx.fillStyle = "#c9a95b"; rr(ctx, -80 + i * 28, -128, 16, 36, 3); ctx.fill(); }
  ctx.font = `500 64px ${SERIF}`; ctx.fillStyle = C.white; ctx.textAlign = "center"; ctx.fillText("TF", 0, 50);
  // 装进去的内容让卡片微微鼓一下。/ Content going in makes the card swell slightly.
  ctx.fillStyle = "rgba(255,255,255,0.18)"; rr(ctx, -80, 80, 160 * clamp(fill), 12, 6); ctx.fill();
  ctx.restore();
}
function sceneEink(ctx, lt) {
  if (lt < 9) {
    heading(ctx, lt, { x: 120, y: 150, num: "09 — OFFLINE FIRST", title: "Offline first.", size: 84, zh: "内容先存进 TF 卡，断网照样看；\n缓存写成大文件，不磨内部 flash。" });
    const dev = { kind: "metalio", x: 640, y: 690, scale: 0.62, a: -2 };
    const de = out(seg(lt, 0.6, 1.5));
    device(ctx, lt, { ...dev, y: dev.y + 60 * (1 - de), alpha: de,
      screen: { unfold: seg(lt, 1.2, 2.0), ...pages(lt, [{ img: "app_promo_reader" }, { at: 5.0, img: "app_promo_reader_big" }, { at: 7.2, img: "app_promo_reader" }]) } });
    const TX = 1250, TY = 700;
    tfCard(ctx, TX, TY, seg(lt, 0.9, 1.8), seg(lt, 2, 4));
    ["book", "comic", "picture"].forEach((n, i) => {
      const p = seg(lt, 2.0 + i * 0.45, 3.1 + i * 0.45);
      if (p <= 0 || p >= 1) return;
      const e = inOut(p), [x, y] = bezier([[1800, 360 + i * 120], [1600, 300], [TX + 60, TY - 300], [TX, TY - 20]], e);
      iconCard(ctx, n, x, y, lerp(96, 40, e), { alpha: 1 - seg(p, 0.85, 1), lift: 0.5 });
    });
    // 网络：一条虚线从云连到设备，断开后设备照样翻页。/ The network: a dashed line from the cloud to the device; after
    // it breaks, the device keeps turning pages.
    cloud(ctx, 1640, 300, seg(lt, 1.0, 1.6));
    const cut = inOut(seg(lt, 4.0, 4.6)), lp = seg(lt, 1.4, 2.2);
    if (lp > 0) {
      ctx.save(); ctx.setLineDash([10, 10]); ctx.lineDashOffset = -lt * 30; ctx.lineWidth = 2.5; ctx.strokeStyle = "rgba(113,132,91,0.6)";
      const A = [1560, 320], B = [760, 420], M = [(A[0] + B[0]) / 2, 330];
      ctx.beginPath(); ctx.moveTo(...A); ctx.lineTo(lerp(A[0], M[0] + 40, lp) + 40 * cut, lerp(A[1], M[1], lp) - 30 * cut); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(...B); ctx.lineTo(lerp(B[0], M[0] - 40, lp) - 40 * cut, lerp(B[1], M[1], lp) + 30 * cut); ctx.stroke();
      ctx.restore();
    }
    tag(ctx, "断网", 1160, 300, seg(lt, 4.4, 4.9), { bg: C.orange });
    tag(ctx, "照样看", dev.x, dev.y - MET.h * dev.scale / 2 - 40, seg(lt, 5.4, 5.9), { bg: C.ink });
  } else {
    const l2 = lt - 9;
    heading(ctx, l2, { x: 120, y: 200, num: "10 — BUILT FOR E-INK", title: "Built for\ne-ink.", size: 84, zh: "应用只描述界面；\n排版、分页、三档显示大小\n和刷新方式由系统决定。" });
    [["home_100", "正常"], ["home_115", "大"], ["home_130", "特大"]].forEach(([img, name], i) => {
      const o = { kind: "pico", x: 880 + i * 360, y: 560, scale: 0.66, a: [-2, 1, 3][i] };
      const e = out(seg(l2, 0.6 + i * 0.35, 1.5 + i * 0.35));
      device(ctx, l2, { ...o, y: o.y + 60 * (1 - e), alpha: e,
        screen: { unfold: seg(l2, 1.3 + i * 0.35, 2.1 + i * 0.35), ...pages(l2, [{ img }, { at: 5.0 + i * 0.25, img: img.replace("home", "text") }]) } });
      tag(ctx, name, o.x, o.y + PICO.h * o.scale / 2 + 50, seg(l2, 2.0 + i * 0.35, 2.5 + i * 0.35), { bg: C.white, fg: C.ink });
    });
    caption(ctx, l2, "翻页用均衡刷新，定期全刷清残影；跟手的地方用快速局部刷新。", 3.2, 9);
  }
}

/* ---- 08 上手 / Get started (14 s) ---- */
function browserWin(ctx, lt) {
  const p = out(seg(lt, 0.8, 1.6));
  if (p <= 0) return;
  const x = 120, y = 430, w = 800, h = 470;
  ctx.save(); ctx.globalAlpha *= clamp(p * 2); ctx.translate(0, 60 * (1 - p));
  card(ctx, { x: x + w / 2, y: y + h / 2, w, h, r: 14, facet: false });
  ctx.fillStyle = "#e7e8e1"; rr(ctx, x, y, w, 56, 14); ctx.fill(); ctx.fillRect(x, y + 40, w, 16);
  ["#d9786a", "#e3b04f", "#8fb06a"].forEach((c, i) => { ctx.beginPath(); ctx.arc(x + 30 + i * 24, y + 28, 7, 0, Math.PI * 2); ctx.fillStyle = c; ctx.fill(); });
  rr(ctx, x + 120, y + 12, w - 150, 32, 16); ctx.fillStyle = C.white; ctx.fill();
  ctx.font = `18px ${MONO}`; ctx.fillStyle = C.muted; ctx.fillText("ismoss.github.io/mossopen/#flash", x + 140, y + 34);
  ctx.font = `16px ${MONO}`; ctx.letterSpacing = "2px"; ctx.fillText("FLASH · 选择设备", x + 50, y + 110); ctx.letterSpacing = "0px";
  [["小纸 Pico", true], ["Metalio E-Ink4-Plus", false]].forEach(([t, on], i) => {
    ctx.font = `22px ${SANS}`; const tw = ctx.measureText(t).width + 40, bx = x + 50 + i * 190;
    rr(ctx, bx, y + 130, tw, 46, 23); ctx.fillStyle = on ? C.ink : C.white; ctx.fill(); ctx.strokeStyle = C.ink; ctx.lineWidth = 1.5; ctx.stroke();
    ctx.fillStyle = on ? C.white : C.ink; ctx.fillText(t, bx + 20, y + 161);
  });
  const press = Math.max(0, 1 - Math.abs(lt - 3.7) / 0.15) * 0.06;
  ctx.save(); ctx.translate(x + 50 + 170, y + 250); ctx.scale(1 - press, 1 - press);
  rr(ctx, -170, -30, 340, 60, 4); ctx.fillStyle = C.ink; ctx.fill();
  ctx.font = `600 24px ${SANS}`; ctx.fillStyle = C.white; ctx.textAlign = "center"; ctx.fillText("连接设备并刷机  ↓", 0, 9); ctx.restore();
  const prog = seg(lt, 4.2, 8.6);
  if (prog > 0) {
    rr(ctx, x + 50, y + 330, w - 100, 14, 7); ctx.fillStyle = "#e3e4dc"; ctx.fill();
    rr(ctx, x + 50, y + 330, (w - 100) * prog, 14, 7); ctx.fillStyle = C.sageDeep; ctx.fill();
    ctx.font = `20px ${SANS}`; ctx.fillStyle = C.copy;
    ctx.fillText(prog < 1 ? `核对文件和芯片，写入固件 ${Math.round(prog * 100)}%` : "刷好了，设备正在重启", x + 50, y + 390);
  }
  ctx.restore();
  // 光标：纸折的小箭头。/ The cursor: a little folded-paper arrow.
  const cm = inOut(seg(lt, 2.4, 3.6)), cx = lerp(1050, 330, cm), cy = lerp(1000, y + 262, cm);
  if (lt > 2.2 && lt < 5) {
    ctx.save(); ctx.translate(cx, cy); ctx.rotate(-0.35); ctx.shadowColor = C.shadow; ctx.shadowBlur = 10; ctx.shadowOffsetY = 6;
    ctx.beginPath(); ctx.moveTo(0, 0); ctx.lineTo(16, 44); ctx.lineTo(24, 26); ctx.lineTo(42, 20); ctx.closePath(); ctx.fillStyle = C.white; ctx.fill();
    ctx.shadowColor = "transparent"; ctx.strokeStyle = C.ink; ctx.lineWidth = 2; ctx.stroke(); ctx.restore();
  }
}
function sceneStart(ctx, lt) {
  heading(ctx, lt, { x: 120, y: 130, num: "11 — GET STARTED", title: "Flash in your browser.", size: 84, zh: "不用装软件：选设备、点一下就刷好；应用在应用商店一键安装。" });
  browserWin(ctx, lt);
  const dev = { kind: "pico", x: 1460, y: 620, scale: 0.78, a: 4 };
  const de = out(seg(lt, 1.2, 2.1));
  const cable = seg(lt, 3.9, 4.6);
  if (cable > 0) {
    ctx.save(); ctx.setLineDash([12, 10]); ctx.lineDashOffset = -lt * 40; ctx.strokeStyle = "rgba(113,132,91,0.6)"; ctx.lineWidth = 3;
    ctx.beginPath(); ctx.moveTo(920, 700); ctx.bezierCurveTo(1050, 700 + 150 * cable, 1180, 930, 1460, 920 + 20 * (1 - cable)); ctx.stroke();
    ctx.font = `16px ${MONO}`; ctx.fillStyle = C.muted; ctx.letterSpacing = "2px"; ctx.setLineDash([]); ctx.globalAlpha = cable; ctx.fillText("USB", 1120, 880); ctx.restore();
  }
  device(ctx, lt, { ...dev, y: dev.y + 60 * (1 - de), alpha: de,
    screen: { unfold: seg(lt, 1.8, 2.6), ...pages(lt, [{ img: null }, { at: 8.8, img: "app_boot_splash" }, { at: 10.4, img: "app_promo_home" }]) } });
  tag(ctx, "刷好了", dev.x, 140 + 80, seg(lt, 10.9, 11.4), { bg: C.sageDeep });
}

/* ---- 结尾 / Ending (8 s) ---- */
function sceneEnd(ctx, lt) {
  halo(ctx, W / 2, 500, 330, seg(lt, 0.1, 1.3), lt * 0.02);
  const ic = seg(lt, 0.4, 1.3);
  if (ic > 0) {
    card(ctx, { x: W / 2, y: 330, w: 150, h: 150, r: 30, sx: Math.cos(Math.PI * (1 - inOut(ic))), lift: 0.4 });
    if (ic > 0.5 && IMG["icon"]) { ctx.save(); ctx.globalAlpha = seg(ic, 0.5, 1); ctx.drawImage(IMG["icon"], W / 2 - 52, 330 - 50, 104, 100); ctx.restore(); }
  }
  ctx.save(); ctx.letterSpacing = "-8px";
  strip(ctx, "TreaderOS", W / 2, 590, `500 150px ${SERIF}`, C.ink, seg(lt, 0.9, 1.8), "center");
  ctx.restore();
  ctx.save(); ctx.letterSpacing = "-1px";
  strip(ctx, "A quieter kind of OS.", W / 2, 672, `italic 46px ${SERIF}`, C.olive, seg(lt, 1.6, 2.4), "center");
  ctx.restore();
  eyebrow(ctx, "BIDABRAIN.GITHUB.IO/TREADEROS", W / 2, 780, seg(lt, 2.3, 3.2), "center");
  const f = seg(lt, 6.6, 8);
  if (f > 0) { ctx.fillStyle = `rgba(238,238,232,${f})`; ctx.fillRect(0, 0, W, H); }
}

/* ---- 时间线 / Timeline ---- */
// 06–08 三组应用各 8.5 秒（05 读书 17 秒）。/ Groups 06–08 run 8.5 s each (05, reading, 17 s).
const SCENES = [
  { at: 0, draw: sceneOpening },
  { at: 15, draw: sceneCore },
  { at: 36, draw: sceneHalves },
  { at: 58, draw: scenePanel },
  { at: 78, draw: sceneArch },
  { at: 100, draw: sceneGroup(GROUPS[0], 17) },
  { at: 117, draw: sceneGroup(GROUPS[1], 8.5) },
  { at: 125.5, draw: sceneGroup(GROUPS[2], 8.5) },
  { at: 134, draw: sceneGroup(GROUPS[3], 8.5) },
  { at: 142.5, draw: sceneEink },
  { at: 160.5, draw: sceneStart },
  { at: 174.5, draw: sceneEnd },
];
const DUR = 182.5;
// 场景里的转场点（离线和墨水屏两半之间）。/ Cuts inside a scene (between the offline and e-ink halves).
const CUTS = SCENES.slice(1).map((s) => s.at).concat([151.5]);

function drawFilm(ctx, t) {
  ground(ctx);
  let i = SCENES.length - 1;
  while (i > 0 && t < SCENES[i].at) i--;
  SCENES[i].draw(ctx, t - SCENES[i].at);
  CUTS.forEach((c, k) => { if (t > c - 0.5 && t < c + 0.5) wipe(ctx, t - (c - 0.5), k % 2 ? -1 : 1); });
}

const IMAGES = ["icon", "app_promo_apps_before", "app_promo_apps_after", ...STORE_APPS.map(([n]) => "icon:" + n), "host:android-main.png", "app_promo_home", "app_promo_feed", "app_promo_reader", "app_promo_reader_big", "app_promo_store",
  "app_promo_detail", "app_promo_hello", "app_boot_splash", "home_100", "home_115", "home_130", "text_100", "text_115", "text_130",
  ...OPEN_ICONS.map((n) => "icon:" + n), ...CORE_APPS.map(([n]) => "icon:" + n), "icon:app",
  ...GROUPS.flatMap((g) => g.apps.flatMap((a) => a.screens))];
startPlayer({ dur: DUR, fade: 4, draw: drawFilm, images: IMAGES });
