/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：图标，单色 Material 风格：桌面应用是浅灰圆角方块，中间一个黑色扁平图形，没有渐变和阴影（墨量少，切页残影
 * 少）；底栏按钮只画黑色图形。图形是内置的一套（书、漫画、Wi-Fi、齿轮……），由圆、圆弧、粗线段、圆角矩形拼成，
 * 2×2 超采样抗锯齿；微信读书、小红书、X 照各自官方图标用黑底白图形，微博用浅底。应用包可以带自己的 PNG / JPEG
 * （裁成圆角方块），都没有就是通用的应用图形，图块上不写字。画好的图块按“图标 + 边长”缓存在 PSRAM 里，换页、局部
 * 刷新不用重算。
 *
 * English: Icons in a monochrome Material style: launcher apps are light gray rounded squares carrying a flat black
 * pictogram, with no gradient or shadow (less ink and less ghosting on page turns); dock buttons draw the pictogram
 * alone in black. The pictograms are a built-in set (book, comic, Wi-Fi, gear…) composed of discs, arcs, thick
 * segments and rounded rectangles with 2×2 supersampling; WeRead, Xiaohongshu and X follow their official icons as
 * white on black, Weibo on a light tile. A package may bring its own PNG / JPEG (cropped to a rounded square); with
 * neither the tile shows a generic app pictogram, never text. Drawn tiles are cached in PSRAM by icon and size, so
 * page turns and partial refreshes do not recompute them.
 *
 * 冻结：只画进帧缓冲，不碰文件以外的东西；图标名只认内置表，其它当文件路径或通用图形。
 * Frozen: draws into the framebuffer only; an icon name is looked up in the built-in table, anything else is a file
 * path or the generic pictogram.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "book_image.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tos_mem.h"
#include "tos_ui_priv.h"
#include "tos_pack.h"

/* ---- 图形 / Pictograms ---- */

typedef enum { P_DISC, P_RING, P_SEG, P_RECT, P_OVAL, P_QUAD } prim_kind_t;

// 图形坐标在 [-1, 1] 的方框里，y 向下。op 是颜色：0 擦回底色，1 主色，2 副色，按顺序算。
// Pictogram coordinates lie in the [-1, 1] box with y down. op is the ink: 0 back to the tile, 1 main, 2 second,
// applied in order.
typedef struct {
    prim_kind_t k;
    int op;
    float a, b, c, d, e, f, g, h;   // 圆：心 a,b 半径 c；弧：心 a,b 半径 c 宽 d 角度 e..f；线段：a,b → c,d 宽 e；
                                    // 矩形：a,b,c,d 圆角 e；椭圆：心 a,b 半轴 c,d；四边形：顺时针四个点 a..h
                                    // Disc: centre a,b radius c; arc: centre a,b radius c width d, angles e..f;
                                    // segment: a,b → c,d width e; rect: a,b,c,d with corner e; oval: centre a,b
                                    // semi-axes c,d; quad: four clockwise points a..h
} prim_t;

#define DISC(x, y, r) {P_DISC, 1, x, y, r, 0, 0, 0, 0, 0}
#define HOLE(x, y, r) {P_DISC, 0, x, y, r, 0, 0, 0, 0, 0}
#define ARC(x, y, r, w, a0, a1) {P_RING, 1, x, y, r, w, a0, a1, 0, 0}
#define SEG(x0, y0, x1, y1, w) {P_SEG, 1, x0, y0, x1, y1, w, 0, 0, 0}
#define CUT(x0, y0, x1, y1, w) {P_SEG, 0, x0, y0, x1, y1, w, 0, 0, 0}
#define RECT(x0, y0, x1, y1, r) {P_RECT, 1, x0, y0, x1, y1, r, 0, 0, 0}
#define CLEAR(x0, y0, x1, y1, r) {P_RECT, 0, x0, y0, x1, y1, r, 0, 0, 0}
#define OVAL(op, x, y, rx, ry) {P_OVAL, op, x, y, rx, ry, 0, 0, 0, 0}
#define QUAD(op, x0, y0, x1, y1, x2, y2, x3, y3) {P_QUAD, op, x0, y0, x1, y1, x2, y2, x3, y3}
#define ARC2(x, y, r, w, a0, a1) {P_RING, 2, x, y, r, w, a0, a1, 0, 0}

static const prim_t G_BOOK[] = {
    RECT(-0.86f, -0.62f, -0.06f, 0.70f, 0.08f), RECT(0.06f, -0.62f, 0.86f, 0.70f, 0.08f),
    CUT(-0.68f, -0.30f, -0.24f, -0.30f, 0.09f), CUT(-0.68f, 0.00f, -0.24f, 0.00f, 0.09f),
    CUT(-0.68f, 0.30f, -0.34f, 0.30f, 0.09f),   CUT(0.24f, -0.30f, 0.68f, -0.30f, 0.09f),
    CUT(0.24f, 0.00f, 0.68f, 0.00f, 0.09f),     CUT(0.24f, 0.30f, 0.58f, 0.30f, 0.09f),
};
static const prim_t G_COMIC[] = {
    RECT(-0.82f, -0.80f, 0.82f, 0.80f, 0.12f), CLEAR(-0.66f, -0.64f, -0.06f, -0.06f, 0.04f),
    CLEAR(0.06f, -0.64f, 0.66f, -0.06f, 0.04f), CLEAR(-0.66f, 0.06f, 0.66f, 0.64f, 0.04f),
    DISC(-0.36f, -0.35f, 0.14f), SEG(0.20f, 0.36f, 0.48f, 0.36f, 0.10f), SEG(-0.48f, 0.36f, 0.04f, 0.36f, 0.10f),
};
static const prim_t G_SCROLL[] = {
    RECT(-0.50f, -0.90f, 0.50f, 0.90f, 0.10f), CLEAR(-0.36f, -0.76f, 0.36f, -0.30f, 0.03f),
    CLEAR(-0.36f, -0.18f, 0.36f, 0.22f, 0.03f), CLEAR(-0.36f, 0.34f, 0.36f, 0.76f, 0.03f),
};
static const prim_t G_PICTURE[] = {
    RECT(-0.86f, -0.66f, 0.86f, 0.66f, 0.10f), CLEAR(-0.70f, -0.50f, 0.70f, 0.50f, 0.04f),
    SEG(-0.58f, 0.40f, -0.18f, -0.12f, 0.22f), SEG(-0.18f, -0.12f, 0.12f, 0.30f, 0.22f),
    SEG(0.04f, 0.40f, 0.30f, 0.06f, 0.22f), SEG(0.30f, 0.06f, 0.58f, 0.40f, 0.22f),
    SEG(-0.58f, 0.40f, 0.58f, 0.40f, 0.16f), DISC(0.38f, -0.24f, 0.13f),
};
// 照 Lucide 的 wifi：24 视框、圆心 (12,20)、半径 5/10/15、线宽 2、张角 228..312、底部圆点半径 1。
// 圆心取 0.625 而不是 0.667：这样最外弧的顶点（0.625-1.25-0.083）与圆点的底边（0.625+0.083）正好对称，
// 照 mossread 的 72 px WiFi 掩模量出来：圆心落在 (12,20) 即 0.667，三段弧半径 0.417 / 0.833 / 1.25，笔宽 0.167，
// 角度 228..312，底点半径 0.083，每条弧两端补圆头端帽（Lucide 的圆头），墨迹包围盒中心因此偏下 0.042，与掩模一致。
// 旧版用 0.62 圆心配 1.04 半径，重心偏下 0.32，28 px 下低了 4 像素；三条弧密而平头，缩到 28 px 糊成扇形，像信号条。
// / Measured against mossread's 72 px WiFi mask: centre (12,20) -> 0.667, arc radii 0.417 / 0.833 / 1.25, stroke
// 0.167, angles 228..312, bottom dot 0.083, and a round cap at both ends of each arc. The ink bbox centre therefore
// sits 0.042 low, matching the mask. The old 0.62 centre with 1.04 radii put the weight 0.32 low, four pixels at
// 28 px; its flat dense arcs smeared into a fan at that size and read as phone signal bars.
static const prim_t G_WIFI[] = {
    DISC(0.00f, 0.667f, 0.100f),
    ARC(0.00f, 0.667f, 0.417f, 0.167f, 228, 312),
    ARC(0.00f, 0.667f, 0.833f, 0.167f, 228, 312),
    ARC(0.00f, 0.667f, 1.250f, 0.167f, 228, 312),
    DISC(-0.279f, 0.357f, 0.084f), DISC(0.279f, 0.357f, 0.084f),
    DISC(-0.558f, 0.047f, 0.084f), DISC(0.558f, 0.047f, 0.084f),
    DISC(-0.836f, -0.262f, 0.084f), DISC(0.836f, -0.262f, 0.084f),
};
static const prim_t G_GEAR[] = {
    DISC(0.00f, 0.00f, 0.60f),
    SEG(0.00f, -0.55f, 0.00f, -0.86f, 0.30f), SEG(0.00f, 0.55f, 0.00f, 0.86f, 0.30f),
    SEG(-0.55f, 0.00f, -0.86f, 0.00f, 0.30f), SEG(0.55f, 0.00f, 0.86f, 0.00f, 0.30f),
    SEG(0.39f, 0.39f, 0.61f, 0.61f, 0.30f),   SEG(-0.39f, 0.39f, -0.61f, 0.61f, 0.30f),
    SEG(0.39f, -0.39f, 0.61f, -0.61f, 0.30f), SEG(-0.39f, -0.39f, -0.61f, -0.61f, 0.30f),
    HOLE(0.00f, 0.00f, 0.26f),
};
static const prim_t G_APPS[] = {
    RECT(-0.80f, -0.80f, -0.10f, -0.10f, 0.16f), RECT(0.10f, -0.80f, 0.80f, -0.10f, 0.16f),
    RECT(-0.80f, 0.10f, -0.10f, 0.80f, 0.16f),   RECT(0.10f, 0.10f, 0.80f, 0.80f, 0.16f),
};
static const prim_t G_CHECK[] = {
    SEG(-0.58f, 0.04f, -0.16f, 0.46f, 0.24f),
    SEG(-0.16f, 0.46f, 0.62f, -0.44f, 0.24f),
};
static const prim_t G_PLUS[] = {
    SEG(0.00f, -0.62f, 0.00f, 0.62f, 0.26f),
    SEG(-0.62f, 0.00f, 0.62f, 0.00f, 0.26f),
};
static const prim_t G_BUBBLE[] = {
    RECT(-0.86f, -0.66f, 0.86f, 0.42f, 0.38f), SEG(-0.34f, 0.30f, -0.60f, 0.80f, 0.24f),
    HOLE(-0.42f, -0.12f, 0.11f), HOLE(0.00f, -0.12f, 0.11f), HOLE(0.42f, -0.12f, 0.11f),
};
static const prim_t G_HEART[] = {
    DISC(-0.36f, -0.22f, 0.40f), DISC(0.36f, -0.22f, 0.40f),
    SEG(-0.52f, 0.02f, 0.00f, 0.56f, 0.44f), SEG(0.52f, 0.02f, 0.00f, 0.56f, 0.44f),
    SEG(-0.30f, 0.02f, 0.30f, 0.02f, 0.50f),
};
static const prim_t G_X[] = {
    SEG(-0.56f, -0.62f, 0.56f, 0.62f, 0.22f),
    SEG(0.56f, -0.62f, -0.56f, 0.62f, 0.12f),
};
static const prim_t G_TOMATO[] = {
    DISC(0.00f, 0.14f, 0.66f), CUT(-0.30f, -0.36f, 0.30f, -0.36f, 0.12f),
    SEG(0.00f, -0.44f, 0.00f, -0.86f, 0.14f), SEG(0.00f, -0.52f, -0.40f, -0.70f, 0.14f),
    SEG(0.00f, -0.52f, 0.40f, -0.70f, 0.14f),
};
static const prim_t G_QUOTE[] = {
    DISC(-0.36f, -0.16f, 0.28f), SEG(-0.16f, -0.02f, -0.50f, 0.56f, 0.18f),
    DISC(0.40f, -0.16f, 0.28f),  SEG(0.60f, -0.02f, 0.26f, 0.56f, 0.18f),
};
static const prim_t G_DOWNLOAD[] = {
    SEG(0.00f, -0.78f, 0.00f, 0.30f, 0.22f), SEG(-0.42f, -0.08f, 0.00f, 0.34f, 0.22f),
    SEG(0.42f, -0.08f, 0.00f, 0.34f, 0.22f), SEG(-0.74f, 0.70f, 0.74f, 0.70f, 0.20f),
};

