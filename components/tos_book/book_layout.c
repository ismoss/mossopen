/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：借鉴阅读演示的逐码点折行，建立 PSRAM 页表并绘制章节。
 * English: Adapt the reading demo's codepoint wrapping into PSRAM chapter pagination.
 * 拼音文字按词折行（不从英文单词中间断开），汉字照旧逐字折行。/ Alphabetic text wraps by word (English words are
 * never split); CJK text still wraps per character.
 *
 * 冻结：原文由调用方持有；字体测量和绘制必须由调用方串行化。
 * 为尽早进入阅读，支持分批分页；图片排到时经回调量原始大小（只看文件头），量好的按显示大小占位，像素由调用方在画页
 * 之前解好挂到块上；没量出来的画占位。不在绘图时读取资源或解码。
 * Frozen: Caller owns source text and serializes all font measurement and drawing.
 * Incremental pagination enables early reading; images are measured through a callback when pagination reaches them
 * (header only) and take their display size, with pixels decoded by the caller before drawing the page; unmeasured ones
 * show placeholders. Never read or decode resources while drawing.
 * Treader 修订：排版样式（行距、段距、首行缩进、行下虚线、忽略空行）由 book_layout_set_style 设定，分页、绘制和图片命中共用同一套行高与段距计算；
 * 改样式后调用方必须重新排版。/ Treader revision: the style (line and paragraph spacing, first-line indent, rules under
 * lines, skipped blank lines) comes from book_layout_set_style; pagination, drawing and image hits share one line-height and gap calculation;
 * callers must re-paginate after a style change.
 */
#include "book_layout.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "ttf_font.h"
#include "english_hyphen.h"
#include "tos_i18n.h"

#define PAGE_MAX 4096u
#define PSRAM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static const char* s_text;
static size_t s_len;
static size_t* s_pages;
static size_t s_count;
static size_t s_capacity;
static char* s_line;
static EpdRect s_rect;
static int s_px;
static size_t s_scan;
static int64_t s_used;
static bool s_complete;

static const blk_t* s_blocks;
static size_t s_block_count;
static void (*s_sizer)(blk_t* block);
static bool s_images_visible = true;

void book_layout_set_image_sizer(void (*sizer)(blk_t* block)) { s_sizer = sizer; }
void book_layout_set_images_visible(bool visible) { s_images_visible = visible; }

// 排版样式；默认就是原来的 1.5 倍行距、三分之一行段距。/ Style; the defaults are the old 1.5x line and 1/3-line gaps.
static int s_line_pct = 150;
static int s_para = 1;          // 0 无 1 小 2 大 / none, small, large
static bool s_indent;
static bool s_underline;
static bool s_skip_blank;

void book_layout_set_style(int line_pct, int para, bool indent, bool underline, bool skip_blank) {
    s_line_pct = line_pct < 110 ? 110 : line_pct > 220 ? 220 : line_pct;
    s_para = para < 0 ? 0 : para > 2 ? 2 : para;
    s_indent = indent;
    s_underline = underline;
    s_skip_blank = skip_blank;
}

static int text_line_height(int px) { return px * s_line_pct / 100; }

// 段后间距：标题始终留半行；正文按设置。/ Gap after a paragraph: headings keep half a line; body text follows the setting.
static int para_gap(int line_height, bool heading) {
    if (heading) return line_height / 2;
    return s_para == 0 ? 0 : s_para == 1 ? line_height / 3 : line_height * 2 / 3;
}

