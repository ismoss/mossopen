/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：TreaderOS 渲染层。应用（P1 是 C 写的演示，之后是 JS）把当前页面描述成一棵积木树交给这里；
 * 这里负责排版、按显示大小放大、分页、画进帧缓冲、和上一帧比出变化区域、选刷新方式，以及触摸命中和按下态。
 *
 * English: TreaderOS rendering layer. An app (a C demo in P1, JS later) describes the current page as a block tree;
 * this layer lays it out, scales it to the display size, pages it, draws it into the framebuffer, diffs it against the
 * previous frame, picks the refresh mode, and handles touch hits and the pressed state.
 *
 * 冻结：不碰硬件、不刷屏，只返回“刷哪里、用什么方式”，由调用方推屏；应用不能直接选波形。
 * Frozen: no hardware access and no presenting; it only returns where and how to refresh and the caller presents.
 * Apps never pick a waveform directly.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "epdiy.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 积木种类（runtime 1，见设计文档 §7.2）。/ Block kinds (runtime 1, see the design document §7.2).
typedef enum {
    TOS_PAGE = 1,   ///< 页面：text 标题，子节点是 ACTION 和正文积木 / Page: text is the title; children are actions and body
    TOS_ACTION,     ///< 标题栏右侧的按钮 / Header button on the right
    TOS_SECTION,    ///< 分组标题（灰字）/ Group caption (gray)
    TOS_TABS,       ///< 分段选择：items、num 选中项 / Segmented choice: items, num is the selection
    TOS_ROW,        ///< 列表行：text、sub、value；meta 是左边的图标（有就照 Treader 设置页画），foot 是右边的小胶囊
                    ///< / List row: text, sub, value; meta is a leading icon (drawn like Treader's settings when set),
                    ///< foot a small capsule on the right
    TOS_TEXT,       ///< 正文段落，长了按页切 / Body text, split across pages when long
    TOS_BUTTON,     ///< 按钮 / Button
    TOS_TOGGLE,     ///< 开关行：text 标签，num 开关 / Switch row: text label, num on/off
    TOS_PROGRESS,   ///< 进度：text 标签，num 百分比 / Progress: text label, num percent
    TOS_INPUT,      ///< 输入框：value 内容，sub 占位 / Input: value content, sub placeholder
    TOS_GRID,       ///< 封面网格，子节点是 CELL / Cover grid; children are CELLs
    TOS_CELL,       ///< 网格单元：text 标题，sub 角标，value 图片的卡上路径 / Grid cell: text title, sub badge,
                    ///< value the picture's card path
    TOS_STACK,      ///< 横排：子节点等宽 / Horizontal stack: children share the width
    TOS_DIVIDER,    ///< 分隔线 / Divider
    TOS_SPACER,     ///< 空白：num 是高度（按 100% 计）/ Gap: num is the height at 100%
    TOS_DIALOG,     ///< 确认框：页面的子节点，text 标题，value 说明，子节点是 BUTTON；出现时只有它能点
                    ///< / Dialog: a page child with text as title, value as message and BUTTON children; while
                    ///< shown, only it takes taps
    TOS_QR,         ///< 二维码：value 是内容，num 是边长（按 100% 计）/ QR code: value is the content, num the side at 100%
    TOS_APPS,       ///< 桌面图标网格，子节点是 APP / Launcher icon grid; children are APPs
    TOS_APP,        ///< 图标：text 名字，value 图标（内置图形名或图片路径），sub 角标 / Icon: text name, value icon, sub badge
    TOS_DOCK,       ///< 底栏：页面的子节点，子节点是 BUTTON（value 图标），每页都在 / Dock: a page child with BUTTON
                    ///< children (value is the icon), on every page
    TOS_POST,       ///< 帖子卡片（照 Treader 的小红书、微博、X 列表）：sub 作者，meta 作者下的灰字，text 正文（num 行，0 是
                    ///< 放得下的全部），value 图片的卡上路径，foot 底边灰字 / Post card (after Treader's Xiaohongshu, Weibo
                    ///< and X lists): sub author, meta the gray line under it, text the body (num lines, 0 for all that
                    ///< fit), value the picture's card path, foot the gray bottom line
    TOS_CANVAS,     ///< 画布（runtime 2）：canvas 指向尺寸、图集和绘制指令，value 是图集的卡上路径，点按带画布坐标
                    ///< / Canvas (runtime 2): canvas points at the size, tile sheet and draw ops, value is the sheet's
                    ///< card path, and taps carry canvas coordinates
    TOS_FRAME,      ///< 远程画面（frame）：frame 指向尺寸和手势，画面数据另由 tos_ui_frame_apply 贴进它的缓冲
                    ///< / Remote frame: frame points at the size and gestures; picture data goes into its buffer
                    ///< separately through tos_ui_frame_apply
    TOS_TAROT,      ///< 今日塔罗横条（0.0.17 起）：和锁屏同一张牌；没抽过牌时不占地方 / Daily tarot strip (from 0.0.17):
                    ///< the lock screen's card; takes no room when no card has been drawn
    TOS_PROFILE,    ///< 设置页顶上的资料卡（照 mossread）：text 设备名，value 头像图片的卡上路径，点按进资料页
                    ///< / Profile card atop Settings (after mossread): text the device name, value the avatar picture's
                    ///< card path, a tap opens the profile page
} tos_kind_t;

#define TOS_F_BACK 0x01      ///< 页面：左上角返回 / Page: back arrow
#define TOS_F_CHECK 0x02     ///< 行：左边勾选框，num 为是否勾上 / Row: check box, num is checked
#define TOS_F_PRIMARY 0x04   ///< 按钮：实心 / Button: filled
#define TOS_F_DISABLED 0x08  ///< 变灰不响应 / Grayed and inert
#define TOS_F_CHEVRON 0x10   ///< 行：右边“›” / Row: trailing chevron
#define TOS_F_LATIN 0x20     ///< 输入框：只用英文键盘，不开拼音 / Input: English keyboard only, no pinyin
#define TOS_F_DOT 0x40       ///< 帖子：头像右上角黑点（没看过）/ Post: black dot on the avatar (unseen)
#define TOS_F_SIDE 0x80      ///< 帖子：图片在左边（小红书），不写在正文下面 / Post: picture on the left (Xiaohongshu),
                             ///< else below the text
