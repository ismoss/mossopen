// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
// 把一篇少数派文章做成一本小 EPUB，交给设备的系统阅读页看：标题、来源和作者，正文里的图片按原位置穿插在文字中间
// （已转灰度、缩到屏宽，特别长的图按屏切开）。打包用宿主的不压缩 zip，几毫秒。（照懂球帝应用的 epub.js。）
// Turn one sspai article into a small EPUB for the device's system reader: title, source and author, with the body's
// pictures inline where they were (grayed and fitted to the screen width, very tall ones cut into screens). Packed
// with the host's stored zip, which takes milliseconds. (After the Dongqiudi app's epub.js.)

const W = 640;          // 图宽：阅读页正文宽度以内 / Picture width, within the reader's text width
const PIECE_H = 960;    // 长图切开后每段的高 / Height of each piece of a cut tall picture

const esc = (s) => String(s ?? "").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");

/* ---- 正文 HTML 转段落和图片 / Body HTML to paragraphs and pictures ---- */

const ENTITIES = { nbsp: " ", amp: "&", lt: "<", gt: ">", quot: '"', apos: "'", "#39": "'" };
function decode(s) {
  return s.replace(/&(#x[0-9a-f]+|#\d+|[a-z]+|#39);/gi, (m, e) => {
    if (ENTITIES[e.toLowerCase()] !== undefined) return ENTITIES[e.toLowerCase()];
    const cp = e[1] === "x" || e[1] === "X" ? parseInt(e.slice(2), 16) : e[0] === "#" ? parseInt(e.slice(1), 10) : NaN;
    return Number.isFinite(cp) && cp > 0 && cp < 0x110000 ? String.fromCodePoint(cp) : m;
  });
}

// 标签结尾：引号里的“>”不算。/ A tag's end, skipping ">" inside quotes.
function tagEnd(html, i) {
  let quote = "";
  for (let k = i + 1; k < html.length; k++) {
    const c = html[k];
    if (quote) {
      if (c === quote) quote = "";
    } else if (c === '"' || c === "'") quote = c;
    else if (c === ">") return k;
  }
  return -1;
}

function attr(tag, name) {
  const m = tag.match(new RegExp("(?:^|\\s)" + name + "\\s*=\\s*(\"([^\"]*)\"|'([^']*)'|([^\\s>]+))", "i"));
  return m ? decode(m[2] ?? m[3] ?? m[4] ?? "").trim() : "";
}

const BREAKS = new Set(["p", "br", "div", "li", "tr", "blockquote", "h1", "h2", "h3", "h4", "h5", "h6", "hr", "figcaption", "pre"]);

// 一段 HTML 拆成 [{t: 文字} | {i: 图片地址}]；withImages 为假时图片写成“[图]”（回复里）。/ Split HTML into
// [{t: text} | {i: picture URL}]; with withImages false a picture becomes "[图]" (in replies).
export function htmlBlocks(html, withImages = true) {
  const out = [];
  let cur = "";
  const flush = () => {
    const t = cur.replace(/\s+/g, " ").trim();
    if (t) out.push({ t });
    cur = "";
  };
  const picture = (url) => {
    if (!url || url.startsWith("data:")) return;
    if (!withImages) {
      cur += "[图]";
      return;
    }
    flush();
    out.push({ i: url });
  };
  let i = 0;
  html = String(html || "");
  while (i < html.length) {
    if (html[i] !== "<") {
      const j = html.indexOf("<", i);
      cur += decode(j < 0 ? html.slice(i) : html.slice(i, j));
      i = j < 0 ? html.length : j;
      continue;
    }
    const end = tagEnd(html, i);
    if (end < 0) break;
    const tag = html.slice(i + 1, end);
    i = end + 1;
    const closing = tag[0] === "/";
    const name = ((closing ? tag.slice(1) : tag).match(/^[a-z0-9]*/i)[0] || "").toLowerCase();
    if ((name === "script" || name === "style") && !closing) {
      const k = html.toLowerCase().indexOf("</" + name, i);
      i = k < 0 ? html.length : html.indexOf(">", k) + 1 || html.length;
      continue;
    }
    if (BREAKS.has(name)) {
      flush();
      continue;
    }
    if (closing) continue;
    // 表格一行的格子之间空一格。/ A space between the cells of a table row.
    if (name === "td" || name === "th") {
      if (cur.trim()) cur += " ";
      continue;
    }
    // 少数派正文的图：data-original 是原图，src 是 1120 宽的版本。/ sspai body pictures: data-original is the original,
    // src a 1120-wide version.
    if (name === "img") picture(attr(tag, "data-original") || attr(tag, "src"));
    else if (name === "video" || name === "iframe") {
      flush();
      out.push({ t: "[视频，请在少数派网页或 App 观看]" });
    }
  }
  flush();
  return out;
}

