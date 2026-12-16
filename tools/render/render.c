/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：电脑上的渲染测试台。用设备同一份 tos_ui、字体和演示代码，在 100 / 130 / 200 三档显示大小画出 PNG，
 * 并模拟点按，打印每次提交选的刷新方式，和预期不符就算失败。epdiy 只替换了画点和填矩形。
 *
 * English: Host render bench. Using the device's own tos_ui, font and demo code, it draws PNGs at display sizes
 * 100 / 130 / 200, simulates taps and prints the refresh mode chosen by each commit, failing when it differs from the
 * expectation. Only epdiy's pixel and rectangle drawing are replaced.
 *
 * 冻结：只在电脑上跑。/ Frozen: host-only.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#include "epdiy.h"
#include "tos_demo.h"
#include "tos_ui.h"
#include "ttf_font.h"

#define W 684
#define H 1216

static uint8_t s_fb[W * H / 2];
static long s_offscreen;

/* ---- epdiy 替身 / epdiy shim ---- */

void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* fb) {
    if (x < 0 || y < 0 || x >= W || y >= H) {
        if (color < 0xC0) s_offscreen++;
        return;
    }
    // 和设备一样是倒置竖屏：界面 (x, y) 在面板上是 (y, W - 1 - x)。/ Inverted portrait as on the device: UI (x, y)
    // is panel (y, W - 1 - x).
    const int px = y, py = W - 1 - x;
    uint8_t* b = &fb[py * H / 2 + px / 2];
    if (px % 2) *b = (*b & 0x0F) | (color & 0xF0);
    else *b = (*b & 0xF0) | (color >> 4);
}
static uint8_t px_get(const uint8_t* fb, int x, int y) {
    const int px = y, py = W - 1 - x;
    const uint8_t b = fb[py * H / 2 + px / 2];
    return px % 2 ? (b & 0xF0) : (uint8_t)(b << 4);
}
void epd_fill_rect(EpdRect r, uint8_t color, uint8_t* fb) {
    for (int y = r.y; y < r.y + r.height; y++)
        for (int x = r.x; x < r.x + r.width; x++) epd_draw_pixel(x, y, color, fb);
}
int epd_rotated_display_width(void) { return W; }
int epd_rotated_display_height(void) { return H; }
int epd_width(void) { return H; }
enum EpdRotation epd_get_rotation(void) { return EPD_ROT_INVERTED_PORTRAIT; }
void epd_set_rotation(enum EpdRotation rotation) { (void)rotation; }
int epd_height(void) { return W; }

/* ---- PNG ---- */

static void put32(FILE* f, uint32_t v) {
    const uint8_t b[4] = {v >> 24, v >> 16, v >> 8, v};
    fwrite(b, 1, 4, f);
}
static void chunk(FILE* f, const char* type, const uint8_t* data, uint32_t len) {
    put32(f, len);
    fwrite(type, 1, 4, f);
    if (len) fwrite(data, 1, len, f);
    uint32_t crc = crc32(0, (const Bytef*)type, 4);
    if (len) crc = crc32(crc, data, len);
    put32(f, crc);
}
static void write_png(const char* path) {
    const size_t row = W + 1, raw_len = row * H;
    uint8_t* raw = malloc(raw_len);
    for (int y = 0; y < H; y++) {
        raw[y * row] = 0;
        for (int x = 0; x < W; x++) raw[y * row + 1 + x] = (uint8_t)((px_get(s_fb, x, y) >> 4) * 17);
    }
    uLongf zlen = compressBound(raw_len);
    uint8_t* z = malloc(zlen);
    compress2(z, &zlen, raw, raw_len, 9);
    FILE* f = fopen(path, "wb");
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13] = {0};
    ihdr[2] = W >> 8; ihdr[3] = W & 0xFF;
    ihdr[6] = H >> 8; ihdr[7] = H & 0xFF;
    ihdr[8] = 8;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zlen);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
}

// 给 apps.c 用：同一块帧缓冲和 PNG 输出。/ For apps.c: the same framebuffer and PNG writer.
uint8_t* host_fb(void) { return s_fb; }
// 一个点的灰度（0 黑～255 白）。/ One pixel's gray (0 black to 255 white).
int host_px(int x, int y) { return (px_get(s_fb, x, y) >> 4) * 17; }
void host_png(const char* path) { write_png(path); }

#ifndef TOS_APPS_RUNNER
/* ---- 场景 / Scenes ---- */

static const char* s_out;
static int s_bad, s_shots;

static const char* mode_name(tos_refresh_t m) {
    return m == TOS_REFRESH_DU ? "DU" : m == TOS_REFRESH_GL16 ? "GL16" : m == TOS_REFRESH_GC16 ? "GC16" : "none";
}