#define TOS_F_NOAVATAR 0x100 ///< 帖子：不画头像（评论）/ Post: no avatar (comments)
#define TOS_F_HEADING 0x400 ///< 正文段落：当章名、小节名用，粗体、比正文大（固件 0.0.36 起）/ Text: a chapter or
                             ///< section heading, bold and larger than the body (firmware 0.0.36+)
#define TOS_F_FULL 0x200     ///< 页面：全屏，不画标题栏和状态栏，不留翻页条 / Page: full screen, no header, status bar or
                             ///< pager space
#define TOS_F_SCROLL 0x800   ///< 页面：整页滚动，不分页（固件 0.0.44 起）/ Page: scrolls as one page, not paged (firmware 0.0.44+)
#define TOS_F_LOCKED 0x1000  ///< 开关：画成灰的（现在开不了），点了照样交给 onChange，由应用说明原因（0.0.37 起）/ Toggle:
                             ///< drawn gray (cannot be turned on now) but taps still reach onChange so the app can explain
                             ///< (firmware 0.0.37+)
#define TOS_F_BACKDROP 0x2000 ///< 页面：铺桌面背景（只有桌面能用，0.0.37 起）/ Page: draw the desktop background (launcher
                             ///< only, firmware 0.0.37+)
#define TOS_F_CARD 0x4000     ///< 行：画成 mossread 的圆角选项卡（选中时浅灰底，不画勾选框）/ Row: a rounded option card
                             ///< as in mossread (light gray when selected, no checkbox)
#define TOS_F_GROUP 0x8000    ///< 行：并进 mossread 设置页那种整块圆角卡片，行高收紧、行间细线内缩 / Row: joins the one rounded
                             ///< card of a mossread settings group, with a tighter row and an inset divider

/// 平铺行：没有卡片、没有图标，只有左名字、右值、行下一道内缩细线（mossread 的 WiFi 这类子页就是这样）。
/// / A flat row: no card, no icon — just the name on the left, the value on the right and an inset hairline under it
/// (mossread's WiFi and other such sub-pages look like this).
#define TOS_F_FLAT 0x10000

/// 画布的一条绘制指令。/ One canvas draw op.
typedef enum {
    TOS_OP_TILE = 1,   ///< 贴图集里的一块（带透明）/ A tile from the sheet (with transparency)
    TOS_OP_FILL,       ///< 填充矩形 / Filled rectangle
    TOS_OP_STROKE,     ///< 矩形边框 / Rectangle outline
    TOS_OP_PATTERN,    ///< 图案填充（抖点、斜线），当半透明高亮 / Patterned fill (dots, hatching) as a see-through highlight
    TOS_OP_TEXT,       ///< 文字 / Text
} tos_op_kind_t;

typedef struct {
    uint8_t kind;      ///< tos_op_kind_t
    uint8_t gray;      ///< 灰度 0（黑）～15（白）/ Gray 0 (black) to 15 (white)
    uint8_t width;     ///< 边框粗细（像素）/ Outline width (px)
    uint8_t pattern;   ///< 图案：0 抖点，1 斜线 / Pattern: 0 dots, 1 hatching
    int16_t x, y;      ///< 画布像素坐标 / Canvas pixel position
    int16_t w, h;      ///< 矩形大小；图块和文字由渲染层算 / Rectangle size; worked out for tiles and text
    uint16_t tile;     ///< 图块号 / Tile number
    uint16_t size;     ///< 字号（像素）/ Font size (px)
    uint8_t radius;    ///< 矩形圆角半径（像素，0 直角；固件 0.0.35 起）/ Rectangle corner radius (px, 0 square; firmware 0.0.35+)
    const char* text;  ///< 文字（树里的字符串）/ Text (a string in the tree)
} tos_canvas_op_t;

/// 画布积木的内容。坐标都是屏幕像素，不跟显示大小缩放。/ A canvas block's content. Coordinates are screen pixels and do
/// not follow the display size.
typedef struct {
    int width, height;          ///< 画布大小，0 是占满（宽度最多正文宽，高度最多正文剩下的）/ Size; 0 fills (width up
                                ///< to the body width, height up to the body left)
    int cell;                   ///< 图集按 cell×cell 切块 / The sheet is cut into cell x cell tiles
    int scale;                  ///< 图块放大倍数（1～4，最近邻）/ Tile enlargement (1 to 4, nearest neighbour)
    int bg;                     ///< 背景灰度 0～15 / Background gray 0-15
    int op_n;
    const tos_canvas_op_t* ops;
} tos_canvas_t;

/// frame 的手势。/ Frame gestures.
#define TOS_FRAME_TAP 0x01
#define TOS_FRAME_LONG 0x02

/// frame 积木的设置。尺寸是屏幕像素，逻辑尺寸是它除以 scale。/ A frame block's settings. Sizes are screen pixels; the
/// logical size is that divided by scale.
typedef struct {
    const char* id;             ///< 跨多次 render 认同一个 frame / Identifies the frame across renders
    int width, height;          ///< 屏幕上的大小 / Size on screen
    int scale;                  ///< 整数放大 1～4 / Integer enlargement 1-4
    int bg;                     ///< 初始底色 0～15 / Initial background gray 0-15
    int gestures;               ///< TOS_FRAME_* 的组合 / TOS_FRAME_* bits
    int feedback;               ///< 按下时本地反馈：0 无，1 反色，2 框 / Local press feedback: 0 none, 1 invert, 2 box
    int ghost_every;            ///< 局部刷多少次后整块 GC16，0 是不做 / Partial refreshes before a GC16 of the frame;
                                ///< 0 never
    bool busy;                  ///< 角上画忙碌标记 / Busy mark in the corner
} tos_frame_t;