// 块表是有序字节区间，二分查找当前行样式。/ Blocks are ordered byte ranges; binary-search the line style.
static const blk_t* block_at(size_t off) {
    if (!s_block_count) return NULL;
    size_t lo = 0, hi = s_block_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s_blocks[mid].offset <= off) lo = mid;
        else hi = mid;
    }
    return &s_blocks[lo];
}
// 插图等比适配正文区域，不放大；整块换页，不切断图片。
// Fit illustrations proportionally without upscaling; move whole images across page boundaries.
static void image_size(const blk_t* block, int* width, int* height) {
    *width = block->image_width; *height = block->image_height;
    if (!*width || !*height) { *width = block->pix_width; *height = block->pix_height; }
    if (*width > s_rect.width) { *height = (int)((int64_t)*height * s_rect.width / *width); *width = s_rect.width; }
    if (*height > s_rect.height) { *width = (int)((int64_t)*width * s_rect.height / *height); *height = s_rect.height; }
    if (*width < 1) *width = 1;
    if (*height < 1) *height = 1;
}
// 图片块量没量好：没量过就先经回调量一次（块表由调用方持有，这里只借回调去改）。/ Whether an image block is measured:
// measure it once through the callback first (the caller owns the blocks; only the callback changes them).
static bool image_ready(const blk_t* block) {
    if (!block || !block->image_src) return block && block->image && block->pix_width && block->pix_height;
    if (!block->image_probe && s_sizer) s_sizer((blk_t*)block);
    return block->image_width && block->image_height;
}
static int row_height(const blk_t* block, int px) {
    if (image_ready(block)) { int width, height; image_size(block, &width, &height); return height; }
    if (block && block->image_src) return 2 * s_px < s_rect.height ? 2 * s_px : s_rect.height;
    return text_line_height(px);
}
void book_layout_image_display_size(const blk_t* block, int* width, int* height) {
    *width = *height = 0;
    if (block && s_rect.width > 0 && (block->image_width || block->pix_width)) image_size(block, width, height);
}
static EpdRect placeholder_rect(EpdRect body, int top, int height) {
    int pad = body.width > 24 && height > 16 ? 8 : 0;
    return (EpdRect){body.x + pad, body.y + top + pad / 2, body.width - 2 * pad, height - pad};
}
// 浅灰细框，中间一个“图片”。/ A light gray frame with "图片" in the middle.
static void draw_frame(uint8_t* fb, EpdRect r) {
    for (int x = r.x; x < r.x + r.width; ++x) { epd_draw_pixel(x, r.y, 0xAA, fb); epd_draw_pixel(x, r.y + r.height - 1, 0xAA, fb); }
    for (int y = r.y; y < r.y + r.height; ++y) { epd_draw_pixel(r.x, y, 0xAA, fb); epd_draw_pixel(r.x + r.width - 1, y, 0xAA, fb); }
    const int px = 26;
    if (r.height > px + 8 && ttf_text_width_px(px, T("图片")) < r.width - 8)
        ttf_draw_text_px(fb, r.x + r.width / 2, r.y + (r.height - px) / 2 + ttf_ascender_px(px), px, T("图片"),
                         EPD_DRAW_ALIGN_CENTER, 0x88, 0xFF);
}
static void draw_placeholder(uint8_t* fb, const blk_t* block, EpdRect rect) {
    for (int x = rect.x; x < rect.x + rect.width; ++x) {
        epd_draw_pixel(x, rect.y, 0, fb); epd_draw_pixel(x, rect.y + rect.height - 1, 0, fb);
    }
    for (int y = rect.y; y < rect.y + rect.height; ++y) {
        epd_draw_pixel(rect.x, y, 0, fb); epd_draw_pixel(rect.x + rect.width - 1, y, 0, fb);
    }
    int px = s_px < 32 ? s_px : 32;
    bool repeat = block->image_repeated && !block->image_title;
    const char* label = block->image_title ? T("标题图 · 点击查看") : repeat ? T("重复图片 · 点击查看") : T("点击查看图片");
    if (ttf_text_width_px(px, label) > rect.width - 16) return;
    int lines = repeat ? 2 : 1;
    int top = rect.y + (rect.height - lines * (px + 4)) / 2;
    ttf_draw_text_px(fb, rect.x + rect.width / 2, top + ttf_ascender_px(px), px,
                     label, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    if (repeat) {
        char origin[96]; snprintf(origin, sizeof(origin), T("已读最早：第 %u 节"), (unsigned)block->image_first_chapter + 1);
        int small = px < 24 ? px : 24;
        if (ttf_text_width_px(small, origin) <= rect.width - 16)
            ttf_draw_text_px(fb, rect.x + rect.width / 2, top + px + 4 + ttf_ascender_px(small), small,
                             origin, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    }
}
// 拒绝截断、过长编码、代理项和嵌入零字节。/ Reject truncation, overlong encodings, surrogates and embedded NUL.
static size_t codepoint_size(const char* text, size_t remaining) {
    if (!remaining) return 0;
    const unsigned char* p = (const unsigned char*)text;
    if (p[0] > 0 && p[0] < 0x80) return 1;
    size_t n = p[0] >= 0xc2 && p[0] <= 0xdf ? 2 :
               p[0] >= 0xe0 && p[0] <= 0xef ? 3 :
               p[0] >= 0xf0 && p[0] <= 0xf4 ? 4 : 0;
    if (!n || n > remaining) return 0;
    for (size_t i = 1; i < n; i++) if ((p[i] & 0xc0) != 0x80) return 0;
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] >= 0xa0) ||
        (p[0] == 0xf0 && p[1] < 0x90) || (p[0] == 0xf4 && p[1] >= 0x90)) return 0;
    return n;
}

