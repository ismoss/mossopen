// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// TreaderOS 应用宿主入口：一个端口同时提供设备接口 /v1 和管理面板 /panel。配置来自环境变量（见 .env.example）。
// TreaderOS app host entry: one port serves the device API /v1 and the panel /panel. Configuration comes from the
// environment (see .env.example).

import { existsSync, readFileSync } from "node:fs";
import { createServer } from "node:http";
import { extname, join, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";
import { deviceApi } from "./api-device.js";
import { AppStore } from "./appstore.js";
import { BrowserService, VNC_PORT } from "./browser.js";
import { WebViewBrowser } from "./browser-webview.js";
import { bridge } from "./vnc-proxy.js";
import { panelApi } from "./api-panel.js";
import { Devices } from "./devices.js";
import { HttpError, json } from "./http.js";
import { panelLang, t } from "./i18n.js";
import { loadKeys } from "./keys.js";
import { migrate } from "./layout.js";
import { Lan } from "./lan.js";
import { Logs } from "./logs.js";
import { Runner } from "./runner.js";
import { Scheduler } from "./scheduler.js";
import { Settings } from "./settings.js";
import { Store } from "./store.js";
import { Tunnel, viaTunnel } from "./tunnel.js";

export const VERSION = "0.4.15";
const PANEL_DIR = fileURLToPath(new URL("../panel/", import.meta.url));
const NOVNC_DIR = fileURLToPath(new URL("../node_modules/@novnc/novnc/", import.meta.url));
const TYPES = { ".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8", ".css": "text/css; charset=utf-8", ".json": "application/json; charset=utf-8" };

// 应用的中文名（manifest.name 可以是字符串或 {zh, en}），没有就用 id。/ An app's Chinese name (manifest.name is a
// string or {zh, en}), else its id.
function appName(manifest, id) {
  const n = manifest?.name;
  return String((n && typeof n === "object" ? n.zh || n.en : n) || id);
}

export function createHost({ dataDir, adminPassword, port = Number(process.env.PORT || 8090) }) {
  const layout = migrate(dataDir, (msg) => console.log(msg));
  const keys = loadKeys(layout.host);
  const store = new Store(layout, keys);
  const settings = new Settings(layout);
  const logs = new Logs(layout);
  const devices = new Devices(layout.host);
  // 安卓宿主（TOS_WEBVIEW=1）用 App 里的 WebView 当浏览器。/ The Android host (TOS_WEBVIEW=1) uses the app's WebView as
  // the browser.
  const browser = process.env.TOS_WEBVIEW === "1"
    ? new WebViewBrowser(layout, logs, {
        nameOf: (id) => appName(store.current(id)?.manifest, id),
        namesOf: (id) => {
          const n = store.current(id)?.manifest?.name;
          return n && typeof n === "object" ? n : null;
        },
      })
    : new BrowserService(layout, logs);
  browser.priorityOf = (id) => store.priority(id);
  const runner = new Runner(store, settings, logs, browser);
  const tunnel = new Tunnel(layout.host, port, logs, { envToken: process.env.TUNNEL_TOKEN || "" });
  const scheduler = new Scheduler({ store, settings, runner, logs, layout, tickMs: Number(process.env.SCHEDULE_TICK_MS || 30000) });
  const lan = new Lan(layout.host, logs);
  const appstore = new AppStore({ store, runner, logs, layout });
  const ctx = { store, settings, logs, devices, runner, keys, adminPassword, browser, layout, tunnel, scheduler, lan, appstore };
  const device = deviceApi(ctx);
  const panel = panelApi(ctx);

  const handle = async (req, res) => {
    const path = new URL(req.url, "http://host").pathname;
    try {
      if (path === "/healthz") return json(res, 200, { ok: true, version: VERSION });
      // 面板只在局域网用：从隧道进来的只能用设备接口。/ The panel is LAN only: tunnel requests reach the device API
      // alone.
      if (viaTunnel(req) && !path.startsWith("/v1/")) throw new HttpError(403, t(panelLang(req), "面板只能在局域网打开 / the panel is LAN only"));

      if (path === "/" || path === "/panel") {
        res.writeHead(302, { Location: "/panel/" });
        return res.end();
      }
      if (path.startsWith("/v1/") && (await device(req, res, path))) return;
      if (path.startsWith("/panel/api/") && (await panel(req, res, path))) return;
      // 远程画面用的 noVNC（npm 包里的原始 ES 模块）。/ noVNC for the remote screen (the npm package's ES modules).
      if (path.startsWith("/panel/novnc/") && req.method === "GET") {
        const file = resolve(NOVNC_DIR, decodeURIComponent(path.slice("/panel/novnc/".length)));
        if (!file.startsWith(NOVNC_DIR) || !file.endsWith(".js") || !existsSync(file)) throw new HttpError(404, "not found");
        res.writeHead(200, { "Content-Type": TYPES[".js"], "Cache-Control": "max-age=86400" });
        return res.end(readFileSync(file));
      }
      if (path.startsWith("/panel/") && req.method === "GET") {
        const name = path === "/panel/" ? "index.html" : path.slice("/panel/".length);
        if (!/^[\w.-]+$/.test(name)) throw new HttpError(404, "not found");
        let data;
        try {
          data = readFileSync(join(PANEL_DIR, name));
        } catch {
          throw new HttpError(404, "not found");
        }
        res.writeHead(200, {
          "Content-Type": TYPES[extname(name)] || "application/octet-stream",
          "Content-Security-Policy": "default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; connect-src 'self' ws: wss:",
          "X-Frame-Options": "DENY",
        });
        return res.end(data);
      }
      throw new HttpError(404, "not found");
    } catch (e) {
      const status = e instanceof HttpError ? e.status : 500;
      if (status === 500) logs.add("_host", "error", `${req.method} ${path}: ${e.stack || e}`);
      if (!res.headersSent) json(res, status, { error: status === 500 ? "internal error" : e.message, ...(e.extra || {}) });
      else res.end();
    }
  };
  const server = createServer(handle);
  // 局域网 HTTPS 和主端口一起开，用同一套处理（它自己只放设备接口）。/ The LAN HTTPS listener opens with the main
  // port and uses the same handling (it lets through the device API only).
  server.on("listening", () => lan.start(handle));

  // 远程画面：WebSocket 升级到 /panel/api/vnc，登录过面板才转给 x11vnc。/ The remote screen: a WebSocket upgrade on
  // /panel/api/vnc, relayed to x11vnc only after the panel sign-in.
  server.on("upgrade", async (req, socket) => {
    const path = new URL(req.url, "http://host").pathname;
    if (path !== "/panel/api/vnc" || viaTunnel(req) || !panel.signedIn(req)) {
      socket.end("HTTP/1.1 401 Unauthorized\r\n\r\n");
      return;
    }
    try {
      if (!browser.available()) throw new Error("no browser");
      await browser.startScreen();
    } catch (e) {
      socket.end("HTTP/1.1 503 Service Unavailable\r\n\r\n");
      return;
    }
    browser.viewers++;
    bridge(req, socket, VNC_PORT, () => {
      browser.viewers = Math.max(0, browser.viewers - 1);
      browser.last = Date.now();
    });
  });

  // 手机传一本几百 MB 的漫画在慢 Wi-Fi 上要十几分钟：整个请求最长 2 小时（Node 默认 5 分钟），请求头仍是 60 秒。
  // A phone sending a comic of a few hundred MB over slow Wi-Fi takes many minutes: allow a whole request up to two
  // hours (Node's default is five minutes); headers still get 60 seconds.
  server.requestTimeout = 2 * 3600e3;

  return {
    server,
    ...ctx,
    close: () =>
      new Promise((r) => {
        browser.close();
        scheduler.close();
        runner.close();
        tunnel.stop();
        lan.stop();
        server.close(r);
        server.closeAllConnections?.();
      }),
  };
}

if (process.argv[1] && fileURLToPath(import.meta.url) === process.argv[1]) {
  const port = Number(process.env.PORT || 8090);
  const dataDir = process.env.DATA_DIR || "/data";
  if (!process.env.ADMIN_PASSWORD) console.warn("ADMIN_PASSWORD is not set: the panel stays locked until it is.");
  const host = createHost({ dataDir, adminPassword: process.env.ADMIN_PASSWORD, port });
  host.server.listen(port, () => {
    console.log(`TreaderOS host ${VERSION} on :${port}, data in ${dataDir}`);
    host.tunnel.apply();
  });
  const stop = () => host.close().then(() => process.exit(0));
  process.on("SIGTERM", stop);
  process.on("SIGINT", stop);
}