// 微信读书：照官方图标，一本摊开的书，两页从书脊向外翘。/ WeRead, after the official icon: an open book whose two
// pages lift away from the spine.
static const prim_t G_WEREAD[] = {
    QUAD(1, -0.08f, -0.42f, -0.08f, 0.66f, -0.86f, 0.40f, -0.86f, -0.66f),
    QUAD(1, 0.08f, -0.42f, 0.86f, -0.66f, 0.86f, 0.40f, 0.08f, 0.66f),
    CUT(-0.70f, -0.30f, -0.26f, -0.16f, 0.08f), CUT(-0.70f, -0.04f, -0.26f, 0.10f, 0.08f),
    CUT(0.26f, -0.16f, 0.70f, -0.30f, 0.08f),   CUT(0.26f, 0.10f, 0.70f, -0.04f, 0.08f),
};
// 微博：照官方图标，一只眼睛（大椭圆、深色眼白、亮的瞳孔）和右上角两道信号弧。/ Weibo, after the official icon:
// an eye (a large oval, a dark eye and a bright pupil) with two signal arcs at the top right.
static const prim_t G_WEIBO[] = {
    OVAL(1, -0.12f, 0.20f, 0.74f, 0.52f),  OVAL(0, -0.20f, 0.26f, 0.42f, 0.28f),
    OVAL(1, -0.18f, 0.26f, 0.15f, 0.13f),  ARC2(0.38f, -0.34f, 0.26f, 0.14f, 270, 360),
    ARC2(0.38f, -0.34f, 0.52f, 0.14f, 270, 360),
};
// 文件夹：带标签的文件夹。/ Folder: a folder with a tab.
static const prim_t G_FOLDER[] = {
    RECT(-0.86f, -0.66f, -0.10f, -0.30f, 0.10f), RECT(-0.86f, -0.46f, 0.86f, 0.66f, 0.12f),
    CUT(-0.62f, -0.20f, 0.62f, -0.20f, 0.08f),
};
// 应用底栏里常用的几个动作图形：搜索、刷新、删除、书城、列表、网格。
// Common action pictograms for app docks: search, refresh, delete, store, list and grid.
static const prim_t G_SEARCH[] = {
    ARC(-0.16f, -0.16f, 0.46f, 0.18f, 0, 360), SEG(0.20f, 0.20f, 0.70f, 0.70f, 0.26f),
};
// 刷新：上下两段顺时针的圆弧，各带一个实心三角箭头（同步样式）。/ Refresh: two clockwise arcs, top and bottom,
// each ending in a solid triangular arrowhead (the sync style).
static const prim_t G_REFRESH[] = {
    ARC(0.00f, 0.00f, 0.60f, 0.17f, 200, 325),
    QUAD(1, 0.73f, -0.51f, 0.66f, -0.10f, 0.66f, -0.10f, 0.25f, -0.18f),
    ARC(0.00f, 0.00f, 0.60f, 0.17f, 20, 145),
    QUAD(1, -0.73f, 0.51f, -0.66f, 0.10f, -0.66f, 0.10f, -0.25f, 0.18f),
};
static const prim_t G_TRASH[] = {
    RECT(-0.50f, -0.40f, 0.50f, 0.82f, 0.10f), CUT(-0.18f, -0.16f, -0.18f, 0.58f, 0.10f),
    CUT(0.18f, -0.16f, 0.18f, 0.58f, 0.10f),   SEG(-0.74f, -0.58f, 0.74f, -0.58f, 0.16f),
    SEG(-0.20f, -0.78f, 0.20f, -0.78f, 0.16f),
};
static const prim_t G_STORE[] = {
    RECT(-0.72f, -0.32f, 0.72f, 0.82f, 0.12f), ARC(0.00f, -0.30f, 0.34f, 0.16f, 180, 360),
    HOLE(-0.32f, 0.04f, 0.09f), HOLE(0.32f, 0.04f, 0.09f),
};
static const prim_t G_LIST[] = {
    DISC(-0.70f, -0.54f, 0.12f), SEG(-0.38f, -0.54f, 0.78f, -0.54f, 0.18f),
    DISC(-0.70f, 0.00f, 0.12f),  SEG(-0.38f, 0.00f, 0.78f, 0.00f, 0.18f),
    DISC(-0.70f, 0.54f, 0.12f),  SEG(-0.38f, 0.54f, 0.78f, 0.54f, 0.18f),
};
static const prim_t G_GRID[] = {
    RECT(-0.80f, -0.80f, -0.32f, -0.08f, 0.08f), RECT(-0.24f, -0.80f, 0.24f, -0.08f, 0.08f),
    RECT(0.32f, -0.80f, 0.80f, -0.08f, 0.08f),   RECT(-0.80f, 0.08f, -0.32f, 0.80f, 0.08f),
    RECT(-0.24f, 0.08f, 0.24f, 0.80f, 0.08f),    RECT(0.32f, 0.08f, 0.80f, 0.80f, 0.08f),
};
// 设置页的分类图形：服务器（宿主）、显示器（显示）、锁（睡眠与锁屏）、信息（关于）。
// Settings category pictograms: server (host), monitor (display), lock (sleep and lock) and info (about).
static const prim_t G_SERVER[] = {
    RECT(-0.72f, -0.66f, 0.72f, -0.08f, 0.12f), RECT(-0.72f, 0.08f, 0.72f, 0.66f, 0.12f),
    HOLE(0.42f, -0.37f, 0.10f), HOLE(0.42f, 0.37f, 0.10f),
    CUT(-0.48f, -0.37f, 0.12f, -0.37f, 0.10f), CUT(-0.48f, 0.37f, 0.12f, 0.37f, 0.10f),
};
static const prim_t G_DISPLAY[] = {
    RECT(-0.80f, -0.62f, 0.80f, 0.36f, 0.10f), CLEAR(-0.64f, -0.46f, 0.64f, 0.20f, 0.04f),
    SEG(0.00f, 0.36f, 0.00f, 0.60f, 0.18f), SEG(-0.36f, 0.64f, 0.36f, 0.64f, 0.16f),
};
static const prim_t G_LOCK[] = {
    ARC(0.00f, -0.16f, 0.34f, 0.15f, 180, 360),
    SEG(-0.34f, -0.18f, -0.34f, 0.06f, 0.15f), SEG(0.34f, -0.18f, 0.34f, 0.06f, 0.15f),
    RECT(-0.60f, 0.02f, 0.60f, 0.74f, 0.12f), HOLE(0.00f, 0.30f, 0.11f), CUT(0.00f, 0.30f, 0.00f, 0.52f, 0.09f),
};
static const prim_t G_CLOCK[] = {
    ARC(0.00f, 0.00f, 0.72f, 0.14f, 0, 360), SEG(0.00f, 0.00f, 0.00f, -0.44f, 0.15f), SEG(0.00f, 0.00f, 0.32f, 0.20f, 0.15f),
    DISC(0.00f, 0.00f, 0.10f),
};
static const prim_t G_INFO[] = {
    ARC(0.00f, 0.00f, 0.72f, 0.14f, 0, 360), DISC(0.00f, -0.36f, 0.11f), SEG(0.00f, -0.08f, 0.00f, 0.42f, 0.17f),
};
// 地球（语言）：圆、赤道、中轴和左右两条经线。/ Globe (language): a circle, the equator, the axis and two meridians.
static const prim_t G_GLOBE[] = {
    ARC(0.00f, 0.00f, 0.72f, 0.14f, 0, 360), SEG(-0.72f, 0.00f, 0.72f, 0.00f, 0.12f), SEG(0.00f, -0.72f, 0.00f, 0.72f, 0.12f),
    ARC(0.52f, 0.00f, 0.88f, 0.12f, 125, 235), ARC(-0.52f, 0.00f, 0.88f, 0.12f, 305, 360), ARC(-0.52f, 0.00f, 0.88f, 0.12f, 0, 55),
};
// 喇叭（声音）：小方块加喇叭口，右边两道声波。/ Speaker (sound): a small box and a cone with two waves on the right.
static const prim_t G_SOUND[] = {
    RECT(-0.78f, -0.24f, -0.42f, 0.24f, 0.04f),
    QUAD(1, -0.48f, -0.24f, 0.00f, -0.64f, 0.00f, 0.64f, -0.48f, 0.24f),
    ARC(0.00f, 0.00f, 0.36f, 0.14f, 315, 360), ARC(0.00f, 0.00f, 0.36f, 0.14f, 0, 45),
    ARC(0.00f, 0.00f, 0.66f, 0.14f, 315, 360), ARC(0.00f, 0.00f, 0.66f, 0.14f, 0, 45),
};
// 蓝牙：竖线加两个折角。/ Bluetooth: the upright with its two bent arms.
static const prim_t G_BT[] = {
    SEG(0.00f, -0.80f, 0.00f, 0.80f, 0.14f),
    SEG(0.00f, -0.80f, 0.42f, -0.40f, 0.14f), SEG(0.42f, -0.40f, -0.42f, 0.40f, 0.14f),
    SEG(0.00f, 0.80f, 0.42f, 0.40f, 0.14f),   SEG(0.42f, 0.40f, -0.42f, -0.40f, 0.14f),
};
// 前光（灯泡）：关着是空心灯泡，开着是实心灯泡，底下两道灯座。/ Frontlight (a bulb): hollow when off, solid when on,
// with two base bands below.
#define BULB_BASE SEG(-0.22f, 0.64f, 0.22f, 0.64f, 0.13f), SEG(-0.13f, 0.82f, 0.13f, 0.82f, 0.13f)
static const prim_t G_LIGHT[] = {
    ARC(0.00f, -0.22f, 0.50f, 0.14f, 120, 360), ARC(0.00f, -0.22f, 0.50f, 0.14f, 0, 60),
    SEG(0.25f, 0.21f, 0.22f, 0.44f, 0.14f),     SEG(-0.25f, 0.21f, -0.22f, 0.44f, 0.14f),
    SEG(-0.22f, 0.44f, 0.22f, 0.44f, 0.14f),    BULB_BASE,
};
static const prim_t G_LIGHT_ON[] = {
    DISC(0.00f, -0.22f, 0.57f), QUAD(1, -0.31f, 0.16f, 0.31f, 0.16f, 0.27f, 0.48f, -0.27f, 0.48f), BULB_BASE,
};
// 通用应用：没有图标的应用用它，不写字。/ Generic app: used when an app has no icon; no text.
static const prim_t G_APP[] = {
    RECT(-0.62f, -0.62f, 0.62f, 0.62f, 0.20f), CLEAR(-0.42f, -0.42f, 0.42f, 0.42f, 0.08f),
    DISC(0.00f, 0.00f, 0.20f),
};
// 设置页的行图标（照 mossread 的 Lucide 一栏）：字体、对比度、滑杆、闭眼、电源、书架、票根、对齐、复制、旋转、
// 芯片、内存、电台、屏蔽图、破折线。
// Settings row pictograms (after mossread's Lucide set): type, contrast, sliders, closed eye, power, library, ticket,
// text align, copy, rotate, chip, memory, radio tower, no-picture and a broken line.
static const prim_t G_TYPE[] = {
    SEG(-0.30f, -0.66f, 0.30f, -0.66f, 0.20f), SEG(0.00f, -0.66f, 0.00f, 0.66f, 0.20f),
    SEG(-0.30f, 0.66f, 0.30f, 0.66f, 0.20f),
};
static const prim_t G_CONTRAST[] = {
    ARC(0.00f, 0.00f, 0.66f, 0.16f, 0, 360), DISC(0.00f, 0.00f, 0.64f),
    QUAD(1, 0.00f, -0.64f, 0.64f, 0.00f, 0.00f, 0.64f, 0.00f, 0.64f),
};
static const prim_t G_SLIDERS[] = {
    SEG(-0.74f, -0.44f, 0.74f, -0.44f, 0.16f), DISC(-0.24f, -0.44f, 0.20f),
    SEG(-0.74f, 0.00f, 0.74f, 0.00f, 0.16f), DISC(0.30f, 0.00f, 0.20f),
    SEG(-0.74f, 0.44f, 0.74f, 0.44f, 0.16f), DISC(-0.06f, 0.44f, 0.20f),
};
static const prim_t G_EYE_CLOSED[] = {
    // 照 lucide eye-closed：一条大弧（心 0,-0.6375 r 0.887，20°-160°）+ 四条斜睫毛。/ After lucide eye-closed.
    ARC(0.00f, -0.6375f, 0.887f, 0.1667f, 20, 160),
    SEG(0.25f, 0.50f, 0.190f, 0.229f, 0.1667f), SEG(0.667f, 0.25f, 0.523f, 0.079f, 0.1667f),
    SEG(-0.667f, 0.25f, -0.523f, 0.079f, 0.1667f), SEG(-0.25f, 0.50f, -0.190f, 0.229f, 0.1667f),
};
static const prim_t G_POWER[] = {
    // 照 lucide power：开口朝上的大弧（r 0.75）分成两段（角度只能在 0-360 内），竖线到 -0.833。-0.167。
    // / After lucide power: the top-gap arc (r 0.75) split in two (angles must stay in 0-360) and the bar.
    ARC(0.00f, 0.00f, 0.75f, 0.1667f, 320, 360), ARC(0.00f, 0.00f, 0.75f, 0.1667f, 0, 220),
    SEG(0.00f, -0.833f, 0.00f, -0.167f, 0.1667f),
};
static const prim_t G_LIBRARY[] = {
    RECT(-0.82f, -0.70f, -0.46f, 0.70f, 0.06f), RECT(-0.34f, -0.70f, 0.02f, 0.70f, 0.06f),
    RECT(0.14f, -0.70f, 0.50f, 0.70f, 0.06f), SEG(0.62f, -0.52f, 0.80f, 0.62f, 0.20f),
};
static const prim_t G_TICKET[] = {
    RECT(-0.86f, -0.50f, 0.86f, 0.50f, 0.12f), HOLE(-0.86f, 0.00f, 0.22f), HOLE(0.86f, 0.00f, 0.22f),
    SEG(-0.10f, -0.50f, -0.10f, -0.16f, 0.10f), SEG(-0.10f, 0.16f, -0.10f, 0.50f, 0.10f),
};
static const prim_t G_TEXT_ALIGN[] = {
    SEG(-0.74f, -0.52f, 0.74f, -0.52f, 0.18f), SEG(-0.74f, -0.14f, 0.24f, -0.14f, 0.18f),
    SEG(-0.74f, 0.24f, 0.74f, 0.24f, 0.18f), SEG(-0.74f, 0.62f, 0.24f, 0.62f, 0.18f),
};
static const prim_t G_COPY[] = {
    RECT(-0.72f, -0.72f, 0.28f, 0.28f, 0.12f), RECT(-0.28f, -0.28f, 0.72f, 0.72f, 0.12f),
};
static const prim_t G_ROTATE[] = {
    ARC(0.00f, 0.00f, 0.62f, 0.17f, 300, 360), ARC(0.00f, 0.00f, 0.62f, 0.17f, 0, 200),
    QUAD(1, -0.62f, -0.42f, -0.16f, -0.44f, -0.52f, 0.06f, -0.62f, 0.06f),
};
static const prim_t G_CHIP[] = {
    RECT(-0.56f, -0.56f, 0.56f, 0.56f, 0.14f), CLEAR(-0.28f, -0.28f, 0.28f, 0.28f, 0.06f),
    SEG(0.00f, -0.80f, 0.00f, -0.56f, 0.14f), SEG(0.00f, 0.56f, 0.00f, 0.80f, 0.14f),
    SEG(-0.80f, 0.00f, -0.56f, 0.00f, 0.14f), SEG(0.56f, 0.00f, 0.80f, 0.00f, 0.14f),
};
static const prim_t G_MEMORY[] = {
    RECT(-0.80f, -0.56f, 0.80f, 0.56f, 0.10f), CLEAR(-0.62f, -0.38f, -0.22f, 0.38f, 0.04f),
    CLEAR(-0.10f, -0.38f, 0.30f, 0.38f, 0.04f), CLEAR(0.42f, -0.38f, 0.62f, 0.38f, 0.04f),
    SEG(-0.56f, 0.56f, -0.56f, 0.82f, 0.14f), SEG(0.00f, 0.56f, 0.00f, 0.82f, 0.14f),
    SEG(0.56f, 0.56f, 0.56f, 0.82f, 0.14f),
};
static const prim_t G_RADIO[] = {
    SEG(0.00f, 0.70f, 0.00f, -0.30f, 0.14f), DISC(0.00f, -0.42f, 0.13f),
    ARC(0.00f, 0.66f, 0.36f, 0.14f, 200, 340), ARC(0.00f, 0.66f, 0.64f, 0.14f, 205, 335),
    ARC(0.00f, 0.66f, 0.92f, 0.14f, 210, 330),
};
static const prim_t G_NO_PICTURE[] = {
    RECT(-0.80f, -0.62f, 0.80f, 0.62f, 0.10f), CLEAR(-0.64f, -0.46f, 0.64f, 0.46f, 0.04f),
    SEG(-0.56f, 0.36f, -0.16f, -0.10f, 0.20f), SEG(-0.16f, -0.10f, 0.14f, 0.28f, 0.20f),
    SEG(0.06f, 0.36f, 0.30f, 0.06f, 0.20f), SEG(0.30f, 0.06f, 0.56f, 0.36f, 0.20f),
    DISC(0.34f, -0.22f, 0.12f),
};
static const prim_t G_ZAP[] = {
    QUAD(1, 0.16f, -0.84f, -0.46f, 0.10f, -0.06f, 0.10f, -0.16f, 0.84f),
    QUAD(1, -0.16f, 0.84f, 0.46f, -0.10f, 0.06f, -0.10f, 0.16f, -0.84f),
};
// 平滑（波形）：三条上下起伏的线。/ Smoothing (a waveform): three undulating lines.
static const prim_t G_WAVE[] = {
    SEG(-0.82f, -0.44f, -0.40f, -0.62f, 0.15f), SEG(-0.40f, -0.62f, 0.00f, -0.26f, 0.15f),
    SEG(0.00f, -0.26f, 0.40f, -0.62f, 0.15f), SEG(0.40f, -0.62f, 0.82f, -0.44f, 0.15f),
    SEG(-0.82f, 0.00f, -0.40f, -0.18f, 0.15f), SEG(-0.40f, -0.18f, 0.00f, 0.18f, 0.15f),
    SEG(0.00f, 0.18f, 0.40f, -0.18f, 0.15f), SEG(0.40f, -0.18f, 0.82f, 0.00f, 0.15f),
    SEG(-0.82f, 0.44f, -0.40f, 0.26f, 0.15f), SEG(-0.40f, 0.26f, 0.00f, 0.62f, 0.15f),
    SEG(0.00f, 0.62f, 0.40f, 0.26f, 0.15f), SEG(0.40f, 0.26f, 0.82f, 0.44f, 0.15f),
};
// 小红书：官方图标就是“小红书”三个字，用粗体字画，不是图形。/ Xiaohongshu: the official icon is its wordmark, drawn
// in bold type rather than as a pictogram.
static const prim_t G_NONE[] = {DISC(0, 0, 0)};