/// TFRM 的错误码（见 docs/APP_GUIDE.md 的 frame 一节）。/ TFRM error codes (see the frame section of
/// docs/APP_GUIDE.md).
typedef enum {
    TOS_FRAME_OK = 0,
    TOS_FRAME_SEQ_MISMATCH,
    TOS_FRAME_BAD_FORMAT,
    TOS_FRAME_SIZE_MISMATCH,
    TOS_FRAME_UNSUPPORTED,
    TOS_FRAME_NO_MEMORY,
    TOS_FRAME_NETWORK,
} tos_frame_err_t;

/// 一帧数据贴完的结果。/ The outcome of applying one frame of data.
typedef struct {
    tos_frame_err_t err;
    uint32_t seq;               ///< 贴完以后的序号 / Sequence number after applying
    int chunks;                 ///< 处理了几块 / Chunks applied
    bool keyframe, idle;        ///< 帧头的标记 / Header flags
} tos_frame_result_t;

typedef struct tos_node tos_node_t;
struct tos_node {
    tos_kind_t kind;
    const char* text;
    const char* sub;
    const char* value;
    const char* meta;           ///< POST 作者下的灰字 / POST gray line under the author
    const char* foot;           ///< POST 底边灰字 / POST gray bottom line
    const char* const* items;   ///< TABS 的选项 / TABS choices
    int item_n;
    int num;
    int flags;
    int on_tap;                 ///< 点按的处理编号，0 表示不响应 / Tap handler id, 0 for none
    const tos_canvas_t* canvas; ///< 画布的内容（只有 CANVAS 用）/ Canvas content (CANVAS only)
    const tos_frame_t* frame;   ///< frame 的设置（只有 FRAME 用）/ Frame settings (FRAME only)
    tos_node_t* child;
    tos_node_t* last;
    tos_node_t* next;
};

/// 一棵积木树，所有节点和字符串都在它自己的内存里，整棵一起释放。
/// / A block tree; every node and string lives in its own memory and is freed as a whole.
typedef struct tos_tree tos_tree_t;

tos_tree_t* tos_tree_new(void);
void tos_tree_free(tos_tree_t* tree);
/// 这个页面离开时记下停在第几页，下次画同名页面翻回去（key 空或 NULL 不记）。/ Remember which page this one is left
/// on and return to it the next time a page with the same key is drawn (empty or NULL key: not remembered).
void tos_tree_keep_page(tos_tree_t* tree, const char* key);
/// 页面自己的选项（固件 0.0.36 起）：tap_turn 点正文左边三分之一上一页、右边三分之一下一页；text_step 正文比系统
/// 正文字号大几档（TOS_TEXT_STEP_MIN..MAX，一档 4 像素）；text_lead 行距档位（0 默认 1.5 倍，1 紧凑、2 适中、3 宽松、
/// 4 很宽）。/ The page's own options (firmware 0.0.36+): tap_turn turns back on a tap in the left third of the body
/// and on in the right third; text_step is how many steps the body text sits above the system body size
/// (TOS_TEXT_STEP_MIN..MAX, 4 pixels a step); text_lead the line spacing level (0 the default 1.5 times, 1 tight,
/// 2 standard, 3 loose, 4 very loose).
#define TOS_TEXT_STEP_MIN (-3)
#define TOS_TEXT_STEP_MAX 12
#define TOS_TEXT_LEAD_MAX 4
void tos_tree_page_opts(tos_tree_t* tree, bool tap_turn, int text_step, int text_lead);
/// 页面：整页滚动（不分页）。滚动位置用 tos_ui_scroll_by 改，一次手势推一格（固件 0.0.44 起）。
/// / Page: scroll as one page (no paging). Change the offset with tos_ui_scroll_by; one gesture moves one notch
/// (firmware 0.0.44+).
void tos_tree_scroll(tos_tree_t* tree);
/// 页面第一次显示时（没有记下的页码）翻到正文第 block 块所在的页，前面的照样能往回翻（固件 0.0.36 起）。/ When the
/// page first shows (no remembered page), open on the page holding body block `block`; what is before stays reachable
/// by turning back (firmware 0.0.36+).
void tos_tree_open_at(tos_tree_t* tree, int block);
/// 当前页最上面是正文第几块、从这一块的第几个字（JS 字符串下标）开始；没有正文时返回 false。/ The body block at the
/// top of the current page and the character (JS string index) of it the page starts at; false with no body.
bool tos_ui_page_top(int* block, int* offset);
/// 清掉记下的页码（打开应用时）。/ Forget the remembered pages (when an app opens).
void tos_ui_forget_pages(void);
/// 新建节点；parent 为 NULL 时是根（页面）。text 会被复制。/ New node; NULL parent makes the root page. text is copied.
tos_node_t* tos_add(tos_tree_t* tree, tos_node_t* parent, tos_kind_t kind, const char* text);
/// 把字符串复制进树里。/ Copy a string into the tree.
const char* tos_str(tos_tree_t* tree, const char* s);
/// 在树里分配一块清零的内存（随树释放）。/ Allocate zeroed memory inside the tree (freed with it).
void* tos_alloc(tos_tree_t* tree, size_t n);

typedef enum {
    TOS_REFRESH_NONE = 0,
    TOS_REFRESH_DU,     ///< 只有黑白的小变化 / Small black-and-white change
    TOS_REFRESH_GL16,   ///< 内容变化 / Content change
    TOS_REFRESH_GC16,   ///< 定稿 / Settle
} tos_refresh_t;

/// 要推屏的区域和方式。/ Where and how to present.
#define TOS_PRESENT_MORE 3
typedef struct {
    tos_refresh_t mode;
    EpdRect area;
    /// 另外几块要用同一方式刷的地方（画布里隔得远的几处变化分开刷，不刷中间）；more_n 为 0 时只有 area。
    /// / Further areas to present the same way (far-apart changes on a canvas are refreshed separately, not the space
    /// between); with more_n 0 there is only area.
    EpdRect more[TOS_PRESENT_MORE];
    int more_n;
    /// 这是列表的翻页：桌面上 GL16 可以改用只分 8 级灰的快波形（板子有的话）。/ A list page turn: on the launcher
    /// GL16 may use the faster 8-gray waveform (when the board has one).
    bool gray8;
    /// 这是原生滚动的一格：用设置滚动波形（GL16 少末尾四相补白）。/ One scroll notch: use the settings-scroll
    /// waveform (GL16 without the four trailing whitening phases).
    bool scroll;
    /// GL16 局部只驱动变化的像素（OTA 进度这类反复变的小块不整块重写、不闪）。/ GL16 area that drives only the changed
    /// pixels (repeated small updates such as OTA progress do not rewrite the whole area and do not flash).
    bool diff;
    /// 非 0：阅读翻页动画方向（同 tos_ui_turn 的 dir）。/ Non-zero: reader page-turn animation direction (same as
    /// the dir argument of tos_ui_turn).
    signed char turn;
} tos_present_t;

