/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：渲染层内部共用的绘制工具，只给同一组件里的键盘（tos_kbd.c）用，不对外。
 *
 * English: Drawing helpers shared inside the renderer, for the keyboard (tos_kbd.c) in the same component only; not
 * public.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "epdiy.h"
#include "tos_ui.h"

#define TUI_BLACK 0x00
#define TUI_GRAY 0x77
#define TUI_LINE 0xAA
#define TUI_WHITE 0xFF
#define TUI_MARGIN 32

int tui_S(int v);
int tui_w(void);
int tui_h(void);
int tui_header_h(void);
uint8_t* tui_fb(void);
/// 正在画的页面铺了桌面背景（图块的白角不要盖上去）。/ The page being drawn has the desktop background (tiles leave
/// their white corners off).
bool tui_backdrop(void);
uint8_t* tui_swap_fb(uint8_t* fb);

/* ---- frame 积木（tos_frame.c）/ Frame block (tos_frame.c) ---- */

#define TFRAME_MAX 4

/// 一个 frame 的缓冲：逻辑尺寸的 4 位灰度，每行 (lw+1)/2 字节，高四位是左边的点。/ One frame's buffer: 4-bit gray at
/// the logical size, (lw+1)/2 bytes a row, the high nibble being the left dot.
typedef struct {
    char id[32];
    int lw, lh, scale;
    uint8_t* buf;
    uint32_t seq;
    bool has_seq;
    int partial;    ///< 上次 GC16 以后局部刷了几次 / Partial refreshes since the last GC16
    bool stale;     ///< 贴了但还没画上屏（被确认框、键盘挡着）/ Applied but not yet on screen (under a dialog or keyboard)
} tframe_t;

/// 一帧贴完：变了的逻辑矩形、刷新方式（1 DU，2 GL16，3 GC16）。/ One frame applied: the changed logical rectangle and
/// the refresh (1 DU, 2 GL16, 3 GC16).
typedef struct {
    EpdRect dirty;
    uint8_t mode;
    uint32_t seq;
    int chunks;
    bool keyframe, idle;
} tframe_apply_t;

tframe_t* tframe_find(const char* id);
tframe_t* tframe_ensure(const tos_frame_t* f);
void tframe_flush(void);
tos_frame_err_t tframe_apply(tframe_t* t, const uint8_t* data, size_t len, tframe_apply_t* out);
void tframe_blit(const tframe_t* t, EpdRect screen, EpdRect lr);
uint8_t tframe_get(const tframe_t* t, int x, int y);
/// 阅读页：后台目录扫完前等它、换上（存进度前用）。/ Reader: wait for the background index and swap it in (before
/// saving progress).
bool tread_settle_index(void);
/// 帧缓冲区里画一个点（屏幕坐标，出界不画）。/ Set one dot in the framebuffer (screen coordinates, clipped).
void tui_px_set(int x, int y, uint8_t v);
EpdRect tui_union(EpdRect a, EpdRect b);
void tui_fill(EpdRect r, uint8_t c);
void tui_fill_round(EpdRect r, int rad, uint8_t c);
void tui_stroke_round(EpdRect r, int rad, int t, uint8_t c, uint8_t inside);
void tui_text(int x, int y_top, int px, const char* s, enum EpdFontFlags align, uint8_t fg, uint8_t bg, bool bw);
const char* tui_fit(const char* s, int px, int max_w, char* out, size_t cap);
void tui_bold(bool on);
void tui_chevron(int cx, int cy, int size, int dir, int t, uint8_t c);
void tui_draw_status(void);
/// 返回箭头的位置（键盘页和普通页一样）。/ Where the back arrow sits (same on the keyboard page as on pages).
EpdRect tui_back_rect(void);

