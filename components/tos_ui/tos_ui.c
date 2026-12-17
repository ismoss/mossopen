/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：渲染层实现。提交一棵树时：先把积木排成一串“格子”（每个格子属于某一页、有矩形和内容哈希），
 * 再把当前页整页画进帧缓冲，最后和上一帧的格子比较，只把变化的矩形交给调用方去刷。
 *
 * English: Renderer. On commit the tree is laid out into a list of boxes (each on one page, with a rectangle and a
 * content hash); the current page is drawn into the framebuffer in full; boxes are then compared with the previous
 * frame and only the changed rectangles go back to the caller to present.
 *
 * 冻结：帧缓冲每次整页重画，差异只决定刷哪里；按下态用 DU 画，网点落在白底上时也用 DU 擦，落在灰底上（新样式的
 * 浅灰图标块）时擦掉用灰阶刷，灰底才还原得回来。（以前规定按下态只画在白底上；2026-12 界面改成浅灰图标块，桌面图标
 * 按下也要有反馈，所以改成按底色选擦掉的刷法。）
 * Frozen: the framebuffer is redrawn in full every time and the diff only decides what to present; the pressed state
 * is drawn with DU and cleared with DU when its dots sit on white, but with a gray refresh when they sit on gray (the
 * light gray icon tiles of the new style), the only way the gray comes back. (The pressed state used to be allowed on
 * white only; the 2026-12 redesign made icon tiles light gray and they still need press feedback, so the clearing
 * refresh now follows the ground.)
 */

#include "tos_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <ctype.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ttf_font.h"
#include "tos_i18n.h"
#include "tos_ui_priv.h"
#include "book_layout.h"
#include "vendor/qrcodegen.h"
#include "e0470_page_turn.h"

static const char* TAG = "tos_ui";

#define INK_BLACK 0x00
#define INK_DARK 0x44
#define INK_GRAY 0x77
// 次要文字（摘要、小标题、右边的值）用深灰，照 Treader 的 #333：中灰的小字在 16 级灰墨水屏上边缘发虚。变灰的按钮、
// 占位提示仍用 INK_GRAY。/ Secondary text (summaries, captions, trailing values) is dark gray, as Treader's #333: small
// mid-gray type looks blurry on a 16-level e-ink panel. Disabled buttons and placeholders keep INK_GRAY.
static uint8_t s_ink_sub = 0x33;
#define INK_SUB s_ink_sub
#define INK_LINE 0xAA
#define INK_LIGHT 0xDD
// 设置分组的卡片框和行间细线：比正文分隔线深一点，照 mossread 的 0x70 / 0x60。/ The settings card outline and the
// divider between its rows: a little darker than a body separator, as mossread's 0x70 / 0x60.
#define INK_CARD 0x70
#define INK_HAIR 0x60
// 分段选择的轨道：比 INK_LIGHT 再浅一点，黑字在上面也清楚。/ The segmented track: a shade lighter than INK_LIGHT so
// black text on it stays clear.
#define SEG_TRACK 0xEE
#define INK_WHITE 0xFF

// 左右页边距和细线不随显示大小放大（同 Treader 规则）。/ Side margins and hairlines do not scale (Treader rule).
#define MARGIN 32
#define HAIRLINE 1

/* ---- 树 / Tree ---- */

#define ARENA_CHUNK (16 * 1024)

typedef struct chunk {
    struct chunk* next;
    size_t used, cap;
    uint8_t data[];
} chunk_t;

struct tos_tree {
    chunk_t* chunks;
    tos_node_t* root;
    char keep[64];   // 记住页码用的名字，空是不记 / Name its page is remembered under; empty is not remembered
    // 页面自己的正文设置（固件 0.0.36 起）：比系统正文字号大几档、行距档位（0 默认）、点左右两边翻页。/ The page's
    // own body text settings (firmware 0.0.36+): steps above the system body size, the line spacing level (0 the
    // default) and turning pages by tapping the left or right side.
    int text_step, text_lead;
    bool tap_turn;
    int open_at;     // 第一次显示时翻到正文第几块所在的页，-1 不翻 / Body block whose page shows first, -1 for none
};

static void* arena_alloc(tos_tree_t* t, size_t n) {
    n = (n + 7) & ~(size_t)7;
    chunk_t* c = t->chunks;
    if (!c || c->used + n > c->cap) {
        const size_t cap = n > ARENA_CHUNK ? n : ARENA_CHUNK;
        c = heap_caps_malloc(sizeof(chunk_t) + cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!c) return NULL;
        c->next = t->chunks;
        c->used = 0;
        c->cap = cap;
        t->chunks = c;
    }
    void* p = c->data + c->used;
    c->used += n;
    memset(p, 0, n);
    return p;
}