typedef enum {
    TOS_COMMIT_ENTER,   ///< 打开应用：整屏 GC16 / App opened: full GC16
    TOS_COMMIT_NAV,     ///< 换了一页（进入子页、返回）：整屏 GL16 / New page (sub-page, back): full GL16
    TOS_COMMIT_UPDATE,  ///< 同一页的状态变化：只刷变化处 / State change on the same page: refresh the changes
} tos_commit_t;

/// 绑定帧缓冲和屏幕逻辑尺寸（旋转后）。/ Bind the framebuffer and the logical (rotated) screen size.
void tos_ui_init(uint8_t* fb, int width, int height);
/// 显示大小百分比，夹在 100～200。/ Display size percent, clamped to 100..200.
void tos_ui_set_scale(int pct);
int tos_ui_scale(void);
/// 文字深浅（照 Treader）：0 标准、1 深、2 更深。次要文字 #333 / #111 / #000，正文字重 500 / 600 / 700，粗体
/// 750 / 800 / 800。/ Text darkness (as Treader): 0 standard, 1 dark, 2 darker. Secondary text #333 / #111 / #000, body
/// weight 500 / 600 / 700, bold 750 / 800 / 800.
void tos_ui_set_text_depth(int level);
int tos_ui_text_depth(void);
/// 书内图片：默认显示；false 时书内的图片不参与排版和绘制 / In-book images: shown by default; false skips them in layout
/// and drawing.
void tos_ui_set_book_images(bool visible);
bool tos_ui_book_images(void);
/// 系统的正文字号（所有应用的正文段落，固件 0.0.36 起）：0 小、1 中（标准）、2 大、3 特大，一档 4 像素；按钮、标题不变
/// （那是显示大小管的）。/ The system body text size (body paragraphs in every app, firmware 0.0.36+): 0 small,
/// 1 standard, 2 large, 3 extra large, 4 pixels a step; buttons and titles stay (the display size handles those).
#define TOS_BODY_SIZE_N 4
#define TOS_BODY_SIZE_DEFAULT 1
void tos_ui_set_body_size(int level);
int tos_ui_body_size(void);

/// 交出新的一棵树（之后归渲染层管，旧树释放），排版、画进帧缓冲，返回要刷的区域。
/// / Hand over a new tree (owned from now on; the old one is freed), lay out, draw into the framebuffer and return
/// what to present.
tos_present_t tos_ui_commit(tos_tree_t* tree, tos_commit_t how);
/// 每页顶部的状态栏：左边时间（空串不显示），右边电量（-1 不显示）和联网标记。/ Status bar at the top of every
/// page: time on the left (empty to hide), battery on the right (-1 to hide) and a network mark.
typedef struct {
    int battery;        ///< 0..100，-1 没有 / 0..100, -1 for none
    bool charging;
    char clock[8];      ///< "HH:MM"，没对时就空 / "HH:MM", empty until the time is set
    char net[24];       ///< 旧字段，状态栏不再画网络名；保留是为了不让应用侧改字段布局 / Legacy field: the bar no longer
                        ///< draws the network name; kept so app-side struct layouts stay put
    char signature[64]; ///< 状态栏中间显示的文字，空是不显示 / Centred status-bar text, empty for none
    bool wifi_always;   ///< Wi-Fi 常开：关着不画信号条 / Wi-Fi always on: no signal bars when off
    int wifi_rssi;      ///< 信号 dBm，-127 没连 / RSSI, -127 when offline
} tos_status_t;
/// 更新状态栏；有变化就画进帧缓冲并返回要刷的那一条（DU）。/ Update the status bar; on a change it is drawn into the
/// framebuffer and the strip to present (DU) is returned.
tos_present_t tos_ui_set_status(const tos_status_t* status);
/// 把状态栏按给的状态画进帧缓冲，不管当前是哪页、也不刷屏（给存下的整页画面换上现在的时间和电量）。/ Paint the
/// status bar with the given state into the framebuffer whatever the page, without presenting (puts the current time
/// and battery on a saved full-page picture).
void tos_ui_paint_status(const tos_status_t* status);
/// 当前页开着对话框没有。/ Whether the current page has a dialog open.
bool tos_ui_has_dialog(void);

/// 整屏重画当前页（中键长按、唤醒后）。/ Redraw the whole current page (middle-key hold, after waking).
tos_present_t tos_ui_redraw(tos_refresh_t mode);

int tos_ui_page(void);
int tos_ui_pages(void);
/// 翻页：dir 为 -1 / +1；翻不动返回 NONE。/ Turn the page by -1 / +1; NONE when it cannot.
tos_present_t tos_ui_turn(int dir);
/// 当前页能不能整页滚动（TOS_F_SCROLL 且内容超过一屏）。/ Whether the current page scrolls (TOS_F_SCROLL and content
/// taller than the body).
bool tos_ui_scrollable(void);