// 一个码点的值（调用方已用 codepoint_size 验过长度）。/ The value of one code point (length already checked by
// codepoint_size).
static uint32_t codepoint_at(const char* text, size_t n) {
    const unsigned char* p = (const unsigned char*)text;
    if (n == 1) return p[0];
    if (n == 2) return ((uint32_t)(p[0] & 0x1f) << 6) | (p[1] & 0x3f);
    if (n == 3) return ((uint32_t)(p[0] & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
    return ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3f) << 12) | ((uint32_t)(p[2] & 0x3f) << 6) | (p[3] & 0x3f);
}

// 拼音文字（拉丁、希腊、西里尔字母和数字，连同贴在词上的半角标点、弯引号）：词中间不折行。/ Alphabetic text (Latin,
// Greek and Cyrillic letters and digits, with the ASCII punctuation and curly quotes that cling to words): never
// broken inside a word.
static bool word_char(uint32_t cp) {
    return (cp > 0x20 && cp < 0x7f) || (cp >= 0xa1 && cp <= 0x24f) || (cp >= 0x370 && cp <= 0x52f) ||
           cp == 0x2018 || cp == 0x2019 || cp == 0x201c || cp == 0x201d || cp == 0x2026;
}

// 能不能在 cur 前面折行：空格和连字符、破折号后面能折；两个拼音文字字符之间不能；汉字、假名这类逐字都能（和原来
// 一样）。/ Whether a line may break before cur: after a space, hyphen or dash it may; between two alphabetic characters
// it may not; CJK text may break anywhere, as before.
static bool break_before(uint32_t prev, uint32_t cur) {
    if (prev == ' ' || prev == '-' || prev == 0x2013 || prev == 0x2014) return true;
    return !(word_char(prev) && word_char(cur));
}