static void shot(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s_%d.png", s_out, name, tos_ui_scale());
    write_png(path);
    s_shots++;
    if (s_offscreen) {
        printf("CHECK %s %d%%: %ld ink pixels off screen\n", name, tos_ui_scale(), s_offscreen);
        s_bad++;
    }
    s_offscreen = 0;
}

static void expect(const char* what, tos_present_t p, tos_refresh_t want) {
    const bool ok = p.mode == want;
    s_bad += !ok;
    printf("%-5s %3d%% %-28s -> %-4s %dx%d+%d+%d%s\n", ok ? "ok" : "CHECK", tos_ui_scale(), what, mode_name(p.mode),
           p.area.width, p.area.height, p.area.x, p.area.y, ok ? "" : " (unexpected)");
}

static tos_present_t commit(int how) { return tos_ui_commit(demo_build(), (tos_commit_t)how); }

// 模拟点一下：按下、抬起、交给演示处理、提交。返回那次提交的刷新方式。/ Simulate a tap: press, release, hand to the
// demo, commit. Returns the refresh of that commit.
static tos_present_t tap(int handler, int index) {
    int x, y;
    // 放大后可能被挤到后面几页，翻过去找。/ Scaled up it may sit on a later page; turn to find it.
    bool hit = tos_ui_find(handler, index, &x, &y);
    if (!hit)
        while (tos_ui_page() > 0) tos_ui_turn(-1);
    hit = hit || tos_ui_find(handler, index, &x, &y);
    while (!hit && tos_ui_page() + 1 < tos_ui_pages()) {
        tos_ui_turn(1);
        hit = tos_ui_find(handler, index, &x, &y);
    }
    if (!hit) {
        printf("CHECK %3d%% tap %d not found\n", tos_ui_scale(), handler);
        s_bad++;
        return (tos_present_t){0};
    }
    const tos_present_t down = tos_ui_press(x, y);
    if (down.mode != TOS_REFRESH_DU && down.mode != TOS_REFRESH_NONE) {
        printf("CHECK %3d%% press %d gave %s\n", tos_ui_scale(), handler, mode_name(down.mode));
        s_bad++;
    }
    tos_present_t out;
    const tos_event_t ev = tos_ui_release(true, &out);
    const int how = demo_handle(ev);
    return how < 0 ? out : commit(how);
}

void ticon_flush_thumbs(void);

// 小字号底栏保留抗锯齿；取消按压应逐像素恢复，修改过灰阶时需灰阶刷。
// Small dock labels retain antialiasing; cancelling a press restores every pixel and any altered gray needs GL16.
static void dock_labels(void) {
    const char* labels[]={"Wi-Fi","应用","设置"};
    uint8_t* before=malloc(sizeof(s_fb));
    if (!before) { s_bad++;return; }
    for (int depth=0;depth<3;depth++) {
        tos_ui_set_text_depth(depth);
        tos_tree_t* t=tos_tree_new();
        tos_node_t* page=tos_add(t,NULL,TOS_PAGE,"Dock text");
        tos_node_t* dock=tos_add(t,page,TOS_DOCK,NULL);
        for (int i=0;i<3;i++) {
            tos_node_t* n=tos_add(t,dock,TOS_BUTTON,labels[i]);
            n->on_tap=100+i; // No pictogram: the current dock renders the fallback label.
        }
        tos_ui_commit(t,TOS_COMMIT_ENTER);
        char name[32];snprintf(name,sizeof(name),"dock_depth_%d",depth);shot(name);
        for (int i=0;i<3;i++) {
            int x,y;
            if (!tos_ui_find_text(labels[i],&x,&y)) { s_bad++;continue; }
            const int dx=(40*tos_ui_scale()+50)/100,dy=(16*tos_ui_scale()+50)/100;
            unsigned gray=0,black=0;
            for (int yy=y-dy;yy<y+dy;yy++) for (int xx=x-dx;xx<x+dx;xx++) {
                const uint8_t v=px_get(s_fb,xx,yy);
                gray+=v>0 && v<0xf0;black+=v==0;
            }
            const bool smooth=gray>0 && black>0;
            printf("%-5s %3d%% dock %s depth %d: %u gray edge, %u black pixels\n",
                   smooth?"ok":"CHECK",tos_ui_scale(),labels[i],depth,gray,black);
            s_bad+=!smooth;
            memcpy(before,s_fb,sizeof(s_fb));
            tos_ui_press(x,y);
            bool changed_gray=false;
            for (size_t p=0;p<sizeof(s_fb);p++) for (int shift=0;shift<8;shift+=4) {
                const uint8_t old=(before[p]>>shift)&15,now=(s_fb[p]>>shift)&15;
                changed_gray|=old>0 && old<15 && old!=now;
            }
            tos_present_t out;
            tos_ui_release(false,&out);
            if (memcmp(before,s_fb,sizeof(s_fb)) || (changed_gray && out.mode!=TOS_REFRESH_GL16)) {
                printf("CHECK dock label press must restore coverage with the right refresh\n");s_bad++;
            }
        }
    }
    free(before);
    tos_ui_set_text_depth(0);
}