/// 图标（tos_icons.c）：圆形应用图块，左上角在 x0,y0、边长 size；icon 是内置图形名或图片路径（/ 开头），都不是就写
/// name 的第一个字。/ Icons (tos_icons.c): a round app tile at x0,y0 with side size; icon is a built-in pictogram name
/// or a picture path (starting with /), otherwise the first character of name is shown.
void ticon_tile(int x0, int y0, int size, const char* icon, const char* name);
/// 只画图形（底栏按钮），中心 cx,cy，边长 size，颜色 ink。/ The pictogram alone (dock buttons), centred at cx,cy.
void ticon_glyph(int cx, int cy, int size, const char* icon, uint8_t ink);
bool ticon_known(const char* name);
/// 网格格子里的图片缩略图（装进 r，居中），解不开返回 false。/ A picture thumbnail fitted into r and centred; false
/// when it cannot be decoded.
bool ticon_thumb(EpdRect r, const char* path);
/// 这张缩略图画出来过（在缓存里），不是灰块。/ This thumbnail has been drawn (it is in the cache), not a gray block.
bool ticon_thumb_shown(const char* path);
/// 列表行左边的图标（照 Treader 设置页）：内置图形画成浅灰圆底加黑色图形；应用自己的图标（字标、包里的图片）画成它的
/// 小圆图块。/ A list row's leading icon (as Treader's settings): built-in pictograms as a black glyph on a light gray
/// circle; an app's own icon (wordmark, packaged picture) as its small round tile.
void ticon_badge(int x0, int y0, int size, const char* icon);
/// 放掉内存里缓存的缩略图（解大图前、内存不够时）；需要时再从卡上读。/ Free the cached thumbnails (before decoding a
/// large picture, or when memory runs short); they are read from the card again when needed.
void ticon_flush_thumbs(void);
/// 测试用：缩略图解得多慢才存进卡上缓存（默认 50 毫秒）。/ For tests: how slow a thumbnail decode must be to go into
/// the card cache (50 ms by default).
void ticon_thumb_save_ms(int ms);

// 画布（tos_canvas.c）。/ Canvas (tos_canvas.c).
void tcanvas_draw(const tos_canvas_t* cv, const char* sheet, EpdRect r);
uint32_t tcanvas_hash(const tos_canvas_t* cv, const char* sheet);
EpdRect tcanvas_op_box(const tos_canvas_t* cv, const tos_canvas_op_t* op);
int tcanvas_dirty(const tos_canvas_t* old, const char* old_sheet, const tos_canvas_t* now, const char* now_sheet,
                  int width, int height, EpdRect* out, int max);
bool tcanvas_has_text(const tos_canvas_t* cv, const char* needle);
void tcanvas_flush(void);

/* ---- 键盘（tos_kbd.c）/ Keyboard (tos_kbd.c) ---- */

typedef struct {
    const char* title;
    const char* value;
    const char* placeholder;
    bool chinese;
} tkbd_open_t;

void tkbd_open(const tkbd_open_t* o);
bool tkbd_active(void);
void tkbd_close(void);
/// 画整个键盘页。/ Draw the whole keyboard page.
void tkbd_draw(void);
/// 按下：命中键就画按下框，返回要刷的区域（没命中 width 为 0）。/ Press: on a key, draw the pressed outline and
/// return the area to present (width 0 when nothing was hit).
EpdRect tkbd_press(int x, int y);

typedef enum { TKBD_NONE, TKBD_CHANGED, TKBD_RELAYOUT, TKBD_SUBMIT, TKBD_CANCEL } tkbd_result_t;
/// 抬起：处理按键并重画变了的部分；*area 是要刷的区域（宽为 0 表示不用刷），*gray 为真时要用 GL16。
/// / Release: handle the key and redraw what changed; *area is what to present (width 0 for nothing) and *gray asks
/// for GL16.
tkbd_result_t tkbd_release(bool inside, EpdRect* area, bool* gray);
const char* tkbd_text(void);
bool tkbd_find(int c, int* x, int* y);
// 测试用：第 i 个候选的文字，没有就 NULL。/ Tests: the text of candidate i, or NULL.
const char* tkbd_cand(int i);

/* ---- 传文件页（tos_xfer.c）/ Transfer page (tos_xfer.c) ---- */

typedef enum { TXFER_NONE, TXFER_STATUS, TXFER_ALL } txfer_change_t;
bool txfer_active(void);
void txfer_draw(void);
txfer_change_t txfer_show(const tos_xfer_view_t* v);
EpdRect txfer_status_rect(void);
bool txfer_hit_stop(int x, int y);
void txfer_close(void);

/* ---- 阅读页（tos_read.c）/ Reading page (tos_read.c) ---- */