// 少数派的图在七牛（cdnfile.sspai.com），加 imageView2 让它先缩到 width 宽再给，省流量；动图只取第一帧。别处的图原样
// 用（宿主只允许访问 manifest 里列的网站）。/ sspai pictures sit on Qiniu (cdnfile.sspai.com); imageView2 has it
// shrink them to width first, saving traffic, and animated ones give their first frame. Pictures elsewhere are used
// as is (the host only reaches the sites the manifest lists).
export function imageUrl(url, width = W) {
  let u = String(url || "").trim();
  if (u.startsWith("//")) u = "https:" + u;
  u = u.replace(/^http:/, "https:");
  if (/^https:\/\/cdnfile\.sspai\.com\//.test(u)) u = u.split("?")[0] + "?imageView2/2/w/" + width + "/q/85/ignore-error/1";
  return u;
}

/* ---- 图片 / Pictures ---- */

// 一张图转成一段或几段灰度 JPEG（长图按屏切开）；坏图给空数组。/ One picture as one or more gray JPEGs (tall ones cut
// into screens); a broken picture gives an empty list.
async function pieces(ctx, data) {
  try {
    const size = await ctx.image.size(data);
    if (size.width && (size.height * W) / size.width > PIECE_H * 1.5) {
      const pager = ctx.image.stripPager({ width: W, height: PIECE_H, quality: 80 });
      await pager.feed(data);
      return await pager.finish();
    }
    return [await ctx.image.gray(data, { width: W, fit: "inside", quality: 80 })];
  } catch {
    return [];
  }
}

// 同时最多取 3 张图，按原来的顺序放回。/ Fetch at most three pictures at once, returned in their original order.
async function fetchAll(ctx, urls, get) {
  const out = new Array(urls.length).fill(null);
  let next = 0;
  async function worker() {
    while (next < urls.length) {
      const k = next++;
      try {
        out[k] = await pieces(ctx, await get(urls[k]));
      } catch {
        out[k] = [];
      }
    }
  }
  await Promise.all([worker(), worker(), worker()]);
  return out;
}

/* ---- EPUB ---- */

function page(title, body) {
  return (
    '<?xml version="1.0" encoding="utf-8"?>\n<html xmlns="http://www.w3.org/1999/xhtml"><head><title>' +
    esc(title) +
    "</title></head><body>\n" +
    body +
    "\n</body></html>\n"
  );
}

// 正文里的图按出现顺序编号，一篇最多 maxImages 张。/ The body's pictures are numbered in order, at most maxImages
// per article.
export async function buildPost(ctx, d, { maxImages = 30, get }) {
  const urls = d.blocks.filter((b) => b.i).map((b) => imageUrl(b.i, W)).slice(0, maxImages);
  const got = await fetchAll(ctx, urls, get);
  const files = [];
  let k = 0, n = 0, left = 0;
  let body = "<h1>" + esc(d.title) + "</h1>\n";
  const meta = [d.zone, d.author, d.time, d.replies ? "评论 " + d.replies : ""].filter(Boolean).join(" · ");
  if (meta) body += "<p>" + esc(meta) + "</p>\n";
  for (const b of d.blocks) {
    if (b.h) {
      body += "<h2>" + esc(b.h) + "</h2>\n";
      continue;
    }
    if (b.t) {
      body += "<p>" + esc(b.t) + "</p>\n";
      continue;
    }
    if (k >= urls.length) {
      left++;
      continue;
    }
    const parts = got[k++] || [];
    if (!parts.length) body += "<p>[图没取到]</p>\n";
    for (const jpg of parts) {
      const name = "i/" + String(++n).padStart(3, "0") + ".jpg";
      files.push(["OEBPS/" + name, jpg]);
      body += '<div><img src="' + name + '" alt=""/></div>\n';
    }
  }
  if (left) body += "<p>[还有 " + left + " 张图没放进来，请在少数派网页或 App 查看]</p>\n";
  if (!d.blocks.length) body += "<p>（这篇文章没有正文）</p>\n";
  const chapters = [["c1", d.title || "正文", page(d.title, body)]];

  const id = "sspai-" + d.id;
  const opf =
    '<?xml version="1.0" encoding="utf-8"?>\n<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="bid">' +
    '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>' + esc(d.title) + "</dc:title><dc:language>zh</dc:language>" +
    '<dc:identifier id="bid">' + esc(id) + "</dc:identifier><dc:creator>" + esc(d.author) + "</dc:creator></metadata><manifest>" +
    '<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>' +
    chapters.map(([c]) => '<item id="' + c + '" href="' + c + '.xhtml" media-type="application/xhtml+xml"/>').join("") +
    files.map(([p], i) => '<item id="img' + i + '" href="' + p.slice(6) + '" media-type="image/jpeg"/>').join("") +
    '</manifest><spine toc="ncx">' + chapters.map(([c]) => '<itemref idref="' + c + '"/>').join("") + "</spine></package>\n";
  const ncx =
    '<?xml version="1.0" encoding="utf-8"?>\n<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head>' +
    '<meta name="dtb:uid" content="' + esc(id) + '"/></head><docTitle><text>' + esc(d.title) + "</text></docTitle><navMap>" +
    chapters.map(([c, t], i) => '<navPoint id="n' + i + '" playOrder="' + (i + 1) + '"><navLabel><text>' + esc(t) + '</text></navLabel><content src="' + c + '.xhtml"/></navPoint>').join("") +
    "</navMap></ncx>\n";
  const container =
    '<?xml version="1.0"?>\n<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>' +
    '<rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>\n';
  const epub = ctx.zip([
    ["mimetype", "application/epub+zip"],
    ["META-INF/container.xml", container],
    ["OEBPS/content.opf", opf],
    ["OEBPS/toc.ncx", ncx],
    ...chapters.map(([c, , html]) => ["OEBPS/" + c + ".xhtml", html]),
    ...files,
  ]);
  return { epub, images: n };
}
