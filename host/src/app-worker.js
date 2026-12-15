// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 一个应用一个版本一个 worker：加载这个版本的 server.js，按主线程的请求调用它导出的函数，传入统一的 ctx。
// ctx 只能访问本应用的数据目录和 manifest 里声明的外部域名。worker 不是安全沙箱：宿主只运行管理员自己装的应用。
// One worker per app version: loads that version's server.js and calls its exported functions on request from the
// main thread, passing the shared ctx. ctx reaches only the app's own data folder and the hosts declared in the
// manifest. A worker is not a security sandbox: the host runs only apps the admin installed.

import { spawn } from "node:child_process";
import { createHash, randomBytes } from "node:crypto";
import { existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { join, resolve, sep } from "node:path";
import { pathToFileURL } from "node:url";
import { parentPort, workerData } from "node:worker_threads";
import { blobStore } from "./blob-store.js";
import { frameApi } from "./frame.js";
import { comicPages, grayJpeg, imageSize, StripPager } from "./image.js";
import { appTranslator, normLang } from "./i18n.js";
import { ZipFile, zipStored } from "./zip.js";

const { id, codeDir, dataDir, pythonDir, hosts, settingHosts, functions, panelFunctions, scheduleFunctions, uploadFunctions } = workerData;
// 谁能调哪些函数：设备只能调 remote.functions，面板调 panel.functions（含 panel），定时任务调 schedule 里列的。
// Who may call what: devices only remote.functions, the panel panel.functions (with panel), the schedule its own.
// 手机上传的文件收完后，宿主调 manifest.upload.functions 里的函数。/ After a phone upload is received the host calls a
// function listed in manifest.upload.functions.
const ALLOWED = { device: functions || [], panel: panelFunctions || [], schedule: scheduleFunctions || [], upload: uploadFunctions || [] };
let settings = workerData.settings;

const log = (level, args) =>
  parentPort.postMessage({ type: "log", level, msg: args.map((a) => (typeof a === "string" ? a : JSON.stringify(a))).join(" ") });

// manifest.server.settingHosts 列出的设置项（填的是网址，比如用户自己的服务器地址）也放行它的主机名。
// The settings named in manifest.server.settingHosts (holding URLs such as the user's own server) allow their host
// names too.
function settingHostnames() {
  const out = [];
  for (const key of settingHosts || []) {
    try {
      out.push(new URL(String(settings[key] || "")).hostname);
    } catch {
      // 没填或填错：不放行。/ Unset or malformed: nothing allowed.
    }
  }
  return out;
}

// hosts 里写 "*" 的应用（比如用户自己导入书源、网站事先不知道的阅读类应用）能访问任何网站；商店和面板会标出来。
// An app whose hosts include "*" (say a reader whose user imports their own book sources, sites unknown in advance)
// may reach any site; the store and the panel say so.
function allowedHost(hostname) {
  if ((hosts || []).includes("*")) return true;
  if (settingHostnames().includes(hostname)) return true;
  return (hosts || []).some((h) => hostname === h || hostname.endsWith("." + h));
}

function inside(base, name) {
  const p = resolve(base, name);
  if (p !== base && !p.startsWith(base + sep)) throw new Error("path escapes the app folder: " + name);
  return p;
}

function writeAtomic(file, data) {
  writeFileSync(file + ".tmp", data);
  renameSync(file + ".tmp", file);
}

// kv：一个 JSON 文件，写的时候整份替换。/ kv: one JSON file, replaced whole on write.
const kvFile = join(dataDir, "kv.json");
let kv = null;
function kvLoad() {
  if (kv === null) kv = existsSync(kvFile) ? JSON.parse(readFileSync(kvFile, "utf8")) : {};
  return kv;
}
function kvSave() {
  mkdirSync(dataDir, { recursive: true });
  writeAtomic(kvFile, JSON.stringify(kv));
}

const filesDir = join(dataDir, "files");
const running = new Set();
let cdp = null;
const WEBVIEW = process.env.TOS_WEBVIEW === "1";
const PAGE_EVENTS = ["request", "response", "requestfinished", "requestfailed", "console", "dialog", "download", "popup",
  "framenavigated", "frameattached", "framedetached", "load", "domcontentloaded", "websocket", "pageerror", "filechooser"];

// Playwright 连上浏览器时会发 Browser.setDownloadBehavior；新版安卓 WebView 不管浏览器上下文，直接回“Browser context
// management is not supported”，整个连接就失败了（微读在安卓宿主上下不了书）。应用都不靠浏览器下载文件，这条失败就当成功。
// 只在安卓宿主的 worker 里打这个补丁。/ On connect Playwright sends Browser.setDownloadBehavior; newer Android WebViews
// manage no browser contexts and answer "Browser context management is not supported", which fails the whole connect
// (WeRead could not download on the Android host). No app relies on browser downloads, so that one failure is treated
// as success. Patched only in the Android host's workers.
let webviewPatched = false;
async function tolerateWebViewDownloads() {
  if (webviewPatched) return;
  webviewPatched = true;
  const { createRequire } = await import("node:module");
  const { dirname } = await import("node:path");
  const require = createRequire(import.meta.url);
  // 包的 exports 不开放内部文件，按绝对路径取，和 Playwright 自己用的是同一个模块实例。/ The package exports hide
  // internal files, so load it by absolute path; it is the same module instance Playwright itself uses.
  const base = dirname(require.resolve("playwright-core/package.json"));
  const { CRSession } = require(join(base, "lib", "server", "chromium", "crConnection.js"));
  const send = CRSession.prototype.send;
  CRSession.prototype.send = function (method, params) {
    const sent = send.call(this, method, params);
    if (method !== "Browser.setDownloadBehavior") return sent;
    return sent.catch((e) => {
      if (!/Browser context management is not supported/i.test(String(e?.message || e))) throw e;
      return {};
    });
  };
}

/* ---- Python ---- */

const PYTHON = process.env.PYTHON || "python3";

// 跑一个命令，收齐输出；超时就杀掉。/ Run a command and collect its output; kill it on timeout.
function exec(cmd, args, { cwd, input, timeoutMs = 120000, env } = {}) {
  return new Promise((resolve, reject) => {
    const p = spawn(cmd, args, { cwd, env: { ...process.env, ...env }, stdio: ["pipe", "pipe", "pipe"] });
    const out = [], err = [];
    let size = 0;
    p.stdout.on("data", (d) => {
      size += d.length;
      if (size <= 64 * 1024 * 1024) out.push(d);
    });
    p.stderr.on("data", (d) => err.length < 2000 && err.push(d));
    const timer = setTimeout(() => p.kill("SIGKILL"), timeoutMs);
    p.on("error", (e) => {
      clearTimeout(timer);
      reject(Object.assign(new Error(`${cmd} 跑不起来：${e.message}`), { code: 503 }));
    });
    p.on("close", (code, signal) => {
      clearTimeout(timer);
      resolve({ code: signal ? -1 : code, stdout: Buffer.concat(out), stderr: Buffer.concat(err).toString("utf8").slice(-8000) });
    });
    p.stdin.end(input === undefined ? undefined : Buffer.isBuffer(input) ? input : Buffer.from(String(input)));
  });
}

let pyReady = null;

// 有 requirements.txt 就在 Apps/<id>/python/venv 建虚拟环境装依赖（内容变了才重装），没有就用系统的 python3。
// With a requirements.txt, build a virtual environment in Apps/<id>/python/venv and install it (again only when it
// changes); without one, use the system python3.
function pythonReady() {
  if (pyReady) return pyReady;
  pyReady = (async () => {
    const req = join(codeDir, "requirements.txt");
    if (!existsSync(req)) return PYTHON;
    const venv = join(pythonDir, "venv");
    const bin = join(venv, "bin", "python");
    const want = createHash("sha256").update(readFileSync(req)).digest("hex");
    const stamp = join(pythonDir, "requirements.sha256");
    if (existsSync(bin) && existsSync(stamp) && readFileSync(stamp, "utf8") === want) return bin;
    mkdirSync(pythonDir, { recursive: true });
    if (!existsSync(bin)) {
      const v = await exec(PYTHON, ["-m", "venv", venv], { timeoutMs: 120000 });
      if (v.code) throw new Error("建不了 Python 虚拟环境：" + v.stderr);
    }
    log("info", ["installing Python requirements"]);
    const pip = await exec(bin, ["-m", "pip", "install", "--disable-pip-version-check", "--no-input", "-r", req], {
      timeoutMs: 15 * 60000,
    });
    if (pip.code) throw new Error("装不上 Python 依赖：" + pip.stderr.slice(-1500));
    writeFileSync(stamp, want);
    return bin;
  })().catch((e) => {
    pyReady = null;
    throw e;
  });
  return pyReady;
}
let browserSeq = 0;
const browserWaits = new Map();

function acquireBrowser() {
  const reqId = ++browserSeq;
  return new Promise((resolve, reject) => {
    browserWaits.set(reqId, { resolve, reject });
    parentPort.postMessage({ type: "browser-acquire", reqId });
  });
}
const blobsDir = join(dataDir, "blobs");
const blobs = blobStore(blobsDir);
// 短期 blob 没人再存东西时也定时清。/ Sweep short-lived blobs on a timer too, for when nothing new is stored.
setInterval(() => {
  try {
    blobs.sweep(true);
  } catch {}
}, 5 * 60e3).unref();

const translate = appTranslator(codeDir);

const ctx = {
  settings: () => settings,
  secret: (key) => settings[key],
  log: (...a) => log("info", a),
  warn: (...a) => log("warn", a),
  // 只许访问声明过的主机；重定向自己跟（最多 5 次），每一跳都再查一遍主机。/ Only declared hosts; redirects are
  // followed here (at most five), checking the host again at every hop.
  async fetch(url, opts = {}) {
    for (let hop = 0; ; hop++) {
      const u = new URL(url);
      if (!["http:", "https:"].includes(u.protocol) || !allowedHost(u.hostname)) {
        throw new Error(`fetch blocked: ${u.hostname} is not in manifest.server.hosts`);
      }
      const r = await fetch(url, { ...opts, redirect: "manual" });
      const loc = r.headers.get("location");
      if (![301, 302, 303, 307, 308].includes(r.status) || !loc || opts.redirect === "manual") return r;
      if (hop >= 5) throw new Error("too many redirects");
      url = new URL(loc, url).href;
      if (r.status === 303) opts = { ...opts, method: "GET", body: undefined };
    }
  },
  kv: {
    get: async (key) => kvLoad()[key],
    set: async (key, value) => {
      kvLoad()[key] = value;
      kvSave();
    },
    delete: async (key) => {
      delete kvLoad()[key];
      kvSave();
    },
    keys: async () => Object.keys(kvLoad()),
  },
  files: {
    read: async (name) => readFileSync(inside(filesDir, name)),
    write: async (name, data) => {
      const p = inside(filesDir, name);
      mkdirSync(resolve(p, ".."), { recursive: true });
      writeAtomic(p, data);
    },
    list: async () => (existsSync(filesDir) ? readdirSync(filesDir, { recursive: true }) : []),
    remove: async (name) => rmSync(inside(filesDir, name), { force: true }),
  },
  blob: {
    // 存二进制，按内容哈希去重；返回给设备的引用。opts.ttl（秒）给了就是短期 blob，到期自动删（见 blob-store.js）。
    // Store binary data deduplicated by hash; returns the reference handed to devices. With opts.ttl (seconds) it is
    // short-lived and removed once expired (see blob-store.js).
    put: (data, type, opts) => blobs.put(data, type, opts),
    // 删掉不再用的 blob（比如书更新后旧的那一版）。/ Remove a blob no longer used (say the old copy after a book update).
    remove: (ref) => blobs.remove(ref),
  },
  // 远程画面：按设备保存上一帧，commit 时转灰度、diff、编码成 TFRM 存成短期 blob（见 frame.js）。/ Remote frame:
  // keeps the last frame per device; commit grays, diffs and encodes TFRM into a short-lived blob (see frame.js).
  frame: frameApi((data, type, opts) => blobs.put(data, type, opts)),
  // 图片处理（sharp）：转灰度 JPEG；竖长条按分镜空白切成一屏一页。/ Image processing (sharp): gray JPEGs; tall
  // strips cut into one page per screen in the panel gutters.
  image: {
    gray: (data, opts) => grayJpeg(data, opts),
    size: (data) => imageSize(data),
    stripPager: (opts) => new StripPager(opts),
    // 漫画图：灰度、切白边、拆跨页、缩进屏幕（见 image.js comicPages）。/ A comic image: gray, trimmed, spreads split,
    // fitted to the screen (see comicPages in image.js).
    comicPages: (data, opts) => comicPages(data, opts),
  },
  // 按需读 files/ 下的一个大 ZIP：{entries: [{name, size}], read(条目或名字), close()}。/ Read a large ZIP under files/
  // on demand: {entries: [{name, size}], read(entry or name), close()}.
  unzipFile(name) {
    const z = new ZipFile(inside(filesDir, name));
    return { entries: z.entries.map((e) => ({ ...e })), read: (e) => z.read(e), close: () => z.close() };
  },
  // 打一个不压缩的 ZIP（CBZ 用）：files 是 {名字: 内容} 或 [[名字, 内容]]。/ Pack an uncompressed ZIP (for CBZ):
  // files is {name: content} or [[name, content]].
  zip: (files) => zipStored(Array.isArray(files) ? files : Object.entries(files)),
  // 手机上传链接：建一个一次性口令（默认 30 分钟、最多 1 GB、只收列出的扩展名），设备把 ctx.device.base + path 做成
  // 二维码给手机扫。手机传完，文件放在 files/uploads/<口令><扩展名>，宿主再调 fn（须列在 manifest.upload.functions）。
  // Phone upload links: make a one-time token (30 minutes, at most 1 GB and only the listed extensions by default); the
  // device turns ctx.device.base + path into a QR code for a phone. Once received, the file sits at
  // files/uploads/<token><ext> and the host calls fn (listed in manifest.upload.functions).
  // 可选 text: {label, placeholder}：页面上多一个文本框，提交的文字存成 files/uploads/<口令>.txt，fn 收到 text: true；
  // 可选 check: {label, value}：多一个勾选框，fn 收到 check: true/false。/ Optional text: {label, placeholder} adds a text
  // box whose text is saved as files/uploads/<token>.txt, with text: true passed to fn; optional check: {label, value}
  // adds a checkbox, passed to fn as check: true/false.
  upload: {
    async create({ fn, minutes = 30, maxMB = 1024, exts = [".cbz"], title = "", text = null, check = null } = {}) {
      if (!(uploadFunctions || []).includes(fn)) throw new Error("upload function not declared in manifest.upload.functions: " + fn);
      const token = randomBytes(16).toString("hex");
      const file = join(filesDir, "uploads", "tokens.json");
      mkdirSync(join(filesDir, "uploads"), { recursive: true });
      let all = {};
      try {
        all = JSON.parse(readFileSync(file, "utf8"));
      } catch {}
      const now = Date.now();
      for (const [k, v] of Object.entries(all)) if (v.expires < now) delete all[k];
      all[token] = {
        fn,
        expires: now + Math.max(1, Math.min(24 * 60, Number(minutes) || 30)) * 60e3,
        maxBytes: Math.max(1, Math.min(8192, Number(maxMB) || 1024)) * 1048576,
        exts: (Array.isArray(exts) ? exts : [".cbz"]).map((e) => String(e).toLowerCase()).slice(0, 8),
        title: String(title).slice(0, 80),
      };
      if (text && typeof text === "object") all[token].text = { label: String(text.label || "").slice(0, 120), placeholder: String(text.placeholder || "").slice(0, 200) };
      if (check && typeof check === "object") all[token].check = { label: String(check.label || "").slice(0, 120), value: !!check.value };
      writeAtomic(file, JSON.stringify(all));
      return { token, path: "/v1/apps/" + id + "/up/" + token, expires: all[token].expires };
    },
  },
  // 后台任务：调用返回后接着跑（比如转一话漫画要几分钟），在跑的时候 worker 不会因为空闲被关掉。同一个 key 同时只跑
  // 一个，返回是否新开了。/ A background task that keeps running after the call returns (say a comic episode taking
  // minutes); the worker is not closed for idleness while it runs. One task per key at a time; returns whether a new
  // one started.
  background(key, fn) {
    key = String(key);
    if (running.has(key)) return false;
    running.add(key);
    parentPort.postMessage({ type: "busy", delta: 1 });
    Promise.resolve()
      .then(fn)
      .catch((e) => log("error", [`background ${key}: ${e?.stack || e}`]))
      .finally(() => {
        running.delete(key);
        parentPort.postMessage({ type: "busy", delta: -1 });
      });
    return true;
  },
  isRunning: (key) => running.has(String(key)),
  // Python：跑包里的脚本，工作目录是应用自己的 data/files。run 给退出码和输出；json 从标准输入传 JSON、从标准输出读
  // JSON，退出码不是 0 就报错。/ Python: run a script from the package with the app's data/files as the working folder.
  // run gives the exit code and output; json passes JSON on stdin and reads JSON from stdout, throwing on a non-zero
  // exit.
  python: {
    ready: () => pythonReady().then(() => true),
    async run(script, args = [], { input, timeoutMs = 120000 } = {}) {
      const py = await pythonReady();
      const file = inside(codeDir, String(script));
      mkdirSync(filesDir, { recursive: true });
      const r = await exec(py, [file, ...args.map(String)], {
        cwd: filesDir,
        input,
        timeoutMs,
        env: { TOS_APP_ID: id, TOS_APP_DATA: dataDir, PYTHONIOENCODING: "utf-8", PYTHONUNBUFFERED: "1" },
      });
      return { code: r.code, stdout: r.stdout.toString("utf8"), stderr: r.stderr };
    },
    async json(script, value, opts) {
      const r = await ctx.python.run(script, [], { ...opts, input: JSON.stringify(value ?? null) });
      if (r.code !== 0) throw new Error(`${script} 失败（${r.code}）：${r.stderr.slice(-1000)}`);
      return JSON.parse(r.stdout || "null");
    },
  },
  // 共享浏览器：use(fn) 排队拿到浏览器后开一个新标签页交给 fn，用完关掉标签页、放开浏览器。一次只有一个应用在用。
  // needHuman(原因, {loginUrl}) 在面板上提示要人来做事，给了 loginUrl 面板上就有“去登录”（登录模式打开它），done() 清掉。
  // The shared browser: use(fn) queues for it, opens a new tab for fn, then closes the tab and lets go. One app at a
  // time. needHuman(reason, {loginUrl}) asks for a person on the panel; with loginUrl the panel offers "sign in" (login
  // mode opens it); done() clears it.
  browser: {
    async use(fn, { timeoutMs = 120000 } = {}) {
      const endpoint = await acquireBrowser();
      let page;
      try {
        // Node 在安卓上报 android，playwright-core 不认识会直接报错；它只用平台来找浏览器程序，这里连的是现成的
        // WebView，当成 linux 就行（只在安卓宿主的 worker 里）。/ Node reports android on Android, which playwright-core
        // rejects; it only uses the platform to find browser binaries, and here it attaches to an existing WebView, so
        // linux will do (only in the Android host's workers).
        if (WEBVIEW && process.platform === "android") Object.defineProperty(process, "platform", { value: "linux" });
        // 安卓 App 进程里 os.tmpdir() 不看 TMPDIR、退回没有权限的 /tmp；Playwright 要在临时目录建文件夹。/ In an
        // Android app process os.tmpdir() ignores TMPDIR and falls back to /tmp, which is not writable; Playwright
        // makes folders in the temp directory.
        if (WEBVIEW && process.env.TMPDIR) (await import("node:os")).default.tmpdir = () => process.env.TMPDIR;
        const pw = await import("playwright-core");
        if (WEBVIEW) await tolerateWebViewDownloads();
        if (!cdp || !cdp.isConnected()) cdp = await pw.chromium.connectOverCDP(endpoint, { timeout: 30000 });
        const context = cdp.contexts()[0] || (await cdp.newContext());
        // 安卓宿主的 WebView 开不了新标签：用它唯一的页面，用完不关。/ The Android host's WebView cannot open tabs: use
        // its only page and keep it open afterwards.
        page = WEBVIEW ? context.pages()[0] : await context.newPage();
        if (!page) throw new Error("手机上的浏览器没有页面");
        let timer;
        return await Promise.race([
          fn(page, context),
          new Promise((_, reject) => {
            timer = setTimeout(() => reject(new Error("浏览器操作太久了")), timeoutMs);
          }),
        ]).finally(() => clearTimeout(timer));
      } finally {
        if (WEBVIEW && page) {
          // 摘掉应用挂的监听，回到空白页，下一个应用拿到的是干净的页面。/ Drop the app's listeners and go back to a
          // blank page so the next app gets a clean one.
          for (const ev of PAGE_EVENTS) page.removeAllListeners(ev);
          await page.goto("about:blank").catch(() => {});
        } else {
          await page?.close().catch(() => {});
        }
        parentPort.postMessage({ type: "browser-release" });
      }
    },
    needHuman: (reason, { loginUrl } = {}) =>
      parentPort.postMessage({ type: "browser-human", reason: String(reason || ""), loginUrl: loginUrl || null }),
    done: () => parentPort.postMessage({ type: "browser-human", reason: "" }),
  },
};

let mod = null;
async function load() {
  if (!mod) mod = await import(pathToFileURL(join(codeDir, "server.js")).href);
  return mod;
}

parentPort.on("message", async (m) => {
  if (m.type === "browser-granted") {
    const w = browserWaits.get(m.reqId);
    browserWaits.delete(m.reqId);
    if (w) m.error ? w.reject(Object.assign(new Error(m.error), { code: 503 })) : w.resolve(m.endpoint);
    return;
  }
  if (m.type === "settings") {
    settings = m.settings;
    return;
  }
  if (m.type !== "call") return;
  try {
    const via = m.via || "device";
    if (!(ALLOWED[via] || []).includes(m.fn)) throw Object.assign(new Error("function not declared: " + m.fn), { code: 404 });
    const app = await load();
    const fn = app[m.fn];
    if (typeof fn !== "function") throw Object.assign(new Error("function not exported: " + m.fn), { code: 404 });
    // ctx.lang 是这次调用的语言（设备的系统语言或面板的语言），ctx.t 按它查包里的 i18n/。/ ctx.lang is this call's
    // language (the device's system language or the panel's), and ctx.t looks up the package's i18n/ by it.
    const lang = normLang(m.device?.lang || m.lang);
    const value = await fn({ ...ctx, device: m.device, via, lang, t: (s, a) => translate(lang, s, a) }, m.args ?? {});
    parentPort.postMessage({ type: "result", callId: m.callId, ok: true, value: value === undefined ? null : value });
  } catch (e) {
    log("error", [`${m.fn}: ${e?.stack || e}`]);
    parentPort.postMessage({ type: "result", callId: m.callId, ok: false, code: e?.code || 500, error: String(e?.message || e) });
  }
});