tos_tree_t* tos_tree_new(void) {
    tos_tree_t* t = heap_caps_calloc(1, sizeof(*t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (t) t->open_at = -1;
    return t;
}

void tos_tree_keep_page(tos_tree_t* t, const char* key) {
    if (t) snprintf(t->keep, sizeof(t->keep), "%s", key ? key : "");
}

void tos_tree_page_opts(tos_tree_t* t, bool tap_turn, int text_step, int text_lead) {
    if (!t) return;
    t->tap_turn = tap_turn;
    t->text_step = text_step < TOS_TEXT_STEP_MIN ? TOS_TEXT_STEP_MIN : text_step > TOS_TEXT_STEP_MAX ? TOS_TEXT_STEP_MAX : text_step;
    t->text_lead = text_lead < 0 || text_lead > TOS_TEXT_LEAD_MAX ? 0 : text_lead;
}

void tos_tree_scroll(tos_tree_t* t) {
    if (t && t->root) t->root->flags |= TOS_F_SCROLL;
}

void tos_tree_open_at(tos_tree_t* t, int block) {
    if (t) t->open_at = block;
}

void tos_tree_free(tos_tree_t* t) {
    if (!t) return;
    for (chunk_t* c = t->chunks; c;) {
        chunk_t* n = c->next;
        heap_caps_free(c);
        c = n;
    }
    heap_caps_free(t);
}

void* tos_alloc(tos_tree_t* t, size_t n) { return arena_alloc(t, n); }

const char* tos_str(tos_tree_t* t, const char* s) {
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char* p = arena_alloc(t, n);
    if (p) memcpy(p, s, n);
    return p;
}

tos_node_t* tos_add(tos_tree_t* t, tos_node_t* parent, tos_kind_t kind, const char* text) {
    tos_node_t* n = arena_alloc(t, sizeof(*n));
    if (!n) return NULL;
    n->kind = kind;
    n->text = tos_str(t, text);
    if (!parent) {
        if (!t->root) t->root = n;
        return n;
    }
    if (parent->last) parent->last->next = n;
    else parent->child = n;
    parent->last = n;
    return n;
}

/* ---- 尺寸 / Metrics ---- */

static uint8_t* s_fb;
static uint8_t* s_dot_save;   // 按下态网点前存下的那块 / The area saved before the pressed dots
static bool s_dot_gray;       // 网点有落在灰底上的：擦掉要用灰阶刷 / Some dots sit on gray: clearing needs a gray refresh
static EpdRect s_dot_r;
static EpdRect s_frame_dirty;   // 要用灰阶刷的 frame 区域（挡着时贴的、按下反馈擦掉的）/ Frame areas to present in
                                // gray (applied while covered, press feedback cleared)
static bool s_mark_gray;        // 按下反馈在 frame 上：擦掉要用灰阶刷 / The press feedback is on a frame: clearing needs gray
static bool s_frame_long;       // 这一按已经给过 long / This press already gave a long
static int s_w, s_h, s_scale = 100;

void tos_ui_set_scale(int pct) { s_scale = pct < 100 ? 100 : pct > 200 ? 200 : pct; }
int tos_ui_scale(void) { return s_scale; }
static int S(int v) { return (v * s_scale + 50) / 100; }

// 底部一条（2026-12 起）：左边是底栏按钮（只画图标），右边固定一对上下翻页键，翻不了时变灰；没有底栏的页面这一条
// 只有翻页键。以前底栏占整条、翻页条另起一行压在它上面，两条一共要 216 点高，网格页常常少一行。没有标题、返回和
// 按钮的页面（桌面）标题栏只留状态栏的高度。
// The bottom bar (from 2026-12): dock buttons on the left (pictograms only) and a fixed pair of up / down page keys on
// the right, grayed when they cannot turn; pages without a dock show only the page keys there. The dock used to take
// the whole bar with the pager as its own row above it, 216 points between them, often costing grid pages a row. A
// page with no title, back or actions (the launcher) keeps only the status bar's height for its header.
static bool s_dock, s_bare, s_full;
static bool s_bar_dock;   // 屏上那条底栏画的时候有没有底栏按钮 / Whether the bar on screen was drawn with a dock
static int s_bar_page;    // 屏上翻页键按哪一页画的 / The page the on-screen page keys were drawn for
static int dock_h(void) { return S(96); }
static EpdRect dock_rect(void) { return (EpdRect){0, s_h - dock_h(), s_w, dock_h()}; }
static int header_h(void) { return s_full ? 0 : s_bare ? S(76) : S(152); }
static int pager_h(void) { return S(88); }
static int bar_h(void) { return s_dock ? dock_h() : pager_h(); }
static int body_top(void) { return s_full ? 0 : header_h() + S(8); }
// 全屏页不留翻页键（frame 这类一页放得下的），有底栏也只画按钮。/ Full-screen pages leave no page keys (frames and
// the like fit on one page); a dock there has buttons only.
static int body_bottom(void) { return s_full ? (s_dock ? dock_rect().y - S(8) : s_h) : s_h - bar_h() - S(8); }
static int content_w(void) { return s_w - 2 * MARGIN; }

/* ---- 格子 / Boxes ---- */

typedef enum {
    BX_HEADER, BX_BLOCK, BX_SWITCH, BX_TAB, BX_CELL, BX_PAGER, BX_DIALOG, BX_APP, BX_DOCK, BX_CANVAS, BX_FRAME, BX_FBUSY,
    BX_SHELF
} box_role_t;

typedef struct {
    const tos_node_t* node;
    box_role_t role;
    int page;
    EpdRect r;
    int line0, line1;   // TEXT 的行范围 / TEXT line range
    int index;          // TAB 的分段 / TAB segment
    int grp_top;        // GROUP 行：这一块卡片的顶 / GROUP row: the card's top
    int grp_h;          // GROUP 行：这一块卡片的总高 / GROUP row: the card's height
    bool grp_first;     // GROUP 行的第一行：画上边圆角 / First row of a GROUP card: rounds the top
    bool grp_last;      // GROUP 行的最后一行：不画行间细线、画下边圆角 / Last row: no divider, rounds the bottom
    bool bw;            // 只有黑白，可以 DU / Black and white only, DU-safe
    bool shown;         // 图已经画出来过，指纹里算过 / Its picture has been drawn and folded into the hash
    bool diffed;        // 这次比较里画布已经按指令比过 / This diff already compared it op by op as a canvas
    uint32_t hash;
} box_t;

typedef struct {
    box_t* v;
    int n, cap;
} boxes_t;

static box_t* box_push(boxes_t* b) {
    if (b->n == b->cap) {
        const int cap = b->cap ? b->cap * 2 : 64;
        box_t* v = heap_caps_realloc(b->v, (size_t)cap * sizeof(*v), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!v) return NULL;
        b->v = v;
        b->cap = cap;
    }
    box_t* x = &b->v[b->n++];
    memset(x, 0, sizeof(*x));
    return x;
}

// TEXT 的折行结果：每行起止字节。/ TEXT line breaks: start and end byte of each line.
typedef struct {
    const tos_node_t* node;
    int* starts;
    int* ends;
    int n;
} lines_t;

#define MAX_TEXTS 32

typedef struct {
    tos_tree_t* tree;
    boxes_t boxes;
    lines_t texts[MAX_TEXTS];
    int text_n;
    int pages;
} frame_t;

static frame_t s_cur, s_prev;
static int s_page;
static bool s_scroll;    // 当前页是整页滚动 / The current page scrolls as one page
static int s_scroll_y;   // 滚过去的像素 / Pixels scrolled
static int s_scroll_max; // 最多能滚多少 / How far it can scroll

static void frame_free(frame_t* f) {
    for (int i = 0; i < f->text_n; i++) {
        heap_caps_free(f->texts[i].starts);
        heap_caps_free(f->texts[i].ends);
    }
    heap_caps_free(f->boxes.v);
    tos_tree_free(f->tree);
    memset(f, 0, sizeof(*f));
}

/* ---- 文字 / Text ---- */

static void text_at(int x, int y_top, int px, const char* s, enum EpdFontFlags align, uint8_t fg, uint8_t bg, bool bw) {
    if (!s || !s[0]) return;
    const int base = y_top + ttf_ascender_px(px);
    if (bw) ttf_draw_text_px_bw(s_fb, x, base, px, s, align, fg, bg);
    else ttf_draw_text_px(s_fb, x, base, px, s, align, fg, bg);
}

// 按文字自己的行高在 cy 上垂直居中：和图标、电池共用一条中心线。mossread 的状态栏就是这么对齐的
// （ui_text_fixed_vc：基线落在 cy+(above-below)/2）。用 ascender 定位会让数字看着偏高或偏低。
// / Centre on cy by the text's own line metrics, so it shares one centreline with glyphs and the battery — the way
// mossread's status bar aligns (ui_text_fixed_vc puts the baseline at cy+(above-below)/2). Ascender-based placement
// makes numbers sit visibly high or low.
static void text_vc(int x, int cy, int px, const char* s, enum EpdFontFlags align, uint8_t fg, uint8_t bg, bool bw) {
    if (!s || !s[0]) return;
    int above = 0, below = 0;
    ttf_measure_line_px(px, s, &above, &below);
    const int base = cy + (above - below) / 2;
    if (bw) ttf_draw_text_px_bw(s_fb, x, base, px, s, align, fg, bg);
    else ttf_draw_text_px(s_fb, x, base, px, s, align, fg, bg);
}

static int s_depth, s_bold_weight = 750;
static void bold(bool on) { ttf_set_weight(on ? s_bold_weight : ttf_base_weight()); }

void tos_ui_set_text_depth(int level) {
    static const int BODY[5] = {400, 500, 600, 700, 800}, BOLD[5] = {700, 750, 800, 800, 800};
    static const uint8_t SUB[5] = {0x55, 0x33, 0x11, 0x00, 0x00};
    if (level < 0 || level > 4) level = 1;
    s_depth = level;
    s_bold_weight = BOLD[level];
    s_ink_sub = SUB[level];
    ttf_set_base_weight(BODY[level]);
}

int tos_ui_text_depth(void) { return s_depth; }

static bool s_book_images = true;
void tos_ui_set_book_images(bool visible) {
    s_book_images = visible;
    book_layout_set_images_visible(visible);
}
bool tos_ui_book_images(void) { return s_book_images; }

static int utf8_len(unsigned char c) { return c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4; }

// 宽度超出就截断加“…”，写进 out。/ Cut with an ellipsis to fit max_w, into out.
static const char* fit(const char* s, int px, int max_w, char* out, size_t cap) {
    if (!s) return "";
    if (ttf_text_width_px(px, s) <= max_w) return s;
    size_t n = 0;
    out[0] = 0;
    for (size_t i = 0; s[i];) {
        const int l = utf8_len((unsigned char)s[i]);
        if (i + l + 4 >= cap) break;
        char tmp[512];
        memcpy(tmp, s, i + l);
        memcpy(tmp + i + l, "…", 4);
        if (ttf_text_width_px(px, tmp) > max_w) break;
        i += l;
        n = i;
    }
    memcpy(out, s, n);
    memcpy(out + n, "…", 4);
    return out;
}

static bool closing_punct(const char* p) {
    static const char* const P[] = {"，", "。", "、", "；", "：", "！", "？", "）", "」", "』", "”", "’", "…", "》",
                                    ",", ".", ";", ":", "!", "?", ")"};
    for (size_t i = 0; i < sizeof(P) / sizeof(P[0]); i++)
        if (!strncmp(p, P[i], strlen(P[i]))) return true;
    return false;
}

// 正文段落：标准和 Treader 正文一样大（32），系统设置的正文字号一档 4 像素，页面自己可以再加减几档；行距按页面的
// 档位（默认 1.5 倍）。排版时按当前页面定下来，画的时候照用。/ Body paragraphs: standard matches Treader's body
// text (32), each step of the system body size is 4 pixels and a page may add or remove steps of its own; the line
// spacing follows the page's level (1.5 times by default). Set from the current page at layout and used when drawing.
static int s_body_size = TOS_BODY_SIZE_DEFAULT;
static int s_page_step, s_page_lead;
void tos_ui_set_body_size(int level) {
    s_body_size = level < 0 || level >= TOS_BODY_SIZE_N ? TOS_BODY_SIZE_DEFAULT : level;
}
int tos_ui_body_size(void) { return s_body_size; }
static int text_px(void) {
    int step = s_body_size - TOS_BODY_SIZE_DEFAULT + s_page_step;
    if (step < -2) step = -2;
    if (step > 14) step = 14;
    return S(32 + 4 * step);
}
static int text_lh(void) {
    // 紧凑 1.3、标准 1.5、宽松 1.75、很宽 2 倍。/ Tight 1.3, standard 1.5, loose 1.75, very loose 2 times.
    static const int TENTHS[TOS_TEXT_LEAD_MAX + 1] = {30, 26, 30, 35, 40};
    return text_px() * TENTHS[s_page_lead] / 20;
}

// 按宽度折行：中日文任意处可断，英文尽量在空格处断。/ Wrap to the width: CJK breaks anywhere, Latin at spaces
// when possible.
static lines_t wrap(const tos_node_t* node, const char* str, int px, int max_w) {
    lines_t L = {.node = node};
    const char* s = str ? str : "";
    const int len = (int)strlen(s);
    int cap = 16;
    L.starts = heap_caps_malloc(cap * sizeof(int), MALLOC_CAP_SPIRAM);
    L.ends = heap_caps_malloc(cap * sizeof(int), MALLOC_CAP_SPIRAM);
    char buf[1024];
    int i = 0;
    while (i <= len && L.starts && L.ends) {
        int line_start = i, last_space = -1, end = i, w_end = i;
        while (end < len && s[end] != '\n') {
            const int l = utf8_len((unsigned char)s[end]);
            const int n = end + l - line_start;
            if (n >= (int)sizeof(buf)) break;
            memcpy(buf, s + line_start, n);
            buf[n] = 0;
            if (ttf_text_width_px(px, buf) > max_w) break;
            if (s[end] == ' ') last_space = end;
            end += l;
            w_end = end;
        }
        int next;
        if (end < len && s[end] != '\n' && last_space > line_start && (unsigned char)s[w_end] < 0x80
            && s[w_end] != ' ') {
            w_end = last_space;
            next = last_space + 1;
        } else {
            next = end < len && s[end] == '\n' ? end + 1 : end;
            if (next == line_start) next = line_start + utf8_len((unsigned char)s[line_start]);
            // 断在空格上：空格不带到下一行。/ Broken at a space: do not carry it to the next line.
            if (end < len && s[end] == ' ') next = end + 1;
            // 避头：收尾标点不放行首，挂在这一行末尾。/ Closing punctuation never starts a line; it hangs at the end.
            if (end < len && s[end] != '\n' && closing_punct(s + end)) {
                w_end = end + utf8_len((unsigned char)s[end]);
                next = w_end;
            }
        }
        if (L.n == cap) {
            cap *= 2;
            L.starts = heap_caps_realloc(L.starts, cap * sizeof(int), MALLOC_CAP_SPIRAM);
            L.ends = heap_caps_realloc(L.ends, cap * sizeof(int), MALLOC_CAP_SPIRAM);
            if (!L.starts || !L.ends) break;
        }
        L.starts[L.n] = line_start;
        L.ends[L.n] = w_end;
        L.n++;
        if (next >= len) break;
        i = next;
    }
    return L;
}

/* ---- 形状 / Shapes ---- */

static void fill(EpdRect r, uint8_t c) {
    if (r.width <= 0 || r.height <= 0) return;
    // 整屏一个颜色：直接把整块内存填满（每字节两个点），不用一个点一个点地画。/ The whole screen in one colour: fill
    // the memory in one go (two dots per byte) instead of drawing dot by dot.
    if (r.x <= 0 && r.y <= 0 && r.x + r.width >= s_w && r.y + r.height >= s_h) {
        memset(s_fb, (c & 0xF0) | (c >> 4), (size_t)s_w * (size_t)s_h / 2);
        return;
    }
    epd_fill_rect(r, c, s_fb);
}

// 圆角矩形：逐行算缩进。/ Rounded rectangle: inset per row.
/* ---- 桌面背景（0.0.37 起）/ Desktop background (firmware 0.0.37+) ---- */

static char s_desk_path[208];
static int s_desk_fade;
static uint8_t* s_desk_fb;      // 帧缓冲排布的整屏背景，常驻 PSRAM / The full-screen background in framebuffer layout
static bool s_desk_failed;      // 这张读不出来，换图前不再试 / This one failed to load; not retried until it changes
static bool s_backdrop;         // 正在画的这一页铺了背景 / The page being drawn has the background
static void* (*s_desk_alloc)(size_t);
static void (*s_desk_release)(void*);
static void (*s_desk_fb_free)(void*);   // s_desk_fb 用哪个放 / How s_desk_fb is freed
static int s_desk_gen;          // 换一次背景加一 / Bumped on every background change
// 屏上那一页有没有背景、是哪一张：和要画的不一样时整屏刷，局部刷只会刷到格子。/ Whether the page on screen has the
// background, and which: when it differs from what is drawn, refresh the whole screen (a partial refresh only covers
// the boxes).
static bool s_shown_backdrop;
static int s_shown_gen;

void tos_ui_set_desktop(const char* path, int fade) {
    const char* p = path ? path : "";
    if (!strcmp(p, s_desk_path) && fade == s_desk_fade && (s_desk_fb || s_desk_failed || !p[0])) return;
    snprintf(s_desk_path, sizeof(s_desk_path), "%s", p);
    s_desk_fade = fade < 0 ? 0 : fade > 2 ? 2 : fade;
    tos_ui_desktop_release();
    s_desk_gen++;
}

void tos_ui_set_desktop_alloc(void* (*alloc)(size_t), void (*release)(void*)) {
    s_desk_alloc = alloc;
    s_desk_release = release;
}

void tos_ui_desktop_release(void) {
    if (s_desk_fb && s_desk_fb_free) s_desk_fb_free(s_desk_fb);
    s_desk_fb = NULL;
    s_desk_failed = false;   // 下一个应用的内存可能够 / The next app's memory may suffice
}

static void heap_free_fb(void* p) { heap_caps_free(p); }

bool tos_ui_desktop_shown(void) { return s_shown_backdrop; }

const uint8_t* tos_ui_desktop_fb(int* gen) {
    if (gen) *gen = s_desk_gen;
    return s_desk_fb;
}

// 要用时才读缓存；淡化在读进来时做：灰度往白里收（1 留六成深浅，2 留三成五）。/ The cache is read when first needed;
// fading happens as it loads, pulling grays toward white (1 keeps 60% of the depth, 2 keeps 35%).
bool tos_ui_desktop_load_into(uint8_t* fb) {
    if (!s_desk_path[0] || !fb || !s_w || !tos_ui_desktop_draw_into(s_desk_path, fb)) return false;
    const size_t n = (size_t)s_w * (size_t)s_h / 2;
    if (s_desk_fade) {
        const int keep = s_desk_fade == 1 ? 60 : 35;
        uint8_t lut[256];
        for (int b = 0; b < 256; b++) {
            const int hi = 15 - ((15 - (b >> 4)) * keep + 50) / 100, lo = 15 - ((15 - (b & 0x0F)) * keep + 50) / 100;
            lut[b] = (uint8_t)((hi << 4) | lo);
        }
        for (size_t i = 0; i < n; i++) fb[i] = lut[fb[i]];
    }
    return true;
}

// 要画铺背景的页面（只有桌面）时才读进来，放在桌面的原生区里；桌面停了跟着放掉。/ Read in only when a page with the
// background (the launcher's) is drawn, into the launcher's native area; dropped when the launcher stops.
static bool desk_ensure(void) {
    if (!s_desk_path[0] || s_desk_failed || !s_fb) return false;
    if (s_desk_fb) return true;
    const size_t n = (size_t)s_w * (size_t)s_h / 2;
    s_desk_fb = s_desk_alloc ? s_desk_alloc(n) : heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_desk_fb_free = s_desk_alloc ? s_desk_release : heap_free_fb;
    if (!s_desk_fb || !tos_ui_desktop_load_into(s_desk_fb)) {
        ESP_LOGW(TAG, "desktop background %s: cannot load (%s)", s_desk_path, s_desk_fb ? "no cache" : "no memory");
        if (s_desk_fb) s_desk_fb_free(s_desk_fb);
        s_desk_fb = NULL;
        s_desk_failed = true;
        return false;
    }
    return true;
}

static int corner_inset(int dy, int h, int rad) {
    int d = -1;
    if (dy < rad) d = rad - dy;
    else if (dy >= h - rad) d = dy - (h - rad) + 1;
    if (d < 0) return 0;
    int in = 0;
    while (in < rad && (rad - in) * (rad - in) + d * d > rad * rad) in++;
    return in;
}

static void fill_round(EpdRect r, int rad, uint8_t c) {
    if (rad * 2 > r.height) rad = r.height / 2;
    for (int dy = 0; dy < r.height; dy++) {
        const int in = corner_inset(dy, r.height, rad);
        fill((EpdRect){r.x + in, r.y + dy, r.width - 2 * in, 1}, c);
    }
}

static void stroke_round(EpdRect r, int rad, int t, uint8_t c, uint8_t inside) {
    fill_round(r, rad, c);
    fill_round((EpdRect){r.x + t, r.y + t, r.width - 2 * t, r.height - 2 * t}, rad > t ? rad - t : 0, inside);
}

// 圆角矩形只画一圈 t 像素的框，不盖住里面。/ A rounded-rectangle ring t pixels thick that does not cover the inside.
static void ring_round(EpdRect r, int rad, int t, uint8_t c) {
    if (r.width <= 0 || r.height <= 0 || t <= 0) return;
    if (rad * 2 > r.height) rad = r.height / 2;
    if (rad * 2 > r.width) rad = r.width / 2;
    if (t * 2 > r.height) t = r.height / 2;
    if (t * 2 > r.width) t = r.width / 2;
    const int ih = r.height - 2 * t, irad = rad > t ? rad - t : 0;
    for (int dy = 0; dy < r.height; dy++) {
        const int in = corner_inset(dy, r.height, rad);
        const int x0 = r.x + in, x1 = r.x + r.width - in;
        if (dy < t || dy >= r.height - t) {
            fill((EpdRect){x0, r.y + dy, x1 - x0, 1}, c);
            continue;
        }
        const int iin = corner_inset(dy - t, ih, irad);
        const int ix0 = r.x + t + iin, ix1 = r.x + r.width - t - iin;
        if (ix0 > x0) fill((EpdRect){x0, r.y + dy, ix0 - x0, 1}, c);
        if (x1 > ix1) fill((EpdRect){ix1, r.y + dy, x1 - ix1, 1}, c);
    }
}

static uint8_t px_get(int x, int y);
static void px_set(int x, int y, uint8_t v);
static void draw_acrylic_guard(EpdRect r);

static void hline(int x, int y, int w, uint8_t c) { fill((EpdRect){x, y, w, HAIRLINE}, c); }

// 粗线段：沿线按步铺 t×t 的方块。/ A thick segment: t-by-t squares stepped along the line.
static void thick_line(int x0, int y0, int x1, int y1, int t, uint8_t c) {
    const int dx = x1 - x0, dy = y1 - y0, n = (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) + 1;
    for (int i = 0; i < n; i++)
        fill((EpdRect){x0 + dx * i / n - t / 2, y0 + dy * i / n - t / 2, t, t}, c);
}

// 对勾（Material 3 的勾选、选中的分段）：画在 size 见方的格子里。/ A check mark (Material 3 checkboxes and selected
// segments), drawn in a size-square cell.
static void check_mark(int x, int y, int size, int t, uint8_t c) {
    const int ax = x + size * 12 / 100, ay = y + size * 52 / 100, bx = x + size * 40 / 100, by = y + size * 80 / 100;
    thick_line(ax, ay, bx, by, t, c);
    thick_line(bx, by, x + size * 88 / 100, y + size * 22 / 100, t, c);
}

// “‹ ›”直接画成两段粗线，比字体里的符号清楚。dir -1 朝左、+1 朝右。/ Draw a chevron as two thick strokes, crisper
// than the font glyph; dir -1 points left, +1 right.
static void chevron(int cx, int cy, int size, int dir, int t, uint8_t c) {
    const int half = size / 2, depth = size / 4;
    for (int i = 0; i <= half; i++) {
        const int x = cx + dir * (depth * 2 * i / half - depth);
        fill((EpdRect){x - t / 2, cy - half + i - t / 2, t, t}, c);
        fill((EpdRect){x - t / 2, cy + half - i - t / 2, t, t}, c);
    }
}

/* ---- 排版 / Layout ---- */

typedef struct {
    frame_t* f;
    int page;
    int y;
} cursor_t;


static void need(cursor_t* c, int h) {
    if (s_scroll) return;
    if (c->y + h > body_bottom() && c->y > body_top()) {
        c->page++;
        c->y = body_top();
    }
}

static box_t* place(cursor_t* c, const tos_node_t* n, box_role_t role, EpdRect r) {
    box_t* b = box_push(&c->f->boxes);
    if (!b) return NULL;
    b->node = n;
    b->role = role;
    b->page = c->page;
    b->r = r;
    return b;
}

static int block_h(const tos_node_t* n) {
    switch (n->kind) {
    case TOS_SECTION: return S(60);
    case TOS_TABS: return S(72);
    case TOS_ROW:
        // 并进分组卡片的行照 mossread：一行 82 高，行间不留空。/ A row inside a group card follows mossread: 82 tall,
        // no space between rows.
        if (n->flags & TOS_F_GROUP) return S(82);
        // 平铺行照 mossread 的 row()：行距 112，名字在行顶下 17，细线在 68 处。/ A flat row follows mossread's row():
        // rows are 112 apart, the name sits 17 below the row's top and the hairline at 68.
        if (n->flags & TOS_F_FLAT) return S(112);
        if (n->flags & TOS_F_CARD) return n->sub ? S(156) : S(114);
        return n->meta ? S(136) : n->sub ? S(104) : S(80);
    case TOS_BUTTON: return S(80);
    case TOS_TOGGLE:
        if (n->flags & TOS_F_GROUP) return S(82);
        if (n->flags & TOS_F_CARD) return n->sub ? S(150) : S(112);
        return n->sub ? S(104) : S(88);
    case TOS_PROGRESS: return S(84);
    case TOS_INPUT: return S(84);
    case TOS_QR: return S(n->num > 0 ? n->num : 320) + S(24);
    case TOS_PROFILE:
        // 资料卡照 mossread：上面留 20，卡片 106 高（头像 82 居中）。/ The profile card follows mossread: 20 above,
        // the card 106 tall with the 82 avatar centred in it.
        return S(20) + S(106);
    case TOS_DIVIDER: return S(28);
    case TOS_SPACER: return S(n->num);
    default: return S(80);
    }
}

static void layout_block(cursor_t* c, const tos_node_t* n);

// 这一行是不是分组卡片里的一行。/ Whether this row belongs to a group card.
static bool grouped(const tos_node_t* n) {
    return (n->kind == TOS_ROW || n->kind == TOS_TOGGLE) && (n->flags & TOS_F_GROUP);
}

// 一串分组行排成一块圆角卡：行高 82，行间不空；第一行画框，最后一行不画线。
// A run of grouped rows laid out as one rounded card: 82-tall rows with no gap; the first row draws the outline and
// the last row no divider.
static void layout_group(cursor_t* c, const tos_node_t* first, int count) {
    const int h = S(82);
    const int top = c->y, total = h * count;
    const int left = MARGIN, width = content_w();
    int i = 0;
    for (const tos_node_t* n = first; n && i < count; n = n->next, i++) {
        if (!grouped(n)) break;
        box_t* b = place(c, n, BX_BLOCK, (EpdRect){left, top + i * h, width, h});
        if (b) {
            b->grp_first = i == 0;
            b->grp_last = i == count - 1;
            b->grp_h = i == 0 ? total : 0;
        }
        // 开关的点击区在整行上：照常占满，绘制时把轨道贴到右边。
        // The switch's tap area is the whole row: it still spans the row and the track is drawn to the right.
        if (n->kind == TOS_TOGGLE) {
            // 轨道照 mossread 的 69×39，右边离卡片边 16。/ The track is mossread's 69×39, 16 in from the card's edge.
            box_t* sw = place(c, n, BX_SWITCH,
                              (EpdRect){left + width - S(16) - S(69), top + i * h + (h - S(39)) / 2, S(69), S(39)});
            if (sw) sw->bw = false;
        }
    }
    c->y = top + total;
}

static void layout_stack(cursor_t* c, const tos_node_t* n) {
    int count = 0, h = 0;
    for (const tos_node_t* k = n->child; k; k = k->next) {
        count++;
        if (block_h(k) > h) h = block_h(k);
    }
    if (!count) return;
    need(c, h + S(12));
    const int gap = S(16), w = (content_w() - gap * (count - 1)) / count;
    int x = MARGIN;
    for (const tos_node_t* k = n->child; k; k = k->next) {
        box_t* b = place(c, k, BX_BLOCK, (EpdRect){x, c->y, w, h});
        if (b) b->bw = k->kind == TOS_BUTTON;
        x += w + gap;
    }
    c->y += h + S(12);
}

// 网格格子下面书名那一行的高度。/ The height of the title line under a grid cell.
static int grid_text_h(void) { return S(52); }

// 封面高度按一整页算：先按 3:4 看一页排几行；再多排一行封面也不太扁（高至少是宽的 1.1 倍）就多排一行，否则把封面
// 拉高把这几行排满（最多 1.5 倍宽），页面下面不留大块空白。/ Cover height worked out per full page: rows at 3:4
// first; one more row is used when covers stay no squatter than 1.1 times their width, otherwise the covers grow to
// fill those rows (up to 1.5 times the width), leaving no large gap at the bottom of the page.
static int grid_img_h(int w, int gap) {
    const int text = grid_text_h(), avail = body_bottom() - body_top();
    int rows = (avail + gap) / (w * 4 / 3 + text + gap);
    if (rows < 1) rows = 1;
    const int more = (avail + gap) / (rows + 1) - text - gap;
    if (more * 10 >= w * 11) return more;
    const int h = (avail + gap) / rows - text - gap;
    return h > w * 3 / 2 ? w * 3 / 2 : h < w ? w : h;
}

// 这一页的网格从 c->y 开始（上面可能还有标签、说明）：算这页排几行、封面多高、行距多大。差一点就能多排一行时，这一页
// 的封面压矮一点（最多 15%）多排一行；后面还有行、这页又剩着空时，把空分到行与行之间（每道最多多 40），页底不留
// 一大块白。整页从头开始的照 grid_img_h 本来就排满。/ This page's grid starts at c->y (tabs or notes may sit above):
// work out how many rows go here, how tall the covers are and the row gap. When one more row nearly fits, this page's
// covers get a little shorter (at most 15%) to take it; when more rows follow and space is left, it goes between the
// rows (at most 40 more per gap), so the page does not end in a large white block. Pages starting at the top already
// fill through grid_img_h.
static void grid_page(cursor_t* c, int base, int text, int gap, int rows_left, int* img_h, int* row_gap, int* rows) {
    for (int pass = 0; pass < 2; pass++) {
        const int room = body_bottom() - c->y;
        const int fit = (room + gap) / (base + text + gap);
        int n = fit, ih = base;
        if (rows_left > fit) {
            const int squeeze = (room + gap) / (fit + 1) - text - gap;
            if (squeeze * 100 >= base * 85) {
                n = fit + 1;
                ih = squeeze;
            }
        }
        if (n > rows_left) n = rows_left;
        if (n >= 1) {
            *rows = n;
            *img_h = ih;
            *row_gap = gap;
            if (rows_left > n && n > 1) {
                int extra = (room - n * (ih + text) - (n - 1) * gap) / (n - 1);
                if (extra > S(40)) extra = S(40);
                if (extra > 0) *row_gap = gap + extra;
            }
            return;
        }
        // 这页一行都放不下：换到下一页再算（整页都放不下就照常排一行）。/ Not one row fits here: move to the next page
        // and work it out again (a row too tall for a whole page is placed anyway).
        if (c->y <= body_top()) break;
        c->page++;
        c->y = body_top();
    }
    *rows = 1;
    *img_h = base;
    *row_gap = gap;
}

// 列表书架：一页四行白卡片，封面在左、书名与作者在右、底部进度条，照 mossread 的样式 5。
// List shelf: four white cards a page, cover on the left, title and author on the right, a progress bar at the
// bottom, after mossread's style 5.
static void layout_shelf_list(cursor_t* c, const tos_node_t* n) {
    const int row_h = S(197);
    const tos_node_t* k = n->child;
    while (k) {
        if (c->y + row_h > body_bottom() && c->y > body_top()) {
            c->page++;
            c->y = body_top();
        }
        const int top = c->y;
        int fit_rows = (body_bottom() - top) / row_h;
        if (fit_rows < 1) fit_rows = 1;
        if (fit_rows > 4) fit_rows = 4;
        int rows = 0;
        for (const tos_node_t* p = k; p && rows < fit_rows; p = p->next) rows++;
        // 白卡片底先放、格子后放：画的顺序就是先底后内容。/ The white card goes first and the cells after, so the card
        // is painted before its contents.
        place(c, n, BX_SHELF, (EpdRect){MARGIN, top, content_w(), rows * row_h});
        for (int i = 0; i < rows && k; i++, k = k->next) {
            box_t* b = place(c, k, BX_CELL, (EpdRect){MARGIN, top + i * row_h, content_w(), row_h});
            if (b) b->grp_last = (i == rows - 1);
        }
        c->y = top + rows * row_h + S(20);
    }
}

// 网格书架的装饰：1 深色书轨在封面底下，2 亚克力隔板压在封面下缘；6 液态玻璃在格子里自己画。
// Grid shelf furniture: style 1 puts a dark rail under the cover, style 2 an acrylic guard over the cover's lower
// edge; style 6 draws its glass inside the cell itself.
static void shelf_furniture(cursor_t* c, const tos_node_t* n, int row_y, int img_h) {
    if (n->num == 1) {
        place(c, n, BX_SHELF, (EpdRect){MARGIN, row_y + img_h, content_w(), S(14)});
    } else if (n->num == 2) {
        place(c, n, BX_SHELF, (EpdRect){S(20), row_y + img_h - S(78), s_w - S(40), S(90)});
    }
}

static void layout_grid(cursor_t* c, const tos_node_t* n) {
    // 列表书架：一格一本书，改成一页四行白卡片，封面在左、书名与进度在右。
    // List shelf: one book per row instead of a grid — four white cards a page, cover left, title and progress right.
    if (n->num == 5) {
        layout_shelf_list(c, n);
        return;
    }
    const int cols = 3, gap = S(20), text = grid_text_h();
    const int w = (content_w() - gap * (cols - 1)) / cols;
    const int base = grid_img_h(w, gap);
    int count = 0;
    for (const tos_node_t* k = n->child; k; k = k->next) count++;
    int rows_left = (count + cols - 1) / cols, page_rows = 0, img_h = base, row_gap = gap;
    int col = 0;
    for (const tos_node_t* k = n->child; k; k = k->next) {
        if (col == 0) {
            if (page_rows == 0) grid_page(c, base, text, gap, rows_left, &img_h, &row_gap, &page_rows);
            page_rows--;
            rows_left--;
        }
        place(c, k, BX_CELL, (EpdRect){MARGIN + col * (w + gap), c->y, w, img_h + text});
        if (++col == cols) {
            col = 0;
            shelf_furniture(c, n, c->y, img_h);
            c->y += img_h + text + (page_rows > 0 ? row_gap : gap);
        }
    }
    if (col) {
        shelf_furniture(c, n, c->y, img_h);
        c->y += img_h + text + gap;
    }
}

// 桌面图标网格：一行 4 个，图标在上、名字在下，排不下翻到下一页。/ Launcher icon grid: four per row, icon above
// and name below, continuing on the next page.
static int app_icon(void) { return S(104); }
static void layout_apps(cursor_t* c, const tos_node_t* n) {
    const int cols = 4, w = content_w() / cols, cell_h = app_icon() + S(64);
    int col = 0;
    for (const tos_node_t* k = n->child; k; k = k->next) {
        if (col == 0) need(c, cell_h);
        place(c, k, BX_APP, (EpdRect){MARGIN + col * w, c->y, w, cell_h});
        if (++col == cols) {
            col = 0;
            c->y += cell_h + S(12);
        }
    }
    if (col) c->y += cell_h + S(12);
}

// 正文段落的字号、行高：章名（TOS_F_HEADING）是正文的 1.3 倍、行距紧一些。/ A text block's size and line height: a
// heading (TOS_F_HEADING) is 1.3 times the body with tighter spacing.
static int node_px(const tos_node_t* n) { return n->flags & TOS_F_HEADING ? text_px() * 13 / 10 : text_px(); }
static int node_lh(const tos_node_t* n) { return n->flags & TOS_F_HEADING ? node_px(n) * 14 / 10 : text_lh(); }

static void layout_text(cursor_t* c, const tos_node_t* n) {
    frame_t* f = c->f;
    if (f->text_n >= MAX_TEXTS) return;
    lines_t* L = &f->texts[f->text_n++];
    const bool heading = n->flags & TOS_F_HEADING;
    if (heading && c->y > body_top()) c->y += S(24);
    *L = wrap(n, n->text, node_px(n), content_w());
    const int lh = node_lh(n);
    // 章名不留在页底：后面至少还放得下两行正文才放这一页。/ No heading alone at a page's foot: it stays on this page
    // only with room for two body lines after it.
    if (heading) need(c, lh * L->n + 2 * text_lh());
    int i = 0;
    while (i < L->n) {
        need(c, lh);
        const int room = (body_bottom() - c->y) / lh;
        const int take = room < L->n - i ? room : L->n - i;
        if (take <= 0) {
            c->page++;
            c->y = body_top();
            continue;
        }
        box_t* b = place(c, n, BX_BLOCK, (EpdRect){MARGIN, c->y, content_w(), take * lh});
        if (b) {
            b->line0 = i;
            b->line1 = i + take;
        }
        c->y += take * lh;
        i += take;
        if (i < L->n) {
            c->page++;
            c->y = body_top();
        }
    }
    c->y += S(16);
}

/* ---- 帖子卡片 / Post cards ---- */

// 照 Treader 的小红书、微博、X 列表：头像加粗体作者，下面一行灰字；正文折几行；图片在左（小红书封面）或在正文下面
// （微博、X）；底边一行灰字。一张卡总在一页里，放不下就少画几行正文。
// After Treader's Xiaohongshu, Weibo and X lists: an avatar with the bold author and a gray line below; the body
// wrapped to a few lines; the picture on the left (a Xiaohongshu cover) or below the text (Weibo, X); a gray bottom
// line. A card always stays on one page, dropping body lines when it would not fit.
// 卡片的字比 Treader 的列表（30）再大一点，在墨水屏上看得清：正文 34、作者 32、灰字 26。/ Card text a little larger
// than Treader's lists (30) so it reads well on e-ink: body 34, author 32, gray lines 26.
static int post_px(void) { return S(34); }
static int post_lh(void) { return S(50); }
static int post_author_px(void) { return S(32); }
static int post_meta_px(void) { return S(26); }
static int post_head_h(const tos_node_t* n) {
    if (!(n->flags & TOS_F_NOAVATAR)) return S(90);
    return n->meta ? S(86) : S(52);
}
static int post_foot_h(const tos_node_t* n) { return n->foot ? S(48) : 0; }
static int post_side_w(void) { return S(200); }
static int post_side_h(void) { return S(266); }
static int post_img_h(void) { return S(240); }
static int post_img_w(void) { return content_w() * 3 / 5; }
// 正文下面的图放高了宽度跟着按比例放宽（最宽到正文宽），压矮了宽度不变（照旧裁）。/ A picture below the text made
// taller widens in proportion (at most to the text width); made shorter it keeps its width (cropped as before).
static int post_img_w_for(int ih) {
    if (ih <= post_img_h()) return post_img_w();
    const int w = post_img_w() * ih / post_img_h();
    return w > content_w() ? content_w() : w;
}
static int post_gap(void) { return S(28); }
static bool post_side(const tos_node_t* n) { return n->value && (n->flags & TOS_F_SIDE); }
static int post_text_w(const tos_node_t* n) {
    return post_side(n) ? content_w() - post_side_w() - S(20) : content_w();
}

// 画 lines 行正文、图高 ih 要多高（不含卡片之间的空）。/ Card height with this many body lines and picture height ih
// (without the gap between cards).
static int post_text_h(const tos_node_t* n, int lines) {
    return post_head_h(n) + lines * post_lh() + (lines ? S(8) : 0) + post_foot_h(n);
}
static int post_ih(const tos_node_t* n) { return post_side(n) ? post_side_h() : post_img_h(); }
static int post_h2(const tos_node_t* n, int lines, int ih) {
    const int text = post_text_h(n, lines);
    if (post_side(n)) return text > ih ? text : ih;
    return text + (n->value ? ih + S(12) : 0);
}
static int post_h(const tos_node_t* n, int lines) { return post_h2(n, lines, post_ih(n)); }

static int post_lines(const tos_node_t* n) {
    if (!n->text || !n->text[0]) return 0;
    lines_t L = wrap(n, n->text, post_px(), post_text_w(n));
    int lines = L.n;
    heap_caps_free(L.starts);
    heap_caps_free(L.ends);
    if (n->num > 0 && lines > n->num) lines = n->num;
    const int room = body_bottom() - body_top();
    while (lines > 1 && post_h(n, lines) > room) lines--;
    return lines;
}

// 帖子列表排完以后，不是最后一页、页底还空着的：把这一页帖子的图放大来补（正文下面的图最多高一半、宽跟着放；左边
// 的封面最多高四分之一），还剩的空分到卡片之间（每道最多多 24）。卡片照旧是整张，不切半张。
// After a post list is laid out, a page other than the last that still has space at the bottom: the posts' pictures
// on it grow to fill it (a picture below the text up to half again as tall, widening with it; a side cover up to a
// quarter), and what remains goes between the cards (at most 24 more per gap). Cards stay whole, never cut.
static void fill_post_pages(frame_t* f) {
    for (int p = 0; p + 1 < f->pages; p++) {
        int bottom = body_top(), posts = 0, pics = 0;
        for (int i = 0; i < f->boxes.n; i++) {
            const box_t* b = &f->boxes.v[i];
            if (b->page != p) continue;
            if (b->r.y + b->r.height > bottom) bottom = b->r.y + b->r.height;
            if (b->node && b->node->kind == TOS_POST && b->role == BX_BLOCK) {
                posts++;
                pics += b->node->value != NULL;
            }
        }
        int left = body_bottom() - bottom;
        if (!posts || left < S(24)) continue;
        const int gaps = posts - 1;
        int shift = 0;
        for (int i = 0; i < f->boxes.n; i++) {
            box_t* b = &f->boxes.v[i];
            if (b->page != p) continue;
            const bool post = b->node && b->node->kind == TOS_POST && b->role == BX_BLOCK;
            b->r.y += shift;
            if (!post || !b->node->value || pics <= 0) continue;
            const tos_node_t* n = b->node;
            const int ih = b->line0 > 0 ? b->line0 : post_ih(n);
            const int cap = post_side(n) ? post_side_h() / 4 : post_img_h() / 2;
            int g = left / pics;
            if (g > cap) g = cap;
            pics--;
            if (g <= 0) continue;
            const int old_h = b->r.height, new_h = post_h2(n, b->line1, ih + g);
            if (new_h - old_h > left) continue;
            b->line0 = ih + g;
            b->r.height = new_h;
            shift += new_h - old_h;
            left -= new_h - old_h;
        }
        // 图补完还剩：再走一遍，把剩下的分到卡片之间。/ Space left after the pictures: a second pass spreads it
        // between the cards.
        if (gaps > 0 && left >= S(8)) {
            int extra = left / gaps;
            if (extra > S(24)) extra = S(24);
            int add = 0, k = 0;
            for (int i = 0; i < f->boxes.n; i++) {
                box_t* b = &f->boxes.v[i];
                if (b->page != p) continue;
                if (b->node && b->node->kind == TOS_POST && b->role == BX_BLOCK && k++ > 0) add += extra;
                b->r.y += add;
            }
        }
    }
}

static void layout_post(cursor_t* c, const tos_node_t* n) {
    int lines = post_lines(n);
    // 这一页剩下的放不下整张：先少画几行正文塞进去（至少一行，完整的点进去看），实在塞不下才翻页，页底不留大块空白。
    // The rest of the page cannot hold the whole card: drop body lines to fit it in (at least one; the full text is
    // a tap away) and only move to the next page when even that fails, so pages do not end in a large gap.
    // 正文缩到一行还不够，再把图压矮一些（封面最矮 140，正文下面的图最矮 110，按新尺寸重新裁）。/ Still too tall
    // at one line: make the picture shorter (cover at least 140, picture below at least 110, cropped anew).
    int ih = post_ih(n);
    const int room = body_bottom() - c->y;
    if (c->y > body_top() && post_h2(n, lines, ih) > room) {
        int fit = lines;
        while (fit > 1 && post_h2(n, fit, ih) > room) fit--;
        int fih = ih;
        if (n->value && post_h2(n, fit, fih) > room) {
            fih = post_side(n) ? room : room - post_text_h(n, fit) - S(12);
            if (post_side(n) && post_text_h(n, fit) > room) fih = 0;
        }
        const int min_ih = post_side(n) ? S(140) : S(110);
        if (post_h2(n, fit, fih) <= room && (!n->value || fih >= min_ih)) {
            lines = fit;
            ih = fih;
        }
    }
    const int h = post_h2(n, lines, ih);
    need(c, h);
    box_t* b = place(c, n, BX_BLOCK, (EpdRect){MARGIN, c->y, content_w(), h});
    if (b) {
        b->line1 = lines;
        b->line0 = ih;
    }
    c->y += h + post_gap();
}

/* ---- 胶囊标签 / Chips ---- */

// 分段选择都这样排（照 Treader 的二级选项）：按文字宽度的胶囊，最多两行，放不下的分批，
// 第二行最后一格是“更多 ›”，点了在这里换下一批（不经过应用，下面的内容不动）。每组标签显示到第几批记在这里，应用重画
// 也不会跳回去；第一次出现时显示选中项所在的那一批。
// All tabs are laid out like Treader's second-level choices: chips as wide as their text, at most two rows, the rest in batches, with "更多 ›" as the last cell of the second row;
// tapping it shows the next batch right here (not through the app; the content below stays put). The batch shown for
// each label set is kept here, so an app redraw does not jump back; the first time it shows the selection's batch.
#define CHIP_MORE (-2)
#define CHIP_ROWS 2
#define CHIP_SETS 8

typedef struct {
    uint32_t key;
    int page, pages;
} chip_state_t;

static chip_state_t s_chips[CHIP_SETS];
static int s_chip_next;

static uint32_t chip_key(const tos_node_t* n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n->item_n; i++)
        for (const char* p = n->items[i] ? n->items[i] : ""; ; p++) {
            h = (h ^ (uint8_t)*p) * 16777619u;
            if (!*p) break;
        }
    return h | 1;
}

static chip_state_t* chip_state(const tos_node_t* n, bool* fresh) {
    const uint32_t key = chip_key(n);
    for (int i = 0; i < CHIP_SETS; i++)
        if (s_chips[i].key == key) {
            *fresh = false;
            return &s_chips[i];
        }
    chip_state_t* st = &s_chips[s_chip_next++ % CHIP_SETS];
    *st = (chip_state_t){.key = key};
    *fresh = true;
    return st;
}

static int chip_w(const char* s) { return ttf_text_width_px(S(28), s ? s : "") + S(40); }
static int chip_h(void) { return S(60); }
static int chip_step(void) { return S(72); }

// 排一遍：返回批数；place 为真时把第 pg 批放成格子，rows 给出这批占几行，sel_page 给出选中项在第几批。
// One pass: returns the batch count; with place, batch pg becomes boxes, rows gives the rows it takes and sel_page the
// batch holding the selection.
static int chips_flow(cursor_t* c, const tos_node_t* n, int pg, bool place_boxes, int* rows, int* sel_page) {
    const int gap = S(10), right = MARGIN + content_w(), more_w = chip_w(T("更多 ›"));
    int page = 0, row = 0, x = MARGIN, used = 1;
    *sel_page = 0;
    for (int i = 0; i < n->item_n; i++) {
        const int w = chip_w(n->items[i]);
        const bool last_row = row == CHIP_ROWS - 1;
        const int limit = right - (last_row ? more_w + gap : 0);
        if (x + w > limit && x > MARGIN) {
            if (!last_row) {
                row++;
                x = MARGIN;
            } else {
                page++;
                row = 0;
                x = MARGIN;
            }
            i--;
            continue;
        }
        if (i == n->num) *sel_page = page;
        if (page == pg) {
            if (row + 1 > used) used = row + 1;
            if (place_boxes) {
                box_t* b = place(c, n, BX_TAB, (EpdRect){x, c->y + row * chip_step(), w > content_w() ? content_w() : w,
                                                        chip_h()});
                if (b) {
                    b->index = i;
                    b->line0 = -1;
                    b->bw = false;
                }
            }
        }
        x += w + gap;
    }
    const int pages = page + 1;
    if (pages > 1) used = CHIP_ROWS;
    if (place_boxes && pages > 1) {
        box_t* b = place(c, n, BX_TAB, (EpdRect){right - more_w, c->y + (CHIP_ROWS - 1) * chip_step(), more_w, chip_h()});
        if (b) {
            b->index = CHIP_MORE;
            b->line0 = -1;
            b->bw = false;
        }
    }
    *rows = used;
    return pages;
}

// 一行放得下、每段不太挤的分段选择排成一条浅灰轨道，平分宽度，选中的是轨道里的黑胶囊（照新版设置页）；放不下的
// 还是按文字宽度的胶囊。line0 记这段在轨道的哪头：1 最左、2 最右。/ Tabs that fit one row with room per segment
// become a light gray track split evenly, the selection a black capsule inside it (as the new settings design); the
// rest stay text-wide chips. line0 marks the segment's end of the track: 1 leftmost, 2 rightmost.
#define SEG_MAX 6
static bool segmented(const tos_node_t* n) {
    if (n->item_n < 2 || n->item_n > SEG_MAX) return false;
    const int w = content_w() / n->item_n;
    for (int i = 0; i < n->item_n; i++)
        if (ttf_text_width_px(S(28), n->items[i] ? n->items[i] : "") + S(32) > w) return false;
    return true;
}

static void layout_segments(cursor_t* c, const tos_node_t* n) {
    need(c, chip_step());
    const int w = content_w() / n->item_n;
    for (int i = 0; i < n->item_n; i++) {
        const int x = MARGIN + i * w, wi = i == n->item_n - 1 ? content_w() - i * w : w;
        box_t* b = place(c, n, BX_TAB, (EpdRect){x, c->y, wi, chip_h()});
        if (b) {
            b->index = i;
            b->line0 = (i == 0 ? 1 : 0) | (i == n->item_n - 1 ? 2 : 0);
            b->line1 = 0;
            b->bw = false;
        }
    }
    c->y += chip_step() + S(4);
}

static void layout_chips(cursor_t* c, const tos_node_t* n) {
    if (segmented(n)) {
        layout_segments(c, n);
        return;
    }
    bool fresh = false;
    chip_state_t* st = chip_state(n, &fresh);
    int rows = 1, sel = 0;
    st->pages = chips_flow(c, n, 0, false, &rows, &sel);
    if (fresh) st->page = sel;
    if (st->page >= st->pages) st->page = 0;
    chips_flow(c, n, st->page, false, &rows, &sel);
    need(c, rows * chip_step());
    chips_flow(c, n, st->page, true, &rows, &sel);
    c->y += rows * chip_step() + S(4);
}

// 画布：宽度最多正文宽，高度最多一页正文；不写就占满；放不下当前页剩下的就从下一页开始。不跟显示大小缩放。
// Canvas: width up to the body width and height up to one page of body; unset fills; it starts on the next page when
// the rest of this one is too short. Not scaled with the display size.
static void layout_canvas(cursor_t* c, const tos_node_t* n) {
    const tos_canvas_t* cv = n->canvas;
    const int max_h = body_bottom() - body_top();
    int w = cv && cv->width > 0 ? cv->width : content_w();
    if (w > content_w()) w = content_w();
    int h = cv && cv->height > 0 ? cv->height : body_bottom() - c->y;
    if (h > max_h) h = max_h;
    if (h < S(40)) h = max_h;
    need(c, h);
    place(c, n, BX_CANVAS, (EpdRect){MARGIN + (content_w() - w) / 2, c->y, w, h});
    c->y += h + S(12);
}

// frame：可以占满整个宽度（不留页边距）和正文剩下的高度，横向居中；右上角另放一格忙碌标记。不跟显示大小缩放。
// Frame: may take the full width (no side margins) and the rest of the body height, centred; a busy-mark box sits
// at its top right. Not scaled with the display size.
static void layout_frame(cursor_t* c, const tos_node_t* n) {
    const tos_frame_t* f = n->frame;
    if (!f) return;
    int w = f->width > 0 && f->width < s_w ? f->width : s_w;
    int h = f->height > 0 ? f->height : body_bottom() - c->y;
    const int max_h = body_bottom() - body_top();
    if (h > max_h) h = max_h;
    // 宽高对齐到放大倍数，逻辑尺寸是整数。/ Align the size to the enlargement so the logical size is whole.
    const int sc = f->scale >= 1 && f->scale <= 4 ? f->scale : 1;
    w -= w % sc;
    h -= h % sc;
    need(c, h);
    const EpdRect r = {(s_w - w) / 2, c->y, w, h};
    place(c, n, BX_FRAME, r);
    const int m = S(36);
    place(c, n, BX_FBUSY, (EpdRect){r.x + r.width - m - S(8), r.y + S(8), m, m});
    c->y += h + (s_full ? 0 : S(12));
}

static void layout_block(cursor_t* c, const tos_node_t* n) {
    switch (n->kind) {
    case TOS_FRAME: layout_frame(c, n); return;
    case TOS_CANVAS: layout_canvas(c, n); return;
    case TOS_POST: layout_post(c, n); return;
    case TOS_ACTION:
    case TOS_DIALOG: return;
    case TOS_STACK: layout_stack(c, n); return;
    case TOS_GRID: layout_grid(c, n); return;
    case TOS_APPS: layout_apps(c, n); return;
    case TOS_DOCK: return;
    case TOS_TEXT: layout_text(c, n); return;
    case TOS_TAROT:
        // 今日塔罗横条：今天没有牌（从没对过时）就不占地方。/ The daily tarot strip: no room at all when there is no
        // card today (the clock was never set).
        if (!tos_ui_tarot_today()) return;
        need(c, S(124));
        place(c, n, BX_BLOCK, (EpdRect){MARGIN, c->y, content_w(), S(124)});
        c->y += S(124) + S(20);
        return;
    case TOS_PROFILE:
        // 资料卡：上面留 20 再放 106 高的卡片，卡片以外的空隙不接收点按。/ Profile card: 20 of space above, then the
        // 106-tall card; the gap above it takes no taps.
        need(c, S(20) + S(106));
        place(c, n, BX_BLOCK, (EpdRect){MARGIN, c->y + S(20), content_w(), S(106)});
        c->y += S(20) + S(106);
        return;
    default: break;
    }
    const int h = block_h(n);
    // 分段选择一律排成按文字宽度、靠左的胶囊（放不下两行就分批，见 layout_chips）。/ Tabs are always chips as wide as
    // their text, from the left (in batches past two rows, see layout_chips).
    if (n->kind == TOS_TABS) {
        layout_chips(c, n);
        return;
    }
    need(c, h);
    const EpdRect r = {MARGIN, c->y, content_w(), h};
    if (n->kind == TOS_TOGGLE) {
        const bool card = (n->flags & TOS_F_CARD) != 0;
        place(c, n, BX_BLOCK, (EpdRect){r.x, r.y, card ? r.width : r.width - S(120), h});
        const int switch_h = h - (card ? S(24) : 0);
        box_t* b = place(c, n, BX_SWITCH, (EpdRect){r.x + r.width - S(96), r.y + (switch_h - S(52)) / 2, S(96), S(52)});
        if (b) b->bw = false;
    } else {
        box_t* b = place(c, n, BX_BLOCK, r);
        // 按钮有浅灰底（Material 3 的次要按钮），不能 DU。/ Buttons may have a light gray fill (Material 3 secondary
        // buttons), so no DU.
        if (b) b->bw = n->kind == TOS_SPACER;
    }
    c->y += h;
}

/* ---- 确认框 / Dialog ---- */

// 确认框的格子在所有页上都有（page = DIALOG_PAGE），从底部弹出，盖住下面的内容。
// Dialog boxes exist on every page (page = DIALOG_PAGE) and rise from the bottom over the content.
#define DIALOG_PAGE (-1)
#define DIALOG_LINES 6

static int dialog_pad(void) { return S(32); }

static void layout_dialog(frame_t* f, const tos_node_t* d) {
    const int w = content_w(), pad = dialog_pad(), inner = w - 2 * pad;
    int lines = 0;
    if (d->value && f->text_n < MAX_TEXTS) {
        lines_t* L = &f->texts[f->text_n++];
        *L = wrap(d, d->value, S(28), inner);
        lines = L->n < DIALOG_LINES ? L->n : DIALOG_LINES;
    }
    int buttons = 0;
    for (const tos_node_t* k = d->child; k; k = k->next) buttons += k->kind == TOS_BUTTON;
    const int title_h = d->text ? S(64) : 0, text_h = lines * S(42), btn_h = buttons ? S(80) : 0;
    const int h = pad + title_h + text_h + (buttons ? S(24) + btn_h : 0) + pad;
    const EpdRect panel = {MARGIN, s_h - h - S(24), w, h};
    box_t* b = box_push(&f->boxes);
    if (!b) return;
    *b = (box_t){.node = d, .role = BX_DIALOG, .page = DIALOG_PAGE, .r = panel, .line0 = 0, .line1 = lines};
    if (!buttons) return;
    const int gap = S(16), bw = (inner - gap * (buttons - 1)) / buttons;
    int x = panel.x + pad;
    for (const tos_node_t* k = d->child; k; k = k->next) {
        if (k->kind != TOS_BUTTON) continue;
        box_t* bb = box_push(&f->boxes);
        if (!bb) return;
        *bb = (box_t){.node = k, .role = BX_BLOCK, .page = DIALOG_PAGE,
                      .r = {x, panel.y + panel.height - pad - btn_h, bw, btn_h}, .bw = true};
        x += bw + gap;
    }
}

// 底栏的按钮在所有页上都有（page = DOCK_PAGE），在整条底栏里平分。/ Dock buttons exist on every page (page =
// DOCK_PAGE) and share the bar evenly.
#define DOCK_PAGE (-2)

static EpdRect pager_prev(void);

static void layout_dock(frame_t* f, const tos_node_t* d) {
    int count = 0;
    for (const tos_node_t* k = d->child; k; k = k->next) count += k->kind == TOS_BUTTON;
    if (!count) return;
    const EpdRect r = dock_rect();
    // 按钮平分翻页键左边那段；全屏页没有翻页键，平分整条。/ Buttons share the part left of the page keys; full-screen
    // pages have no page keys and share the whole bar.
    const int pad = MARGIN / 2, right = s_full ? r.width - pad : pager_prev().x - S(8), w = (right - pad) / count;
    int i = 0;
    for (const tos_node_t* k = d->child; k; k = k->next) {
        if (k->kind != TOS_BUTTON) continue;
        box_t* b = box_push(&f->boxes);
        if (!b) return;
        *b = (box_t){.node = k, .role = BX_DOCK, .page = DOCK_PAGE,
                     .r = {r.x + pad + i * w, r.y + S(8), w, r.height - S(16)}};
        i++;
    }
}

static bool has_dialog(const frame_t* f) {
    for (int i = 0; i < f->boxes.n; i++)
        if (f->boxes.v[i].role == BX_DIALOG) return true;
    return false;
}

// 这个格子现在在屏幕上吗：当前页的，或确认框的。/ Is this box on screen now: on the current page, or the dialog's.
static bool on_screen(const box_t* b) { return b->page == s_page || b->page == DIALOG_PAGE || b->page == DOCK_PAGE; }

// 能不能点：有确认框时只有它的，否则当前页的和底栏的。/ Tappable now: only the dialog's while one is up, else the
// current page's and the dock's.
static bool tappable(const box_t* b, bool modal) {
    return modal ? b->page == DIALOG_PAGE : b->page == s_page || b->page == DOCK_PAGE;
}

static void layout(frame_t* f) {
    const tos_node_t* page = f->tree ? f->tree->root : NULL;
    s_dock = s_bare = s_full = false;
    s_scroll = false;
    if (page) {
        s_full = (page->flags & TOS_F_FULL) != 0;
        s_scroll = (page->flags & TOS_F_SCROLL) != 0;
        int actions = 0;
        for (const tos_node_t* n = page->child; n; n = n->next) {
            s_dock |= n->kind == TOS_DOCK;
            actions += n->kind == TOS_ACTION;
        }
        s_bare = s_dock && !(page->text && page->text[0]) && !(page->flags & TOS_F_BACK) && !actions;
    }
    s_page_step = f->tree ? f->tree->text_step : 0;
    s_page_lead = f->tree ? f->tree->text_lead : 0;
    cursor_t c = {.f = f, .page = 0, .y = body_top()};
    if (!page) {
        f->pages = 1;
        return;
    }
    for (const tos_node_t* n = page->child; n; n = n->next) {
        // 连着几行都是分组行：合成一块卡片一次排完，行间不留空。
        // A run of grouped rows: laid out as one card in one go, with no space between rows.
        if (grouped(n)) {
            int count = 0;
            for (const tos_node_t* k = n; k && grouped(k); k = k->next) count++;
            layout_group(&c, n, count);
            for (int i = 1; i < count && n->next; i++) n = n->next;
            continue;
        }
        layout_block(&c, n);
    }
    f->pages = c.page + 1;
    if (s_scroll) {
        int bottom = body_top();
        for (int i = 0; i < f->boxes.n; i++)
            if (f->boxes.v[i].page == 0 && f->boxes.v[i].r.y + f->boxes.v[i].r.height > bottom)
                bottom = f->boxes.v[i].r.y + f->boxes.v[i].r.height;
        s_scroll_max = bottom - body_bottom();
        if (s_scroll_max < 0) s_scroll_max = 0;
        if (s_scroll_y < 0) s_scroll_y = 0;
        if (s_scroll_y > s_scroll_max) s_scroll_y = s_scroll_max;
        for (int i = 0; i < f->boxes.n; i++) f->boxes.v[i].r.y -= s_scroll_y;
    } else {
        s_scroll_y = 0;
        s_scroll_max = 0;
    }
    fill_post_pages(f);
    for (const tos_node_t* n = page->child; n; n = n->next)
        if (n->kind == TOS_DOCK) layout_dock(f, n);
    for (const tos_node_t* n = page->child; n; n = n->next)
        if (n->kind == TOS_DIALOG) layout_dialog(f, n);
}

// 当前帧重新排一遍（换一批胶囊标签后）。/ Lay the current frame out again (after switching a batch of chips).
static void relayout(frame_t* f) {
    for (int i = 0; i < f->text_n; i++) {
        heap_caps_free(f->texts[i].starts);
        heap_caps_free(f->texts[i].ends);
    }
    f->text_n = 0;
    f->boxes.n = 0;
    layout(f);
    if (s_page >= f->pages) s_page = f->pages - 1;
}

/* ---- 哈希 / Hashing ---- */

static uint32_t mix(uint32_t h, const void* p, size_t n) {
    const uint8_t* b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}
static uint32_t mix_str(uint32_t h, const char* s) { return s ? mix(h, s, strlen(s) + 1) : mix(h, "", 1); }
static uint32_t mix_int(uint32_t h, int v) { return mix(h, &v, sizeof(v)); }

static uint32_t box_hash(const box_t* b) {
    const tos_node_t* n = b->node;
    uint32_t h = 2166136261u;
    h = mix_int(h, b->role);
    h = mix(h, &b->r, sizeof(b->r));
    h = mix_int(h, s_scale);
    if (n) {
        h = mix_int(h, n->kind);
        h = mix_int(h, n->flags);
        // 开关行的标签格、分段的每一格只看自己会不会变，免得开关一动整行都算变了。/ A switch row's label box and
        // each segment only hash what changes them, so flipping a switch does not dirty the whole row.
        if (b->role == BX_TAB) h = mix_int(h, n->num == b->index);
        else if (!(n->kind == TOS_TOGGLE && b->role == BX_BLOCK)) h = mix_int(h, n->num);
        h = mix_str(h, n->sub);
        h = mix_str(h, n->value);
        h = mix_str(h, n->meta);
        h = mix_str(h, n->foot);
        if (n->kind == TOS_POST) {
            h = mix_int(h, b->line1);
            h = mix_int(h, b->line0);
        }
        if (n->kind == TOS_CANVAS) h = mix_int(h, (int)tcanvas_hash(n->canvas, n->value));
        if (n->kind == TOS_TAROT) h = mix_int(h, (int)tos_ui_tarot_key());
        // frame：画面不在指纹里（数据另贴另刷），忙碌标记只算那一格。/ Frame: the picture is not hashed (its data is
        // applied and presented separately); the busy mark only counts for its own box.
        if (n->kind == TOS_FRAME && n->frame) {
            h = mix_str(h, n->frame->id);
            h = mix_int(h, n->frame->scale);
            if (b->role == BX_FBUSY) h = mix_int(h, n->frame->busy);
            return h;
        }
        if (b->role == BX_TAB) {
            h = mix_int(h, b->index);
            h = mix_str(h, b->index >= 0 && b->index < n->item_n ? n->items[b->index] : T("更多 ›"));
        } else if (b->role == BX_DIALOG) {
            h = mix_str(h, n->text);
            h = mix_int(h, b->line1);
        } else if (n->kind == TOS_TEXT) {
            h = mix_int(h, b->line0);
            h = mix_int(h, b->line1);
            // 字号、行距换了，同样的行也要重画。/ A new size or spacing redraws the same lines too.
            h = mix_int(h, text_px() * 64 + text_lh());
            h = mix_str(h, n->text);
        } else {
            h = mix_str(h, n->text);
        }
    }
    return h;
}

/* ---- 绘制 / Drawing ---- */

static const lines_t* text_lines(const frame_t* f, const tos_node_t* n) {
    for (int i = 0; i < f->text_n; i++)
        if (f->texts[i].node == n) return &f->texts[i];
    return NULL;
}

// 行右边的值：让着名字，最多占名字剩下的地方（至少三分之一），放不下用省略号截短；返回名字能用到的右边界。
// The value on a row's right: it yields to the name, taking at most what the name leaves (a third at least) and
// shortened with an ellipsis when it won't fit; returns the right edge left for the name.
static int draw_row_value(const tos_node_t* n, int x, int right, EpdRect r) {
    const int avail = right - x, lw = n->text ? ttf_text_width_px(S(32), n->text) : 0;
    int vmax = avail - lw - S(20);
    if (vmax < avail / 3) vmax = avail / 3;
    char buf[256];
    const char* v = fit(n->value, S(26), vmax, buf, sizeof(buf));
    text_at(right, r.y + (r.height - S(28)) / 2, S(26), v, EPD_DRAW_ALIGN_RIGHT, INK_SUB, INK_WHITE, false);
    return right - ttf_text_width_px(S(26), v) - S(20);
}

// 分组卡片一行里属于卡片的那部分：铺白底、补左右边框，首行/末行把上下圆角画出来。每行都自己画一遍，首行滚出
// 屏外时边框和圆角也不会缺。
// The part of a group card on one row: white inside, the two side borders, and the top or bottom rounded corners on the
// first and last rows. Every row redraws its own piece, so nothing is missing once the first row scrolls off.
static void draw_group_card(const box_t* b) {
    const EpdRect r = b->r;
    const int rad = S(22), t = S(2);
    if (b->grp_first) fill_round(r, rad, INK_WHITE);
    else fill(r, INK_WHITE);
    if (b->grp_last) {
        const EpdRect tail = {r.x, r.y + r.height - rad, r.width, rad};
        fill_round(tail, rad, INK_WHITE);
    }
    const int top = b->grp_first ? r.y + rad : r.y;
    const int bottom = b->grp_last ? r.y + r.height - rad : r.y + r.height;
    if (bottom > top) {
        fill((EpdRect){r.x, top, t, bottom - top}, INK_CARD);
        fill((EpdRect){r.x + r.width - t, top, t, bottom - top}, INK_CARD);
    }
    // 圆角：照 corner_inset 算出的四分之一弧，首行在上、末行在下，每行一段粗线。
    // The corners: the quarter arc that corner_inset gives, on top for the first row and below for the last, one thick
    // stroke per row.
    for (int i = 0; i < rad; i++) {
        if (b->grp_first) {
            const int in = corner_inset(i, 2 * rad, rad);
            fill((EpdRect){r.x + in, r.y + i, t, 1}, INK_CARD);
            fill((EpdRect){r.x + r.width - in - t, r.y + i, t, 1}, INK_CARD);
        }
        if (b->grp_last) {
            const int in = corner_inset(2 * rad - 1 - i, 2 * rad, rad);
            fill((EpdRect){r.x + in, r.y + r.height - 1 - i, t, 1}, INK_CARD);
            fill((EpdRect){r.x + r.width - in - t, r.y + r.height - 1 - i, t, 1}, INK_CARD);
        }
    }
    // 上下沿：首行顶上、末行底下的横线，接在两段圆角之间。
    // The top and bottom edges: the horizontal lines on the first row's top and the last row's bottom, between the two
    // corners.
    if (b->grp_first) {
        fill((EpdRect){r.x + rad, r.y, r.width - 2 * rad, t}, INK_CARD);
    }
    if (b->grp_last) {
        fill((EpdRect){r.x + rad, r.y + r.height - t, r.width - 2 * rad, t}, INK_CARD);
    }
}

// mossread 设置页的一行：32 的图标（墨色 0x58）、25 的粗体名字在左、20 的灰值靠右，最右一个 26 的“›”；行间一条
// 内缩细线，整组共用一个圆角卡片。行高 82，行内垂直居中。
// One row of a mossread settings page: a 32 icon (ink 0x58), the 25 bold name on the left, the 20 gray value on the
// right and a 26 chevron at the edge; an inset hairline between rows, all rows sharing one rounded card. 82 tall,
// vertically centred.
static void draw_group_row(const box_t* b) {
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    const bool dis = n->flags & TOS_F_DISABLED;
    const int cy = r.y + r.height / 2;
    draw_group_card(b);
    // 行间细线：内缩到名字左边缘（图标之后），照 mossread 的 x=88 / 宽 544。最后一行不画。
    // The divider between rows: inset to the name's left edge (past the icon), as mossread's x=88 / width 544. None
    // under the last row.
    if (!b->grp_last) hline(r.x + S(52), r.y + r.height - HAIRLINE, r.width - S(52) - S(16), INK_HAIR);
    // 图标。/ The icon.
    if (n->meta) ticon_glyph(r.x + S(32), cy, S(32), n->meta, dis ? INK_LINE : 0x58);
    const int x = r.x + S(64);
    int right = r.x + r.width - S(20);
    if (n->flags & TOS_F_CHEVRON) {
        // 照 mossread：箭头 26 大，中心离卡片右边 23。/ After mossread: a 26 chevron centred 23 in from the card's edge.
        chevron(r.x + r.width - S(23), cy, S(26), 1, S(3), INK_GRAY);
        right -= S(34);
    }
    char buf[256];
    // 值：20 号灰字，最多占名字剩下地方的三分之一以下优先。/ The value: 20 gray, yielding to the name (a third at most).
    if (n->value && n->value[0]) {
        const int avail = right - x;
        int vmax = avail - (n->text ? ttf_text_width_px(S(25), n->text) : 0) - S(20);
        if (vmax < avail / 3) vmax = avail / 3;
        if (vmax < 0) vmax = 0;
        const char* v = fit(n->value, S(20), vmax, buf, sizeof(buf));
        // 值和名字都用 text_vc 落在同一中心线上，和图标、开关共线（照 mossread 的 ui_text_vc）。
        // / Value and name both sit on the same centreline with text_vc, sharing it with the icon and the switch
        // (mossread's ui_text_vc).
        text_vc(right, cy, S(20), v, EPD_DRAW_ALIGN_RIGHT, INK_SUB, INK_WHITE, false);
        right -= ttf_text_width_px(S(20), v) + S(20);
    }
    const int tw = right - x;
    text_vc(x, cy, S(25), fit(n->text, S(25), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, dis ? INK_GRAY : INK_BLACK,
            INK_WHITE, false);
}

// 照 Treader 设置页的一行：左边浅灰圆底图标，粗体名字，下面灰字摘要，右边灰色“›”、值或小胶囊。
// A row as on Treader's settings: a leading icon on a light gray circle, the bold name, a gray summary below, and a
// gray chevron, value or small capsule on the right.
static void draw_icon_row(const box_t* b) {
    // 平铺行（mossread 的 WiFi 子页）：没有卡片、没有图标，名字 27、值 21 靠右，行下一道内缩细线。
    // / A flat row (mossread's WiFi sub-page): no card and no icon; the name at 27, the value at 21 on the right and an
    // inset hairline under the row.
    if (b->node->flags & TOS_F_FLAT) {
        const tos_node_t* fn = b->node;
        const EpdRect fr = b->r;
        // 照 mossread 的 row()：名字顶在行顶下 17，21 号的值与它共中心线（约行顶下 30），细线在行顶下 68。
        // / mossread's row(): the name sits 17 below the row's top, the 21 value shares its centreline (about 30 below
        // the top) and the hairline runs 68 below the top.
        const int fcy = fr.y + S(30);
        const int left = fr.x + S(22);
        int fright = fr.x + fr.width - S(34);
        char fbuf[256];
        if (fn->flags & TOS_F_CHEVRON) {
            chevron(fright + S(10), fcy, S(22), 1, S(3), INK_GRAY);
            fright -= S(16);
        }
        if (fn->value && fn->value[0]) {
            const int avail = fright - left;
            int vmax = avail - (fn->text ? ttf_text_width_px(S(27), fn->text) : 0) - S(20);
            if (vmax < avail / 3) vmax = avail / 3;
            if (vmax < 0) vmax = 0;
            const char* fv = fit(fn->value, S(21), vmax, fbuf, sizeof(fbuf));
            text_vc(fright, fcy, S(21), fv, EPD_DRAW_ALIGN_RIGHT, INK_SUB, INK_WHITE, false);
            fright -= ttf_text_width_px(S(21), fv) + S(20);
        }
        text_vc(left, fcy, S(27), fit(fn->text, S(27), fright - left, fbuf, sizeof(fbuf)), EPD_DRAW_ALIGN_LEFT,
                (fn->flags & TOS_F_DISABLED) ? INK_GRAY : INK_BLACK, INK_WHITE, false);
        hline(fr.x + S(22), fr.y + S(68), fr.width - S(22) - S(20), INK_HAIR);
        return;
    }
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    const bool dis = n->flags & TOS_F_DISABLED;
    const int d = S(76);
    ticon_badge(r.x, r.y + (r.height - d) / 2, d, n->meta);
    const int x = r.x + S(104);
    int right = r.x + r.width;
    char buf[256];
    if (n->flags & TOS_F_CHEVRON) {
        chevron(right - S(8), r.y + r.height / 2, S(24), 1, S(3), INK_GRAY);
        right -= S(40);
    }
    if (n->foot) {
        // 小胶囊：深灰细框、粗体黑字（照 Treader 设置页的“移出”“显示”）。/ Small capsule: thin dark outline and bold
        // black text (like "移出" and "显示" on Treader's settings).
        const int ph = S(52), pw = ttf_text_width_px(S(24), n->foot) + S(40);
        const EpdRect pill = {right - pw, r.y + (r.height - ph) / 2, pw, ph};
        fill_round(pill, ph / 2, INK_LIGHT);
        bold(true);
        text_at(pill.x + pw / 2, pill.y + (ph - S(26)) / 2, S(24), n->foot, EPD_DRAW_ALIGN_CENTER, INK_BLACK, INK_LIGHT,
                false);
        bold(false);
        right -= pw + S(20);
    }
    if (n->value) right = draw_row_value(n, x, right, r);
    const int tw = right - x;
    bold(true);
    text_at(x, r.y + (n->sub ? S(26) : (r.height - S(36)) / 2), S(32), fit(n->text, S(32), tw, buf, sizeof(buf)),
            EPD_DRAW_ALIGN_LEFT, dis ? INK_GRAY : INK_BLACK, INK_WHITE, false);
    bold(false);
    if (n->sub)
        text_at(x, r.y + S(80), S(24), fit(n->sub, S(24), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, INK_SUB, INK_WHITE,
                false);
    hline(r.x, r.y + r.height - HAIRLINE, r.width, INK_LINE);
}

static void draw_row(const box_t* b) {
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    const bool dis = n->flags & TOS_F_DISABLED;
    if (n->flags & TOS_F_FLAT) {
        draw_icon_row(b);
        return;
    }
    if (n->flags & TOS_F_GROUP) {
        draw_group_row(b);
        return;
    }
    if (n->flags & TOS_F_CARD) {
        // mossread 设置里的圆角选项卡：选中是浅灰整块，右边是选项自己的值。/ A rounded option card from mossread's
        // settings: the chosen one is a light gray block; the value is at the right.
        const int gap = S(24);
        const EpdRect c = {r.x, r.y, r.width, r.height - gap};
        const uint8_t bg = n->num ? 0xD0 : INK_WHITE;
        fill_round(c, S(22), bg);
        if (!n->num) stroke_round(c, S(22), S(2), INK_LINE, bg);
        int x = c.x + S(28), right = c.x + c.width - S(28);
        if (n->num) right -= S(24);
        char buf[256];
        if (n->value) {
            text_at(right, c.y + (c.height - S(28)) / 2, S(28),
                    fit(n->value, S(28), c.width / 3, buf, sizeof(buf)), EPD_DRAW_ALIGN_RIGHT, INK_SUB, bg, false);
            right -= ttf_text_width_px(S(28), n->value) + S(20);
        }
        const int tw = right - x;
        if (n->sub) {
            text_at(x, c.y + S(24), S(28), fit(n->text, S(28), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, INK_BLACK,
                    bg, false);
            text_at(x, c.y + S(78), S(22), fit(n->sub, S(22), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, INK_SUB, bg,
                    false);
        } else {
            text_at(x, c.y + (c.height - S(32)) / 2, S(28), fit(n->text, S(28), tw, buf, sizeof(buf)),
                    EPD_DRAW_ALIGN_LEFT, INK_BLACK, bg, false);
        }
        if (n->num) fill_round((EpdRect){c.x + c.width - S(28), c.y + (c.height - S(16)) / 2, S(16), S(16)}, S(8), INK_BLACK);
        return;
    }
    if (n->meta) {
        draw_icon_row(b);
        return;
    }
    int x = r.x;
    if (n->flags & TOS_F_CHECK) {
        // Material 3 勾选框：圆角小方框；勾上是黑底白勾。/ A Material 3 checkbox: a small rounded square; checked is
        // black with a white check.
        const int s = S(36), rad = S(6);
        const EpdRect box = {x, r.y + (r.height - s) / 2, s, s};
        if (n->num) {
            fill_round(box, rad, INK_BLACK);
            check_mark(box.x + S(4), box.y + S(4), s - S(8), S(4), INK_WHITE);
        } else {
            stroke_round(box, rad, S(3), INK_DARK, INK_WHITE);
        }
        x += s + S(20);
    }
    int right = r.x + r.width;
    if (n->flags & TOS_F_CHEVRON) {
        chevron(right - S(8), r.y + r.height / 2, S(24), 1, S(3), INK_GRAY);
        right -= S(36);
    }
    char buf[256];
    if (n->value) right = draw_row_value(n, x, right, r);
    const int tw = right - x;
    const uint8_t ink = dis ? INK_GRAY : INK_BLACK;
    if (n->sub) {
        text_at(x, r.y + S(16), S(32), fit(n->text, S(32), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, ink, INK_WHITE,
                false);
        text_at(x, r.y + S(60), S(24), fit(n->sub, S(24), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, INK_SUB,
                INK_WHITE, false);
    } else {
        text_at(x, r.y + (r.height - S(34)) / 2, S(32), fit(n->text, S(32), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                ink, INK_WHITE, false);
    }
    hline(r.x, r.y + r.height - HAIRLINE, r.width, INK_LINE);
}

// 头像：浅灰圆里写名字的第一个字（照 Treader）。/ Avatar: the name's first character on a light gray circle (as
// Treader).
static void draw_avatar(int x, int y, int d, const char* name) {
    fill_round((EpdRect){x, y, d, d}, d / 2, INK_LIGHT);
    char first[8] = "·";
    if (name && name[0]) {
        const int l = utf8_len((unsigned char)name[0]);
        if ((int)strlen(name) >= l) {
            memcpy(first, name, l);
            first[l] = 0;
        }
    }
    const int px = d * 28 / 60;
    bold(true);
    text_at(x + d / 2, y + (d - px) / 2 - S(2), px, first, EPD_DRAW_ALIGN_CENTER, INK_BLACK, INK_LIGHT, false);
    bold(false);
}

// 资料卡（照 mossread 的设置页顶）：一张圆角卡片，左边圆形头像（有图就画图，没有就在浅灰圆里写名字首字），
// 右边设备名，最右是“编辑”和一个箭头。
// The profile card (after mossread's settings header): a rounded card with a round avatar on the left (the picture when
// there is one, else the name's first character on light gray), the device name beside it and 编辑 with a chevron at the
// far right.
static void draw_profile(const box_t* b) {
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    char buf[128];
    // 尺寸照 mossread 的资料卡：卡片圆角 24、头像 82 见方圆角 20、名字从卡片左边 128 起、右边“编辑”离边 60。
    // Sizes after mossread's profile card: radius 24, an 82 avatar rounded by 20, the name 128 in from the card's left
    // edge and 编辑 60 in from its right.
    stroke_round(r, S(24), S(2), INK_CARD, INK_WHITE);
    const int d = S(82), ax = r.x + S(21), ay = r.y + (r.height - d) / 2;
    if (!n->value || !ticon_thumb((EpdRect){ax, ay, d, d}, n->value)) {
        fill_round((EpdRect){ax, ay, d, d}, S(20), 0x30);
        char first[8] = "K";
        const char* name = n->text ? n->text : "";
        if (name[0]) {
            const int l = utf8_len((unsigned char)name[0]);
            if ((int)strlen(name) >= l) {
                memcpy(first, name, l);
                first[l] = 0;
            }
        }
        bold(true);
        text_vc(ax + d / 2, ay + d / 2, S(49), first, EPD_DRAW_ALIGN_CENTER, INK_BLACK, 0x30, false);
        bold(false);
    }
    const int cy = r.y + r.height / 2;
    // 右边的“编辑 ›”：先量字宽，箭头再往左让出来。/ The 编辑 › on the right: measure the text, then make room for the
    // chevron to its left.
    const char* edit = T("编辑");
    const int ew = ttf_text_width_px(S(20), edit);
    chevron(r.x + r.width - S(23), cy, S(26), 1, S(3), INK_BLACK);
    text_vc(r.x + r.width - S(60), cy, S(20), edit, EPD_DRAW_ALIGN_RIGHT, INK_BLACK, INK_WHITE, false);
    const int nx = r.x + S(128);
    text_vc(nx, cy, S(32), fit(n->text, S(32), r.x + r.width - S(60) - ew - S(16) - nx, buf, sizeof(buf)),
            EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
}

static void draw_post(const box_t* b) {    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    char buf[512];
    const bool side = post_side(n);
    const int tx = side ? r.x + post_side_w() + S(20) : r.x, tw = post_text_w(n);
    const int ih = b->line0 > 0 ? b->line0 : post_ih(n);
    if (side) {
        const EpdRect img = {r.x, r.y, post_side_w(), ih};
        fill_round(img, S(12), INK_LIGHT);
        ticon_thumb(img, n->value);
    }
    int y = r.y, ax = tx, aw = tw;
    if (!(n->flags & TOS_F_NOAVATAR)) {
        const int d = S(64);
        draw_avatar(tx, y, d, n->sub);
        if (n->flags & TOS_F_DOT) {
            fill_round((EpdRect){tx + d - S(16), y - S(4), S(20), S(20)}, S(10), INK_WHITE);
            fill_round((EpdRect){tx + d - S(13), y - S(1), S(14), S(14)}, S(7), INK_BLACK);
        }
        ax = tx + S(82);
        aw = tw - S(82);
    }
    bold(true);
    text_at(ax, y + S(2), post_author_px(), fit(n->sub ? n->sub : "", post_author_px(), aw, buf, sizeof(buf)),
            EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
    bold(false);
    if (n->meta)
        text_at(ax, y + S(46), post_meta_px(), fit(n->meta, post_meta_px(), aw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                INK_SUB, INK_WHITE, false);
    y += post_head_h(n);
    const int lines = b->line1;
    if (lines > 0) {
        lines_t L = wrap(n, n->text, post_px(), tw);
        for (int i = 0; i < lines && i < L.n; i++) {
            const char* line;
            if (i == lines - 1 && L.n > lines) {
                // 最后一行后面还有：剩下的并成一行，放不下用省略号。/ More follows the last line: the rest joined
                // into one line, ending in an ellipsis.
                char rest[512];
                snprintf(rest, sizeof(rest), "%s", n->text + L.starts[i]);
                for (char* p = rest; *p; p++)
                    if (*p == '\n') *p = ' ';
                line = fit(rest, post_px(), tw, buf, sizeof(buf));
                if (line == rest) {
                    snprintf(buf, sizeof(buf), "%s", rest);
                    line = buf;
                }
            } else {
                int len = L.ends[i] - L.starts[i];
                if (len >= (int)sizeof(buf)) len = sizeof(buf) - 1;
                memcpy(buf, n->text + L.starts[i], len);
                buf[len] = 0;
                line = buf;
            }
            text_at(tx, y + i * post_lh() + (post_lh() - post_px()) / 2, post_px(), line, EPD_DRAW_ALIGN_LEFT, INK_BLACK,
                    INK_WHITE, false);
        }
        heap_caps_free(L.starts);
        heap_caps_free(L.ends);
        y += lines * post_lh() + S(8);
    }
    if (n->value && !side) {
        const EpdRect img = {r.x, y + S(4), post_img_w_for(ih), ih};
        fill_round(img, S(12), INK_LIGHT);
        ticon_thumb(img, n->value);
        y += ih + S(12);
    }
    if (n->foot) {
        // 小红书的赞和评论贴着封面底边。/ Xiaohongshu likes and comments sit level with the cover's bottom.
        const int fy = side && r.y + r.height - post_foot_h(n) > y ? r.y + r.height - post_foot_h(n) : y;
        text_at(tx, fy + S(10), post_meta_px(), fit(n->foot, post_meta_px(), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                INK_SUB, INK_WHITE, false);
    }
    hline(r.x, r.y + r.height + post_gap() / 2, r.width, INK_LINE);
}

// 列表书架的一行（照 mossread 的样式 5）：左边封面，右边书名最多两行、灰字作者或格式、底部进度文字和进度条，行间
// 一条细分隔线。/ One list-shelf row (mossread style 5): cover on the left; title up to two lines, a gray author or
// format line, progress text and bar on the right; a thin divider between rows.
static void draw_list_row(const box_t* b) {
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    char buf[256], out[256];
    const EpdRect cover = {r.x + S(35), r.y + S(20), S(120), S(156)};
    fill_round(cover, S(6), INK_LIGHT);
    if (!n->value || !ticon_thumb(cover, n->value)) {
        const int px = S(26);
        text_vc(cover.x + cover.width / 2, cover.y + cover.height / 2, px,
                fit(n->text, px, cover.width - S(16), buf, sizeof(buf)), EPD_DRAW_ALIGN_CENTER, INK_BLACK, INK_LIGHT,
                false);
    }
    ring_round(cover, 0, 1, INK_BLACK);

    const int tx = r.x + S(208);
    const int tw = r.x + r.width - S(24) - tx;
    const int tpx = S(27);
    int lines = 0;
    if (n->text && n->text[0] && tw > S(40)) {
        lines_t L = wrap(n, n->text, tpx, tw);
        const int show = L.n > 2 ? 2 : L.n;
        for (int i = 0; i < show; i++) {
            int len = L.ends[i] - L.starts[i];
            if (len < 0) len = 0;
            if (len >= (int)sizeof(buf) - 4) len = (int)sizeof(buf) - 4;
            memcpy(buf, n->text + L.starts[i], len);
            buf[len] = 0;
            if (i == show - 1 && L.n > show) memcpy(buf + len, "…", 4);
            text_vc(tx, r.y + S(42) + i * S(35), tpx, fit(buf, tpx, tw, out, sizeof(out)), EPD_DRAW_ALIGN_LEFT,
                    INK_BLACK, INK_WHITE, false);
        }
        lines = show;
        heap_caps_free(L.starts);
        heap_caps_free(L.ends);
    }
    if (n->meta && n->meta[0]) {
        const int apx = S(21);
        text_vc(tx, r.y + (lines > 1 ? S(106) : S(83)), apx, fit(n->meta, apx, tw, out, sizeof(out)),
                EPD_DRAW_ALIGN_LEFT, 0x60, INK_WHITE, false);
    }
    // 进度：文字照传进来的，进度条按文字里的百分比画；没写百分比就是 0。/ Progress: the label is whatever was passed
    // in and the bar follows the percentage found in it; no number means 0.
    int pct = 0;
    if (n->sub) {
        const char* p = n->sub;
        while (*p && (*p < '0' || *p > '9')) p++;
        if (*p) {
            pct = atoi(p);
            if (pct > 100) pct = 100;
        }
    }
    if (n->sub && n->sub[0]) {
        const int ppx = S(19);
        text_vc(tx, r.y + S(143), ppx, fit(n->sub, ppx, tw, out, sizeof(out)), EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE,
                false);
    }
    const EpdRect bar = {tx, r.y + S(163), tw, S(11)};
    fill_round(bar, S(5), 0xd0);
    if (pct > 0) {
        int pw = bar.width * pct / 100;
        if (pw < 1) pw = 1;
        fill_round((EpdRect){bar.x, bar.y, pw, bar.height}, S(5), 0x40);
    }
    ring_round(bar, S(5), S(2), 0x50);
    if (!b->grp_last) fill((EpdRect){r.x + S(14), r.y + S(196), r.width - S(28), 2}, 0x60);
}

// 书架装饰盒：5 是列表书架的白卡片底，1 是封面下的深色书轨，2 是压在封面下缘的亚克力隔板。
// Shelf furniture boxes: 5 is the list shelf's white card, 1 the dark rail under a cover, 2 the acrylic guard over
// the cover's lower edge.
static void draw_shelf_role(const box_t* b) {
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    if (n->num == 5) {
        fill_round(r, S(20), INK_WHITE);
        ring_round(r, S(20), S(2), 0x50);
    } else if (n->num == 1) {
        fill((EpdRect){r.x, r.y, r.width, S(12)}, 0x30);
        hline(r.x, r.y, r.width, 0x58);
        hline(r.x, r.y + S(11), r.width, 0x10);
    } else if (n->num == 2) {
        draw_acrylic_guard(r);
    }
}

static void draw_box(const frame_t* f, const box_t* b) {
    const tos_node_t* n = b->node;
    const EpdRect r = b->r;
    char buf[256];
    if (b->role == BX_CANVAS) {
        tcanvas_draw(n->canvas, n->value, r);
        return;
    }
    if (b->role == BX_FRAME) {
        tframe_t* t = tframe_ensure(n->frame);
        if (t) {
            tframe_blit(t, r, (EpdRect){0, 0, t->lw, t->lh});
            t->stale = false;
        } else {
            fill(r, (uint8_t)((n->frame ? n->frame->bg : 15) * 17));
        }
        return;
    }
    if (b->role == BX_FBUSY) {
        // 忙碌：黑圆里一个白点，白边隔开底下的画面。/ Busy: a white dot in a black disc, with a white rim against the
        // picture beneath.
        if (n->frame && n->frame->busy) {
            fill_round(r, r.width / 2, INK_WHITE);
            fill_round((EpdRect){r.x + S(3), r.y + S(3), r.width - S(6), r.height - S(6)}, (r.width - S(6)) / 2, INK_BLACK);
            fill_round((EpdRect){r.x + r.width / 2 - S(5), r.y + r.height / 2 - S(5), S(10), S(10)}, S(5), INK_WHITE);
        }
        return;
    }
    switch (b->role) {
    case BX_SHELF: draw_shelf_role(b); return;
    case BX_TAB: {
        const bool on = b->index >= 0 && n->num == b->index;
        const char* label = b->index == CHIP_MORE ? T("更多 ›") : b->index >= 0 && b->index < n->item_n ? n->items[b->index] : "";
        // 选中的实心黑，其余白底黑细框、黑字：浅灰底上的小字在屏上看不清（真机试过），只用黑白也能 DU 快刷。
        // The selection is solid black, the rest white with a thin black outline and black text: small type on light
        // gray was hard to read on the panel (tried on the device), and black and white alone allows a DU refresh.
        const int rad = r.height / 2;
        if (b->line0 >= 0) {
            // Material 3 分段按钮：整条灰细框，段间竖线隔开；选中的段浅灰底、前面一个对勾、字加粗。每段只画自己那截
            // （两头的段带半圆）。/ A Material 3 segmented button: one thin gray outline with vertical dividers; the
            // selected segment has a light gray fill, a leading check and bold text. Each segment draws only its own
            // piece (the end ones with a half circle).
            const int t = S(2);
            const uint8_t bg = on ? INK_LIGHT : INK_WHITE;
            EpdRect body = r;
            if (b->line0 & 1) {
                stroke_round((EpdRect){r.x, r.y, 2 * rad, r.height}, rad, t, INK_GRAY, bg);
                body.x += rad;
                body.width -= rad;
            }
            if (b->line0 & 2) {
                stroke_round((EpdRect){r.x + r.width - 2 * rad, r.y, 2 * rad, r.height}, rad, t, INK_GRAY, bg);
                body.width -= rad;
            }
            fill(body, bg);
            fill((EpdRect){body.x, r.y, body.width, t}, INK_GRAY);
            fill((EpdRect){body.x, r.y + r.height - t, body.width, t}, INK_GRAY);
            if (!(b->line0 & 1)) fill((EpdRect){r.x, r.y, t, r.height}, INK_GRAY);
            const int px = S(28), ck = S(26), gap = S(8);
            const char* text = fit(label, px, r.width - S(24) - (on ? ck + gap : 0), buf, sizeof(buf));
            if (on) bold(true);
            const int tw = ttf_text_width_px(px, text), total = tw + (on ? ck + gap : 0);
            const int x0 = r.x + (r.width - total) / 2;
            if (on) check_mark(x0, r.y + (r.height - ck) / 2, ck, S(3), INK_BLACK);
            text_at(x0 + (on ? ck + gap : 0), r.y + (r.height - S(30)) / 2, px, text, EPD_DRAW_ALIGN_LEFT, INK_BLACK, bg,
                    false);
            if (on) bold(false);
            return;
        }
        // Material 3 筛选标签：小圆角、灰细框；选中的浅灰底、不要框、字加粗。/ A Material 3 filter chip: small corners
        // and a thin gray outline; the selected one has a light gray fill, no outline and bold text.
        const int crad = S(16);
        if (on) fill_round(r, crad, INK_LIGHT);
        else stroke_round(r, crad, S(2), INK_GRAY, INK_WHITE);
        if (on) bold(true);
        text_at(r.x + r.width / 2, r.y + (r.height - S(30)) / 2, S(28),
                fit(label, S(28), r.width - S(24), buf, sizeof(buf)), EPD_DRAW_ALIGN_CENTER, INK_BLACK,
                on ? INK_LIGHT : INK_WHITE, false);
        if (on) bold(false);
        return;
    }
    case BX_DIALOG: {
        // 白底盖住下面的内容，黑色粗边框，标题加粗，说明最多几行。/ White over the content, a thick black border,
        // a bold title and a few lines of message.
        fill_round((EpdRect){r.x - S(4), r.y - S(4), r.width + S(8), r.height + S(8)}, S(26), INK_WHITE);
        stroke_round(r, S(22), S(3), INK_BLACK, INK_WHITE);
        int y = r.y + dialog_pad();
        if (n->text) {
            bold(true);
            text_at(r.x + dialog_pad(), y, S(36), fit(n->text, S(36), r.width - 2 * dialog_pad(), buf, sizeof(buf)),
                    EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
            bold(false);
            y += S(64);
        }
        const lines_t* L = text_lines(f, n);
        char line[512];
        for (int i = 0; L && i < b->line1 && i < L->n; i++) {
            int len = L->ends[i] - L->starts[i];
            if (len >= (int)sizeof(line)) len = sizeof(line) - 1;
            memcpy(line, n->value + L->starts[i], len);
            line[len] = 0;
            text_at(r.x + dialog_pad(), y + i * S(42), S(28), line, EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
        }
        return;
    }
    case BX_SWITCH: {
        // 照 mossread 的 settings_switch：纯黑白，没有灰阶过渡——灰色轨道在滚动差分扫描下会经过深色过渡产生黑闪。
        // 开是黑轨道 + 右边白圆点（圆心 track.x+49）；关是白轨道 + 0x30 细边 + 左边白圆点（圆心 track.x+20，半径 16）。
        // / mossread's settings_switch: pure black and white with no gray transition, because a gray track passes
        // through dark phases under the scroll's differential scan and flashes black. On is a black track with a white
        // thumb at track.x+49; off is a white track with a 0x30 edge and a white thumb at track.x+20, radius 16.
        const int rad = r.height / 2;
        const int dot = S(32);
        if (n->flags & TOS_F_LOCKED) {
            // 锁住：浅灰轨道、浅灰圆点，看得出现在开不了。/ Locked: a pale track and thumb, plainly unavailable now.
            stroke_round(r, rad, S(3), INK_LINE, INK_WHITE);
            fill_round((EpdRect){r.x + S(4), r.y + (r.height - dot) / 2, dot, dot}, dot / 2, INK_LINE);
        } else if (n->num) {
            fill_round(r, rad, INK_BLACK);
            fill_round((EpdRect){r.x + r.width - S(4) - dot, r.y + (r.height - dot) / 2, dot, dot}, dot / 2, INK_WHITE);
        } else {
            fill_round(r, rad, INK_WHITE);
            stroke_round(r, rad, S(2), 0x30, INK_WHITE);
            fill_round((EpdRect){r.x + S(4), r.y + (r.height - dot) / 2, dot, dot}, dot / 2, INK_WHITE);
            stroke_round((EpdRect){r.x + S(4), r.y + (r.height - dot) / 2, dot, dot}, dot / 2, S(2), 0x30, INK_WHITE);
        }
        return;
    }
    case BX_APP: {
        const int d = app_icon(), x0 = r.x + (r.width - d) / 2;
        ticon_tile(x0, r.y, d, n->value, n->text);
        if (n->sub) {
            const int bw = ttf_text_width_px(S(20), n->sub) + S(18);
            const EpdRect badge = {x0 + d - bw + S(6), r.y + S(2), bw, S(32)};
            fill_round(badge, S(16), INK_BLACK);
            text_at(badge.x + bw / 2, badge.y + S(5), S(20), n->sub, EPD_DRAW_ALIGN_CENTER, INK_WHITE, INK_BLACK, true);
        }
        const char* name = fit(n->text, S(24), r.width - S(8), buf, sizeof(buf));
        // 铺了背景：名字垫一块白底胶囊。/ Over the background: the name sits on a white pill.
        if (s_backdrop && name && name[0]) {
            const int nw = ttf_text_width_px(S(24), name) + S(20);
            fill_round((EpdRect){r.x + (r.width - nw) / 2, r.y + d + S(5), nw, S(36)}, S(18), INK_WHITE);
        }
        text_at(r.x + r.width / 2, r.y + d + S(10), S(24), name, EPD_DRAW_ALIGN_CENTER, INK_BLACK, INK_WHITE, false);
        return;
    }
    case BX_DOCK: {
        // 只画图标，名字不写（底栏右边让给了翻页键）；没有图标的按钮才写名字。/ Pictogram only, no name (the right
        // of the bar went to the page keys); a button without a pictogram shows its name instead.
        const uint8_t ink = (n->flags & TOS_F_DISABLED) ? INK_GRAY : INK_BLACK;   // 变灰不能点 / Grayed out
        if (n->value && ticon_known(n->value)) {
            ticon_glyph(r.x + r.width / 2, r.y + r.height / 2, S(50), n->value, ink);
        } else {
            // 小字保留边缘覆盖，底栏本来就按灰阶更新。/ Preserve small-stroke coverage; dock updates use grayscale.
            text_at(r.x + r.width / 2, r.y + (r.height - S(24)) / 2 - S(2), S(24),
                    fit(n->text, S(24), r.width - S(8), buf, sizeof(buf)), EPD_DRAW_ALIGN_CENTER, ink, INK_WHITE, false);
        }
        return;
    }
    case BX_CELL: {
        // 列表书架（样式 5）和封面网格是两种格子。/ List shelf (style 5) and cover grid are two kinds of cell.
        if (n->num == 5) {
            draw_list_row(b);
            return;
        }
        const int img_h = r.height - grid_text_h();
        const EpdRect img = {r.x, r.y, r.width, img_h};
        if (n->num == 6) {
            // 液态玻璃：封面下垫一块圆角玻璃底板（柔和阴影、高光、细描边）。/ Liquid glass: a rounded glass tile behind the
            // cover (soft shadow, highlight, thin outline).
            const EpdRect g = {img.x - S(7), img.y - S(7), img.width + S(14), img.height + S(14)};
            fill_round((EpdRect){g.x + S(3), g.y + S(5), g.width, g.height}, S(16), 0xd8);
            fill_round(g, S(16), 0xef);
            ring_round(g, S(16), S(2), 0x50);
            fill((EpdRect){g.x + S(12), g.y + S(3), g.width - S(24), S(2)}, 0xfb);
        }
        fill_round(img, S(14), INK_LIGHT);
        if (!n->value || !ticon_thumb(img, n->value)) {
            // 没有封面：画一个文字封面（细框、书名折几行居中，照 Treader）。/ No cover: a text cover (a thin frame and
            // the title wrapped and centred, after Treader).
            stroke_round((EpdRect){img.x + S(10), img.y + S(10), img.width - S(20), img.height - S(20)}, S(6), S(2),
                         INK_GRAY, INK_LIGHT);
            if (n->text) {
                const int px = S(30), maxw = img.width - S(48);
                char line[96];
                const char* p = n->text;
                int lines = 0, y = img.y + img.height / 3;
                bold(true);
                while (*p && lines < 4) {
                    size_t len = 0, best = 0;
                    while (p[len]) {
                        const unsigned char ch = (unsigned char)p[len];
                        const size_t step = ch < 0x80 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
                        if (len + step >= sizeof(line)) break;
                        memcpy(line, p, len + step);
                        line[len + step] = 0;
                        if (ttf_text_width_px(px, line) > maxw) break;
                        len += step;
                        best = len;
                    }
                    if (!best) break;
                    // 英文书名不从单词中间断：断点落在字母中间就退到这一行最后一个空格。/ English titles do not break
                    // inside a word: a break between two letters backs up to the line's last space.
                    if (p[best] && isalnum((unsigned char)p[best]) && isalnum((unsigned char)p[best - 1])) {
                        size_t sp = best;
                        while (sp > 0 && p[sp - 1] != ' ') sp--;
                        if (sp > 1) best = sp - 1;
                    }
                    memcpy(line, p, best);
                    line[best] = 0;
                    text_at(img.x + img.width / 2, y, px, line, EPD_DRAW_ALIGN_CENTER, INK_BLACK, INK_LIGHT, false);
                    y += px * 3 / 2;
                    p += best;
                    while (*p == ' ') p++;
                    lines++;
                }
                bold(false);
            }
        }
        if (n->sub) {
            const int bw = ttf_text_width_px(S(22), n->sub) + S(20);
            const EpdRect badge = {img.x + img.width - bw - S(8), img.y + S(8), bw, S(36)};
            fill_round(badge, S(18), INK_BLACK);
            text_at(badge.x + bw / 2, badge.y + S(6), S(22), n->sub, EPD_DRAW_ALIGN_CENTER, INK_WHITE, INK_BLACK, true);
        }
        text_at(r.x, r.y + img_h + S(12), S(26), fit(n->text, S(26), r.width, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                INK_BLACK, INK_WHITE, false);
        return;
    }
    default: break;
    }
    switch (n->kind) {
    case TOS_SECTION:
        // 分组标题照 mossread 的 setting_group：20 号正体、黑字，卡片顶上 49 处起（本节 60 高，故离块底 49），
        // 横向比卡片左边缩进 6。/ A group title after mossread's setting_group: 20 regular in black, starting 49 above
        // the card (this block is 60 tall, so 49 above its bottom) and 6 in from the card's left edge.
        text_at(r.x + S(6), r.y + S(60) - S(49), S(20), n->text, EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
        return;
    case TOS_ROW: draw_row(b); return;
    case TOS_PROFILE: draw_profile(b); return;
    case TOS_POST: draw_post(b); return;
    case TOS_TAROT: tos_ui_draw_tarot_strip(r); return;
    case TOS_TOGGLE: {
        const bool locked = n->flags & TOS_F_LOCKED;
        // 分组卡片里的开关行：名字和图标照分组行，开关由 BX_SWITCH 自己画。
        // A switch row inside a group card: name and icon as a group row, the switch drawn by BX_SWITCH.
        if (n->flags & TOS_F_GROUP) {
            draw_group_card(b);
            if (!b->grp_last) hline(r.x + S(52), r.y + r.height - HAIRLINE, r.width - S(52) - S(16), INK_HAIR);
            const int cy = r.y + r.height / 2;
            if (n->meta) ticon_glyph(r.x + S(32), cy, S(32), n->meta, locked ? INK_LINE : 0x58);
            text_vc(r.x + S(64), cy, S(25), fit(n->text, S(25), r.width - S(64) - S(130), buf, sizeof(buf)),
                    EPD_DRAW_ALIGN_LEFT, locked ? INK_GRAY : INK_BLACK, INK_WHITE, false);
            return;
        }
        const bool card = (n->flags & TOS_F_CARD) != 0;
        const EpdRect c = card ? (EpdRect){r.x, r.y, r.width, r.height - S(24)} : r;
        const uint8_t bg = INK_WHITE;
        if (card) stroke_round(c, S(22), S(2), INK_LINE, bg);
        const int tw = card ? c.width - S(120) : r.width;
        if (n->sub) {
            if (card) {
                text_at(c.x + S(23), c.y + S(24), S(27), fit(n->text, S(27), tw, buf, sizeof(buf)),
                        EPD_DRAW_ALIGN_LEFT, locked ? INK_GRAY : INK_BLACK, bg, false);
                text_at(c.x + S(23), c.y + S(75), S(19), fit(n->sub, S(19), tw, buf, sizeof(buf)),
                        EPD_DRAW_ALIGN_LEFT, locked ? INK_GRAY : INK_SUB, bg, false);
            } else {
                text_at(r.x, r.y + S(16), S(32), fit(n->text, S(32), r.width, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                        locked ? INK_GRAY : INK_BLACK, INK_WHITE, false);
                text_at(r.x, r.y + S(60), S(24), fit(n->sub, S(24), r.width, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                        locked ? INK_GRAY : INK_SUB, INK_WHITE, false);
            }
        } else {
            if (card)
                text_at(c.x + S(23), c.y + (c.height - S(27)) / 2, S(27), fit(n->text, S(27), tw, buf, sizeof(buf)),
                        EPD_DRAW_ALIGN_LEFT, locked ? INK_GRAY : INK_BLACK, bg, false);
            else
                text_at(r.x, r.y + (r.height - S(34)) / 2, S(32), fit(n->text, S(32), r.width, buf, sizeof(buf)),
                        EPD_DRAW_ALIGN_LEFT, locked ? INK_GRAY : INK_BLACK, INK_WHITE, false);
        }
        return;
    }
    case TOS_BUTTON: {
        // Material 3 按钮：主按钮实心黑（filled），其余浅灰底（tonal），都不要框；变灰的是更浅的底、灰字。
        // Material 3 buttons: the primary solid black (filled), the rest light gray (tonal), no outlines; disabled
        // ones get a paler fill and gray text.
        const EpdRect in = {r.x, r.y + S(6), r.width, r.height - S(12)};
        const bool primary = n->flags & TOS_F_PRIMARY, dis = n->flags & TOS_F_DISABLED;
        const int rad = in.height / 2;
        const uint8_t bg = dis ? SEG_TRACK : primary ? INK_BLACK : INK_LIGHT;
        const uint8_t fg = dis ? INK_GRAY : primary ? INK_WHITE : INK_BLACK;
        fill_round(in, rad, bg);
        bold(true);
        text_at(in.x + in.width / 2, in.y + (in.height - S(32)) / 2, S(30),
                fit(n->text, S(30), in.width - S(32), buf, sizeof(buf)), EPD_DRAW_ALIGN_CENTER, fg, bg, false);
        bold(false);
        return;
    }
    case TOS_PROGRESS: {
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", n->num);
        text_at(r.x, r.y + S(6), S(28), n->text, EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
        text_at(r.x + r.width, r.y + S(6), S(26), pct, EPD_DRAW_ALIGN_RIGHT, INK_SUB, INK_WHITE, false);
        const EpdRect track = {r.x, r.y + S(52), r.width, S(14)};
        const int rad = track.height / 2;
        fill_round(track, rad, INK_LIGHT);
        int fw = track.width * (n->num < 0 ? 0 : n->num > 100 ? 100 : n->num) / 100;
        if (fw > 0 && fw < track.height) fw = track.height;
        if (fw > 0) fill_round((EpdRect){track.x, track.y, fw, track.height}, rad, INK_BLACK);
        return;
    }
    case TOS_QR: {
        // 二维码：整数倍放大，四个模块的静区，居中。/ QR code: integer scaling, a four-module quiet zone, centered.
        static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(20)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(20)];
        if (!n->value || !qrcodegen_encodeText(n->value, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 20, qrcodegen_Mask_AUTO, true))
            return;
        const int size = qrcodegen_getSize(qr);
        const int side = r.height - S(24) < r.width ? r.height - S(24) : r.width;
        const int scale = side / (size + 8);
        if (scale < 1) return;
        const int total = (size + 8) * scale;
        const int x0 = r.x + (r.width - total) / 2 + 4 * scale, y0 = r.y + S(12) + (side - total) / 2 + 4 * scale;
        fill((EpdRect){x0 - 4 * scale, y0 - 4 * scale, total, total}, INK_WHITE);
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++)
                if (qrcodegen_getModule(qr, x, y)) fill((EpdRect){x0 + x * scale, y0 + y * scale, scale, scale}, INK_BLACK);
        return;
    }
    case TOS_INPUT: {
        const EpdRect in = {r.x, r.y + S(6), r.width, r.height - S(12)};
        stroke_round(in, S(22), S(2), INK_DARK, INK_WHITE);
        const bool has = n->value && n->value[0];
        text_at(in.x + S(24), in.y + (in.height - S(32)) / 2, S(30),
                fit(has ? n->value : n->sub, S(30), in.width - S(48), buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                has ? INK_BLACK : INK_GRAY, INK_WHITE, false);
        return;
    }
    case TOS_DIVIDER: fill((EpdRect){r.x, r.y + r.height / 2, r.width, 2}, INK_LINE); return;
    case TOS_TEXT: {
        const lines_t* L = text_lines(f, n);
        if (!L) return;
        char line[1024];
        for (int i = b->line0; i < b->line1 && i < L->n; i++) {
            int len = L->ends[i] - L->starts[i];
            if (len >= (int)sizeof(line)) len = sizeof(line) - 1;
            memcpy(line, n->text + L->starts[i], len);
            line[len] = 0;
            const int px = node_px(n), lh = node_lh(n);
            if (n->flags & TOS_F_HEADING) bold(true);
            text_at(r.x, r.y + (i - b->line0) * lh + (lh - px) / 2, px, line, EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
            if (n->flags & TOS_F_HEADING) bold(false);
        }
        return;
    }
    default: return;
    }
}

// 标题栏：返回箭头、标题、右侧按钮；按钮位置也给命中测试用。/ Header: back arrow, title and actions; the action
// rectangles also serve hit-testing.
#define MAX_ACTIONS 3
static EpdRect s_back_r, s_act_r[MAX_ACTIONS];
static const tos_node_t* s_act_n[MAX_ACTIONS];
static int s_act_count;

static void header_layout(const tos_node_t* page) {
    s_act_count = 0;
    s_back_r = (EpdRect){0, 0, 0, 0};
    if (!page) return;
    const int y = S(60), h = S(64);
    if (page->flags & TOS_F_BACK) s_back_r = (EpdRect){MARGIN - S(8), y, S(64), h};
    int right = s_w - MARGIN;
    for (const tos_node_t* n = page->child; n && s_act_count < MAX_ACTIONS; n = n->next) {
        if (n->kind != TOS_ACTION) continue;
        // 写了内置图标的按钮只画图形（方形点按区），否则是文字胶囊。/ A button with a built-in icon draws just the
        // pictogram (a square tap area); otherwise a text capsule.
        if (n->value && ticon_known(n->value)) {
            s_act_r[s_act_count] = (EpdRect){right - h, y, h, h};
            s_act_n[s_act_count++] = n;
            right -= h + S(8);
            continue;
        }
        const int w = ttf_text_width_px(S(26), n->text) + S(40);
        s_act_r[s_act_count] = (EpdRect){right - w, y + S(6), w, h - S(12)};
        s_act_n[s_act_count++] = n;
        right -= w + S(12);
    }
}

static void draw_header(const tos_node_t* page) {
    if (!page) return;
    char buf[256];
    int x = MARGIN;
    if (page->flags & TOS_F_BACK) {
        chevron(s_back_r.x + S(24), s_back_r.y + s_back_r.height / 2, S(36), -1, S(4), INK_BLACK);
        x = s_back_r.x + s_back_r.width + S(4);
    }
    const int title_right = s_act_count ? s_act_r[s_act_count - 1].x - S(16) : s_w - MARGIN;
    bold(true);
    const char* title = fit(page->text, S(46), title_right - x, buf, sizeof(buf));
    // 铺了背景：标题垫一块白底胶囊。/ Over the background: the title sits on a white pill.
    if (s_backdrop && title && title[0])
        fill_round((EpdRect){x - S(18), S(54), ttf_text_width_px(S(46), title) + S(36), S(70)}, S(35), INK_WHITE);
    text_at(x, S(64), S(46), title, EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, false);
    bold(false);
    for (int i = 0; i < s_act_count; i++) {
        const EpdRect r = s_act_r[i];
        // 变灰的按钮（disabled）用浅灰画，点了没反应。/ A disabled button is drawn light gray and ignores taps.
        const uint8_t ink = (s_act_n[i]->flags & TOS_F_DISABLED) ? INK_LINE : INK_BLACK;
        if (s_act_n[i]->value && ticon_known(s_act_n[i]->value)) {
            ticon_glyph(r.x + r.width / 2, r.y + r.height / 2, S(44), s_act_n[i]->value, ink);
            continue;
        }
        stroke_round(r, r.height / 2, S(2), ink, INK_WHITE);
        text_at(r.x + r.width / 2, r.y + (r.height - S(28)) / 2, S(26), s_act_n[i]->text, EPD_DRAW_ALIGN_CENTER,
                ink, INK_WHITE, ink == INK_BLACK);
    }
}

// 翻页键：底部那条右边一个胶囊，左半上一页、右半下一页。/ Page keys: a capsule at the right of the bottom bar, the
// left half for the previous page and the right half for the next.
static int pager_cy(void) { return s_h - bar_h() / 2; }
static EpdRect pager_next(void) { return (EpdRect){s_w - MARGIN - S(80), pager_cy() - S(32), S(80), S(64)}; }
static EpdRect pager_prev(void) { return (EpdRect){s_w - MARGIN - 2 * S(80), pager_cy() - S(32), S(80), S(64)}; }
static EpdRect pager_rect(void) {
    const EpdRect pv = pager_prev();
    return (EpdRect){pv.x - S(8), s_h - bar_h(), s_w - pv.x + S(8), bar_h()};
}

// 竖向的箭头：dir 1 朝下，-1 朝上。/ A vertical chevron: dir 1 points down, -1 up.
static void chevron_v(int cx, int cy, int size, int dir, int t, uint8_t c) {
    const int half = size / 2, depth = size / 4;
    for (int i = 0; i <= half; i++) {
        const int y = cy + dir * (depth * 2 * i / half - depth);
        fill((EpdRect){cx - half + i - t / 2, y - t / 2, t, t}, c);
        fill((EpdRect){cx + half - i - t / 2, y - t / 2, t, t}, c);
    }
}

// 底部那条：上边一道细线，右边翻页键（只有一页时两个都灰）。/ The bottom bar: a hairline on top and the page keys on
// the right (both gray with a single page).
// 半个胶囊的描边：side -1 是左半（左边圆、右边直），1 是右半（右边圆、左边直）。/ The outline of half a capsule:
// side -1 is the left half (round on the left, straight on the right), 1 the right half (round on the right).
static bool in_half_pill(EpdRect r, int side, int inset, int x, int y) {
    const int rad = r.height / 2 - inset;
    const int y0 = r.y + inset, y1 = r.y + r.height - inset;
    if (y < y0 || y >= y1 || rad <= 0) return false;
    const int cy2 = 2 * r.y + r.height - 1;   // 两倍的圆心纵坐标，免得半像素 / twice the centre y, avoiding halves
    if (side > 0) {
        const int cx = r.x + r.width - r.height / 2;
        if (x < r.x + inset || x >= r.x + r.width - inset) return false;
        if (x <= cx) return true;
        const int dx2 = 2 * (x - cx), dy2 = 2 * y - cy2;
        return dx2 * dx2 + dy2 * dy2 <= 4 * rad * rad;
    }
    const int cx = r.x + r.height / 2;
    if (x < r.x + inset || x >= r.x + r.width - inset) return false;
    if (x >= cx) return true;
    const int dx2 = 2 * (cx - x), dy2 = 2 * y - cy2;
    return dx2 * dx2 + dy2 * dy2 <= 4 * rad * rad;
}

static void stroke_half_pill(EpdRect r, int side, int t, uint8_t c) {
    for (int y = r.y; y < r.y + r.height; y++) {
        for (int x = r.x; x < r.x + r.width; x++) {
            if (in_half_pill(r, side, 0, x, y) && !in_half_pill(r, side, t, x, y)) fill((EpdRect){x, y, 1, 1}, c);
        }
    }
}

// 底部那条：上边一道细线，右边翻页键（照阅读器的样子：一个胶囊分左右两半，能按的那半黑框黑箭头，按不了的浅灰；
// 只有一页时两半都灰）。/ The bottom bar: a hairline on top and the page keys on the right (styled after e-readers: a
// capsule split in two halves, the one that can be pressed in a black frame with a black arrow, the other light gray;
// both gray with a single page).
static void draw_pager(const frame_t* f) {
    fill((EpdRect){0, s_h - bar_h(), s_w, 2}, INK_LINE);
    const EpdRect pv = pager_prev(), nx = pager_next();
    const bool can_prev = s_page > 0, can_next = s_page + 1 < f->pages;
    const int t = S(2) < 2 ? 2 : S(2);
    // 先画按不了的那半，再画能按的，中间那道竖线按能按的颜色。/ The half that cannot be pressed first, then the one
    // that can, so the shared middle line takes the active colour.
    // 左半往右多伸一道线宽，和右半的直边重合，中间只有一道竖线。/ The left half reaches one line width further so its
    // straight edge lands on the right half's: a single middle line.
    const EpdRect lv = {pv.x, pv.y, pv.width + t, pv.height};
    if (!can_prev) stroke_half_pill(lv, -1, t, INK_LINE);
    if (!can_next) stroke_half_pill(nx, 1, t, INK_LINE);
    if (can_prev) stroke_half_pill(lv, -1, t, INK_BLACK);
    if (can_next) stroke_half_pill(nx, 1, t, INK_BLACK);
    chevron_v(pv.x + pv.width / 2 + S(4), pv.y + pv.height / 2, S(24), -1, S(4), can_prev ? INK_BLACK : INK_LINE);
    chevron_v(nx.x + nx.width / 2 - S(4), nx.y + nx.height / 2, S(24), 1, S(4), can_next ? INK_BLACK : INK_LINE);
}

/* ---- 状态栏 / Status bar ---- */

// 页面最上面一条：左边时间，右边电量图标和百分比，中间偏右是联网时的网络名。只用黑白，所以可以 DU 单独刷。
// The top strip: time on the left, battery icon and percentage on the right, and the network name while online. Black
// and white only, so it can be refreshed on its own with DU.
static tos_status_t s_status = {.battery = -1};

static EpdRect status_rect(void) { return (EpdRect){0, 0, s_w, S(60)}; }

static void draw_status(void) {
    // 照 mossread 的 ui_nav_status 摆：一条中心线，时间贴左 36、签名居中、百分比右对齐在 w-89、电池 40×22 圆角在
    // w-78，联网图标在百分比左边 10 像素。字号固定 28（签名 26），不跟显示大小走，所以图标和数字始终共线。
    // / mossread's ui_nav_status layout: one centreline, time at x 36, signature centred, percent right-aligned at
    // w-89, the 40×22 rounded battery at w-78, network glyph 10 px left of the percent. Type is fixed at 28 (26 for
    // the signature) instead of following the display scale, so glyphs and numbers always share the centreline.
    const int cy = S(40);
    const int px = S(28);
    const int nav_w = s_w;
    char percent[16] = "--%";
    int pct = s_status.battery;
    if (pct >= 0) {
        if (pct > 100) pct = 100;
        snprintf(percent, sizeof(percent), "%u%%", (unsigned)pct);
    }
    // 图标按实测的百分比宽度排，中间留 10 像素；墨色与电池相同。/ Marks follow the measured percent width with a
    // 10 px gap, in the same ink as the battery.
    const int percent_left = nav_w - S(89) - ttf_text_width_px(px, percent);
    int right = percent_left - S(10);
    // 照 mossread：只在上线时画 Wi-Fi 图标，用纯黑（UI_GRAY_BLACK）；没连就不画。原来连上是黑、没连是浅灰，
    // 而连上后要等下一次 60 秒刷新才变黑，看上去一直很淡。/ After mossread: draw the Wi-Fi glyph only while
    // online, in solid black; nothing when offline. It used to be black when online and light gray otherwise, and
    // the connected state was only picked up at the next 60 s tick, so it always looked faint.
    if (s_status.wifi_always && s_status.wifi_rssi > -127) {
        const int gw = S(28);
        const int cx = right - gw / 2;
        // WiFi 图形的墨迹包围盒中心比几何中心低 0.168 个半宽（最外弧在下面）；上移 S(2) 才和电池共线。
        // The WiFi glyph's ink bbox centre sits 0.168 half-widths below the geometric centre (the outer arc is at
        // the bottom); lift it by S(2) so it shares the battery's centreline.
        ticon_glyph(cx, cy - S(2), gw, "wifi", INK_BLACK);
        right = cx - gw / 2 - S(8);
    }
    // 状态栏不写 Wi-Fi 名字：家里和工作环境的网络名会一直露在屏幕上，图标够表达「连着」。/ The bar carries no Wi-Fi
    // name: home and work SSIDs would stay visible on screen; the glyph already says "connected".
    // 状态栏签名：设了才画，固定在中间。/ Status-bar signature: drawn only when set, centred.
    if (s_status.signature[0])
        text_vc(nav_w / 2, cy, S(26), s_status.signature, EPD_DRAW_ALIGN_CENTER, INK_BLACK, INK_WHITE, true);
    if (s_status.clock[0]) text_vc(S(36), cy, px, s_status.clock, EPD_DRAW_ALIGN_LEFT, INK_BLACK, INK_WHITE, true);
    // 电池：圆角外壳、凸点、内部填充条，充电时黑底白闪电（0% 也看得清）。/ Battery: rounded shell, nub and fill bar;
    // while charging a black well with a white bolt, readable even at 0%.
    if (s_status.battery >= 0) {
        const int bw = S(40), bh = S(22), bx = nav_w - S(78), by = cy - bh / 2;
        stroke_round((EpdRect){bx, by, bw, bh}, S(6), S(2), INK_BLACK, INK_WHITE);
        fill_round((EpdRect){nav_w - S(36), cy - S(4), S(5), S(8)}, S(2), INK_BLACK);
        const int width = (S(31) * pct + 50) / 100;
        if (width > 0) fill_round((EpdRect){nav_w - S(74), cy - S(7), width, S(14)}, S(4), INK_BLACK);
        if (s_status.charging) {
            fill_round((EpdRect){nav_w - S(70), cy - S(10), S(26), S(20)}, S(3), INK_BLACK);
            ticon_glyph(nav_w - S(57), cy, S(22), "zap", INK_WHITE);
        }
    }
    text_vc(nav_w - S(89), cy, px, percent, EPD_DRAW_ALIGN_RIGHT, INK_BLACK, INK_WHITE, true);
}

void tos_ui_paint_status(const tos_status_t* st) {
    s_status = *st;
    if (!s_fb) return;
    fill(status_rect(), INK_WHITE);
    draw_status();
}

bool tos_ui_has_dialog(void) { return has_dialog(&s_cur); }

tos_present_t tos_ui_set_status(const tos_status_t* st) {
    if (!memcmp(st, &s_status, sizeof(s_status))) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    s_status = *st;
    if (!s_fb || tread_active() || txfer_active() || s_full) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    fill(status_rect(), INK_WHITE);
    draw_status();
    return (tos_present_t){.mode = TOS_REFRESH_DU, .area = status_rect()};
}

// 画完再看这一页每张卡片的图真的画出来没有，算进它的指纹：缩略图后到时路径没变，但卡片从灰块变成了图，要刷这一块。
// 每次画当前页都记（翻页也是），不只在提交时记：不然翻到的新页在上次提交时还不在屏上、没记过，后台下一次重画时整页
// 卡片都对不上，又整页刷一遍。/ After drawing, fold whether each card on this page really showed its picture into its
// fingerprint: a thumbnail arriving later keeps the same path, but the card went from a gray block to a picture, so
// that area must refresh. Noted on every draw of the current page (page turns too), not only on commits: otherwise a
// page turned to was off screen at the last commit and never noted, and the next background redraw found every card
// changed and refreshed the whole page again.
static void note_shown(frame_t* f) {
    for (int i = 0; i < f->boxes.n; i++) {
        box_t* b = &f->boxes.v[i];
        if (b->shown || b->page != s_page || !b->node || !b->node->value) continue;
        if ((b->role == BX_CELL || b->node->kind == TOS_POST) && ticon_thumb_shown(b->node->value)) {
            b->shown = true;
            b->hash ^= 0x9E3779B9u;
        }
    }
}

static uint8_t* fb_nibble(int x, int y, bool* hi);

static void px_set(int x, int y, uint8_t v) {
    bool hi;
    uint8_t* b = fb_nibble(x, y, &hi);
    *b = hi ? (uint8_t)((*b & 0x0F) | (v << 4)) : (uint8_t)((*b & 0xF0) | v);
}

static uint8_t px_get(int x, int y) {
    if (x < 0 || y < 0 || x >= s_w || y >= s_h) return 15;
    bool hi;
    uint8_t* b = fb_nibble(x, y, &hi);
    return hi ? (uint8_t)(*b >> 4) : (uint8_t)(*b & 0x0F);
}

// 亚克力隔板：把底下封面糊化后叠一层浅色（照 mossread 的 draw_frosted）：逐点取 3×3 邻域（步长 6）加权平均，
// 再按强度往浅色里收；圆角外不画，上下两条高光/阴影细线，底边两个小圆点加短横。取不到内存就退化成稀疏点阵。
// Acrylic guard: blurs what is under it and lays a light tint over it (after mossread's draw_frosted): a weighted
// average of a 3x3 neighbourhood (step 6) pulled toward a light tone; rounded corners skipped, hairline highlight
// and shadow top and bottom, two small dots with short dashes along the bottom. Falls back to a sparse dot pattern
// without memory.
static void draw_acrylic_guard(EpdRect r) {
    if (r.width < 16 || r.height < 16) return;
    const int w = r.width, h = r.height, rad = S(9), delta = S(6), tint = 10, strength = 38;
    uint8_t* src = heap_caps_malloc((size_t)w * (size_t)h, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!src) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (((x + y) & 3) == 0) px_set(r.x + x, r.y + y, 0x0B);
        return;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            src[(size_t)y * w + x] = px_get(r.x + x, r.y + y);
    for (int y = 0; y < h; y++) {
        const int inset = y < rad ? rad - y : y >= h - rad ? y - (h - rad - 1) : 0;
        for (int x = 0; x < w; x++) {
            if (x < inset || x >= w - inset) continue;
            int sum = src[(size_t)y * w + x] * 4;
            for (int oy = -delta; oy <= delta; oy += delta) {
                int yy = y + oy;
                if (yy < 0) yy = 0; else if (yy >= h) yy = h - 1;
                for (int ox = -delta; ox <= delta; ox += delta) {
                    int xx = x + ox;
                    if (xx < 0) xx = 0; else if (xx >= w) xx = w - 1;
                    sum += src[(size_t)yy * w + xx];
                }
            }
            const int blur = sum / 13;
            const int gray = (blur * (100 - strength) + tint * strength + 50) / 100;
            px_set(r.x + x, r.y + y, (uint8_t)gray);
        }
    }
    heap_caps_free(src);
    fill((EpdRect){r.x + S(8), r.y + 1, w - S(16), 1}, 0xe0);
    fill((EpdRect){r.x + S(8), r.y + h - 2, w - S(16), 1}, 0x60);
    fill((EpdRect){r.x, r.y + S(6), 1, h - S(12)}, 0xa0);
    fill((EpdRect){r.x + w - 1, r.y + S(6), 1, h - S(12)}, 0xa0);
    const int cy = r.y + h - S(18);
    for (int cx = r.x + S(16); cx <= r.x + w - S(17); cx += w - S(32)) {
        epd_draw_circle(cx, cy, S(5), 0x70, s_fb);
        epd_draw_line(cx - S(2), cy, cx + S(2), cy, 0x60, s_fb);
    }
}

static void draw_frame(frame_t* f) {
    const tos_node_t* page = f->tree ? f->tree->root : NULL;
    s_backdrop = page && (page->flags & TOS_F_BACKDROP) && desk_ensure();
    if (s_backdrop) {
        // 背景铺满，状态栏和底栏留白条：它们照旧只用黑白，时间、电量还能 DU 单独刷。/ The background fills the screen
        // with white strips left for the status bar and the bottom bar: they stay black and white, so the clock and
        // battery can still refresh alone with DU.
        memcpy(s_fb, s_desk_fb, (size_t)s_w * (size_t)s_h / 2);
        if (!s_full) {
            fill(status_rect(), INK_WHITE);
            fill((EpdRect){0, s_h - bar_h(), s_w, bar_h()}, INK_WHITE);
        }
    } else {
        fill((EpdRect){0, 0, s_w, s_h}, INK_WHITE);
    }
    header_layout(page);
    if (!s_scroll) {
        if (s_full) {
            // 全屏页：没有状态栏、标题栏，返回和标题按钮也不响应。/ Full-screen page: no status bar or header, and the
            // back arrow and header buttons take no taps.
            s_back_r = (EpdRect){0};
            s_act_count = 0;
        } else {
            draw_status();
            draw_header(page);
        }
    }
    for (int i = 0; i < f->boxes.n; i++) {
        if (f->boxes.v[i].page != s_page) continue;
        if (s_scroll && (f->boxes.v[i].r.y + f->boxes.v[i].r.height <= body_top() ||
                         f->boxes.v[i].r.y >= body_bottom())) continue;
        draw_box(f, &f->boxes.v[i]);
    }
    if (s_scroll) {
        // 滚到上下边外的格子会盖到标题栏和底条，重画这两条。/ Boxes scrolled past the body edge overwrite the header and
        // bottom bar; draw those again.
        fill((EpdRect){0, 0, s_w, body_top()}, INK_WHITE);
        draw_status();
        draw_header(page);
        fill((EpdRect){0, body_bottom(), s_w, s_h - body_bottom()}, INK_WHITE);
    }
    if (!s_full) draw_pager(f);
    // 底栏按钮（全屏页的底栏自己画那道细线）。/ Dock buttons (a full-screen page's dock draws its own hairline).
    if (s_dock) {
        if (s_full) fill((EpdRect){0, dock_rect().y, s_w, 2}, INK_LINE);
        for (int i = 0; i < f->boxes.n; i++)
            if (f->boxes.v[i].page == DOCK_PAGE) draw_box(f, &f->boxes.v[i]);
    }
    for (int i = 0; i < f->boxes.n; i++)
        if (f->boxes.v[i].page == DIALOG_PAGE) draw_box(f, &f->boxes.v[i]);
    note_shown(f);
}

/* ---- 给键盘用的绘制工具 / Drawing helpers for the keyboard ---- */

int tui_S(int v) { return S(v); }
int tui_w(void) { return s_w; }
int tui_h(void) { return s_h; }
int tui_header_h(void) { return header_h(); }
uint8_t* tui_fb(void) { return s_fb; }
bool tui_backdrop(void) { return s_backdrop; }
// 预读下一页时临时画到备用缓冲区，画完换回来。/ Prefetching the next page draws into a spare buffer for a moment, then
// switches back.
uint8_t* tui_swap_fb(uint8_t* fb) {
    uint8_t* old = s_fb;
    s_fb = fb;
    return old;
}
void tui_fill(EpdRect r, uint8_t c) { fill(r, c); }
void tui_fill_round(EpdRect r, int rad, uint8_t c) { fill_round(r, rad, c); }
void tui_stroke_round(EpdRect r, int rad, int t, uint8_t c, uint8_t inside) { stroke_round(r, rad, t, c, inside); }
void tui_text(int x, int y_top, int px, const char* s, enum EpdFontFlags align, uint8_t fg, uint8_t bg, bool bw) {
    text_at(x, y_top, px, s, align, fg, bg, bw);
}
const char* tui_fit(const char* s, int px, int max_w, char* out, size_t cap) {
    const char* r = fit(s, px, max_w, out, cap);
    if (r != out) snprintf(out, cap, "%s", r);
    return out;
}
void tui_bold(bool on) { bold(on); }
void tui_chevron(int cx, int cy, int size, int dir, int t, uint8_t c) { chevron(cx, cy, size, dir, t, c); }
void tui_draw_status(void) { draw_status(); }
EpdRect tui_back_rect(void) { return (EpdRect){MARGIN - S(8), S(60), S(64), S(64)}; }

/* ---- 差异 / Diff ---- */

static uint32_t header_hash(const frame_t* f) {
    const tos_node_t* page = f->tree ? f->tree->root : NULL;
    uint32_t h = 2166136261u;
    h = mix_int(h, s_scale);
    if (!page) return h;
    h = mix_str(h, page->text);
    h = mix_int(h, page->flags);
    for (const tos_node_t* n = page->child; n; n = n->next)
        if (n->kind == TOS_ACTION) {
            h = mix_str(h, n->text);
            h = mix_str(h, n->value);
            h = mix_int(h, n->flags);
        }
    return h;
}

static EpdRect union_rect(EpdRect a, EpdRect b) {
    if (a.width <= 0 || a.height <= 0) return b;
    if (b.width <= 0 || b.height <= 0) return a;
    const int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    const int x1 = a.x + a.width > b.x + b.width ? a.x + a.width : b.x + b.width;
    const int y1 = a.y + a.height > b.y + b.height ? a.y + a.height : b.y + b.height;
    return (EpdRect){x0, y0, x1 - x0, y1 - y0};
}

static bool same_rect(EpdRect a, EpdRect b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

static bool found(const frame_t* f, int page, const box_t* b) {
    for (int i = 0; i < f->boxes.n; i++) {
        const box_t* o = &f->boxes.v[i];
        if (o->page == page && o->hash == b->hash && same_rect(o->r, b->r)) return true;
    }
    return false;
}

// 只要是变化区域里有灰度的格子，就不能 DU。/ Any changed box with gray content rules out DU.
typedef struct {
    EpdRect area;
    bool gray;
    bool progress;   // 变化里有进度条：用 GL16 差分（不整块重写）/ A progress block changed: use GL16 diff
    int count;
} dirty_t;

static void dirty_add(dirty_t* d, EpdRect r, bool bw) {
    d->area = union_rect(d->area, r);
    d->gray |= !bw;
    d->count++;
}

static EpdRect s_pending;   // 按下态擦掉后还没刷的区域 / Cleared pressed state not yet presented
static EpdRect s_toast;     // 屏上 ui.note 的提示，下次重画要刷掉 / The ui.note on screen, cleared on the next draw
// 键盘刚关、屏上可能还是键盘时为真：下一次提交整屏刷。/ True right after the keyboard closed while the screen may
// still show it: the next commit refreshes the whole screen.
static bool s_force_full;
static int s_read_x, s_read_y;   // 阅读页上按下的位置 / Where the reading page was pressed
static int s_updates_since_settle;

static tos_present_t full(tos_refresh_t mode) {
    return (tos_present_t){.mode = mode, .area = (EpdRect){0, 0, s_w, s_h}};
}

static tos_present_t plan(dirty_t d) {
    if (d.count == 0 || d.area.width <= 0) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    const long a = (long)d.area.width * d.area.height, screen = (long)s_w * s_h;
    if (!d.gray && a * 4 <= screen) return (tos_present_t){.mode = TOS_REFRESH_DU, .area = d.area};
    if (a * 10 >= screen * 6) return full(TOS_REFRESH_GL16);
    if (d.progress) return (tos_present_t){.mode = TOS_REFRESH_GL16, .area = d.area, .diff = true};
    return (tos_present_t){.mode = TOS_REFRESH_GL16, .area = d.area};
}

// 新旧两帧里同一位置的画布：只把变了的指令占的地方算进去。/ A canvas at the same place in both frames: only the
// area of the ops that changed counts.
static box_t* canvas_at(const frame_t* f, const box_t* b) {
    for (int i = 0; i < f->boxes.n; i++) {
        box_t* o = &f->boxes.v[i];
        if (o->role == BX_CANVAS && o->page == b->page && same_rect(o->r, b->r)) return o;
    }
    return NULL;
}

static tos_present_t diff(void) {
    dirty_t d = {0};
    // 画布里的变化先单独收着：只有画布变了、几处又隔得远时分开刷，不刷中间。/ Canvas changes are kept apart first:
    // when only the canvas changed and the spots are far apart, they are refreshed separately, not the space between.
    EpdRect areas[1 + TOS_PRESENT_MORE];
    int area_n = 0;
    for (int i = 0; i < s_cur.boxes.n; i++) s_cur.boxes.v[i].diffed = false;
    for (int i = 0; i < s_prev.boxes.n; i++) s_prev.boxes.v[i].diffed = false;
    for (int i = 0; i < s_cur.boxes.n; i++) {
        box_t* b = &s_cur.boxes.v[i];
        if (b->role != BX_CANVAS || !on_screen(b) || found(&s_prev, b->page, b)) continue;
        box_t* o = canvas_at(&s_prev, b);
        if (!o) continue;
        EpdRect cd[1 + TOS_PRESENT_MORE];
        const int n = tcanvas_dirty(o->node->canvas, o->node->value, b->node->canvas, b->node->value, b->r.width,
                                    b->r.height, cd, 1 + TOS_PRESENT_MORE);
        for (int k = 0; k < n && area_n < 1 + TOS_PRESENT_MORE; k++)
            areas[area_n++] = (EpdRect){b->r.x + cd[k].x, b->r.y + cd[k].y, cd[k].width, cd[k].height};
        // 处理过了：下面的整块比较跳过这一对。不能把新指纹改成旧的：改了以后旧指纹会一帧帧传下去，画面回到早先
        // 那样时就被当成没变、不刷。/ Handled: the whole-box comparison below skips the pair. The new hash must not be
        // set to the old one: the old hash would then pass from frame to frame, and returning to an earlier picture
        // would look unchanged and not refresh.
        b->diffed = o->diffed = true;
    }
    if (header_hash(&s_cur) != header_hash(&s_prev)) dirty_add(&d, (EpdRect){0, 0, s_w, header_h()}, false);
    for (int i = 0; i < s_cur.boxes.n; i++) {
        box_t* b = &s_cur.boxes.v[i];
        if (on_screen(b) && !b->diffed && !found(&s_prev, b->page, b)) {
            dirty_add(&d, b->r, b->bw);
            if (b->node && b->node->kind == TOS_PROGRESS) d.progress = true;
        }
    }
    for (int i = 0; i < s_prev.boxes.n; i++) {
        box_t* b = &s_prev.boxes.v[i];
        if (on_screen(b) && !b->diffed && !found(&s_cur, b->page, b)) dirty_add(&d, b->r, b->bw);
    }
    // 翻页键的灰不灰跟着页数和当前页走；有没有底栏变了，底部那条高度也变，整条都算。/ The page keys' gray follows the
    // page count and current page; when the dock comes or goes the bar changes height, so all of it counts.
    if (s_dock != s_bar_dock) {
        const int h = dock_h() > pager_h() ? dock_h() : pager_h();
        dirty_add(&d, (EpdRect){0, s_h - h, s_w, h}, false);
    } else if (s_cur.pages != s_prev.pages || s_page != s_bar_page) {
        dirty_add(&d, pager_rect(), false);
    }
    s_bar_dock = s_dock;
    s_bar_page = s_page;
    if (s_pending.width > 0) dirty_add(&d, s_pending, true);
    if (s_toast.width > 0) dirty_add(&d, s_toast, false);
    if (s_frame_dirty.width > 0) dirty_add(&d, s_frame_dirty, false);
    // 只有画布里几处变化：合起来比各自加起来大一倍以上就分开刷。/ Only a few canvas spots changed: present them
    // separately when their union is over twice their total.
    if (!d.count && area_n > 1) {
        long sum = 0;
        EpdRect u = {0};
        for (int k = 0; k < area_n; k++) {
            sum += (long)areas[k].width * areas[k].height;
            u = union_rect(u, areas[k]);
        }
        if ((long)u.width * u.height > sum * 2) {
            tos_present_t p = {.mode = TOS_REFRESH_GL16, .area = areas[0], .more_n = area_n - 1};
            for (int k = 1; k < area_n; k++) p.more[k - 1] = areas[k];
            return p;
        }
    }
    for (int k = 0; k < area_n; k++) dirty_add(&d, areas[k], false);
    return plan(d);
}

/* ---- 对外 / API ---- */

void tos_ui_init(uint8_t* fb, int width, int height) {
    s_fb = fb;
    s_w = width;
    s_h = height;
}

static const box_t* s_pressed;
static EpdRect s_pressed_mark;
static int s_pressed_kind;   // 0 无，1 格子，2 返回，3 上一页，4 下一页，5 标题按钮 / 0 none, 1 box, 2 back, 3 prev,
                             // 4 next, 5 action
static int s_pressed_action;

/* ---- 记住的页码 / Remembered pages ---- */

// 带名字的页面（tos_tree_keep_page）离开时记下停在第几页，回来时翻回去：列表点进帖子再返回不会跳回第一页。应用
// 重新打开时清空（tos_ui_forget_pages）。/ Named pages (tos_tree_keep_page) note the page they were left on and
// return to it: going back from a post to its list no longer jumps to the first page. Cleared when an app opens again
// (tos_ui_forget_pages).
#define KEEP_N 8

static struct {
    char key[64];
    int page;
    int scroll;
    uint32_t used;
} s_keep[KEEP_N];
static uint32_t s_keep_tick;

void tos_ui_forget_pages(void) {
    memset(s_keep, 0, sizeof(s_keep));
    // 换了应用：上一个应用的画布图集、frame 缓冲放掉。/ Another app: free the previous app's canvas sheet and frame
    // buffers.
    tcanvas_flush();
    tframe_flush();
}

static void keep_save(const char* key, int page, int scroll) {
    int slot = 0;
    for (int i = 0; i < KEEP_N; i++) {
        if (!strcmp(s_keep[i].key, key)) {
            slot = i;
            break;
        }
        if (s_keep[i].used < s_keep[slot].used) slot = i;
    }
    snprintf(s_keep[slot].key, sizeof(s_keep[slot].key), "%s", key);
    s_keep[slot].page = page;
    s_keep[slot].scroll = scroll;
    s_keep[slot].used = ++s_keep_tick;
}

static int keep_find(const char* key) {
    for (int i = 0; i < KEEP_N; i++)
        if (s_keep[i].key[0] && !strcmp(s_keep[i].key, key)) return s_keep[i].page;
    return -1;
}

static int keep_find_scroll(const char* key) {
    for (int i = 0; i < KEEP_N; i++)
        if (s_keep[i].key[0] && !strcmp(s_keep[i].key, key)) return s_keep[i].scroll;
    return -1;
}

// 正文第几块（页面的子节点里除去标题栏按钮、底栏、确认框，从 0 数），和应用传的 body 下标对得上。/ The nth body block
// (the page's children other than header actions, the dock and the dialog, from 0), matching the app's body index.
static bool is_body(const tos_node_t* n) { return n->kind != TOS_ACTION && n->kind != TOS_DOCK && n->kind != TOS_DIALOG; }
static const tos_node_t* body_node(const tos_tree_t* t, int index) {
    if (!t || !t->root || index < 0) return NULL;
    for (const tos_node_t* k = t->root->child; k; k = k->next)
        if (is_body(k) && index-- == 0) return k;
    return NULL;
}
static int body_index(const tos_tree_t* t, const tos_node_t* n) {
    int i = 0;
    if (!t || !t->root) return -1;
    for (const tos_node_t* k = t->root->child; k; k = k->next) {
        if (k == n) return is_body(k) ? i : -1;
        i += is_body(k);
    }
    return -1;
}

// 页面要求先翻到的那一页（opts.openAt），没有是 0。/ The page the page asks to open on (opts.openAt), else 0.
static int open_page(const frame_t* f) {
    const tos_node_t* n = f->tree ? body_node(f->tree, f->tree->open_at) : NULL;
    int page = -1;
    for (int i = 0; n && i < f->boxes.n; i++)
        if (f->boxes.v[i].node == n && f->boxes.v[i].page >= 0 && (page < 0 || f->boxes.v[i].page < page)) page = f->boxes.v[i].page;
    return page < 0 ? 0 : page;
}

// 毫秒时钟，只给日志里的排版、绘制耗时用。/ A millisecond clock, only for the layout and drawing times in the log.
static int64_t ui_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

tos_present_t tos_ui_commit(tos_tree_t* tree, tos_commit_t how) {
    const int64_t t0 = ui_ms();
    // 上一页的名字要在放掉它之前抄出来：frame_free 会把树一起放掉，之后读到的只是空指针，滚动位置就永远记不下来。
    // / Copy the outgoing page's name before it is freed: frame_free releases the tree too, so reading it afterwards only
    // yields NULL and the scroll offset would never be remembered.
    char out_key[64];
    // 正在离开的页是 s_cur（上一帧），不是 s_prev（diff 的基线，再前一帧）。原来抄 s_prev 的 keep，
    // 保存的键一直对不上 → 返回设置页找不回滚动位置。/ The page being left is s_cur (the last shown frame), not s_prev
    // (the diff baseline, two frames back). Copying s_prev's keep saved the wrong key, so returning never restored.
    snprintf(out_key, sizeof(out_key), "%s", (how != TOS_COMMIT_ENTER && s_cur.tree) ? s_cur.tree->keep : "");
    frame_free(&s_prev);
    s_prev = s_cur;
    memset(&s_cur, 0, sizeof(s_cur));
    s_cur.tree = tree;
    free(s_dot_save);   // 整页要重画，存的那块不用贴回 / The page is redrawn; no need to paste back
    s_dot_save = NULL;
    s_pressed = NULL;
    s_pressed_kind = 0;
    const int prev_scroll = s_scroll_y;
    const char* in_key = tree ? tree->keep : "";
    // 回到记过的滚动页时先恢复滚动位置，再排版，块才排到该在的地方；换到没记过的页从顶上开始，不继承上一页的偏移。
    // / Restore a remembered scroll offset before layout so the blocks land where they belong; a page with nothing
    // remembered starts at the top instead of inheriting the previous page's offset.
    if (in_key[0]) {
        if (strcmp(in_key, out_key)) {
            const int saved_scroll = keep_find_scroll(in_key);
            s_scroll_y = saved_scroll >= 0 ? saved_scroll : 0;
        }
    } else if (how != TOS_COMMIT_UPDATE) {
        s_scroll_y = 0;
    }
    layout(&s_cur);
    const int64_t t1 = ui_ms();
    for (int i = 0; i < s_cur.boxes.n; i++) s_cur.boxes.v[i].hash = box_hash(&s_cur.boxes.v[i]);
    if (out_key[0]) keep_save(out_key, s_page, prev_scroll);
    if (in_key[0]) {
        // 同一个带名字的页面接着画（刷新、看完阅读页回来）停在原处；换回来的翻到记下的那页。/ The same named page
        // drawn again (a refresh, back from the reader) stays put; one returned to goes to its remembered page.
        if (strcmp(in_key, out_key)) {
            s_page = keep_find(in_key);
            if (s_page < 0) s_page = open_page(&s_cur);
        }
    } else if (how != TOS_COMMIT_UPDATE) {
        s_page = open_page(&s_cur);
    }
    if (s_page < 0) s_page = 0;
    if (s_page >= s_cur.pages) s_page = s_cur.pages - 1;
    // 键盘开着：页面在下面换了，先不画，关键盘时整屏画。/ Keyboard open: the page underneath changed; it is drawn
    // when the keyboard closes.
    if (tkbd_active() || tread_active() || txfer_active()) {
        s_pending = (EpdRect){0};
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    // 挡着时贴过数据的 frame：这次画上，那块算变了。/ A frame that got data while covered: drawn now, so its area
    // counts as changed.
    for (int i = 0; i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        const tframe_t* t = b->role == BX_FRAME && b->node->frame ? tframe_find(b->node->frame->id) : NULL;
        if (t && t->stale && on_screen(b)) s_frame_dirty = union_rect(s_frame_dirty, b->r);
    }
    draw_frame(&s_cur);
    tos_present_t p;
    if (how == TOS_COMMIT_ENTER) p = full(TOS_REFRESH_GC16);
    else if (s_force_full) p = full(TOS_REFRESH_GL16);
    else if (how == TOS_COMMIT_NAV) p = full(TOS_REFRESH_GL16);
    else p = diff();
    if ((s_backdrop || s_shown_backdrop) && (s_backdrop != s_shown_backdrop || s_desk_gen != s_shown_gen) &&
        !(p.mode != TOS_REFRESH_NONE && p.area.width >= s_w && p.area.height >= s_h))
        p = full(TOS_REFRESH_GL16);
    s_shown_backdrop = s_backdrop;
    s_shown_gen = s_desk_gen;
    s_toast = (EpdRect){0};
    if (p.mode != TOS_REFRESH_NONE && p.area.width >= s_w && p.area.height >= s_h) {
        // 整屏刷：底部那条照现在的样子上屏。/ A whole-screen refresh: the bar goes up as it is now.
        s_bar_dock = s_dock;
        s_bar_page = s_page;
    }
    s_pending = (EpdRect){0};
    s_frame_dirty = (EpdRect){0};
    s_force_full = false;
    const int64_t t2 = ui_ms();
    ESP_LOGI(TAG, "commit %s: %d boxes, page %d/%d -> %s %dx%d+%d+%d (layout %d ms, draw %d ms)",
             how == TOS_COMMIT_ENTER ? "enter" : how == TOS_COMMIT_NAV ? "nav" : "update", s_cur.boxes.n, s_page + 1,
             s_cur.pages, p.mode == TOS_REFRESH_DU ? "DU" : p.mode == TOS_REFRESH_GL16 ? "GL16" :
             p.mode == TOS_REFRESH_GC16 ? "GC16" : "none", p.area.width, p.area.height, p.area.x, p.area.y,
             (int)(t1 - t0), (int)(t2 - t1));
    (void)s_updates_since_settle;
    return p;
}

tos_present_t tos_ui_redraw(tos_refresh_t mode) {
    if (tkbd_active()) tkbd_draw();
    else if (txfer_active()) txfer_draw();
    else if (tread_active()) tread_draw();
    else {
        draw_frame(&s_cur);
        s_bar_dock = s_dock;
        s_bar_page = s_page;
        s_shown_backdrop = s_backdrop;
        s_shown_gen = s_desk_gen;
    }
    s_pending = (EpdRect){0};
    s_toast = (EpdRect){0};
    return full(mode);
}

int tos_ui_page(void) { return s_page; }

bool tos_ui_page_top(int* block, int* offset) {
    const box_t* top = NULL;
    int idx = -1;
    for (int i = 0; i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        if (b->page != s_page || !b->node) continue;
        const int k = body_index(s_cur.tree, b->node);
        if (k < 0) continue;
        if (!top || b->r.y < top->r.y) {
            top = b;
            idx = k;
        }
    }
    if (!top) return false;
    *block = idx;
    *offset = 0;
    if (top->node->kind == TOS_TEXT && top->node->text) {
        const lines_t* L = text_lines(&s_cur, top->node);
        if (L && top->line0 > 0 && top->line0 < L->n) {
            // UTF-8 字节换成 JS 字符串的下标（UTF-16）。/ UTF-8 bytes to a JS string index (UTF-16).
            const unsigned char* p = (const unsigned char*)top->node->text;
            int units = 0;
            for (int j = 0; j < L->starts[top->line0]; j++)
                if ((p[j] & 0xC0) != 0x80) units += p[j] >= 0xF0 ? 2 : 1;
            *offset = units;
        }
    }
    return true;
}
int tos_ui_pages(void) { return s_cur.pages; }
int tos_ui_box_count(void) { return s_cur.boxes.n; }

bool tos_ui_find(int handler, int index, int* x, int* y) {
    const bool modal = has_dialog(&s_cur);
    for (int i = 0; i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        if (!tappable(b, modal) || b->node->on_tap != handler) continue;
        if (b->role == BX_TAB && b->index != index) continue;
        if (b->node->kind == TOS_TOGGLE && b->role == BX_BLOCK) continue;
        *x = b->r.x + b->r.width / 2;
        *y = b->r.y + b->r.height / 2;
        return true;
    }
    for (int i = 0; !modal && i < s_act_count; i++) {
        if (s_act_n[i]->on_tap != handler) continue;
        *x = s_act_r[i].x + s_act_r[i].width / 2;
        *y = s_act_r[i].y + s_act_r[i].height / 2;
        return true;
    }
    return false;
}

bool tos_ui_canvas_rect(int* x, int* y, int* w, int* h) {
    for (int i = 0; i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        if (b->role != BX_CANVAS || !on_screen(b)) continue;
        *x = b->r.x;
        *y = b->r.y;
        *w = b->r.width;
        *h = b->r.height;
        return true;
    }
    return false;
}

bool tos_ui_has_text(const char* needle) {
    for (int i = 0; needle && i < s_cur.boxes.n; i++) {
        const tos_node_t* n = s_cur.boxes.v[i].node;
        if (!n) continue;
        if (n->kind == TOS_CANVAS && tcanvas_has_text(n->canvas, needle)) return true;
        const char* const fields[] = {n->text, n->value, n->sub, n->meta, n->foot};
        for (int f = 0; f < 5; f++)
            if (fields[f] && strstr(fields[f], needle)) return true;
    }
    return false;
}

bool tos_ui_find_text(const char* text, int* x, int* y) {
    const bool modal = has_dialog(&s_cur);
    for (int i = 0; i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        if (!tappable(b, modal) || !b->node->on_tap) continue;
        const char* t = b->role == BX_TAB ? (b->index >= 0 && b->index < b->node->item_n ? b->node->items[b->index]
                                                                                          : "更多 ›")
                                          : b->node->text;
        // 帖子卡片也按作者找。/ Post cards are also found by author.
        const bool by_author = b->node->kind == TOS_POST && b->node->sub && !strcmp(b->node->sub, text);
        if (!by_author && (!t || strcmp(t, text))) continue;
        *x = b->r.x + b->r.width / 2;
        *y = b->r.y + b->r.height / 2;
        return true;
    }
    for (int i = 0; !modal && i < s_act_count; i++) {
        if (!s_act_n[i]->text || strcmp(s_act_n[i]->text, text)) continue;
        *x = s_act_r[i].x + s_act_r[i].width / 2;
        *y = s_act_r[i].y + s_act_r[i].height / 2;
        return true;
    }
    return false;
}

tos_present_t tos_ui_turn(int dir) {
    if (txfer_active()) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    if (tread_active()) {
        bool settle;
        if (tread_turn(dir, &settle) == TREAD_NONE) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
        tos_present_t p = full(settle ? TOS_REFRESH_GC16 : TOS_REFRESH_GL16);
        if (!settle) p.turn = dir > 0 ? 1 : -1;
        return p;
    }
    const int next = s_page + dir;
    if (tkbd_active() || next < 0 || next >= s_cur.pages) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    s_page = next;
    const int64_t t0 = ui_ms();
    draw_frame(&s_cur);
    const int draw_ms = (int)(ui_ms() - t0);
    s_bar_page = s_page;   // 下面整个正文区连底部那条一起刷 / The body below, bar included, is presented
    s_toast = (EpdRect){0};
    s_pending = (EpdRect){0};
    const EpdRect body = {0, header_h(), s_w, s_h - header_h()};
    ESP_LOGI(TAG, "turn to page %d/%d (draw %d ms)", s_page + 1, s_cur.pages, draw_ms);
    return (tos_present_t){.mode = TOS_REFRESH_GL16, .area = body, .turn = dir > 0 ? 1 : -1};
}

bool tos_ui_scrollable(void) { return s_scroll && s_scroll_max > 0; }

// 起手点必须在正文里：题头、底栏、翻页键上开始的滑动不算滚动（照 mossread 的 scroll_gesture 视口判定）。
// The gesture must start in the body: one beginning on the header, the bar or the page keys is not a scroll
// (the viewport test of mossread's scroll_gesture).
bool tos_ui_scroll_start_ok(int y) { return s_scroll && y >= body_top() && y < body_bottom(); }

tos_present_t tos_ui_scroll_by(int dy) {
    if (!s_scroll || s_scroll_max <= 0) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    int y = s_scroll_y + dy;
    if (y < 0) y = 0;
    if (y > s_scroll_max) y = s_scroll_max;
    const int d = y - s_scroll_y;
    if (!d) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    s_scroll_y = y;
    for (int i = 0; i < s_cur.boxes.n; i++)
        if (s_cur.boxes.v[i].page == s_page) s_cur.boxes.v[i].r.y -= d;
    draw_frame(&s_cur);
    const EpdRect body = {0, body_top(), s_w, body_bottom() - body_top()};
    // 只驱动变化的像素，滚动多少次都不会黑一下；题头与底栏在区域外，稳定。
    // Drive changed pixels only, so any number of notches never wipes; header and bar sit outside the area.
    return (tos_present_t){.mode = TOS_REFRESH_GL16, .area = body, .scroll = true};
}

static bool hit(EpdRect r, int x, int y) {
    return r.width > 0 && x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

// 按下态：行类积木在左边页边距里画一条竖杠，其余在外圈画一道描边；都落在白底上。
// Pressed state: rows get a bar in the left margin, everything else an outline just outside; both sit on white.
static EpdRect press_mark(EpdRect r, bool bar) {
    if (bar) return (EpdRect){MARGIN - S(20), r.y + S(10), S(8), r.height - S(20)};
    const int g = S(6);
    return (EpdRect){r.x - g, r.y - g, r.width + 2 * g, r.height + 2 * g};
}

static void draw_mark(EpdRect m, bool bar, bool on) {
    if (bar) {
        fill(m, on ? INK_BLACK : INK_WHITE);
        return;
    }
    const int t = S(3);
    const uint8_t c = on ? INK_BLACK : INK_WHITE;
    fill((EpdRect){m.x, m.y, m.width, t}, c);
    fill((EpdRect){m.x, m.y + m.height - t, m.width, t}, c);
    fill((EpdRect){m.x, m.y, t, m.height}, c);
    fill((EpdRect){m.x + m.width - t, m.y, t, m.height}, c);
}

static bool s_mark_bar;

// 按下态网点（B 方案）：按下的那块先原样存起来，浅色点按 2×2 铺一个黑点（远看浅灰），深底按钮反过来铺白点；
// 松手原样贴回。只用黑白两色，按下一次 DU；松手时网点底下是白的用 DU，有灰底（浅灰图标块）用灰阶刷。存取直接按帧缓冲的排布（竖屏倒装），其他排布退回描边。
// Pressed-state dots (option B): save the pressed area as is, put one black dot per 2x2 on light pixels (light gray
// from a distance), white dots on dark buttons instead, and paste the area back on release. Black and white only, so
// the press takes one DU; the release takes DU over white and a gray refresh where dots sat on gray (light icon
// tiles). Pixels are read straight from the framebuffer layout (inverted portrait); other layouts fall back to the
// outline.

static uint8_t* fb_nibble(int x, int y, bool* hi) {
    const int px = y, py = s_w - 1 - x;
    *hi = px & 1;
    return &s_fb[(size_t)py * (size_t)(s_h / 2) + (size_t)(px / 2)];
}

static bool dots_on(EpdRect r, int rad, bool dark) {
    if (epd_get_rotation() != EPD_ROT_INVERTED_PORTRAIT || epd_height() != s_w || epd_width() != s_h) return false;
    if (r.x < 0) { r.width += r.x; r.x = 0; }
    if (r.y < 0) { r.height += r.y; r.y = 0; }
    if (r.x + r.width > s_w) r.width = s_w - r.x;
    if (r.y + r.height > s_h) r.height = s_h - r.y;
    if (r.width <= 0 || r.height <= 0) return false;
    free(s_dot_save);
    s_dot_save = malloc((size_t)r.width * (size_t)r.height);
    if (!s_dot_save) return false;
    if (rad * 2 > r.height) rad = r.height / 2;
    s_dot_r = r;
    s_dot_gray = false;
    for (int dy = 0; dy < r.height; dy++) {
        const int y = r.y + dy, in = corner_inset(dy, r.height, rad);
        for (int dx = 0; dx < r.width; dx++) {
            const int x = r.x + dx;
            bool hi;
            uint8_t* b = fb_nibble(x, y, &hi);
            const uint8_t v = hi ? (uint8_t)(*b >> 4) : (uint8_t)(*b & 0x0F);
            s_dot_save[(size_t)dy * (size_t)r.width + (size_t)dx] = v;
            if (dx < in || dx >= r.width - in || (x | y) & 1) continue;
            uint8_t nv;
            if (!dark && v >= 0xC) nv = 0x0;
            else if (dark && v <= 0x3) nv = 0xF;
            else continue;
            if (v != 0x0 && v != 0xF) s_dot_gray = true;
            *b = hi ? (uint8_t)((*b & 0x0F) | (nv << 4)) : (uint8_t)((*b & 0xF0) | nv);
        }
    }
    return true;
}

static void dots_off(void) {
    if (!s_dot_save) return;
    const EpdRect r = s_dot_r;
    for (int dy = 0; dy < r.height; dy++)
        for (int dx = 0; dx < r.width; dx++) {
            bool hi;
            uint8_t* b = fb_nibble(r.x + dx, r.y + dy, &hi);
            const uint8_t v = s_dot_save[(size_t)dy * (size_t)r.width + (size_t)dx];
            *b = hi ? (uint8_t)((*b & 0x0F) | (v << 4)) : (uint8_t)((*b & 0xF0) | v);
        }
    free(s_dot_save);
    s_dot_save = NULL;
}

// frame 的按下反馈：存下这块，1 反色成黑白、2 画一圈黑框；松手照样贴回。/ Frame press feedback: save the area, then
// 1 inverts it to black and white, 2 draws a black outline; the release pastes it back.
static bool frame_mark_on(EpdRect r, int mode) {
    if (!dots_on(r, 0, false)) return false;
    // dots_on 已经铺了网点：先贴回原样再按 frame 的方式改。/ dots_on has laid its dots: paste the original back first,
    // then change it the frame's way.
    const EpdRect d = s_dot_r;
    for (int dy = 0; dy < d.height; dy++)
        for (int dx = 0; dx < d.width; dx++) {
            const uint8_t v = s_dot_save[(size_t)dy * (size_t)d.width + (size_t)dx];
            const bool edge = dx < S(3) || dy < S(3) || dx >= d.width - S(3) || dy >= d.height - S(3);
            uint8_t nv = v;
            if (mode == 1) nv = v >= 8 ? 0 : 15;
            else if (edge) nv = 0;
            bool hi;
            uint8_t* b = fb_nibble(d.x + dx, d.y + dy, &hi);
            *b = hi ? (uint8_t)((*b & 0x0F) | (nv << 4)) : (uint8_t)((*b & 0xF0) | nv);
        }
    return true;
}

// 按下的那块和它的圆角：行整行（让开分隔线）、按钮是胶囊、底栏在胶囊里面，其余圆角方块。/ The pressed shape and
// its corners: a whole row (clear of the divider), a pill for buttons, inside the capsule on the dock, a rounded
// box otherwise.
static EpdRect dots_shape(EpdRect t, int* rad, bool* dark) {
    *rad = S(16);
    *dark = false;
    if (!s_pressed) return t;
    const tos_node_t* n = s_pressed->node;
    if (s_pressed->role == BX_DOCK) {
        *rad = S(24);
        return (EpdRect){t.x + S(4), t.y, t.width - S(8), t.height};
    }
    if (n->kind == TOS_ROW) return (EpdRect){t.x, t.y + S(3), t.width, t.height - S(6)};
    if (n->kind == TOS_BUTTON) {
        const EpdRect in = {t.x, t.y + S(6), t.width, t.height - S(12)};
        *rad = in.height / 2;
        *dark = (n->flags & TOS_F_PRIMARY) && !(n->flags & TOS_F_DISABLED);
        return in;
    }
    return t;
}

tos_present_t tos_ui_press(int x, int y) {
    s_pressed = NULL;
    s_pressed_kind = 0;
    s_force_full = false;
    if (txfer_active()) {
        s_read_x = x;
        s_read_y = y;
        s_pressed_kind = 8;
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    if (tread_active()) {
        s_read_x = x;
        s_read_y = y;
        s_pressed_kind = 7;
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    if (tkbd_active()) {
        const EpdRect m = tkbd_press(x, y);
        s_pressed_kind = 6;
        return (tos_present_t){.mode = m.width > 0 ? TOS_REFRESH_DU : TOS_REFRESH_NONE, .area = m};
    }
    EpdRect target = {0};
    bool bar = false;
    // 有确认框时只有它的按钮能点。/ With a dialog up, only its buttons take taps.
    const bool modal = has_dialog(&s_cur);
    if (modal) goto boxes;
    if (hit(s_back_r, x, y)) {
        s_pressed_kind = 2;
        target = s_back_r;
    }
    for (int i = 0; !s_pressed_kind && i < s_act_count; i++) {
        if (hit(s_act_r[i], x, y) && s_act_n[i]->on_tap && !(s_act_n[i]->flags & TOS_F_DISABLED)) {
            s_pressed_kind = 5;
            s_pressed_action = i;
            target = s_act_r[i];
        }
    }
    if (!s_pressed_kind && s_cur.pages > 1) {
        if (hit(pager_prev(), x, y) && s_page > 0) {
            s_pressed_kind = 3;
            target = pager_prev();
        } else if (hit(pager_next(), x, y) && s_page + 1 < s_cur.pages) {
            s_pressed_kind = 4;
            target = pager_next();
        }
    }
boxes:
    for (int i = 0; !s_pressed_kind && i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        if (!tappable(b, modal) || !b->node->on_tap || (b->node->flags & TOS_F_DISABLED) || !hit(b->r, x, y)) continue;
        // 点开关行的文字也算点开关（照安卓设置），按下的反馈画在开关上。/ Tapping a switch row's text counts as
        // tapping the switch (as Android settings), with the press feedback on the switch.
        if (b->node->kind == TOS_TOGGLE && b->role == BX_BLOCK) {
            if (i + 1 >= s_cur.boxes.n || s_cur.boxes.v[i + 1].node != b->node) continue;
            b = &s_cur.boxes.v[i + 1];
        }
        s_pressed = b;
        s_pressed_kind = 1;
        target = b->r;
        bar = b->node->kind == TOS_ROW;
        if (b->role == BX_CANVAS) {
            s_read_x = x - b->r.x;
            s_read_y = y - b->r.y;
        }
    }
    // 页面开了点左右翻页：正文区里没点到能点的东西时，左边三分之一上一页、右边三分之一下一页（中间不翻）。/ A page
    // with tap turning: a tap in the body that hits nothing tappable turns back in the left third and on in the right
    // third (the middle does nothing).
    if (!s_pressed_kind && !modal && s_cur.tree && s_cur.tree->tap_turn && s_cur.pages > 1 && y >= body_top() && y < body_bottom()) {
        if (x < s_w / 3 && s_page > 0) s_pressed_kind = 3;
        else if (x >= s_w - s_w / 3 && s_page + 1 < s_cur.pages) s_pressed_kind = 4;
    }
    // 整页滚动的空白处（没点到任何积木）：点一下回到最顶部。/ Blank part of a scrolling page (no block hit): tap to go
    // back to the top.
    if (!s_pressed_kind && !modal && s_scroll && s_scroll_y > 0) {
        s_pressed_kind = 9;
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    if (!s_pressed_kind) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    s_mark_gray = false;
    s_frame_long = false;
    // 整页滚动的页面按在格子上只记下“可能点了这一格”，不画按下态：手指落下多是滚动的起点，
    // 滚动的时候不该把指尖下面那块选中。真是轻点，松手时照样执行。
    // On a scrolling page a press on a box only records the possible tap and paints no pressed state:
    // the finger usually lands to start a scroll, and a scroll must not select the spot under it.
    if (s_scroll && s_pressed_kind == 1) {
        s_pressed_mark = (EpdRect){0};
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    if (s_pressed && s_pressed->role == BX_FRAME) {
        // frame：记下逻辑坐标；按下点周围一小块按设置反色或画框（只用黑白，DU 刷）。/ Frame: note the logical
        // position; a small square around the touch is inverted or outlined as set (black and white only, DU).
        const tos_frame_t* f = s_pressed->node->frame;
        const EpdRect r = s_pressed->r;
        const int sc = f && f->scale >= 1 ? f->scale : 1;
        s_read_x = (x - r.x) / sc;
        s_read_y = (y - r.y) / sc;
        s_pressed_mark = (EpdRect){0};
        if (!f || !f->feedback) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
        const int half = S(32);
        EpdRect m = {x - half, y - half, 2 * half, 2 * half};
        if (m.x < r.x) m.x = r.x;
        if (m.y < r.y) m.y = r.y;
        if (m.x + m.width > r.x + r.width) m.x = r.x + r.width - m.width;
        if (m.y + m.height > r.y + r.height) m.y = r.y + r.height - m.height;
        if (!frame_mark_on(m, f->feedback)) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
        s_mark_gray = true;
        s_pressed_mark = s_dot_r;
        return (tos_present_t){.mode = TOS_REFRESH_DU, .area = s_pressed_mark};
    }
    // 开关、分段、勾选行点下去马上就会变样，不另刷按下态，省掉一次刷新；翻页箭头也一样，松手整页就换了，按下态那次
    // DU（两百多毫秒）只会让翻页更慢。/ Switches, segments and check rows change look right away, so skip the separate
    // pressed-state refresh; the pager arrows too: the whole page changes on release, and the pressed DU (over 200 ms)
    // would only delay the turn.
    if (s_pressed_kind == 3 || s_pressed_kind == 4 || (s_pressed && (s_pressed->role == BX_SWITCH || s_pressed->role == BX_TAB || s_pressed->role == BX_CANVAS
                      || (s_pressed->node->kind == TOS_ROW && (s_pressed->node->flags & TOS_F_CHECK))))) {
        s_pressed_mark = (EpdRect){0};
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    s_mark_bar = bar;
    int rad;
    bool dark;
    const EpdRect shape = dots_shape(target, &rad, &dark);
    if (dots_on(shape, rad, dark)) {
        s_pressed_mark = s_dot_r;
        s_mark_gray = s_dot_gray;
        return (tos_present_t){.mode = TOS_REFRESH_DU, .area = s_pressed_mark};
    }
    s_pressed_mark = press_mark(target, bar);
    draw_mark(s_pressed_mark, bar, true);
    return (tos_present_t){.mode = TOS_REFRESH_DU, .area = s_pressed_mark};
}

/* ---- 阅读页 / Reading page ---- */

static tos_read_pos_t s_read_pos;

static void read_remember(void) {
    if (!tread_active()) return;
    size_t ch, off;
    int pct, px;
    tread_position(&ch, &off, &pct, &px);
    s_read_pos = (tos_read_pos_t){.chapter = (int)ch, .offset = (int)off, .pct = pct, .px = px, .action = tread_action()};
}

// 关阅读页前记位置：目录还在后台扫就等它换上，存下的位置才对得上真目录。/ Note the position before closing the
// reader: with the index still scanning, wait for it so the saved position matches the real index.
static void read_remember_final(void) {
    if (!tread_active()) return;
    tread_settle_index();
    read_remember();
}

void tos_ui_read_comic(bool rtl, bool has_prev, bool has_next) { tread_set_comic(rtl, has_prev, has_next); }

void tos_ui_read_set_gestures(const int* slots) { tread_set_gestures(slots); }
void tos_ui_read_set_keys(const int* slots) { tread_set_keys(slots); }
void tos_ui_read_set_full_pages(int pages) { tread_set_full_pages(pages); }
void tos_ui_read_set_power_turn(bool on) { tread_set_power_turn(on); }
bool tos_ui_read_power_turn(void) { return tread_power_turn(); }

static tos_present_t read_action_result(tread_result_t r, bool* handled, bool* home) {
    if (r == TREAD_NONE) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    if (handled) *handled = true;
    if (r == TREAD_EXIT) {
        if (home) *home = true;
        read_remember_final();
        tread_close();
        draw_frame(&s_cur);
        s_pending = (EpdRect){0};
        s_force_full = true;
        return full(TOS_REFRESH_GL16);
    }
    return full(r == TREAD_SETTLE ? TOS_REFRESH_GC16 : TOS_REFRESH_GL16);
}

tos_present_t tos_ui_read_gesture(int slot, bool* handled, bool* home) {
    if (handled) *handled = false;
    if (home) *home = false;
    if (!tread_active()) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    const tread_result_t r = tread_gesture(slot);
    return read_action_result(r, handled, home);
}

tos_present_t tos_ui_read_action(int action, bool* handled, bool* home) {
    if (handled) *handled = false;
    if (home) *home = false;
    if (!tread_active()) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    const tread_result_t r = tread_do(action);
    return read_action_result(r, handled, home);
}

tos_present_t tos_ui_read_open(const char* path, int chapter, int offset, int px, const char* save_dir) {
    // 看书看图用不上列表缩略图：先放掉，给整屏解码腾出连续 PSRAM。/ Reading has no use for list thumbnails: free them
    // first so full-screen decoding has contiguous PSRAM.
    ticon_flush_thumbs();
    s_pressed = NULL;
    s_pressed_kind = 0;
    if (!tread_open(path, chapter > 0 ? (size_t)chapter : 0, offset > 0 ? (size_t)offset : 0, px, save_dir)) {
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    read_remember();
    tread_draw();
    return full(TOS_REFRESH_GC16);
}

bool tos_ui_read_active(void) { return tread_active(); }
bool tos_ui_read_prefetch(void) { return tread_active() && tread_prefetch(); }

tos_present_t tos_ui_xfer_show(const tos_xfer_view_t* v) {
    s_pressed = NULL;
    s_pressed_kind = 0;
    switch (txfer_show(v)) {
    case TXFER_ALL: return full(TOS_REFRESH_GL16);
    case TXFER_STATUS: return (tos_present_t){.mode = TOS_REFRESH_DU, .area = txfer_status_rect()};
    default: return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
}

tos_present_t tos_ui_xfer_close(void) {
    if (!txfer_active()) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    txfer_close();
    if (tread_active()) tread_draw();
    else draw_frame(&s_cur);
    s_pending = (EpdRect){0};
    s_force_full = true;
    return full(TOS_REFRESH_GL16);
}

bool tos_ui_xfer_active(void) { return txfer_active(); }
tos_present_t tos_ui_read_hold(void) {
    if (!tread_active() || s_pressed_kind != 7) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    if (tread_hold() != TREAD_REDRAW) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    s_pressed_kind = 0;   // 这一按已经用掉，松手不再翻页 / This press is used; the release turns no page
    return full(TOS_REFRESH_GL16);
}
bool tos_ui_read_picture(char* out, size_t cap) { return tread_picture_path(out, cap); }

tos_present_t tos_ui_read_back(bool* done) {
    *done = false;
    if (!tread_active()) return (tos_present_t){0};
    if (tread_back() == TREAD_REDRAW) return full(TOS_REFRESH_GL16);
    read_remember_final();
    e0470_page_turn_release();
    tread_close();
    draw_frame(&s_cur);
    s_pending = (EpdRect){0};
    s_force_full = true;
    *done = true;
    return full(TOS_REFRESH_GL16);
}

void tos_ui_read_close(void) {
    if (!tread_active()) return;
    read_remember_final();
    e0470_page_turn_release();
    tread_close();
}
bool tos_ui_draw_picture(const char* path) { return path && path[0] && tread_draw_picture(path); }
bool tos_ui_draw_picture_mem(const uint8_t* data, size_t len) { return tread_draw_picture_mem(data, len); }
const char* tos_ui_read_error(void) { return tread_error(); }
tos_read_pos_t tos_ui_read_position(void) {
    read_remember();
    return s_read_pos;
}
bool tos_ui_read_take_report(void) {
    if (!tread_active() || !tread_take_report()) return false;
    read_remember();
    return true;
}

static tos_event_t read_release(bool inside, tos_present_t* out) {
    tos_event_t ev = {.handler = TOS_H_NONE};
    tos_present_t p = {.mode = TOS_REFRESH_NONE, .area = {0}};
    if (inside) {
        bool settle = false;
        const tread_result_t r = tread_tap(s_read_x, s_read_y, &settle);
        if (r == TREAD_REDRAW) {
            p = full(settle ? TOS_REFRESH_GC16 : TOS_REFRESH_GL16);
        } else if (r == TREAD_WALLPAPER) {
            p = full(TOS_REFRESH_GL16);
            ev.handler = TOS_H_READ_WALLPAPER;
        } else if (r == TREAD_DESKTOP) {
            p = full(TOS_REFRESH_GL16);
            ev.handler = TOS_H_READ_DESKTOP;
        } else if (r == TREAD_DELETED) {
            p = full(TOS_REFRESH_GL16);
            ev.handler = TOS_H_READ_DELETED;
        } else if (r == TREAD_EXIT) {
            read_remember_final();
            tread_close();
            draw_frame(&s_cur);
            s_pending = (EpdRect){0};
            s_force_full = true;
            p = full(TOS_REFRESH_GL16);
            ev.handler = TOS_H_READ_DONE;
        }
    }
    if (out) *out = p;
    return ev;
}

// 关掉键盘，把下面的页面整屏画回来。/ Close the keyboard and draw the page underneath back in full.
static tos_present_t kbd_close_redraw(void) {
    tkbd_close();
    draw_frame(&s_cur);
    s_pending = (EpdRect){0};
    s_force_full = true;
    return full(TOS_REFRESH_GL16);
}

static tos_event_t kbd_release(bool inside, tos_present_t* out) {
    tos_event_t ev = {.handler = TOS_H_NONE};
    EpdRect area;
    bool gray;
    const tkbd_result_t r = tkbd_release(inside, &area, &gray);
    tos_present_t p = {.mode = area.width > 0 ? (gray ? TOS_REFRESH_GL16 : TOS_REFRESH_DU) : TOS_REFRESH_NONE,
                       .area = area};
    if (r == TKBD_SUBMIT || r == TKBD_CANCEL) {
        p = kbd_close_redraw();
        ev.handler = r == TKBD_SUBMIT ? TOS_H_KBD : TOS_H_KBD_CANCEL;
    }
    if (out) *out = p;
    return ev;
}

bool tos_ui_kbd_active(void) { return tkbd_active(); }
const char* tos_ui_kbd_text(void) { return tkbd_text(); }
tos_present_t tos_ui_kbd_cancel(void) {
    if (!tkbd_active()) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    s_pressed_kind = 0;
    return kbd_close_redraw();
}

tos_present_t tos_ui_kbd_open(const char* title, const char* value, const char* placeholder, bool chinese) {
    const tkbd_open_t o = {.title = title, .value = value, .placeholder = placeholder, .chinese = chinese};
    s_pressed = NULL;
    s_pressed_kind = 0;
    tkbd_open(&o);
    tkbd_draw();
    return full(TOS_REFRESH_GL16);
}
bool tos_ui_kbd_key(int c, int* x, int* y) { return tkbd_active() && tkbd_find(c, x, y); }
const char* tos_ui_kbd_cand(int i) { return tkbd_active() ? tkbd_cand(i) : NULL; }
void tos_ui_kbd_reset(void) {
    if (tkbd_active()) tkbd_close();
    if (tread_active()) tread_close();
    s_pressed_kind = 0;
}

tos_event_t tos_ui_release(bool inside, tos_present_t* out) {
    tos_event_t ev = {.handler = TOS_H_NONE};
    if (out) *out = (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    if (!s_pressed_kind) return ev;
    if (s_pressed_kind == 6) {
        s_pressed_kind = 0;
        return kbd_release(inside, out);
    }
    if (s_pressed_kind == 7) {
        s_pressed_kind = 0;
        return read_release(inside, out);
    }
    if (s_pressed_kind == 8) {
        s_pressed_kind = 0;
        if (inside && txfer_hit_stop(s_read_x, s_read_y)) {
            if (out) *out = tos_ui_xfer_close();
            ev.handler = TOS_H_XFER_STOP;
        }
        return ev;
    }
    const bool marked = s_pressed_mark.width > 0;
    if (marked) {
        if (s_dot_save) dots_off();
        else draw_mark(s_pressed_mark, s_mark_bar, false);
        // frame 上的反馈底下是灰度画面，擦掉要用灰阶刷。/ Feedback on a frame sits over a gray picture, so clearing it
        // needs a gray refresh.
        if (s_mark_gray) s_frame_dirty = union_rect(s_frame_dirty, s_pressed_mark);
        else s_pending = union_rect(s_pending, s_pressed_mark);
    }
    const tos_present_t clear = {.mode = !marked ? TOS_REFRESH_NONE : s_mark_gray ? TOS_REFRESH_GL16 : TOS_REFRESH_DU,
                                 .area = s_pressed_mark};
    s_mark_gray = false;
    s_pressed_mark = (EpdRect){0};
    const int kind = s_pressed_kind;
    const box_t* b = s_pressed;
    s_pressed_kind = 0;
    s_pressed = NULL;
    if (!inside) {
        if (out) *out = clear;
        s_pending = (EpdRect){0};
        return ev;
    }
    switch (kind) {
    case 1:
        if (b->role == BX_TAB && b->index == CHIP_MORE) {
            // “更多 ›”：换下一批标签，重排这一页，不告诉应用。/ "更多 ›": the next batch of labels; relayout this page
            // without telling the app.
            bool fresh = false;
            chip_state_t* st = chip_state(b->node, &fresh);
            st->page = st->pages > 0 ? (st->page + 1) % st->pages : 0;
            relayout(&s_cur);
            draw_frame(&s_cur);
            s_pending = (EpdRect){0};
            if (out) *out = full(TOS_REFRESH_GL16);
            break;
        }
        ev.handler = b->node->on_tap;
        ev.index = b->role == BX_TAB ? b->index : 0;
        // 画布：带上按下时在画布上的位置。/ Canvas: carry where it was pressed on the canvas.
        if (b->role == BX_CANVAS) {
            ev.x = s_read_x;
            ev.y = s_read_y;
        }
        // frame：tap 带逻辑坐标；这一按已经给过 long、或者没开 tap 就不给。/ Frame: a tap carries logical
        // coordinates; none when this press already gave a long or tap is off.
        if (b->role == BX_FRAME) {
            const tos_frame_t* f = b->node->frame;
            ev.x = s_read_x;
            ev.y = s_read_y;
            ev.index = 0;
            if (s_frame_long || !f || !(f->gestures & TOS_FRAME_TAP)) ev.handler = TOS_H_NONE;
            s_frame_long = false;
        }
        if (out) *out = clear;
        // 输入框：直接打开键盘，并告诉应用一声好记下 onSubmit。/ Input: open the keyboard right away and tell the app
        // so it keeps the onSubmit.
        if (b->node->kind == TOS_INPUT) {
            const tkbd_open_t o = {.title = b->node->text, .value = b->node->value, .placeholder = b->node->sub,
                                   .chinese = !(b->node->flags & TOS_F_LATIN)};
            tkbd_open(&o);
            tkbd_draw();
            ev.index = TOS_EV_INPUT_OPEN;
            if (out) *out = full(TOS_REFRESH_GL16);
        }
        break;
    case 2:
        ev.handler = TOS_H_BACK;
        if (out) *out = clear;
        break;
    case 5:
        ev.handler = s_act_n[s_pressed_action]->on_tap;
        if (out) *out = clear;
        break;
    case 3:
    case 4: {
        ev.handler = TOS_H_PAGE;
        const tos_present_t t = tos_ui_turn(kind == 3 ? -1 : 1);
        if (out) *out = t;
        break;
    }
    case 9: {
        const tos_present_t t = tos_ui_scroll_by(-s_scroll_y);
        if (out) *out = t;
        break;
    }
    default: break;
    }
    return ev;
}

/* ---- frame 积木 / Frame block ---- */

void tui_px_set(int x, int y, uint8_t v) {
    if (x < 0 || y < 0 || x >= s_w || y >= s_h) return;
    if (epd_get_rotation() == EPD_ROT_INVERTED_PORTRAIT && epd_height() == s_w && epd_width() == s_h) {
        px_set(x, y, v);
        return;
    }
    epd_draw_pixel(x, y, (uint8_t)(v * 17), s_fb);
}

EpdRect tui_union(EpdRect a, EpdRect b) { return union_rect(a, b); }

static const box_t* frame_box(const char* id, int role) {
    for (int i = 0; id && i < s_cur.boxes.n; i++) {
        const box_t* b = &s_cur.boxes.v[i];
        if (b->role == role && b->node->frame && !strcmp(b->node->frame->id, id) && on_screen(b)) return b;
    }
    return NULL;
}

tos_present_t tos_ui_frame_apply(const tos_frame_t* f, const uint8_t* data, size_t len, tos_frame_result_t* out) {
    const tos_present_t none = {.mode = TOS_REFRESH_NONE, .area = {0}};
    memset(out, 0, sizeof(*out));
    tframe_t* t = tframe_ensure(f);
    if (!t) {
        out->err = TOS_FRAME_NO_MEMORY;
        return none;
    }
    tframe_apply_t a;
    out->err = tframe_apply(t, data, len, &a);
    out->seq = a.seq;
    out->chunks = a.chunks;
    out->keyframe = a.keyframe;
    out->idle = a.idle;
    if (out->err != TOS_FRAME_OK || !a.dirty.width) return none;
    const box_t* b = frame_box(f->id, BX_FRAME);
    // 被确认框、键盘、阅读页挡着，或者还没画上：只更新缓冲，下次整页画时补上。/ Covered by a dialog, the keyboard
    // or the reader, or not drawn yet: only the buffer changes; the next full draw brings it on screen.
    if (!s_fb || !b || has_dialog(&s_cur) || tkbd_active() || tread_active() || txfer_active()) {
        t->stale = true;
        return none;
    }
    // 关键帧整块 GC16；局部刷够 ghost_every 次也整块 GC16 一次清残影。/ A keyframe is a GC16 of the whole frame; so
    // is every ghost_every-th partial refresh, to clear ghosting.
    bool whole = a.mode == 3;
    if (!whole && f->ghost_every > 0 && ++t->partial >= f->ghost_every) whole = true;
    if (whole) t->partial = 0;
    const EpdRect lr = whole ? (EpdRect){0, 0, t->lw, t->lh} : a.dirty;
    tframe_blit(t, b->r, lr);
    const EpdRect area = {b->r.x + lr.x * t->scale, b->r.y + lr.y * t->scale, lr.width * t->scale, lr.height * t->scale};
    // 新画面盖掉了按下反馈：存的旧样子作废，松手不再贴回。/ The new picture covered the press feedback: the saved
    // original is void and the release pastes nothing back.
    if (s_mark_gray && s_dot_save) {
        heap_caps_free(s_dot_save);
        s_dot_save = NULL;
        s_pressed_mark = (EpdRect){0};
        s_mark_gray = false;
    }
    const box_t* m = frame_box(f->id, BX_FBUSY);
    if (m) draw_box(&s_cur, m);
    return (tos_present_t){.mode = whole ? TOS_REFRESH_GC16 : a.mode == 1 ? TOS_REFRESH_DU : TOS_REFRESH_GL16,
                           .area = area};
}

bool tos_ui_frame_pressed(void) { return s_pressed_kind == 1 && s_pressed && s_pressed->role == BX_FRAME; }

bool tos_ui_frame_hold(tos_event_t* ev, tos_present_t* out) {
    *out = (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    if (!tos_ui_frame_pressed() || s_frame_long) return false;
    const tos_frame_t* f = s_pressed->node->frame;
    if (!f || !(f->gestures & TOS_FRAME_LONG)) return false;
    s_frame_long = true;
    if (s_pressed_mark.width > 0) {
        if (s_dot_save) dots_off();
        *out = (tos_present_t){.mode = TOS_REFRESH_GL16, .area = s_pressed_mark};
        s_pressed_mark = (EpdRect){0};
        s_mark_gray = false;
    }
    *ev = (tos_event_t){.handler = s_pressed->node->on_tap, .index = 1, .x = s_read_x, .y = s_read_y};
    return ev->handler != TOS_H_NONE;
}

void tos_ui_frame_flush(void) { tframe_flush(); }

int tos_ui_screen_w(void) { return s_w; }
int tos_ui_screen_h(void) { return s_h; }

bool tos_ui_frame_pixels(const char* id, uint8_t* out, size_t cap, int* w, int* h) {
    const tframe_t* t = tframe_find(id);
    if (!t || (size_t)t->lw * (size_t)t->lh > cap) return false;
    for (int y = 0; y < t->lh; y++)
        for (int x = 0; x < t->lw; x++) out[(size_t)y * t->lw + x] = tframe_get(t, x, y);
    *w = t->lw;
    *h = t->lh;
    return true;
}

tos_present_t tos_ui_toast(const char* text) {
    if (!text || !text[0] || tkbd_active() || tread_active() || txfer_active()) {
        return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    }
    const tos_present_t p = tos_ui_note(text);
    if (p.mode != TOS_REFRESH_NONE) s_toast = s_toast.width > 0 ? union_rect(s_toast, p.area) : p.area;
    return p;
}

tos_present_t tos_ui_note(const char* text) {
    if (!s_fb || !text) return (tos_present_t){.mode = TOS_REFRESH_NONE, .area = {0}};
    const int px = S(28), w = ttf_text_width_px(px, text) + S(64), h = S(68);
    const EpdRect r = {(s_w - w) / 2, s_h - S(260), w, h};
    fill_round(r, h / 2, INK_BLACK);
    text_at(s_w / 2, r.y + (h - px) / 2 - S(2), px, text, EPD_DRAW_ALIGN_CENTER, INK_WHITE, INK_BLACK, true);
    return (tos_present_t){.mode = TOS_REFRESH_DU, .area = r};
}