/// 起手点能不能起滚：落在正文里才算，题头、底栏、翻页键上开始的手势不算（照 mossread 的视口判定）。
/// / Whether a gesture starting at y may scroll: only inside the body; one starting on the header, the bar or the page
/// keys does not (the viewport test from mossread).
bool tos_ui_scroll_start_ok(int y);
/// 滚动 dy 屏幕像素（正数往上推看后面的内容）；差分刷正文区，题头与底栏不动。一格约一屏的六分之一。
/// / Scroll by dy screen pixels (positive shows later content); a GL16 diff of the body, header and bar untouched.
/// One notch is about a sixth of a screen.
tos_present_t tos_ui_scroll_by(int dy);
/// 一格滚动的像素数：手势越过起滚阈值后按位移给 204~450，夹在这个范围内。/ Pixels in one notch: after the start
/// threshold the gesture's travel gives 204 to 450, clamped to this range.
#define TOS_SCROLL_NOTCH_MIN 204
#define TOS_SCROLL_NOTCH_MAX 450
/// 竖直位移超过这么多才起滚（横向或更短的手势仍算点按 / 翻页）。/ Vertical travel past this starts scrolling; shorter or
/// sideways gestures stay taps or page swipes.
#define TOS_SCROLL_START 108

/// 触摸结果。/ Touch result.
#define TOS_H_NONE 0
#define TOS_H_BACK (-1)   ///< 点了返回 / Back tapped
#define TOS_H_KBD_CANCEL (-4)   ///< 键盘取消了 / Keyboard cancelled
#define TOS_H_READ_DONE (-5)       ///< 阅读页退出了 / The reading page closed
#define TOS_H_READ_PROGRESS (-6)   ///< 阅读位置该报给应用了 / The reading position should reach the app
#define TOS_H_READ_WALLPAPER (-7)  ///< 看图时长按选了“设为壁纸”，路径用 tos_ui_read_picture 取 / A long press chose
                                   ///< "设为壁纸"; read the path with tos_ui_read_picture
#define TOS_H_XFER_STOP (-9)       ///< 传文件页点了“停止”（或“关闭”），页面已经关了 / "停止" (or "关闭") on the
                                   ///< transfer page; the page is already closed
#define TOS_H_READ_DESKTOP (-10)   ///< 看图时长按选了“设为桌面”（0.0.37 起），路径用 tos_ui_read_picture 取 / A long
                                   ///< press chose "设为桌面" (firmware 0.0.37+); read the path with tos_ui_read_picture
#define TOS_H_READ_DELETED (-8)    ///< 看图时长按删了一张，阅读页还开着 / A long press deleted a picture; the page
                                   ///< stays open
#define TOS_H_KBD (-3)    ///< 键盘按了确定，文字用 tos_ui_kbd_text 取 / Keyboard Go; read the text with tos_ui_kbd_text
/// 输入框的事件里 index 为它时，表示键盘刚为这个输入框打开。/ An input event with this index means the keyboard
/// just opened for it.
#define TOS_EV_INPUT_OPEN 1
#define TOS_H_PAGE (-2)   ///< 点了翻页（渲染层已经翻好，out 里是要刷的区域）/ Pager tapped (already turned)

typedef struct {
    int handler;   ///< on_tap 编号或 TOS_H_* / on_tap id or TOS_H_*
    int index;     ///< TABS 的分段、其他为 0 / TABS segment, otherwise 0
    int x, y;      ///< 画布上点的位置（画布坐标；frame 是逻辑坐标），其他为 0 / Where a canvas was tapped (canvas
                   ///< coordinates; logical ones for a frame), else 0
} tos_event_t;

/// 手指按下：命中可点的东西就画按下态，返回要立刻刷的区域（DU）。/ Finger down: on a hit, draw the pressed state
/// and return the area to present at once (DU).
tos_present_t tos_ui_press(int x, int y);
/// 手指抬起：inside 为 false（滑出）时取消。返回事件；out 是要刷的区域（取消按下态或翻页）。
/// 处理事件后应用通常会提交新树，按下态由那次提交一起擦掉。
/// / Finger up; inside false (slid off) cancels. Returns the event; out is what to present (cancelled press or page
/// turn). After handling, the app usually commits a new tree, which also clears the pressed state.
tos_event_t tos_ui_release(bool inside, tos_present_t* out);

/// 系统键盘：点输入框时渲染层自己打开，盖住整页；按确定发 TOS_H_KBD，返回箭头或 tos_ui_kbd_cancel 取消。
/// / System keyboard: the renderer opens it itself when an input is tapped, covering the page; Go sends TOS_H_KBD,
/// and the back arrow or tos_ui_kbd_cancel cancels.
bool tos_ui_kbd_active(void);
/// 键盘最后的文字（关了以后到下次打开之前都在）。/ The keyboard's last text (kept after closing until the next open).
const char* tos_ui_kbd_text(void);
/// 取消键盘、整屏画回页面（调用方自己通知应用）。/ Cancel the keyboard and draw the page back in full (the caller
/// tells the app).
tos_present_t tos_ui_kbd_cancel(void);
/// 不经输入框直接打开键盘（ui.keyboard 用）。/ Open the keyboard without an input (for ui.keyboard).
tos_present_t tos_ui_kbd_open(const char* title, const char* value, const char* placeholder, bool chinese);
/// 应用退出时：关掉键盘（放掉词库）和阅读页，不画。/ On app exit: close the keyboard (freeing the lexicon) and the
/// reading page without drawing.
void tos_ui_kbd_reset(void);
/// 测试用：键盘上某个键的中心。c 是字符本身，换行是确定，空格是空格，退格是删除，1～4 是第几个候选。
/// / Tests: a key's centre on the keyboard; c is the character itself, newline is Go, space is space, backspace is
/// delete and 1-4 are the candidates in order.
bool tos_ui_kbd_key(int c, int* x, int* y);
/// 测试用：第 i 个候选的文字（从 0 数），没有就 NULL。/ Tests: the text of candidate i (from 0), or NULL.
const char* tos_ui_kbd_cand(int i);

