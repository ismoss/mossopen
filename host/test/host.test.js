// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 宿主测试：起一个真的服务器（临时数据目录），用 fetch 模拟面板和设备走完整流程。
// Host tests: start a real server on a temp data directory and walk the whole flow with fetch as panel and device.

import assert from "node:assert/strict";
import { mkdtempSync, readdirSync, readFileSync, rmSync, statSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, relative } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath } from "node:url";
import { createHost } from "../src/main.js";
import { contentHash } from "../src/pkg.js";
import { unzip, zipStored } from "../src/zip.js";

const REPO = fileURLToPath(new URL("../../", import.meta.url));
const PASSWORD = "test-password-123";
let host, base, dataDir, cookie;

function appFiles(dir) {
  const files = new Map();
  const walk = (d) => {
    for (const name of readdirSync(d)) {
      const p = join(d, name);
      if (statSync(p).isDirectory()) walk(p);
      else files.set(relative(dir, p).split("\\").join("/"), readFileSync(p));
    }
  };
  walk(dir);
  return files;
}

function tpk(files) {
  return zipStored(files);
}

function helloPkg(patch = (f) => f) {
  return tpk(patch(appFiles(join(REPO, "tools", "render", "test-apps", "demo.hello"))));
}

async function panel(method, path, body, raw) {
  const r = await fetch(base + path, {
    method,
    headers: { cookie, "x-tos-panel": "1", ...(raw ? { "content-type": "application/octet-stream" } : { "content-type": "application/json" }) },
    body: raw ? body : body === undefined ? undefined : JSON.stringify(body),
  });
  return { status: r.status, body: r.headers.get("content-type")?.includes("json") ? await r.json() : null };
}