// 图块底色：top 是底色（bottom 留着不用，旧的渐变），ink、ink2 是图形的两种颜色；默认浅灰底黑图形，照官方图标的
// 用黑底白图形。/ Tile tone: top is the fill (bottom is unused, left from the old gradient); ink and ink2 are the two
// pictogram inks. Light gray with black by default; official icons use white on black.
typedef struct {
    uint8_t top, bottom, ink, ink2;
    const char* word;   // 用字代替图形（只给官方图标就是字的） / A wordmark instead of a pictogram (only where the
                        // official icon is one)
} tone_t;

#define LIGHT {0xE4, 0xE4, 0x00, 0x60, NULL}
#define G(name, arr) {name, arr, sizeof(arr) / sizeof(arr[0]), LIGHT}
#define GT(name, arr, ...) {name, arr, sizeof(arr) / sizeof(arr[0]), {__VA_ARGS__}}
static const struct {
    const char* name;
    const prim_t* p;
    int n;
    tone_t tone;
} GLYPHS[] = {
    G("book", G_BOOK),       G("comic", G_COMIC),   G("scroll", G_SCROLL), G("picture", G_PICTURE),
    G("wifi", G_WIFI),       G("gear", G_GEAR),     G("apps", G_APPS),     G("check", G_CHECK),
    G("plus", G_PLUS),       G("bubble", G_BUBBLE), G("heart", G_HEART),   G("tomato", G_TOMATO),
    G("quote", G_QUOTE),     G("download", G_DOWNLOAD), G("app", G_APP),     G("folder", G_FOLDER),
    G("search", G_SEARCH),   G("refresh", G_REFRESH), G("trash", G_TRASH), G("store", G_STORE),
    G("list", G_LIST),       G("grid", G_GRID),
    G("server", G_SERVER),   G("display", G_DISPLAY), G("lock", G_LOCK),   G("info", G_INFO),
    G("clock", G_CLOCK),      G("globe", G_GLOBE),
    G("sound", G_SOUND),     G("bluetooth", G_BT),
    G("light", G_LIGHT),     G("light_on", G_LIGHT_ON),
    G("type", G_TYPE),       G("contrast", G_CONTRAST), G("sliders", G_SLIDERS),
    G("eye_closed", G_EYE_CLOSED), G("power", G_POWER), G("library", G_LIBRARY),
    G("ticket", G_TICKET),   G("text_align", G_TEXT_ALIGN), G("copy", G_COPY),
    G("rotate", G_ROTATE),   G("chip", G_CHIP),         G("memory", G_MEMORY),
    G("radio", G_RADIO),     G("no_picture", G_NO_PICTURE), G("zap", G_ZAP),
    G("wave", G_WAVE),
    GT("x", G_X, 0x00, 0x00, 0xFF, 0xFF, NULL),
    GT("weread", G_WEREAD, 0x00, 0x00, 0xFF, 0xFF, NULL),
    GT("weibo", G_WEIBO, 0xE4, 0xE4, 0x00, 0x80, NULL),
    GT("xhs", G_NONE, 0x00, 0x00, 0xFF, 0xFF, "小红书"),
};

