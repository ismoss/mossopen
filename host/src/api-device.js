// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 设备接口 /v1（见设计文档 §11.1）。除配对外都要 Authorization: Bearer <设备令牌>。
// Device API /v1 (see the design document §11.1). Everything except pairing needs Authorization: Bearer <device token>.

import { createWriteStream, existsSync, mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { HttpError, json, readJson, router, sendFile } from "./http.js";
import { normLang, t } from "./i18n.js";

const ID = "(?<id>[a-z0-9_.-]{3,64})";
const SHORT = "(?<short>[0-9a-f]{16})";

// 设备请求的语言（设备的系统语言）；手机上传页按手机浏览器的 Accept-Language。/ A device request's language (the
// device's system language); the phone upload page follows the phone browser's Accept-Language.
const devLang = (req) => normLang(req.headers["x-device-lang"]);
const phoneLang = (req) => normLang(req.headers["accept-language"]);

// 手机上传页：一个文件选择、一个进度条，传完说一句。应用要了 text 的，上面多一个文本框（提交的文字当一个 .txt
// 收）；要了 check 的，多一个勾选框。没要的页面照旧。/ The phone upload page: a file picker, a progress bar and a word
// when done. Apps asking for text get a text box above it (the text arrives as a .txt); apps asking for check get a
// checkbox. Pages for other apps are unchanged.
function uploadPage(title, exts, maxMB, lang = "zh", text = null, check = null) {
  const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);
  // 放进脚本里的字符串（带引号）。/ A string for the inline script (quotes included).
  const js = (s) => JSON.stringify(s).replace(/</g, "\\u003c");
  return `<!doctype html><html lang="${lang === "zh" ? "zh-CN" : lang}"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>${esc(title || t(lang, "上传"))}</title><style>
body{font-family:-apple-system,"PingFang SC","Microsoft YaHei",sans-serif;margin:0;padding:24px 18px;background:#f4f4f0;color:#1b1c19}
h1{font-size:22px;margin:0 0 8px}p{color:#5d6159;font-size:14px;line-height:1.7}
label{display:block;border:2px dashed #9a9d94;border-radius:10px;padding:28px 12px;text-align:center;margin:18px 0;background:#fff}
input{display:none}button{width:100%;padding:14px;border:0;border-radius:10px;background:#1b1c19;color:#fff;font-size:16px}
textarea{width:100%;box-sizing:border-box;min-height:96px;padding:10px;border:1px solid #9a9d94;border-radius:10px;font-size:15px;margin:6px 0 12px}
.tl{font-size:15px;font-weight:600;margin-top:12px}.ck{display:flex;gap:8px;align-items:center;border:0;padding:0;margin:4px 0 14px;background:none;text-align:left;font-size:14px}
.ck input{display:inline;width:20px;height:20px}.or{margin-top:22px;font-weight:600;font-size:15px}
button:disabled{opacity:.4}progress{width:100%;height:14px;margin-top:16px}#msg{margin-top:12px;font-size:15px}
</style></head><body><h1>${esc(title || t(lang, "上传文件"))}</h1>
${text ? `<div class="tl">${esc(text.label || t(lang, "粘贴文字"))}</div><textarea id="tx" placeholder="${esc(text.placeholder || "")}"></textarea>
${check ? `<label class="ck"><input id="ck" type="checkbox"${check.value ? " checked" : ""}>${esc(check.label)}</label>` : ""}<button id="send">${esc(t(lang, "提交"))}</button>
<div class="or">${esc(t(lang, "或者传一个文件"))}</div>` : check ? `<label class="ck"><input id="ck" type="checkbox"${check.value ? " checked" : ""}>${esc(check.label)}</label>` : ""}
<p>${esc(t(lang, "选一个 {exts} 文件（最大 {max} MB）传给宿主。这个页面只能用一次，传完就关掉。", { exts: exts.join(" / "), max: maxMB }))}</p>
<label id="pick">${esc(t(lang, "点这里选文件"))}<input id="f" type="file" accept="${esc(exts.join(","))}"></label>
<button id="go" disabled>${esc(t(lang, "上传"))}</button><progress id="bar" max="100" value="0" hidden></progress><div id="msg"></div>
<script>
const f=document.getElementById("f"),go=document.getElementById("go"),bar=document.getElementById("bar"),msg=document.getElementById("msg");
f.onchange=()=>{const x=f.files[0];document.getElementById("pick").firstChild.textContent=x?x.name:${js(t(lang, "点这里选文件"))};go.disabled=!x;};
go.onclick=()=>{const x=f.files[0];if(!x)return;go.disabled=true;bar.hidden=false;msg.textContent=${js(t(lang, "正在上传…"))};
const r=new XMLHttpRequest();r.open("POST",location.pathname+"?name="+encodeURIComponent(x.name)+ck());
r.upload.onprogress=(e)=>{if(e.lengthComputable){bar.value=e.loaded*100/e.total;msg.textContent=${js(t(lang, "已上传 "))}+Math.round(e.loaded/1048576)+" / "+Math.round(e.total/1048576)+" MB";}};
r.onload=()=>{let j={};try{j=JSON.parse(r.responseText)}catch(e){}msg.textContent=r.status===200?(j.message||${js(t(lang, "传好了，回到设备上看进度"))}):${js(t(lang, "没传成："))}+(j.error||(r.status===413?${js(t(lang, "文件太大。从外网（隧道）传一次最多 100 MB，连上和宿主同一个 Wi-Fi 再扫码传"))}:r.status));};
r.onerror=()=>{msg.textContent=${js(t(lang, "网络断了，重新扫码再传"))};go.disabled=false;};r.send(x);};
function ck(){const c=document.getElementById("ck");return c?"&check="+(c.checked?1:0):"";}
const send=document.getElementById("send");
if(send)send.onclick=()=>{const v=document.getElementById("tx").value.trim();if(!v)return;send.disabled=go.disabled=true;msg.textContent=${js(t(lang, "正在提交…"))};
const r=new XMLHttpRequest();r.open("POST",location.pathname+"?text=1"+ck());
r.onload=()=>{let j={};try{j=JSON.parse(r.responseText)}catch(e){}msg.textContent=r.status===200?(j.message||${js(t(lang, "传好了，回到设备上看进度"))}):${js(t(lang, "没传成："))}+(j.error||r.status);};
r.onerror=()=>{msg.textContent=${js(t(lang, "网络断了，重新扫码再传"))};send.disabled=false;};r.setRequestHeader("Content-Type","text/plain; charset=utf-8");r.send(v);};
</script></body></html>`;
}