static void scenes(void) {
    demo_init();
    expect("enter home", commit(TOS_COMMIT_ENTER), TOS_REFRESH_GC16);
    shot("home");
    // Material 3 的开关关着是灰框灰点，要灰阶刷。/ A Material 3 switch is gray when off, so it needs a gray refresh.
    expect("toggle switch", tap(H_FAST, 0), TOS_REFRESH_GL16);
    // 分段选择的轨道是浅灰，换选中要灰阶刷。/ The segmented track is light gray, so a new pick needs a gray refresh.
    expect("pick tab", tap(H_TABS, 2), TOS_REFRESH_GL16);
    shot("home_changed");
    expect("progress +20", tap(H_SYNC, 0), TOS_REFRESH_GL16);
    expect("open list", tap(H_LIST, 0), TOS_REFRESH_GL16);
    shot("list");
    expect("check a row", tap(H_CHECK + 1, 0), TOS_REFRESH_GL16);
    expect("next page", tos_ui_turn(1), TOS_REFRESH_GL16);
    shot("list_p2");
    demo_set_screen(DEMO_TEXT);
    expect("open text", commit(TOS_COMMIT_NAV), TOS_REFRESH_GL16);
    shot("text");
    tos_ui_turn(1);
    shot("text_p2");
    demo_set_screen(DEMO_GRID);
    commit(TOS_COMMIT_NAV);
    shot("grid");
    // 标签多的一页：每个标签都能在某一页找到，最后一个也能点上。/ Many labels: every label is on some page and the
    // last one can be tapped.
    demo_set_screen(DEMO_CHIPS);
    commit(TOS_COMMIT_NAV);
    shot("chips");
    {
        // 标签多了是两行胶囊加“更多 ›”（照 Treader）：换批不翻整页、不通知应用，所有标签都换得到，封面网格还在第一页。
        // Many labels make two rows of chips plus "更多 ›" (as Treader): switching batches does not turn the page or tell
        // the app, every label can be reached, and the cover grid stays on page one.
        static const char* const want[] = {"类型一", "超能力", "最后一个", "作品 9", "检查更新"};
        int more_taps = 0;
        for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
            int x, y, pg;
            bool found = false;
            while (tos_ui_page() > 0) tos_ui_turn(-1);
            for (int k = 0; k < 6 && !(found = tos_ui_find_text(want[i], &x, &y)); k++) {
                if (!tos_ui_find_text("更多 ›", &x, &y)) break;
                const tos_present_t d = tos_ui_press(x, y);
                (void)d;
                tos_present_t out;
                const tos_event_t ev = tos_ui_release(true, &out);
                if (ev.handler != TOS_H_NONE) {
                    printf("CHECK %3d%% \"更多\" reached the app\n", tos_ui_scale());
                    s_bad++;
                }
                more_taps++;
            }
            for (pg = 0; pg < 6 && !found && !(found = tos_ui_find_text(want[i], &x, &y)); pg++) tos_ui_turn(1);
            if (!found || x < 0 || x >= W || y < 0 || y >= H) {
                printf("CHECK %3d%% chip \"%s\" not reachable\n", tos_ui_scale(), want[i]);
                s_bad++;
            }
        }
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        if (tos_ui_pages() > 1) {
            tos_ui_turn(1);
            shot("chips_p2");
        }
    }
    // 帖子卡片：每张都能翻到（最后一条评论也在），截前两页。/ Post cards: every card can be reached (the last comment
    // too); the first two pages are shot.
    demo_set_screen(DEMO_POSTS);
    commit(TOS_COMMIT_NAV);
    shot("posts");
    {
        static const char* const want[] = {"作者 1 号", "作者 5 号", "最后一条评论"};
        for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
            int x, y, pg;
            bool found = false;
            while (tos_ui_page() > 0) tos_ui_turn(-1);
            for (pg = 0; pg < 8 && !(found = tos_ui_find_text(want[i], &x, &y)); pg++) tos_ui_turn(1);
            if (!found) {
                printf("CHECK %3d%% post \"%s\" not reachable\n", tos_ui_scale(), want[i]);
                s_bad++;
            }
        }
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        tos_ui_turn(1);
        shot("posts_p2");
        // 翻到第二页、图都画出来以后，应用在后台重画同样的内容（取别的缩略图时）不该再刷：以前第二页的卡片在上次提交时
        // 不在屏上、没记过“图已显示”，这一下整页又刷一遍。/ After turning to page two with its pictures drawn, the app
        // redrawing the same content in the background (while fetching other thumbnails) must not refresh: page two's
        // cards used to be off screen at the last commit with no "picture shown" noted, so this refreshed the page again.
        ticon_flush_thumbs();
        commit(TOS_COMMIT_NAV);
        tos_ui_turn(1);
        expect("posts p2 redrawn unchanged", commit(TOS_COMMIT_UPDATE), TOS_REFRESH_NONE);
        tos_ui_turn(1);
        expect("posts p3 redrawn unchanged", commit(TOS_COMMIT_UPDATE), TOS_REFRESH_NONE);
    }
    demo_set_screen(DEMO_SETTINGS);
    commit(TOS_COMMIT_NAV);
    shot("settings");
    expect("no change", commit(TOS_COMMIT_UPDATE), TOS_REFRESH_NONE);
}