/// 阅读页（原生组件 reader，书本层在 tos_book）：整屏显示 TXT / EPUB，自己处理翻页、工具条、目录和字号。
/// 打开失败返回 NONE，原因用 tos_ui_read_error 取。退出时发 TOS_H_READ_DONE。
/// / The reading page (native component reader; the book layer is tos_book): shows TXT / EPUB full screen and handles
/// turning, the toolbar, contents and font size itself. NONE on a failed open, with the reason from
/// tos_ui_read_error. Closing sends TOS_H_READ_DONE.
typedef struct {
    int chapter;
    int offset;   ///< 章内 UTF-8 字节偏移 / UTF-8 byte offset in the chapter
    int pct;      ///< 全书百分比 / Whole-book percent
    int px;       ///< 字号 / Font size
    int action;   ///< 漫画退出时：-1 上一话、1 下一话、0 普通返回 / Comic exit: -1 previous, 1 next, 0 plain back
} tos_read_pos_t;
/// save_dir 非空时漫画工具条有“存图”，当前这张原样存进这个目录。也能打开单张 JPEG / PNG（一页）。
/// / With save_dir, the comic toolbar has "存图" storing the current image as it is in that folder. A single JPEG /
/// PNG opens as one page too.
tos_present_t tos_ui_read_open(const char* path, int chapter, int offset, int px, const char* save_dir);
/// 下一次 tos_ui_read_open 打开漫画时：从右往左翻、有没有上一话 / 下一话（有才亮“‹ 上一话”“下一话 ›”）。
/// / For the next comic opened with tos_ui_read_open: right-to-left turning and whether there are previous / next
/// episodes (which light "‹ 上一话" / "下一话 ›").
void tos_ui_read_comic(bool rtl, bool has_prev, bool has_next);
bool tos_ui_read_active(void);
/// 阅读页空闲时预读下一页（主循环没按着屏幕时调）；做了事返回 true。/ Prefetch the reader's next page while idle
/// (called by the main loop when no finger is down); returns true when it did work.
bool tos_ui_read_prefetch(void);
/// 主循环空闲时把解得慢的网格缩略图写一张进卡上缓存（TreaderOS/thumbs.pack，32 MB 封顶）；写了返回 true。
/// / While the main loop is idle, write one slow-to-decode grid thumbnail into the card cache (TreaderOS/thumbs.pack,
/// 32 MB at most); returns true when it wrote one.
bool tos_ui_thumbs_idle(void);
/// 返回键（照安卓）：先收起工具条、目录、菜单，在正文就退出阅读页、画回下面的页面；退出时返回值的 *done 为真，调用方
/// 再发 TOS_H_READ_DONE。/ The Back key (as Android): close the toolbar, contents or menu first; from the text, exit the
/// reading page and draw the page beneath; *done is set on exit and the caller then sends TOS_H_READ_DONE.
tos_present_t tos_ui_read_back(bool* done);
/// 直接关掉阅读页（按 Home）；位置用 tos_ui_read_position 取，调用方再发 TOS_H_READ_DONE。/ Close the reading page
/// directly (Home); the position stays readable with tos_ui_read_position and the caller sends TOS_H_READ_DONE.
void tos_ui_read_close(void);
/// 在当前画面下方画一个黑底白字的小提示（比如“正在打开…”），返回要刷的区域（DU）。/ Draw a small white-on-black
/// note near the bottom of the current screen (such as "正在打开…") and return the area to present (DU).
tos_present_t tos_ui_note(const char* text);
/// 应用的 ui.note：同样的小提示画在当前页上（阅读页、键盘、传文件开着时不画），页面下次重画时连同这块一起刷掉。
/// An app's ui.note: the same note over the current page (not while the reader, keyboard or transfer is open), cleared
/// together with its area the next time the page draws.
tos_present_t tos_ui_toast(const char* text);
/// 删书时把它存在卡上的 TXT 目录一起删（book 是卡上路径）。/ When a book is deleted, remove its stored TXT index
/// (book is the card path).
void tos_ui_read_index_forget(const char* book);
/// 清掉原书已经不在的 TXT 目录（删了整个文件夹之后）。/ Remove TXT indexes whose books are gone (after a folder is
/// removed).
void tos_ui_read_index_sweep(void);
/// 看图时按住不动够久了调一次：pictures/ 里的图片弹出菜单（删除 / 设为壁纸），这一按松手不再翻页。
/// / Call once a press on a picture has been held long enough: a picture in pictures/ raises the menu (delete / set as
/// wallpaper) and the release turns no page.
tos_present_t tos_ui_read_hold(void);
/// 当前图片的卡上路径（能设成壁纸时）。/ The current picture's card path (when it can become the wallpaper).
bool tos_ui_read_picture(char* out, size_t cap);

/// 阅读正文手势的动作（照 mossread）：0 保持内置行为，其余逐个对应。/ Body gesture actions (after mossread): 0 keeps
/// the built-in behaviour, the rest are the actions.
typedef enum {
    TOS_READ_GESTURE_DEFAULT = 0,  ///< 默认（原行为）/ Default (built-in behaviour)
    TOS_READ_GESTURE_PREV,         ///< 上一页 / Previous page
    TOS_READ_GESTURE_NEXT,         ///< 下一页 / Next page
    TOS_READ_GESTURE_TOOLS,        ///< 阅读工具栏 / The reading toolbar
    TOS_READ_GESTURE_FULLSCREEN,   ///< 切换全屏 / Toggle full screen
    TOS_READ_GESTURE_HOME,         ///< 返回主页 / Back to the home page
    TOS_READ_GESTURE_REFRESH,      ///< 手动全刷 / A manual full refresh
    TOS_READ_GESTURE_NONE,         ///< 不操作 / Do nothing
} tos_read_gesture_t;
/// 手势槽位的顺序：左滑、右滑、上滑、下滑、长按。/ Gesture slots, in order: left, right, up, down, hold.
#define TOS_READ_GESTURE_SLOTS 5
/// 阅读三键的顺序：左键、中键、右键。/ Reader key slots, in order: left, middle, right.
#define TOS_READ_KEY_SLOTS 3
/// 把设置里的五个手势交给阅读页（越界的值当默认）。/ Hand the five gestures from Settings to the reading page
/// (out-of-range values count as the default).
void tos_ui_read_set_gestures(const int* slots);
/// 阅读三键的自定义动作（0 默认、1–7 同手势动作）。/ Custom actions for the three reader keys (0 default,
/// 1-7 as the gesture actions).
void tos_ui_read_set_keys(const int* slots);
/// 做一个阅读动作（1–7）；*handled 为假表示没做，*home 为真表示动作是返回主页。
/// / Do one reader action (1-7); a false *handled means nothing was done and a true *home means "back home".
tos_present_t tos_ui_read_action(int action, bool* handled, bool* home);
/// 阅读设置：自动全刷间隔（0 不强制、5/10/15/30 页，默认 15）和电源键翻页开关（默认关）。
/// / Reading settings: the auto full-refresh interval (0 off, 5/10/15/30 pages, default 15) and the power-key
/// page-turn switch (off by default).
void tos_ui_read_set_full_pages(int pages);
void tos_ui_read_set_power_turn(bool on);
/// 短按电源键现在该翻下一页吗（正文显示中且开了电源键翻页）。/ Should a short power press turn the next page now
/// (the text is showing and power-key page turn is on)?
bool tos_ui_read_power_turn(void);
/// 主循环识别出一个阅读手势后调一次。*handled 为假表示这个槽位没配动作（或不在正文），调用方照原来的行为走；
/// 为真时返回要刷的方式，*home 为真表示动作是返回主页，调用方随后切到桌面。槽位顺序见 TOS_READ_GESTURE_SLOTS。
/// / Called once by the main loop when it recognises a reader gesture. A false *handled means the slot has no action
/// (or the text is not showing) and the caller keeps its old behaviour; otherwise the return value says how to present
/// and a true *home means the action was "back home", which the caller then switches to.
tos_present_t tos_ui_read_gesture(int slot, bool* handled, bool* home);