export function deviceApi({ store, devices, runner, keys, logs, lan }) {
  // 上传口令（应用的 files/uploads/tokens.json）：在、没过期就给。/ An upload token (the app's
  // files/uploads/tokens.json): returned when present and unexpired.
  const uploadsDir = (id) => join(store.dataDir(id), "files", "uploads");
  function uploadToken(id, token) {
    try {
      const all = JSON.parse(readFileSync(join(uploadsDir(id), "tokens.json"), "utf8"));
      const tok = all[token];
      return tok && tok.expires > Date.now() ? tok : null;
    } catch {
      return null;
    }
  }
  function dropToken(id, token) {
    const file = join(uploadsDir(id), "tokens.json");
    try {
      const all = JSON.parse(readFileSync(file, "utf8"));
      delete all[token];
      writeFileSync(file, JSON.stringify(all));
    } catch {}
  }

  function auth(req) {
    const m = /^Bearer (.+)$/.exec(req.headers.authorization || "");
    const d = m && devices.auth(m[1]);
    if (!d) throw new HttpError(401, t(devLang(req), "设备未配对或令牌无效 / not paired"));
    return d;
  }

  function app(id, lang) {
    const cur = store.current(id);
    if (!cur || cur.disabled) throw new HttpError(404, t(lang, "没有这个应用 / no such app"));
    return cur;
  }

  const meta = (cur) => ({
    id: cur.id,
    name: cur.name,
    version: cur.manifest.version || "",
    hash: cur.hash,
    short: cur.short,
    runtime: cur.manifest.runtime || 1,
    size: cur.size,
  });

  return router([
    // 配对：设备发起，拿到配对码显示在屏幕上。/ Pairing: the device starts and shows the returned code.
    ["POST", /^\/v1\/pair\/start$/, async (req, res) => {
      const body = await readJson(req);
      const r = devices.start(body.name, body.model);
      if (!r) throw new HttpError(429, t(devLang(req), "等待批准的配对太多 / too many pending pairings"));
      logs.add("_host", "info", `pairing requested by ${body.name || "device"} (code ${r.code})`);
      json(res, 200, r);
    }],
    ["POST", /^\/v1\/pair\/poll$/, async (req, res) => {
      const body = await readJson(req);
      const r = devices.poll(String(body.pairId || ""));
      if (r.status === "approved") return json(res, 200, { ...r, hostKey: keys.publicKey });
      json(res, r.status === "pending" ? 202 : 410, r);
    }],

    // 局域网直连：地址、端口和自签名证书（只经已配对的请求给）；设备在同一网段时直接连过去，ping 用来确认连上的是这台
    // 宿主。/ LAN direct: addresses, port and the self-signed certificate (to paired requests only); a device on the
    // same subnet connects directly, and ping confirms it reached this host.
    ["GET", /^\/v1\/lan$/, async (req, res) => {
      auth(req);
      json(res, 200, lan ? lan.info() : { port: 0, addrs: "", cert: "" });
    }],
    ["GET", /^\/v1\/lan\/ping$/, async (req, res) => {
      auth(req);
      json(res, 200, { ok: true });
    }],

    ["GET", /^\/v1\/catalog$/, async (req, res) => {
      auth(req);
      json(res, 200, { apps: store.list().filter((a) => !a.disabled).map((a) => meta(store.current(a.id))), hostKey: keys.publicKey });
    }],

    // 一样新回 304，只传内容不传代码。/ 304 when up to date: content travels, code does not.
    ["GET", new RegExp(`^/v1/apps/${ID}/manifest$`), async (req, res, p) => {
      auth(req);
      const cur = app(p.id, devLang(req));
      const etag = `"${cur.short}"`;
      const headers = { ETag: etag, "X-Tos-Hash": cur.hash, "X-Tos-Signature": cur.signature };
      if ((req.headers["if-none-match"] || "").split(",").map((s) => s.trim()).includes(etag)) {
        res.writeHead(304, headers);
        return res.end();
      }
      json(res, 200, { ...meta(cur), manifest: cur.manifest, signature: cur.signature }, headers);
    }],

    ["GET", new RegExp(`^/v1/apps/${ID}/pkg/${SHORT}\\.tpk$`), async (req, res, p) => {
      auth(req);
      const v = store.version(p.id, p.short);
      if (!v) throw new HttpError(404, t(devLang(req), "没有这个版本 / no such version"));
      sendFile(req, res, store.pkgPath(p.id, p.short), "application/zip", {
        "X-Tos-Hash": v.hash,
        "X-Tos-Signature": v.signature,
        "Cache-Control": "private, max-age=31536000, immutable",
      });
    }],

    // 远程调用：按设备上的包哈希选版本；宿主没有这个版本就回 409 让设备先更新。
    // Remote call: the version follows the package hash on the device; 409 tells the device to update first when
    // the host no longer has that version.
    ["POST", new RegExp(`^/v1/apps/${ID}/call/(?<fn>[A-Za-z_$][\\w$]{0,63})$`), async (req, res, p) => {
      const dev = auth(req);
      const cur = app(p.id, devLang(req));
      const short = String(req.headers["x-app-hash"] || cur.short).slice(0, 16);
      const v = store.version(p.id, short);
      if (!v) return json(res, 409, { error: "update", current: cur.short });
      if (!v.hasServer) throw new HttpError(404, t(devLang(req), "这个应用没有服务器部分 / app has no server.js"));
      const body = await readJson(req, 1024 * 1024);
      // 设备连宿主用的地址（局域网或外网隧道），给应用拼手机能打开的链接。/ The address the device reached the host
      // by (LAN or tunnel), for apps building links a phone can open.
      const proto = String(req.headers["x-forwarded-proto"] || "").split(",")[0].trim() || (req.socket.encrypted ? "https" : "http");
      const hostHdr = String(req.headers["x-forwarded-host"] || req.headers.host || "").split(",")[0].trim();
      const device = {
        id: dev.id,
        name: dev.name,
        base: hostHdr ? proto + "://" + hostHdr : "",
        lang: String(req.headers["x-device-lang"] || "zh"),
        scale: Number(req.headers["x-device-scale"] || 100),
        screen: { width: 684, height: 1216 },
      };
      try {
        const result = await runner.call(p.id, short, p.fn, body.args, device);
        json(res, 200, { result });
      } catch (e) {
        json(res, e.status || 500, { error: e.message });
      }
    }],

    // 手机上传：口令就是凭证（一次性、会过期），不要设备令牌。/ Phone uploads: the token is the credential (one-time,
    // expiring); no device token needed.
    ["GET", new RegExp(`^/v1/apps/${ID}/up/(?<token>[0-9a-f]{32})$`), async (req, res, p) => {
      const tok = uploadToken(p.id, p.token);
      const lang = phoneLang(req);
      if (!tok) {
        res.writeHead(410, { "Content-Type": "text/html; charset=utf-8" });
        return res.end('<!doctype html><meta charset="utf-8"><meta name="viewport" content="width=device-width"><p style="font:16px sans-serif;padding:24px">' +
          t(lang, "这个上传链接已经用过或过期了，在设备上重新打开上传页扫码。") + "</p>");
      }
      res.writeHead(200, { "Content-Type": "text/html; charset=utf-8", "Cache-Control": "no-store" });
      res.end(uploadPage(tok.title, tok.exts, Math.round(tok.maxBytes / 1048576), lang, tok.text, tok.check));
    }],
    ["POST", new RegExp(`^/v1/apps/${ID}/up/(?<token>[0-9a-f]{32})$`), async (req, res, p) => {
      const lang = phoneLang(req);
      const cur = app(p.id, lang);
      const tok = uploadToken(p.id, p.token);
      if (!tok) throw new HttpError(410, t(lang, "上传链接已经用过或过期了"));
      const q = new URL(req.url, "http://x").searchParams;
      // 文本框提交的文字：当一个 .txt 收，最多 1 MB。/ Text from the text box: received as a .txt, at most 1 MB.
      const typed = q.get("text") === "1";
      if (typed && !tok.text) throw new HttpError(400, t(lang, "这个上传页不收文字"));
      const name = typed ? "text.txt" : String(q.get("name") || "").replace(/[\\/:*?"<>|\x00-\x1f]/g, "_").slice(0, 120);
      const ext = (name.match(/\.[A-Za-z0-9]{1,8}$/) || [""])[0].toLowerCase();
      if (!typed && (!name || !tok.exts.includes(ext))) throw new HttpError(400, t(lang, "只能传 {exts} 文件", { exts: tok.exts.join(" / ") }));
      const maxBytes = typed ? Math.min(tok.maxBytes, 1048576) : tok.maxBytes;
      const declared = Number(req.headers["content-length"] || 0);
      if (declared > maxBytes) throw new HttpError(413, t(lang, "文件太大（最大 {max} MB）", { max: Math.max(1, Math.round(maxBytes / 1048576)) }));
      dropToken(p.id, p.token);   // 一次性：开始收就作废 / One-time: void once receiving starts
      mkdirSync(uploadsDir(p.id), { recursive: true });
      const part = join(uploadsDir(p.id), p.token + ".part");
      const done = join(uploadsDir(p.id), p.token + ext);
      let size = 0;
      try {
        await new Promise((resolve, reject) => {
          const out = createWriteStream(part);
          req.on("data", (chunk) => {
            size += chunk.length;
            if (size > maxBytes) {
              req.destroy();
              out.destroy();
              reject(new HttpError(413, t(lang, "文件太大")));
              return;
            }
            if (!out.write(chunk)) {
              req.pause();
              out.once("drain", () => req.resume());
            }
          });
          req.on("end", () => out.end(resolve));
          req.on("error", reject);
          req.on("aborted", () => reject(new HttpError(400, t(lang, "上传断了"))));
          out.on("error", reject);
        });
        renameSync(part, done);
      } catch (e) {
        rmSync(part, { force: true });
        throw e;
      }
      logs.add(p.id, "info", `upload received: ${name} (${Math.round(size / 1048576)} MB)`);
      try {
        const extra = {};
        if (tok.text) extra.text = typed;
        if (tok.check) extra.check = q.has("check") ? q.get("check") === "1" : !!tok.check.value;
        const result = await runner.call(p.id, cur.short, tok.fn, { file: "uploads/" + p.token + ext, name, size, ...extra }, { id: "upload", name: "手机" }, "upload", lang);
        json(res, 200, { ok: true, message: (result && result.message) || t(lang, "传好了，回到设备上看进度") });
      } catch (e) {
        json(res, e.status || 500, { error: e.message });
      }
    }],

    ["GET", new RegExp(`^/v1/apps/${ID}/blob/(?<sha>[0-9a-f]{64})$`), async (req, res, p) => {
      auth(req);
      app(p.id, devLang(req));
      const file = join(store.dataDir(p.id), "blobs", p.sha);

      const typeFile = file + ".type";
      const type = existsSync(typeFile) ? readFileSync(typeFile, "utf8") : "application/octet-stream";
      sendFile(req, res, file, type, { "Cache-Control": "private, max-age=31536000, immutable" });
    }],
  ]);
}
