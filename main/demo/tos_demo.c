/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：P1 演示应用（C 写的积木树）：首页、设置、长列表、长文本、封面网格，用来在真机和电脑上检查渲染层。
 * 之后由 JS 应用代替。
 *
 * English: P1 demo app (block trees written in C): home, settings, a long list, long text and a cover grid, used to
 * check the renderer on the device and on the computer. JS apps replace it later.
 *
 * 冻结：只用 tos_ui，不碰硬件，电脑上的渲染工具也编它。/ Frozen: tos_ui only, no hardware; the host renderer builds it
 * too.
 */

#include "tos_demo.h"

#include <stdio.h>

static demo_screen_t s_screen;
static int s_tab, s_progress = 40;
static bool s_fast, s_shelf = true;
static bool s_checked[40];

static const char* const TABS[] = {"全部", "书库", "漫画"};

void demo_init(void) {
    s_screen = DEMO_HOME;
    s_tab = 0;
    s_progress = 40;
    s_fast = false;
    s_shelf = true;
    for (int i = 0; i < 40; i++) s_checked[i] = i % 3 == 0;
}

demo_screen_t demo_screen(void) { return s_screen; }
void demo_set_screen(demo_screen_t s) { s_screen = s; }

static const char* size_name(void) {
    const int s = tos_ui_scale();
    return s >= 200 ? "特大" : s >= 130 ? "大" : "正常";
}

static void row(tos_tree_t* t, tos_node_t* p, const char* text, const char* sub, const char* value, int tap) {
    tos_node_t* r = tos_add(t, p, TOS_ROW, text);
    r->sub = tos_str(t, sub);
    r->value = tos_str(t, value);
    r->on_tap = tap;
    if (tap) r->flags |= TOS_F_CHEVRON;
}

static void build_home(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "TreaderOS");
    tos_node_t* a = tos_add(t, page, TOS_ACTION, "设置");
    a->on_tap = H_SETTINGS;
    tos_node_t* tabs = tos_add(t, page, TOS_TABS, NULL);
    tabs->items = TABS;
    tabs->item_n = 3;
    tabs->num = s_tab;
    tabs->on_tap = H_TABS;
    tos_add(t, page, TOS_SPACER, NULL)->num = 8;
    row(t, page, "长列表", "40 行，按页显示", NULL, H_LIST);
    row(t, page, "长文本", "自动换行和分页", NULL, H_TEXT);
    row(t, page, "封面网格", "三列封面和角标", NULL, H_GRID);
    tos_add(t, page, TOS_SECTION, "状态");
    tos_node_t* tg = tos_add(t, page, TOS_TOGGLE, "快速翻页");
    tg->num = s_fast;
    tg->on_tap = H_FAST;
    tg = tos_add(t, page, TOS_TOGGLE, "书库网格");
    tg->num = s_shelf;
    tg->on_tap = H_SHELF;
    tos_add(t, page, TOS_PROGRESS, "同步进度")->num = s_progress;
    tos_node_t* st = tos_add(t, page, TOS_STACK, NULL);
    tos_node_t* b = tos_add(t, st, TOS_BUTTON, "同步");
    b->flags = TOS_F_PRIMARY;
    b->on_tap = H_SYNC;
    b = tos_add(t, st, TOS_BUTTON, "重置");
    b->on_tap = H_RESET;
}

static void build_settings(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "设置");
    page->flags = TOS_F_BACK;
    tos_add(t, page, TOS_SECTION, "显示");
    row(t, page, "显示大小", NULL, size_name(), H_SIZE);
    row(t, page, "字体", NULL, "内置字体", 0);
    tos_add(t, page, TOS_SECTION, "关于");
    row(t, page, "版本", NULL, "P1", 0);
    tos_node_t* in = tos_add(t, page, TOS_INPUT, NULL);
    in->sub = tos_str(t, "服务器地址");
    tos_add(t, page, TOS_DIVIDER, NULL);
    tos_add(t, page, TOS_TEXT,
            "显示大小会让字号、行高、按钮一起放大，左右页边距不变。点“显示大小”在正常、大、特大之间切换。");
}

