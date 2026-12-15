// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 应用商店：面板上的“应用商店”标签用它。商店就是项目网页（Pages 工作流用 tools/store.py 生成）：<网页>/store/apps.json
// 列出每个应用的 id、版本、内容哈希前 16 位和 .tpk 地址，地址都相对网页根目录。
//   - 列表：打开标签时读一次，只读不装。
//   - 安装：按 id 下载 .tpk，核对内容哈希、id、版本都和列表一致，再走和手动上传同一个 Store.install()。
//   - 检查更新：只有点了才做。宿主上装着、id 也在商店里的应用，商店版本更高才更新；宿主上的更高（自己传的开发版）
//     不降级，版本一样内容不同（自己改过的）不覆盖，商店里没有的 id 完全不动。
// 宿主只在面板要求时访问商店，不定时检查。商店地址可以换成镜像（网页的同样布局），存在 host/appstore.json。
// The app store, behind the panel's App store tab. The store is the project site (built by the Pages workflow with
// tools/store.py): <site>/store/apps.json lists each app's id, version, first 16 hex of the content hash and its .tpk
// address, all relative to the site root.
//   - List: read once when the tab opens; nothing is installed.
//   - Install: download the .tpk by id, check that the content hash, id and version match the list, then use the same
//     Store.install() as a manual upload.
//   - Check for updates: only when asked. Installed apps whose id is in the store are updated when the store's version
//     is higher; a higher version on the host (your own build) is never downgraded, the same version with different
//     content (your own change) is not overwritten, and ids not in the store are never touched.
// The host reaches the store only when the panel asks; there is no scheduled check. The address can point at a mirror
// (same layout as the site) and is kept in host/appstore.json.