typedef enum {
    TREAD_NONE,
    TREAD_REDRAW,
    TREAD_EXIT,
    TREAD_WALLPAPER,
    TREAD_DELETED,
    TREAD_DESKTOP,
    TREAD_SETTLE,   ///< 这一页重画了，并且要整屏 GC16（阅读手势的“手动全刷”）/ Redrawn, and wants a full GC16
} tread_result_t;
bool tread_open(const char* path, size_t chapter, size_t offset, int px, const char* save_dir);
/// 下一次打开漫画的选项：从右往左、应用有没有上一话 / 下一话。/ Options for the next comic opened: right to left and
/// whether the app has a previous / next episode.
void tread_set_comic(bool rtl, bool has_prev, bool has_next);
/// 退出时选的：-1 上一话、1 下一话、0 普通返回。/ What exit chose: -1 previous, 1 next, 0 plain back.
int tread_action(void);
/// 把一张 JPEG / PNG 文件铺满整屏画进 fb；解不开返回 false。/ Draw a JPEG / PNG file filling the screen into the fb;
/// false when it cannot be decoded.
bool tread_draw_picture(const char* path);
/// 同上，图在内存里（开机画面）。/ The same with the picture in memory (boot splash).
bool tread_draw_picture_mem(const uint8_t* data, size_t len);
bool tread_active(void);
/// 空闲时把下一页画进备用缓冲区，翻过去时直接用；做了事返回 true。/ When idle, draw the next page into a spare buffer
/// that a turn then uses directly; returns true when it did work.
bool tread_prefetch(void);
const char* tread_error(void);
void tread_close(void);
void tread_draw(void);
/// 现在的位置：章、章内字节偏移、全书百分比、字号。/ The position: chapter, byte offset in it, whole-book percent, size.
void tread_position(size_t* chapter, size_t* offset, int* pct, int* px);
/// 翻页；*settle 为真时该整屏 GC16。/ Turn a page; *settle asks for a full GC16.
tread_result_t tread_turn(int dir, bool* settle);
tread_result_t tread_tap(int x, int y, bool* settle);
/// 返回键：开着工具条、目录、菜单这些就先收起，已经在正文就退出。/ The Back key: close an open toolbar, contents or
/// menu first; from the text itself, exit.
tread_result_t tread_back(void);
/// 该给应用报进度了（换章或翻了几页）。/ Time to report progress to the app (a new chapter or a few turns).
bool tread_take_report(void);
/// 长按：pictures/ 里的图片弹出菜单（删除 / 设为壁纸）。/ Long press: a picture in pictures/ raises the menu (delete /
/// set as wallpaper).
tread_result_t tread_hold(void);
/// 当前图片的卡上路径（能设成壁纸时）。/ The current picture's card path (when it can become the wallpaper).
bool tread_picture_path(char* out, size_t cap);
/// 设置里的五个阅读手势（左滑、右滑、上滑、下滑、长按）；越界的值当默认。打开阅读页时用，之后改设置也生效。
/// / The five reader gestures from Settings (left, right, up, down, hold); out-of-range values count as the default.
/// Applied when the reading page opens and again whenever Settings changes.
void tread_set_gestures(const int* slots);
/// 阅读正文三键（左 / 中 / 右）的自定义动作，0 是内置行为；越界的值当默认。
/// / Custom actions for the three reader keys (left / middle / right); 0 is the built-in behaviour and
/// out-of-range values count as the default.
void tread_set_keys(const int* slots);
/// 做一个阅读动作（1–7，见 tos_read_gesture_t）；0 或不在正文时返回 TREAD_NONE。
/// / Do one reader action (1-7, see tos_read_gesture_t); TREAD_NONE for 0 or when the text is not showing.
tread_result_t tread_do(int action);
/// 阅读设置：自动全刷间隔（0 不强制、5/10/15/30 页）和电源键翻页开关。/ Reading settings: the auto full-refresh
/// interval (0 off, 5/10/15/30 pages) and the power-key page-turn switch.
void tread_set_full_pages(int pages);
void tread_set_power_turn(bool on);
/// 短按电源键现在该翻下一页吗（正文显示中且开了电源键翻页）。/ Should a short power press turn the next page now
/// (the text is showing and power-key page turn is on)?
bool tread_power_turn(void);
/// 按手势槽位做那个动作；槽位没配动作或不在正文时返回 TREAD_NONE。/ Do the action of one gesture slot; TREAD_NONE
/// when the slot has no action or the text is not showing.
tread_result_t tread_gesture(int slot);