let token;
async function dev(method, path, body, headers = {}) {
  const r = await fetch(base + path, {
    method,
    headers: { authorization: "Bearer " + token, "content-type": "application/json", ...headers },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  return r;
}

before(async () => {
  dataDir = mkdtempSync(join(tmpdir(), "tos-host-"));
  process.env.LOG_STDOUT = "0";
  process.env.CALL_TIMEOUT_MS = "3000";
  process.env.LAN_PORT = "0";   // 测试不占局域网端口 / Tests leave the LAN port alone
  host = createHost({ dataDir, adminPassword: PASSWORD });
  await new Promise((r) => host.server.listen(0, "127.0.0.1", r));
  base = `http://127.0.0.1:${host.server.address().port}`;
});

after(async () => {
  await host.close();
  rmSync(dataDir, { recursive: true, force: true });
});

test("content hash matches the device and the packer", () => {
  // tools/tpk.py 给 demo.counter 算出的哈希前 16 位。/ First 16 hex the packer computes for demo.counter.
  const files = appFiles(join(REPO, "tools", "render", "test-apps", "demo.counter"));
  assert.equal(contentHash(files).slice(0, 16), "4583a472102b8057");
  assert.deepEqual([...unzip(tpk(files)).keys()].sort(), [...files.keys()].sort());
});

test("panel needs the password and the panel header", async () => {
  assert.equal((await fetch(base + "/panel/api/apps")).status, 401);
  const bad = await fetch(base + "/panel/api/login", { method: "POST", body: JSON.stringify({ password: "nope" }) });
  assert.equal(bad.status, 401);
  const ok = await fetch(base + "/panel/api/login", { method: "POST", body: JSON.stringify({ password: PASSWORD }) });
  assert.equal(ok.status, 200);
  cookie = ok.headers.get("set-cookie").split(";")[0];
  const noHeader = await fetch(base + "/panel/api/apps", { method: "POST", headers: { cookie }, body: "x" });
  assert.equal(noHeader.status, 403);
});

test("tunnel: settings keep the token private; tunnel requests reach only the device API", async () => {
  let t = await panel("GET", "/panel/api/tunnel");
  assert.equal(t.body.mode, "off");
  assert.equal(t.body.hasToken, false);
  assert.equal((await panel("PUT", "/panel/api/tunnel", { mode: "token" })).status, 400, "token mode needs a token");
  assert.equal((await panel("PUT", "/panel/api/tunnel", { mode: "token", token: "short" })).status, 400, "bad token");
  const secret = "eyJhIjoiMDEyMzQ1Njc4OWFiY2RlZiIsInQiOiJ0dW5uZWwifQ==";
  t = await panel("PUT", "/panel/api/tunnel", { mode: "token", token: secret });
  assert.equal(t.status, 200);
  assert.equal(t.body.hasToken, true);
  assert.ok(!JSON.stringify(t.body).includes(secret), "the token never comes back");
  // 测试机没有 cloudflared：说清楚，不崩。/ No cloudflared on the test machine: say so without crashing.
  assert.match(t.body.status, /cloudflared/);
  t = await panel("PUT", "/panel/api/tunnel", { mode: "off" });
  assert.equal(t.body.mode, "off");
  assert.equal(t.body.hasToken, true, "turning off keeps the saved token");
  // 从隧道进来的（带 CF-Connecting-IP）：面板 403，设备接口照常。/ Through the tunnel: the panel is 403 and the device
  // API works as usual.
  const cf = { "cf-connecting-ip": "203.0.113.7" };
  assert.equal((await fetch(base + "/panel/", { headers: cf })).status, 403);
  assert.equal((await fetch(base + "/panel/api/me", { headers: { ...cf, cookie } })).status, 403);
  assert.equal((await fetch(base + "/v1/catalog", { headers: cf })).status, 401, "device API reachable (needs a token)");
  assert.equal((await fetch(base + "/healthz", { headers: cf })).status, 200);
  // Tailscale Funnel：测试机没有 tos-funnel，说清楚不崩；从 Funnel 进来的（X-Tos-Funnel）面板一样 403。/ Tailscale
  // Funnel: no tos-funnel on the test machine, said plainly without crashing; requests through Funnel (X-Tos-Funnel)
  // get 403 on the panel too.
  t = await panel("PUT", "/panel/api/tunnel", { mode: "funnel" });
  assert.equal(t.status, 200);
  assert.equal(t.body.mode, "funnel");
  assert.equal(t.body.funnelAvailable, false);
  assert.match(t.body.status, /tos-funnel/);
  const tf = { "x-tos-funnel": "1" };
  assert.equal((await fetch(base + "/panel/", { headers: tf })).status, 403);
  assert.equal((await fetch(base + "/v1/catalog", { headers: tf })).status, 401, "device API reachable through Funnel");
  t = await panel("POST", "/panel/api/tunnel/logout");
  assert.equal(t.status, 200);
  t = await panel("PUT", "/panel/api/tunnel", { mode: "off" });
  assert.equal(t.body.mode, "off");
});

test("upload installs, bad packages are refused with a reason", async () => {
  const r = await panel("POST", "/panel/api/apps", helloPkg(), true);
  assert.equal(r.status, 200);
  assert.equal(r.body.id, "demo.hello");
  const bad = await panel("POST", "/panel/api/apps", Buffer.from("not a zip"), true);
  assert.equal(bad.status, 400);
  assert.match(bad.body.error, /不是有效的应用包/);
  const escape = await panel("POST", "/panel/api/apps", tpk(new Map([
    ["manifest.json", Buffer.from(JSON.stringify({ id: "demo.bad" }))],
    ["app.js", Buffer.from("1")],
    ["../x.js", Buffer.from("1")],
  ])), true);
  assert.equal(escape.status, 400);
  const list = await panel("GET", "/panel/api/apps");
  assert.deepEqual(list.body.apps.map((a) => a.id), ["demo.hello"]);
});

test("pairing: device starts, admin approves, device gets a token once", async () => {
  const start = await (await fetch(base + "/v1/pair/start", { method: "POST", body: JSON.stringify({ name: "Pico" }) })).json();
  assert.match(start.code, /^\d{6}$/);
  const pending = await fetch(base + "/v1/pair/poll", { method: "POST", body: JSON.stringify({ pairId: start.pairId }) });
  assert.equal(pending.status, 202);
  const list = await panel("GET", "/panel/api/devices");
  assert.equal(list.body.pending[0].code, start.code);
  assert.equal((await panel("POST", `/panel/api/pairs/${start.pairId}/approve`)).status, 200);
  const got = await (await fetch(base + "/v1/pair/poll", { method: "POST", body: JSON.stringify({ pairId: start.pairId }) })).json();
  assert.equal(got.status, "approved");
  assert.ok(got.token && got.hostKey);
  token = got.token;
  const again = await fetch(base + "/v1/pair/poll", { method: "POST", body: JSON.stringify({ pairId: start.pairId }) });
  assert.equal(again.status, 410);
  assert.ok(!readFileSync(join(dataDir, "host", "devices.json"), "utf8").includes(token), "token is not stored in clear");
});

test("device API needs a token", async () => {
  const r = await fetch(base + "/v1/catalog");
  assert.equal(r.status, 401);
});

test("catalog, manifest 304 and package download", async () => {
  const cat = await (await dev("GET", "/v1/catalog")).json();
  const app = cat.apps.find((a) => a.id === "demo.hello");
  assert.ok(app);
  const m = await dev("GET", "/v1/apps/demo.hello/manifest");
  assert.equal(m.status, 200);
  const etag = m.headers.get("etag");
  assert.equal(etag, `"${app.short}"`);
  assert.equal((await dev("GET", "/v1/apps/demo.hello/manifest", undefined, { "if-none-match": etag })).status, 304);
  const pkg = await dev("GET", `/v1/apps/demo.hello/pkg/${app.short}.tpk`);
  const buf = Buffer.from(await pkg.arrayBuffer());
  assert.equal(contentHash(unzip(buf)), pkg.headers.get("x-tos-hash"));
  // 签名用宿主公钥能验过。/ The signature verifies with the host public key.
  assert.ok(host.keys.verifyPackage("demo.hello", app.hash, pkg.headers.get("x-tos-signature")));
  const part = await dev("GET", `/v1/apps/demo.hello/pkg/${app.short}.tpk`, undefined, { range: "bytes=0-9" });
  assert.equal(part.status, 206);
  assert.equal((await part.arrayBuffer()).byteLength, 10);
});

test("remote calls: settings, kv, blobs, undeclared functions", async () => {
  const short = (await (await dev("GET", "/v1/catalog")).json()).apps[0].short;
  const h = { "x-app-hash": short };
  let r = await (await dev("POST", "/v1/apps/demo.hello/call/greet", { args: { name: "小纸" } }, h)).json();
  assert.equal(r.result.text, "你好，小纸！");
  assert.equal(r.result.hasToken, false);
  await panel("PUT", "/panel/api/apps/demo.hello/settings", { greeting: "早上好", token: "s3cret" });
  r = await (await dev("POST", "/v1/apps/demo.hello/call/greet", { args: {} }, h)).json();
  assert.equal(r.result.text, "早上好，Pico！");
  assert.equal(r.result.hasToken, true);
  const fields = (await panel("GET", "/panel/api/apps/demo.hello/settings")).body.fields;
  assert.equal(fields.find((f) => f.key === "token").value, undefined, "secret not shown");
  assert.equal((await (await dev("POST", "/v1/apps/demo.hello/call/counter", { args: { add: 2 } }, h)).json()).result.n, 2);
  assert.equal((await (await dev("POST", "/v1/apps/demo.hello/call/counter", { args: {} }, h)).json()).result.n, 3);
  const note = (await (await dev("POST", "/v1/apps/demo.hello/call/note", { args: { text: "墨水屏" } }, h)).json()).result;
  const blob = await dev("GET", `/v1/apps/demo.hello/blob/${note.blob.$blob}`);
  assert.equal(await blob.text(), "墨水屏");
  assert.equal((await dev("POST", "/v1/apps/demo.hello/call/secretAdmin", { args: {} }, h)).status, 404);
});

test("stale version gets 409, upgrade and rollback switch the version", async () => {
  const old = (await (await dev("GET", "/v1/catalog")).json()).apps[0].short;
  const up = await panel("POST", "/panel/api/apps", helloPkg((f) => {
    const m = JSON.parse(f.get("manifest.json"));
    m.version = "1.1.0";
    f.set("manifest.json", Buffer.from(JSON.stringify(m)));
    return f;
  }), true);
  assert.equal(up.body.upgraded, true);
  // 旧版本还在保留范围内，照样能调。/ The old version is still kept, so calls still work.
  assert.equal((await dev("POST", "/v1/apps/demo.hello/call/greet", { args: {} }, { "x-app-hash": old })).status, 200);
  const unknown = await dev("POST", "/v1/apps/demo.hello/call/greet", { args: {} }, { "x-app-hash": "0123456789abcdef" });
  assert.equal(unknown.status, 409);
  assert.equal((await unknown.json()).current, up.body.short);
  assert.equal((await panel("POST", "/panel/api/apps/demo.hello/rollback")).body.short, old);
  assert.equal((await (await dev("GET", "/v1/catalog")).json()).apps[0].short, old);
});

test("a hanging server function times out and the worker restarts", async () => {
  await panel("POST", "/panel/api/apps", helloPkg((f) => {
    const m = JSON.parse(f.get("manifest.json"));
    m.version = "1.2.0";
    m.remote.functions.push("hang");
    f.set("manifest.json", Buffer.from(JSON.stringify(m)));
    f.set("server.js", Buffer.concat([f.get("server.js"), Buffer.from("\nexport async function hang() { for (;;) {} }\n")]));
    return f;
  }), true);
  const short = (await (await dev("GET", "/v1/catalog")).json()).apps[0].short;
  const t0 = Date.now();
  const r = await dev("POST", "/v1/apps/demo.hello/call/hang", { args: {} }, { "x-app-hash": short });
  assert.equal(r.status, 504);
  assert.ok(Date.now() - t0 < 6000);
  const ok = await dev("POST", "/v1/apps/demo.hello/call/counter", { args: {} }, { "x-app-hash": short });
  assert.equal(ok.status, 200, "next call works on a fresh worker");
});

test("ctx.fetch: undeclared hosts are blocked, \"*\" in server.hosts allows any site", async () => {
  const { createServer } = await import("node:http");
  // 不留长连接，免得宿主那边的连接池拖住测试进程。/ No keep-alive, so the host's pool keeps nothing open.
  const site = createServer((req, res) => res.writeHead(200, { connection: "close" }).end("hi from " + req.url));
  await new Promise((r) => site.listen(0, "127.0.0.1", r));
  const url = `http://127.0.0.1:${site.address().port}/page`;
  const install = (version, hosts) =>
    panel("POST", "/panel/api/apps", helloPkg((f) => {
      const m = JSON.parse(f.get("manifest.json"));
      m.version = version;
      m.remote.functions.push("grab");
      m.server.hosts = hosts;
      f.set("manifest.json", Buffer.from(JSON.stringify(m)));
      f.set("server.js", Buffer.concat([f.get("server.js"),
        Buffer.from("\nexport async function grab(ctx, { url }) { try { return { text: await (await ctx.fetch(url)).text() }; } catch (e) { return { error: e.message }; } }\n")]));
      return f;
    }), true);
  const grab = async () => {
    const short = (await (await dev("GET", "/v1/catalog")).json()).apps.find((a) => a.id === "demo.hello").short;
    return (await (await dev("POST", "/v1/apps/demo.hello/call/grab", { args: { url } }, { "x-app-hash": short })).json()).result;
  };
  try {
    await install("1.3.0", ["example.com"]);
    assert.match((await grab()).error, /fetch blocked: 127\.0\.0\.1 is not in manifest\.server\.hosts/);
    await install("1.4.0", ["*"]);
    assert.equal((await grab()).text, "hi from /page");
    const store = (await panel("GET", "/panel/api/apps")).body;
    assert.ok(JSON.stringify(store).includes('"*"'), "the panel gets \"*\" to show as any website");
  } finally {
    site.closeAllConnections();
    site.close();
  }
});

test("unpair revokes the token; uninstall keeps data unless asked", async () => {
  const devs = (await panel("GET", "/panel/api/devices")).body.devices;
  assert.equal((await panel("DELETE", `/panel/api/devices/${devs[0].id}`)).status, 200);
  assert.equal((await dev("GET", "/v1/catalog")).status, 401);
  assert.equal((await panel("DELETE", "/panel/api/apps/demo.hello")).status, 200);
  assert.ok(readdirSync(join(dataDir, "Apps", "demo.hello")).includes("data"), "data kept");
  assert.ok(!readdirSync(join(dataDir, "Apps", "demo.hello")).includes("code"), "code removed");
});

test("tomato.books talks to a Tomato downloader set in the app settings", async () => {
  // 假的下载器：一本书、一个任务，第二次查任务时完成。/ A fake downloader: one book and one job, done on the second
  // check.
  const { createServer } = await import("node:http");
  let checks = 0;
  const seen = [];
  // 新装的下载器默认 EPUB。/ A fresh downloader defaults to EPUB.
  let cfg = { novel_format: "epub", max_workers: 1 };
  const fake = createServer(async (req, res) => {
    seen.push(req.method + " " + req.url + " " + (req.headers["x-tomato-password"] || "-"));
    const u = new URL(req.url, "http://x");
    const send = (o) => { res.setHeader("content-type", "application/json"); res.end(JSON.stringify(o)); };
    if (u.pathname === "/api/config/full" && req.method === "POST") {
      let body = "";
      for await (const c of req) body += c;
      cfg = JSON.parse(body);
      return send({ ok: true });
    }
    if (u.pathname === "/api/config/full") return send(cfg);
    if (u.pathname === "/api/search" && u.searchParams.get("q") === "旧书") return send({ items: [{ book_id: "9001", raw: { book_name: "旧书", serial_count: 99 } }, { book_id: "9002", raw: { book_name: "旧书", serial_count: 30 } }] });
    if (u.pathname === "/api/search" && u.searchParams.get("q") === "别的书") return send({ items: [] });
    if (u.pathname === "/api/search") return send({ items: [{ book_id: "7001", author: "作者甲", raw: { book_name: "测试之书", serial_count: 12, update_status: "0", category: "都市" } }] });
    if (u.pathname === "/api/jobs" && req.method === "POST") return send({ id: 5 });
    if (u.pathname === "/api/jobs") {
      checks++;
      return send({ items: [{ state: checks > 1 ? "done" : "running", title: "测试之书", progress: { chapter_total: 12, saved_chapters: checks > 1 ? 12 : 4 }, message: checks === 1 ? "等待选择输出格式" : null, format_options: checks === 1 ? ["txt", "epub"] : null }] });
    }
    if (u.pathname === "/api/jobs/5/format") return send({ ok: true });
    if (u.pathname === "/api/library") return send({ running: false, items: [{ kind: "file", ext: "txt", rel_path: "测试之书/测试之书.txt" }] });
    if (u.pathname.startsWith("/download/")) return res.end("第一章\n正文");
    if (u.pathname === "/api/updates") return send({ running: false, updates: [{ book_id: "7001", remote_total: 15, local_total: 12 }], no_updates: [] });
    res.statusCode = 404;
    res.end();
  });
  await new Promise((r) => fake.listen(0, "127.0.0.1", r));
  // 前面的测试解除了配对：重新配一次。/ An earlier test unpaired the device: pair again.
  const start = await (await fetch(base + "/v1/pair/start", { method: "POST", body: JSON.stringify({ name: "Pico" }) })).json();
  await panel("POST", `/panel/api/pairs/${start.pairId}/approve`);
  token = (await (await fetch(base + "/v1/pair/poll", { method: "POST", body: JSON.stringify({ pairId: start.pairId }) })).json()).token;
  try {
    const up = await panel("POST", "/panel/api/apps", tpk(appFiles(join(REPO, "apps", "tomato.books"))), true);
    assert.equal(up.status, 200, JSON.stringify(up.body));
    const call = async (fn, args) => {
      const cat = (await (await dev("GET", "/v1/catalog")).json()).apps.find((a) => a.id === "tomato.books");
      const r = await dev("POST", `/v1/apps/tomato.books/call/${fn}`, { args }, { "x-app-hash": cat.short });
      return { status: r.status, body: await r.json() };
    };
    // 地址没填对时给人能看懂的错。/ A readable error before the address is set right.
    await panel("PUT", "/panel/api/apps/tomato.books/settings", { server: "" });
    let r = await call("search", { q: "测试" });
    assert.equal(r.status, 502);
    assert.match(r.body.error, /番茄下载器地址/);
    await panel("PUT", "/panel/api/apps/tomato.books/settings", {
      server: `http://127.0.0.1:${fake.address().port}`,
      password: "pw1",
    });
    r = await call("search", { q: "测试" });
    assert.equal(r.body.result.items[0].title, "测试之书");
    assert.equal(r.body.result.items[0].finished, true);
    const job = (await call("prepare", { bookId: "7001" })).body.result.job;
    assert.equal(job, 5);
    // 第一次下载前把默认格式改成 TXT，其余设置不动；之后不再改。/ The first download switches the default format to
    // TXT and keeps the rest; later downloads leave it alone.
    assert.deepEqual(cfg, { novel_format: "txt", max_workers: 1 });
    cfg.novel_format = "epub";
    await call("prepare", { bookId: "7001" });
    assert.equal(cfg.novel_format, "epub");
    assert.equal(seen.filter((s) => s.startsWith("POST /api/config/full")).length, 1);
    r = await call("status", { job, bookId: "7001" });
    assert.equal(r.body.result.state, "running");
    assert.equal(r.body.result.saved, 4);
    assert.equal(r.body.result.message, "等待选择输出格式");
    r = await call("status", { job, bookId: "7001" });
    assert.equal(r.body.result.state, "done");
    const blob = await dev("GET", `/v1/apps/tomato.books/blob/${r.body.result.blob.$blob}`);
    assert.equal(await blob.text(), "第一章\n正文");
    r = await call("updates", {});
    assert.equal(r.body.result.totals["7001"], 15);
    // 下载器书库里没有的书（换了新下载器）按书名搜、对上书号拿章数；搜不到的报回来。/ Books missing from the
    // downloader's library (a new downloader) are searched by title and matched by id; ones not found come back.
    r = await call("updates", { books: [{ bookId: "7001", title: "测试之书" }, { bookId: "9002", title: "旧书" }, { bookId: "9003", title: "别的书" }] });
    assert.equal(r.body.result.totals["7001"], 15);
    assert.equal(r.body.result.totals["9002"], 30);
    assert.deepEqual(r.body.result.unknown, ["9003"]);
    assert.ok(seen.every((s) => s.endsWith(" pw1")), "every request carries the password");
    assert.ok(seen.some((s) => s.startsWith("POST /api/jobs/5/format")), "format question answered");
    // manifest 里没写、设置里也没有的主机还是不让访问。/ Hosts in neither the manifest nor the settings stay blocked.
    await panel("PUT", "/panel/api/apps/tomato.books/settings", { server: "http://example.invalid:1" });
    r = await call("search", { q: "x" });
    assert.equal(r.status, 502);
  } finally {
    fake.close();
  }
});

test("phone upload with a text box and a checkbox: pasted text reaches the app as a .txt", async () => {
  // 一个小应用：要一个上传链接，带文本框和勾选框；收到的东西原样记下来。/ A small app asking for an upload link with a
  // text box and a checkbox; whatever arrives is noted as is.
  const up = await panel("POST", "/panel/api/apps", helloPkg((f) => {
    const m = JSON.parse(f.get("manifest.json"));
    Object.assign(m, { id: "demo.paste", remote: { functions: ["link", "got"] }, upload: { functions: ["ingest"] } });
    f.set("manifest.json", Buffer.from(JSON.stringify(m)));
    f.set("server.js", Buffer.from(`
export async function link(ctx) {
  const u = await ctx.upload.create({ fn: "ingest", exts: [".json"], title: "导入", text: { label: "网址", placeholder: "https://…" }, check: { label: "订阅", value: true } });
  return { url: ctx.device.base + u.path };
}
export async function ingest(ctx, { file, name, text, check }) {
  await ctx.kv.set("got", { file, name, text, check, body: (await ctx.files.read(file)).toString("utf8") });
  return { message: "收到了" };
}
export async function got(ctx) {
  return (await ctx.kv.get("got")) || null;
}`));
    return f;
  }), true);
  assert.equal(up.status, 200, JSON.stringify(up.body));
  const call = async (fn, args) => {
    const cat = (await (await dev("GET", "/v1/catalog")).json()).apps.find((a) => a.id === "demo.paste");
    const r = await dev("POST", `/v1/apps/demo.paste/call/${fn}`, { args }, { "x-app-hash": cat.short });
    return { status: r.status, body: await r.json() };
  };
  const r = await call("link", {});
  assert.equal(r.status, 200, JSON.stringify(r.body));
  const url = r.body.result.url;
  const html = await (await fetch(url)).text();
  assert.match(html, /<textarea id="tx" placeholder="https:\/\/…"><\/textarea>/);
  assert.match(html, /<input id="ck" type="checkbox" checked>订阅/);
  assert.match(html, /<input id="f" type="file"/, "the file picker is still there");
  // 文字最多 1 MB；不管叫什么名字都存成 .txt，勾选框的值交给应用。/ Text is at most 1 MB; it is stored as a .txt
  // whatever the name, and the checkbox's value goes to the app.
  assert.equal((await fetch(url + "?text=1&check=0", { method: "POST", body: "x".repeat(1048577) })).status, 413);
  const res = await fetch(url + "?text=1&check=0&name=evil.exe", { method: "POST", body: "https://example.com/a.json", headers: { "content-type": "text/plain; charset=utf-8" } });
  assert.equal(res.status, 200);
  assert.equal((await res.json()).message, "收到了");
  const tok = url.split("/").pop();
  assert.deepEqual((await call("got", {})).body.result, { file: "uploads/" + tok + ".txt", name: "text.txt", text: true, check: false, body: "https://example.com/a.json" });
  assert.equal((await fetch(url)).status, 410, "one-time as before");
  await panel("DELETE", "/panel/api/apps/demo.paste");
});

test("phone upload: a one-time link, a comic optimised on the host and collected by the device", async () => {
  const sharp = (await import("sharp")).default;
  const up = await panel("POST", "/panel/api/apps", tpk(appFiles(join(REPO, "apps", "library.comics"))), true);
  assert.equal(up.status, 200, JSON.stringify(up.body));
  const call = async (fn, args) => {
    const cat = (await (await dev("GET", "/v1/catalog")).json()).apps.find((a) => a.id === "library.comics");
    const r = await dev("POST", `/v1/apps/library.comics/call/${fn}`, { args }, { "x-app-hash": cat.short });
    return { status: r.status, body: await r.json() };
  };
  // 一张跨页（左半上面黑、右半下面黑，四周白边）、一张竖页（大白边）、一个 __MACOSX 垃圾。/ A spread (left half dark
  // at the top, right half dark at the bottom, white borders), a portrait page (wide margins) and __MACOSX junk.
  const box = (w, h, l, t, bw, bh) => ({ input: { create: { width: bw, height: bh, channels: 3, background: "#000" } }, left: l, top: t });
  const spread = await sharp({ create: { width: 2400, height: 1700, channels: 3, background: "#fff" } })
    .composite([box(0, 0, 100, 100, 1000, 500), box(0, 0, 1300, 1100, 1000, 500), box(0, 0, 100, 1500, 2200, 20), box(0, 0, 100, 600, 20, 900), box(0, 0, 2280, 100, 20, 1500)])
    .jpeg().toBuffer();
  const portrait = await sharp({ create: { width: 1400, height: 2000, channels: 3, background: "#fff" } })
    .composite([box(0, 0, 400, 400, 600, 1000)]).png().toBuffer();
  const cbz = zipStored([["第2页.png", portrait], ["第10页.jpg", spread], ["__MACOSX/._x.jpg", Buffer.from("junk")], ["第1页.png", portrait]]);

  let r = await call("uploadStart", {});
  assert.equal(r.status, 200, JSON.stringify(r.body));
  const url = r.body.result.url;
  assert.ok(url.startsWith(base + "/v1/apps/library.comics/up/"), url);
  const page = await fetch(url);
  assert.equal(page.status, 200);
  const html = await page.text();
  assert.match(html, /<input id="f" type="file"/);
  assert.doesNotMatch(html, /<textarea|id="ck"/, "apps that ask for no text box or checkbox get the plain page");
  // 没要文本框的不收文字，链接还能用。/ Text is refused when no text box was asked for; the link still works.
  assert.equal((await fetch(url + "?text=1", { method: "POST", body: "x" })).status, 400);
  // 扩展名不对不收，链接还能用。/ A wrong extension is refused and the link still works.
  assert.equal((await fetch(url + "?name=a.exe", { method: "POST", body: "x" })).status, 400);
  r = await fetch(url + "?name=" + encodeURIComponent("我的漫画.cbz"), { method: "POST", body: cbz });
  assert.equal(r.status, 200);
  assert.match((await r.json()).message, /我的漫画/);
  // 一次性。/ One-time.
  assert.equal((await fetch(url)).status, 410);
  assert.equal((await fetch(url + "?name=b.cbz", { method: "POST", body: cbz })).status, 410);

  let job;
  for (let i = 0; i < 100; i++) {
    job = (await call("jobs", {})).body.result.jobs[0];
    if (job.state === "ready" || job.state === "failed") break;
    await new Promise((res) => setTimeout(res, 100));
  }
  assert.equal(job.state, "ready", JSON.stringify(job));
  assert.equal(job.name, "我的漫画");
  assert.equal(job.pages, 4, "two portraits plus a spread split in two");
  const got = Buffer.from(await (await dev("GET", `/v1/apps/library.comics/blob/${job.blob.$blob}`)).arrayBuffer());
  const pages = [...unzip(got).entries()];
  assert.deepEqual(pages.map(([n]) => n), ["001.jpg", "002.jpg", "003.jpg", "004.jpg"]);
  const meta = await Promise.all(pages.map(([, d]) => sharp(d).metadata()));
  for (const m of meta) assert.ok(m.width <= 684 && m.height <= 1216 && m.channels === 1, JSON.stringify(m));
  // 竖页切掉白边：剩下的接近内容 600×1000 的比例。/ The portrait page lost its margins: close to the 600x1000 content.
  assert.ok(Math.abs(meta[0].width / meta[0].height - 0.6) < 0.06, meta[0].width + "x" + meta[0].height);
  // 先左后右：第 3 页（左半）上面黑，第 4 页（右半）下面黑。/ Left then right: page 3 (left half) dark at the top,
  // page 4 (right half) dark at the bottom.
  const topDark = async (d) => {
    const { data, info } = await sharp(d).extractChannel(0).raw().toBuffer({ resolveWithObject: true });
    const mean = (y0, y1) => {
      let s = 0;
      for (let y = y0; y < y1; y++) for (let x = 0; x < info.width; x++) s += data[y * info.width + x];
      return s / ((y1 - y0) * info.width);
    };
    return mean(0, info.height >> 2) < mean(info.height - (info.height >> 2), info.height);
  };
  assert.equal(await topDark(pages[2][1]), true);
  assert.equal(await topDark(pages[3][1]), false);

  // 取走了：宿主删掉那份，传来的原文件早删了。/ Collected: the host's copy goes, and the upload is long gone.
  await call("done", { id: job.id });
  assert.deepEqual((await call("jobs", {})).body.result.jobs, []);
  assert.equal((await dev("GET", `/v1/apps/library.comics/blob/${job.blob.$blob}`)).status, 404);
  const left = readdirSync(join(host.store.dataDir("library.comics"), "files", "uploads"));
  assert.deepEqual(left, ["tokens.json"]);
});