static void build_list(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "长列表");
    page->flags = TOS_F_BACK;
    char text[32], sub[32];
    for (int i = 0; i < 40; i++) {
        snprintf(text, sizeof(text), "第 %d 行", i + 1);
        snprintf(sub, sizeof(sub), "点一下勾选或取消");
        tos_node_t* r = tos_add(t, page, TOS_ROW, text);
        r->sub = tos_str(t, sub);
        r->flags = TOS_F_CHECK;
        r->num = s_checked[i];
        r->on_tap = H_CHECK + i;
    }
}

static const char* const LONG_TEXT =
    "这是一段用来检查换行和分页的正文。中文可以在任意两个字之间断行，English words try to break at spaces "
    "so that a word is not cut in half. 每一页放得下多少行，就放多少行，剩下的接到下一页；底部的翻页条会显示"
    "当前是第几页、一共几页。\n\n"
    "换行符会另起一行，空行也会保留。显示大小改成大或者特大以后，字号和行高一起变大，一页里的行数变少，页数"
    "变多，但内容不会被截掉。\n\n"
    "按屏幕下方左边的键是上一页，右边的键是下一页，中间的键整屏刷新一次。也可以直接点翻页条两边的按钮。";

static void build_text(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "长文本");
    page->flags = TOS_F_BACK;
    for (int i = 0; i < 3; i++) tos_add(t, page, TOS_TEXT, LONG_TEXT);
}

static void build_grid(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "封面网格");
    page->flags = TOS_F_BACK;
    tos_node_t* g = tos_add(t, page, TOS_GRID, NULL);
    char name[32];
    for (int i = 0; i < 14; i++) {
        snprintf(name, sizeof(name), "第 %d 本书", i + 1);
        tos_node_t* c = tos_add(t, g, TOS_CELL, name);
        if (i % 4 == 1) c->sub = tos_str(t, "新");
        c->on_tap = H_CELL;
    }
}

// 标签很多的一页（像 WEBTOON 的类型）：标签换行成几行胶囊，下面一行分类，再加一个封面网格和底栏，看三档显示
// 大小下都排得下、能翻页。/ A page with many labels (like WEBTOON genres): they wrap into rows of capsules, then a
// cover grid and a dock, checking that all three display sizes fit and page.
// 帖子卡片（照 Treader 的小红书、微博、X 列表）：左图、下图、没图、评论（不画头像），正文长短不一，看三档显示大小下
// 都在一页里、能翻到。/ Post cards (after Treader's Xiaohongshu, Weibo and X lists): picture left, picture below, no
// picture and a comment (no avatar) with bodies of different lengths, checking that each stays on one page at all three
// display sizes and can be reached.
static void build_posts(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "小红书");
    page->flags = TOS_F_BACK;
    static const char* const LONG = "周末去了一趟山里，空气很好，拍了好多照片。路上遇到一只很亲人的小猫，一直跟着我们走到山脚下。"
                                    "回来的时候顺便买了当地的蜂蜜和笋干，推荐给大家。";
    for (int i = 0; i < 9; i++) {
        tos_node_t* p = tos_add(t, page, TOS_POST, i % 3 == 2 ? "今天天气不错" : LONG);
        char who[32];
        snprintf(who, sizeof(who), "作者 %d 号", i + 1);
        p->sub = tos_str(t, who);
        p->meta = tos_str(t, i % 2 ? "12:30 · 6 张图" : "11-28");
        p->foot = tos_str(t, "赞 1.2万 · 评论 345");
        p->num = i % 3 == 1 ? 6 : 3;
        // 前三条和后面的换一种写法指同一张图（缓存按路径认）：翻页后缩略图缓存里才会有上一次提交时没画过的图。
        // The first three and the rest name the same picture by different paths (the cache goes by path), so a page
        // turn puts pictures in the thumbnail cache that the last commit never drew.
        const char* pic = i < 3 ? "tools/render/fixtures/progressive-small.jpg" : "tools/render/fixtures/./progressive-small.jpg";
        if (i % 3 == 0) {
            p->value = tos_str(t, pic);
            p->flags |= TOS_F_SIDE;
        } else if (i % 3 == 1) {
            p->value = tos_str(t, pic);
        }
        if (i == 0) p->flags |= TOS_F_DOT;
        if (i == 8) {
            p->flags |= TOS_F_NOAVATAR;
            p->meta = NULL;
            p->text = tos_str(t, "最后一条评论");
        }
        p->on_tap = H_CELL;
    }
}