const char* tos_ui_read_error(void);
/// 现在（或最后一次）的阅读位置。/ The current (or last) reading position.
tos_read_pos_t tos_ui_read_position(void);
/// 该给应用报进度了：换章或翻了几页。主循环每轮问一次。/ Time to report progress (a new chapter or a few turns); the
/// main loop asks every round.
bool tos_ui_read_take_report(void);

/// 系统传文件页（ui.transfer）：state 0 连接中、1 可以传、2 出错；hotspot 时画连热点和网址两个码。第一次调用打开，
/// 之后再调只重画变了的（只有状态和进度变时只刷状态那块）。/ The system transfer page (ui.transfer): state 0
/// connecting, 1 ready, 2 failed; with hotspot it draws codes for joining the hotspot and for the address. The first
/// call opens it; later calls redraw what changed (only the status block when only status and progress changed).
typedef struct {
    int state;
    bool hotspot;
    char title[48];
    char ssid[33];
    char password[24];
    char url[64];
    char folders[200];   ///< 收哪些目录的说明 / What folders are taken
    char line[160];      ///< 状态一行 / The status line
    char detail[160];    ///< 状态下面一行小字 / A smaller line below it
    int pct;             ///< 进度条，-1 不画 / Progress bar, -1 for none
} tos_xfer_view_t;
tos_present_t tos_ui_xfer_show(const tos_xfer_view_t* v);
/// 关掉传文件页，画回应用的页面。/ Close the transfer page and draw the app's page again.
tos_present_t tos_ui_xfer_close(void);
bool tos_ui_xfer_active(void);

/// 把一张 JPEG / PNG 铺满整屏画进 fb（锁屏壁纸）；解不开返回 false，fb 已经刷白。调用方自己推屏。
/// / Draw a JPEG / PNG filling the screen into the fb (lock wallpaper); false when it cannot be decoded, with the fb
/// already white. The caller presents.
bool tos_ui_draw_picture(const char* path);
/// 锁屏壁纸：照 Treader 做一份整屏缓存（等比铺满、从中间裁、抖动 16 级灰度，存 TF 卡 TreaderOS/wallpaper.tws），原图
/// 没变就直接用。/ Lock wallpaper: build a full-screen cache as Treader does (fill keeping proportions, cropped from the
/// middle, dithered to 16 grays, stored as TreaderOS/wallpaper.tws on the TF card), reused while the source is unchanged.
bool tos_ui_wallpaper_build(const char* path);
/// 同上，但不管原图看起来变没变都重做（应用覆盖了壁纸图之后用）；图解不开时旧缓存不动。/ The same, but rebuilt whether or
/// not the picture looks changed (after an app overwrites the wallpaper picture); a picture that cannot be decoded
/// leaves the old cache alone.
bool tos_ui_wallpaper_rebuild(const char* path);
/// 画锁屏壁纸，只读缓存、不解码；缓存没有或过时返回 false。/ Draw the lock wallpaper from the cache only, never
/// decoding; false when the cache is missing or stale.
bool tos_ui_draw_wallpaper(const char* path);
/// 刚画的壁纸在这块区域的平均亮度（0 黑到 255 白）；没画壁纸返回 -1。/ Average brightness (0 black to 255 white) of
/// the wallpaper just drawn over this area; -1 when no wallpaper was drawn.
int tos_ui_wallpaper_lum(int x0, int y0, int x1, int y1);

/// 桌面背景（0.0.37 起）：和锁屏壁纸同一种整屏缓存，另存成 TreaderOS/desktop.tws。/ Desktop background (firmware 0.0.37+): the
/// same full-screen cache as the lock wallpaper, kept as TreaderOS/desktop.tws.
bool tos_ui_desktop_build(const char* path);
bool tos_ui_desktop_rebuild(const char* path);
/// 把桌面背景缓存画进给的整屏缓冲区（帧缓冲的排布）；缓存没有或过时返回 false。/ Draw the desktop background cache
/// into the given full-screen buffer (framebuffer layout); false when the cache is missing or stale.
bool tos_ui_desktop_draw_into(const char* path, uint8_t* fb);
/// 设桌面背景：path 是卡上原图（NULL 或 "" 不用），fade 0 不淡化、1 淡一些、2 很淡。下次画带 backdrop 的页面时才读缓存；
/// 读进来的常驻 PSRAM（约 406 KB）。/ Set the desktop background: path is the source picture on the card (NULL or ""
/// for none), fade 0 none, 1 lighter, 2 much lighter. The cache is read on the next draw of a page with backdrop and
/// then stays in PSRAM (about 406 KB).
void tos_ui_set_desktop(const char* path, int fade);
/// 背景用的内存从哪来：桌面运行时应用区里空着的原生区（tos_js_native_calloc / free）。没设就用公共 PSRAM。
/// / Where the background's memory comes from: the idle native area of the app area while the launcher runs
/// (tos_js_native_calloc / free). Common PSRAM when unset.
void tos_ui_set_desktop_alloc(void* (*alloc)(size_t), void (*release)(void*));
/// 应用要停了（原生区要作废）：放掉内存里的背景，下次画桌面再从卡上读。/ The app is stopping (its native area is
/// about to go): drop the background in memory; the next launcher draw reads it from the card again.
void tos_ui_desktop_release(void);
/// 把桌面背景（带淡化）从卡上读进给的整屏缓冲区；没设背景或读不出返回 false。/ Read the desktop background (faded)
/// from the card into the given full-screen buffer; false when none is set or it cannot be read.
bool tos_ui_desktop_load_into(uint8_t* fb);
/// 屏上那一页铺了桌面背景吗。/ Whether the page on screen has the desktop background.
bool tos_ui_desktop_shown(void);
/// 读进内存的桌面背景（帧缓冲排布），没有是 NULL；gen 每换一次背景变一次。/ The desktop background in memory
/// (framebuffer layout), NULL when none; gen changes on every background change.
const uint8_t* tos_ui_desktop_fb(int* gen);
/// 同上，图在内存里（编进固件的开机画面）。/ The same with the picture in memory (the boot splash in the firmware).
bool tos_ui_draw_picture_mem(const uint8_t* data, size_t len);

