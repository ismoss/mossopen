/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：book_layout 的主机测试：按词折行、Liang 软连字符、CJK 逐字与块表路径。
 * English: Host test for book_layout: word wrapping, Liang soft hyphens, CJK and block paths.
 *
 * 直接 include 生产 book_layout.c（同 tools/font_tests 的 cc + stubs 做法），用固定字宽模型：
 * ASCII 半角 = px/2，其它码位 = px。测试只读 static 状态来查看折行结果。
 * Includes the production book_layout.c directly and uses a fixed glyph-width model.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../components/tos_book/book_layout.c"

static int g_checks;
static int g_fails;

#define CHECK(cond)                                                             \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(cond)) {                                                          \
            ++g_fails;                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
        }                                                                       \
    } while (0)

/* ---- 固定字宽模型：ASCII 单字节 px/2，其余码位 px ---- */

int ttf_text_width_px(int pixel_height, const char* text) {
    int w = 0;
    const unsigned char* p = (const unsigned char*)text;
    while (p && *p) {
        unsigned char c = *p;
        int n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : 4;
        w += n == 1 ? pixel_height / 2 : pixel_height;
        p += n;
    }
    return w;
}

int ttf_ascender_px(int pixel_height) { return pixel_height * 3 / 4; }

void ttf_draw_text_px(uint8_t* framebuffer, int x, int y, int pixel_height, const char* text,
                      enum EpdFontFlags align, uint8_t fg, uint8_t bg) {
    (void)framebuffer; (void)x; (void)y; (void)pixel_height; (void)text;
    (void)align; (void)fg; (void)bg;
}

const char* tos_tr(const char* zh) { return zh; }

void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* framebuffer) {
    (void)x; (void)y; (void)color; (void)framebuffer;
}

/* ---- 折行结果收集 ---- */

#define MAX_LINES 64
static char g_line[MAX_LINES][512];
static int g_n;

static int collect_blocks(const char* text, int px, int width, int height,
                          const blk_t* blocks, size_t count) {
    g_n = 0;
    EpdRect rect = {0, 0, width, height};
    if (!book_layout_begin_blocks(text, strlen(text), blocks, count, rect, px)) return -1;
    size_t off = 0;
    while (off < s_len && g_n < MAX_LINES) {
        size_t next;
        bool pe, heading;
        int lpx, indent;
        if (!take_line(off, &next, &pe, &lpx, &heading, &indent)) break;
        if (skip_line(off)) { off = next; continue; }
        snprintf(g_line[g_n], sizeof g_line[g_n], "%s", s_line);
        ++g_n;
        off = next;
    }
    book_layout_free();
    return g_n;
}

static int collect(const char* text, int px, int width, int height) {
    return collect_blocks(text, px, width, height, NULL, 0);
}

static void dump(const char* name) {
    printf("-- %s: %d lines\n", name, g_n);
    for (int i = 0; i < g_n; ++i) printf("  [%d] %s\n", i, g_line[i]);
}

static bool has_hyphen(const char* s) { return strchr(s, '-') != NULL; }

static void trim_right(char* s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
}

int main(void) {
    /* 1) CJK 逐字折行不受影响，无连字符。 */
    {
        const char* t = "一二三四五六七八九十";
        int n = collect(t, 40, 200, 2000);
        dump("cjk");
        CHECK(n == 2);
        CHECK(strcmp(g_line[0], "一二三四五") == 0);
        CHECK(strcmp(g_line[1], "六七八九十") == 0);
        CHECK(!has_hyphen(g_line[0]) && !has_hyphen(g_line[1]));
    }

    /* 2) 老行为：英文按词折行，整个词挪到下一行，行尾没有半截词。 */
    {
        const char* t = "The quick brown fox jumps over the lazy dog";
        int n = collect(t, 40, 200, 2000);
        dump("words");
        CHECK(n >= 3);
        for (int i = 0; i < n; ++i) {
            char tmp[512];
            snprintf(tmp, sizeof tmp, "%s", g_line[i]);
            trim_right(tmp);
            CHECK(tmp[0] != 0);
            CHECK(!has_hyphen(g_line[i]));
            CHECK(ttf_text_width_px(40, tmp) <= 200);
        }
        char tmp[512];
        snprintf(tmp, sizeof tmp, "%s", g_line[0]);
        trim_right(tmp);
        CHECK(strcmp(tmp, "The quick") == 0);
    }

    /* 3) 长词溢出：Liang 断点 + 行尾连字符，拼回去等于原词。 */
    {
        const char* t = "internationalization";
        int n = collect(t, 40, 200, 2000);
        dump("hyphen");
        CHECK(n >= 2);
        CHECK(g_line[0][strlen(g_line[0]) - 1] == '-');
        for (int i = 0; i < n; ++i) CHECK(ttf_text_width_px(40, g_line[i]) <= 200);
        char joined[512] = {0};
        for (int i = 0; i < n; ++i) {
            size_t l = strlen(g_line[i]);
            if (l && g_line[i][l - 1] == '-') {
                strncat(joined, g_line[i], l - 1);
            } else {
                strcat(joined, g_line[i]);
            }
        }
        CHECK(strcmp(joined, t) == 0);
    }

    /* 4) 块表（EPUB）路径：同样走连字符。 */
    {
        const char* t = "aaa bbb internationalization\nccc";
        blk_t blocks[2];
        memset(blocks, 0, sizeof blocks);
        blocks[0].offset = 0;
        blocks[0].len = strlen("aaa bbb internationalization");
        blocks[1].offset = blocks[0].len + 1;
        blocks[1].len = strlen("ccc");
        int n = collect_blocks(t, 40, 200, 2000, blocks, 2);
        dump("epub-blocks");
        CHECK(n >= 2);
        bool hyphen_seen = false;
        for (int i = 0; i < n; ++i) hyphen_seen = hyphen_seen || has_hyphen(g_line[i]);
        CHECK(hyphen_seen);
    }

    /* 5) 标题块不搞软连字符（保持老行为：硬断）。 */
    {
        const char* t = "internationalization";
        blk_t blocks[1];
        memset(blocks, 0, sizeof blocks);
        blocks[0].offset = 0;
        blocks[0].len = strlen(t);
        blocks[0].heading = true;
        int n = collect_blocks(t, 40, 200, 2000, blocks, 1);
        dump("heading");
        CHECK(n >= 2);
        for (int i = 0; i < n; ++i) CHECK(!has_hyphen(g_line[i]));
    }

    printf("%d checks, %d fails\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