// ASCII 字母（Liang 词表只认这些）。/ ASCII letter only (the Liang table takes nothing else).
static bool ascii_letter(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// 给 `end` 所在的完整 ASCII 词找 Liang 断点（词可能从前一行就开始了）；词界按 ASCII 字母算。
// Liang break points for the whole ASCII word around `end` (it may have started on an earlier line).
static bool word_hyphen_points(size_t end, size_t limit, size_t* start_out, uint8_t points[ENGLISH_HYPHEN_MAX + 1]) {
    size_t start = end;
    while (start && end - start <= ENGLISH_HYPHEN_MAX && ascii_letter((unsigned char)s_text[start - 1])) --start;
    if (start && ascii_letter((unsigned char)s_text[start - 1])) return false;
    size_t word_end = end;
    while (word_end < limit && word_end - start <= ENGLISH_HYPHEN_MAX && ascii_letter((unsigned char)s_text[word_end])) ++word_end;
    if (word_end < limit && ascii_letter((unsigned char)s_text[word_end])) return false;
    if (word_end - start < 5 || word_end - start > ENGLISH_HYPHEN_MAX) return false;
    if (!english_hyphen_points(s_text + start, word_end - start, points)) return false;
    *start_out = start;
    return true;
}

// 放不下这个词时，找最靠后的 Liang 断点，使「前缀 + 显示连字符」仍放得下；连字符只写进 s_line 的显示串，
// 不改原文偏移。找不到返回 false（调用方退回整词换行）。
// Find the last Liang break point at which the word plus a display hyphen still fits. The hyphen lives only in the
// display line, never in the source offsets. False means the caller falls back to moving the whole word.
static bool hyphenate_prefix(size_t end, int64_t width, size_t limit, int px, size_t* cut_out) {
    size_t start = 0;
    uint8_t points[ENGLISH_HYPHEN_MAX + 1];
    if (!word_hyphen_points(end, limit, &start, points)) return false;
    size_t cut = end;
    int64_t advance = width;
    while (cut > start) {
        if (cut - start >= 3 && points[cut - start]) {
            int64_t fitted = advance + ttf_text_width_px(px, "-");
            if (fitted >= 0 && fitted <= s_rect.width) {
                *cut_out = cut;
                return true;
            }
        }
        char glyph[2] = { s_text[cut - 1], 0 };
        advance -= ttf_text_width_px(px, glyph);
        --cut;
    }
    return false;
}

void book_layout_free(void) {
    free(s_pages);
    free(s_line);
    s_pages = NULL;
    s_line = NULL;
    s_text = NULL;
    s_count = s_capacity = s_len = 0;
    s_px = 0;
    s_scan = 0;
    s_used = 0;
    s_complete = false;
    s_blocks = NULL;
    s_block_count = 0;
}

static bool append_page(size_t off) {
    if (s_count == PAGE_MAX) return false;
    if (s_count == s_capacity) {
        size_t cap = s_capacity ? s_capacity * 2 : 16;
        size_t* pages = heap_caps_realloc(s_pages, cap * sizeof(*pages), PSRAM_CAPS);
        if (!pages) return false;
        s_pages = pages;
        s_capacity = cap;
    }
    s_pages[s_count++] = off;
    return true;
}

// 段首空白：半角空格、制表符、全角空格、不换行空格。/ Leading blanks: space, tab, ideographic and no-break space.
static size_t blank_size(size_t at) {
    if (at >= s_len) return 0;
    const unsigned char* p = (const unsigned char*)s_text + at;
    if (p[0] == ' ' || p[0] == '\t') return 1;
    if (at + 2 < s_len && p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x80) return 3;
    if (at + 1 < s_len && p[0] == 0xC2 && p[1] == 0xA0) return 2;
    return 0;
}

// 折行时保留原文字节位置；CRLF 算一个段落边界。开了首行缩进时，段首先去掉原有空白，再统一空出两个字宽（indent 返回）。
// Preserve source offsets while wrapping; CRLF is one paragraph boundary. With first-line indent on, a paragraph's own
// leading blanks are dropped and a uniform two-character indent is returned in indent.
static bool take_line(size_t off, size_t* next, bool* paragraph_end, int* px, bool* heading, int* indent) {
    const blk_t* block = block_at(off);
    *heading = block && block->heading;
    *px = s_px + (*heading ? 8 : 0);
    *indent = 0;
    size_t limit = block ? block->offset + block->len : s_len;
    size_t end = off;
    int64_t width = 0;
    s_line[0] = 0;
    *paragraph_end = false;
    if (block && (block->image || block->image_src)) {
        *heading = false;
        *next = limit + (limit < s_len && s_text[limit] == '\n');
        return *next > off;
    }
    const bool para_start = off == 0 || s_text[off - 1] == '\n' || s_text[off - 1] == '\r' || (block && block->offset == off);
    size_t text_from = off;
    if (s_indent && para_start && !*heading) {
        for (size_t n; end < limit && (n = blank_size(end));) end += n;
        text_from = end;
        // 空行不缩进。/ Blank lines get no indent.
        if (end < limit && s_text[end] != '\r' && s_text[end] != '\n') {
            *indent = 2 * ttf_text_width_px(*px, "中");
            if (*indent * 2 > s_rect.width) *indent = 0;
            width = *indent;
        }
    }
    // 英文这类按词折行：记下最近一个能折的位置，放不下时退回那里，整个词挪到下一行；一个词比整行还长才从中间断。
    // 折行处的空格不带到下一行。/ Word wrapping for English and the like: remember the last place a line may break and,
    // when the line overflows, go back there so the whole word moves down; only a word longer than the line is split.
    // Spaces at the break are not carried to the next line.
    size_t brk = 0;
    uint32_t prev = 0;
    bool wrapped = false;
    while (end < limit && s_text[end] != '\r' && s_text[end] != '\n') {
        size_t n = codepoint_size(s_text + end, s_len - end);
        if (!n) return false;
        const uint32_t cp = codepoint_at(s_text + end, n);
        if (end > text_from && break_before(prev, cp)) brk = end;
        // 字体逐字取整后累加 advance；单字测量避免反复扫描整行前缀。
        // Font advances are rounded per glyph and summed; measure each glyph once instead of every prefix.
        char glyph[5];
        memcpy(glyph, s_text + end, n);
        glyph[n] = 0;
        int64_t candidate = width + ttf_text_width_px(*px, glyph);
        if (candidate < 0) return false;
        if (candidate > s_rect.width) {
            if (end == text_from) return false;
            size_t cut = 0;
            // 词内还有 Liang 断点时就带一个显示连字符折行，别把整词推下去，也别硬断。
            // Prefer a Liang break with a display hyphen inside the word over moving it whole or splitting it raw.
            if (cp != ' ' && !break_before(prev, cp) && !*heading &&
                hyphenate_prefix(end, width, limit, *px, &cut)) {
                end = cut;
                s_line[cut - text_from] = '-';
                s_line[cut - text_from + 1] = 0;
            } else if (cp != ' ' && !break_before(prev, cp) && brk > text_from) {
                end = brk;
                s_line[end - text_from] = 0;
            }
            wrapped = true;
            break;
        }
        width = candidate;
        memcpy(s_line + end - text_from, glyph, n);
        s_line[end - text_from + n] = 0;
        end += n;
        prev = cp;
    }
    *next = end;
    if (wrapped) while (*next < limit && s_text[*next] == ' ') (*next)++;
    // 行尾（或折行处的空格后面）是换行：吃掉它，这一段结束。/ A line break at the end (or after the spaces at a wrap):
    // consume it; the paragraph ends.
    const size_t at = *next;
    if (at < s_len && (s_text[at] == '\r' || s_text[at] == '\n')) {
        *next = at + 1;
        if (s_text[at] == '\r' && *next < s_len && s_text[*next] == '\n') (*next)++;
        *paragraph_end = true;
    }
    return *next > off;
}

// 忽略空行时，只有空白的整段不占高度、不加段距，也不会成为页首。图片块不算空行。
// With blank lines skipped, a paragraph of only blanks takes no height or gap and never starts a page. Image blocks
// are not blank.
static bool skip_line(size_t off) {
    if (!s_skip_blank) return false;
    const blk_t* block = block_at(off);
    if (block && (block->image || block->image_src)) return false;
    if (!(off == 0 || s_text[off - 1] == '\n' || s_text[off - 1] == '\r' || (block && block->offset == off))) return false;
    const size_t limit = block ? block->offset + block->len : s_len;
    for (size_t n; off < limit && (n = blank_size(off));) off += n;
    return off >= limit || s_text[off] == '\r' || s_text[off] == '\n';
}

bool book_layout_build(const char* utf8, size_t len, EpdRect rect, int px) {
    return book_layout_build_blocks(utf8, len, NULL, 0, rect, px);
}

bool book_layout_build_blocks(const char* utf8, size_t len, const blk_t* blocks, size_t count, EpdRect rect, int px) {
    return book_layout_begin_blocks(utf8, len, blocks, count, rect, px) && book_layout_extend(PAGE_MAX);
}

bool book_layout_begin_blocks(const char* utf8, size_t len, const blk_t* blocks, size_t count, EpdRect rect, int px) {
    book_layout_free();
    if ((!utf8 && len) || len == SIZE_MAX || px <= 0 || px > INT_MAX / 3 ||
        rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
        rect.x > INT_MAX - rect.width || rect.y > INT_MAX - rect.height) return false;
    int line_height = text_line_height(px);
    if (line_height > rect.height) return false;
    for (size_t off = 0; off < len;) {
        size_t n = codepoint_size(utf8 + off, len - off);
        if (!n) return false;
        off += n;
    }
    if (count) {
        if (!blocks || count > HTML_TEXT_MAX_BLOCKS) return false;
        size_t expected = 0;
        for (size_t i = 0; i < count; ++i) {
            const blk_t* b = &blocks[i];
            if (b->image && (!b->image_width || !b->image_height)) return false;
            if (b->offset != expected || b->offset >= len || !b->len || b->len > len - b->offset ||
                ((unsigned char)utf8[b->offset] & 0xc0) == 0x80) return false;
            size_t end = b->offset + b->len;
            if (i + 1 < count) {
                if (end >= len || utf8[end] != '\n') return false;
                expected = end + 1;
            } else if (end != len) return false;
        }
    }
    s_blocks = blocks;
    s_block_count = count;
    s_text = utf8;
    s_len = len;
    s_px = px;
    s_rect = rect;
    s_line = heap_caps_malloc(len + 1, PSRAM_CAPS);
    if (!s_line || !append_page(0)) goto fail;
    return book_layout_extend(2);
fail:
    book_layout_free();
    return false;
}

bool book_layout_extend(size_t pages) {
    if (!s_count) return false;
    if (!pages || s_complete) return true;
    size_t target = pages > PAGE_MAX - book_layout_page_count() ? PAGE_MAX : book_layout_page_count() + pages;
    while (s_scan < s_len) {
        size_t next;
        bool paragraph_end, heading;
        int line_px, indent;
        if (!take_line(s_scan, &next, &paragraph_end, &line_px, &heading, &indent)) goto fail;
        if (skip_line(s_scan)) { s_scan = next; continue; }
        const blk_t* block = block_at(s_scan);
        if (!s_images_visible && block && (block->image || block->image_src)) { s_scan = next; continue; }
        int line_height = row_height(block, line_px);
        if (line_height > s_rect.height) goto fail;
        if (s_used + line_height > s_rect.height) {
            if (!append_page(s_scan)) goto fail;
            s_used = 0;
            if (book_layout_page_count() >= target) return true;
        }
        s_used += line_height;
        if (paragraph_end) s_used += para_gap(line_height, heading);
        s_scan = next;
    }
    s_complete = true;
    return true;
fail:
    book_layout_free();
    return false;
}

size_t book_layout_page_count(void) { return s_count ? s_count - !s_complete : 0; }
bool book_layout_complete(void) { return s_complete; }

size_t book_layout_page_start_offset(size_t page) {
    return page < s_count ? s_pages[page] : s_len;
}

size_t book_layout_page_for_offset(size_t off) {
    size_t lo = 0, hi = book_layout_page_count();
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s_pages[mid] <= off) lo = mid;
        else hi = mid;
    }
    return lo;
}

