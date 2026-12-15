#!/usr/bin/env node
// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 生成“阅读”应用（apps/legado.books）宿主端用的第三方库：apps/legado.books/vendor/。
// Build the third-party libraries used by the host half of the Legado app (apps/legado.books) into its vendor/ folder.
//
//   mkdir build/legado-npm && cd build/legado-npm && npm init -y
//   npm i quickjs-emscripten-core@0.32.0 @jitl/quickjs-wasmfile-release-asyncify@0.32.0 htmlparser2@12.0.0 \
//         css-select@7.0.0 domutils@4.1.2 domhandler@6.0.1 entities@9.0.0 esbuild
//   cd ../.. && node tools/legado_vendor.mjs build/legado-npm apps/legado.books/vendor
//
// 出来的文件 / Output:
//   libs.mjs       QuickJS 的 JS 部分、htmlparser2、css-select、domutils、entities 打成的一个 ESM（不到 240 KB）
//                  / One ESM bundling QuickJS's JS side, htmlparser2, css-select, domutils and entities (under 240 KB)
//   qjs-NN.bin     QuickJS asyncify 版的 wasm，gzip 后切成每块不超过 240 KB（设备装应用时每个文件要一整块连续内存，
//                  见 tools/pdfjs_bundle.py）/ The QuickJS asyncify wasm, gzipped and cut into pieces of at most 240 KB
//                  (installing, the device needs one contiguous buffer per file; see tools/pdfjs_bundle.py)
//   gbk.bin        GBK 双字节码到 Unicode 的表（126×190 个小端 uint16），给没有完整 ICU 的 Node（安卓宿主）编解码 GBK 用
//                  / The GBK double-byte to Unicode table (126×190 little-endian uint16) for Node builds without full
//                  ICU (the Android host)
//   LICENSES.txt   这些库的许可证 / Their licences
import { execFileSync } from "node:child_process";
import { mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { gzipSync } from "node:zlib";

const [mods, out] = process.argv.slice(2).map((p) => resolve(p));
if (!mods || !out) {
  console.error("usage: node tools/legado_vendor.mjs <npm project folder> <apps/legado.books/vendor>");
  process.exit(2);
}
const PART = 240 * 1024;
mkdirSync(out, { recursive: true });
for (const f of readdirSync(out)) if (/^qjs-\d+\.bin$/.test(f)) rmSync(join(out, f));

const entry = join(mods, "legado-entry.mjs");
writeFileSync(
  entry,
  [
    'export { newQuickJSAsyncWASMModuleFromVariant, newVariant } from "quickjs-emscripten-core";',
    'export { default as asyncVariant } from "@jitl/quickjs-wasmfile-release-asyncify";',
    'export { parseDocument } from "htmlparser2";',
    'export { selectAll, selectOne, is } from "css-select";',
    'export * as DomUtils from "domutils";',
    'export { decodeHTML, encodeHTML, escapeText } from "entities";',
    "",
  ].join("\n"),
);
const esbuild = join(mods, "node_modules", ".bin", process.platform === "win32" ? "esbuild.cmd" : "esbuild");
execFileSync(esbuild, [entry, "--bundle", "--format=esm", "--platform=node", "--target=node18", "--minify", "--legal-comments=none", "--outfile=" + join(out, "libs.mjs")], {
  stdio: "inherit",
  shell: process.platform === "win32",
});
const libs = readFileSync(join(out, "libs.mjs"));
if (libs.length > PART) throw new Error("libs.mjs is " + libs.length + " bytes, over " + PART);

const wasm = gzipSync(readFileSync(join(mods, "node_modules", "@jitl", "quickjs-wasmfile-release-asyncify", "dist", "emscripten-module.wasm")), { level: 9 });
let k = 0;
for (let i = 0; i < wasm.length; i += PART) writeFileSync(join(out, "qjs-" + String(k++).padStart(2, "0") + ".bin"), wasm.subarray(i, i + PART));

// GBK 表：用 Node 自带（完整 ICU）的解码器生成。/ The GBK table, made with Node's own (full ICU) decoder.
const dec = new TextDecoder("gbk", { fatal: false });
const table = Buffer.alloc(126 * 190 * 2);
for (let a = 0x81; a <= 0xfe; a++) {
  for (let b = 0x40; b <= 0xfe; b++) {
    if (b === 0x7f) continue;
    const s = dec.decode(Buffer.from([a, b]));
    const cp = s.length === 1 && s !== "�" ? s.charCodeAt(0) : 0;
    table.writeUInt16LE(cp, ((a - 0x81) * 190 + b - 0x40 - (b > 0x7f ? 1 : 0)) * 2);
  }
}
writeFileSync(join(out, "gbk.bin"), table);

const lic = [];
for (const name of ["quickjs-emscripten-core", "@jitl/quickjs-wasmfile-release-asyncify", "htmlparser2", "css-select", "css-what", "boolbase", "nth-check", "domutils", "domhandler", "domelementtype", "dom-serializer", "entities"]) {
  const dir = join(mods, "node_modules", name);
  const pkg = JSON.parse(readFileSync(join(dir, "package.json"), "utf8"));
  const file = readdirSync(dir).find((f) => /^licen[cs]e/i.test(f));
  lic.push("==== " + name + " " + pkg.version + " (" + pkg.license + ") ====\n" + (file ? readFileSync(join(dir, file), "utf8").trim() : "(no licence file; " + pkg.license + ")") + "\n");
}
lic.push("==== QuickJS (inside the wasm) ====\nQuickJS is released under the MIT license. Copyright (c) 2017-2024 Fabrice Bellard, Charlie Gordon.\n");
writeFileSync(join(out, "LICENSES.txt"), lic.join("\n"));
console.log("libs.mjs " + libs.length + " bytes, wasm.gz " + wasm.length + " bytes in " + k + " parts, gbk.bin " + table.length + " bytes");