static int glyph_find(const char* name) {
    for (size_t i = 0; name && i < sizeof(GLYPHS) / sizeof(GLYPHS[0]); i++)
        if (!strcmp(name, GLYPHS[i].name)) return (int)i;
    return -1;
}

bool ticon_known(const char* name) { return glyph_find(name) >= 0; }

static bool prim_hit(const prim_t* p, float x, float y) {
    switch (p->k) {
    case P_DISC: {
        const float dx = x - p->a, dy = y - p->b;
        return dx * dx + dy * dy <= p->c * p->c;
    }
    case P_RING: {
        const float dx = x - p->a, dy = y - p->b, r = sqrtf(dx * dx + dy * dy);
        if (fabsf(r - p->c) > p->d / 2) return false;
        float ang = atan2f(dy, dx) * 57.29578f;
        if (ang < 0) ang += 360.0f;
        return ang >= p->e && ang <= p->f;
    }
    case P_SEG: {
        const float vx = p->c - p->a, vy = p->d - p->b, wx = x - p->a, wy = y - p->b;
        const float len2 = vx * vx + vy * vy;
        float t = len2 > 0 ? (wx * vx + wy * vy) / len2 : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        const float dx = wx - t * vx, dy = wy - t * vy;
        return dx * dx + dy * dy <= p->e * p->e / 4;
    }
    case P_OVAL: {
        const float dx = (x - p->a) / p->c, dy = (y - p->b) / p->d;
        return dx * dx + dy * dy <= 1.0f;
    }
    case P_QUAD: {
        const float px[4] = {p->a, p->c, p->e, p->g}, py[4] = {p->b, p->d, p->f, p->h};
        for (int i = 0; i < 4; i++) {
            const int j = (i + 1) & 3;
            if ((px[j] - px[i]) * (y - py[i]) - (py[j] - py[i]) * (x - px[i]) < 0) return false;
        }
        return true;
    }
    case P_RECT: {
        if (x < p->a || x > p->c || y < p->b || y > p->d) return false;
        const float r = p->e;
        const float cx = x < p->a + r ? p->a + r : x > p->c - r ? p->c - r : x;
        const float cy = y < p->b + r ? p->b + r : y > p->d - r ? p->d - r : y;
        const float dx = x - cx, dy = y - cy;
        return dx * dx + dy * dy <= r * r;
    }
    }
    return false;
}