// 页面自己的正文设置（固件 0.0.36 起）：正文字号、行距档位、系统正文字号都改变排版；点正文左右两边翻页，中间和
// 没开的页面不翻。/ The page's own body text settings (firmware 0.0.36+): the text size, the line spacing level and the
// system body size all change the layout; tapping the body's left or right side turns pages, the middle and pages
// without it do not.
static tos_tree_t* reading_page(bool tap, int step, int lead) {
    tos_tree_t* t = tos_tree_new();
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "在线看");
    page->flags |= TOS_F_BACK;
    static char text[48000];
    if (!text[0]) {
        for (int i = 0; i < 120; i++) {
            char para[400];
            snprintf(para, sizeof(para), "%s　　第%d段。汪淼觉得，来找他的这四个人是一个奇怪的组合：两名警察和两名军人，如果那两个军人是武警还算正常，但这是两名陆军军官。",
                     i ? "\n" : "", i + 1);
            strcat(text, para);
        }
    }
    tos_add(t, page, TOS_TEXT, text);
    tos_tree_page_opts(t, tap, step, lead);
    return t;
}

static void page_text_opts(void) {
    tos_ui_commit(reading_page(false, 0, 0), TOS_COMMIT_NAV);
    const int base = tos_ui_pages();
    if (tos_ui_scale() == 100) shot("text_size_default");
    tos_ui_commit(reading_page(false, 2, 0), TOS_COMMIT_UPDATE);
    const int bigger = tos_ui_pages();
    if (tos_ui_scale() == 100) shot("text_size_plus2");
    tos_ui_commit(reading_page(false, 0, 4), TOS_COMMIT_UPDATE);
    const int looser = tos_ui_pages();
    if (tos_ui_scale() == 100) shot("text_lead_loose");
    tos_ui_commit(reading_page(false, 0, 1), TOS_COMMIT_UPDATE);
    const int tighter = tos_ui_pages();
    tos_ui_set_body_size(3);
    tos_ui_commit(reading_page(false, 0, 0), TOS_COMMIT_UPDATE);
    const int system_big = tos_ui_pages();
    tos_ui_set_body_size(TOS_BODY_SIZE_DEFAULT);
    if (!(bigger > base && looser > base && tighter < base && system_big > base)) {
        printf("CHECK %3d%% text options: pages %d, +2 %d, loose %d, tight %d, system large %d\n", tos_ui_scale(), base, bigger,
               looser, tighter, system_big);
        s_bad++;
    }
    // 点左右翻页。/ Tap turning.
    tos_ui_commit(reading_page(true, 0, 0), TOS_COMMIT_NAV);
    tos_present_t out;
    const int y = H / 2;
    tos_ui_press(W - 40, y);
    tos_event_t ev = tos_ui_release(true, &out);
    const bool right = tos_ui_page() == 1 && ev.handler == TOS_H_PAGE && out.mode != TOS_REFRESH_NONE;
    tos_ui_press(W / 2, y);
    ev = tos_ui_release(true, &out);
    const bool middle = tos_ui_page() == 1 && ev.handler == TOS_H_NONE;
    tos_ui_press(40, y);
    ev = tos_ui_release(true, &out);
    const bool left = tos_ui_page() == 0 && ev.handler == TOS_H_PAGE;
    // 第一页再点左边：翻不动，什么也不发生。/ Left again on page one: nothing to turn to, nothing happens.
    tos_ui_press(40, y);
    ev = tos_ui_release(true, &out);
    const bool first = tos_ui_page() == 0 && ev.handler == TOS_H_NONE;
    // 没开的页面点右边不翻。/ A page without it does not turn on a right tap.
    tos_ui_commit(reading_page(false, 0, 0), TOS_COMMIT_NAV);
    tos_ui_press(W - 40, y);
    ev = tos_ui_release(true, &out);
    const bool off = tos_ui_page() == 0 && ev.handler == TOS_H_NONE;
    if (!(right && middle && left && first && off)) {
        printf("CHECK %3d%% tap turning: right %d middle %d left %d first %d off %d\n", tos_ui_scale(), right, middle, left, first, off);
        s_bad++;
    }
}