/// 今日塔罗（照 Treader，tos_tarot.c）：按本地日期和设备 MAC 算今天的牌，结果记在 TF 卡 TreaderOS/tarot.bin（一天最多
/// 写一次）。时间没对过时用记下的那张；从没抽过返回 false。/ Daily tarot (after Treader, tos_tarot.c): work out
/// today's card from the local date and the device MAC, kept in TreaderOS/tarot.bin on the TF card (written at most
/// once a day). Without a valid time the stored card is reused; false when none was ever drawn.
bool tos_ui_tarot_today(void);
/// 把今天的牌画进当前帧缓冲，从下往上排，底部分隔线在 bottom_y；每样东西按底下壁纸的亮度选黑字白边或白字黑边，
/// 没画壁纸时黑字白底。先调 tos_ui_tarot_today 且返回 true。/ Draw today's card into the current framebuffer, stacked
/// upward with its bottom divider at bottom_y; each item is black with a white outline or white with a black outline
/// by the wallpaper brightness beneath it, plain black on white without a wallpaper. Call after tos_ui_tarot_today
/// returned true.
void tos_ui_draw_tarot(int bottom_y);
/// 把今天的牌画成一条横条（桌面用）：白底浅灰细框、左边小牌面、右边牌名和一句讯息、右上角日期。先调
/// tos_ui_tarot_today 且返回 true。/ Draw today's card as a strip (for the launcher): a white ground in a light gray
/// frame, a small card face on the left, the name and one line of message on the right, the date at the top right.
/// Call after tos_ui_tarot_today returned true.
void tos_ui_draw_tarot_strip(EpdRect r);
/// 今天的牌的标识（日期和牌号混成的数），没抽过是 0；换了牌就要重画。/ An id for today's card (the date and the
/// card mixed), 0 when none; a change means a redraw.
uint32_t tos_ui_tarot_key(void);

/// 调试用：最近一次提交的格子数和页数。/ Debug: boxes and pages of the last commit.
int tos_ui_box_count(void);
/// 测试用：当前页上 on_tap 为 handler（TABS 还要分段 index）的格子中心。/ Tests: centre of the box on the current
/// page whose on_tap is handler (and segment index for TABS).
bool tos_ui_find(int handler, int index, int* x, int* y);
/// 测试用：当前页上文字是 text、能点的格子（或标题按钮）的中心。/ Tests: centre of a tappable box (or header button)
/// on the current page whose text is text.
bool tos_ui_find_text(const char* text, int* x, int* y);
/// 当前页面（所有页）有没有哪一块的文字含 needle，不管能不能点（测试用）。/ Whether any box on the current page (all
/// pages) has text containing needle, tappable or not (for tests).
bool tos_ui_has_text(const char* needle);
/// 当前页上画布的位置（测试用）；没有画布给 false。/ Where the canvas sits on the current page (for tests); false
/// without one.
bool tos_ui_canvas_rect(int* x, int* y, int* w, int* h);

/// 把一帧 TFRM 数据贴进 id 那个 frame 的缓冲；frame 在屏上就画进帧缓冲区，返回要刷的区域和方式（关键帧、攒够次数是
/// GC16）。没有这个 frame、数据不对都不动旧画面，原因在 out->err。
/// Apply one TFRM frame of data to the buffer of frame id; when the frame is on screen it is drawn into the
/// framebuffer and the area and mode to present come back (GC16 for keyframes and every ghost_every). An unknown frame
/// or bad data leaves the old picture, with the reason in out->err.
tos_present_t tos_ui_frame_apply(const tos_frame_t* f, const uint8_t* data, size_t len, tos_frame_result_t* out);
/// 现在按着的是不是 frame（系统滑动翻页让路）。/ Whether a frame is being pressed (system swipes yield).
bool tos_ui_frame_pressed(void);
/// 按住不动够久：按着 frame 且开了长按就把按下反馈擦掉、给出 long 事件（松手不再给 tap）。/ Held long enough: on a
/// frame with long press enabled, clear the press feedback and give the long event (the release then gives no tap).
bool tos_ui_frame_hold(tos_event_t* ev, tos_present_t* out);
/// 放掉所有 frame 的缓冲（换应用时）。/ Free every frame buffer (when the app changes).
void tos_ui_frame_flush(void);
/// 屏幕大小（像素）。/ The screen size in pixels.
/// 测试用：把 frame 的缓冲按逻辑尺寸、每点一字节（0～15）拷出来。/ For tests: copy a frame's buffer out at the
/// logical size, one byte per dot (0-15).
bool tos_ui_frame_pixels(const char* id, uint8_t* out, size_t cap, int* w, int* h);
int tos_ui_screen_w(void);
int tos_ui_screen_h(void);

#ifdef __cplusplus
}
#endif