// 这一点的颜色：0 底色，1 主色，2 副色。/ The ink at this point: 0 tile, 1 main, 2 second.
static int glyph_ink(int g, float x, float y) {
    int in = 0;
    for (int i = 0; i < GLYPHS[g].n; i++)
        if (prim_hit(&GLYPHS[g].p[i], x, y)) in = GLYPHS[g].p[i].op;
    return in;
}
static bool glyph_hit(int g, float x, float y) { return glyph_ink(g, x, y) != 0; }

/* ---- 半字节灰度 / Half-byte gray ---- */

// 缓存里的图块和缩略图每个点只存 16 级灰度（半个字节）：屏幕缓冲本来就是 16 级，epd_draw_pixel 只取高 4 位，存
// 半字节画出来逐像素一样，内存省一半。/ Cached tiles and thumbnails keep 16 gray levels per point (half a byte): the
// screen buffer is 16 levels and epd_draw_pixel takes only the high four bits, so half bytes draw identically at half
// the memory.
static inline size_t nib_bytes(size_t n) { return (n + 1) / 2; }
static inline void nib_put(uint8_t* p, size_t i, uint8_t v) {
    uint8_t* b = p + (i >> 1);
    *b = (i & 1) ? (uint8_t)((*b & 0x0F) | (v & 0xF0)) : (uint8_t)((*b & 0xF0) | (v >> 4));
}
static inline uint8_t nib_get(const uint8_t* p, size_t i) {
    const uint8_t n = (i & 1) ? (uint8_t)(p[i >> 1] >> 4) : (uint8_t)(p[i >> 1] & 0x0F);
    return (uint8_t)(n << 4 | n);
}

/* ---- 图块缓存 / Tile cache ---- */

// 缓存几个图块按 PSRAM 总量定（tos_mem.h，8 MB 时 24 个），槽位第一次用时在 PSRAM 里分配。/ How many tiles to cache
// follows the PSRAM size (tos_mem.h; 24 at 8 MB); the slots are allocated in PSRAM on first use.
static int CACHE_N;

typedef struct {
    char key[200];
    int size;
    uint8_t* px;   // size × size 个点的半字节灰度，白底上画好 / size × size points of half-byte gray, drawn over white
    uint32_t used;
} tile_t;

static tile_t* s_cache;