static const char* const GENRES[] = {"类型一", "奇幻", "动作", "日常", "超能力", "科幻", "运动", "书库", "漫画",
                                     "全部", "设置", "同步", "列表", "文本", "网格", "显示", "关于", "最后一个"};
static void build_chips(tos_tree_t* t) {
    tos_node_t* page = tos_add(t, NULL, TOS_PAGE, "发现");
    page->flags = TOS_F_BACK;
    tos_node_t* tabs = tos_add(t, page, TOS_TABS, NULL);
    static const char* const SEGS[] = {"排行", "星期", "完结", "类型"};
    tabs->items = SEGS;
    tabs->item_n = 4;
    tabs->num = 3;
    tabs->on_tap = H_TABS;
    tos_node_t* g = tos_add(t, page, TOS_TABS, NULL);
    g->items = GENRES;
    g->item_n = sizeof(GENRES) / sizeof(GENRES[0]);
    g->num = s_tab;
    g->on_tap = H_TABS;
    tos_node_t* grid = tos_add(t, page, TOS_GRID, NULL);
    char name[32];
    for (int i = 0; i < 9; i++) {
        snprintf(name, sizeof(name), "作品 %d", i + 1);
        tos_add(t, grid, TOS_CELL, name)->on_tap = H_CELL;
    }
    tos_node_t* dock = tos_add(t, page, TOS_DOCK, NULL);
    const char* const dn[][2] = {{"搜索", "search"}, {"我的漫画", "comic"}, {"检查更新", "refresh"}, {"删除", "trash"}};
    for (int i = 0; i < 4; i++) {
        tos_node_t* b = tos_add(t, dock, TOS_BUTTON, dn[i][0]);
        b->value = tos_str(t, dn[i][1]);
        b->on_tap = H_SYNC;
    }
}

tos_tree_t* demo_build(void) {
    tos_tree_t* t = tos_tree_new();
    if (!t) return NULL;
    switch (s_screen) {
    case DEMO_HOME: build_home(t); break;
    case DEMO_SETTINGS: build_settings(t); break;
    case DEMO_LIST: build_list(t); break;
    case DEMO_TEXT: build_text(t); break;
    case DEMO_GRID: build_grid(t); break;
    case DEMO_CHIPS: build_chips(t); break;
    case DEMO_POSTS: build_posts(t); break;
    }
    return t;
}

int demo_handle(tos_event_t ev) {
    if (ev.handler == TOS_H_BACK) {
        if (s_screen == DEMO_HOME) return -1;
        s_screen = DEMO_HOME;
        return TOS_COMMIT_NAV;
    }
    if (ev.handler >= H_CHECK && ev.handler < H_CHECK + 40) {
        s_checked[ev.handler - H_CHECK] = !s_checked[ev.handler - H_CHECK];
        return TOS_COMMIT_UPDATE;
    }
    switch (ev.handler) {
    case H_SETTINGS: s_screen = DEMO_SETTINGS; return TOS_COMMIT_NAV;
    case H_LIST: s_screen = DEMO_LIST; return TOS_COMMIT_NAV;
    case H_TEXT: s_screen = DEMO_TEXT; return TOS_COMMIT_NAV;
    case H_GRID: s_screen = DEMO_GRID; return TOS_COMMIT_NAV;
    case H_TABS: s_tab = ev.index; return TOS_COMMIT_UPDATE;
    case H_FAST: s_fast = !s_fast; return TOS_COMMIT_UPDATE;
    case H_SHELF: s_shelf = !s_shelf; return TOS_COMMIT_UPDATE;
    case H_SYNC: s_progress = s_progress >= 100 ? 100 : s_progress + 20; return TOS_COMMIT_UPDATE;
    case H_RESET: s_progress = 0; return TOS_COMMIT_UPDATE;
    case H_SIZE: {
        const int s = tos_ui_scale();
        tos_ui_set_scale(s >= 200 ? 100 : s >= 130 ? 200 : 130);
        return TOS_COMMIT_NAV;
    }
    default: return -1;
    }
}