void book_layout_draw_page(uint8_t* fb, size_t page, EpdRect rect, int px) {
    if (!fb || page >= book_layout_page_count() || px != s_px || rect.width != s_rect.width ||
        rect.height != s_rect.height || rect.x < 0 || rect.y < 0 ||
        rect.x > INT_MAX - rect.width || rect.y > INT_MAX - rect.height) return;
    size_t off = s_pages[page];
    size_t end = page + 1 < s_count ? s_pages[page + 1] : s_len;
    int64_t used = 0;
    while (off < end) {
        size_t next;
        bool paragraph_end, heading;
        int line_px, indent;
        if (!take_line(off, &next, &paragraph_end, &line_px, &heading, &indent)) return;
        if (skip_line(off)) { off = next; continue; }
        const blk_t* block = block_at(off);
        if (!s_images_visible && block && (block->image || block->image_src)) { off = next; continue; }
        int line_height = row_height(block, line_px);
        int image_width = 0;
        if (image_ready(block)) image_size(block, &image_width, &line_height);
        if (used + line_height > rect.height) return;
        if (image_width && block->image && block->pix_width && block->pix_height) {
            // 像素按显示大小解好，通常一比一；尺寸差一两点时就近取样。/ Pixels are decoded at display size, normally one
            // to one; nearest sampling covers an off-by-one.
            int left = rect.x + (rect.width - image_width) / 2;
            for (int y = 0; y < line_height; ++y) {
                const size_t row = (size_t)((int64_t)y * block->pix_height / line_height) * block->pix_width;
                for (int x = 0; x < image_width; ++x)
                    epd_draw_pixel(left + x, rect.y + (int)used + y, block->image[row + (size_t)((int64_t)x * block->pix_width / image_width)], fb);
            }
        } else if (image_width) {
            // 量好了但没解出来（内存不够或图坏了）：按图的大小画一个框。/ Measured but not decoded (short of memory or a
            // broken image): a frame of the image's size.
            draw_frame(fb, (EpdRect){rect.x + (rect.width - image_width) / 2, rect.y + (int)used, image_width, line_height});
        } else if (block && block->image_src) {
            draw_placeholder(fb, block, placeholder_rect(rect, (int)used, line_height));
        } else if (s_line[0]) {
            // 颜色是 8 位灰（高 4 位落进屏缓冲）。原来写 0/15，混出来的灰全在低 4 位，边缘像素一律画成纯黑，正文
            // 等于没有抗锯齿。/ Colors are 8-bit gray (the top nibble lands in the framebuffer). The old 0/15 blended
            // into the low nibble only, so every edge pixel came out solid black: body text had no antialiasing.
            ttf_draw_text_px(fb, rect.x + indent, rect.y + (int)used + ttf_ascender_px(line_px), line_px,
                             s_line, EPD_DRAW_ALIGN_LEFT, 0x00, 0xFF);
            if (s_underline && !heading) {
                // 行下虚线：落在字下方、行间空白的中间，整行宽。/ Dashed rule under the text, mid-way into the line gap.
                const int gap = line_height - line_px;
                const int y = rect.y + (int)used + line_px + (gap > 6 ? gap / 2 : 3);
                if (y < rect.y + rect.height)
                    for (int x = rect.x; x < rect.x + rect.width; ++x) if (x % 6 < 4) epd_draw_pixel(x, y, 0x80, fb);
            }
        }
        used += line_height;
        if (paragraph_end) used += para_gap(line_height, heading);
        off = next;
    }
}
size_t book_layout_page_images(size_t page, blk_t** out, size_t max) {
    if (!s_images_visible) return 0;
    if (page >= book_layout_page_count() || !out) return 0;
    size_t off = s_pages[page], end = page + 1 < s_count ? s_pages[page + 1] : s_len, n = 0;
    while (off < end && n < max) {
        size_t next; bool paragraph_end, heading; int px, indent;
        if (!take_line(off, &next, &paragraph_end, &px, &heading, &indent)) break;
        const blk_t* block = block_at(off);
        if (block && block->image_src && image_ready(block)) out[n++] = (blk_t*)block;
        off = next;
    }
    return n;
}
size_t book_layout_image_at(size_t page, EpdRect rect, int x, int y, EpdRect* hit) {
    if (!s_images_visible) return SIZE_MAX;
    if (page >= book_layout_page_count() || rect.width != s_rect.width || rect.height != s_rect.height ||
        rect.x < 0 || rect.y < 0 || rect.x > INT_MAX - rect.width || rect.y > INT_MAX - rect.height ||
        x < rect.x || y < rect.y || x >= rect.x + rect.width || y >= rect.y + rect.height) return SIZE_MAX;
    size_t off = s_pages[page], end = page + 1 < s_count ? s_pages[page + 1] : s_len;
    int64_t used = 0;
    while (off < end) {
        size_t next; bool paragraph_end, heading; int px, indent;
        if (!take_line(off, &next, &paragraph_end, &px, &heading, &indent)) return SIZE_MAX;
        if (skip_line(off)) { off = next; continue; }
        const blk_t* block = block_at(off);
        int height = row_height(block, px);
        if (used + height > rect.height) return SIZE_MAX;
        if (block && block->image_src && !block->image) {
            EpdRect area = placeholder_rect(rect, (int)used, height);
            if (x >= area.x && x < area.x + area.width && y >= area.y && y < area.y + area.height) {
                if (hit) *hit = area;
                return (size_t)(block - s_blocks);
            }
        }
        used += height;
        if (paragraph_end) used += para_gap(height, heading);
        off = next;
    }
    return SIZE_MAX;
}