static bool cache_slots(void) {
    if (s_cache) return true;
    const int n = tos_mem_icon_tiles();
    s_cache = heap_caps_calloc((size_t)n, sizeof(tile_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_cache) return false;
    CACHE_N = n;
    return true;
}
static uint32_t s_tick;

static tile_t* cache_get(const char* key, int size) {
    if (!cache_slots()) return NULL;
    for (int i = 0; i < CACHE_N; i++)
        if (s_cache[i].px && s_cache[i].size == size && !strcmp(s_cache[i].key, key)) {
            s_cache[i].used = ++s_tick;
            return &s_cache[i];
        }
    return NULL;
}

static tile_t* cache_new(const char* key, int size) {
    if (!cache_slots()) return NULL;
    tile_t* t = &s_cache[0];
    for (int i = 0; i < CACHE_N; i++) {
        if (!s_cache[i].px) {
            t = &s_cache[i];
            break;
        }
        if (s_cache[i].used < t->used) t = &s_cache[i];
    }
    heap_caps_free(t->px);
    t->px = heap_caps_malloc(nib_bytes((size_t)size * size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t->px) return NULL;
    snprintf(t->key, sizeof(t->key), "%s", key);
    t->size = size;
    t->used = ++s_tick;
    return t;
}

/* ---- 卡上的图块缓存 / Tile cache on the card ---- */

// 算一个图块要超采样，十几个图标开机要一两秒：算好的存进 TF 卡上的打包缓存 TreaderOS/icons.pack（两个大段文件，
// 不建小文件），下次开机直接读。key 带上图形定义（或图片路径、大小、修改时间）的哈希，图标设计改了自动重算。
// Computing a tile supersamples, so a dozen icons take a second or two at boot: computed tiles go into the pack cache
// TreaderOS/icons.pack on the TF card (two large segment files, no small files) and are read back at the next boot. The
// key carries a hash of the pictogram definition (or the picture's path, size and mtime), so a changed design is
// recomputed.
#define ICON_PACK "/sdcard/TreaderOS/icons.pack"

static uint32_t fnv(uint32_t h, const void* p, size_t n) {
    const uint8_t* b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

static bool disk_key(const tile_t* t, const char* key, int glyph, bool file, char* out, size_t cap) {
    uint32_t h = 2166136261u;
    if (file) {
        struct stat st;
        if (stat(key, &st) != 0) return false;
        h = fnv(h, key, strlen(key));
        h = fnv(h, &st.st_size, sizeof(st.st_size));
        h = fnv(h, &st.st_mtime, sizeof(st.st_mtime));
    } else {
        h = fnv(h, GLYPHS[glyph].p, sizeof(prim_t) * (size_t)GLYPHS[glyph].n);
        h = fnv(h, &GLYPHS[glyph].tone, sizeof(GLYPHS[glyph].tone.top) * 4);
    }
    // 图块的画法或存法换过就重算（2 是圆角方块，3 改成半字节）。/ Recompute when the tile design or format changes (2
    // is the rounded square, 3 half bytes).
    {
        const int design = 3;
        h = fnv(h, &design, sizeof(design));
    }
    snprintf(out, cap, ICON_PACK "#t%d-%08lx", t->size, (unsigned long)h);
    return true;
}

static bool disk_load(tile_t* t, const char* key, int glyph, bool file) {
    char path[96];
    if (!disk_key(t, key, glyph, file, path, sizeof(path))) return false;
    size_t len = 0;
    uint8_t* data = tos_pack_read(path, &len);
    const bool ok = data && len == nib_bytes((size_t)t->size * t->size);
    if (ok) memcpy(t->px, data, len);
    heap_caps_free(data);
    return ok;
}

static void disk_save(const tile_t* t, const char* key, int glyph, bool file) {
    char path[96];
    if (!disk_key(t, key, glyph, file, path, sizeof(path))) return;
    struct stat st;
    if (stat("/sdcard/TreaderOS", &st) != 0) mkdir("/sdcard/TreaderOS", 0755);
    tos_pack_put(path, t->px, nib_bytes((size_t)t->size * t->size));
}

/* ---- 画图块 / Drawing tiles ---- */

// 在 size×size 里算一个图块：白底上一个圆角方块（边长 0.88，圆角 0.26），里面是图形或图片。/ Compute one tile in
// size×size: a rounded square (0.88 of the side, corners 0.26) on white, holding the pictogram or picture.
static void render_tile(uint8_t* out, int size, int glyph, const uint8_t* img, int iw, int ih) {
    const float c = size / 2.0f, half = size * 0.44f, rad = size * 0.26f, gs = size * 0.27f;
    const tone_t tone = GLYPHS[glyph].tone;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            int sum = 0;
            for (int s = 0; s < 4; s++) {
                const float px = x + 0.25f + 0.5f * (s & 1), py = y + 0.25f + 0.5f * (s >> 1);
                const float dx = px - c, dy = py - c;
                // 到圆角方块边的距离：四个角按圆算。/ Inside the rounded square: the corners are circles.
                const float ax = fabsf(dx) - (half - rad), ay = fabsf(dy) - (half - rad);
                const bool inside = fabsf(dx) <= half && fabsf(dy) <= half &&
                                    (ax <= 0 || ay <= 0 || ax * ax + ay * ay <= rad * rad);
                int v = 0xFF;
                if (inside) {
                    if (img) {
                        const int ix = (int)((px - (c - half)) * iw / (2 * half)), iy = (int)((py - (c - half)) * ih / (2 * half));
                        v = img[(iy < 0 ? 0 : iy >= ih ? ih - 1 : iy) * iw + (ix < 0 ? 0 : ix >= iw ? iw - 1 : ix)];
                    } else {
                        const int ink = glyph_ink(glyph, dx / gs, dy / gs);
                        v = ink == 1 ? tone.ink : ink == 2 ? tone.ink2 : tone.top;
                    }
                }
                sum += v;
            }
            nib_put(out, (size_t)y * size + x, (uint8_t)(sum / 4));
        }
    }
}

// 半字节点阵（w×h，按行存）贴到界面 (x0, y0)。帧缓冲是倒置竖屏时直接按它的排布写：界面上一列是缓冲里同一行的连续
// 半字节，不用每个点都过一遍 epd_draw_pixel 的旋转和边界判断（桌面一页二十来个图块，逐点画要一两百毫秒）；其他
// 排布逐点画。两种写法结果逐像素一样。/ Paste a half-byte bitmap (w x h, row-major) at UI (x0, y0). With the
// framebuffer in inverted portrait, write its layout directly: a UI column is a run of nibbles in one buffer row, so no
// point goes through epd_draw_pixel's rotation and bounds checks (a desktop page of twenty-odd tiles took one or two
// hundred milliseconds point by point); other layouts draw point by point. Both give identical pixels.
static void blit_nib(const uint8_t* src, int w, int h, int x0, int y0) {
    uint8_t* fb = tui_fb();
    const int sw = tui_w(), sh = tui_h();
    if (epd_get_rotation() == EPD_ROT_INVERTED_PORTRAIT && epd_height() == sw && epd_width() == sh) {
        for (int x = 0; x < w; x++) {
            const int ux = x0 + x;
            if (ux < 0 || ux >= sw) continue;
            uint8_t* row = fb + (size_t)(sw - 1 - ux) * (size_t)(sh / 2);
            for (int y = 0; y < h; y++) {
                const int px = y0 + y;
                if (px < 0) continue;
                if (px >= sh) break;
                const uint8_t n = nib_get(src, (size_t)y * w + x) & 0x0F;
                uint8_t* b = row + px / 2;
                *b = (px & 1) ? (uint8_t)((*b & 0x0F) | (n << 4)) : (uint8_t)((*b & 0xF0) | n);
            }
        }
        return;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) epd_draw_pixel(x0 + x, y0 + y, nib_get(src, (size_t)y * w + x), fb);
}

static void blit(const uint8_t* px, int size, int x0, int y0) { blit_nib(px, size, size, x0, y0); }

// 铺了背景时：圆角方块外面的点（中心不在形状里的）不画，露出背景。/ Over a background: dots outside the rounded square
// (centre not in the shape) are skipped so the background shows.
static void blit_rounded(const uint8_t* px, int size, int x0, int y0) {
    const float c = size / 2.0f, half = size * 0.44f, rad = size * 0.26f;
    uint8_t* fb = tui_fb();
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            const float dx = x + 0.5f - c, dy = y + 0.5f - c;
            const float ax = fabsf(dx) - (half - rad), ay = fabsf(dy) - (half - rad);
            if (fabsf(dx) > half || fabsf(dy) > half || (ax > 0 && ay > 0 && ax * ax + ay * ay > rad * rad)) continue;
            epd_draw_pixel(x0 + x, y0 + y, nib_get(px, (size_t)y * size + x), fb);
        }
}

// 图片图标：解成正方形（短边铺满）。/ Picture icon: decoded into a square (the short side fills it).
static uint8_t* load_square(const char* path, int size, int* w, int* h) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* data = n > 0 && n <= 512 * 1024 ? heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    const bool ok = data && fread(data, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    uint8_t* px = NULL;
    uint16_t pw = 0, ph = 0;
    if (ok) book_image_decode_fit(data, (size_t)n, (unsigned)size, (unsigned)size, false, &px, &pw, &ph);
    heap_caps_free(data);
    if (!px || !pw || !ph) {
        free(px);
        return NULL;
    }
    *w = pw;
    *h = ph;
    return px;
}

void ticon_tile(int x0, int y0, int size, const char* icon, const char* name) {
    (void)name;
    if (size <= 0) return;
    const bool file = icon && icon[0] == '/';
    int glyph = glyph_find(icon);
    if (glyph < 0) glyph = glyph_find("app");
    char key[200];
    snprintf(key, sizeof(key), "%s", file ? icon : GLYPHS[glyph].name);
    tile_t* t = cache_get(key, size);
    if (!t && (t = cache_new(key, size)) != NULL && !disk_load(t, key, glyph, file)) {
        const int64_t t0 = esp_timer_get_time();
        int iw = 0, ih = 0;
        uint8_t* img = file ? load_square(icon, size, &iw, &ih) : NULL;
        render_tile(t->px, size, glyph, img, iw, ih);   // 图片坏了就是通用图形 / A bad picture: generic app
        free(img);
        ESP_LOGI("tos_icons", "tile %s %d computed in %lld ms", key, size, (long long)((esp_timer_get_time() - t0) / 1000));
        disk_save(t, key, glyph, file);
    }
    if (t) {
        if (tui_backdrop()) blit_rounded(t->px, size, x0, y0);
        else blit(t->px, size, x0, y0);
    }
    // 官方图标就是字的（小红书）：在图块上用粗体写。/ Official icons that are wordmarks (Xiaohongshu): bold type on the
    // tile.
    const char* word = file ? NULL : GLYPHS[glyph].tone.word;
    if (word) {
        const int px = size * 25 / 100;
        tui_bold(true);
        tui_text(x0 + size / 2, y0 + size / 2 - px * 6 / 10, px, word, EPD_DRAW_ALIGN_CENTER,
                 GLYPHS[glyph].tone.ink, 0x00, true);
        tui_bold(false);
    }
}

/* ---- 缩略图 / Thumbnails ---- */

// 网格里的图片缩略图：解成装进格子的大小居中画，按“路径 + 大小”缓存最近的几张（一页网格），翻回来不用再解。
// Picture thumbnails in grids: decoded to fit the cell and centred, the last few (one grid page) cached by path and
// size so turning back does not decode again.
// 缩略图缓存几张也按 PSRAM 总量定（8 MB 时 12 张）。/ The thumbnail count follows the PSRAM size too (12 at 8 MB).
static int THUMB_N;

typedef struct {
    char path[200];
    int w, h, cw, ch;
    uint8_t* px;
    uint32_t used;
} thumb_t;

static thumb_t* s_thumbs;