import { existsSync, readFileSync, renameSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { t } from "./i18n.js";
import { PackageError, RUNTIME_VERSION, readPackage } from "./pkg.js";

export const DEFAULT_SOURCE = "https://ismoss.github.io/mossopen/";
const LIST_PATH = "store/apps.json";
const LIST_MAX = 4 * 1024 * 1024;
// 和面板手动上传的上限一样。/ The same limit as a manual upload in the panel.
const PKG_MAX = 12 * 1024 * 1024;
const ICON_MAX = 512 * 1024;
const TIMEOUT_MS = 30000;
const ID_RE = /^[a-z0-9_.-]{3,64}$/;

export class StoreError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

// 版本号比较：按点分段，每段数字比数字，否则比字符串。正数表示 a 更新。/ Compare versions dot by dot, numbers as
// numbers and anything else as text. Positive means a is newer.
export function compareVersions(a, b) {
  const pa = String(a || "").split("."), pb = String(b || "").split(".");
  for (let i = 0; i < Math.max(pa.length, pb.length); i++) {
    const x = pa[i] ?? "0", y = pb[i] ?? "0";
    const nx = /^\d+$/.test(x), ny = /^\d+$/.test(y);
    const d = nx && ny ? Number(x) - Number(y) : x < y ? -1 : x > y ? 1 : 0;
    if (d) return d > 0 ? 1 : -1;
  }
  return 0;
}

// 商店里的应用和宿主上的比：none 没装、same 一样、update 商店更新、newer 宿主更新、modified 版本一样内容不同。
// A store app against the host's: none (not installed), same, update (store newer), newer (host newer) or modified (same
// version, different content).
export function compareInstalled(app, cur) {
  if (!cur) return "none";
  if (cur.short === app.hash) return "same";
  const d = compareVersions(app.version, cur.manifest?.version || "");
  return d > 0 ? "update" : d < 0 ? "newer" : "modified";
}

function normalizeSource(url, lang = "zh") {
  let u;
  try {
    u = new URL(String(url || "").trim());
  } catch {
    throw new StoreError(400, t(lang, "商店地址不是有效的网址 / the store address is not a valid URL"));
  }
  if (u.protocol !== "https:" && u.protocol !== "http:") throw new StoreError(400, t(lang, "商店地址只能是 http 或 https / http or https only"));
  u.hash = "";
  u.search = "";
  if (!u.pathname.endsWith("/")) u.pathname += "/";
  return u.href;
}

export class AppStore {
  constructor({ store, runner, logs, layout, fetchImpl = globalThis.fetch }) {
    this.store = store;
    this.runner = runner;
    this.logs = logs;
    this.file = join(layout.host, "appstore.json");
    this.fetch = fetchImpl;
    this.list = null;
    this.icons = new Map();
    this.busy = null;
  }

  source() {
    try {
      if (existsSync(this.file)) return normalizeSource(JSON.parse(readFileSync(this.file, "utf8")).source || DEFAULT_SOURCE);
    } catch {}
    return DEFAULT_SOURCE;
  }

  // 改商店地址；空的就回到默认。lang 是报错的语言（面板的）。/ Change the store address; empty goes back to the
  // default. lang is the language for errors (the panel's); the same holds for the methods below.
  setSource(url, lang = "zh") {
    const source = String(url || "").trim() ? normalizeSource(url, lang) : DEFAULT_SOURCE;
    const tmp = this.file + ".tmp";
    writeFileSync(tmp, JSON.stringify({ source }, null, 2));
    renameSync(tmp, this.file);
    this.list = null;
    this.icons.clear();
    this.logs.add("_host", "info", `app store address set to ${source}`);
    return source;
  }

  async get(url, max, what, lang = "zh") {
    let r;
    try {
      r = await this.fetch(url, { signal: AbortSignal.timeout(TIMEOUT_MS), redirect: "follow" });
    } catch (e) {
      throw new StoreError(502, t(lang, "连不上商店（{what}）：{error} / cannot reach the store", { what, error: e.message }));
    }
    if (!r.ok) throw new StoreError(502, t(lang, "商店返回 {status}（{what}） / the store answered {status}", { status: r.status, what }));
    const len = Number(r.headers.get("content-length") || 0);
    if (len > max) throw new StoreError(502, t(lang, "{what} 太大 / too large", { what }));
    const buf = Buffer.from(await r.arrayBuffer());
    if (buf.length > max) throw new StoreError(502, t(lang, "{what} 太大 / too large", { what }));
    return buf;
  }

  // 读商店列表（每次都重新读）。只留认得的应用：id 合法、有版本、哈希是 16 位十六进制、有下载地址。/ Read the store list
  // (fresh each time). Only well-formed entries stay: a valid id, a version, a 16-hex hash and a download address.
  async catalog(lang = "zh") {
    const source = this.source();
    const buf = await this.get(new URL(LIST_PATH, source).href, LIST_MAX, "apps.json", lang);
    let data;
    try {
      data = JSON.parse(buf.toString("utf8"));
    } catch {
      throw new StoreError(502, t(lang, "商店列表不是合法的 JSON / the store list is not valid JSON"));
    }
    const apps = (Array.isArray(data?.apps) ? data.apps : []).filter((a) =>
      a && typeof a.id === "string" && ID_RE.test(a.id) && a.version !== undefined && /^[0-9a-f]{16}$/.test(a.hash || "") &&
      typeof a.download === "string");
    this.list = { source, generated: data?.generated || "", apps, at: Date.now() };
    return this.list;
  }

  // 列表加上宿主上的安装状态，给面板显示。/ The list with each app's state on this host, for the panel.
  async overview(lang = "zh") {
    const { source, generated, apps } = await this.catalog(lang);
    return {
      source,
      generated,
      defaultSource: DEFAULT_SOURCE,
      apps: apps.map((a) => {
        const cur = this.store.current(a.id);
        return {
          id: a.id,
          name: a.name,
          description: a.description,
          version: String(a.version),
          source: a.source === "community" ? "community" : "official",
          author: a.author || "",
          host: !!a.host,
          permissions: Array.isArray(a.permissions) ? a.permissions.map(String) : [],
          hosts: Array.isArray(a.hosts) ? a.hosts.map(String) : [],
          size: Number(a.size) || 0,
          code: typeof a.code === "string" && /^https:\/\//.test(a.code) ? a.code : "",
          runtime: Number(a.runtime || 1),
          tooNew: Number(a.runtime || 1) > RUNTIME_VERSION,
          state: compareInstalled(a, cur),
          installed: cur ? cur.manifest?.version || "" : "",
        };
      }),
    };
  }

  // 下载并核对一个应用的包。/ Download and check one app's package.
  async fetchPackage(a, source, lang = "zh") {
    const buf = await this.get(new URL(a.download, source).href, PKG_MAX, t(lang, "{id} 的应用包", { id: a.id }), lang);
    let pkg;
    try {
      pkg = readPackage(buf, lang);
    } catch (e) {
      if (e instanceof PackageError) throw new StoreError(422, t(lang, "{id}：{error}", { id: a.id, error: e.message }));
      throw e;
    }
    if (pkg.manifest.id !== a.id) throw new StoreError(422, t(lang, "{id}：包里的 id 是 {got}，和商店列表不一致", { id: a.id, got: pkg.manifest.id }));
    if (pkg.short !== a.hash) throw new StoreError(422, t(lang, "{id}：下载的包内容哈希对不上商店列表，没有安装", { id: a.id }));
    if (String(pkg.manifest.version || "") !== String(a.version)) throw new StoreError(422, t(lang, "{id}：包里的版本和商店列表不一致", { id: a.id }));
    return buf;
  }

  installBuffer(buf, how) {
    const r = this.store.install(buf);
    this.runner.stop(r.id);
    this.logs.add(r.id, "info", `${how} ${r.version} (${r.short}) from the app store`);
    return r;
  }

  // 一次只做一件事（安装或检查更新）。/ One operation at a time (an install or an update check).
  // what：install 或 update。/ what: install or update.
  async exclusive(what, fn, lang = "zh") {
    if (this.busy) throw new StoreError(409, this.busy === "install" ? t(lang, "正在安装，稍后再试 / busy") : t(lang, "正在检查更新，稍后再试 / busy"));
    this.busy = what;
    try {
      return await fn();
    } finally {
      this.busy = null;
    }
  }

  // 从商店装一个应用（已经装了也会装成商店的这一版）。/ Install one app from the store (an installed one becomes the
  // store's version).
  install(id, lang = "zh") {
    return this.exclusive("install", async () => {
      const { source, apps } = await this.catalog(lang);
      const a = apps.find((x) => x.id === id);
      if (!a) throw new StoreError(404, t(lang, "商店里没有这个应用 / not in the store"));
      if (Number(a.runtime || 1) > RUNTIME_VERSION) throw new StoreError(409, t(lang, "这个应用要更新宿主才能装 / needs a newer host"));
      const r = this.installBuffer(await this.fetchPackage(a, source, lang), "installed");
      return { id: r.id, name: r.name, version: r.version, short: r.short, upgraded: r.upgraded };
    }, lang);
  }

  // 检查更新：把装着的商店应用更新到商店的最新版，一个失败不影响别的。/ Check for updates: bring installed store apps to
  // the store's latest; one failure does not stop the rest.
  updateAll(lang = "zh") {
    return this.exclusive("update", async () => {
      const { source, apps } = await this.catalog(lang);
      const out = { updated: [], skipped: [], failed: [], upToDate: 0 };
      for (const a of apps) {
        const cur = this.store.current(a.id);
        if (!cur) continue;
        const name = cur.name || a.id;
        const from = cur.manifest?.version || "";
        const state = compareInstalled(a, cur);
        if (state === "same") out.upToDate++;
        else if (state === "newer") out.skipped.push({ id: a.id, name, why: t(lang, "宿主上的 {from} 比商店的 {to} 新，不降级", { from, to: a.version }) });
        else if (state === "modified") out.skipped.push({ id: a.id, name, why: t(lang, "版本都是 {from}，但内容和商店不同（改过），不覆盖", { from }) });
        else if (Number(a.runtime || 1) > RUNTIME_VERSION) out.skipped.push({ id: a.id, name, why: t(lang, "{version} 要更新宿主才能装", { version: a.version }) });
        else {
          try {
            this.installBuffer(await this.fetchPackage(a, source, lang), "updated to");
            out.updated.push({ id: a.id, name, from, to: String(a.version) });
          } catch (e) {
            out.failed.push({ id: a.id, name, error: e.message });
            this.logs.add(a.id, "warn", `app store update to ${a.version} failed: ${e.message}`);
          }
        }
      }
      this.logs.add("_host", "info", `app store update check: ${out.updated.length} updated, ${out.skipped.length} skipped, ${out.failed.length} failed, ${out.upToDate} up to date`);
      return out;
    }, lang);
  }


  // 商店里的图标，经宿主转给面板（面板的内容安全策略只许本站图片）。/ A store icon relayed to the panel (the panel's
  // content security policy allows same-origin images only).
  async icon(id) {
    if (this.icons.has(id)) return this.icons.get(id);
    const list = this.list && Date.now() - this.list.at < 3600e3 ? this.list : await this.catalog();
    const a = list.apps.find((x) => x.id === id);
    if (!a || typeof a.icon !== "string" || !/\.png$/i.test(a.icon)) throw new StoreError(404, "no icon");
    const buf = await this.get(new URL(a.icon, list.source).href, ICON_MAX, "icon");
    if (buf.length < 8 || buf.readUInt32BE(0) !== 0x89504e47) throw new StoreError(502, "icon is not a PNG");
    if (this.icons.size > 200) this.icons.clear();
    this.icons.set(id, buf);
    return buf;
  }
}