// 内置图标画成网页用的 PNG（应用商店页用）：每个图形一张 size×size，灰度加透明，图块外面透明。
// TOS_ICONS=<目录> build/render-obj/render 只做这件事（先跑一遍 run.sh 编好）。
// Built-in icons as PNGs for the web (the app store page): one size x size picture per pictogram, gray plus alpha,
// transparent outside the tile. TOS_ICONS=<dir> build/render-obj/render does only this (build with run.sh first).
void ticon_tile(int x0, int y0, int size, const char* icon, const char* name);

static void write_icon_png(const char* path, int size) {
    const size_t row = (size_t)size * 2 + 1, raw_len = row * size;
    uint8_t* raw = calloc(1, raw_len);
    const float r = size / 2.0f;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            const uint8_t g = (uint8_t)((px_get(s_fb, x, y) >> 4) * 17);
            const float dx = x + 0.5f - r, dy = y + 0.5f - r;
            // 圆外的白底透明；阴影（圆下方的浅灰）留着。/ White outside the disc goes transparent; the shadow stays.
            const bool clear = g == 255 && dx * dx + dy * dy > (r - 1) * (r - 1);
            raw[y * row + 1 + x * 2] = g;
            raw[y * row + 2 + x * 2] = clear ? 0 : 255;
        }
    }
    uLongf zlen = compressBound(raw_len);
    uint8_t* z = malloc(zlen);
    compress2(z, &zlen, raw, raw_len, 9);
    FILE* f = fopen(path, "wb");
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13] = {0};
    ihdr[2] = (uint8_t)(size >> 8); ihdr[3] = (uint8_t)size;
    ihdr[6] = (uint8_t)(size >> 8); ihdr[7] = (uint8_t)size;
    ihdr[8] = 8;
    ihdr[9] = 4;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zlen);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
}

static int draw_icons(const char* dir) {
    static const char* const names[] = {"book", "comic", "scroll", "picture", "wifi", "gear", "apps", "check", "plus",
                                        "bubble", "heart", "tomato", "quote", "download", "app", "folder", "x",
                                        "weread", "weibo", "xhs"};
    const int size = 200;
    mkdir(dir, 0755);
    tos_ui_init(s_fb, W, H);
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        memset(s_fb, 0xFF, sizeof(s_fb));
        ticon_tile(0, 0, size, names[i], NULL);
        char path[300];
        snprintf(path, sizeof(path), "%s/%s.png", dir, names[i]);
        write_icon_png(path, size);
    }
    printf("%zu icons in %s\n", sizeof(names) / sizeof(names[0]), dir);
    return 0;
}

int main(int argc, char** argv) {
    const char* out = argc > 1 ? argv[1] : "build/render";
    if (getenv("TOS_ICONS")) {
        ttf_set_base_weight(500);
        ttf_font_init();
        return draw_icons(getenv("TOS_ICONS"));
    }
    mkdir("build", 0755);
    mkdir(out, 0755);
    s_out = out;
    ttf_set_base_weight(500);
    ttf_font_init();
    // 设了 TOS_FONT 就换用这份完整字体（出网页截图用，内置字体缺字）。/ With TOS_FONT set, use that full font
    // (for website screenshots; the built-in one lacks glyphs).
    if (getenv("TOS_FONT")) ttf_font_open(getenv("TOS_FONT"));
    tos_ui_init(s_fb, W, H);
    // 三档显示大小：小、偏大、最大，覆盖缩小与放大两端。/ Three display sizes: small, larger and the maximum.
    static const int scales[] = {100, 130, 200};
    for (int i = 0; i < 3; i++) {
        tos_ui_set_scale(scales[i]);
        dock_labels();
        scenes();
        page_text_opts();
    }
    printf("%d shots, %d need a look\n", s_shots, s_bad);
    return s_bad ? 1 : 0;
}
#endif