static bool thumb_slots(void) {
    if (s_thumbs) return true;
    const int n = tos_mem_thumbs();
    s_thumbs = heap_caps_calloc((size_t)n, sizeof(thumb_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_thumbs) return false;
    THUMB_N = n;
    return true;
}

bool ticon_thumb_shown(const char* path) {
    for (int i = 0; path && i < THUMB_N; i++)
        if (s_thumbs[i].px && !strcmp(s_thumbs[i].path, path)) return true;
    return false;
}

void ticon_flush_thumbs(void) {
    for (int i = 0; i < THUMB_N; i++) {
        free(s_thumbs[i].px);
        s_thumbs[i] = (thumb_t){0};
    }
}

// 等比铺满 dw×dh、从中间裁（最近邻）。/ Fill dw x dh keeping proportions, cropped from the middle (nearest
// neighbour).
static uint8_t* crop_fill(const uint8_t* src, int sw, int sh, int dw, int dh) {
    // 输出是半字节灰度（见上面）。/ The output is half-byte gray (see above).
    uint8_t* out = malloc(nib_bytes((size_t)dw * dh));
    if (!out) return NULL;
    // 比例 = max(dw/sw, dh/sh)，用整数比较两个比例。/ Scale = max(dw/sw, dh/sh), compared in integers.
    const bool by_w = (long)dw * sh >= (long)dh * sw;
    const long num = by_w ? sw : sh, den = by_w ? dw : dh;
    const int ox = (int)((sw - (long)dw * num / den) / 2), oy = (int)((sh - (long)dh * num / den) / 2);
    for (int y = 0; y < dh; y++) {
        int sy = oy + (int)((long)y * num / den);
        if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < dw; x++) {
            int sx = ox + (int)((long)x * num / den);
            if (sx >= sw) sx = sw - 1;
            nib_put(out, (size_t)y * dw + x, src[(size_t)sy * sw + sx]);
        }
    }
    return out;
}

/* ---- 卡上的缩略图缓存 / Thumbnail cache on the card ---- */

// 内存里只留一页网格的缩略图，大照片每次回来都要从卡上读整张再解码（一张一百多毫秒）。解得慢的（读加解码超过
// THUMB_SAVE_MS）把画好的格子大小半字节灰度存进 TF 卡上的打包缓存 TreaderOS/thumbs.pack（两段各 16 MB，共 32 MB 封顶，
// 写满一段就清掉较旧的那段），下次直接读这一份。只存卡上的普通图片文件：打包缓存里的（服务器已经缩好的小图）和
// fs.makeCover 的封面本来就快，不存。key 是路径、大小、修改时间和格子大小的哈希，原图换了自然认不出来，旧的随换段
// 作废。写卡不在画的时候做：先记下来，主循环空闲时（tos_ui_thumbs_idle）一轮写一张。
// Memory keeps only one grid page of thumbnails, so a large photo is read whole from the card and decoded again (over
// 100 ms each) every time it comes back. Slow ones (read plus decode over THUMB_SAVE_MS) have their finished cell-sized
// half-byte gray stored in the pack cache TreaderOS/thumbs.pack on the TF card (two 16 MB segments, 32 MB at most, the
// older segment emptied when one fills), and are read from there next time. Only plain picture files on the card are
// stored: entries in pack caches (small copies a server already made) and fs.makeCover covers are fast anyway. The key
// hashes the path, size, mtime and cell size, so a changed original is simply not recognised and the old copy goes
// with its segment. Writing is never done while drawing: it is noted and the main loop writes one per pass when idle
// (tos_ui_thumbs_idle).
#define THUMB_PACK "/sdcard/TreaderOS/thumbs.pack"
#define THUMB_SEG (16u * 1024 * 1024)
#define THUMB_SAVE_MS 50
#define THUMB_TODO 16

typedef struct {
    char key[96];
    char path[200];
    int cw, ch;
} thumb_todo_t;

// 待写清单放 PSRAM（第一次要记时分配），不占内部内存。/ The to-write list lives in PSRAM (allocated on first
// note), not internal RAM.
static thumb_todo_t* s_todo;
static int s_todo_n;
static int s_save_ms = THUMB_SAVE_MS;

void ticon_thumb_save_ms(int ms) { s_save_ms = ms; }

static uint64_t fnv64(uint64_t h, const void* p, size_t n) {
    const uint8_t* b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

// 普通图片文件的缓存 key；打包缓存里的、读不到大小的给 false。/ The cache key of a plain picture file; false for pack
// entries and files that will not stat.
static bool thumb_key(const char* path, EpdRect r, char* out, size_t cap) {
    if (strchr(path, '#')) return false;
    struct stat st;
    if (stat(path, &st) != 0) return false;
    static bool sized;
    if (!sized) {
        sized = true;
        tos_pack_segment_size(THUMB_PACK, THUMB_SEG);
    }
    const int64_t size = st.st_size, mtime = st.st_mtime;
    const int format = 1;   // 存法换了就加一 / Bump when the stored format changes
    uint64_t h = 14695981039346656037ull;
    h = fnv64(h, path, strlen(path));
    h = fnv64(h, &size, sizeof(size));
    h = fnv64(h, &mtime, sizeof(mtime));
    h = fnv64(h, &format, sizeof(format));
    snprintf(out, cap, THUMB_PACK "#g%dx%d-%016llx", r.width, r.height, (unsigned long long)h);
    return true;
}

// 记下一张要存（或要挪到新段）的缩略图，同一张不重复记；满了丢掉最早的。/ Note a thumbnail to store (or move to
// the current segment), once each; when full the oldest is dropped.
static void thumb_note(const char* key, const char* path, EpdRect r) {
    if (!s_todo && !(s_todo = heap_caps_calloc(THUMB_TODO, sizeof(thumb_todo_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)))
        return;
    for (int i = 0; i < s_todo_n; i++)
        if (!strcmp(s_todo[i].key, key)) return;
    if (s_todo_n == THUMB_TODO) memmove(s_todo, s_todo + 1, sizeof(s_todo[0]) * --s_todo_n);
    thumb_todo_t* d = &s_todo[s_todo_n++];
    snprintf(d->key, sizeof(d->key), "%s", key);
    snprintf(d->path, sizeof(d->path), "%s", path);
    d->cw = r.width;
    d->ch = r.height;
}

bool tos_ui_thumbs_idle(void) {
    while (s_todo_n) {
        const thumb_todo_t d = s_todo[0];
        memmove(s_todo, s_todo + 1, sizeof(s_todo[0]) * --s_todo_n);
        // 还在内存里才写（看图时缩略图已经放掉，就算了，下次再来）。/ Written only while still in memory (once
        // thumbnails were freed for viewing, it waits for next time).
        for (int i = 0; i < THUMB_N; i++) {
            const thumb_t* t = &s_thumbs[i];
            if (!t->px || t->cw != d.cw || t->ch != d.ch || t->w != d.cw || t->h != d.ch || strcmp(t->path, d.path))
                continue;
            const int64_t t0 = esp_timer_get_time();
            const bool ok = tos_pack_put(d.key, t->px, nib_bytes((size_t)t->w * t->h));
            // 存好的不记（每张一行太吵），存不进去才记。/ Saved ones are not logged (a line each is noise); only
            // failures are.
            if (!ok)
                ESP_LOGW("tos_icons", "thumb %s: not saved to the card cache (%lld ms)", d.path,
                         (long long)((esp_timer_get_time() - t0) / 1000));
            return true;
        }
    }
    return false;
}

// 从卡上缓存取一张；有就给出半字节灰度（malloc 来的），在较旧那段的记下来挪到新段。/ Take one from the card cache:
// the half-byte gray (malloc'd) when present, noted for moving when it sits in the older segment.
static uint8_t* thumb_cached(const char* key, const char* path, EpdRect r) {
    size_t len = 0;
    uint8_t* data = tos_pack_read(key, &len);
    if (!data) return NULL;
    uint8_t* px = len == nib_bytes((size_t)r.width * r.height) ? malloc(len) : NULL;
    if (px) memcpy(px, data, len);
    heap_caps_free(data);
    if (px && tos_pack_old(key)) thumb_note(key, path, r);
    return px;
}

// 把一张放进内存里的缩略图槽（空的先用，否则换掉最久没用的）。/ Put a thumbnail in a memory slot (an empty one
// first, else the least recently used).
static thumb_t* thumb_keep(const char* path, EpdRect r, uint8_t* px, uint16_t w, uint16_t h) {
    thumb_t* t = &s_thumbs[0];
    for (int i = 0; i < THUMB_N; i++) {
        if (!s_thumbs[i].px) {
            t = &s_thumbs[i];
            break;
        }
        if (s_thumbs[i].used < t->used) t = &s_thumbs[i];
    }
    free(t->px);
    *t = (thumb_t){.w = w, .h = h, .cw = r.width, .ch = r.height, .px = px};
    snprintf(t->path, sizeof(t->path), "%s", path);
    return t;
}

bool ticon_thumb(EpdRect r, const char* path) {
    if (!path || r.width <= 0 || r.height <= 0 || !thumb_slots()) return false;
    thumb_t* t = NULL;
    for (int i = 0; i < THUMB_N; i++)
        if (s_thumbs[i].px && s_thumbs[i].cw == r.width && s_thumbs[i].ch == r.height && !strcmp(s_thumbs[i].path, path)) {
            t = &s_thumbs[i];
            break;
        }
    char ck[96];
    const bool keyed = !t && thumb_key(path, r, ck, sizeof(ck));
    if (keyed) {
        uint8_t* px = thumb_cached(ck, path, r);
        if (px) t = thumb_keep(path, r, px, (uint16_t)r.width, (uint16_t)r.height);
    }
    if (!t) {
        const int64_t t0 = esp_timer_get_time();
        uint8_t* data = NULL;
        long n = 0;
        bool ok = false;
        size_t plen = 0;
        if ((data = tos_pack_read(path, &plen)) != NULL) {
            // 打包缓存里的一条（列表缩略图）。/ An entry in a pack cache (list thumbnails).
            n = (long)plen;
            ok = true;
        } else {
            // 打包缓存的路径读不出来：记一行（以前这里不吭声，只画灰块）。/ A pack-cache path that will not read: log a
            // line (this used to stay silent and only draw gray).
            if (strchr(path, '#')) {
                // 还没下来是常事（画灰块），不记；包里有却读不出来才记。/ Not fetched yet is normal (a gray block) and
                // not logged; only an entry the pack has but cannot read is.
                if (tos_pack_stat(path, NULL)) ESP_LOGW("tos_icons", "thumb %s: in its pack but unreadable", path);
                return false;
            }
            FILE* f = fopen(path, "rb");
            if (!f) return false;
            fseek(f, 0, SEEK_END);
            n = ftell(f);
            fseek(f, 0, SEEK_SET);
            data = n > 0 && n <= 8 * 1024 * 1024 ? heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
            ok = data && fread(data, 1, (size_t)n, f) == (size_t)n;
            fclose(f);
        }
        uint8_t* px = NULL;
        uint16_t w = 0, h = 0;
        if (ok && n > 8 && !memcmp(data, "TRC1", 4)) {
            // 封面缓存（fs.makeCover）：原样的灰度像素，铺满格子、从中间裁。/ A cover cache (fs.makeCover): raw gray
            // pixels, filling the cell cropped from the middle.
            const int sw = data[4] | data[5] << 8, sh = data[6] | data[7] << 8;
            if (sw > 0 && sh > 0 && (long)sw * sh + 8 <= n) {
                px = crop_fill(data + 8, sw, sh, r.width, r.height);
                if (px) {
                    w = (uint16_t)r.width;
                    h = (uint16_t)r.height;
                }
            }
        } else if (ok) {
            // 解成铺满格子的大小再从中间裁，格子比例和封面不一样也不留灰边。/ Decode to fill the cell, then crop from
            // the middle, so no gray bands when the cell and cover proportions differ.
            uint8_t* dec = NULL;
            uint16_t dw = 0, dh = 0;
            bool got = book_image_decode_fit(data, (size_t)n, (unsigned)r.width, (unsigned)r.height, true, &dec, &dw, &dh);
            if (!got) {
                // 解不开多半是 PSRAM 碎了：放掉别的缩略图再试一次。/ A failure is usually fragmented PSRAM: free the
                // other thumbnails and try once more.
                ESP_LOGW("tos_icons", "thumb %s: %s; retrying with the cache freed", path, book_image_last_error());
                ticon_flush_thumbs();
                got = book_image_decode_fit(data, (size_t)n, (unsigned)r.width, (unsigned)r.height, true, &dec, &dw, &dh);
            }
            if (!got || !dw || !dh)
                ESP_LOGW("tos_icons", "thumb %s: decode got %d %ux%u (%s)", path, (int)got, (unsigned)dw, (unsigned)dh,
                         book_image_last_error());
            if (got && dw && dh) {
                px = crop_fill(dec, dw, dh, r.width, r.height);
                if (!px) {
                    // 裁剪那块要不到：放掉别的缩略图再要一次。/ The crop buffer would not allocate: free the other
                    // thumbnails and ask once more.
                    ticon_flush_thumbs();
                    px = crop_fill(dec, dw, dh, r.width, r.height);
                }
                if (!px)
                    ESP_LOGW("tos_icons", "thumb %s: crop %dx%d from %ux%u failed, largest PSRAM %u KB", path, r.width,
                             r.height, (unsigned)dw, (unsigned)dh,
                             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024));
                if (px) {
                    w = (uint16_t)r.width;
                    h = (uint16_t)r.height;
                }
            }
            free(dec);
        }
        heap_caps_free(data);
        if (!px || !w || !h) {
            ESP_LOGW("tos_icons", "thumb %s: %ld bytes, not drawn (%s), PSRAM free %u KB largest %u KB", path, n,
                     book_image_last_error(), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024));
            free(px);
            return false;
        }
        t = thumb_keep(path, r, px, w, h);
        if (keyed && w == r.width && h == r.height && (esp_timer_get_time() - t0) / 1000 >= s_save_ms)
            thumb_note(ck, path, r);
    }
    t->used = ++s_tick;
    blit_nib(t->px, t->w, t->h, r.x + (r.width - t->w) / 2, r.y + (r.height - t->h) / 2);
    return true;
}

void ticon_badge(int x0, int y0, int size, const char* icon) {
    const int g = icon && icon[0] != '/' ? glyph_find(icon) : -1;
    // 照官方做的配色、字标、图片：用它的图块；默认浅灰的图形只画黑色图形，不要底。/ Official colours, wordmarks and
    // pictures use their tile; plain light pictograms draw just the black glyph with no backing.
    if (g < 0 || GLYPHS[g].tone.word || GLYPHS[g].tone.top != 0xE4 || GLYPHS[g].tone.ink2 != 0x60) {
        ticon_tile(x0, y0, size, icon, NULL);
        return;
    }
    ticon_glyph(x0 + size / 2, y0 + size / 2, size * 60 / 100, icon, 0x00);
}

// 覆盖率缓存：同一个图形、同一个边长只算一次。设置页滚动每一格都要重画十几枚 32px 图形，每次重新 4×4 超采样
// （32×32×16 次命中判断）是卡顿的大头。/ Coverage cache: one glyph at one size is computed once. Scrolling the
// settings page redraws a dozen 32 px glyphs per notch and re-running the 4×4 supersampling each time is the main cost.
#define GLYPH_COV_N 32
static struct { short g; short size; uint8_t* cov; } s_gcov[GLYPH_COV_N];
static int s_gcov_next;

static uint8_t* glyph_cov(int g, int size) {
    for (int i = 0; i < GLYPH_COV_N; i++)
        if (s_gcov[i].cov && s_gcov[i].g == g && s_gcov[i].size == size) return s_gcov[i].cov;
    uint8_t* cov = heap_caps_malloc((size_t)size * (size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cov) return NULL;
    const float half = size / 2.0f;
    const int n = size <= 40 ? 4 : 2, total = n * n;
    const float step = 1.0f / (float)n;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int hits = 0;
            for (int s = 0; s < total; s++) {
                const float px = (x + step * ((s % n) + 0.5f) - half) / half;
                const float py = (y + step * ((s / n) + 0.5f) - half) / half;
                hits += glyph_hit(g, px, py);
            }
            cov[(size_t)y * size + x] = (uint8_t)(hits * 255 / total);
        }
    const int slot = s_gcov_next++ % GLYPH_COV_N;
    heap_caps_free(s_gcov[slot].cov);
    s_gcov[slot].g = (short)g;
    s_gcov[slot].size = (short)size;
    s_gcov[slot].cov = cov;
    return cov;
}

void ticon_glyph(int cx, int cy, int size, const char* icon, uint8_t ink) {
    const int g = glyph_find(icon);
    if (g < 0 || size <= 0) return;
    // 小图标 4×4 超采样，大图标 2×2：28 px 的细弧在 2×2 下会把弧间空隙糊连，4×4 才分得开（对掩模的 RMS 从 0.094
    // 降到 0.065）；40 px 以上本来就分得开，采样翻四倍只是白烧时间。
    // / 4x4 supersampling for small glyphs, 2x2 above: at 28 px, 2x2 merges the gaps between thin arcs, 4x4 keeps
    // them apart (RMS against the mask drops from 0.094 to 0.065); past 40 px they already separate, and four times
    // the samples would only burn time.
    const uint8_t* cov = glyph_cov(g, size);
    if (!cov) return;
    uint8_t* fb = tui_fb();
    const int x0 = cx - size / 2, y0 = cy - size / 2;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            const int c = cov[(size_t)y * size + x];
            if (!c) continue;
            epd_draw_pixel(x0 + x, y0 + y, (uint8_t)(0xFF - (0xFF - ink) * c / 255), fb);
        }
}
