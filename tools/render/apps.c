/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：电脑上测应用的安装和运行：用设备同一份 tos_pkg、tos_js、QuickJS、tos_ui 和字体，把 build/tpk-test 里的包
 * 放进模拟的 TF 卡 Apps/.inbox，检查安装、坏包、升级、试用期崩溃退回、卸载，以及死循环、吃光内存、出错只结束应用。
 * 包由 tools/render/make_test_tpks.py 先造好。
 *
 * English: Host test for installing and running apps with the device's own tos_pkg, tos_js, QuickJS, tos_ui and
 * font. Packages from build/tpk-test go into a simulated Apps/.inbox, and the test checks installs, broken packages,
 * upgrades, rollback after crashes on trial and uninstalling, plus that an endless loop, memory exhaustion and an
 * error each end only the app. tools/render/make_test_tpks.py builds the packages first.
 *
 * 冻结：只在电脑上跑。/ Frozen: host-only.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tos_js.h"
#include "tos_pkg.h"
#include "tos_ui.h"
#include "tos_pack.h"
#include <fcntl.h>
#include <sys/stat.h>
// tos_ui 内部的两个缩略图函数（tos_ui_priv.h 带着屏幕驱动的头，这里只要声明）。/ Two internal tos_ui thumbnail
// functions (tos_ui_priv.h pulls in display driver headers; only the declarations are needed here).
void ticon_thumb_save_ms(int ms);
void ticon_flush_thumbs(void);
#include "pinyin_ime.h"
#include "tos_net.h"
#include "ttf_font.h"

#include "tos_transfer.h"
#include "book_image.h"
#include "book_source.h"
#include "tos_bt.h"
#include "sha256.h"
#include "tos_i18n.h"

extern tos_transfer_folder_t g_xfer_folders[];
extern int g_xfer_n;
extern bool g_net_wifi_fails;
extern const char* (*g_net_answer)(const char* path);

// 漫画“传漫画”页用的宿主回答。/ Host answers for the comics upload page.
static const char* comics_host(const char* path) {
    if (strstr(path, "/call/uploadStart"))
        return "{\"result\":{\"url\":\"http://192.168.1.20:8090/v1/apps/library.comics/up/0123456789abcdef0123456789abcdef\","
               "\"expires\":1,\"maxMB\":1024}}";
    if (strstr(path, "/call/jobs"))
        return "{\"result\":{\"jobs\":[{\"id\":\"a1\",\"name\":\"做好的本子\",\"state\":\"ready\",\"pct\":100,\"pages\":120,"
               "\"size\":83886080,\"error\":\"\",\"blob\":{\"$blob\":\"00000000000000000000000000000000000000000000000000000000000000aa\"}},"
               "{\"id\":\"a2\",\"name\":\"还在做的\",\"state\":\"working\",\"pct\":45,\"pages\":0,\"size\":1000,\"error\":\"\"},"
               "{\"id\":\"a3\",\"name\":\"坏掉的\",\"state\":\"failed\",\"pct\":0,\"pages\":0,\"size\":1000,\"error\":\"包里没有图片\"}]}}";
    if (strstr(path, "/call/done")) return "{\"result\":{\"ok\":true}}";
    return NULL;
}
// 晋江文学用的宿主回答：书城目录、一个榜单、搜索、书的详情、扫码登录码。/ Host answers for JJWXC: the store index,
// one list, search, book details and the sign-in code.
static const char* jjwxc_host(const char* path) {
    if (strstr(path, "/call/status")) return "{\"result\":{\"signedIn\":false,\"nick\":\"\"}}";
    if (strstr(path, "/call/home"))
        return "{\"result\":{\"cats\":[{\"key\":\"h0\",\"name\":\"VIP金榜\",\"group\":\"推荐\",\"count\":8},"
               "{\"key\":\"h1\",\"name\":\"VIP强推\",\"group\":\"推荐\",\"count\":14},{\"key\":\"h2\",\"name\":\"封面推荐\",\"group\":\"推荐\",\"count\":10},"
               "{\"key\":\"h3\",\"name\":\"今日限免\",\"group\":\"限免和完结\",\"count\":6},{\"key\":\"h4\",\"name\":\"最新完结\",\"group\":\"限免和完结\",\"count\":20},"
               "{\"key\":\"top:yq\",\"name\":\"言情\",\"group\":\"TOP100\",\"count\":100},{\"key\":\"top:dm\",\"name\":\"纯爱\",\"group\":\"TOP100\",\"count\":100},"
               "{\"key\":\"top:tr\",\"name\":\"衍生\",\"group\":\"TOP100\",\"count\":100},{\"key\":\"top:nocp_plus\",\"name\":\"无CP+\",\"group\":\"TOP100\",\"count\":100},"
               "{\"key\":\"top:bh\",\"name\":\"百合\",\"group\":\"TOP100\",\"count\":100}]}}";
    if (strstr(path, "/call/rank") || strstr(path, "/call/search"))
        return strstr(path, "/call/rank")
                   ? "{\"result\":{\"books\":[{\"bookId\":\"1001\",\"title\":\"山月不眠\",\"author\":\"作者甲\",\"intro\":\"一句话简介\",\"tags\":\"\",\"words\":0,\"finished\":false,\"thumb\":\"\",\"rank\":1},"
                     "{\"bookId\":\"1002\",\"title\":\"心事隔山海\",\"author\":\"作者乙\",\"intro\":\"\",\"tags\":\"\",\"words\":0,\"finished\":false,\"thumb\":\"\",\"rank\":2},"
                     "{\"bookId\":\"1003\",\"title\":\"游戏降临\",\"author\":\"作者丙\",\"intro\":\"\",\"tags\":\"\",\"words\":0,\"finished\":true,\"thumb\":\"\",\"rank\":3}]}}"
                   : "{\"result\":{\"items\":[{\"bookId\":\"1003\",\"title\":\"游戏降临\",\"author\":\"作者丙\",\"intro\":\"一句话简介\",\"tags\":\"末世 系统\",\"words\":948125,\"finished\":true,\"thumb\":\"\",\"rank\":0}]}}";
    if (strstr(path, "/call/book"))
        return "{\"result\":{\"bookId\":\"1003\",\"title\":\"游戏降临\",\"author\":\"作者丙\",\"intro\":\"休学在家的主角，整日沉迷一款游戏。\\n某天游戏突然入侵现实。\","
               "\"cls\":\"原创-无CP-幻想未来\",\"tags\":\"末世 系统 爽文\",\"words\":948125,\"finished\":true,\"updated\":\"2026-11-14\",\"chapters\":260,\"vip\":243,"
               "\"locked\":0,\"thumb\":\"\",\"signedIn\":false,\"rank\":0}}";
    if (strstr(path, "/call/loginStart"))
        return "{\"result\":{\"key\":\"0123456789abcdef0123456789abcdef\",\"dev\":\"fedcba9876543210fedcba9876543210\","
               "\"url\":\"https://www.jjwxc.net?action=scanCode&jjreader_key=0123456789abcdef0123456789abcdef&device_key=fedcba9876543210fedcba9876543210\"}}";
    if (strstr(path, "/call/loginPoll")) return "{\"result\":{\"state\":\"waiting\",\"message\":\"\"}}";
    if (strstr(path, "/call/cover")) return "{\"result\":{\"blob\":null}}";
    return NULL;
}
// 起点中文网用的宿主回答：书城（榜单和分类）、一个榜单、书的详情。/ Host answers for Qidian: the store (rankings and
// categories), one ranking and book details.
static const char* qidian_host(const char* path) {
    if (strstr(path, "/call/home"))
        return "{\"result\":{\"ranks\":[{\"key\":\"yuepiao\",\"name\":\"月票榜\"},{\"key\":\"hotsales\",\"name\":\"畅销榜\"},"
               "{\"key\":\"readindex\",\"name\":\"阅读指数榜\"},{\"key\":\"rec\",\"name\":\"推荐榜\"},{\"key\":\"newfans\",\"name\":\"书友榜\"},"
               "{\"key\":\"update\",\"name\":\"更新榜\"},{\"key\":\"sign\",\"name\":\"签约作家新书榜\"},{\"key\":\"newbook\",\"name\":\"公众作家新书榜\"},"
               "{\"key\":\"newauthor\",\"name\":\"新人作家新书榜\"}],\"cats\":[{\"id\":-1,\"name\":\"全站\"},{\"id\":21,\"name\":\"玄幻\"},"
               "{\"id\":1,\"name\":\"奇幻\"},{\"id\":2,\"name\":\"武侠\"},{\"id\":22,\"name\":\"仙侠\"},{\"id\":4,\"name\":\"都市\"},"
               "{\"id\":15,\"name\":\"现实\"},{\"id\":6,\"name\":\"军事\"},{\"id\":5,\"name\":\"历史\"},{\"id\":7,\"name\":\"游戏\"},"
               "{\"id\":8,\"name\":\"体育\"},{\"id\":9,\"name\":\"科幻\"},{\"id\":10,\"name\":\"悬疑灵异\"},{\"id\":20109,\"name\":\"诸天无限\"},"
               "{\"id\":12,\"name\":\"轻小说\"}]}}";
    if (strstr(path, "/call/rank"))
        return "{\"result\":{\"books\":[{\"bookId\":\"2001\",\"title\":\"山海行记\",\"author\":\"作者甲\",\"intro\":\"一句话简介\",\"tags\":\"仙侠 古典仙侠\",\"words\":6599247,\"finished\":false,\"thumb\":\"\",\"rank\":1},"
               "{\"bookId\":\"2002\",\"title\":\"镜中青玄\",\"author\":\"作者乙\",\"intro\":\"\",\"tags\":\"\",\"words\":0,\"finished\":false,\"thumb\":\"\",\"rank\":2},"
               "{\"bookId\":\"2003\",\"title\":\"夜行人\",\"author\":\"作者丙\",\"intro\":\"\",\"tags\":\"\",\"words\":0,\"finished\":true,\"thumb\":\"\",\"rank\":3}]}}";
    if (strstr(path, "/call/book"))
        return "{\"result\":{\"bookId\":\"2001\",\"title\":\"山海行记\",\"author\":\"作者甲\",\"finished\":false,\"updated\":\"2026-12-01\",\"chapters\":1729,"
               "\"free\":111,\"vip\":1618,\"thumb\":\"\"}}";
    if (strstr(path, "/call/cover")) return "{\"result\":{\"blob\":null}}";
    return NULL;
}
// 阅读（书源应用）用的宿主回答：搜索（两本，一本三个书源，一个书源出错）、书的详情、书源概况、上传链接。/ Host answers
// for Legado (the book-source app): a search (two books, one in three sources, one source failing), book details, the
// source overview and an upload link.
static const char* legado_host(const char* path) {
    if (strstr(path, "/call/searchStart")) return "{\"result\":{\"job\":\"j1\",\"total\":5}}";
    if (strstr(path, "/call/searchPoll"))
        return "{\"result\":{\"done\":true,\"finished\":5,\"total\":5,\"items\":["
               "{\"name\":\"山海行记\",\"author\":\"作者甲\",\"n\":3,\"lastChapter\":\"第一千七百章 归来\",\"kind\":\"仙侠\",\"srcs\":["
               "{\"sid\":\"https://a.test\",\"sname\":\"甲站\",\"bookUrl\":\"https://a.test/b/1\",\"lastChapter\":\"第一千七百章 归来\"},"
               "{\"sid\":\"https://b.test\",\"sname\":\"乙站\",\"bookUrl\":\"https://b.test/b/1\",\"lastChapter\":\"第一千六百九十九章\"},"
               "{\"sid\":\"https://c.test\",\"sname\":\"丙接口\",\"bookUrl\":\"https://c.test/b/1\",\"lastChapter\":\"第一千七百章 归来\"}]},"
               "{\"name\":\"夜行人\",\"author\":\"作者丙\",\"n\":1,\"lastChapter\":\"完本感言\",\"srcs\":["
               "{\"sid\":\"https://a.test\",\"sname\":\"甲站\",\"bookUrl\":\"https://a.test/b/2\"}]}],"
               "\"errors\":[{\"name\":\"丁站\",\"sid\":\"https://d.test\",\"why\":\"网站 d.test 超过 15 秒没回应\"}]}}";
    if (strstr(path, "/call/detail"))
        return "{\"result\":{\"state\":\"done\",\"info\":{\"chapters\":1700,\"vip\":0,\"first\":\"第一章 出山\",\"lastChapter\":\"第一千七百章 归来\","
               "\"kind\":\"仙侠\",\"wordCount\":\"512万字\",\"updateTime\":\"2026-12-01\",\"intro\":\"少年离开山村，沿着一张旧地图走遍山海。\"}}}";
    if (strstr(path, "/call/sources"))
        return "{\"result\":{\"total\":42,\"enabled\":38,\"ok\":30,\"partial\":8,\"bad\":4,\"groups\":["
               "{\"name\":\"网页\",\"n\":25,\"on\":24},{\"name\":\"接口\",\"n\":12,\"on\":12},{\"name\":\"未分组\",\"n\":5,\"on\":2}]}}";
    if (strstr(path, "/call/uploadLink")) return "{\"result\":{\"url\":\"http://192.168.1.20:8090/v1/apps/legado.books/up/abc\"}}";
    if (strstr(path, "/call/cover")) return "{\"result\":{\"blob\":null}}";
    return NULL;
}
// 查最新固件的回答：0.0.12，发布说明里带 0.0.12、0.0.11、0.0.10 三段更新记录。/ The latest-firmware answer: 0.0.12,
// with changelog sections 0.0.12, 0.0.11 and 0.0.10 in its notes.
static const char* release_newer(const char* path) {
    if (strcmp(path, "github:release")) return NULL;
    return "{\"name\":\"TreaderOS 0.0.12 · 最新构建 / latest build\",\"published_at\":\"2026-12-20T00:00:00Z\","
           "\"body\":\"刷机说明\\n\\n<!-- changelog -->\\n## 0.0.12\\n\\n- 第十二版的改动\\n- 另一条\\n\\n## 0.0.11\\n\\n- 第十一版的改动"
           "\\n\\n## 0.0.10\\n\\n- 当前这版\\n<!-- /changelog -->\\n\"}";
}
static const char* release_same(const char* path) {
    if (strcmp(path, "github:release")) return NULL;
    return "{\"name\":\"TreaderOS 0.0.10 · 最新构建 / latest build\",\"body\":\"\"}";
}
// arXiv 用的宿主回答：订阅了两个分类的列表、一篇的摘要、搜索结果和收藏。/ Host answers for arXiv: the list of two
// subscribed categories, one abstract, search results and favourites.
static int s_ax_fav;
static const char* ax_host(const char* path) {
    static const char* ITEM1 = "{\"id\":\"2612.00001\",\"t\":\"Sparse Mixture-of-Experts Scaling Laws for Long-Context Language Models\","
                               "\"a\":\"A. Chen, M. Rossi, K. Tanaka 等 7 人\",\"c\":\"cs.CL\",\"d\":\"12月3日\"}";
    static char buf[2048];
    if (strstr(path, "/call/list"))
        return "{\"result\":{\"items\":[{\"id\":\"2612.00001\",\"t\":\"Sparse Mixture-of-Experts Scaling Laws for Long-Context Language Models\","
               "\"a\":\"A. Chen, M. Rossi, K. Tanaka 等 7 人\",\"c\":\"cs.CL\",\"d\":\"12月3日\"},"
               "{\"id\":\"2612.00002\",\"t\":\"Astrophysics of Small Galaxies in the Local Group\",\"a\":\"L. Okafor, J. Weber\","
               "\"c\":\"astro-ph.GA\",\"d\":\"12月3日\",\"x\":true}],\"subs\":[\"cs.CL\",\"astro-ph.GA\"],\"at\":1}}";
    if (strstr(path, "/call/abstract"))
        return "{\"result\":{\"id\":\"2612.00001\",\"t\":\"Sparse Mixture-of-Experts Scaling Laws for Long-Context Language Models\","
               "\"au\":[\"A. Chen\",\"M. Rossi\",\"K. Tanaka\"],\"c\":[\"cs.CL\",\"cs.LG\"],\"d\":\"12月3日\","
               "\"abs\":\"We study how sparse mixture-of-experts language models scale when trained on very long contexts.\"}}";
    if (strstr(path, "/call/search"))
        return "{\"result\":{\"total\":1284,\"start\":0,\"items\":[{\"id\":\"2107.06724\",\"t\":\"Federated Mixture of Experts\","
               "\"a\":\"M. Reisser, C. Louizos 等 4 人\",\"c\":\"cs.LG\",\"d\":\"2021年7月14日\"}]}}";
    // 全文：排好三屏；每取一屏给一个 blob，下载时按顺序给三张测试帧。/ Full text: three screens laid out; each screen
    // gives a blob, and the downloads hand out the three test frames in turn.
    if (strstr(path, "/call/fulltext"))
        return "{\"result\":{\"state\":\"done\",\"n\":3,\"toc\":[{\"t\":\"1 Introduction\",\"l\":1,\"i\":0},"
               "{\"t\":\"2 Methods\",\"l\":1,\"i\":2}]}}";
    if (strstr(path, "/call/screen"))
        return "{\"result\":{\"blob\":{\"$blob\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}}}";
    if (strstr(path, "/blob/")) {
        static int k;
        static char f[64];
        snprintf(f, sizeof(f), "@file:build/tpk-test/arxiv-screen-%d.tfrm", k++ % 3);
        return f;
    }
    if (strstr(path, "/call/fav")) {
        if (strstr(path, "/call/favs") == NULL) s_ax_fav = !s_ax_fav;
        snprintf(buf, sizeof(buf), "{\"result\":{\"items\":[%s]}}", s_ax_fav ? ITEM1 : "");
        return buf;
    }
    return NULL;
}
// 微读用的宿主回答：一本下好的（停在没购买处）、一本在下；搜索结果、书的信息、加进队列。/ Host answers for WeRead
// Web: one finished book (stopped at an unpurchased chapter) and one downloading; search results, book info, enqueue.
static int s_wr_taken;
// 在线看的假宿主：0 时什么章都还在下，1 时给第 12 章两段（请求体这里看不到，由测试切换）。/ The fake host for reading
// online: 0 has every chapter still downloading, 1 gives chapter 12 in two pieces (the request body is not visible
// here, so the test switches it).
static int s_wr_seg_ready;
static const char* wr_host(const char* path) {
    static char buf[1024];
    if (strstr(path, "/call/jobList")) {
        snprintf(buf, sizeof(buf), "{\"result\":{\"signedIn\":false,\"jobs\":[%s{\"bookId\":\"2002\",\"title\":\"北境长歌\",\"author\":\"作者乙\","
                 "\"state\":\"running\",\"done\":12,\"total\":300,\"upto\":300,\"stopAt\":\"\",\"error\":\"\",\"blob\":null}]}}",
                 s_wr_taken ? "" : "{\"bookId\":\"813082\",\"title\":\"魔修求生指南\",\"author\":\"桑莘\",\"state\":\"partial\",\"done\":113,"
                                   "\"total\":1153,\"upto\":113,\"stopAt\":\"【114】秘境？\",\"error\":\"\",\"blob\":{\"$blob\":"
                                   "\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}},");
        return buf;
    }
    if (strstr(path, "/blob/")) return "@file:build/tpk-test/weread-web-book.txt";
    if (strstr(path, "/call/taken")) return s_wr_taken = 1, "{\"result\":{\"ok\":true}}";
    if (strstr(path, "/call/shelf"))
        return "{\"result\":{\"books\":[{\"bookId\":\"2002\",\"title\":\"北境长歌\",\"author\":\"作者乙\"},"
               "{\"bookId\":\"813082\",\"title\":\"魔修求生指南\",\"author\":\"桑莘\"}]}}";
    if (strstr(path, "/call/cover")) return "{\"result\":{\"blob\":null}}";
    // 微信读书上读到第二章，比小纸上新。/ WeRead says chapter two, newer than here.
    if (strstr(path, "/call/progressMany"))
        return "{\"result\":{\"progress\":{\"813082\":{\"index\":1,\"title\":\"【002】第二章\",\"pct\":40,\"within\":0,\"offset\":0,\"t\":1765000000000}}}}";
    if (strstr(path, "/call/covers")) return "{\"result\":{\"covers\":[]}}";
    if (strstr(path, "/call/progress"))
        return "{\"result\":{\"progress\":{\"index\":1,\"title\":\"【002】第二章\",\"pct\":40,\"within\":0,\"offset\":0,\"t\":1765000000000}}}";
    if (strstr(path, "/call/rank"))
        return "{\"result\":{\"books\":[{\"bookId\":\"4004\",\"title\":\"长夜余火\",\"author\":\"爱潜水的乌贼\",\"paid\":true},"
               "{\"bookId\":\"4005\",\"title\":\"明朝那些事儿\",\"author\":\"当年明月\",\"paid\":true}],\"next\":2,\"more\":true}}";
    if (strstr(path, "/call/recommend")) return "{\"result\":{\"books\":[],\"needKey\":true}}";
    if (strstr(path, "/call/similar"))
        return "{\"result\":{\"books\":[{\"bookId\":\"5005\",\"title\":\"球状闪电\",\"author\":\"刘慈欣\",\"paid\":true}]}}";
    if (strstr(path, "/call/search"))
        return "{\"result\":{\"books\":[{\"bookId\":\"3003\",\"title\":\"三体\",\"author\":\"刘慈欣\",\"paid\":true},"
               "{\"bookId\":\"813082\",\"title\":\"魔修求生指南\",\"author\":\"桑莘\",\"paid\":false}]}}";
    if (strstr(path, "/call/bookExtra"))
        return "{\"result\":{\"owned\":{\"upto\":12,\"total\":36},\"progress\":{\"index\":7,\"title\":\"第八章 叶文洁\",\"pct\":22,\"within\":0.3,"
               "\"offset\":900,\"t\":1765000000000},\"similar\":[{\"bookId\":\"5005\",\"title\":\"球状闪电\",\"author\":\"刘慈欣\",\"paid\":true}]}}";
    // 在线看：第 12 章宿主给两段（第二段是这章最后一段），后面的还在下；别的章都还在下。/ Reading online: the host
    // gives chapter 12 in two pieces (the second its last), the rest still downloading; every other chapter too.
    if (strstr(path, "/call/segments")) {
        static char seg[16384];
        const char* job = "\"job\":{\"bookId\":\"3003\",\"title\":\"三体\",\"author\":\"刘慈欣\",\"state\":\"running\",\"done\":6,"
                          "\"total\":36,\"upto\":36,\"stopAt\":\"\",\"error\":\"\",\"full\":false,\"at\":10,\"blob\":null}";
        if (!s_wr_seg_ready) {
            snprintf(seg, sizeof(seg), "{\"result\":{\"items\":[],\"pending\":true,\"locked\":-1,\"end\":false,\"total\":36,%s}}", job);
            return seg;
        }
        static const char* PARA = "汪淼觉得，来找他的这四个人是一个奇怪的组合：两名警察和两名军人，如果那两个军人是武警还算正常，但这是两名陆军军官。";
        int n = snprintf(seg, sizeof(seg), "{\"result\":{\"items\":[");
        for (int k = 0; k < 2; k++) {
            n += snprintf(seg + n, sizeof(seg) - n, "%s{\"ch\":11,\"k\":%d,\"last\":%s,%s\"text\":\"", k ? "," : "", k, k ? "true" : "false",
                          k ? "" : "\"title\":\"第12章 宇宙闪烁\",\"words\":9000,");
            for (int i = 0; i < 12; i++) n += snprintf(seg + n, sizeof(seg) - n, "%s第%d段。%s", i ? "\\n" : "", k * 12 + i + 1, PARA);
            n += snprintf(seg + n, sizeof(seg) - n, "\"}");
        }
        snprintf(seg + n, sizeof(seg) - n, "],\"pending\":true,\"locked\":-1,\"end\":false,\"total\":36,%s}}", job);
        return seg;
    }
    // 选章节看：36 章，第 1–3、8–10 章宿主上下好了，第 13 章起没有购买；宿主正在下第 12 章。/ Picking a chapter: 36
    // chapters, 1-3 and 8-10 done on the host, unpurchased from 13; the host is fetching chapter 12.
    if (strstr(path, "/call/chapters") || strstr(path, "/call/want")) {
        static const char* NAMES[] = {"科学边界", "台球", "射手和农场主", "三体", "叶文洁", "宇宙闪烁"};
        static char big[4096];
        int n = snprintf(big, sizeof(big), "{\"result\":{\"total\":36,\"have\":\"111000011100xxxxxxxxxxxxxxxxxxxxxxxx\",\"rev\":6,"
                         "\"job\":{\"bookId\":\"3003\",\"title\":\"三体\",\"author\":\"刘慈欣\",\"state\":\"running\",\"done\":6,"
                         "\"total\":36,\"upto\":36,\"stopAt\":\"\",\"error\":\"\",\"full\":false,\"at\":11,\"blob\":null},\"titles\":[");
        for (int i = 0; i < 36; i++) n += snprintf(big + n, sizeof(big) - n, "%s\"第%d章 %s\"", i ? "," : "", i + 1, NAMES[i % 6]);
        snprintf(big + n, sizeof(big) - n, "]}}");
        return big;
    }
    if (strstr(path, "/call/book"))
        return "{\"result\":{\"bookId\":\"3003\",\"title\":\"三体\",\"author\":\"刘慈欣\",\"intro\":\"文化大革命如火如荼进行的同时，军方探寻外星文明的绝秘计划取得了突破性进展。\","
               "\"chapters\":36,\"free\":3,\"words\":210000,\"signedIn\":false,\"api\":true,\"owned\":{\"upto\":12,\"total\":36},"
               "\"progress\":{\"index\":7,\"title\":\"第八章 叶文洁\",\"pct\":22,\"within\":0.3,\"offset\":900,\"t\":1765000000000},\"job\":null,"
               "\"online\":true}}";
    if (strstr(path, "/call/enqueue"))
        return "{\"result\":{\"job\":{\"bookId\":\"3003\",\"title\":\"三体\",\"author\":\"刘慈欣\",\"state\":\"queued\",\"done\":0,\"total\":0,"
               "\"upto\":0,\"stopAt\":\"\",\"error\":\"\",\"blob\":null}}}";
    return NULL;
}
// 懂球帝用的宿主回答：两个分类、一页新闻（一条视频）。/ Host answers for Dongqiudi: two tabs and one page of news
// (one a video).
static const char* dqd_host(const char* path) {
    if (strstr(path, "/call/tabs"))
        return "{\"result\":{\"tabs\":[{\"id\":\"104\",\"name\":\"热门\"},{\"id\":\"1\",\"name\":\"头条\"},{\"id\":\"3\",\"name\":\"英超\"},"
               "{\"id\":\"5\",\"name\":\"西甲\"},{\"id\":\"4\",\"name\":\"意甲\"},{\"id\":\"6\",\"name\":\"德甲\"},{\"id\":\"12\",\"name\":\"法甲\"},"
               "{\"id\":\"56\",\"name\":\"中超\"},{\"id\":\"249\",\"name\":\"电竞\"}]}}";
    if (strstr(path, "/call/list"))
        return "{\"result\":{\"items\":[{\"id\":\"6721754\",\"title\":\"格拉利什回归首发，但仍需用表现回报信任\",\"time\":\"2026-12-02 15:10\","
               "\"comments\":13,\"video\":false,\"label\":\"\",\"img\":\"\"},{\"id\":\"6721706\",\"title\":\"进球集锦\",\"time\":\"2026-12-02 14:47\","
               "\"comments\":0,\"video\":true,\"label\":\"集锦\",\"img\":\"\"}],\"next\":\"https://api.dongqiudi.com/app/tabs/iphone/104.json?page=2\"}}";
    if (strstr(path, "/call/article"))
        return "{\"result\":{\"state\":\"done\",\"text\":true,\"title\":\"格拉利什回归首发，但仍需用表现回报信任\",\"body\":["
               "\"据The Athletic报道，格拉利什在因违反俱乐部规定被弃用后，已重新进入埃弗顿首发阵容，并在周日的默西塞德德比中出场。\","
               "\"比赛结束两小时后，格拉利什站在球场外，身边围着一群球迷。这样的场景在埃弗顿主场比赛后并不罕见。\","
               "\"不过他仍需在赛季剩余时间内用表现证明自己的价值。\"]}}";
    if (strstr(path, "/call/comments"))
        return "{\"result\":{\"total\":13,\"list\":[{\"u\":\"蓝军球迷\",\"n\":25,\"t\":\"12-02 15:03\",\"c\":\"状态回来了，下一场继续首发吧\"},"
               "{\"u\":\"太妃糖\",\"n\":4,\"t\":\"12-02 15:20\",\"c\":\"德比踢得不错，跑动很积极。\\n希望别再出状况了\"}]}}";
    if (strstr(path, "/call/thumb")) return "{\"result\":{\"blob\":null}}";
    return NULL;
}
// 少数派用的宿主回答：几个分类、一页文章（一篇 Matrix）、一篇纯文字正文和热门评论。/ Host answers for sspai: a few
// tabs, one page of articles (one from Matrix), a text-only body and hot comments.
static const char* sspai_host(const char* path) {
    if (strstr(path, "/call/tabs"))
        return "{\"result\":{\"tabs\":[{\"id\":\"index\",\"name\":\"推荐\"},{\"id\":\"matrix\",\"name\":\"Matrix\"},"
               "{\"id\":\"tag:派早报\",\"name\":\"派早报\"},{\"id\":\"tag:应用推荐\",\"name\":\"应用推荐\"},"
               "{\"id\":\"tag:效率工具\",\"name\":\"效率工具\"}]}}";
    if (strstr(path, "/call/list"))
        return "{\"result\":{\"items\":[{\"id\":\"120643\",\"title\":\"派早报：民航局将充电宝 3C 要求扩大到境内始发国际航班\","
               "\"author\":\"少数派编辑部\",\"time\":\"2026-12-14 07:31\",\"comments\":58,\"likes\":18,\"matrix\":false,\"img\":\"\"},"
               "{\"id\":\"118271\",\"title\":\"我们购买的设备，真的属于我们吗？\",\"author\":\"纳兰音韵\",\"time\":\"2026-12-13 10:48\","
               "\"comments\":13,\"likes\":39,\"matrix\":true,\"img\":\"\"}],\"next\":20}}";
    if (strstr(path, "/call/article"))
        return "{\"result\":{\"state\":\"done\",\"text\":true,\"title\":\"派早报：民航局将充电宝 3C 要求扩大到境内始发国际航班\",\"body\":["
               "\"【民航局将充电宝 3C 要求扩大到境内始发国际航班】\","
               "\"新规拟将 3C 认证管控从境内航班扩至境内始发的国际（地区）航班。\","
               "\"【一款新手机发布】\",\"测试用的第二条正文。\"]}}";
    if (strstr(path, "/call/comments"))
        return "{\"result\":{\"total\":1,\"hot\":true,\"list\":[{\"u\":\"BlueFish\",\"n\":3,\"t\":\"12-14 10:02\",\"c\":\"测试用的一条热门评论\"}]}}";
    if (strstr(path, "/call/thumb")) return "{\"result\":{\"blob\":null}}";
    return NULL;
}
// 天气用的宿主回答：一个搜索结果、一份预报。/ Host answers for the weather app: one search result and a forecast.
static const char* weather_host(const char* path) {
    if (strstr(path, "/call/search"))
        return "{\"result\":{\"places\":[{\"id\":\"1796236\",\"name\":\"上海\",\"region\":\"上海市，中国\",\"lat\":31.2222,\"lon\":121.4581}]}}";
    if (strstr(path, "/call/forecast"))
        return "{\"result\":{\"at\":\"2026-12-02T15:45\",\"now\":{\"icon\":\"partly\",\"text\":\"少云\",\"temp\":23,\"feels\":22,\"humidity\":57,"
               "\"wind\":\"西南风 3 级\"},\"hours\":[{\"time\":\"16:00\",\"temp\":22,\"rain\":10,\"icon\":\"cloudy\",\"text\":\"多云\"},"
               "{\"time\":\"17:00\",\"temp\":21,\"rain\":0,\"icon\":\"cloudy\",\"text\":\"多云\"}],\"days\":["
               "{\"date\":\"2026-12-02\",\"label\":\"今天\",\"max\":24,\"min\":16,\"rain\":14,\"sunrise\":\"06:35\",\"sunset\":\"16:51\",\"icon\":\"partly\",\"text\":\"少云\"},"
               "{\"date\":\"2026-12-03\",\"label\":\"明天\",\"max\":21,\"min\":13,\"rain\":80,\"sunrise\":\"\",\"sunset\":\"\",\"icon\":\"thunder\",\"text\":\"雷阵雨\"},"
               "{\"date\":\"2026-12-04\",\"label\":\"周五\",\"max\":2,\"min\":-3,\"rain\":60,\"sunrise\":\"\",\"sunset\":\"\",\"icon\":\"snow\",\"text\":\"小雪\"}]}}";
    return NULL;
}
// 日历用的宿主回答：2026 年 12 月的月历（apps/tools.calendar/server.js 用测试 ICS 算出来的）。/ Host answer for
// the calendar app: the December 2026 grid (computed by apps/tools.calendar/server.js from a test ICS).
static const char* calendar_host(const char* path) {
    if (strstr(path, "/call/range")) return "{\"result\":{\"from\":\"2026-11-30\",\"to\":\"2027-01-10\",\"today\":\"2026-12-11\",\"weekStart\":1,\"cals\":[{\"n\":1,\"name\":\"Google\"}],\"events\":[{\"id\":\"daily-old|2026-12-01T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-02\",\"st\":\"07:00\",\"ed\":\"2026-12-02\",\"et\":\"08:00\"},{\"id\":\"weekly1|2026-12-03T20:00:00\",\"c\":1,\"title\":\"组会\",\"loc\":\"KIAS 1층\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-04\",\"st\":\"10:00\",\"ed\":\"2026-12-04\",\"et\":\"11:00\"},{\"id\":\"daily-old|2026-12-05T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-06\",\"st\":\"07:00\",\"ed\":\"2026-12-06\",\"et\":\"08:00\"},{\"id\":\"daily-old|2026-12-08T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-09\",\"st\":\"07:00\",\"ed\":\"2026-12-09\",\"et\":\"08:00\"},{\"id\":\"utc1|2026-12-11T15:00:00Z\",\"c\":1,\"title\":\"Zoom\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-12\",\"st\":\"00:00\",\"ed\":\"2026-12-12\",\"et\":\"01:00\"},{\"id\":\"daily-old|2026-12-12T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-13\",\"st\":\"07:00\",\"ed\":\"2026-12-13\",\"et\":\"08:00\"},{\"id\":\"x1|2026-12-15\",\"c\":1,\"title\":\"KIAS 续签材料截止\",\"loc\":\"\",\"note\":\"\",\"allday\":true,\"sd\":\"2026-12-15\",\"ed\":\"2026-12-15\",\"st\":\"\",\"et\":\"\"},{\"id\":\"x2|2026-12-15T01:00:00Z\",\"c\":1,\"title\":\"和 Isaac 讨论 filament\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-15\",\"st\":\"10:00\",\"ed\":\"2026-12-15\",\"et\":\"11:00\"},{\"id\":\"x3|2026-12-15T10:00:00Z\",\"c\":1,\"title\":\"踢球\",\"loc\":\"清凉里体育场\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-15\",\"st\":\"19:00\",\"ed\":\"2026-12-15\",\"et\":\"21:00\"},{\"id\":\"daily-old|2026-12-15T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-16\",\"st\":\"07:00\",\"ed\":\"2026-12-16\",\"et\":\"08:00\"},{\"id\":\"weekly1|2026-12-17T22:00:00\",\"c\":1,\"title\":\"组会（改时间）\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-18\",\"st\":\"12:00\",\"ed\":\"2026-12-18\",\"et\":\"13:00\"},{\"id\":\"daily-old|2026-12-19T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-20\",\"st\":\"07:00\",\"ed\":\"2026-12-20\",\"et\":\"08:00\"},{\"id\":\"daily-old|2026-12-22T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-23\",\"st\":\"07:00\",\"ed\":\"2026-12-23\",\"et\":\"08:00\"},{\"id\":\"allday|2026-12-24\",\"c\":1,\"title\":\"圣诞假期\",\"loc\":\"\",\"note\":\"\",\"allday\":true,\"sd\":\"2026-12-24\",\"ed\":\"2026-12-26\",\"st\":\"\",\"et\":\"\"},{\"id\":\"weekly1|2026-12-24T20:00:00\",\"c\":1,\"title\":\"组会\",\"loc\":\"KIAS 1층\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-25\",\"st\":\"10:00\",\"ed\":\"2026-12-25\",\"et\":\"11:00\"},{\"id\":\"daily-old|2026-12-26T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-27\",\"st\":\"07:00\",\"ed\":\"2026-12-27\",\"et\":\"08:00\"},{\"id\":\"x4|2026-12-30\",\"c\":1,\"title\":\"回上海\",\"loc\":\"\",\"note\":\"\",\"allday\":true,\"sd\":\"2026-12-30\",\"ed\":\"2027-01-02\",\"st\":\"\",\"et\":\"\"},{\"id\":\"daily-old|2026-12-29T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2026-12-30\",\"st\":\"07:00\",\"ed\":\"2026-12-30\",\"et\":\"08:00\"},{\"id\":\"weekly1|2026-12-31T20:00:00\",\"c\":1,\"title\":\"组会\",\"loc\":\"KIAS 1층\",\"note\":\"\",\"allday\":false,\"sd\":\"2027-01-01\",\"st\":\"10:00\",\"ed\":\"2027-01-01\",\"et\":\"11:00\"},{\"id\":\"daily-old|2027-01-02T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2027-01-03\",\"st\":\"07:00\",\"ed\":\"2027-01-03\",\"et\":\"08:00\"},{\"id\":\"daily-old|2027-01-05T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2027-01-06\",\"st\":\"07:00\",\"ed\":\"2027-01-06\",\"et\":\"08:00\"},{\"id\":\"weekly1|2027-01-07T20:00:00\",\"c\":1,\"title\":\"组会\",\"loc\":\"KIAS 1층\",\"note\":\"\",\"allday\":false,\"sd\":\"2027-01-08\",\"st\":\"10:00\",\"ed\":\"2027-01-08\",\"et\":\"11:00\"},{\"id\":\"daily-old|2027-01-09T22:00:00Z\",\"c\":1,\"title\":\"每天跑步\",\"loc\":\"\",\"note\":\"\",\"allday\":false,\"sd\":\"2027-01-10\",\"st\":\"07:00\",\"ed\":\"2027-01-10\",\"et\":\"08:00\"}],\"warn\":[],\"at\":0}}";
    return NULL;
}
// 一个文件夹里（含子文件夹）有几个文件。/ How many files a folder holds, subfolders included.
static int count_files(const char* dir) {
    DIR* d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent* e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[512];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st)) continue;
        n += S_ISDIR(st.st_mode) ? count_files(p) : 1;
    }
    closedir(d);
    return n;
}
// 地图用的宿主回答：两个搜索结果、“这是哪里”、每一屏换一个 blob（内容是当前显示大小的测试帧）、收藏名单（宿主上
// 的，s_map_fav 表示收藏了北京南站）、离线保存一次做完 18 屏、最近画面；s_map_offline 时一律不回答（没联网）。
// Host answers for the map: two search results, "what is here", a new blob for every screen (the test frame for the
// current display size), the favourites on the host (s_map_fav means 北京南站 is saved), an offline save finished at
// once with 18 screens, and recent screens; nothing answers while s_map_offline is set (offline).
static int s_map_h = 1052, s_map_views, s_map_offline, s_map_fav, s_map_snaps, s_map_route_save;
#define MAP_FAV "{\"id\":\"f1\",\"name\":\"北京南站\",\"sub\":\"北京南站路, 右安门街道, 北京市, 中国\",\"lat\":39.8641006,\"lon\":116.3733186,\"z\":17}"
static const char* map_host(const char* path) {
    static char buf[4096];
    if (s_map_offline) return NULL;
    if (strstr(path, "/call/search"))
        return "{\"result\":{\"items\":[{\"name\":\"北京南站\",\"sub\":\"北京南站路, 右安门街道, 北京市, 中国\",\"lat\":39.8641006,"
               "\"lon\":116.3733186,\"z\":17,\"m\":4595},{\"name\":\"北京南站路\",\"sub\":\"西罗园街道, 北京市, 中国\",\"lat\":39.863651,"
               "\"lon\":116.3812968,\"z\":17,\"m\":4345}]}}";
    if (strstr(path, "/call/reverse"))
        return "{\"result\":{\"name\":\"北京南站12站台13站台\",\"sub\":\"北京南站路, 右安门街道, 北京市, 中国\",\"lat\":39.8651,\"lon\":116.3733}}";
    if (strstr(path, "/call/view")) {
        s_map_views++;
        snprintf(buf, sizeof(buf), "{\"result\":{\"blob\":\"%064x\",\"seq\":1,\"missing\":0,\"scale\":50}}", s_map_views);
        return buf;
    }
    if (strstr(path, "/call/snapshot")) {
        s_map_snaps++;
        return "{\"result\":{\"blob\":{\"$blob\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\"},\"missing\":0,\"scale\":50}}";
    }
    if (strstr(path, "/call/route"))
        return "{\"result\":{\"id\":\"00ab00ab00ab00ab\",\"mode\":\"foot\",\"dist\":1234,\"time\":900,\"lat\":39.864,\"lon\":116.377,"
               "\"z\":15,\"steps\":[{\"text\":\"出发\",\"m\":60,\"lat\":39.8641,\"lon\":116.3733},{\"text\":\"左转，进入北京南站路\","
               "\"m\":800,\"lat\":39.8645,\"lon\":116.374},{\"text\":\"到达终点\",\"m\":0,\"lat\":39.8636,\"lon\":116.3813}]}}";
    if (strstr(path, "/call/favs")) return s_map_fav ? "{\"result\":{\"items\":[" MAP_FAV "]}}" : "{\"result\":{\"items\":[]}}";
    if (strstr(path, "/call/fav")) {
        s_map_fav = !s_map_fav;
        return s_map_fav ? "{\"result\":{\"items\":[" MAP_FAV "]}}" : "{\"result\":{\"items\":[]}}";
    }
    if (s_map_route_save && (strstr(path, "/call/offlineStart") || strstr(path, "/call/offlineStatus"))) {
        // 整条路线：总览 15 级一屏，16 级沿线三屏。/ A whole route: one overview screen at 15, three along it at 16.
        int n = snprintf(buf, sizeof(buf), "{\"result\":{\"total\":4,\"levels\":[15,16],\"cells\":{\"15\":[\"0_0\"],"
                         "\"16\":[\"-1_0\",\"0_0\",\"1_0\"]},\"running\":false,\"error\":\"\",\"items\":[");
        static const int cz[] = {15, 16, 16, 16}, ci[] = {0, -1, 0, 1};
        for (int k = 0; k < 4; k++)
            n += snprintf(buf + n, sizeof(buf) - n, "%s{\"z\":%d,\"i\":%d,\"j\":0,\"blob\":{\"$blob\":\"%064x\"},\"missing\":0}",
                          k ? "," : "", cz[k], ci[k], 0x2000 + k);
        snprintf(buf + n, sizeof(buf) - n, "]}}");
        return buf;
    }
    if (strstr(path, "/call/offlineStart") || strstr(path, "/call/offlineStatus")) {
        int n = snprintf(buf, sizeof(buf), "{\"result\":{\"total\":18,\"running\":false,\"error\":\"\",\"items\":[");
        for (int k = 0; k < 18; k++)
            n += snprintf(buf + n, sizeof(buf) - n, "%s{\"z\":%d,\"i\":%d,\"j\":%d,\"blob\":{\"$blob\":\"%064x\"},\"missing\":0}",
                          k ? "," : "", 17 + k / 9, k % 3 - 1, (k % 9) / 3 - 1, 0x1000 + k);
        snprintf(buf + n, sizeof(buf) - n, "]}}");
        return buf;
    }
    if (strstr(path, "/blob/")) return snprintf(buf, sizeof(buf), "@file:build/tpk-test/map-%d.tfrm", s_map_h), buf;
    return NULL;
}
// PDF 阅读用的宿主回答：两本（一本 3 页带目录，排好 4 屏：第 1 页两屏，第 2、3 页开头都在第 3 屏）、上传链接、每屏一个 blob（按顺序给三张测试
// 帧）、记位置、删除；s_pdf_offline 时一律不回答。/ Host answers for PDF Reader: two books (one of 3 pages with an
// outline, laid out as 4 screens: page 1 takes two and pages 2 and 3 both start on the third), an upload link, a blob
// per screen (the three test frames in turn), positions and deletion; nothing answers while s_pdf_offline is set.
static int s_pdf_offline, s_pdf_pos, s_pdf_removed;
static const char* pdf_host(const char* path) {
    if (s_pdf_offline) return NULL;
    if (strstr(path, "/call/list"))
        return "{\"result\":{\"items\":[{\"id\":\"0123456789abcdef\",\"name\":\"测试文档\",\"pages\":3,\"size\":123456,\"t\":2,\"pos\":null,"
               "\"error\":\"\",\"probing\":false},{\"id\":\"fedcba9876543210\",\"name\":\"第二本\",\"pages\":0,\"size\":5000,\"t\":1,"
               "\"pos\":null,\"error\":\"\",\"probing\":true}]}}";
    if (strstr(path, "/call/uploadStart"))
        return "{\"result\":{\"url\":\"http://192.168.1.5:8080/v1/apps/tools.pdf/up/0123456789abcdef0123456789abcdef\",\"expires\":1,\"maxMB\":300}}";
    if (strstr(path, "/call/open"))
        return "{\"result\":{\"state\":\"done\",\"n\":4,\"pageStart\":[0,2,2],\"screenPage\":[0,0,1,2],\"pages\":3,\"toc\":[{\"t\":\"第一章\",\"l\":1,\"p\":0},"
               "{\"t\":\"第二章\",\"l\":1,\"p\":1}],\"pos\":null}}";
    if (strstr(path, "/call/screen"))
        return "{\"result\":{\"blob\":{\"$blob\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\"}}}";
    if (strstr(path, "/call/pos")) return s_pdf_pos++, "{\"result\":{\"pos\":null}}";
    if (strstr(path, "/call/remove")) return s_pdf_removed++, "{\"result\":{\"ok\":true}}";
    if (strstr(path, "/blob/")) {
        static int k;
        static char f[64];
        snprintf(f, sizeof(f), "@file:build/tpk-test/arxiv-screen-%d.tfrm", k++ % 3);
        return f;
    }
    return NULL;
}
// 航班用的宿主回答：一班已起飞的航班（机场名故意长，看截短）。/ Host answer for the flights app: one departed flight
// (airport names deliberately long to exercise shortening).
static const char* flight_host(const char* path) {
    if (strstr(path, "/call/route"))
        return "{\"result\":{\"at\":0,\"flights\":[{\"id\":\"MU5137_2026-12-06_SHA_PEK\",\"number\":\"MU 5137\",\"airline\":\"China Eastern\","
               "\"status\":\"Expected\",\"statusText\":\"计划\",\"final\":false,\"codeshare\":false,\"aircraft\":\"\",\"reg\":\"\",\"km\":null,"
               "\"dep\":{\"code\":\"SHA\",\"city\":\"Shanghai\",\"name\":\"Shanghai Hongqiao International\",\"date\":\"2026-12-06\",\"sched\":\"07:00\",\"schedUtc\":0,"
               "\"time\":\"\",\"timeDate\":\"\",\"kind\":\"\",\"late\":null,\"terminal\":\"2\",\"gate\":\"\",\"desk\":\"\",\"belt\":\"\"},"
               "\"arr\":{\"code\":\"PEK\",\"city\":\"Beijing\",\"name\":\"Beijing Capital\",\"date\":\"2026-12-06\",\"sched\":\"09:15\",\"schedUtc\":0,"
               "\"time\":\"\",\"timeDate\":\"\",\"kind\":\"\",\"late\":null,\"terminal\":\"2\",\"gate\":\"\",\"desk\":\"\",\"belt\":\"\"},\"updated\":\"\"}]}}";
    if (strstr(path, "/call/lookup"))
        return "{\"result\":{\"at\":0,\"flights\":[{\"id\":\"MU5101_2026-12-06_SHA_PEK\",\"number\":\"MU 5101\",\"airline\":\"China Eastern Airlines\","
               "\"status\":\"Departed\",\"statusText\":\"已起飞\",\"final\":false,\"codeshare\":false,\"aircraft\":\"Airbus A330-300\",\"reg\":\"B-6123\",\"km\":1088,"
               "\"dep\":{\"code\":\"SHA\",\"city\":\"Shanghai\",\"name\":\"Shanghai Hongqiao International Airport\",\"date\":\"2026-12-06\",\"sched\":\"08:00\",\"schedUtc\":0,"
               "\"time\":\"08:22\",\"timeDate\":\"2026-12-06\",\"kind\":\"实际\",\"late\":22,\"terminal\":\"2\",\"gate\":\"A12\",\"desk\":\"C01-C20\",\"belt\":\"\"},"
               "\"arr\":{\"code\":\"PEK\",\"city\":\"Beijing\",\"name\":\"Beijing Capital International Airport\",\"date\":\"2026-12-06\",\"sched\":\"10:15\",\"schedUtc\":0,"
               "\"time\":\"10:31\",\"timeDate\":\"2026-12-06\",\"kind\":\"预测\",\"late\":16,\"terminal\":\"3\",\"gate\":\"\",\"desk\":\"\",\"belt\":\"26\"},"
               "\"updated\":\"\"}]}}";
    return NULL;
}
void xfer_stub_received(const char* name);

#define W 684
#define H 1216
#ifndef ROOT
#define ROOT "build/render/Apps"   // 编译时可用 -DROOT 换（单独跑预览时）/ Overridable with -DROOT (for standalone previews)
#endif
#define PKGS "build/tpk-test"
// tos_wall.c 的主机测试开关。/ Host test switches in tos_wall.c.
extern bool tos_wall_last_streamed, tos_wall_skip_stream;

uint8_t* host_fb(void);
void host_png(const char* path);

static const char* s_out;
static int s_bad;

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        printf("CHECK cannot read %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* s = malloc(n + 1);
    fread(s, 1, n, f);
    s[n] = 0;
    fclose(f);
    return s;
}

// 整个读出二进制文件（没有返回 NULL）。/ Read a whole binary file (NULL when missing).
static uint8_t* read_bin(const char* path, size_t* n) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* b = malloc(len > 0 ? (size_t)len : 1);
    *n = b ? fread(b, 1, (size_t)len, f) : 0;
    fclose(f);
    return b;
}

static void write_bin(const char* path, const uint8_t* b, size_t n) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(b, 1, n, f);
    fclose(f);
}

static void put_inbox(const char* name) {
    char from[256], to[256];
    snprintf(from, sizeof(from), "%s/%s", PKGS, name);
    snprintf(to, sizeof(to), "%s/.inbox/%s", ROOT, name);
    mkdir(ROOT, 0755);
    mkdir(ROOT "/.inbox", 0755);
    FILE* a = fopen(from, "rb");
    FILE* b = fopen(to, "wb");
    if (!a || !b) {
        printf("CHECK cannot copy %s\n", name);
        exit(1);
    }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
    fclose(a);
    fclose(b);
}

// 最近一次提交的刷新方式和区域（看画布是不是只刷了变的那一格）。/ The last commit's refresh (to see that a canvas
// refreshed only the square that changed).
static tos_present_t s_last_commit;
static tos_present_t s_last_frame;   // frame 贴完最后一次要刷的 / The last present after a frame applied data

static void pump(void) {
    for (int guard = 0; guard < 6; guard++) {
        tos_commit_t how;
        tos_tree_t* t = tos_js_take(&how);
        if (t) s_last_commit = tos_ui_commit(t, how);
        tos_js_kbd_req_t kr;
        if (tos_js_take_kbd(&kr)) tos_ui_kbd_open(kr.title, kr.value, kr.placeholder, kr.chinese);
        static tos_js_read_req_t rr;
        if (tos_js_take_read(&rr) && (tos_ui_read_comic(rr.rtl, rr.prev, rr.next), true) && tos_ui_read_open(rr.path, rr.chapter, rr.offset, rr.px, rr.save_dir).mode == TOS_REFRESH_NONE)
            tos_js_event((tos_event_t){TOS_H_READ_DONE, 1});
        tos_xfer_view_t xv;
        if (tos_js_take_xfer(&xv)) tos_ui_xfer_show(&xv);
        tos_present_t fp;
        while (tos_js_take_present(&fp)) s_last_frame = fp;
        const tos_js_app_t* next = tos_js_take_switch();
        if (!next) return;
        tos_js_start(next);
    }
}

// 预读：先把下一页画进备用缓冲区，翻过去拿来用；和不预读、当场画出来的必须逐像素一样。/ Prefetch: draw the next page
// into the spare buffer and use it on turning; it must match a page drawn on the spot pixel for pixel.
static bool prefetch_matches(void) {
    static uint8_t a[W * H / 2];
    if (!tos_ui_read_prefetch()) return false;
    tos_ui_turn(1);
    memcpy(a, host_fb(), sizeof(a));
    tos_ui_redraw(TOS_REFRESH_GC16);
    return !memcmp(a, host_fb(), sizeof(a));
}

static void shot(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/app_%s.png", s_out, name);
    host_png(path);
}

static void check(const char* what, bool ok) {
    printf("%-5s %s\n", ok ? "ok" : "CHECK", what);
    s_bad += !ok;
}

static void tap(int handler) {
    int x, y;
    if (!tos_ui_find(handler, 0, &x, &y)) {
        printf("CHECK tap %d not found on %s\n", handler, tos_js_current() ? tos_js_current()->id : "?");
        s_bad++;
        return;
    }
    tos_ui_press(x, y);
    tos_present_t out;
    tos_js_event(tos_ui_release(true, &out));
    pump();
}

// 在键盘上依次按这些键（见 tos_ui_kbd_key）。/ Press these keys on the keyboard in turn (see tos_ui_kbd_key).
static void type_keys(const char* keys) {
    for (const char* k = keys; *k; k++) {
        int x, y;
        if (!tos_ui_kbd_key(*k, &x, &y)) {
            printf("CHECK key %d not on the keyboard\n", *k);
            s_bad++;
            return;
        }
        tos_ui_press(x, y);
        tos_present_t out;
        const tos_event_t ev = tos_ui_release(true, &out);
        if (ev.handler != TOS_H_NONE) tos_js_event(ev);
        pump();
    }
}

// 按文字点一下。/ Tap by text.
static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void tap_text(const char* text) {
    int x, y;
    if (!tos_ui_find_text(text, &x, &y)) {
        printf("CHECK \"%s\" not found on %s\n", text, tos_js_current() ? tos_js_current()->id : "?");
        s_bad++;
        return;
    }
    tos_ui_press(x, y);
    tos_present_t out;
    const tos_event_t ev = tos_ui_release(true, &out);
    if (ev.handler != TOS_H_NONE) tos_js_event(ev);
    pump();
}

// 翻页找到这段文字再点（设置页这类长页面）。/ Turn pages until the text shows, then tap it (long pages such as
// Settings).
static void tap_find(const char* text) {
    int x, y;
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    if (tos_ui_scrollable()) {
        tos_ui_scroll_by(-100000);
        for (int i = 0; i < 20 && !tos_ui_find_text(text, &x, &y); i++) tos_ui_scroll_by(240);
    } else {
        for (int i = 0; i < 8 && !tos_ui_find_text(text, &x, &y); i++) tos_ui_turn(1);
    }
    tap_text(text);
}

// 让网络结果回来、Promise 跑完。/ Let network results arrive and Promises run.
static void settle_net(void) {
    for (int i = 0; i < 4; i++) {
        tos_js_tick();
        pump();
    }
}

// 等到屏幕上出现这段文字（应用用 setTimeout 隔几秒问一次宿主）。/ Wait until this text shows (apps ask the host every few
// seconds with setTimeout).
static bool wait_text(const char* text, int ms) {
    int x, y;
    for (int t = 0; t < ms; t += 50) {
        settle_net();
        if (tos_ui_find_text(text, &x, &y)) return true;
        usleep(50 * 1000);
    }
    return false;
}

// 在屏幕上某一点点一下（阅读页用）。/ Tap one point on the screen (for the reading page).
static tos_event_t tap_xy(int x, int y) {
    tos_ui_press(x, y);
    tos_present_t out;
    const tos_event_t ev = tos_ui_release(true, &out);
    if (ev.handler != TOS_H_NONE) tos_js_event(ev);
    pump();
    return ev;
}

static bool file_has(const char* path, const char* needle) {
    char* s = slurp(path);
    const bool ok = s && strstr(s, needle);
    free(s);
    return ok;
}

int host_px(int x, int y);
#define fb_px host_px

// 全屏指纹：比较按下前后和松手后是不是逐像素一样。/ A whole-screen fingerprint to compare before, during and after
// a press pixel by pixel.
static uint64_t screen_sum(void) {
    uint64_t h = 1469598103934665603ull;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) h = (h ^ (uint64_t)fb_px(x, y)) * 1099511628211ull;
    return h;
}

// 按住一段文字拍一张，再在外面松手：按下要变样，松手要逐像素复原。/ Press on a text and take a shot, then release
// outside: the press must change the screen and the release restore it pixel for pixel.
static void press_check(const char* text, const char* name) {
    int x, y;
    if (!tos_ui_find_text(text, &x, &y)) {
        printf("CHECK \"%s\" not found for the press check\n", text);
        s_bad++;
        return;
    }
    const uint64_t before = screen_sum();
    tos_ui_press(x, y);
    shot(name);
    check("a press shows the dots", screen_sum() != before);
    tos_present_t out;
    tos_ui_release(false, &out);
    check("releasing restores the screen", screen_sum() == before);
}

static bool on(const char* id) { return tos_js_current() && !strcmp(tos_js_current()->id, id); }

// 翻页找这段文字（不点）。/ Turn pages looking for the text (no tap).
static bool find_any(const char* text) {
    int x, y;
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    if (tos_ui_scrollable()) {
        tos_ui_scroll_by(-100000);
        for (int i = 0; i < 20; i++) {
            if (tos_ui_find_text(text, &x, &y)) return x >= 0 && x < 720 * 2 && y >= 0;
            tos_ui_scroll_by(240);
        }
        return false;
    }
    for (int i = 0; i < 8; i++) {
        if (tos_ui_find_text(text, &x, &y)) return x >= 0 && x < 720 * 2 && y >= 0;
        tos_ui_turn(1);
    }
    return false;
}

// 其它两档显示大小（130%、200%）各排一次（点两下底栏的“列表 / 封面”让应用重画），检查 want 里的字都排得下、找得到，
// 再回到 100%。/ Lay the page out at the other display sizes (130%, 200%) by tapping the dock's list / cover switch
// twice so the app redraws, check every text in want is placed and reachable, then return to 100%.
static void at_scales(const char* name, const char* const* want, int n) {
    static const int scales[] = {130, 200, 100};
    for (int k = 0; k < 3; k++) {
        tos_ui_set_scale(scales[k]);
        tap_text("列表");
        tap_text("封面");
        if (scales[k] == 100) break;
        for (int i = 0; i < n; i++) {
            char what[160];
            snprintf(what, sizeof(what), "%s at %d%%: \"%s\" is reachable", name, scales[k], want[i]);
            check(what, find_any(want[i]));
        }
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        char shotname[96];
        snprintf(shotname, sizeof(shotname), "%s_%d", name, scales[k]);
        shot(shotname);
    }
}

// 从第一屏起逐屏找这段文字，找到就停在那一屏（不点）。/ Look for the text screen by screen from the first, stopping on
// the screen that has it (no tap).
static bool find_paged(const char* text) {
    int x, y;
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    for (int i = 0; i < tos_ui_pages(); i++) {
        if (tos_ui_find_text(text, &x, &y)) return true;
        tos_ui_turn(1);
    }
    return false;
}

static void open_app(const char* id) {
    const tos_js_app_t* a = tos_js_find(id);
    if (!a) {
        printf("CHECK app %s not installed\n", id);
        s_bad++;
        return;
    }
    tos_js_start(a);
    pump();
}

static void launcher(void) {
    tos_js_start(tos_js_find("os.launcher"));
    pump();
}

static bool exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void current_of(const char* id, char* out, size_t cap) {
    char p[256];
    snprintf(p, sizeof(p), "%s/%s/code/current", ROOT, id);
    out[0] = 0;
    FILE* f = fopen(p, "rb");
    if (f) {
        out[fread(out, 1, cap - 1, f)] = 0;
        fclose(f);
    }
}

/* ---- 展示截图 / Showcase screenshots ---- */

// 介绍页用的截图：只装五个自带应用，书架放几本公版古典小说，画桌面、应用管理、书架、阅读页、设置、拼音输入。
// 不出现任何第三方平台的名字、图标和内容。TOS_SHOWCASE=1 时只做这件事（配 TOS_FONT 用完整字体）。
// Screenshots for introduction pages: only the five built-in apps, a shelf of public-domain Chinese classics, and the
// launcher, app management, shelf, reader, settings and pinyin input. No third-party platform names, icons or content.
// TOS_SHOWCASE=1 does only this (use TOS_FONT for the full font).
static void write_text(const char* path, const char* text) {
    FILE* f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

// 豆瓣影视：宿主回答从一个文件夹里读。测试用 build/tpk-test/douban-test（仓库样例，make_test_tpks.py 拷来，带占位海报），
// TOS_DOUBAN_PREVIEW=1 的预览用 build/tpk-test/douban（本机从豆瓣取的真实样例，不进仓库）。/ Douban Movies & TV: host
// answers come from a folder. The test uses build/tpk-test/douban-test (the repository samples copied by
// make_test_tpks.py, with placeholder posters); the TOS_DOUBAN_PREVIEW=1 preview uses build/tpk-test/douban (real
// samples taken from Douban locally, not in the repository).
static const char* s_db_dir = "build/tpk-test/douban-test";
static const char* s_db_list = "showing";
static const char* s_db_detail = "movie";
static const char* douban_host(const char* path) {
    static char buf[320];
    if (strstr(path, "/call/list")) return snprintf(buf, sizeof(buf), "@file:%s/list-%s.json", s_db_dir, s_db_list), buf;
    if (strstr(path, "/call/detail")) return snprintf(buf, sizeof(buf), "@file:%s/detail-%s.json", s_db_dir, s_db_detail), buf;
    if (strstr(path, "/call/search")) return snprintf(buf, sizeof(buf), "@file:%s/search.json", s_db_dir), buf;
    if (strstr(path, "/call/review")) return snprintf(buf, sizeof(buf), "@file:%s/review.json", s_db_dir), buf;
    if (strstr(path, "/call/poster"))
        return "{\"result\":{\"blob\":{\"$blob\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\"}}}";
    if (strstr(path, "/blob/")) return snprintf(buf, sizeof(buf), "@file:%s/posters.zip", s_db_dir), buf;
    return NULL;
}

static void douban_settle(void) {
    for (int i = 0; i < 4; i++) settle_net();
}

// 点一遍：电影分段、Top250、电影详情和影评、加想看、剧集分段、剧集口碑和详情、想看清单、搜索。review 是第一篇影评的标题。
// A walk through: film segments, Top 250, a film's details and a review, add to the watch list, series segments, the
// series weekly best and a series' details, the watch list and a search. review is the first review's title.
static void douban_walk(const char* review) {
    put_inbox("douban.movies-current.tpk");
    launcher();
    tos_js_set_info("0.0.23", "");
    g_net_answer = douban_host;
    s_db_list = "showing";
    open_app("douban.movies");
    douban_settle();
    shot("douban_showing");
    check("douban opens on films now playing", on("douban.movies") && tos_ui_has_text("正在热映 · 78 部") && tos_ui_has_text("悲惨世界"));
    check("douban posters arrive in the pack", tos_ui_has_text("posters.pack#"));
    s_db_list = "soon";
    tap_text("即将");
    douban_settle();
    shot("douban_soon");
    check("coming soon shows release days", tos_ui_has_text("12.11上映"));
    s_db_list = "top250";
    tap_text("Top250");
    douban_settle();
    shot("douban_top250");
    check("Top250 lists ranked rows", tos_ui_has_text("1. 肖申克的救赎") && tos_ui_has_text("9.7"));
    s_db_detail = "movie";
    tap_text("1. 肖申克的救赎");
    douban_settle();
    shot("douban_movie");
    check("film details: original title, rating, director", tos_ui_has_text("The Shawshank Redemption") && tos_ui_has_text("豆瓣 9.7") &&
                                                         tos_ui_has_text("导演 弗兰克·德拉邦特"));
    check("a re-release date that does not match the year is hidden", !tos_ui_has_text("上映 2026"));
    tos_ui_turn(1);
    shot("douban_movie_p2");
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    tap_find(review);
    douban_settle();
    shot("douban_review");
    check("a review opens with its author", tos_ui_has_text(" 的评论"));
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    tap_text("想看");
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    check("back from a film returns to Top250", tos_ui_has_text("1. 肖申克的救赎"));
    s_db_list = "tv_hot";
    tap_text("剧集");
    douban_settle();
    shot("douban_tv");
    check("series open on trending", tos_ui_has_text("热门剧集 · 208 部"));
    {
        int x, y;   // 分段标签不在 has_text 的文字里，按位置找。/ Segment tabs are found by position, not has_text.
        check("series have their own segments", tos_ui_find_text("韩剧", &x, &y) && tos_ui_find_text("综艺", &x, &y));
    }
    s_db_list = "tv_best";
    tap_text("口碑");
    douban_settle();
    shot("douban_tv_best");
    s_db_detail = "tv";
    tap_text("1. 我的有罪之人");
    douban_settle();
    shot("douban_tv_detail");
    check("series details show episodes and first airing", tos_ui_has_text("共 12 集") && tos_ui_has_text("首播 2026-10-19"));
    tap_text("想看");
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    tap_text("想看");
    douban_settle();
    shot("douban_want");
    check("the watch list holds a series and a film", tos_ui_has_text("2 部") && tos_ui_has_text("剧集") && tos_ui_has_text("电影"));
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    tap_text("搜索");
    tap_text("片名、导演或演员");
    type_keys("fanhua\n");
    douban_settle();
    shot("douban_search");
    check("search marks series and films", tos_ui_has_text("繁花") && tos_ui_has_text("剧集 · 中国大陆") && tos_ui_has_text("电影 · 中国香港"));
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    g_net_answer = NULL;
}

// TOS_DOUBAN_PREVIEW=test 只跑豆瓣这段测试（仓库样例）；别的值用本机的真实样例出图。/ TOS_DOUBAN_PREVIEW=test runs only
// the Douban test (repository samples); any other value renders from the local real samples.
static int douban_preview(void) {
    const bool test = !strcmp(getenv("TOS_DOUBAN_PREVIEW"), "test");
    if (!test) s_db_dir = "build/tpk-test/douban";
    douban_walk(test ? "测试影评标题1" : "十年·肖申克的救赎");
    printf("douban preview: %d problems\n", s_bad);
    return s_bad ? 1 : 0;
}

// 多语言展示图（TOS_SHOWCASE=lang）：五个自带应用，桌面和设置按中、英、日、韩各出一张，再加一页英文书（公版《爱丽丝
// 漫游奇境》开头，看按单词折行）。/ Language showcase (TOS_SHOWCASE=lang): the five built-in apps, the launcher and
// settings in Chinese, English, Japanese and Korean, plus an English book page (the public-domain opening of Alice's
// Adventures in Wonderland, showing word wrapping).
static int showcase_lang(void) {
    system("rm -rf build/sdcard/books build/sdcard/comics");
    mkdir("/sdcard", 0755);
    mkdir("/sdcard/books", 0755);
    write_text("/sdcard/books/Alice in Wonderland.txt",
               "CHAPTER I. Down the Rabbit-Hole\n\n"
               "Alice was beginning to get very tired of sitting by her sister on the bank, and of having nothing to do: "
               "once or twice she had peeped into the book her sister was reading, but it had no pictures or conversations "
               "in it, \"and what is the use of a book,\" thought Alice \"without pictures or conversations?\"\n\n"
               "So she was considering in her own mind (as well as she could, for the hot day made her feel very sleepy "
               "and stupid), whether the pleasure of making a daisy-chain would be worth the trouble of getting up and "
               "picking the daisies, when suddenly a White Rabbit with pink eyes ran close by her.\n\n"
               "There was nothing so very remarkable in that; nor did Alice think it so very much out of the way to hear "
               "the Rabbit say to itself, \"Oh dear! Oh dear! I shall be late!\" (when she thought it over afterwards, it "
               "occurred to her that she ought to have wondered at this, but at the time it all seemed quite natural); "
               "but when the Rabbit actually took a watch out of its waistcoat-pocket, and looked at it, and then hurried "
               "on, Alice started to her feet.\n");
    write_text("/sdcard/books/西游记.txt", "第一回 灵根育孕源流出 心性修持大道生\n\n诗曰：混沌未分天地乱，茫茫渺渺无人见。\n");
    const char* apps[] = {"library.books-current.tpk", "library.comics-current.tpk", "library.pictures-current.tpk",
                          "library.todo-current.tpk", "library.files-current.tpk"};
    for (int i = 0; i < 5; i++) put_inbox(apps[i]);
    launcher();
    tap_text("知道了");
    static const struct { tos_lang_t lang; const char* code; } L[] = {
        {TOS_LANG_ZH, "zh"}, {TOS_LANG_EN, "en"}, {TOS_LANG_JA, "ja"}, {TOS_LANG_KO, "ko"}};
    char name[48];
    for (int i = 0; i < 4; i++) {
        tos_lang_set(L[i].lang);
        tos_js_refresh_apps();
        launcher();
        snprintf(name, sizeof(name), "lang_%s_home", L[i].code);
        shot(name);
        tap_xy(405, 1168);   // 底栏的设置（齿轮）/ Settings (the gear) in the dock
        snprintf(name, sizeof(name), "lang_%s_settings", L[i].code);
        shot(name);
    }
    tos_lang_set(TOS_LANG_EN);
    tos_js_refresh_apps();
    launcher();
    open_app("library.books");
    for (int i = 0; i < 4; i++) settle_net();
    shot("lang_en_shelf");
    tap_find("Alice in Wonderland");
    if (tos_ui_read_active()) shot("lang_en_reader");
    tos_lang_set(TOS_LANG_ZH);
    printf("showcase lang done\n");
    return 0;
}

static int showcase(void) {
    system("rm -rf build/sdcard/books build/sdcard/comics");
    mkdir("/sdcard", 0755);
    mkdir("/sdcard/books", 0755);
    write_text("/sdcard/books/西游记.txt",
               "第一回 灵根育孕源流出 心性修持大道生\n\n"
               "诗曰：\n混沌未分天地乱，茫茫渺渺无人见。\n自从盘古破鸿蒙，开辟从兹清浊辨。\n覆载群生仰至仁，发明万物皆成善。\n"
               "欲知造化会元功，须看西游释厄传。\n\n"
               "盖闻天地之数，有十二万九千六百岁为一元。将一元分为十二会，乃子、丑、寅、卯、辰、巳、午、未、申、酉、戌、亥之十二支也。"
               "每会该一万八百岁。且就一日而论：子时得阳气，而丑则鸡鸣；寅不通光，而卯则日出；辰时食后，而巳则挨排；日午天中，而未则西蹉；"
               "申时晡而日落酉，戌黄昏而人定亥。譬于大数，若到戌会之终，则天地昏曚而万物否矣。\n\n"
               "再去五千四百岁，交亥会之初，则当黑暗，而两间人物俱无矣，故曰混沌。又五千四百岁，亥会将终，贞下起元，近子之会，而复逐渐开明。"
               "邵康节曰：“冬至子之半，天心无改移。一阳初动处，万物未生时。”到此，天始有根。\n\n"
               "再五千四百岁，正当子会，轻清上腾，有日，有月，有星，有辰。日、月、星、辰，谓之四象。故曰，天开于子。"
               "又经五千四百岁，子会将终，近丑之会，而逐渐坚实。易曰：“大哉乾元！至哉坤元！万物资生，乃顺承天。”至此，地始凝结。\n\n"
               "再五千四百岁，正当丑会，重浊下凝，有水，有火，有山，有石，有土。水、火、山、石、土谓之五形。故曰，地辟于丑。"
               "又经五千四百岁，丑会终而寅会之初，发生万物。历曰：“天气下降，地气上升；天地交合，群物皆生。”至此，天清地爽，阴阳交合。\n\n"
               "再五千四百岁，正当寅会，生人，生兽，生禽，正谓天地人，三才定位。故曰，人生于寅。\n\n"
               "感盘古开辟，三皇治世，五帝定伦，世界之间，遂分为四大部洲：曰东胜神洲，曰西牛贺洲，曰南赡部洲，曰北俱芦洲。"
               "这部书单表东胜神洲。海外有一国土，名曰傲来国。国近大海，海中有一座名山，唤为花果山。此山乃十洲之祖脉，三岛之来龙，"
               "自开清浊而立，鸿蒙判后而成。\n\n"
               "第二回 悟彻菩提真妙理 断魔归本合元神\n\n话表美猴王得了姓名，怡然踊跃，对菩提前作礼启谢。\n");
    write_text("/sdcard/books/红楼梦.txt", "红楼梦\n\n第一回 甄士隐梦幻识通灵 贾雨村风尘怀闺秀\n\n此开卷第一回也。\n");
    write_text("/sdcard/books/三国演义.txt", "三国演义\n\n第一回 宴桃园豪杰三结义 斩黄巾英雄首立功\n\n话说天下大势，分久必合，合久必分。\n");
    write_text("/sdcard/books/水浒传.txt", "水浒传\n\n第一回 张天师祈禳瘟疫 洪太尉误走妖魔\n\n话说大宋仁宗天子在位。\n");
    write_text("/sdcard/books/儒林外史.txt", "儒林外史\n\n第一回 说楔子敷陈大义 借名流隐括全文\n\n人生南北多歧路。\n");
    write_text("/sdcard/books/聊斋志异.txt", "聊斋志异\n\n考城隍\n\n予姊丈之祖宋公，讳焘，邑廪生。\n");
    write_text("/sdcard/books/镜花缘.txt", "镜花缘\n\n第一回 女魁星北斗垂景象 老王母西池赐芳筵\n\n昔曹大家女诫云。\n");
    write_text("/sdcard/books/老残游记.txt", "老残游记\n\n第一回 土不制水历年成患 风能鼓浪到处可危\n\n话说山东登州府东门外有一座大山。\n");

    const char* apps[] = {"library.books-current.tpk", "library.comics-current.tpk", "library.pictures-current.tpk",
                          "library.todo-current.tpk", "library.files-current.tpk"};
    for (int i = 0; i < 5; i++) put_inbox(apps[i]);
    launcher();
    tap_text("知道了");
    shot("showcase_launcher");
    tap_text("应用");
    shot("showcase_apps");

    // 先读一下西游记：书架上它排第一、带进度。/ Read Journey to the West first so it leads the shelf with progress.
    open_app("library.books");
    for (int i = 0; i < 4; i++) settle_net();
    tap_find("西游记");
    if (tos_ui_read_active()) {
        shot("showcase_reader");
        tos_ui_turn(1);
        if (tos_ui_read_take_report()) {
            tos_js_event((tos_event_t){TOS_H_READ_PROGRESS, 0});
            pump();
        }
        tap_xy(W / 2, H / 2);   // 工具条 / The toolbar
        tap_xy(40, 50);         // 返回 / Back
        settle_net();
    }
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    shot("showcase_shelf");

    launcher();
    tap_text("设置");
    shot("showcase_settings");
    // 设置的几个二级页：看分段选择、胶囊按钮的样式。/ A few settings subpages: the segmented choices and capsule
    // buttons.
    shot("showcase_set_display");
    tap_text("字体");
    shot("showcase_set_font");
    tap_xy(40, 50);
    tap_xy(40, 50);
    tap_text("睡眠与锁屏");
    shot("showcase_set_sleep");
    tap_xy(40, 50);
    tap_text("宿主");
    shot("showcase_set_host");
    tap_xy(40, 50);
    tap_text("关于 TreaderOS");
    shot("showcase_set_about");
    tap_xy(40, 50);

    open_app("library.todo");
    tap(1);
    if (pinyin_ime_ready() || tos_ui_kbd_active()) {
        type_keys("yuedu");
        shot("showcase_pinyin");
    }
    printf("showcase done\n");
    return 0;
}

static bool test_light_enabled;
static int test_light_brightness=50,test_light_warmth=50,test_light_calls;
static bool test_light_get(bool* enabled,int* brightness,int* warmth) {
    *enabled=test_light_enabled; *brightness=test_light_brightness; *warmth=test_light_warmth; return true;
}
static bool test_light_set(bool enabled,int brightness,int warmth) {
    test_light_calls++;
    test_light_enabled=enabled; test_light_brightness=brightness; test_light_warmth=warmth; return true;
}
static void frontlight_api_checks(const tos_js_app_t* catalog, int count) {
    tos_js_app_t probe={"os.launcher","light probe",
        "if(os.frontlight.get().available || os.frontlight.set({enabled:true})) throw Error('unexpected capability');",512*1024,NULL};
    tos_js_set_catalog(&probe,1);
    check("frontlight absent without system callbacks",tos_js_start(&probe));
    tos_js_stop();
    tos_js_set_frontlight(test_light_get,test_light_set);
    probe.code="if(!os.frontlight.get().available || !os.frontlight.set({enabled:true,brightness:25,warmth:75})) throw Error('set failed');"
        "for(const x of [-1,101,1.5,NaN,'20']) {let caught=false;try{os.frontlight.set({brightness:x})}catch(e){caught=true}if(!caught)throw Error('invalid accepted')}";
    check("frontlight validates percentages and applies through callback",tos_js_start(&probe));
    check("frontlight callback receives complete settings",test_light_enabled && test_light_brightness==25 && test_light_warmth==75 && test_light_calls==1);
    tos_js_stop();
    tos_js_app_t ordinary=probe;
    ordinary.id="demo.light";
    ordinary.code="let caught=false;try{os.frontlight.set({enabled:false})}catch(e){caught=true}if(!caught)throw Error('unauthorized set');";
    check("ordinary apps cannot change frontlight",tos_js_start(&ordinary) && test_light_calls==1);
    tos_js_stop();
    tos_js_set_catalog(catalog,count);
    // 桌面底栏的前光开关：0% 时开灯先调到 25%，再点关掉，亮度不动。/ The launcher dock's frontlight switch: turning on
    // at 0% goes to 25%, another tap turns it off and keeps the brightness.
    test_light_enabled=false; test_light_brightness=0; test_light_warmth=50; test_light_calls=0;
    launcher();
    check("the dock has a frontlight switch on a capable board",find_any("前光"));
    tap_text("前光");
    shot("metalio_dock_light_on");
    check("the dock switch turns the frontlight on at 25%",test_light_enabled && test_light_brightness==25 && test_light_calls==1);
    tap_text("前光");
    shot("metalio_dock_light_off");
    check("a second tap turns it off and keeps the brightness",!test_light_enabled && test_light_brightness==25 && test_light_calls==2);
    tap_text("设置");
    tap_text("前光");
    shot("metalio_frontlight");
    check("frontlight settings render on a capable board",find_any("开启前光"));
    tos_js_set_frontlight(NULL,NULL);
    tos_js_stop();
    launcher();
    check("no frontlight switch in the dock without a frontlight",!find_any("前光"));
    tos_js_stop();
}

// 一页 300 行加底栏和确认框：正文把回调用完以前，底栏和确认框先登记，都点得动；第 300 行也点得动。
// A page of 300 rows with a dock and a dialog: the dock and dialog register before the body can use up the callbacks,
// so both respond, and so does the 300th row.
static void handler_limit_checks(const tos_js_app_t* catalog, int count) {
    tos_js_app_t probe = {"demo.many", "many rows",
        "let hit='';function draw(){const body=[{type:'text',text:'点了：'+hit}];"
        "for(let i=0;i<300;i++)body.push({type:'row',text:'行'+i,onTap(){hit='行'+i;draw();}});"
        "ui.render({title:'多行',body,dock:[{text:'底栏',onTap(){hit='开框';draw();}}],"
        "dialog:hit==='开框'?{title:'框',buttons:[{text:'关框',onTap(){hit='关了';draw();}}]}:undefined});}draw();",
        512 * 1024, NULL};
    tos_js_set_catalog(&probe, 1);
    check("a 300-row page starts", tos_js_start(&probe));
    pump();
    tap_text("底栏");
    check("the dock responds after 300 rows", tos_ui_find_text("关框", &(int){0}, &(int){0}));
    tap_text("关框");
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    check("the dialog responds after 300 rows", tos_ui_has_text("点了：关了"));
    check("the 300th row is reachable", find_paged("行299"));
    tap_text("行299");
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    check("the 300th row responds", tos_ui_has_text("点了：行299"));
    tos_js_stop();
    tos_js_set_catalog(catalog, count);
}

// os.info().ime 看内置词库：卡上没有 ime/pinyin-v1.bin 也是 true。/ os.info().ime follows the built-in lexicon: true
// even without ime/pinyin-v1.bin on the card.
static void ime_info_check(const tos_js_app_t* catalog, int count) {
    tos_js_app_t probe = {"demo.ime", "ime",
        "ui.render({title:'输入法',body:[{type:'text',text:'拼音：'+(os.info().ime?'有':'没有')}]});",
        256 * 1024, NULL};
    struct stat st;
    check("the test card has no lexicon file", tos_host_stat("/sdcard/ime/pinyin-v1.bin", &st) != 0);
    tos_js_set_catalog(&probe, 1);
    check("the ime probe starts", tos_js_start(&probe));
    pump();
    check("os.info().ime is true with the built-in lexicon", tos_ui_has_text("拼音：有"));
    tos_js_stop();
    tos_js_set_catalog(catalog, count);
}

// os.info().bt 是能力名数组，os.bt 是状态；主机上没有提供者：空数组、不支持、没开、没有配对。/ os.info().bt is an
// array of capability names and os.bt the state; the host has no provider: empty, unsupported, off, nothing paired.
static void bt_info_check(const tos_js_app_t* catalog, int count) {
    tos_js_app_t probe = {"demo.bt", "bt",
        "const b=os.info().bt;const s=os.bt.state();ui.render({title:'蓝牙',body:[{type:'text',text:'蓝牙：'+"
        "(Array.isArray(b)?b.length+' 项':'没有')+' '+os.bt.supported()+' '+s.on+' '+os.bt.bonds().length}]});",
        256 * 1024, NULL};
    tos_js_set_catalog(&probe, 1);
    check("the bt probe starts", tos_js_start(&probe));
    pump();
    check("os.info().bt is an empty array without providers", tos_ui_has_text("蓝牙：0 项 false false 0"));
    tos_js_stop();
    tos_js_set_catalog(catalog, count);
}

/* ---- 蓝牙设置页 / Bluetooth settings ---- */

// 假的蓝牙提供者：两台扫描到的设备，点了就连上、记进配对列表，学键时等测试替它“按一下”。/ A fake Bluetooth provider: two
// scanned devices; a tap connects and records it as paired, and learning waits for the test to "press" for it.
static bool fbt_scanning;
static char fbt_conn[18];
static int fbt_learn;
static tos_bt_bond_t fbt_bonds[4];
static int fbt_nbonds;
static esp_err_t fbt_start(void) { return ESP_OK; }
static void fbt_stop(void) { fbt_scanning = false; fbt_conn[0] = 0; }
static esp_err_t fbt_scan(bool on) { fbt_scanning = on; return ESP_OK; }
static int fbt_devices(tos_bt_device_t* out, int max) {
    static const tos_bt_device_t DEV[] = {
        {"aa:bb:cc:00:00:01", "无线翻页器 R1", -52, true, true, false},
        {"aa:bb:cc:00:00:02", "客厅音箱", -71, true, false, false},
    };
    const int n = max < 2 ? max : 2;
    memcpy(out, DEV, sizeof(DEV[0]) * n);
    return n;
}
static esp_err_t fbt_connect(const char* addr) {
    snprintf(fbt_conn, sizeof(fbt_conn), "%s", addr);
    for (int i = 0; i < fbt_nbonds; i++)
        if (!strcmp(fbt_bonds[i].addr, addr)) return ESP_OK;
    snprintf(fbt_bonds[fbt_nbonds].addr, 18, "%s", addr);
    snprintf(fbt_bonds[fbt_nbonds].name, 32, "%s", !strcmp(addr, "aa:bb:cc:00:00:01") ? "无线翻页器 R1" : "客厅音箱");
    fbt_nbonds++;
    return ESP_OK;
}
static void fbt_disconnect(void) { fbt_conn[0] = 0; }
static int fbt_bonds_get(tos_bt_bond_t* out, int max) {
    const int n = fbt_nbonds < max ? fbt_nbonds : max;
    memcpy(out, fbt_bonds, sizeof(fbt_bonds[0]) * n);
    return n;
}
static esp_err_t fbt_forget(const char* addr) {
    for (int i = 0; i < fbt_nbonds; i++)
        if (!strcmp(fbt_bonds[i].addr, addr)) {
            memmove(&fbt_bonds[i], &fbt_bonds[i + 1], sizeof(fbt_bonds[0]) * (fbt_nbonds - i - 1));
            fbt_nbonds--;
            if (!strcmp(fbt_conn, addr)) fbt_conn[0] = 0;
            return ESP_OK;
        }
    return ESP_ERR_NOT_FOUND;
}
static void fbt_state(tos_bt_state_t* out) {
    out->running = true;
    out->scanning = fbt_scanning;
    out->connected = fbt_conn[0] != 0;
    snprintf(out->addr, sizeof(out->addr), "%s", fbt_conn);
    for (int i = 0; i < fbt_nbonds; i++)
        if (!strcmp(fbt_bonds[i].addr, fbt_conn)) snprintf(out->name, sizeof(out->name), "%s", fbt_bonds[i].name);
    out->learning = (int8_t)fbt_learn;
}
static esp_err_t fbt_learn_set(int dir) {
    if (dir && !fbt_conn[0]) return ESP_ERR_INVALID_STATE;
    fbt_learn = dir;
    return ESP_OK;
}
// 当遥控器：开始就在广播；测试替盒子“连上”；记下最后发的键。/ Acting as a remote: advertising once started; the test
// "connects" for the box; the last key sent is kept.
static bool frem_active, frem_ready;
static char frem_name[32], frem_last[16];
static int frem_keys, frem_ups;
static bool frem_held;   // press 按下还没 release / Pressed with press and not yet released
static esp_err_t frem_start(const char* name) { frem_active = true; snprintf(frem_name, sizeof(frem_name), "%s", name); return ESP_OK; }
static void frem_stop(void) { frem_active = frem_ready = false; }
static esp_err_t frem_key(const char* key, int action) {
    if (!frem_ready) return ESP_ERR_INVALID_STATE;
    if (action == TOS_BT_KEY_UP) {
        frem_ups++;
        frem_held = false;
        return ESP_OK;
    }
    snprintf(frem_last, sizeof(frem_last), "%s", key);
    frem_keys++;
    frem_held = action == TOS_BT_KEY_DOWN;
    return ESP_OK;
}
static int frem_pairs;
static void frem_state(tos_bt_remote_t* out) {
    out->active = frem_active;
    out->advertising = frem_active && !frem_ready;
    out->connected = out->ready = frem_ready;
    out->pair_left = frem_pairs ? 57 : 0;
}
// 配对过的设备：第一台有名字、连着时是它；第二台没给名字。/ Paired devices: the first has a name and is the connected
// one; the second gave no name.
static tos_bt_host_t frem_hosts[2] = {{"11:22:33:44:55:66", "客厅电视", false}, {"aa:bb:cc:00:11:22", "", false}};
static int frem_nhosts = 2;
static int frem_hosts_get(tos_bt_host_t* out, int max) {
    const int n = frem_nhosts < max ? frem_nhosts : max;
    for (int i = 0; i < n; i++) {
        out[i] = frem_hosts[i];
        out[i].connected = frem_ready && !strcmp(frem_hosts[i].addr, "11:22:33:44:55:66");
    }
    return n;
}
static esp_err_t frem_forget(const char* addr) {
    for (int i = 0; i < frem_nhosts; i++) {
        if (strcmp(frem_hosts[i].addr, addr)) continue;
        memmove(&frem_hosts[i], &frem_hosts[i + 1], sizeof(frem_hosts[0]) * (size_t)(frem_nhosts - i - 1));
        frem_nhosts--;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}
static esp_err_t frem_pair_new(void) { frem_pairs++; frem_ready = false; return ESP_OK; }

static const tos_bt_provider_t FAKE_BT = {
    .name = "fake", .caps = TOS_BT_CAP_BLE_CENTRAL | TOS_BT_CAP_HID_BLE | TOS_BT_CAP_HID_DEVICE, .start = fbt_start,
    .stop = fbt_stop,
    .scan = fbt_scan, .devices = fbt_devices, .connect = fbt_connect, .disconnect = fbt_disconnect,
    .bonds = fbt_bonds_get, .forget = fbt_forget, .state = fbt_state, .learn = fbt_learn_set,
    .remote_start = frem_start, .remote_stop = frem_stop, .remote_key = frem_key, .remote_state = frem_state,
    .remote_hosts = frem_hosts_get, .remote_forget = frem_forget, .remote_pair_new = frem_pair_new,
};

// 换成英文：桌面、设置、语言页、键盘（没有拼音和切换键）、装好的应用（名字和界面按 i18n/ 换）；最后换回中文。
// Switch to English: launcher, Settings, the Language page, the keyboard (no pinyin, no switch key) and an installed
// app (name and UI swapped through i18n/); back to Chinese at the end.
static void lang_checks(void) {
    tos_lang_set(TOS_LANG_EN);
    tos_js_refresh_apps();
    launcher();
    check("English: the dock says Settings", find_any("Settings") && !find_any("设置"));
    tap_text("Settings");
    check("English: the settings page is in English", find_any("Language") && !find_any("语言"));
    tap_find("Language");
    shot("lang_en_settings");
    check("English: the Language page lists every language", tos_ui_has_text("English") && tos_ui_has_text("中文") &&
                                                              tos_ui_has_text("日本語") && tos_ui_has_text("한국어"));
    const tos_js_app_t* todo = tos_js_find("library.todo");
    check("English: app names follow the system language", todo && !strcmp(todo->name, "To-do"));
    open_app("library.todo");
    shot("lang_en_todo");
    check("English: a translated app shows English", on("library.todo") && find_any("Delete completed") && !find_any("删除已完成"));
    tos_lang_set(TOS_LANG_JA);
    launcher();
    tap_text("設定");
    shot("lang_ja_settings");
    check("Japanese: the settings page is in Japanese", find_any("言語") && !find_any("语言"));
    // 韩文也要画得出来：内置字体换过一次只有简体中文的版本，韩文全缺。/ Korean must draw too: the built-in font was
    // once swapped for a Simplified-Chinese-only version that lacked Hangul entirely.
    tos_lang_set(TOS_LANG_KO);
    launcher();
    tap_text("설정");
    shot("lang_ko_settings");
    check("Korean: the settings page is in Korean", find_any("언어") && !find_any("语言"));
    tos_lang_set(TOS_LANG_ZH);
    tos_js_refresh_apps();
    launcher();
    check("back in Chinese", find_any("设置"));
}

static void go_bt_settings(void) {
    launcher();
    tap_text("设置");
    tap_find("蓝牙");
}

// 设置里的蓝牙：打开、搜索、连上、设翻页键、断开、忘记；100%、130%、200% 三档显示大小都排得下。登记了假提供者以后
// 就一直在，所以放在最后跑。/ Bluetooth in Settings: switch on, search, connect, set a page key, disconnect, forget;
// laid out at the 100%, 130% and 200% display sizes. The fake provider stays registered once added, so this runs last.
static void bt_settings_checks(const tos_js_app_t* catalog, int count) {
    tos_bt_register(&FAKE_BT);
    launcher();
    tap_text("设置");
    check("Settings lists Bluetooth when the board has it", find_any("蓝牙") && tos_ui_has_text("关闭"));
    tap_find("蓝牙");
    shot("bt_off");
    check("the Bluetooth page starts off", tos_ui_has_text("连蓝牙翻页器、遥控器、键盘或鼠标，用它翻页") && !tos_ui_has_text("搜索设备"));
    tap_text("使用蓝牙");
    check("switching on shows the paired list and search", tos_bt_enabled() && tos_ui_has_text("配对过的设备") &&
                                                           tos_ui_has_text("搜索设备"));
    check("devices paired through the remote feature are listed", tos_ui_has_text("被遥控的设备") &&
                                                                   find_any("客厅电视"));
    shot("bt_on_empty");
    tap_text("搜索设备");
    for (int i = 0; i < 3; i++) settle_net();
    check("searching lists remotes first and starts a scan", fbt_scanning && tos_ui_has_text("无线翻页器 R1") &&
                                                             tos_ui_has_text("遥控器 / 键盘 / 鼠标"));
    shot("bt_scan");
    tap_text("无线翻页器 R1");
    for (int i = 0; i < 3; i++) settle_net();
    check("a tap connects, stops the search and goes back", !fbt_scanning && !strcmp(fbt_conn, "aa:bb:cc:00:00:01") &&
                                                            tos_ui_has_text("已连接 无线翻页器 R1，翻页键可以翻页"));
    shot("bt_connected");
    tap_text("无线翻页器 R1");
    check("the device page offers page keys", tos_ui_has_text("设下一页键") && tos_ui_has_text("断开"));
    shot("bt_device");
    tap_text("设下一页键");
    check("learning waits for a press", fbt_learn == 1 && tos_ui_has_text("按一下遥控器上要用的那个键。"));
    shot("bt_learning");
    fbt_learn = 0;   // 遥控器按了一下 / The remote was pressed
    for (int i = 0; i < 80; i++) {
        usleep(15 * 1000);
        settle_net();
        if (tos_ui_has_text("“下一页”键设好了")) break;
    }
    check("a learned key is reported", tos_ui_has_text("“下一页”键设好了"));
    tap_text("断开");
    for (int i = 0; i < 80 && !tos_ui_has_text("连接"); i++) {
        usleep(15 * 1000);
        settle_net();
    }
    check("disconnecting offers to connect again", !fbt_conn[0] && tos_ui_has_text("已断开，不会再自动连它"));
    tap_text("忘记这台设备");
    check("forgetting asks first", tos_ui_has_text("忘记“无线翻页器 R1”？"));
    tap_text("忘记");
    check("forgetting returns to the list", fbt_nbonds == 0 && tos_ui_has_text("已忘记“无线翻页器 R1”"));
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    check("back from Bluetooth returns to Settings", tos_ui_has_text("宿主") && !tos_ui_has_text("配对过的设备"));

    // 三档大小：连着一台时的蓝牙页和设备页。/ Three sizes: the Bluetooth and device pages with one connected.
    fbt_connect("aa:bb:cc:00:00:01");
    static const int scales[] = {130, 200, 100};
    for (int k = 0; k < 3; k++) {
        tos_ui_set_scale(scales[k]);
        go_bt_settings();
        char what[160], name[64];
        snprintf(what, sizeof(what), "Bluetooth at %d%%: switch, paired device and search reachable", scales[k]);
        check(what, find_any("使用蓝牙") && find_any("无线翻页器 R1") && find_any("搜索设备"));
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        snprintf(name, sizeof(name), "bt_%d", scales[k]);
        shot(name);
        tap_find("无线翻页器 R1");
        snprintf(what, sizeof(what), "Bluetooth device at %d%%: page keys and forget reachable", scales[k]);
        check(what, find_any("设上一页键") && find_any("设下一页键") && find_any("忘记这台设备"));
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        snprintf(name, sizeof(name), "bt_device_%d", scales[k]);
        shot(name);
    }

    // 电视遥控应用：蓝牙关着时说明怎么开；开着就广播，连上后按键发出去；退出时系统停掉。/ The TV remote app:
    // explains how to switch Bluetooth on while it is off; once on it advertises, keys go out after the box connects,
    // and the system stops it on exit.
    tos_ui_set_scale(100);
    tos_bt_set_enabled(false);
    put_inbox("tools.tvremote-current.tpk");
    launcher();
    tap_text("知道了");
    shot("tvremote_icon");
    open_app("tools.tvremote");
    check("the TV remote asks for Bluetooth when it is off", tos_ui_has_text("蓝牙没开。到桌面的“设置 › 蓝牙”里打开“使用蓝牙”，再回来。"));
    shot("tvremote_off");
    tos_bt_set_enabled(true);
    for (int i = 0; i < 80 && !frem_active; i++) {
        usleep(15 * 1000);
        settle_net();
    }
    for (int i = 0; i < 4; i++) settle_net();
    int dx = 0, dy = 0, dw = 0, dh = 0;
    check("with Bluetooth on the TV remote advertises its name and shows the disc",
          frem_active && !strcmp(frem_name, "TreaderOS 遥控") && tos_ui_has_text("确定") &&
              tos_ui_canvas_rect(&dx, &dy, &dw, &dh) && dw == 620 && dh == 560);
    shot("tvremote_waiting");
    tap_xy(dx + 280, dy + 280);
    check("a key before anything connects says so", frem_keys == 0 && tos_ui_has_text("没发出去：还没连上"));
    check("with paired devices it waits for them", tos_ui_has_text("等配对过的设备连上来…"));
    frem_ready = true;
    for (int i = 0; i < 80 && !tos_ui_has_text("已连上“客厅电视”，可以按了"); i++) {
        usleep(15 * 1000);
        settle_net();
    }
    check("the TV remote names the connected device", tos_ui_has_text("已连上“客厅电视”，可以按了"));
    // 圆盘：按角度分四瓣，圆外的角落也算；靠近圆心是确定。点了只发键、不刷屏（刷屏会让连点排队变慢，还会让
    // 松开晚发、对方连发）。坐标按边长比例算。
    // The disc: four petals by angle, the corners outside the circle count too; near the middle is OK. A tap only
    // sends the key and draws nothing (a refresh would make quick taps queue and delay the release so the other side
    // repeats). Coordinates are shares of the side.
// 画布占满一行宽，圆盘（边长 = 画布高）居中。/ The canvas is a full row wide with the disc (side = canvas height)
// centred.
#define DISC(fx, fy) (dx + (dw - dh) / 2 + (int)((fx) * dh)), (dy + (int)((fy) * dh))
    tos_ui_canvas_rect(&dx, &dy, &dw, &dh);
    tap_xy(DISC(0.5, 0.07));
    check("the top of the disc is up", frem_keys == 1 && !strcmp(frem_last, "up"));
    // 发出去以后“没发出去”那行没了，圆盘上移。/ Once a key goes out the "not sent" line goes and the disc moves up.
    for (int i = 0; i < 4; i++) settle_net();
    tos_ui_canvas_rect(&dx, &dy, &dw, &dh);
    const int ups = frem_ups;
    s_last_commit.mode = TOS_REFRESH_NONE;
    tap_xy(DISC(0.96, 0.54));
    for (int i = 0; i < 30; i++) {
        usleep(10 * 1000);
        settle_net();
    }
    check("the right of the disc is right", !strcmp(frem_last, "right"));
    check("a tap draws nothing and leaves the release to the firmware",
          s_last_commit.mode == TOS_REFRESH_NONE && frem_ups == ups);
    tap_xy(DISC(0.01, 0.99));
    check("a corner outside the circle still counts", !strcmp(frem_last, "left") || !strcmp(frem_last, "down"));
    tap_xy(DISC(0.54, 0.95));
    check("the bottom of the disc is down", !strcmp(frem_last, "down"));
    tap_xy(DISC(0.05, 0.46));
    check("the left of the disc is left", !strcmp(frem_last, "left"));
    tap_xy(DISC(0.6, 0.4));
    check("keys go out to the box", frem_keys == 6 && !strcmp(frem_last, "ok") && s_last_commit.mode == TOS_REFRESH_NONE);
    // 右下角“长按确定”圆键：按住确定，约 1 秒后松开。/ "长按确定" in the bottom-right corner: OK held, released after
    // about a second.
    check("the round long OK key is drawn", tos_ui_has_text("长按") && tos_ui_has_text("确定"));
    {
        const int ups0 = frem_ups;
        tap_xy(dx + dw - 58, dy + dh - 58);
        check("long OK holds OK", !strcmp(frem_last, "ok") && frem_held && frem_ups == ups0);
        for (int i = 0; i < 60 && frem_held; i++) {
            usleep(25 * 1000);
            settle_net();
        }
        check("and lets go after about a second", !frem_held && frem_ups == ups0 + 1);
    }
#undef DISC
    shot("tvremote_ready");
    tap_text("数字键");
    tap_text("7");
    check("digits go out too", !strcmp(frem_last, "7") && find_any("0"));
    shot("tvremote_digits");
    // 设备页：列出配对过的设备，没名字的显示地址；配对新设备断开现在的、开始倒计时；点一台可以忘记。/ The devices
    // tab: paired devices listed, an unnamed one by its address; pairing a new device drops the current one and starts
    // the countdown; tapping one offers to forget it.
    tap_text("设备");
    check("the devices tab lists paired devices", find_any("客厅电视") && find_any("aa:bb:cc:00:11:22") &&
                                                  tos_ui_has_text("已连接") && find_any("配对新设备"));
    shot("tvremote_devices");
    tap_text("配对新设备");
    for (int i = 0; i < 4; i++) settle_net();
    check("pairing a new device drops the current one and counts down",
          frem_pairs == 1 && !frem_ready && tos_ui_has_text("等新设备来配对（还剩约 60 秒）。"));
    shot("tvremote_pairing");
    tap_text("aa:bb:cc:00:11:22");
    check("tapping a device asks before forgetting", tos_ui_has_text("忘记“aa:bb:cc:00:11:22”？"));
    tap_text("忘记");
    for (int i = 0; i < 4; i++) settle_net();
    check("forgetting removes it", frem_nhosts == 1 && !find_any("aa:bb:cc:00:11:22"));
    frem_pairs = 0;
    static const int rem_scales[] = {130, 200, 100};
    for (int k = 0; k < 3; k++) {
        tos_ui_set_scale(rem_scales[k]);
        open_app("tools.tvremote");
        for (int i = 0; i < 4; i++) settle_net();
        char what[96], name[48];
        snprintf(what, sizeof(what), "TV remote at %d%%: every key on one page", rem_scales[k]);
        check(what, find_any("电源") && tos_ui_has_text("确定") && find_any("音量 +") && find_any("播放") &&
                        tos_ui_pages() == 1);
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        snprintf(name, sizeof(name), "tvremote_%d", rem_scales[k]);
        shot(name);
    }
    launcher();
    check("leaving the app stops acting as a remote", !frem_active);
    // 没有 bluetooth 权限的应用碰不到。/ Apps without the bluetooth permission cannot reach it.
    {
        tos_js_app_t probe = {"demo.noremote", "no remote",
            "let m='';try{os.bt.remote.start('x')}catch(e){m=e.message}ui.render({title:'x',body:[{type:'text',text:'拦住：'+m}]});",
            256 * 1024, NULL};
        tos_js_set_catalog(&probe, 1);
        check("the probe starts", tos_js_start(&probe));
        pump();
        check("os.bt.remote needs the bluetooth permission", tos_ui_has_text("拦住：os.bt.remote needs the bluetooth permission") && !frem_active);
        tos_js_stop();
        tos_js_set_catalog(catalog, count);
    }
    tos_bt_set_enabled(false);
    tos_js_stop();
}

// 宣传片页面（TOS_PROMO=1）。/ Promo pages (TOS_PROMO=1).
#include "../promo/screens.inc"

int main(int argc, char** argv) {
    s_out = argc > 1 ? argv[1] : "build/render";
    mkdir("build", 0755);
    mkdir(s_out, 0755);
    system("rm -rf " ROOT);
    ttf_set_base_weight(500);
    ttf_font_init();
    // 设了 TOS_FONT 就换用这份完整字体（出网页截图用，内置字体缺字）。/ With TOS_FONT set, use that full font
    // (for website screenshots; the built-in one lacks glyphs).
    if (getenv("TOS_FONT")) ttf_font_open(getenv("TOS_FONT"));
    tos_ui_init(host_fb(), W, H);
    tos_ui_set_scale(100);
    // 预览模式：TOS_PREVIEW_READ 指向一本书时，用阅读页打开它，把前 TOS_PREVIEW_PAGES 页（默认 6）存成图片就退出。
    // 用来看宿主做出来的 EPUB 在设备上排得怎样。/ Preview mode: with TOS_PREVIEW_READ naming a book, open it in the
    // reader, save its first TOS_PREVIEW_PAGES pages (6 by default) as pictures and exit. For checking how a host-made
    // EPUB lays out on the device.
    if (getenv("TOS_PREVIEW_READ")) {
        const int pages = getenv("TOS_PREVIEW_PAGES") ? atoi(getenv("TOS_PREVIEW_PAGES")) : 6;
        if (tos_ui_read_open(getenv("TOS_PREVIEW_READ"), 0, 0, 40, NULL).mode == TOS_REFRESH_NONE) {
            printf("CHECK cannot open %s\n", getenv("TOS_PREVIEW_READ"));
            return 1;
        }
        for (int i = 0; i < pages; i++) {
            char name[32];
            snprintf(name, sizeof(name), "preview_%02d", i + 1);
            shot(name);
            tos_ui_turn(1);
        }
        return 0;
    }
    static tos_js_app_t builtin[1];
    builtin[0] = (tos_js_app_t){"os.launcher", "桌面", slurp("main/apps/launcher.js"), 1024 * 1024, NULL};
    tos_js_set_catalog(builtin, 1);
    tos_js_set_data_root(ROOT);
    tos_pkg_set_root(ROOT);
    tos_js_refresh_apps();
    frontlight_api_checks(builtin,1);
    handler_limit_checks(builtin, 1);
    ime_info_check(builtin, 1);
    bt_info_check(builtin, 1);
    if (getenv("TOS_SHOWCASE") && !strcmp(getenv("TOS_SHOWCASE"), "lang")) return showcase_lang();
    if (getenv("TOS_SHOWCASE")) return showcase();
    if (getenv("TOS_PROMO")) return promo_screens(builtin);
    if (getenv("TOS_DOUBAN_PREVIEW")) return douban_preview();

    // 空卡：桌面提示怎么装。/ Empty card: the launcher explains how to install.
    launcher();
    shot("launcher_empty");

    // 装示例应用和坏包。/ Install the samples and broken packages.
    const char* good[] = {"demo.counter-1.0.0.tpk", "library.todo-current.tpk", "demo.limits-1.0.0.tpk"};
    const char* bad[] = {"bad-noapp.tpk", "bad-id.tpk", "bad-path.tpk", "bad-runtime.tpk", "bad-notzip.tpk"};
    for (int i = 0; i < 3; i++) put_inbox(good[i]);
    for (int i = 0; i < 5; i++) put_inbox(bad[i]);
    launcher();
    shot("launcher_installed");
    check("three sample apps installed", tos_js_find("demo.counter") && tos_js_find("library.todo")
                                             && tos_js_find("demo.limits"));
    bool all_failed = true;
    for (int i = 0; i < 5; i++) {
        char p[256];
        snprintf(p, sizeof(p), "%s/.inbox/%s.failed", ROOT, bad[i]);
        all_failed &= exists(p);
    }
    check("broken packages refused and set aside as .failed", all_failed && !tos_js_find("demo.noapp")
                                                                 && !tos_js_find("demo.future"));
    check("installed packages removed from the inbox", !exists(ROOT "/.inbox/library.todo-current.tpk"));
    check("no file escaped its folder", !exists(ROOT "/demo.path/escape.js") && !exists(ROOT "/escape.js"));

    // 从卡上运行，数据存进 Apps/<id>/data。/ Run from the card; data goes to Apps/<id>/data.
    open_app("library.todo");
    check("to-do runs from the card", on("library.todo"));
    tap(3);   // 勾选第一条 / Check the first item
    shot("todo_from_card");
    check("to-do data stored in Apps/library.todo/data", exists(ROOT "/library.todo/data/store.json"));

    // 键盘：点输入框打开；有拼音词库就打“nihao”选第一个候选，再空格上屏“shu”，确定后应用收到文字；没有词库是英文键盘。
    // Keyboard: tapping the input opens it; with the pinyin lexicon type "nihao", pick the first candidate, commit "shu"
    // with space, and Go hands the text to the app; without the lexicon it is the English keyboard.
    tap(1);
    check("tapping the input opens the keyboard", tos_ui_kbd_active());
    shot("kbd_open");
    const bool ime = pinyin_ime_ready();
    if (ime) {
        type_keys("nihao");
        shot("kbd_pinyin");
        type_keys("\x01");
        type_keys("shu ");
        printf("      keyboard text: %s\n", tos_ui_kbd_text());
        check("pinyin candidates go into the field", !strcmp(tos_ui_kbd_text(), "你好书"));
    } else {
        printf("      no lexicon at /sdcard/ime/pinyin-v1.bin: English keyboard only\n");
        type_keys("abc");
        check("English keys go into the field", !strcmp(tos_ui_kbd_text(), "abc"));
    }
    shot("kbd_typed");
    type_keys("\n");
    check("Go closes the keyboard", !tos_ui_kbd_active());
    check("onSubmit adds the typed item", file_has(ROOT "/library.todo/data/store.json", ime ? "你好书" : "abc"));
    check("the lexicon is freed with the keyboard", !pinyin_ime_ready());
    if (ime) {
        // 学习：同一个拼音连着两次选第三个候选，第三次它就排到第一；学习记录写在卡上 TreaderOS/ime-user.bin。
        // Learning: picking the third candidate for the same pinyin twice puts it first the third time; the learned
        // words are written to TreaderOS/ime-user.bin on the card.
        remove("/sdcard/TreaderOS/ime-user.bin");
        char picked[64] = "";
        for (int round = 0; round < 2; round++) {
            tos_ui_kbd_open("学习", "", "", true);
            type_keys("shu");
            // 第一次选第三个；第二次按文字找回同一个字（学过一次它已经往前挪了）。/ First pick the third; the second
            // time find the same word by text (one pick already moved it up).
            int at = 2;
            for (int i = 0; round && i < 4; i++)
                if (tos_ui_kbd_cand(i) && !strcmp(tos_ui_kbd_cand(i), picked)) at = i;
            const char key[2] = {(char)(at + 1), 0};
            type_keys(key);
            snprintf(picked, sizeof(picked), "%s", tos_ui_kbd_text());
            tos_ui_kbd_cancel();
        }
        printf("      learned: shu -> %s\n", picked);
        check("the learned words are saved on the card", exists("/sdcard/TreaderOS/ime-user.bin"));
        tos_ui_kbd_open("学习", "", "", true);
        type_keys("shu");
        type_keys("\x01");
        check("a word picked twice comes first", picked[0] && !strcmp(tos_ui_kbd_text(), picked));
        tos_ui_kbd_cancel();
        // 删掉学习记录：照常打字，从空表开始。/ Deleting the learned words: typing works as usual, starting empty.
        remove("/sdcard/TreaderOS/ime-user.bin");
        tos_ui_kbd_open("学习", "", "", true);
        type_keys("shu");
        type_keys("\x01");
        check("typing works after the learned words are deleted", tos_ui_kbd_text()[0] && strcmp(tos_ui_kbd_text(), picked));
        tos_ui_kbd_cancel();
    }
    shot("todo_after_kbd");
    tap(1);
    type_keys("xy");
    tos_ui_kbd_cancel();
    check("cancel closes without adding", !tos_ui_kbd_active()
                                              && !file_has(ROOT "/library.todo/data/store.json", "xy\""));

    // 升级：保留上一版，进入试用期。/ Upgrade: previous kept, trial begins.
    char before[24], after[24];
    current_of("library.todo", before, sizeof(before));
    put_inbox("library.todo-1.1.0.tpk");
    launcher();
    current_of("library.todo", after, sizeof(after));
    check("upgrade switches current and keeps previous", strcmp(before, after) && exists(ROOT "/library.todo/code/previous"));
    check("upgrade starts a trial", exists(ROOT "/library.todo/code/trial"));
    check("upgrade keeps the app data", exists(ROOT "/library.todo/data/store.json"));
    open_app("library.todo");
    tap(1);   // 新增：正常退出算通过试用 / Add; leaving normally passes the trial
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    check("leaving normally ends the trial", !exists(ROOT "/library.todo/code/trial"));

    // 新版本试用期内两次崩溃：自动退回。/ A new version crashing twice on trial rolls back.
    put_inbox("crashy-1.tpk");
    launcher();
    char v1[24], v2[24], now[24];
    current_of("demo.crashy", v1, sizeof(v1));
    put_inbox("crashy-2.tpk");
    launcher();
    current_of("demo.crashy", v2, sizeof(v2));
    open_app("demo.crashy");
    check("crash 1 returns to the launcher", on("os.launcher"));
    open_app("demo.crashy");
    current_of("demo.crashy", now, sizeof(now));
    check("crash 2 rolls back to the previous version", !strcmp(now, v1) && strcmp(v1, v2));
    launcher();
    shot("launcher_rolled_back");
    open_app("demo.crashy");
    check("the rolled-back version runs", on("demo.crashy"));

    // 限制。/ Limits.
    open_app("demo.limits");
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    tap(1);
    clock_gettime(CLOCK_MONOTONIC, &b);
    const double secs = (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
    check("endless loop ends the app within 3 s", on("os.launcher") && secs < 3.0);
    open_app("demo.limits");
    tap(2);
    check("memory exhaustion ends only the app", on("os.launcher"));
    open_app("demo.limits");
    tap(3);
    check("an uncaught error ends only the app", on("os.launcher"));

    // 管理页：点卸载先弹确认框，取消不卸，确定才卸。/ Manage page: uninstall asks first; cancel keeps the app,
    // confirm removes it.
    launcher();
    press_check("应用", "press_dock");   // 底栏按钮 / A dock button
    tap_text("应用");   // 底栏中间：应用管理 / The dock's middle button: app management
    tap_text("Test");   // demo.crashy 那一行 / The demo.crashy row
    shot("launcher_confirm");
    press_check("删除数据", "press_dialog");   // 对话框里的描边按钮 / An outlined dialog button
    int ids[3], found = 0, x, y;
    for (int id = 1; id < 60 && found < 3; id++)
        if (tos_ui_find(id, 0, &x, &y)) ids[found++] = id;
    check("dialog is modal with three buttons", found == 3);
    const int before_n = tos_js_find("demo.crashy") ? 1 : 0;
    tap_text("取消");
    check("cancel keeps the app", (tos_js_find("demo.crashy") ? 1 : 0) == before_n && before_n == 1);
    tap_text("Test");
    tap_text("卸载");
    check("uninstall keeps the data folder", !tos_js_find("demo.crashy") && exists(ROOT "/demo.crashy") &&
                                                 !exists(ROOT "/demo.crashy/code"));
    // 连数据一起删：先问一次，再确认才删掉整个文件夹。/ Deleting with the data: asked once more, then the whole folder
    // goes.
    mkdir(ROOT "/demo.limits/data", 0755);
    FILE* lf = fopen(ROOT "/demo.limits/data/note.txt", "w");
    if (lf) fclose(lf);
    tos_js_refresh_apps();
    tap_text("限制测试");
    tap_text("删除数据");
    shot("launcher_confirm_wipe");
    check("deleting data asks again", tos_js_find("demo.limits") && exists(ROOT "/demo.limits/data/note.txt"));
    tap_text("删除");
    check("delete with data removes the whole folder", !tos_js_find("demo.limits") && !exists(ROOT "/demo.limits"));

    // 宿主页：离线时也能打开；remote.call 离线没有缓存就报错，应用不会崩。/ Host page opens offline; remote.call
    // offline without a cache rejects and the app does not crash.
    launcher();
    tap_text("设置");
    shot("launcher_settings");
    check("settings page opens", on("os.launcher"));
    // 设置是一整页滚动：照 mossread 的五组同页。/ Settings is one scrolling page with mossread's five groups.
    check("settings page is one scroll page",
          tos_ui_scrollable() && tos_ui_has_text("连接与时间") && tos_ui_has_text("升级和恢复"));
    press_check("锁屏壁纸", "press_row");   // 设置行 / A settings row
    shot("launcher_settings_display");
    // 系统对比度：进子页选“高对比”马上生效并存进设置，再选“标准”回来。/ System contrast: picking "高对比" in the
    // sub-page applies at once and is saved; "标准" goes back.
    tap_find("系统对比度");
    shot("launcher_settings_contrast");
    tap_text("高对比");
    {
        tos_net_status_t ns;
        tos_net_status(&ns);
        check("contrast applies and is saved", tos_ui_text_depth() == 4 && ttf_base_weight() == 800 && ns.text_depth == 4);
    }
    tap_text("标准");
    check("contrast back to standard", tos_ui_text_depth() == 1 && ttf_base_weight() == 500);
    tap_xy(40, 50);   // 返回 / Back
    // 正文字号已经没有单独入口（并入系统字号），API 还给老应用留着。/ Body size has no UI entry any more (folded
    // into the display size); the API stays for older apps.
    check("body size API still defaults to standard", tos_ui_body_size() == TOS_BODY_SIZE_DEFAULT);
    // 系统字体页：选内置存成 "builtin"，再点“自动”清回没选过。/ The font page: picking built-in saves "builtin";
    // Automatic clears it back to never picked.
    tap_find("系统字体");
    {
        int fx, fy;
        check("font page opens", tos_ui_find_text("自动（fonts 里排第一的）", &fx, &fy));
    }
    shot("launcher_settings_font");
    {
        tos_net_status_t ns;
        tap_text("内置（源样圆体）");
        tos_net_status(&ns);
        check("picking the built-in font saves builtin", !strcmp(ns.font, "builtin"));
        tap_text("自动（fonts 里排第一的）");
        tos_net_status(&ns);
        check("Automatic goes back to never picked", ns.font[0] == 0);
    }
    // 系统字号：11 格 100%–200%，选 130% 马上生效并存进设置，再选 100% 回来。/ Display size: the 11 cells from 100%
    // to 200%; 130% applies at once and is saved, 100% goes back.
    tap_find("系统字号");
    shot("launcher_settings_scale");
    tap_text("130%");
    {
        tos_net_status_t ns;
        tos_net_status(&ns);
        check("display size changes to 130%", tos_ui_scale() == 130 && ns.scale == 130);
    }
    shot("launcher_settings_large");
    tap_text("100%");
    check("display size back to 100%", tos_ui_scale() == 100);
    tap_xy(40, 50);   // 返回 / Back
    tap_xy(40, 50);   // 返回 / Back
    {
        int hx, hy;
        check("still on the settings page after display size", tos_ui_find_text("宿主", &hx, &hy));
    }

    // 宿主：填地址（英文键盘，自动补 http://）。/ Host: the address (English keyboard, http:// added).
    tap_find("宿主");
    shot("launcher_settings_host");
    tap_text("宿主地址");
    check("host address opens the keyboard", tos_ui_kbd_active() && !pinyin_ime_ready());
    type_keys("nas");
    shot("launcher_host_typing");   // 官网部署教程用 / For the deployment guide on the site
    type_keys("\n");
    {
        tos_net_status_t st;
        tos_net_status(&st);
        check("host address saved with http://", !strcmp(st.host, "http://nas"));
    }
    shot("launcher_host_saved");   // 填好地址后出现“配对” / "配对" appears once the address is set
    tap_xy(40, 50);
    // 睡眠与锁屏：自动锁屏选 5 分钟、锁屏时选关机，都存进设置。/ Sleep and lock: 5 minutes and power off, both saved.
    tap_find("睡眠与锁屏");
    tap_find("5 分钟");
    tap_find("深睡");
    {
        tos_net_status_t st;
        tos_net_status(&st);
        check("auto-lock minutes and deep sleep are saved", st.lock_idle == 5 && st.lock_mode == 2);
        tap_find("关机");
        tos_net_status(&st);
        check("power off is saved", st.lock_mode == 1);
        shot("launcher_settings_sleep");
        tap_find("浅睡");
        tap_find("2 分钟");
        tos_net_status(&st);
        check("light sleep and 2 minutes come back", st.lock_idle == 2 && st.lock_mode == 0);
    }
    tap_xy(40, 50);
    shot("launcher_settings_home_after");
    tap_find("关于 TreaderOS");
    shot("launcher_settings_about");
    check("the pinyin lexicon reads as built in", tos_ui_has_text("内置"));
    // 应用页底栏：没配对宿主时“从宿主同步应用”是灰的。/ The apps page dock: "从宿主同步应用" is gray before pairing.
    launcher();
    tap_text("应用");
    shot("launcher_manage");
    {
        int sx, sy;
        check("the apps page offers sync from the host", tos_ui_find_text("从宿主同步应用", &sx, &sy));
    }
    launcher();
    tap_text("设置");
    tap_find("关于 TreaderOS");
    // 检查更新：没联网给出原因；已是最新；有新版时列出比当前新的两段更新记录和刷机网页二维码。/ Update check: a
    // reason when offline; up to date; with a newer build, the two newer changelog sections and the flashing QR code.
    tos_js_set_info("0.0.10", "");
    tap_text("版本");
    shot("launcher_update");
    press_check("检查并更新", "press_primary");   // 黑底按钮铺白点 / A black button gets white dots
    check("the update page offers a check", find_any("检查并更新"));
    tap_text("检查并更新");
    settle_net();
    check("the update page stays after an offline check", find_any("检查并更新"));
    shot("launcher_update_latest");
    check("the flashing page is offered as a QR code", tos_ui_has_text("ismoss.github.io/mossopen/#flash"));
    g_net_answer = NULL;
    tos_js_event((tos_event_t){TOS_H_BACK, 0});
    pump();
    while (tos_ui_page() > 0) tos_ui_turn(-1);
    launcher();
    tap_text("Wi-Fi");   // 底栏左边：Wi-Fi / The dock's left button: Wi-Fi
    shot("launcher_wifi");
    settle_net();   // 进页自动扫描一次并缓存 / Entering scans once and caches
    shot("launcher_wifi_scan");
    tap_text("Cafe");
    tos_wifi_known_t k[4];
    check("an open network saves without a password", tos_net_wifi_known(k, 4) == 1 && !strcmp(k[0].ssid, "Cafe"));
    tap_text("Home-5G");
    settle_net();
    check("a secured network asks for the password", tos_ui_kbd_active());
    type_keys("abc");
    int kx, ky;
    // 大写和第二页符号：ABC 切大写，123 → #+= 打 %。/ Upper case and the second symbol page: ABC for capitals, 123 → #+=
    // for %.
    if (tos_ui_kbd_key(256, &kx, &ky)) {   // 左下功能键 / The bottom-left function key
        tos_ui_press(kx, ky);
        tos_present_t o;
        tos_ui_release(true, &o);
    }
    type_keys("d");
    printf("      password typed: %s\n", tos_ui_kbd_text());
    check("caps types upper case", !strcmp(tos_ui_kbd_text(), "abcD"));
    type_keys("\n");
    settle_net();
    check("the secured network is saved first", tos_net_wifi_known(k, 4) == 2 && !strcmp(k[0].ssid, "Home-5G"));
    shot("launcher_wifi_saved");
    // 点保存的第二个网络：选“优先使用”，它排到最前。/ Tap the second saved network and choose "优先使用": it moves to
    // the front.
    tap_text("Cafe");
    shot("launcher_wifi_pick");
    check("a saved network offers prefer and forget", find_any("优先使用") && find_any("忘记"));
    tap_text("优先使用");
    check("preferring moves it to the front", tos_net_wifi_known(k, 4) == 2 && !strcmp(k[0].ssid, "Cafe"));
    shot("launcher_wifi_preferred");
    tap_text("Cafe");   // 已经最先：只剩取消和忘记 / Already first: only cancel and forget
    check("the first network has no prefer button", !find_any("优先使用") && find_any("忘记"));
    tap_text("取消");
    put_inbox("demo.hello-1.0.0.tpk");
    launcher();
    open_app("demo.hello");
    tos_js_tick();
    pump();
    shot("hello_offline");
    check("remote.call offline keeps the app running", on("demo.hello"));

    // 番茄书库：书架打开，离线搜索给出能看懂的错误、应用不崩。/ Tomato: the shelf opens and an offline search
    // gives a readable error without crashing the app.
    put_inbox("tomato.books-current.tpk");
    launcher();
    {
        // 书架上两本下好的书，后读的那本出现在“继续阅读”。/ Two downloaded books on the shelf; the one read later
        // shows under Continue.
        mkdir(ROOT "/tomato.books/data", 0755);
        FILE* f = fopen(ROOT "/tomato.books/data/store.json", "w");
        fputs("{\"books\":[{\"bookId\":\"1\",\"title\":\"先读的书\",\"author\":\"甲\",\"file\":\"先读的书.txt\",\"chapters\":3,"
              "\"remote\":3,\"pos\":{\"chapter\":0,\"offset\":0,\"pct\":10,\"t\":1000}},{\"bookId\":\"2\",\"title\":\"后读的书\","
              "\"author\":\"乙\",\"file\":\"后读的书.txt\",\"chapters\":3,\"remote\":3,\"pos\":{\"chapter\":1,\"offset\":0,\"pct\":42,"
              "\"t\":2000}},{\"bookId\":\"3\",\"title\":\"有新章的书\",\"author\":\"丙\",\"file\":\"有新章的书.txt\","
              "\"chapters\":5,\"remote\":5,\"seen\":3,\"pos\":{\"chapter\":0,\"offset\":0,\"pct\":20,\"t\":500}}]}", f);
        fclose(f);
    }
    open_app("tomato.books");
    check("tomato shelf opens", on("tomato.books"));
    check("the shelf shows the latest book under Continue", tos_ui_has_text("继续阅读") && tos_ui_has_text("42%") && find_any("后读的书"));
    // 新章下好了、还没打开：徽章照样是“+2 章”，不是 20%；没记过的老书照常显示百分比。/ New chapters downloaded
    // but not opened: the badge stays "+2 章", not 20%; older books with no record show their percentage as before.
    check("downloaded but unopened new chapters keep the update badge", tos_ui_has_text("+2 章") && !tos_ui_has_text("20%") &&
                                                                             tos_ui_has_text("10%"));
    shot("tomato_shelf");
    {
        static const char* const want[] = {"书城", "搜索", "检查更新", "列表", "管理书架"};
        at_scales("tomato_shelf", want, 5);
    }
    tap_text("搜索");
    check("tomato search asks with the keyboard", tos_ui_kbd_active());
    tos_ui_kbd_cancel();
    tos_js_event((tos_event_t){TOS_H_KBD_CANCEL, 0});
    pump();
    check("cancelling the search keeps the shelf", on("tomato.books") && !tos_ui_kbd_active());
    tap_text("检查更新");
    settle_net();
    shot("tomato_offline");
    check("an offline update check keeps the app running", on("tomato.books"));
    // 书城离线：给出错误和“重新打开书城”，返回回到书架。/ The store offline: an error and a retry button; back
    // returns to the shelf.
    tap_text("书城");
    settle_net();
    shot("tomato_store_offline");
    {
        int x, y;
        check("an offline store offers a retry", on("tomato.books") && tos_ui_find_text("重新打开书城", &x, &y));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from the store returns to the shelf", tos_ui_find_text("检查更新", &x, &y));
    }

    // 阅读页：三章的 TXT，翻页跨章、往回翻到上一章末页、工具条、目录跳章、字号、退出。
    // The reading page: a three-chapter TXT; turning across chapters, back to the previous chapter's end, the toolbar,
    // jumping from the contents, the font size and leaving.
    {
        const char* txt = "/tmp/tos-read-test.txt";
        FILE* f = fopen(txt, "w");
        for (int ch = 1; ch <= 3; ch++) {
            fprintf(f, "第%d章 测试章节\n", ch);
            for (int i = 1; i <= 120; i++) fprintf(f, "这是第%d章的第%d段，用来测试分页、翻页和跨章。\n", ch, i);
        }
        fclose(f);
        const tos_present_t p = tos_ui_read_open(txt, 0, 0, 40, NULL);
        check("reader opens a TXT", p.mode == TOS_REFRESH_GC16 && tos_ui_read_active());
        shot("reader_page");
        check("book prefetch matches a page drawn on the spot", prefetch_matches());
        tos_ui_turn(-1);
        check("back on the first page after the prefetch check", tos_ui_read_position().offset == 0);
        int turns = 0;
        while (tos_ui_read_position().chapter == 0 && turns < 300) {
            tos_ui_turn(1);
            turns++;
        }
        printf("      chapter 1 took %d turns\n", turns);
        check("turning forward reaches chapter 2", tos_ui_read_position().chapter == 1 && turns > 3);
        check("progress is reported while reading", tos_ui_read_take_report() || tos_ui_read_position().pct > 0);
        tos_ui_turn(-1);
        const tos_read_pos_t back = tos_ui_read_position();
        check("turning back opens the previous chapter's last page", back.chapter == 0 && back.offset > 0);
        shot("reader_back");
        tap_xy(W / 2, H / 2);
        shot("reader_bar");
        tap_xy(104, 1152);   // 目录 / Contents
        shot("reader_toc");
        tap_xy(200, 317);    // 第三行：第 3 章 / Third row: chapter 3
        check("contents jump to chapter 3", tos_ui_read_position().chapter == 2 && tos_ui_read_position().offset == 0);
        tap_xy(W / 2, H / 2);
        tap_xy(420, 1152);   // A+ / Size +
        check("font size grows", tos_ui_read_position().px == 44);
        shot("reader_bigger");
        // 排版（照 Treader）：行距选“宽松”马上重排并存进卡上；“完成”回到工具条；“上一章”跳回第 2 章。
        // Typesetting (after Treader): "宽松" line spacing re-paginates at once and is saved on the card; "完成" goes
        // back to the toolbar; "上一章" jumps back to chapter 2.
        tap_xy(578, 1152);   // 排版 / Layout
        shot("reader_typeset");
        tap_xy(579, 598);    // 行距：宽松 / Line spacing: loose
        check("typesetting is saved", file_has("/sdcard/TreaderOS/reader.cfg", "2 1 1 1 0 0"));
        shot("reader_typeset_loose");
        tap_xy(582, 522);    // 完成 / Done
        tap_xy(97, 1056);    // 上一章 / Previous chapter
        check("previous chapter jumps back", tos_ui_read_position().chapter == 1 && tos_ui_read_position().offset == 0);
        shot("reader_prev_chapter");
        remove("/sdcard/TreaderOS/reader.cfg");
        tap_xy(40, 50);      // 工具条还开着：左上返回 / Toolbar still open: back at the top left
        check("back leaves the reader", !tos_ui_read_active());
        // 目录跳转（照 Treader）：40 章的书目录有好几页，右上角“最后一章”翻到最后一页，再点“第一章”回第一页。
        // TOC jump (as Treader): a 40-chapter book has several TOC pages; "最后一章" at the top right turns to the last
        // page and "第一章" goes back to page one.
        {
            const char* many = "/tmp/tos-read-many.txt";
            FILE* m = fopen(many, "w");
            for (int ch = 1; ch <= 40; ch++) fprintf(m, "第%d章 目录测试\n这是第%d章。\n", ch, ch);
            fclose(m);
            tos_ui_read_open(many, 0, 0, 40, NULL);
            tap_xy(W / 2, H / 2);
            tap_xy(104, 1152);   // 目录 / Contents
            tap_xy(W - 90, 58);  // 最后一章 / Last chapter
            shot("reader_toc_last");
            tap_xy(200, 141);    // 这一页第一行 / First row on this page
            const int last_page_first = (int)tos_ui_read_position().chapter;
            check("TOC jumps to its last page", last_page_first > 0 && last_page_first < 40);
            tap_xy(W / 2, H / 2);
            tap_xy(104, 1152);
            tap_xy(W - 90, 58);  // 第一章 / First chapter
            tap_xy(200, 141);
            check("TOC jumps back to its first page", tos_ui_read_position().chapter == 0);
            tap_xy(W / 2, H / 2);
            tap_xy(40, 50);
        }
        // 只有一章（像 Joplin 笔记、48 KB 以内没有章节的 TXT；更大的按 48 KB 分段、走按章跳）：点进度条中间跳到正文一半
        // 左右，点左端回开头。/ A single chapter (a Joplin note, a TXT under 48 KB without chapters; larger ones are cut
        // into 48 KB parts and jump by part): a tap mid-track jumps to about halfway, the left end back to the start.
        {
            const char* one = "/tmp/tos-read-one.txt";
            FILE* o = fopen(one, "w");
            for (int i = 1; i <= 300; i++) fprintf(o, "没有章节的长笔记，第%d段，用来测试进度条在一章里按比例跳。\n", i);
            fclose(o);
            tos_ui_read_open(one, 0, 0, 40, NULL);
            tap_xy(W / 2, H / 2);
            tap_xy(342, 1056);   // 进度条正中 / Middle of the track
            const tos_read_pos_t mid = tos_ui_read_position();
            printf("      single chapter: tap mid-track -> offset %d, %d%%\n", mid.offset, mid.pct);
            check("a single chapter jumps to the middle from the track", mid.chapter == 0 && mid.pct >= 45 && mid.pct <= 55);
            shot("reader_single_jump");
            tap_xy(182, 1056);   // 进度条左端 / Left end of the track
            check("the left end of the track goes back to the start", tos_ui_read_position().offset == 0);
            tap_xy(40, 50);
            remove(one);
        }
        const tos_present_t bad = tos_ui_read_open("/tmp/no-such-book.txt", 0, 0, 40, NULL);
        check("a missing book fails with a reason", bad.mode == TOS_REFRESH_NONE && tos_ui_read_error()[0]);
        remove(txt);
    }

    // 大 TXT（超过 1 MB）第一次从头打开：先只开开头一段，目录在后台扫，“目录”变灰；扫完换上真目录、存到卡上，翻过开头
    // 那段位置接得上；再打开同一本直接用卡上的目录；删书时目录跟着删。/ A big TXT (over 1 MB) opened from the start for
    // the first time opens just its opening stretch while the index scans in the background, with "目录" grayed; the
    // real index then swaps in and is stored on the card, turning past the stretch keeps the place; reopening uses the
    // stored index; deleting the book removes it.
    {
        const char* big = "/sdcard/books/大书测试.txt";
        mkdir("/sdcard", 0755);
        mkdir("/sdcard/books", 0755);
        FILE* f = fopen(big, "wb");
        for (int c = 1; c <= 120 && f; c++) {
            fprintf(f, "第%d章 测试\n", c);
            for (int p = 0; p < 130; p++) fprintf(f, "这是第%d章的第%d段，用来把书撑到一兆多，看后台扫目录。\n", c, p);
        }
        if (f) fclose(f);
        char idx[160];
        {
            uint64_t h = 1469598103934665603ull;
            for (const char* q = big; *q; q++) h = (h ^ (uint8_t)*q) * 1099511628211ull;
            snprintf(idx, sizeof(idx), "/sdcard/TreaderOS/txtidx/%016llx.idx", (unsigned long long)h);
        }
        remove(idx);
        book_test_hold_index(true);
        tos_ui_read_open(big, 0, 0, 40, NULL);
        check("a big TXT opens before its index is ready", tos_ui_read_active() && book_index_pending() && book_chapter_count() == 1);
        tap_xy(W / 2, H / 2);
        shot("read_big_scanning");
        tap_xy(W / 2, H / 2);
        // 翻过开头那段：等目录、换上，接着翻。/ Turn past the opening stretch: wait for the index, swap, go on.
        for (int i = 0; i < 1000 && book_index_pending(); i++) tos_ui_turn(1);
        book_test_hold_index(false);
        check("turning past the stretch swaps in the real index", !book_index_pending() && book_chapter_count() == 120);
        const tos_read_pos_t at = tos_ui_read_position();
        check("the place carries over to the real chapters", at.chapter >= 3 && at.chapter <= 6);
        check("the index is stored on the card", access(idx, F_OK) == 0);
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        tos_ui_read_open(big, 40, 0, 40, NULL);
        check("reopening uses the stored index", tos_ui_read_active() && !book_index_pending() && book_chapter_count() == 120 &&
                                                  tos_ui_read_position().chapter == 40);
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        tos_ui_read_index_forget(big);
        check("deleting the book removes its index", access(idx, F_OK) != 0);
        remove(big);
    }

    // 看漫画：CBZ 一屏一张，按名字自然顺序（1、2、10），翻到最后一页再往后不动，工具条显示页码。
    // Comics: one CBZ image per screen in natural name order (1, 2, 10); turning past the last page does nothing; the
    // toolbar shows the page number.
    {
        const tos_present_t p = tos_ui_read_open("build/tpk-test/comic-test.cbz", 0, 0, 40, NULL);
        check("a CBZ opens in the reader", p.mode == TOS_REFRESH_GC16 && tos_ui_read_active());
        shot("comic_page1");
        check("comic prefetch matches a page drawn on the spot", prefetch_matches());
        tos_ui_turn(1);
        check("comic turns to page 3", tos_ui_read_position().offset == 2 && tos_ui_read_position().pct == 100);
        check("no turning past the last page", tos_ui_turn(1).mode == TOS_REFRESH_NONE);
        shot("comic_page3");
        tap_xy(W / 2, H / 2);
        shot("comic_bar");
        tap_xy(40, 50);
        check("back leaves the comic", !tos_ui_read_active());
    }

    // 番茄书库里点书：用 ui.read 打开，翻几页退出，阅读位置存回应用数据。/ Tapping a book in Tomato: ui.read opens it;
    // after a few turns and leaving, the position is back in the app's data.
    {
        mkdir("/sdcard", 0755);
        mkdir("/sdcard/books", 0755);
        FILE* f = fopen("/sdcard/books/番茄测试.txt", "w");
        for (int ch = 1; ch <= 2; ch++) {
            fprintf(f, "第%d章 开头\n", ch);
            for (int i = 1; i <= 80; i++) fprintf(f, "番茄测试第%d章第%d段。\n", ch, i);
        }
        fclose(f);
        mkdir(ROOT "/tomato.books/data", 0755);
        f = fopen(ROOT "/tomato.books/data/store.json", "w");
        fputs("{\"books\":[{\"bookId\":\"42\",\"title\":\"番茄测试\",\"author\":\"某人\",\"file\":\"番茄测试.txt\","
              "\"chapters\":2,\"remote\":2,\"seen\":2}]}", f);
        fclose(f);
        open_app("tomato.books");
        shot("tomato_shelf_book");
        tap_text("番茄测试");
        check("tapping a downloaded book opens the reader", tos_ui_read_active());
        for (int i = 0; i < 6; i++) tos_ui_turn(1);
        if (tos_ui_read_take_report()) {
            tos_js_event((tos_event_t){TOS_H_READ_PROGRESS, 0});
            pump();
        }
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("leaving the reader returns to the shelf", !tos_ui_read_active() && on("tomato.books"));
        check("the reading position is saved", file_has(ROOT "/tomato.books/data/store.json", "\"pos\""));
        shot("tomato_after_read");
        remove("/sdcard/books/番茄测试.txt");
    }

    // WEBTOON：我的漫画打开，发现离线时给出能看懂的错误、应用不崩；卡上已有的话能列出来。/ WEBTOON: my comics
    // opens, discovery offline gives a readable error without crashing, and episodes on the card are listed.
    {
        mkdir("/sdcard/comics", 0755);
        mkdir("/sdcard/comics/测试漫画", 0755);
        FILE* in = fopen("build/tpk-test/comic-test.cbz", "rb");
        FILE* out = fopen("/sdcard/comics/测试漫画/第0001话 开始.cbz", "wb");
        char buf[4096];
        size_t n;
        while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
        if (in) fclose(in);
        if (out) fclose(out);
        put_inbox("webtoon.comics-current.tpk");
        launcher();
        open_app("webtoon.comics");
        check("webtoon opens", on("webtoon.comics"));
        {
            static const char* const want[] = {"发现", "搜索", "检查更新", "列表", "测试漫画"};
            at_scales("webtoon_mine", want, 5);
        }
        shot("webtoon_mine");
        tap_text("测试漫画");
        shot("webtoon_series");
        tap_text("第0001话 开始");
        check("an episode on the card opens in the reader", tos_ui_read_active());
        tos_ui_turn(1);
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("the comic page reached is saved", file_has(ROOT "/webtoon.comics/data/store.json", "#done") ||
                                                    file_has(ROOT "/webtoon.comics/data/store.json", "\"read\""));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("发现");
        settle_net();
        shot("webtoon_store_offline");
        check("discovery offline keeps the app running", on("webtoon.comics"));
        remove("/sdcard/comics/测试漫画/第0001话 开始.cbz");
        rmdir("/sdcard/comics/测试漫画");
    }

    // 二维码积木单独画一张。/ The QR block drawn on its own.
    {
        tos_tree_t* t = tos_tree_new();
        tos_node_t* pg = tos_add(t, NULL, TOS_PAGE, "二维码");
        tos_node_t* q = tos_add(t, pg, TOS_QR, NULL);
        q->value = tos_str(t, "https://weread.qq.com/web/confirm?uid=abcdef0123456789");
        q->num = 400;
        tos_ui_commit(t, TOS_COMMIT_NAV);
        shot("qr_block");
    }

    // 晋江文学：书架、书城三组、榜单网格、书的详情、搜索、扫码登录页；离线时搜索和书城给出能看懂的错误。/ JJWXC: the
    // shelf, the store's three groups, a list grid, book details, search and the QR sign-in page; offline, search and the
    // store give readable errors.
    {
        int x, y;
        put_inbox("jjwxc.books-current.tpk");
        launcher();
        shot("jjwxc_launcher");
        open_app("jjwxc.books");
        settle_net();
        check("jjwxc opens", on("jjwxc.books"));
        shot("jjwxc_shelf");
        {
            static const char* const want[] = {"书城", "搜索", "检查更新", "列表", "管理书架"};
            at_scales("jjwxc_shelf", want, 5);
        }
        tap_text("书城");
        settle_net();
        shot("jjwxc_store_offline");
        check("an offline store offers a retry", on("jjwxc.books") && tos_ui_find_text("重新打开书城", &x, &y));
        g_net_answer = jjwxc_host;
        tap_text("重新打开书城");
        settle_net();
        shot("jjwxc_store");
        check("the store shows its lists", tos_ui_find_text("今日限免", &x, &y) && tos_ui_find_text("百合", &x, &y));
        tap_text("今日限免");
        settle_net();
        shot("jjwxc_rank");
        check("a list opens as a grid", tos_ui_find_text("山月不眠", &x, &y));
        tap_text("游戏降临");
        settle_net();
        settle_net();
        shot("jjwxc_detail");
        check("the detail shows free and VIP chapters", find_any("下载到书库"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back returns to the shelf", tos_ui_find_text("检查更新", &x, &y));
        tap_text("没登录：只能下载免费章节");
        settle_net();
        shot("jjwxc_login");
        check("the sign-in page shows a QR code", on("jjwxc.books"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("搜索");
        check("jjwxc search asks with the keyboard", tos_ui_kbd_active());
        tos_ui_kbd_cancel();
        tos_js_event((tos_event_t){TOS_H_KBD_CANCEL, 0});
        pump();
        g_net_answer = NULL;
        check("cancelling the search keeps the shelf", on("jjwxc.books") && !tos_ui_kbd_active());
    }

    // 起点中文网：书架、书城（分类和榜单）、榜单网格（顶上分类）、书的详情（免费 / VIP 章数）、搜索。/ Qidian: the
    // shelf, the store (categories and rankings), a ranking grid with categories on top, book details (free and VIP
    // counts) and search.
    {
        int x, y;
        put_inbox("qidian.books-current.tpk");
        launcher();
        open_app("qidian.books");
        settle_net();
        check("qidian opens", on("qidian.books"));
        shot("qidian_shelf");
        {
            static const char* const want[] = {"书城", "搜索", "检查更新", "列表", "管理书架"};
            at_scales("qidian_shelf", want, 5);
        }
        g_net_answer = qidian_host;
        tap_text("书城");
        settle_net();
        shot("qidian_store");
        check("the store shows rankings and categories", tos_ui_find_text("月票榜", &x, &y) && tos_ui_find_text("玄幻", &x, &y));
        tap_text("畅销榜");
        settle_net();
        shot("qidian_rank");
        check("a ranking opens as a grid", tos_ui_find_text("山海行记", &x, &y));
        tap_text("山海行记");
        settle_net();
        settle_net();
        shot("qidian_detail");
        check("the detail offers free chapters", find_any("下载免费章节到书库"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back returns to the shelf", tos_ui_find_text("管理书架", &x, &y));
        tap_text("搜索");
        check("qidian search asks with the keyboard", tos_ui_kbd_active());
        tos_ui_kbd_cancel();
        tos_js_event((tos_event_t){TOS_H_KBD_CANCEL, 0});
        pump();
        g_net_answer = NULL;
        check("cancelling the search keeps the shelf", on("qidian.books") && !tos_ui_kbd_active());
    }

    // 阅读（书源应用）：空书架、搜索（键盘）、合并后的结果和出错的书源、详情（书源、章节、简介）、选书源、书源概况、
    // 手机上传的二维码。/ Legado (the book-source app): the empty shelf, search (keyboard), merged results and failed
    // sources, details (source, chapters, intro), picking a source, the source overview and the phone-upload QR code.
    {
        int x, y;
        put_inbox("legado.books-current.tpk");
        launcher();
        open_app("legado.books");
        settle_net();
        check("legado opens", on("legado.books"));
        shot("legado_shelf");
        {
            static const char* const want[] = {"搜索", "检查更新", "书源", "列表", "管理书架"};
            at_scales("legado_shelf", want, 5);
        }
        g_net_answer = legado_host;
        tap_text("搜索");
        check("legado search asks with the keyboard", tos_ui_kbd_active());
        type_keys("shanhai\n");
        pump();
        check("search results arrive", wait_text("山海行记", 4000));
        shot("legado_search");
        check("merged results say how many sources", tos_ui_has_text("3 个书源") && tos_ui_has_text("1 个书源出错"));
        tap_text("1 个书源出错");
        shot("legado_errors");
        check("the failed source says why", tos_ui_has_text("超过 15 秒没回应"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("山海行记");
        check("the detail shows the chapters", wait_text("加入书架并下载", 4000));
        shot("legado_detail");
        tap_text("书源");
        pump();
        shot("legado_pick_source");
        check("all three sources can be picked", tos_ui_has_text("乙站") && tos_ui_has_text("丙接口"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back returns to the shelf", tos_ui_find_text("管理书架", &x, &y));
        tap_text("书源");
        check("the source overview shows groups", wait_text("网页", 2000));
        shot("legado_sources");
        tap_text("手机上传书源");
        settle_net();
        shot("legado_upload");
        check("the upload page shows how long the code lasts", tos_ui_has_text("30 分钟内有效，只能传一次。"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        g_net_answer = NULL;
        check("back from the sources keeps legado", on("legado.books"));
    }

    // 少数派：分类、文章卡片（Matrix 标出来）、加载更多、点开一篇纯文字（派早报的小标题）、热门评论的说明、返回。
    // sspai: tabs, article cards (Matrix marked), load more, a text-only article (the morning brief's subheadings),
    // the hot-comments note, and back.
    {
        int x, y;
        put_inbox("sspai.posts-current.tpk");
        launcher();
        g_net_answer = sspai_host;
        open_app("sspai.posts");
        settle_net();
        settle_net();
        check("sspai opens", on("sspai.posts"));
        shot("sspai_list");
        check("the tabs and article cards show", tos_ui_find_text("Matrix", &x, &y) && tos_ui_has_text("我们购买的设备"));
        check("a Matrix article is marked and counts show", tos_ui_has_text("2026-12-13 10:48 · Matrix") && tos_ui_has_text("评论 58 · 赞 18"));
        check("more can be loaded", find_any("加载更多"));
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        tap_text("少数派编辑部");
        settle_net();
        settle_net();
        shot("sspai_article");
        check("a text-only article shows its body with subheadings", tos_ui_has_text("【一款新手机发布】") && tos_ui_find_text("评论 58", &x, &y));
        tap_text("评论 58");
        shot("sspai_comments");
        check("hot comments are listed with a note", tos_ui_has_text("测试用的一条热门评论") && tos_ui_has_text("不登录只看得到热门评论。"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back returns to the sspai list", tos_ui_has_text("我们购买的设备"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        g_net_answer = NULL;
    }

    // 懂球帝：分类、新闻卡片（视频标出来）、加载更多、点开一篇进等待页、返回。/ Dongqiudi: tabs, news cards (videos
    // marked), load more, opening one into the waiting page, and back.
    {
        int x, y;
        put_inbox("dongqiudi.news-current.tpk");
        launcher();
        g_net_answer = dqd_host;
        open_app("dongqiudi.news");
        settle_net();
        settle_net();
        check("dongqiudi opens", on("dongqiudi.news"));
        shot("dongqiudi_list");
        check("the tabs and news cards show", tos_ui_find_text("英超", &x, &y) && tos_ui_has_text("格拉利什回归首发"));
        check("a video entry is marked", tos_ui_has_text("视频"));
        check("more can be loaded", find_any("加载更多"));
        tap_text("刷新");
        settle_net();
        check("a refresh keeps the list", tos_ui_has_text("进球集锦"));
        // 点开一篇纯文字文章：直接显示正文，切到评论是纯文字。/ Open a text-only article: the body shows directly,
        // and the comments tab is plain text.
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        tap_text("懂球帝");   // 第一张卡片（作者行是“懂球帝”）/ The first card (its author line reads "懂球帝")
        settle_net();
        settle_net();
        shot("dongqiudi_article");
        check("a text-only article shows its body", tos_ui_has_text("默西塞德德比") && tos_ui_find_text("评论 13", &x, &y));
        tap_text("评论 13");
        shot("dongqiudi_comments");
        check("comments are listed as text", tos_ui_has_text("状态回来了") && tos_ui_has_text("蓝军球迷"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back returns to the list", tos_ui_has_text("进球集锦"));
        // 三档显示大小（100%、130%、200%）下“刷新”和分类都点得到。/ "刷新" and the tabs are reachable at the 100%, 130% and 200% display sizes.
        static const int dq_scales[] = {130, 200, 100};
        for (int k = 0; k < 3; k++) {
            tos_ui_set_scale(dq_scales[k]);
            if (dq_scales[k] == 100) break;
            char what[96];
            snprintf(what, sizeof(what), "dongqiudi at %d%%: refresh and tabs reachable", dq_scales[k]);
            check(what, find_any("刷新") && find_any("热门"));
            while (tos_ui_page() > 0) tos_ui_turn(-1);
            snprintf(what, sizeof(what), "dongqiudi_list_%d", dq_scales[k]);
            shot(what);
        }
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        g_net_answer = NULL;
    }

    // 微读：宿主上的下载、取回到卡上、搜书、书的信息、下载。/ WeRead Web: downloads on the host, collecting to the
    // card, search, book info and downloading.
    {
        put_inbox("weread.web-current.tpk");
        launcher();
        g_net_answer = wr_host;
        tos_js_set_info("0.0.36", "");   // 在线看的字号、行距按钮要 0.0.36 / The reader's size and spacing need 0.0.36
        open_app("weread.web");
        settle_net();
        check("weread.web opens", on("weread.web"));
        {
            // 只解设备要的文件：宿主端的 server.js 和它引用的 capture.js 不上卡。/ Only the device's files are
            // unpacked: the host's server.js and the capture.js it imports stay off the card.
            char cur[24], dir[160], p[200];
            current_of("weread.web", cur, sizeof(cur));
            snprintf(dir, sizeof(dir), ROOT "/weread.web/code/%s", cur);
            snprintf(p, sizeof(p), "%s/app.js", dir);
            const bool has_app = exists(p);
            snprintf(p, sizeof(p), "%s/server.js", dir);
            const bool has_server = exists(p);
            snprintf(p, sizeof(p), "%s/capture.js", dir);
            check("host-only files are not unpacked", cur[0] && has_app && !has_server && !exists(p));
        }
        shot("wrweb_home");
        check("the host's downloads are listed", tos_ui_has_text("宿主上的下载") && tos_ui_has_text("宿主下载中 12/300 章"));
        check("a partial book says where it stopped", tos_ui_has_text("下好前 113 章，可以取回（“【114】秘境？”起没有购买）"));
        check("the dock has the three sections", find_any("本地书架") && find_any("在线书架") && find_any("书城"));
        tap_text("取回 1 本到卡上");
        for (int k = 0; k < 4; k++) settle_net();
        check("the book reaches the card", access("/sdcard/books/魔修求生指南-813082.txt", 0) == 0);
        check("the card's books show as a cover grid", tos_ui_has_text("卡上的书 · 1 本") && tos_ui_has_text("未读"));
        shot("wrweb_taken");
        // 打开卡上的书：微信读书上读得更新，先问要不要跳过去。/ Opening the book: WeRead is further along, so ask first.
        tap_text("魔修求生指南");
        settle_net();
        shot("wrweb_jump");
        check("opening offers WeRead's position", tos_ui_has_text("跳到微信读书上的位置？") && find_any("跳过去") && find_any("按小纸上的接着读"));
        tap_text("跳过去");
        for (int k = 0; k < 3; k++) {
            tos_js_tick();
            pump();
        }
        check("jumping opens the reader at chapter two", tos_ui_read_active() && tos_ui_read_position().chapter == 1);
        // 中间点开工具条，左上角返回。/ Tap the middle for the toolbar, then back at the top left.
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("leaving the reader returns to the app", !tos_ui_read_active() && on("weread.web"));
        tap_text("列表");
        check("the list view shows how much is on the card", tos_ui_has_text("桑莘 · 前 113/1153 章"));
        tap_text("封面");
        // 管理时点书进详情：读过的书能把小纸的进度传到微信读书（要扫码登录）。/ Managing, a tap opens the details: a
        // book read here can send its progress to WeRead (needs the QR sign-in).
        tap_text("管理");
        tap_text("魔修求生指南");
        settle_net();
        shot("wrweb_manage_book");
        check("a read book offers to upload its progress", find_any("把小纸的进度传到微信读书") && tos_ui_has_text("上传进度要先扫码登录（在线书架底下）。"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from the details returns to the shelf, still managing", find_any("管理完了"));
        tap_text("管理完了");
        // 在线书架：同步微信读书书架，封面网格，登录是可选的。/ The online shelf: sync, a cover grid, optional sign-in.
        tap_text("在线书架");
        check("the online shelf asks for a sync first", tos_ui_has_text("点右上角刷新同步微信读书书架。要扫码登录，或者在宿主面板里微读的设置填微信读书 API Key。"));
        tap_text("同步");
        for (int k = 0; k < 4; k++) settle_net();
        shot("wrweb_online");
        check("the online shelf lists the WeRead shelf", tos_ui_has_text("书架上有 2 本") && find_any("北境长歌") && tos_ui_has_text("卡上有"));
        check("signing in is offered as optional", tos_ui_has_text("扫码登录微信读书"));
        // 书城：默认榜单，推荐要 API Key，分类是一格格的，搜索在最上面。/ The store: rankings by default, picks need an
        // API Key, categories as a grid, search on top.
        tap_text("书城");
        settle_net();
        shot("wrweb_store");
        check("the store opens on the rankings", find_any("飙升") && find_any("神作潜力") && find_any("长夜余火") && find_any("加载更多"));
        tap_text("推荐");
        settle_net();
        check("picks ask for the AI API Key", tos_ui_has_text("“为你推荐”要微信读书的 AI API Key：到 weread.qq.com/r/weread-skills 登录领取，填到宿主面板里微读的设置。榜单和分类不用。"));
        tap_text("分类");
        settle_net();
        check("categories show as a grid", find_any("精品小说") && find_any("原版书"));
        tap_find("精品小说");
        settle_net();
        shot("wrweb_category");
        check("a category lists its books", tos_ui_has_text("分类：精品小说") && find_any("明朝那些事儿"));
        tap_text("列表");
        tap_text("书名或作者");   // 输入框 / The input
        check("the search field opens the keyboard", tos_ui_kbd_active());
        type_keys("santi\n");
        settle_net();
        shot("wrweb_search");
        check("search results show", tos_ui_has_text("刘慈欣 · 付费书") && tos_ui_has_text("卡上有"));
        tap_text("三体");
        settle_net();
        shot("wrweb_book");
        check("the book page shows the free part", tos_ui_has_text("前 3 章") && tos_ui_has_text("没有登录只能下前 3 章。下已购买的章节要先扫码登录。"));
        check("with an API Key it shows purchases and WeRead's progress", tos_ui_has_text("到第 12 章") && tos_ui_has_text("读到：第八章 叶文洁"));
        check("similar books show under the details", tos_ui_has_text("相似的书") && find_any("球状闪电"));
        check("adding to the WeRead shelf needs the QR sign-in", find_any("加入微信读书书架") && tos_ui_has_text("加入书架要先扫码登录（在线书架底下）。"));
        // 在线看：目录翻到上次读的地方附近，标出宿主上下好的、没购买的；点一章在微读自己的页面里读，还没下的显示正在下。
        // Reading online: the contents open near the last read spot and mark the chapters done on the host and the
        // unpurchased ones; a chapter is read in the app's own page, one not fetched yet says it is downloading.
        check("the book offers reading online and the whole book", find_any("选章节在线看") && find_any("全本下载"));
        tap_text("选章节在线看");
        settle_net();
        shot("wrweb_toc");
        check("the contents say how much is done", tos_ui_has_text("宿主上已下好 6/36 章。点一章在线看：没下的章宿主边下边给，开头一段好了就能读，一直往后翻。"));
        check("the contents open near the last read chapter", !find_any("第1章 科学边界") && find_any("第5章 叶文洁") && find_any("前面的章"));
        check("the contents mark the last read, done and unpurchased chapters", tos_ui_has_text("上次读到 · 已下好") && tos_ui_has_text("没有购买"));
        tap_text("第11章 叶文洁");
        for (int k = 0; k < 3; k++) settle_net();
        shot("wrweb_wait");
        check("a chapter not fetched yet says it is downloading", tos_ui_has_text("正在下第 11 章…") && tos_ui_has_text("在线看：正在下第 11 章"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from reading returns to the book", find_any("选章节在线看"));
        tap_text("选章节在线看");
        settle_net();
        s_wr_seg_ready = 1;
        tap_text("第12章 宇宙闪烁");
        for (int k = 0; k < 3; k++) settle_net();
        shot("wrweb_read");
        check("reading online shows the chapter title and its text in the app's page", tos_ui_has_text("第12章 宇宙闪烁") && tos_ui_has_text("第1段。") && find_any("目录"));
        {
            // 新固件：底栏调字号、行距，只改这一页；点右边翻页。/ New firmware: the dock sets size and spacing for this
            // page only; a tap on the right turns the page.
            const int pages0 = tos_ui_pages(), sys0 = tos_ui_body_size();
            check("the online reader offers size and spacing", find_any("A+") && find_any("A-") && find_any("行距适中"));
            tap_text("A+");
            tap_text("A+");
            pump();
            shot("wrweb_read_big");
            check("a bigger size lays the text out on more pages, without touching the system size",
                  tos_ui_pages() > pages0 && tos_ui_body_size() == sys0 && tos_ui_has_text("第1段。"));
            tap_text("行距适中");
            pump();
            check("the spacing goes to the next level", find_any("行距宽松"));
            if (tos_ui_pages() > 1) {
                tos_present_t out;
                tos_ui_press(W - 40, H / 2);
                tos_ui_release(true, &out);
                check("a tap on the right turns the page", tos_ui_page() == 1);
            }
            tap_text("A-");
            tap_text("A-");
            tap_text("行距宽松");
            tap_text("行距很宽");
            tap_text("行距紧凑");   // 档位转一圈：很宽之后是紧凑 / The levels cycle: tight comes after very loose
            pump();
            check("size and spacing go back", find_any("行距适中"));
            // 换字号后从读到的段落开头重开，前面的照样能往回翻到章首。/ After a size change it reopens at the paragraph
            // being read, and what is before can still be turned back to, up to the chapter's start.
            // 翻到后面一页再调大字号：从读到的段落重开（不在第一页），前面的照样能翻回去。/ On a later page, a bigger
            // size reopens at the paragraph being read (not page one), and what is before can still be turned back to.
            {
                tos_present_t out;
                tos_ui_press(W - 40, H / 2);
                tos_ui_release(true, &out);
            }
            tap_text("A+");
            const int at = tos_ui_page();
            while (tos_ui_page() > 0) tos_ui_turn(-1);
            check("reopened at the reading spot with the start of the chapter still reachable", at >= 1 && tos_ui_has_text("第1段。"));
            tap_text("A-");
        }
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("the book now offers going on with online reading", find_any("接着在线看（第 12 章）"));
        find_any("全本下载");
        tap_text("全本下载");
        settle_net();
        check("downloading shows the host's queue", tos_ui_has_text("宿主排队中") && find_any("暂停") && find_any("取消下载"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back returns to the search", tos_ui_has_text("刘慈欣 · 付费书"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        g_net_answer = NULL;
    }

    // arXiv：订阅分类的新论文列表、摘要页、收藏、搜索。/ arXiv: the subscribed categories' new papers, the abstract
    // page, favourites and search.
    {
        int x, y;
        put_inbox("arxiv.papers-current.tpk");
        tos_js_set_info("0.0.18", "");   // 读全文要 0.0.18 / Full text needs 0.0.18
        launcher();
        g_net_answer = ax_host;
        open_app("arxiv.papers");
        settle_net();
        check("arxiv opens", on("arxiv.papers"));
        shot("arxiv_list");
        check("the list shows both categories", tos_ui_has_text("cs.CL · 12月3日") && tos_ui_has_text("astro-ph.GA · 12月3日 · 跨分类"));
        tap_text("cs.CL · 12月3日");
        settle_net();
        shot("arxiv_paper");
        check("the abstract page shows the abstract", tos_ui_has_text("A. Chen, M. Rossi, K. Tanaka") && find_any("收藏"));
        tap_text("收藏");
        settle_net();
        check("favouriting flips the button", find_any("取消收藏"));
        // 读全文：下三屏、翻页、屏下键、工具条、从目录跳、返回后“接着读”。/ Full text: three screens downloaded,
        // page turns, the keys, the toolbar, a jump from the contents, and "接着读" after leaving.
        tap_text("读全文");
        for (int k = 0; k < 8; k++) {
            settle_net();
            tos_js_tick();
            pump();
        }
        check("the reader opens on the first screen", tos_ui_has_text("1 / 3"));
        tos_js_tick();
        pump();
        {
            // 第一屏的测试帧有一条黑杠。/ The first test frame has one black bar.
            static uint8_t px[684 * 1136];
            int fw = 0, fh = 0, dark = 0;
            if (tos_ui_frame_pixels("paper", px, sizeof(px), &fw, &fh))
                for (int k = 0; k < fw * fh; k++) dark += px[k] == 0;
            printf("      frame %dx%d, %d dark\n", fw, fh, dark);
            check("the first screen is drawn from the card", fw == 684 && fh == 1136 && dark == 604 * 40);
        }
        shot("arxiv_read");
        tos_ui_press(600, 500);
        {
            tos_present_t o;
            tos_js_event(tos_ui_release(true, &o));
        }
        pump();
        tos_js_tick();
        pump();
        check("a tap on the right turns forward", tos_ui_has_text("2 / 3"));
        check("the key below the screen turns too", tos_js_key("key3") && (pump(), tos_ui_has_text("3 / 3")));
        tos_ui_press(60, 500);
        {
            tos_present_t o;
            tos_js_event(tos_ui_release(true, &o));
        }
        pump();
        tos_js_tick();
        pump();
        check("a tap on the left turns back", tos_ui_has_text("2 / 3"));
        tos_ui_press(342, 500);
        {
            tos_present_t o;
            tos_js_event(tos_ui_release(true, &o));
        }
        pump();
        shot("arxiv_bar");
        check("the middle opens the toolbar with the contents", find_any("2 Methods") && find_any("退出阅读"));
        tap_find("2 Methods");
        tos_js_tick();
        pump();
        check("a contents entry jumps to its screen", tos_ui_has_text("3 / 3"));
        check("key1 leaves the reader", tos_js_key("key1") && (pump(), find_any("取消收藏")));
        check("leaving the reader offers to carry on", find_any("接着读（3 / 3）"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        // 读另一篇：收藏的第一篇留在卡上；取消收藏后再打开别的，它被删掉。/ Reading another paper: the favourited first
        // one stays on the card; once unfavourited, opening another drops it.
        tap_text("astro-ph.GA · 12月3日 · 跨分类");
        settle_net();
        tap_text("读全文");
        for (int k = 0; k < 8; k++) {
            settle_net();
            tos_js_tick();
            pump();
        }
        check("a second paper opens", tos_ui_has_text("1 / 3"));
        tos_js_key("key1");
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("the read favourite stays on the card", tos_ui_has_text("cs.CL · 12月3日 · 已收藏 · 已下载") &&
                                                        tos_ui_has_text("astro-ph.GA · 12月3日 · 跨分类 · 已下载"));
        tap_text("cs.CL · 12月3日 · 已收藏 · 已下载");
        settle_net();
        tap_text("取消收藏");
        settle_net();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("unfavouriting keeps it until another paper opens", tos_ui_has_text("cs.CL · 12月3日 · 已下载"));
        tap_text("astro-ph.GA · 12月3日 · 跨分类 · 已下载");
        settle_net();
        tap_text("接着读（1 / 3）");
        for (int k = 0; k < 4; k++) {
            settle_net();
            tos_js_tick();
            pump();
        }
        tos_js_key("key1");
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("opening another drops the unfavourited one", tos_ui_has_text("cs.CL · 12月3日") &&
                                                              !tos_ui_has_text("cs.CL · 12月3日 · 已下载"));
        // 再收藏回来，下面的测试要用。/ Favourite it again for the tests below.
        tap_text("cs.CL · 12月3日");
        settle_net();
        tap_text("收藏");
        settle_net();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("收藏");   // 分段 / The segment
        settle_net();
        shot("arxiv_favs");
        check("the favourite is listed", tos_ui_has_text("cs.CL · 12月3日 · 已收藏"));
        tap_text("今日新论文");
        tap_text("搜索");
        check("search opens with the field choices", tos_ui_find_text("标题", &x, &y) && tos_ui_find_text("最新提交", &x, &y));
        tap_text("搜索");   // 输入框 / The input
        check("the query opens the keyboard", tos_ui_kbd_active());
        type_keys("experts\n");
        settle_net();
        shot("arxiv_search");
        check("search results show", tos_ui_has_text("找到 1284 篇") && tos_ui_has_text("2021年7月14日"));
        static const int ax_scales[] = {130, 200, 100};
        for (int k = 0; k < 3; k++) {
            tos_ui_set_scale(ax_scales[k]);
            if (ax_scales[k] == 100) break;
            char what[96];
            snprintf(what, sizeof(what), "arxiv search at %d%%: fields and results reachable", ax_scales[k]);
            check(what, find_any("摘要") && find_any("Federated Mixture of Experts"));
        }
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from search returns to the list", find_any("今日新论文"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        // 0.0.17 的固件读帧文件会失败：“读全文”变灰并说要哪个版本。/ On 0.0.17 frame files fail to load: "读全文" is
        // grayed and names the version it needs.
        tos_js_set_info("0.0.17", "");
        launcher();
        open_app("arxiv.papers");
        settle_net();
        tap_text("cs.CL · 12月3日 · 已收藏");   // 前面收藏过 / Favourited earlier
        settle_net();
        check("older firmware grays the full text", tos_ui_has_text("读全文（要固件 0.0.18）"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_set_info("0.0.10", "");
        g_net_answer = NULL;
    }

    // 日历：月历画布、点一天看日程、列表、本地日程。/ Calendar: the month canvas, a day's events, the list and a local
    // event.
    {
        put_inbox("tools.calendar-current.tpk");
        launcher();
        g_net_answer = calendar_host;
        open_app("tools.calendar");
        settle_net();
        settle_net();
        shot("calendar_month");
        check("the calendar opens", on("tools.calendar") && tos_ui_has_text("圣诞假期"));
        int cx = 0, cy = 0, cw = 0, ch = 0;
        check("the month canvas is laid out", tos_ui_canvas_rect(&cx, &cy, &cw, &ch) && cw == 616);
        // 12 月 15 日：周一开头，第 3 行第 2 列。/ December 15: rows start on Monday, row 3 column 2.
        tos_ui_press(cx + 1 * 88 + 40, cy + 40 + 2 * 132 + 60);
        tos_present_t o;
        tos_js_event(tos_ui_release(true, &o));
        pump();
        shot("calendar_day");
        check("tapping a day lists its events", tos_ui_has_text("踢球") && tos_ui_has_text("和 Isaac 讨论 filament"));
        tap_text("踢球");
        pump();
        shot("calendar_detail");
        check("the detail shows the place", tos_ui_has_text("清凉里体育场"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("列表");
        settle_net();
        shot("calendar_list");
        check("the list shows the coming days", tos_ui_has_text("KIAS 续签材料截止") && tos_ui_has_text("Zoom"));
        // 第一次新建本地日程先说明只存在设备上、不同步。/ The first local event first explains it stays on the device,
        // unsynced.
        tap_text("新建");
        pump();
        shot("calendar_local_note");
        check("a first local event says it is not synced", tos_ui_has_text("只记在这台设备上") && tos_ui_has_text("知道了"));
        tap_text("取消");
        pump();
        check("cancel closes the note", !tos_ui_has_text("知道了"));
        // 知道了以后记一条（今天，全天）：列表里带 ☆ 和“本地 · 不同步”，月历格子里也带 ☆。/ After "got it", add one
        // (today, all day): the list shows ☆ and "本地 · 不同步", and so does the month cell.
        tap_text("新建");
        pump();
        tap_text("知道了");
        pump();
        check("got it opens the keyboard", tos_ui_kbd_active());
        type_keys("abc");
        if (!tos_ui_kbd_text()[0]) type_keys("\x01");
        type_keys("\n");
        pump();
        check("then the date keyboard", tos_ui_kbd_active());
        type_keys("\n");
        pump();
        shot("calendar_list_local");
        check("the list marks the local event", tos_ui_has_text("☆ ") && tos_ui_has_text("本地 · 不同步"));
        tap_text("月历");
        settle_net();
        shot("calendar_month_local");
        check("the month cell marks it too", tos_ui_has_text("☆"));
        tap_text("列表");
        settle_net();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
    }
    // 地图：搜地点、看地图（点一下平移、长按问这是哪里）、收藏（在宿主上）、地图停下后存一屏最近画面、离线保存
    // 18 屏、没联网时自动改看离线保存的并能翻到相邻一屏和换级、删离线保存、100%、130%、200% 三档显示大小地图都在
    // 一页里。
    // Map: search, the map (a tap pans, a long press asks what is here), favourites (on the host), a recent screen kept
    // after the map rests, an offline save of 18 screens, switching to it offline with neighbouring screens and the
    // second zoom, deleting the save, and the map on one page at the 100%, 130% and 200% display sizes.
    {
        static uint8_t px[684 * 1216];
        int fw = 0, fh = 0, dark = 0;
        put_inbox("tools.map-current.tpk");
        launcher();
        g_net_answer = map_host;
        open_app("tools.map");
        settle_net();
        shot("map_home");
        check("the map app opens empty", on("tools.map") && tos_ui_has_text("地图数据 © OpenStreetMap 贡献者"));
        // 宿主面板上加、删的收藏，点右上角刷新就跟上。/ Favourites added or removed in the host panel show up after
        // the refresh button at the top right.
        s_map_fav = 1;
        tap_text("刷新");
        settle_net();
        check("refresh picks up a favourite added on the host", find_any("北京南站") && tos_ui_has_text("收藏"));
        s_map_fav = 0;
        tap_text("刷新");
        settle_net();
        check("refresh drops a favourite removed on the host", !find_any("北京南站"));
        tap_text("搜索");
        pump();
        check("search opens the search page with a route entry", find_any("输入要找的地方") && find_any("查路线"));
        tap_text("输入要找的地方");
        pump();
        check("search opens the keyboard", tos_ui_kbd_active());
        type_keys("abc");
        type_keys("\n");
        settle_net();
        shot("map_results");
        check("results show the distance", find_any("北京南站") && tos_ui_has_text("4.6 公里 · 北京南站路, 右安门街道, 北京市, 中国"));
        // 再点搜索：先到搜地点页，最近搜过的词点一下直接搜。/ Search again: the search page lists the last query and a
        // tap runs it.
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("搜索");
        pump();
        shot("map_find");
        // 键盘是拼音模式，打出来的是“啊bc”。/ The keyboard is in pinyin mode, so the query is "啊bc".
        check("search shows recent queries", !tos_ui_kbd_active() && tos_ui_has_text("最近搜过") && find_any("啊bc"));
        tap_text("啊bc");
        settle_net();
        check("a recent query searches at once", find_any("北京南站") && find_any("北京南站路"));
        tap_text("北京南站");
        for (int k = 0; k < 4; k++) settle_net();
        if (tos_ui_frame_pixels("map", px, sizeof(px), &fw, &fh))
            for (int k = 0; k < fw * fh; k++) dark += px[k] == 0;
        printf("      map frame %dx%d, %d dark\n", fw, fh, dark);
        shot("map_view");
        check("the map frame fills the width at 100%", fw == 684 && fh == 1052 && dark == 604 * 40 * 2);
        check("the caption names the place, scale and source", tos_ui_has_text("北京南站 · 比例尺 50 米 · © OpenStreetMap"));
        check("the map fits one page", tos_ui_pages() == 1);
        // 停下 4 秒以后存一屏最近画面。/ A recent screen is kept after four seconds of rest.
        usleep(4300 * 1000);
        for (int k = 0; k < 3; k++) settle_net();
        check("a resting map keeps a recent screen", s_map_snaps == 1);
        const int views = s_map_views;
        tap_xy(500, 300);
        for (int k = 0; k < 4; k++) settle_net();
        check("a tap pans and fetches a new screen", s_map_views == views + 1);
        {
            tos_event_t lev;
            tos_present_t lo, ro;
            tos_ui_press(300, 500);
            check("holding the map gives a long", tos_ui_frame_hold(&lev, &lo));
            tos_js_event(lev);
            pump();
            tos_ui_release(true, &ro);
            for (int k = 0; k < 3; k++) settle_net();
        }
        shot("map_here");
        check("a long press asks what is here", tos_ui_has_text("北京南站12站台13站台") && find_any("标在这里"));
        tap_text("关闭");
        pump();
        check("close dismisses it", !find_any("标在这里"));
        tap_text("收藏");
        for (int k = 0; k < 3; k++) settle_net();
        check("saving a favourite goes to the host", s_map_fav && tos_ui_has_text("已收藏") && find_any("取消收藏"));
        {
            const int before = s_map_views;
            tap_xy(626, 990); // 地图右下角画着的“－” / The "-" drawn in the map's bottom-right corner
            for (int k = 0; k < 4; k++) settle_net();
            check("the drawn minus zooms out", s_map_views == before + 1 && tos_ui_has_text("比例尺"));
            tap_xy(400, 526); // 点地图挪过去 / A tap pans the map
            for (int k = 0; k < 4; k++) settle_net();
            check("a tap moves the map away from the place", s_map_views == before + 2);
            tap_xy(626, 802); // 回到地点 / Back to the place
            for (int k = 0; k < 4; k++) settle_net();
            check("back-to-place fetches the opening view", s_map_views == before + 3);
            tap_xy(626, 802);
            for (int k = 0; k < 2; k++) settle_net();
            check("back-to-place does nothing at the opening view", s_map_views == before + 3);
            // 再缩小一级，后面的离线保存从 16 级开始。/ Zoom out once more so the offline save below starts at 16.
            tap_xy(626, 990);
            for (int k = 0; k < 4; k++) settle_net();
        }
        tap_text("离线保存");
        for (int k = 0; k < 8; k++) settle_net();
        shot("map_saved_offline");
        check("save offline downloads 18 screens", tos_ui_has_text("已离线保存（") && count_files(ROOT "/tools.map/data/off") == 18);
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        shot("map_home_saved");
        check("home lists the favourite marked offline, the offline map and recent places",
              tos_ui_has_text("离线地图") && tos_ui_has_text("最近看过") && tos_ui_has_text("离线") && find_any("北京南站"));
        // 没联网：打开收藏自动改看离线保存的。/ Offline: opening the favourite switches to the offline save.
        s_map_offline = 1;
        tap_text("北京南站");
        for (int k = 0; k < 4; k++) settle_net();
        dark = 0;
        if (tos_ui_frame_pixels("map", px, sizeof(px), &fw, &fh))
            for (int k = 0; k < fw * fh; k++) dark += px[k] == 0;
        shot("map_offline");
        check("offline switches to the offline save", tos_ui_has_text("没联网，改看离线保存的地图") && tos_ui_has_text("离线 2/2 级") && dark == 604 * 40 * 2);
        tap_xy(648, 526); // 靠右边点：翻到右边一屏 / A tap near the right edge turns right
        tap_xy(648, 526);
        check("edge taps turn screens until the saved area ends", tos_ui_has_text("离线范围外"));
        // 收藏在 17 级、离线保存从 16 级开始（前面缩小过一级），所以先看到第二级。/ The favourite is at zoom 17 and the
        // save starts at 16 (zoomed out once before), so the second level shows first.
        tap_xy(626, 990); // 地图右下角画着的“－” / The "-" drawn in the map's bottom-right corner
        check("the drawn minus switches to the first offline level", tos_ui_has_text("离线 1/2 级"));
        tap_xy(626, 898); // “＋” / The "+"
        check("the drawn plus switches back to the second level", tos_ui_has_text("离线 2/2 级"));
        s_map_offline = 0;
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("管理");
        pump();
        check("manage marks rows for deletion", tos_ui_has_text("点一个删掉"));
        // 收藏和离线地图同名：第一下删掉收藏（宿主上），第二下删掉离线地图（卡上的文件）。/ The favourite and the
        // offline map share a name: the first tap removes the favourite (on the host), the second the offline map (the
        // files on the card).
        tap_text("北京南站");
        settle_net();
        check("deleting the favourite goes to the host", !s_map_fav);
        tap_text("北京南站");
        settle_net();
        check("deleting the offline map removes its files", count_files(ROOT "/tools.map/data/off") == 0 && !tos_ui_has_text("离线地图"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        // 查路线：起点从最近看过选，终点搜出来选，查到后地图上画路线、底栏换成路线说明。/ Routes: the start from
        // recent places, the end from a search; the map then shows the route and the dock offers the instructions.
        tap_text("搜索");
        pump();
        tap_text("查路线");
        pump();
        shot("map_route_empty");
        check("the route page asks for both ends", find_any("起点") && find_any("终点") && find_any("步行"));
        tap_text("起点");
        pump();
        check("picking offers recent places", tos_ui_has_text("最近看过") && find_any("北京南站"));
        tap_text("北京南站");
        pump();
        tap_text("终点");
        pump();
        tap_text("搜一个地点");
        pump();
        type_keys("abc");
        type_keys("\n");
        settle_net();
        tap_text("北京南站路");
        pump();
        tap_text("开车");
        pump();
        shot("map_route_ready");
        check("both ends and the mode are set", tos_ui_has_text("北京南站路") && tos_ui_has_text("北京南站"));
        tap_text("查路线");
        for (int k = 0; k < 5; k++) settle_net();
        shot("map_route");
        check("the route shows with its length and time", tos_ui_has_text("步行 1.2 公里 · 约 15 分钟") && find_any("路线说明"));
        // 看路线时离线保存存整条路线；断网后打开路线看存的总览，放大到沿线那级、往右翻到头。/ Saving offline on a
        // route keeps the whole route; offline, the route opens on the saved overview, zooms to the line's level and
        // turns right to its end.
        s_map_route_save = 1;
        tap_text("离线保存");
        for (int k = 0; k < 6; k++) settle_net();
        s_map_route_save = 0;
        check("a route saves its screens", tos_ui_has_text("已离线保存（"));
        s_map_offline = 1;
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("北京南站 → 北京南站路");
        for (int k = 0; k < 4; k++) settle_net();
        shot("map_route_offline");
        check("offline, the route opens its saved overview", tos_ui_has_text("离线 1/2 级") && find_any("路线说明"));
        tap_xy(626, 898); // ＋
        check("zoom in goes to the screens along the route", tos_ui_has_text("离线 2/2 级"));
        tap_xy(648, 526);
        tap_xy(648, 526);
        check("the saved route ends to the right", tos_ui_has_text("离线范围外"));
        tap_text("路线说明");
        pump();
        check("directions open offline", find_any("左转，进入北京南站路"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from directions returns to the offline map", tos_ui_has_text("离线 2/2 级"));
        s_map_offline = 0;
        tap_text("联网看");
        for (int k = 0; k < 4; k++) settle_net();
        check("going online keeps the route", find_any("路线说明") && tos_ui_has_text("步行 1.2 公里"));
        tap_text("路线说明");
        pump();
        shot("map_route_steps");
        check("the steps page lists each turn", find_any("左转，进入北京南站路") && tos_ui_has_text("800 米"));
        tap_text("左转，进入北京南站路");
        for (int k = 0; k < 4; k++) settle_net();
        check("a step opens the map there", find_any("路线说明"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from the route map returns to the route page", find_any("终点") && tos_ui_has_text("刚查到的"));
        // 路线地图上再点“查路线”，返回键不能在两页之间来回跳。/ Opening the route page again from the route map must
        // not make back bounce between the two.
        tap_text("北京南站 → 北京南站路");
        for (int k = 0; k < 4; k++) settle_net();
        tap_text("查路线");
        pump();
        check("the route map opens the route page", find_any("终点"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back from the route page reaches the home page", find_any("管理") && tos_ui_has_text("最近看过"));
        // 从地点地图进查路线，查完以后返回也回首页。/ From a place's map into routes: after finding, back also
        // reaches home.
        tap_text("北京南站");
        for (int k = 0; k < 4; k++) settle_net();
        tap_text("搜索");
        pump();
        tap_text("查路线");
        pump();
        tap_text("查路线");
        for (int k = 0; k < 5; k++) settle_net();
        for (int k = 0; k < 2; k++) {
            tos_js_event((tos_event_t){TOS_H_BACK, 0});
            pump();
        }
        check("back after a route found from a place map reaches home", find_any("管理"));
        static const int map_scales[] = {130, 200, 100};
        // 高度照应用里“整屏减底栏和说明”的公式算：130% 1003、200% 888、100% 1052。/ Heights come from the app's
        // screen-less-dock-and-caption formula: 1003 at 130%, 888 at 200%, 1052 at 100%.
        static const int map_heights[] = {1003, 888, 1052};
        for (int k = 0; k < 3; k++) {
            tos_ui_set_scale(map_scales[k]);
            s_map_h = map_heights[k];
            open_app("tools.map");
            settle_net();
            tap_text("北京南站");
            for (int i = 0; i < 4; i++) settle_net();
            fw = fh = 0;
            tos_ui_frame_pixels("map", px, sizeof(px), &fw, &fh);
            char what[96], name[32];
            snprintf(what, sizeof(what), "map at %d%%: the frame is %dx%d and the caption and dock fit", map_scales[k], fw, fh);
            check(what, fw == 684 && fh == map_heights[k] && tos_ui_has_text("© OpenStreetMap") && find_any("列表") && tos_ui_pages() == 1);
            snprintf(name, sizeof(name), "map_%d", map_scales[k]);
            shot(name);
        }
        launcher();
        g_net_answer = NULL;
    }
    // PDF 阅读：宿主上的列表、上传页（二维码和网址）、打开一本（下 4 屏到卡上，从第一屏开始）、翻页和屏下键、工具条
    // 里的目录跳页、退出后列表记着读到哪、没联网时只列卡上的并照样能读、只删卡上的、100%、130%、200% 三档显示大小
    // 列表都点得到。
    // PDF Reader: the host's list, the upload page (QR code and address), opening a book (4 screens to the card,
    // starting at the first), turning and the keys, a contents jump in the toolbar, the list remembering the page
    // after leaving, offline listing and reading from the card, deleting from the card only, and the list reachable at
    // the 100%, 130% and 200% display sizes.
    // 卡上应用的字节码缓存：第一次打开编译并存 code/app.bc；把 app.js 换成等长的空白后照样从缓存起来（证明真用了
    // 缓存）；改坏一个字节、换了“固件”（校验钥匙变了）都重编并覆盖，应用照常打开。/ The card app bytecode cache: the
    // first open compiles and saves code/app.bc; with app.js replaced by blanks of the same length the app still starts
    // from the cache (proving it is used); a flipped byte or a new "firmware" (another key) recompiles and overwrites,
    // and the app opens as usual.
    {
        put_inbox("tools.pdf-current.tpk");
        tos_js_set_info("0.0.18", "");
        launcher();
        g_net_answer = pdf_host;
        char cur[64], bc[256], js[300];
        current_of("tools.pdf", cur, sizeof(cur));
        cur[strcspn(cur, "\r\n ")] = 0;
        snprintf(bc, sizeof(bc), "%s/tools.pdf/code/app.bc", ROOT);
        snprintf(js, sizeof(js), "%s/tools.pdf/code/%s/app.js", ROOT, cur);
        remove(bc);
        open_app("tools.pdf");
        settle_net();
        size_t n1 = 0, n2 = 0;
        uint8_t* first = read_bin(bc, &n1);
        check("bytecode cache: the first open saves code/app.bc", first && n1 > 100 && !memcmp(first, "TOSBC1\n", 8));
        char* src = slurp(js);
        const size_t src_n = strlen(src);
        FILE* f = fopen(js, "wb");
        for (size_t i = 0; f && i < src_n; i++) fputc(' ', f);
        if (f) fclose(f);
        launcher();
        open_app("tools.pdf");
        settle_net();
        check("bytecode cache: the next open runs from it", on("tools.pdf") && find_any("测试文档"));
        write_bin(js, (const uint8_t*)src, src_n);
        if (first && n1 > 200) {
            first[n1 - 50] ^= 0x5a;
            write_bin(bc, first, n1);
            first[n1 - 50] ^= 0x5a;
        }
        launcher();
        open_app("tools.pdf");
        settle_net();
        uint8_t* again = read_bin(bc, &n2);
        check("bytecode cache: a damaged file is rebuilt and the app opens",
              on("tools.pdf") && find_any("测试文档") && again && n2 == n1 && !memcmp(again, first, n1));
        free(again);
        // 旧固件留下的：内容完好，但用另一把钥匙签（文件头 56 字节后是 32 字节 HMAC）。/ Left by an older firmware:
        // intact, but signed with another key (the 32-byte HMAC follows the first 56 header bytes).
        if (first && n1 > 88) {
            uint8_t other[32];
            for (int i = 0; i < 32; i++) other[i] = (uint8_t)(0xa5 ^ i);
            uint8_t* old = malloc(n1);
            memcpy(old, first, n1);
            tos_pkg_hmac_sha256(other, old, 56, old + 88, n1 - 88, old + 56);
            write_bin(bc, old, n1);
            free(old);
        }
        launcher();
        open_app("tools.pdf");
        settle_net();
        again = read_bin(bc, &n2);
        check("bytecode cache: one signed by another firmware is rebuilt",
              on("tools.pdf") && find_any("测试文档") && again && n2 == n1 && !memcmp(again, first, n1));
        free(again);
        free(first);
        free(src);
        g_net_answer = NULL;
    }
    {
        put_inbox("tools.pdf-current.tpk");
        tos_js_set_info("0.0.18", "");
        launcher();
        g_net_answer = pdf_host;
        open_app("tools.pdf");
        settle_net();
        shot("pdf_list");
        check("pdf lists the host's books", on("tools.pdf") && find_any("测试文档") && tos_ui_has_text("3 页") && tos_ui_has_text("宿主正在读取…"));
        tap_text("上传");
        settle_net();
        shot("pdf_upload");
        check("the upload page shows the QR code and the address",
              tos_ui_has_text("http://192.168.1.5:8080/v1/apps/tools.pdf/up/0123456789abcdef0123456789abcdef") && find_any("换一个"));
        tap_text("回到列表");
        settle_net();
        tap_text("测试文档");
        for (int k = 0; k < 10; k++) {
            settle_net();
            tos_js_tick();
            pump();
        }
        check("the reader opens on page 1", tos_ui_has_text("第 1 / 3 页"));
        for (int k = 0; k < 6; k++) {
            settle_net();
            tos_js_tick();
            pump();
        }
        check("all four screens and the contents reach the card", count_files(ROOT "/tools.pdf/data/docs/0123456789abcdef") == 5);
        {
            static uint8_t px[684 * 1136];
            int fw = 0, fh = 0;
            tos_ui_frame_pixels("pdf", px, sizeof(px), &fw, &fh);
            check("the screen fills the frame", fw == 684 && fh == 1136);
        }
        shot("pdf_read");
        tos_ui_press(600, 500);
        {
            tos_present_t o;
            tos_js_event(tos_ui_release(true, &o));
        }
        pump();
        check("the second screen is still page 1", tos_ui_has_text("第 1 / 3 页"));
        check("a screen holding two page starts shows the range", tos_js_key("key3") && (pump(), tos_ui_has_text("第 2–3 / 3 页")));
        tos_ui_press(342, 500);
        {
            tos_present_t o;
            tos_js_event(tos_ui_release(true, &o));
        }
        pump();
        shot("pdf_bar");
        check("the toolbar has modes, keep and contents", find_any("按屏宽") && find_any("保留在卡上（不自动删）") && find_any("第一章"));
        tap_find("第一章");
        pump();
        check("a contents entry jumps to its page", tos_ui_has_text("第 1 / 3 页"));
        check("key1 leaves the reader", tos_js_key("key1") && (pump(), find_any("测试文档")));
        settle_net();
        check("the list remembers the page and the card copy", tos_ui_has_text("3 页 · 读到第 1 页") && tos_ui_has_text("在卡上") && s_pdf_pos > 0);
        s_pdf_offline = 1;
        tap_text("刷新");
        settle_net();
        shot("pdf_offline");
        check("offline lists what is on the card", tos_ui_has_text("卡上的") && find_any("测试文档") && !find_any("第二本"));
        tap_text("测试文档");
        pump();
        check("offline reading comes from the card", tos_ui_has_text("第 1 / 3 页"));
        tos_ui_press(342, 500);
        {
            tos_present_t o;
            tos_js_event(tos_ui_release(true, &o));
        }
        pump();
        tap_find("删除");
        pump();
        check("delete asks card only or host too", find_any("只删卡上的") && find_any("宿主上也删"));
        tap_find("只删卡上的");
        pump();
        tos_js_tick();
        pump();
        check("card-only delete removes the screens", count_files(ROOT "/tools.pdf/data/docs/0123456789abcdef") == 0 && s_pdf_removed == 0);
        s_pdf_offline = 0;
        tap_text("刷新");
        settle_net();
        // 列表没有“列表 / 封面”切换，用刷新让它按新的显示大小重画。/ The list has no list / cover switch; refresh
        // redraws it at the new display size.
        for (int k = 0; k < 3; k++) {
            static const int scales[] = {130, 200, 100};
            static const char* const want[] = {"测试文档", "第二本", "上传", "刷新"};
            tos_ui_set_scale(scales[k]);
            tap_text("刷新");
            settle_net();
            if (scales[k] == 100) break;
            for (int i = 0; i < 4; i++) {
                char what[160];
                snprintf(what, sizeof(what), "pdf list at %d%%: \"%s\" is reachable", scales[k], want[i]);
                check(what, find_any(want[i]));
            }
            char shotname[32];
            snprintf(shotname, sizeof(shotname), "pdf_list_%d", scales[k]);
            shot(shotname);
        }
        launcher();
        g_net_answer = NULL;
        // 卸掉，桌面上的应用数照旧（后面的桌面测试按图标位置查）。/ Uninstall so the launcher keeps its app count
        // (the launcher tests later look at icon positions).
        tos_pkg_uninstall("tools.pdf", true);
        tos_js_refresh_apps();
    }
    // 天气：搜索地点保存，新固件用包里的天气图（app: 路径换成应用的代码目录），老固件换成纯文字；切换页能看到地点。
    // 豆瓣影视：电影和剧集的分段、详情、影评、想看、搜索（仓库样例，占位海报）。/ Douban Movies & TV: film and
    // series segments, details, a review, the watch list and search (repository samples, placeholder posters).
    douban_walk("测试影评标题1");
    // Weather: search and save a place; new firmware uses the package's weather pictures (app: mapped to the app's code
    // folder), old firmware gets text only; the switch page lists the place.
    {
        int x, y;
        put_inbox("weather.now-current.tpk");
        launcher();
        tos_js_set_info("0.0.11", "");
        g_net_answer = weather_host;
        open_app("weather.now");
        settle_net();
        check("weather opens with a hint", on("weather.now") && tos_ui_has_text("还没有地点"));
        tap_text("搜索");
        check("weather search asks with the keyboard", tos_ui_kbd_active());
        type_keys("shanghai\n");
        settle_net();
        shot("weather_results");
        check("search lists the place", tos_ui_find_text("上海", &x, &y));
        tap_text("上海");
        settle_net();
        settle_net();
        shot("weather_main");
        tos_ui_turn(1);
        shot("weather_main_p2");
        while (tos_ui_page() > 0) tos_ui_turn(-1);
        check("the weather shows", tos_ui_has_text("西南风 3 级") && tos_ui_has_text("雷阵雨"));
        check("pictures come from the package", tos_ui_has_text("/assets/partly.png") && tos_ui_has_text("/assets/snow.png"));
        tap_text("切换");
        shot("weather_places");
        check("the switch page lists the place", tos_ui_has_text("上海市，中国"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        // 老固件：同一个应用，图换成文字。/ Old firmware: the same app with text instead of pictures.
        tos_js_set_info("0.0.10", "");
        launcher();
        open_app("weather.now");
        settle_net();
        shot("weather_old_firmware");
        check("old firmware gets text only", !tos_ui_has_text("/assets/") && tos_ui_has_text("升级固件到 0.0.11"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        g_net_answer = NULL;
    }

    // 航班：输入航班号、选日期、记下，主页是画布画的登机牌；切换页能看到这一班。/ Flights: type a number, pick a date,
    // save it; the main page is a boarding pass on a canvas, and the switch page lists the flight.
    {
        put_inbox("flight.status-current.tpk");
        launcher();
        tos_js_set_info("0.0.22", "");
        g_net_answer = flight_host;
        open_app("flight.status");
        settle_net();
        check("flights open with a hint", on("flight.status") && tos_ui_has_text("还没有记下的航班"));
        tap_text("添加");
        shot("flight_add");
        check("adding asks how", tos_ui_has_text("按航班号") && tos_ui_has_text("按航线"));
        tap_text("按航班号");
        check("adding asks for the number", tos_ui_kbd_active());
        type_keys("mu\n");  // 测试只按字母层的键 / The test presses letter-layer keys only
        pump();
        shot("flight_date");
        check("a date is asked for", tos_ui_has_text("MU 哪天出发"));
        tap_text("今天");
        settle_net();
        shot("flight_results");
        check("the result lists the flight", tos_ui_has_text("SHA → PEK"));
        tap_text("MU 5101  SHA → PEK");
        settle_net();
        shot("flight_main");
        check("the boarding pass shows", tos_ui_has_text("已起飞") && tos_ui_has_text("A12") && tos_ui_has_text("晚 22 分"));
        int cx, cy, cw, ch;
        check("the boarding pass is a canvas", tos_ui_canvas_rect(&cx, &cy, &cw, &ch) && cw == 600 && ch == 610);
        tap_text("切换");
        shot("flight_list");
        check("the switch page lists the flight", tos_ui_has_text("MU 5101  SHA → PEK"));
        // 按航线：两头机场、日期、时段，再挑一班。/ By route: both airports, a date, a part of the day, then a flight.
        tap_text("添加");
        tap_text("按航线");
        check("a route asks for the departure airport", tos_ui_kbd_active());
        type_keys("sha\n");
        pump();
        check("then the arrival airport", tos_ui_kbd_active());
        type_keys("pek\n");
        pump();
        check("a route asks for a date", tos_ui_has_text("SHA → PEK 哪天出发") && !tos_ui_has_text("离现在最近的一班"));
        tap_text("今天");
        pump();
        shot("flight_part");
        check("then a part of the day", tos_ui_has_text("上午") && tos_ui_has_text("全天"));
        tap_text("上午");
        settle_net();
        shot("flight_route");
        check("the route lists flights by time", tos_ui_has_text("07:00  MU 5137"));
        tap_text("07:00  MU 5137");
        settle_net();
        check("the picked flight is the boarding pass", tos_ui_has_text("计划") && tos_ui_canvas_rect(&cx, &cy, &cw, &ch));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        g_net_answer = NULL;
    }

    // frame（runtime 3）：示例帧（tools/frame/samples）一张张贴进去，每一步的缓冲和 index.json 里的 sha256 逐点相同；
    // 不认识的可选块跳过，序号对不上、不认识的必需块报错并留着旧画面；放大 2 倍；按下反色、长按、app.onKey。
    // Frame (runtime 3): the sample frames (tools/frame/samples) go in one by one and every step's buffer matches the
    // sha256 in index.json dot for dot; unknown optional chunks are skipped, a sequence mismatch and an unknown
    // required chunk report errors and keep the old picture; 2x enlargement; press inversion, long press, app.onKey.
    {
        static const char* const FILES[] = {"01-key", "02-diff-g4", "03-scroll", "04-fill", "05-unknown-optional",
                                            "06-seq-mismatch", "07-unknown-required", "08-scale2-key", "09-scale2-diff",
                                            "10-photo-key"};
        static const char* const IDS[] = {"a", "a", "a", "a", "a", "a", "a", "b", "b", "c"};
        static const char* const WANT[] = {"applied", "applied", "applied", "applied", "applied", "error 06-seq-mismatch SEQ_MISMATCH",
                                           "error 07-unknown-required UNSUPPORTED", "applied", "applied", "applied"};
        mkdir(ROOT "/demo.frame", 0755);
        mkdir(ROOT "/demo.frame/data", 0755);
        for (int i = 0; i < 10; i++) {
            char from[160], to[160];
            snprintf(from, sizeof(from), "tools/frame/samples/%s.tfrm", FILES[i]);
            snprintf(to, sizeof(to), ROOT "/demo.frame/data/%s.tfrm", FILES[i]);
            FILE* a = fopen(from, "rb");
            FILE* b = fopen(to, "wb");
            char buf[8192];
            size_t n;
            while (a && b && (n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
            if (a) fclose(a);
            if (b) fclose(b);
        }
        char* index = slurp("tools/frame/samples/index.json");
        check("the sample index is there", index != NULL);
        put_inbox("demo.frame-1.0.0.tpk");
        launcher();
        open_app("demo.frame");
        check("the frame app opens", on("demo.frame"));
        static uint8_t pix[684 * 1100];
        for (int i = 0; i < 10 && index; i++) {
            for (int k = 0; k < 3; k++) {
                tos_js_tick();
                pump();
            }
            // 期望的 sha256：index.json 里这个文件后面第一个 pixSha256。/ The expected sha256: the first pixSha256
            // after this file in index.json.
            char want[72] = "";
            const char* at = strstr(index, FILES[i]);
            const char* ps = at ? strstr(at, "\"pixSha256\": \"") : NULL;
            if (ps) snprintf(want, 65, "%s", ps + 14);
            int w = 0, h = 0;
            char got[72] = "";
            if (tos_ui_frame_pixels(IDS[i], pix, sizeof(pix), &w, &h)) {
                sha256_t sh;
                uint8_t d[32];
                sha256_init(&sh);
                sha256_update(&sh, pix, (size_t)w * h);
                sha256_final(&sh, d);
                for (int k = 0; k < 32; k++) sprintf(got + 2 * k, "%02x", d[k]);
            }
            char what[96];
            snprintf(what, sizeof(what), "frame %s matches the reference decoder", FILES[i]);
            check(what, want[0] && !strcmp(want, got));
            snprintf(what, sizeof(what), "frame %s reports %s", FILES[i], WANT[i]);
            char text[96];
            if (!strcmp(WANT[i], "applied")) snprintf(text, sizeof(text), "applied %s", FILES[i]);
            else snprintf(text, sizeof(text), "%s", WANT[i]);
            check(what, tos_ui_has_text(text));
            if (i == 0) {
                check("a keyframe refreshes the whole frame with GC16", s_last_frame.mode == TOS_REFRESH_GC16 &&
                                                                         s_last_frame.area.width == 684 && s_last_frame.area.height == 1100);
                shot("frame_key");
            }
            if (i == 1) check("a small diff refreshes only its rectangle", s_last_frame.mode == TOS_REFRESH_GL16 &&
                                                                          s_last_frame.area.width == 48 && s_last_frame.area.height == 32);
            if (i == 2) shot("frame_scroll");
            if (i == 8) shot("frame_scale2");
            if (i == 9) shot("frame_photo");
            if (i == 0) {
                // 按下：小块反色马上刷（DU），长按给 long、松手不再给 tap。/ Press: a small inverted square presented
                // at once (DU); a long press gives long and the release no tap.
                const uint64_t before = screen_sum();
                const tos_present_t pp = tos_ui_press(300, 500);
                check("pressing a frame inverts a small square", pp.mode == TOS_REFRESH_DU && pp.area.width <= 64 && screen_sum() != before);
                tos_event_t lev;
                tos_present_t lo;
                check("holding a frame gives a long", tos_ui_frame_hold(&lev, &lo) && lev.index == 1 && lev.x == 300 && lev.y == 500);
                check("the long clears the inversion", screen_sum() == before);
                tos_js_event(lev);
                pump();
                check("the app sees the long", tos_ui_has_text("long 300,500"));
                tos_present_t ro;
                const tos_event_t rev = tos_ui_release(true, &ro);
                check("no tap after a long", rev.handler == TOS_H_NONE);
                check("app.onKey takes the keys", tos_js_key("key3") && (pump(), tos_ui_has_text("key key3")));
            }
            if (i < 9) {
                tos_ui_press(342, 600);
                tos_present_t o;
                tos_js_event(tos_ui_release(true, &o));
                pump();
            }
        }
        free(index);
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
    }

    // 画布棋盘（runtime 2）：图集从应用包里读，点格子放子只局部刷那一格，撤销、清空。/ Canvas board (runtime 2):
    // the sheet comes from the package, a tap places a stone refreshing only that square, undo and clear.
    {
        put_inbox("demo.board-current.tpk");
        launcher();
        open_app("demo.board");
        check("the canvas board opens", on("demo.board") && tos_ui_has_text("第 1 手"));
        shot("board_empty");
        int cx = 0, cy = 0, cw = 0, ch = 0;
        check("the canvas is laid out", tos_ui_canvas_rect(&cx, &cy, &cw, &ch) && cw == 512 && ch == 572);
        // 点第 4 列第 5 行（从 0 数是 3、4）。/ Tap column 4, row 5 (3 and 4 counted from 0).
        tos_ui_press(cx + 3 * 64 + 20, cy + 4 * 64 + 30);
        tos_present_t o;
        const tos_event_t ev = tos_ui_release(true, &o);
        check("a canvas tap carries canvas coordinates", ev.x == 3 * 64 + 20 && ev.y == 4 * 64 + 30);
        tos_js_event(ev);
        pump();
        shot("board_one");
        printf("      board tap -> %dx%d+%d+%d, %d more\n", s_last_commit.area.width, s_last_commit.area.height,
               s_last_commit.area.x, s_last_commit.area.y, s_last_commit.more_n);
        // 只刷那一格和下面那行字，分开刷、不刷中间。/ Only that square and the status line, separately, not the space
        // between.
        {
            long total = (long)s_last_commit.area.width * s_last_commit.area.height;
            for (int k = 0; k < s_last_commit.more_n; k++) total += (long)s_last_commit.more[k].width * s_last_commit.more[k].height;
            check("a move refreshes only what changed",
                  s_last_commit.mode == TOS_REFRESH_GL16 && s_last_commit.more_n >= 1 && total < 64 * 64 * 2 + 300 * 50);
        }
        check("the stone shows", tos_ui_has_text("第 2 手 · 白方走"));
        tos_ui_press(cx + 4 * 64 + 20, cy + 4 * 64 + 30);
        tos_js_event(tos_ui_release(true, &o));
        pump();
        shot("board_two");
        tap_text("撤销");
        check("undo takes back the last move", tos_ui_has_text("第 2 手"));
        tap_text("清空");
        check("clear empties the board", tos_ui_has_text("第 1 手"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
    }

    // 打包缓存：存取、覆盖、删除；写满轮换后卡上只有两个段文件；尾巴上半条记录当没有；目录被删后重建。
    // Pack cache: put, get, overwrite, delete; rotation keeps only two segment files; a half record at the tail counts
    // as absent; rebuilt after its folder is deleted.
    {
        mkdir("build/render/pack", 0755);
        remove("build/render/pack/t.pack.0");
        remove("build/render/pack/t.pack.1");
        static uint8_t big[200 * 1024];
        for (size_t i = 0; i < sizeof(big); i++) big[i] = (uint8_t)(i * 7);
        size_t len = 0;
        check("pack put", tos_pack_put("build/render/pack/t.pack#a", (const uint8_t*)"hello", 5));
        uint8_t* got = tos_pack_read("build/render/pack/t.pack#a", &len);
        check("pack read back", got && len == 5 && !memcmp(got, "hello", 5));
        free(got);
        check("pack overwrite", tos_pack_put("build/render/pack/t.pack#a", (const uint8_t*)"world!", 6) &&
                                    tos_pack_stat("build/render/pack/t.pack#a", &len) && len == 6);
        check("pack delete", tos_pack_put("build/render/pack/t.pack#a", NULL, 0) &&
                                 !tos_pack_stat("build/render/pack/t.pack#a", NULL));
        // 写 40 张 200 KB（8 MB，超过两段）：最新的都在，最早的被轮换掉，目录里只有两个段文件。/ Write 40 x 200 KB
        // (8 MB, more than two segments): the newest remain, the oldest rotated out, only two segment files.
        char key[64];
        bool all = true;
        for (int i = 0; i < 40; i++) {
            snprintf(key, sizeof(key), "build/render/pack/t.pack#k%d", i);
            big[0] = (uint8_t)i;
            all = all && tos_pack_put(key, big, sizeof(big));
        }
        check("pack writes across rotations", all);
        got = tos_pack_read("build/render/pack/t.pack#k39", &len);
        check("pack keeps the newest", got && len == sizeof(big) && got[0] == 39 && got[1] == big[1]);
        free(got);
        check("pack drops the oldest", !tos_pack_stat("build/render/pack/t.pack#k0", NULL));
        int files = 0;
        DIR* d = opendir("build/render/pack");
        for (struct dirent* e; d && (e = readdir(d));) files += e->d_name[0] != '.';
        if (d) closedir(d);
        check("pack is two files", files == 2);
        // 尾巴追加半条（像掉电），换一个缓存名再回来逼它重读：半条当没有，之前的都在。/ Append half a record at the
        // tail (like a power cut) and force a reread: the half record is absent, the earlier ones remain.
        struct stat st0, st1;
        stat("build/render/pack/t.pack.0", &st0);
        stat("build/render/pack/t.pack.1", &st1);
        FILE* f = fopen(st0.st_mtime >= st1.st_mtime ? "build/render/pack/t.pack.0" : "build/render/pack/t.pack.1", "ab");
        static const uint8_t torn[12] = {'T', 'P', 'R', '1', 3, 0xFF, 0xFF, 0, 0, 'k', 'X', 'X'};
        fwrite(torn, 1, sizeof(torn), f);
        fclose(f);
        for (int i = 0; i < 8; i++) {
            snprintf(key, sizeof(key), "build/render/pack/o%d.pack#x", i);
            tos_pack_stat(key, NULL);
        }
        check("pack survives a torn tail", tos_pack_stat("build/render/pack/t.pack#k39", NULL) &&
                                               !tos_pack_stat("build/render/pack/t.pack#kXX", NULL));
        check("pack appends after a torn tail", tos_pack_put("build/render/pack/t.pack#after", (const uint8_t*)"ok", 2) &&
                                                    tos_pack_stat("build/render/pack/t.pack#after", NULL));
        remove("build/render/pack/t.pack.0");
        remove("build/render/pack/t.pack.1");
        // 设备上删文件（fs.remove、removeTree、卸载）都会叫它；否则最多一秒后才发现。/ On the device every deletion
        // (fs.remove, removeTree, uninstall) calls it; otherwise the change shows within a second.
        tos_pack_recheck();
        check("pack forgets deleted files", !tos_pack_stat("build/render/pack/t.pack#k39", NULL));
        check("pack starts over", tos_pack_put("build/render/pack/t.pack#new", (const uint8_t*)"x", 1) &&
                                      tos_pack_stat("build/render/pack/t.pack#new", NULL));
        // 另定段大小（64 KB）：写 30 条 10 KB，两段加起来不超过 128 KB；较旧那段里的条目 tos_pack_old 为真，再存一遍
        // 就挪到新段。/ A segment size of its own (64 KB): 30 entries of 10 KB keep both segments within 128 KB; entries
        // in the older segment report tos_pack_old, and storing again moves them to the current one.
        remove("build/render/pack/s.pack.0");
        remove("build/render/pack/s.pack.1");
        tos_pack_segment_size("build/render/pack/s.pack", 64 * 1024);
        all = true;
        for (int i = 0; i < 30; i++) {
            snprintf(key, sizeof(key), "build/render/pack/s.pack#k%d", i);
            big[0] = (uint8_t)i;
            all = all && tos_pack_put(key, big, 10 * 1024);
        }
        stat("build/render/pack/s.pack.0", &st0);
        stat("build/render/pack/s.pack.1", &st1);
        check("pack segment size is per cache", all && st0.st_size <= 64 * 1024 && st1.st_size <= 64 * 1024 &&
                                                    !tos_pack_stat("build/render/pack/s.pack#k0", NULL));
        int oldest = -1;
        for (int i = 0; i < 30 && oldest < 0; i++) {
            snprintf(key, sizeof(key), "build/render/pack/s.pack#k%d", i);
            if (tos_pack_stat(key, NULL)) oldest = i;
        }
        snprintf(key, sizeof(key), "build/render/pack/s.pack#k%d", oldest);
        const bool was_old = oldest >= 0 && tos_pack_old(key);
        check("pack tells entries in the older segment", was_old && !tos_pack_old("build/render/pack/s.pack#k29"));
        got = tos_pack_read(key, &len);
        check("pack moves a stored-again entry forward", got && tos_pack_put(key, got, len) && !tos_pack_old(key));
        free(got);
        remove("build/render/pack/s.pack.0");
        remove("build/render/pack/s.pack.1");
    }

    // 小红书、微博、X：打开列表，离线点刷新给出能看懂的提示、应用不崩。/ Xiaohongshu, Weibo, X: the list opens and an
    // offline refresh gives a readable message without crashing.
    {
        const char* feeds[][3] = {{"xhs.notes-current.tpk", "xhs.notes", "follow"},
                                  {"weibo.posts-current.tpk", "weibo.posts", "follow"},
                                  {"x.posts-current.tpk", "x.posts", "foryou"}};
        for (int i = 0; i < 3; i++) {
            put_inbox(feeds[i][0]);
            // 离线时显示上次存的列表：放三条进应用数据，第一条带缩略图，看卡片画得对。/ Offline the last saved list
            // shows: put three posts in the app's data, the first with a thumbnail, to check the cards.
            {
                char dir[200], path[260];
                snprintf(dir, sizeof(dir), ROOT "/%s", feeds[i][1]);
                mkdir(dir, 0755);
                snprintf(dir, sizeof(dir), ROOT "/%s/data", feeds[i][1]);
                mkdir(dir, 0755);
                snprintf(path, sizeof(path), "%s/thumbs.pack#p1", dir);
                FILE* src = fopen("tools/render/fixtures/progressive-small.jpg", "rb");
                static uint8_t buf[256 * 1024];
                const size_t n = src ? fread(buf, 1, sizeof(buf), src) : 0;
                if (src) fclose(src);
                check("thumbnail goes into the pack", n && tos_pack_put(path, buf, n));
                snprintf(path, sizeof(path), "%s/store.json", dir);
                FILE* f = fopen(path, "wb");
                if (f) {
                    fprintf(f,
                            "{\"seg\":\"%s\",\"seen\":[\"p2\"],\"lists\":{\"%s\":["
                            "{\"id\":\"p1\",\"title\":\"周末去山里走了走，空气很好，拍了好多照片，回来顺便买了蜂蜜\","
                            "\"author\":\"山里人\",\"likes\":\"1.2万\",\"comments\":\"345\",\"reposts\":\"12\",\"images\":3},"
                            "{\"id\":\"p2\",\"title\":\"今天天气不错\",\"author\":\"晴天\",\"likes\":\"8\",\"images\":0},"
                            "{\"id\":\"p3\",\"title\":\"一条很长的正文，用来看折行和省略号。一条很长的正文，用来看折行和省略号。"
                            "一条很长的正文，用来看折行和省略号。一条很长的正文，用来看折行和省略号。\",\"author\":\"长文作者\","
                            "\"likes\":\"99\",\"images\":1}]}}",
                            feeds[i][2], feeds[i][2]);
                    fclose(f);
                }
            }
            launcher();
            open_app(feeds[i][1]);
            settle_net();
            char what[96];
            snprintf(what, sizeof(what), "%s opens", feeds[i][1]);
            check(what, on(feeds[i][1]));
            tap_text("刷新");
            settle_net();
            snprintf(what, sizeof(what), "%s offline refresh keeps it running", feeds[i][1]);
            check(what, on(feeds[i][1]));
            char name[64];
            snprintf(name, sizeof(name), "feed_%s", feeds[i][1]);
            shot(name);
            // 点开一条：停在正文，显示列表里的文字和“获取更多”，不跳去看图；点到评论分段自己去取（离线取不到也不崩）。
            // Opening one: it stays on the text with the list's text and "获取更多", not jumping to the pictures; the
            // comments tab fetches by itself (offline it fails without crashing).
            tap_text("山里人");
            settle_net();
            snprintf(what, sizeof(what), "%s opens a post on its text with 获取更多", feeds[i][1]);
            check(what, on(feeds[i][1]) && !tos_ui_read_active() && find_any("获取更多"));
            snprintf(name, sizeof(name), "feed_post_%s", feeds[i][1]);
            shot(name);
            // 点正文下面的缩略图：和“图片”一样去取大图（离线取不到，说一声）。/ Tapping the thumbnail below the text
            // fetches the pictures like "图片" (offline it says it failed).
            tap_text("点图看 3 张大图");
            settle_net();
            snprintf(what, sizeof(what), "%s card opens the pictures", feeds[i][1]);
            check(what, on(feeds[i][1]) && tos_ui_has_text("图片没取到"));
            tap_text("评论 345");
            settle_net();
            snprintf(what, sizeof(what), "%s comments tab fetches by itself", feeds[i][1]);
            check(what, on(feeds[i][1]) && (tos_ui_has_text("取不到") || tos_ui_has_text("正在取评论")));
            tos_js_event((tos_event_t){TOS_H_BACK, 0});
            pump();
        }
    }

    // 书架：列出卡上 books/ 的 TXT，点开读几页退出，进度存进应用数据、行上显示百分比、最上面出现“继续阅读”；切到按书名
    // 排；删书先确认，取消不删，确认才删。/ Books: lists the TXT files in books/; reading a few pages and leaving saves
    // the position, shows the percentage and the Continue row; sorting by title; deletion asks first, cancel keeps it.
    {
        mkdir("/sdcard", 0755);
        mkdir("/sdcard/books", 0755);
        const char* names[] = {"/sdcard/books/书架甲.txt", "/sdcard/books/书架乙.txt"};
        for (int b = 0; b < 2; b++) {
            FILE* f = fopen(names[b], "w");
            for (int ch = 1; ch <= 2; ch++) {
                fprintf(f, "第%d章 开头\n", ch);
                for (int i = 1; i <= 80; i++) fprintf(f, "书架测试第%d本第%d章第%d段。\n", b + 1, ch, i);
            }
            fclose(f);
        }
        // 带封面的 EPUB：书架在后台用 fs.makeCover 做出 books/.covers/<文件名>.cov，网格上显示封面。/ An EPUB with a
        // cover: the shelf makes books/.covers/<file>.cov in the background with fs.makeCover and the grid shows it.
        {
            FILE* in = fopen("build/tpk-test/cover-test.epub", "rb");
            FILE* out = fopen("/sdcard/books/封面书.epub", "wb");
            char buf[4096];
            size_t n;
            while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
            if (in) fclose(in);
            if (out) fclose(out);
        }
        put_inbox("library.books-current.tpk");
        launcher();
        open_app("library.books");
        check("books opens", on("library.books"));
        for (int i = 0; i < 6; i++) {
            usleep(60 * 1000);
            settle_net();
        }
        check("the EPUB cover is made", exists("/sdcard/books/.covers/封面书.epub.cov"));
        shot("books_shelf");
        tap_text("书架乙");
        check("a book on the card opens in the reader", tos_ui_read_active());
        for (int i = 0; i < 6; i++) tos_ui_turn(1);
        if (tos_ui_read_take_report()) {
            tos_js_event((tos_event_t){TOS_H_READ_PROGRESS, 0});
            pump();
        }
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("leaving the reader returns to the shelf", !tos_ui_read_active() && on("library.books"));
        check("the book position is saved", file_has(ROOT "/library.books/data/store.json", "书架乙.txt"));
        shot("books_after_read");
        tap_text("书名");
        shot("books_by_title");
        check("sorting is saved", file_has(ROOT "/library.books/data/store.json", "\"sort\":1"));
        tap_text("删书");
        tap_text("书架甲");
        shot("books_delete_confirm");
        tap_text("取消");
        check("cancel keeps the book", exists(names[0]));
        tap_text("书架甲");
        tap_text("删除");
        check("confirming deletes the book", !exists(names[0]) && on("library.books"));
        shot("books_after_delete");
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        remove(names[0]);
        remove(names[1]);
        remove("/sdcard/books/封面书.epub");
        remove("/sdcard/books/.covers/封面书.epub.cov");
    }

    // 大书架：300 本按一组 120 本显示；底栏、“下一组”、第二组里的书都点得动。/ A big shelf: 300 books in groups of
    // 120; the dock, the next-group row and a book in the second group all respond.
    {
        char p[96];
        for (int i = 0; i < 300; i++) {
            snprintf(p, sizeof(p), "/sdcard/books/大书架%03d.txt", i);
            write_text(p, "第1章 开头\n大书架测试。\n");
        }
        open_app("library.books");
        for (int i = 0; i < 6; i++) {
            usleep(60 * 1000);
            settle_net();
        }
        check("a big shelf shows the first group", tos_ui_has_text("第 1–120 本") && find_paged("大书架000"));
        check("the first group stops at 120 books", !find_paged("大书架120") && find_paged("下一组"));
        tap_text("删书");
        check("the dock responds on a big shelf", tos_ui_find_text("删完了", &(int){0}, &(int){0}));
        tap_text("删完了");
        find_paged("下一组");
        tap_text("下一组");
        check("the next group shows", tos_ui_has_text("第 121–240 本") && find_paged("大书架150") && find_paged("上一组"));
        shot("books_big_group2");
        find_paged("大书架150");
        tap_text("大书架150");
        check("a book in the second group opens", tos_ui_read_active());
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("leaving it returns to the shelf", !tos_ui_read_active() && on("library.books"));
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        for (int i = 0; i < 300; i++) {
            snprintf(p, sizeof(p), "/sdcard/books/大书架%03d.txt", i);
            remove(p);
        }
    }

    // 漫画：系列按自然顺序列出（第 2 话在第 10 话前面），单本也列出来；看一话翻一页退出，记住看到第几页；系列里出现
    // “接着看”。/ Comics: series episodes in natural order (2 before 10) and single books listed; reading an episode one
    // page and leaving records the page; the series shows Continue.
    {
        mkdir("/sdcard/comics", 0755);
        mkdir("/sdcard/comics/自然排序", 0755);
        const char* eps[] = {"/sdcard/comics/自然排序/第10话.cbz", "/sdcard/comics/自然排序/第2话.cbz",
                             "/sdcard/comics/单本测试.cbz"};
        for (int i = 0; i < 3; i++) {
            FILE* in = fopen("build/tpk-test/comic-test.cbz", "rb");
            FILE* out = fopen(eps[i], "wb");
            char buf[4096];
            size_t n;
            while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
            if (in) fclose(in);
            if (out) fclose(out);
        }
        put_inbox("library.comics-current.tpk");
        launcher();
        open_app("library.comics");
        check("comics opens", on("library.comics"));
        for (int i = 0; i < 6; i++) {
            usleep(60 * 1000);
            settle_net();
        }
        check("series and single covers are made",
              exists("/sdcard/comics/.covers/自然排序.cov") && exists("/sdcard/comics/.covers/单本测试.cov"));
        shot("comics_list");
        int x1, y1, x2, y2;
        check("a single CBZ is listed", tos_ui_find_text("单本测试", &x1, &y1));
        tap_text("自然排序");
        shot("comics_series");
        check("episodes sort naturally", tos_ui_find_text("第2话", &x1, &y1) && tos_ui_find_text("第10话", &x2, &y2) &&
                                             y1 < y2);
        tap_text("第10话");
        check("an episode opens in the reader", tos_ui_read_active());
        tos_ui_turn(1);
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("leaving the comic returns to the series", !tos_ui_read_active() && on("library.comics"));
        check("the page reached is saved", file_has(ROOT "/library.comics/data/store.json", "\"page\":1"));
        check("the series offers continue", tos_ui_find_text("接着看：第10话", &x1, &y1));
        shot("comics_series_after");
        // 工具条“下一话 ›”：从第 2 话直接接到第 10 话。/ The toolbar's "下一话 ›": straight from episode 2 to 10.
        tap_text("第2话");
        tap_xy(W / 2, H / 2);
        shot("comics_toolbar");
        tap_xy(587, 1056);   // 下一话 / Next episode
        settle_net();
        check("next episode opens straight away", tos_ui_read_active() && file_has(ROOT "/library.comics/data/store.json", "第2话"));
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        shot("comics_list_after");
        check("back goes from the series to the list", on("library.comics") && tos_ui_find_text("自然排序", &x1, &y1));
        // 传漫画：两种传法，二维码，宿主上的漫画列表；下载失败不崩。/ Upload page: both ways, the QR code, the list of
        // comics on the host; a failed download does not crash.
        tap_text("传漫画");
        check("the upload page offers both ways", tos_ui_find_text("显示上传二维码", &x1, &y1) && tos_ui_find_text("Wi-Fi 直接传", &x2, &y2));
        shot("comics_upload");
        g_net_answer = comics_host;
        tap_text("显示上传二维码");
        settle_net();
        check("the QR code is shown", tos_ui_find_text("换一个二维码", &x1, &y1));
        shot("comics_upload_qr");
        tap_text("查看宿主上做好的漫画");
        settle_net();
        check("comics on the host are listed", tos_ui_find_text("做好的本子", &x1, &y1));
        shot("comics_upload_jobs");
        tap_text("做好的本子");
        settle_net();
        settle_net();
        shot("comics_upload_failed");
        check("a failed download keeps the app running", on("library.comics") && tos_ui_find_text("查看宿主上做好的漫画", &x1, &y1));
        g_net_answer = NULL;
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        check("back leaves the upload page", on("library.comics") && tos_ui_find_text("自然排序", &x1, &y1));
        for (int i = 0; i < 3; i++) remove(eps[i]);
        rmdir("/sdcard/comics/自然排序");
        // 一个文件夹装几百话（照用户的“美丽新世界 CBZ”，265 个 CBZ）：应用要能打开，系列能点进去。/ One folder with
        // hundreds of episodes (as a user's 265 CBZ files): the app must open and the series must open.
        {
            const char* dir = "/sdcard/comics/美丽新世界 CBZ";
            mkdir(dir, 0755);
            // 都链到同一个测试 CBZ，不占空间。/ All linked to one test CBZ, taking no space.
            char src[512], ep[256];
            snprintf(src, sizeof(src), "%s/build/tpk-test/comic-test.cbz", getcwd(ep, sizeof(ep)) ? ep : ".");
            for (int i = 1; i <= 265; i++) {
                snprintf(ep, sizeof(ep), "%s/美丽新世界 %03d.cbz", dir, i);
                symlink(src, ep);
            }
            launcher();
            const int64_t t0 = now_us();
            open_app("library.comics");
            printf("      265 episodes: app open took %lld ms here\n", (long long)((now_us() - t0) / 1000));
            for (int i = 0; i < 4; i++) {
                usleep(60 * 1000);
                settle_net();
            }
            check("comics with 265 episodes in one folder opens", on("library.comics"));
            tap_text("美丽新世界 CBZ");
            check("the 265-episode series opens", on("library.comics") && tos_ui_find_text("美丽新世界 001", &x1, &y1));
            shot("comics_many");
            tos_js_event((tos_event_t){TOS_H_BACK, 0});
            pump();
            for (int i = 1; i <= 265; i++) {
                snprintf(ep, sizeof(ep), "%s/美丽新世界 %03d.cbz", dir, i);
                remove(ep);
            }
            rmdir(dir);
            remove("/sdcard/comics/.covers/美丽新世界 CBZ.cov");
        }
        remove("/sdcard/comics/.covers/自然排序.cov");
        remove("/sdcard/comics/.covers/单本测试.cov");
    }

    // 共享图片：看漫画时“存图”把当前这张原样存进 pictures/ 的文件夹；设置里的锁屏壁纸列出它，看一下、设为壁纸，
    // 壁纸能整屏画出来。/ Shared pictures: "存图" in the comic viewer stores the current image as it is in a pictures/
    // folder; the lock wallpaper page in Settings lists it, previews it and sets it, and the wallpaper draws full screen.
    {
        mkdir("/sdcard", 0755);
        tos_ui_read_open("build/tpk-test/comic-test.cbz", 0, 0, 40, "/sdcard/pictures/测试");
        tap_xy(W / 2, H / 2);
        shot("comic_save_bar");
        tap_xy(554, 1152);
        shot("comic_saved");
        check("存图 stores the current image", exists("/sdcard/pictures/测试/comic-test-1.png"));
        tap_xy(40, 50);
        settle_net();
        launcher();
        tap_text("设置");
        tap_find("锁屏壁纸");
        shot("wallpaper_list");
        // 点一张弹出取消 / 删除 / 设为壁纸；取消什么都不动。/ A tap offers cancel / delete / set; cancel changes
        // nothing.
        tap_text("comic-test-1");
        shot("wallpaper_dialog");
        tap_text("取消");
        tos_net_status_t st;
        tos_net_status(&st);
        check("cancel leaves the wallpaper alone", !st.wallpaper[0] && exists("/sdcard/pictures/测试/comic-test-1.png"));
        tap_text("comic-test-1");
        tap_text("设为壁纸");
        tos_net_status(&st);
        check("the wallpaper is saved in the settings", !strcmp(st.wallpaper, "测试/comic-test-1.png"));
        shot("wallpaper_set");
        char wp[260];
        snprintf(wp, sizeof(wp), "/sdcard/pictures/%s", st.wallpaper);
        check("setting the wallpaper builds the full-screen cache", access("/sdcard/TreaderOS/wallpaper.tws", F_OK) == 0);
        check("the wallpaper draws full screen", tos_ui_draw_wallpaper(wp));
        shot("lock_wallpaper");
        {
            // 照 Treader 铺满整屏：四个角都画到了（以前按“装进去”会留白边）。/ Fills the screen as Treader does: all four
            // corners are painted (fitting inside used to leave white bars).
            int top = 0, bottom = 0;
            for (int x = 0; x < W; x++) {
                top += fb_px(x, 1) < 0x80;
                bottom += fb_px(x, H - 2) < 0x80;
            }
            check("the wallpaper reaches the top and bottom rows (no white bars)", top > W / 4 && bottom > W / 4);
        }
        check("a missing wallpaper falls back", !tos_ui_draw_wallpaper("/sdcard/pictures/none.png"));
        // 桌面背景（0.0.37 起）：设置 › 个性化功能 › 桌面背景点一张就设上；桌面首页铺满背景，状态栏、底栏留白，图标名字垫白底；
        // “不用背景”改回白底。/ Desktop background (firmware 0.0.37+): a tap in Settings › Personalisation › 桌面背景 sets it; the
        // launcher home fills with it, the status and bottom bars stay white and icon names sit on white; "不用背景"
        // goes back to white.
        {
            tap_xy(40, 50);
            // 桌面今日塔罗新装默认关；先打开它，再设背景：塔罗自动关掉并弹窗说明。/ The launcher tarot is off on a
            // fresh install; turn it on, then set a background: the tarot turns off with a note.
            int fx, fy;
            tap_find("桌面今日塔罗");
            check("turning the tarot on alone raises no note", !tos_ui_has_dialog());
            tap_find("桌面背景");
            shot("desk_list");
            tap_text("comic-test-1");
            check("setting a background with the tarot on says the tarot was turned off",
                  tos_ui_has_dialog() && tos_ui_find_text("知道了", &fx, &fy));
            shot("desk_clash_set");
            tap_text("知道了");
            tos_net_status(&st);
            check("the desktop background is saved", !strcmp(st.desktop, "测试/comic-test-1.png") && st.desktop_fade == 1);
            // 有背景时塔罗开关锁住，点了弹窗说不能同时打开。/ With a background the tarot switch is locked and a tap
            // explains that both cannot be on.
            tap_xy(40, 50);
            check("the display page opens without a note", !tos_ui_has_dialog());
            tap_find("桌面今日塔罗");
            check("trying to turn the tarot on explains the clash", tos_ui_has_dialog() && tos_ui_find_text("知道了", &fx, &fy));
            shot("desk_clash_tarot");
            tap_text("知道了");
            tap_find("桌面背景");
            check("setting it builds the desktop cache", access("/sdcard/TreaderOS/desktop.tws", F_OK) == 0);
            shot("desk_set");
            launcher();
            shot("desk_home");
            int body = 0, status = 0, bar = 0;
            for (int x = 0; x < W; x++) {
                body += fb_px(x, H / 2) < 0xE0;
                status += fb_px(x, 2) < 0xF0;
                bar += fb_px(x, H - 4) < 0xF0;
            }
            check("the launcher home shows the background", body > W / 4);
            check("the status bar and bottom bar stay white", status == 0 && bar == 0);
            check("the background sits in memory while the launcher runs", tos_ui_desktop_fb(NULL) != NULL);
            tos_js_stop();
            check("stopping the launcher drops the background from memory", tos_ui_desktop_fb(NULL) == NULL);
            launcher();
            body = 0;
            for (int x = 0; x < W; x++) body += fb_px(x, H / 2) < 0xE0;
            check("the launcher reads the background back when it starts again", body > W / 4);
            tap_text("设置");
            tap_text("显示");
            tap_find("桌面背景");
            tap_text("当前背景");   // 这一行的“不用背景”胶囊 / The row's "不用背景" pill
            tos_net_status(&st);
            check("no background clears it", !st.desktop[0]);
            launcher();
            body = 0;
            for (int x = 0; x < W; x++) body += fb_px(x, H / 2) < 0xE0;
            check("the launcher home is white again", body < W / 8);
            // 图多（超过 120 张）时先列文件夹，点进去才是网格；返回回到文件夹列表。/ With many pictures (over 120)
            // the folders come first and a tap opens that folder's grid; back returns to the folder list.
            {
                size_t n = 0;
                FILE* in = fopen("/sdcard/pictures/测试/comic-test-1.png", "rb");
                static uint8_t png[1 << 20];
                if (in) {
                    n = fread(png, 1, sizeof(png), in);
                    fclose(in);
                }
                mkdir("/sdcard/pictures/多图", 0755);
                for (int i = 0; i < 125; i++) {
                    char p[96];
                    snprintf(p, sizeof(p), "/sdcard/pictures/多图/p-%03d.png", i);
                    FILE* o = fopen(p, "wb");
                    if (o) {
                        fwrite(png, 1, n, o);
                        fclose(o);
                    }
                }
                tap_text("设置");
                tap_text("显示");
                tap_find("桌面背景");
                shot("desk_folders");
                check("many pictures list the folders first", tos_ui_find_text("多图", &fx, &fy) && !tos_ui_find_text("comic-test-1", &fx, &fy));
                tap_text("多图");
                check("a folder opens its own grid", tos_ui_find_text("p-000", &fx, &fy) && !tos_ui_find_text("comic-test-1", &fx, &fy));
                shot("desk_folder_grid");
                tap_xy(40, 50);
                check("back returns to the folder list", tos_ui_find_text("多图", &fx, &fy));
                for (int i = 0; i < 125; i++) {
                    char p[96];
                    snprintf(p, sizeof(p), "/sdcard/pictures/多图/p-%03d.png", i);
                    remove(p);
                }
                rmdir("/sdcard/pictures/多图");
                launcher();
            }
            tap_text("设置");
            tap_text("显示");
            tap_find("锁屏壁纸");
        }
        // 显示页上壁纸名再长，“锁屏壁纸”几个字也看得见。/ However long the wallpaper name, the display page still
        // shows "锁屏壁纸".
        {
            const tos_net_config_t c = {.wallpaper = "测试/一张名字特别特别长的壁纸图片用来检查显示页这一行会不会把名字挤掉.png", .lock_idle = -1, .lock_mode = -1};
            tos_net_configure(&c);
        }
        tap_xy(40, 50);
        shot("wallpaper_display_row");
        {
            int lx, ly;
            check("the display page keeps the 锁屏壁纸 label", tos_ui_find_text("锁屏壁纸", &lx, &ly));
        }
        tap_find("锁屏壁纸");
        {
            const tos_net_config_t c = {.wallpaper = "测试/comic-test-1.png", .lock_idle = -1, .lock_mode = -1};
            tos_net_configure(&c);
        }
        tap_text("当前壁纸");   // 这一行的“不用壁纸”胶囊 / The row's "不用壁纸" pill
        tos_net_status(&st);
        check("no wallpaper clears it", !st.wallpaper[0]);
        // 删除当前壁纸：先点“删除”变成“确认删除”，再点才删，锁屏改回不用壁纸。/ Deleting the current wallpaper:
        // "删除" turns into "确认删除" first, the second tap deletes and the lock face goes back to no wallpaper.
        tap_text("comic-test-1");
        tap_text("设为壁纸");
        tap_text("comic-test-1");
        tap_text("删除");
        shot("wallpaper_delete_confirm");
        check("one tap does not delete yet", exists("/sdcard/pictures/测试/comic-test-1.png"));
        tap_text("确认删除");
        tos_net_status(&st);
        check("confirm deletes the picture", !exists("/sdcard/pictures/测试/comic-test-1.png"));
        check("deleting the current wallpaper clears it", !st.wallpaper[0]);
        shot("wallpaper_deleted");
        rmdir("/sdcard/pictures/测试");
    }

    // 应用覆盖了设成壁纸的那张图：缓存对不上了，锁屏画不出；带 pictures 权限的应用调 os.wallpaper.refresh() 按已经设好的
    // 那张重做，不带权限的被拒。/ An app overwrote the picture set as wallpaper: the cache no longer matches and locking
    // cannot draw it; an app with the pictures permission calls os.wallpaper.refresh() to rebuild from the wallpaper
    // already set, and one without it is refused.
    {
        mkdir("/sdcard/pictures", 0755);
        mkdir("/sdcard/pictures/锁屏", 0755);
        const char* wp = "/sdcard/pictures/锁屏/一句话.png";
        const char* srcs[] = {PKGS "/pics/pic-1.png", PKGS "/pics/pic-3.png"};
        for (int k = 0; k < 2; k++) {
            FILE* in = fopen(srcs[k], "rb");
            FILE* out = fopen(wp, "wb");
            char buf[4096];
            size_t n;
            while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
            if (in) fclose(in);
            if (out) fclose(out);
            if (k) break;
            const tos_net_config_t c = {.wallpaper = "锁屏/一句话.png", .lock_idle = -1, .lock_mode = -1};
            tos_net_configure(&c);
            check("the app's picture becomes the wallpaper", tos_ui_wallpaper_build(wp) && tos_ui_draw_wallpaper(wp));
        }
        check("overwriting the picture leaves the cache stale", !tos_ui_draw_wallpaper(wp));
        put_inbox("demo.wallnoperm.tpk");
        put_inbox("demo.wallrefresh.tpk");
        launcher();
        if (tos_ui_has_text("知道了")) tap_text("知道了");
        open_app("demo.wallnoperm");
        check("refresh without the pictures permission is refused", tos_ui_has_text("refused"));
        check("a refused refresh leaves the cache alone", !tos_ui_draw_wallpaper(wp));
        open_app("demo.wallrefresh");
        check("refresh with the pictures permission rebuilds the cache", tos_ui_has_text("refresh true"));
        check("the lock draws the new picture after refresh", tos_ui_draw_wallpaper(wp));
        {
            // 铺满时左右各裁掉原图约 37 列：旧图（条纹宽 12）左边一开始是黑条，新图（条纹宽 60）一开始是白的。/ Filling
            // crops about 37 source columns off each side: the old picture (12-wide stripes) starts with a black stripe
            // at the left, the new one (60-wide) with white.
            int dark = 0;
            for (int x = 0; x < W / 20; x++) dark += fb_px(x, 1) < 0x80;
            check("the redrawn wallpaper is the new picture", dark < W / 80);
        }
        const tos_net_config_t none = {.wallpaper = "", .lock_idle = -1, .lock_mode = -1};
        tos_net_configure(&none);
        open_app("demo.wallrefresh");
        check("refresh with no wallpaper set returns false", tos_ui_has_text("refresh false"));
        // 普通 JPEG 边解边写（只留几十行滚动缓冲）：大竖图（解码时缩小）、横图（左右裁得多、4:4:4）、小图（放大），
        // 写出的缓存和整屏缓冲那条路逐字节一样。/ Baseline JPEG written while decoding (only a few dozen rolling rows):
        // a large portrait (scaled down while decoding), a landscape (heavy side crop, 4:4:4) and a small one
        // (enlarged) each write a cache byte-identical to the full-screen buffer path.
        {
            const char* jpgs[] = {"wall-tall.jpg", "wall-wide.jpg", "wall-small.jpg"};
            const char* jp = "/sdcard/pictures/锁屏/stream.jpg";
            for (int k = 0; k < 3; k++) {
                char from[160];
                snprintf(from, sizeof(from), "tools/render/fixtures/%s", jpgs[k]);
                FILE* in = fopen(from, "rb");
                FILE* out = fopen(jp, "wb");
                char buf[4096];
                size_t n;
                while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
                if (in) fclose(in);
                if (out) fclose(out);
                static uint8_t a[700 * 1300], b[700 * 1300];
                size_t na = 0, nb = 0;
                tos_wall_skip_stream = true;
                const bool whole = tos_ui_wallpaper_rebuild(jp);
                FILE* f = fopen("/sdcard/TreaderOS/wallpaper.tws", "rb");
                if (f) {
                    na = fread(a, 1, sizeof(a), f);
                    fclose(f);
                }
                tos_wall_skip_stream = false;
                tos_wall_last_streamed = false;
                const bool streamed = tos_ui_wallpaper_rebuild(jp);
                f = fopen("/sdcard/TreaderOS/wallpaper.tws", "rb");
                if (f) {
                    nb = fread(b, 1, sizeof(b), f);
                    fclose(f);
                }
                char what[160];
                snprintf(what, sizeof(what), "%s is written while decoding", jpgs[k]);
                check(what, whole && streamed && tos_wall_last_streamed);
                snprintf(what, sizeof(what), "%s: the streamed cache matches the buffered one", jpgs[k]);
                check(what, na > 1000 && na == nb && !memcmp(a, b, na));
            }
            check("a PNG is not streamed and still builds", tos_ui_wallpaper_rebuild(wp) && !tos_wall_last_streamed);
            remove(jp);
        }
        launcher();
        // 卸掉两个测试应用，免得把后面桌面测试要找的图标挤到第二页。/ Remove both test apps so they do not push the
        // icons the launcher test looks for onto page 2.
        tos_pkg_uninstall("demo.wallrefresh", false);
        tos_pkg_uninstall("demo.wallnoperm", false);
        tos_js_refresh_apps();
        launcher();
        remove(wp);
        rmdir("/sdcard/pictures/锁屏");
    }

    // 桌面：大图标网格和底栏；设置 › 桌面 › 桌面排列把一个应用往前挪，桌面跟着变。/ Launcher: the icon grid and the dock;
    // Settings › Home › Home layout moves an app forward and the launcher follows.
    {
        launcher();
        shot("launcher_home");
        int ax, ay, bx, by;
        check("the dock has Wi-Fi, apps and settings",
              tos_ui_find_text("Wi-Fi", &ax, &ay) && tos_ui_find_text("应用", &bx, &by) && ax < bx && ay > H * 3 / 4);
        check("icons show on the launcher", tos_ui_find_text("书架", &ax, &ay) && tos_ui_find_text("漫画", &bx, &by));
        const bool books_first = ay < by || (ay == by && ax < bx);
        tap_text("设置");
        tap_find("桌面排列");
        shot("launcher_order");
        // 排列页按页显示：翻到那一行所在的页。/ The order page is paged: turn to the row's page.
        for (int i = 0; i < 4 && !tos_ui_find_text(books_first ? "漫画" : "书架", &ax, &ay); i++) tos_ui_turn(1);
        tap_text(books_first ? "漫画" : "书架");
        check("moving opens a dialog", tos_ui_find_text("往前", &ax, &ay));
        for (int i = 0; i < 12; i++) tap_text("往前");
        shot("launcher_order_moving");
        tap_text("好了");
        check("the order is saved", file_has(ROOT "/os.launcher/data/store.json", "\"order\""));
        launcher();
        int cx, cy, dx, dy;
        tos_ui_find_text("书架", &cx, &cy);
        tos_ui_find_text("漫画", &dx, &dy);
        const bool books_first_now = cy < dy || (cy == dy && cx < dx);
        check("the launcher follows the new order", books_first_now != books_first);
        shot("launcher_home_reordered");
    }

    // 最近用过（右键）：打开过的应用按新到旧列出、不含桌面；之前用过又卸掉的（Crashy）不出现；再卸一个刚用过的
    // 也马上消失。阅读页按 Home 关掉时位置照样交给应用。/ Recent apps (the right key): opened apps newest first,
    // never the launcher; one used and then uninstalled earlier (Crashy) is absent, and uninstalling one just used makes
    // it vanish at once. Closing the reading page with Home still hands the position to the app.
    {
        open_app("library.todo");
        open_app("demo.counter");
        tos_js_set_start_page("recents");
        launcher();
        shot("launcher_recents");
        int rx, ry, sx, sy;
        check("recents lists the opened apps newest first", tos_ui_find_text("计数器", &rx, &ry) &&
                                                                tos_ui_find_text("待办", &sx, &sy) &&
                                                                (ry < sy || (ry == sy && rx < sx)));
        check("an uninstalled app is not in recents", !tos_ui_find_text("Test", &rx, &ry));
        check("the launcher is not in recents", !tos_ui_find_text("桌面", &rx, &ry));
        tos_pkg_uninstall("demo.counter", true);
        tos_js_refresh_apps();
        tos_js_set_start_page("recents");
        launcher();
        check("uninstalling drops the app from recents at once",
              !tos_ui_find_text("计数器", &rx, &ry) && tos_ui_find_text("待办", &sx, &sy));
        tap_text("待办");
        check("a recent app opens", on("library.todo"));
        launcher();
        check("the next launcher opening starts on home", !tos_ui_find_text("清空最近", &rx, &ry));
        put_inbox("demo.counter-1.0.0.tpk");
        launcher();
        tap_text("知道了");
        tos_js_set_start_page("recents");
        launcher();
        check("a reinstalled app is not back in recents until opened", !tos_ui_find_text("计数器", &rx, &ry));
    }

    // 图库：相册和缩略图；点一张整屏看、左右翻同一相册；按住一张问要不要设成锁屏壁纸，点“设为壁纸”系统存好。
    // Gallery: albums and thumbnails; a tap views full screen, turning through the album; holding one asks about the
    // lock wallpaper and "设为壁纸" makes the system save it.
    {
        mkdir("/sdcard/pictures", 0755);
        mkdir("/sdcard/pictures/图库测试", 0755);
        for (int i = 1; i <= 3; i++) {
            char from[128], to[128];
            snprintf(from, sizeof(from), "build/tpk-test/pics/pic-%d.png", i);
            snprintf(to, sizeof(to), "/sdcard/pictures/图库测试/pic-%d.png", i);
            FILE* in = fopen(from, "rb");
            FILE* out = fopen(to, "wb");
            char buf[4096];
            size_t n;
            while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
            if (in) fclose(in);
            if (out) fclose(out);
        }
        // 另一个相册：大小写混着的名字（后面用）。/ Another album with mixed-case names (used later).
        mkdir("/sdcard/pictures/大小写", 0755);
        static const char* const mixed[] = {"zz.png", "IMG_1.png", "image(3).png"};
        for (int i = 0; i < 3; i++) {
            char from[128], to[128];
            snprintf(from, sizeof(from), "build/tpk-test/pics/pic-%d.png", i + 1);
            snprintf(to, sizeof(to), "/sdcard/pictures/大小写/%s", mixed[i]);
            FILE* in = fopen(from, "rb");
            FILE* out = fopen(to, "wb");
            char buf[4096];
            size_t n;
            while (in && out && (n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
            if (in) fclose(in);
            if (out) fclose(out);
        }
        put_inbox("library.pictures-current.tpk");
        // 卡上缩略图缓存：测试图很小解得快，门槛降到 0 让每张都存。/ The card thumbnail cache: the test pictures
        // decode fast, so the threshold drops to 0 and every one is stored.
        ticon_thumb_save_ms(0);
        remove("/sdcard/TreaderOS/thumbs.pack.0");
        remove("/sdcard/TreaderOS/thumbs.pack.1");
        tos_pack_recheck();
        launcher();
        tap_text("知道了");
        open_app("library.pictures");
        check("gallery opens", on("library.pictures"));
        shot("gallery_albums");
        tap_text("图库测试");
        shot("gallery_album");
        {
            static uint8_t drawn[W * H / 2];
            memcpy(drawn, host_fb(), sizeof(drawn));
            check("thumbnail cache: nothing is written while drawing", !exists("/sdcard/TreaderOS/thumbs.pack.0"));
            int saved = 0;
            while (tos_ui_thumbs_idle()) saved++;
            check("thumbnail cache: idle passes write them one at a time", saved >= 3 && !tos_ui_thumbs_idle());
            check("thumbnail cache: they go into TreaderOS/thumbs.pack", exists("/sdcard/TreaderOS/thumbs.pack.0"));
            // 原图换成同样大小的乱码、修改时间不变：只有从缓存画才画得出来，而且要逐像素一样。/ The original replaced
            // by junk of the same size with the same mtime: only the cache can draw it, and pixel for pixel the same.
            const char* pic = "build/sdcard/pictures/图库测试/pic-1.png";
            struct stat st0;
            size_t n = 0;
            uint8_t* orig = read_bin(pic, &n);
            const bool got = orig && n && stat(pic, &st0) == 0;
            if (got) {
                uint8_t* junk = malloc(n);
                memset(junk, 0x5A, n);
                write_bin(pic, junk, n);
                free(junk);
                struct timespec ts[2] = {{st0.st_atime, 0}, {st0.st_mtime, 0}};
                utimensat(AT_FDCWD, pic, ts, 0);
            }
            ticon_flush_thumbs();
            tos_ui_redraw(TOS_REFRESH_GC16);
            check("thumbnail cache: a flushed grid redraws from the card identically",
                  got && !memcmp(drawn, host_fb(), sizeof(drawn)));
            check("thumbnail cache: hits from the current segment are not written again", !tos_ui_thumbs_idle());
            // 修改时间变了：认不出来，要重新解（乱码解不开，画面就不一样了）。/ A changed mtime is not recognised and
            // decodes again (the junk will not decode, so the screen differs).
            if (got) {
                struct timespec ts[2] = {{st0.st_atime, 0}, {st0.st_mtime + 10, 0}};
                utimensat(AT_FDCWD, pic, ts, 0);
            }
            ticon_flush_thumbs();
            tos_ui_redraw(TOS_REFRESH_GC16);
            check("thumbnail cache: a changed original is not taken from the cache", memcmp(drawn, host_fb(), sizeof(drawn)));
            if (got) write_bin(pic, orig, n);
            free(orig);
            ticon_flush_thumbs();
            tos_ui_redraw(TOS_REFRESH_GC16);
            while (tos_ui_thumbs_idle()) {}
        }
        tap_text("pic-2");
        check("a picture opens full screen", tos_ui_read_active() && tos_ui_read_position().offset == 1);
        tos_ui_turn(1);
        check("turning goes to the next picture in the album", tos_ui_read_position().offset == 2);
        tos_ui_press(W / 2, H / 3);
        tos_present_t hp = tos_ui_read_hold();
        shot("gallery_hold");
        check("holding a picture opens the menu", hp.mode != TOS_REFRESH_NONE);
        tos_present_t o;
        tos_ui_release(true, &o);
        check("the held press turns no page", tos_ui_read_position().offset == 2);
        tap_xy(413, 1108);   // 设为锁屏 / Set as lock wallpaper
        tos_net_status_t st;
        tos_net_status(&st);
        check("set as wallpaper saves it", !strcmp(st.wallpaper, "图库测试/pic-3.png"));
        shot("gallery_wallpaper_set");
        // 设为桌面（0.0.37 起）：系统存进设置、做好桌面背景缓存。/ Set as desktop (firmware 0.0.37+): the system saves it and
        // builds the desktop cache.
        tos_ui_press(W / 2, H / 3);
        tos_ui_read_hold();
        tos_ui_release(true, &o);
        tap_xy(556, 1108);   // 设为桌面 / Set as desktop
        tos_net_status(&st);
        check("set as desktop saves it", !strcmp(st.desktop, "图库测试/pic-3.png"));
        check("set as desktop builds the desktop cache", exists("/sdcard/TreaderOS/desktop.tws"));
        shot("gallery_desktop_set");
        // 删除：菜单 → 确认 → 删掉第三张、停在第二张；它是壁纸，壁纸跟着清掉。/ Delete: menu, confirm, the third
        // picture goes and the second shows; it was the wallpaper, so the wallpaper clears too.
        tos_ui_press(W / 2, H / 3);
        tos_ui_read_hold();
        tos_ui_release(true, &o);
        tap_xy(270, 1108);   // 删除 / Delete
        shot("gallery_delete_confirm");
        check("delete asks first", exists("/sdcard/pictures/图库测试/pic-3.png"));
        tap_xy(485, 1108);   // 确认删除 / Confirm
        check("confirming deletes the picture", !exists("/sdcard/pictures/图库测试/pic-3.png"));
        check("the viewer moves to the remaining picture", tos_ui_read_active() && tos_ui_read_position().offset == 1);
        tos_net_status(&st);
        check("deleting the wallpaper picture clears the wallpaper", !st.wallpaper[0]);
        check("deleting the desktop picture clears the desktop background", !st.desktop[0]);
        shot("gallery_deleted");
        // 取消删除不删。/ Cancelling a delete keeps the picture.
        tos_ui_press(W / 2, H / 3);
        tos_ui_read_hold();
        tos_ui_release(true, &o);
        tap_xy(270, 1108);
        tap_xy(199, 1108);   // 取消 / Cancel
        check("cancel keeps the picture", exists("/sdcard/pictures/图库测试/pic-2.png") && tos_ui_read_active());
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        check("leaving the picture returns to the album", !tos_ui_read_active() && on("library.pictures"));
        int gx, gy;
        check("the album lists what is left", tos_ui_find_text("pic-2", &gx, &gy) && !tos_ui_find_text("pic-3", &gx, &gy));
        // 大小写混着的名字：缩略图的顺序要和系统看图的一样（不分大小写的自然顺序），点哪张开哪张。/ Mixed-case names:
        // the thumbnails follow the viewer's order (natural, ignoring case), so a tap opens that very picture.
        tap_xy(40, 50);
        settle_net();
        tap_text("大小写");
        tap_text("image(3)");
        char cur[400] = "";
        tos_ui_read_picture(cur, sizeof(cur));
        check("a mixed-case thumbnail opens that picture", !strcmp(cur, "/sdcard/pictures/大小写/image(3).png"));
        tap_xy(W / 2, H / 2);
        tap_xy(40, 50);
        settle_net();
        for (int i = 0; i < 3; i++) {
            char to[128];
            snprintf(to, sizeof(to), "/sdcard/pictures/大小写/%s", mixed[i]);
            remove(to);
        }
        rmdir("/sdcard/pictures/大小写");
        const tos_net_config_t clear = {.wallpaper = "", .lock_idle = -1, .lock_mode = -1};
        tos_net_configure(&clear);
        for (int i = 1; i <= 3; i++) {
            char to[128];
            snprintf(to, sizeof(to), "/sdcard/pictures/图库测试/pic-%d.png", i);
            remove(to);
        }
        rmdir("/sdcard/pictures/图库测试");
    }

    // Wi-Fi 传文件（ui.transfer）：书架开“Wi-Fi 传书”，只开 books/、收 TXT / EPUB；收到文件状态跟着变；点“停止”
    // 关页、停服务，书架拿到收了几个。桌面“Wi-Fi 安装”开 Apps/.inbox；Wi-Fi 连不上自动改开热点（两个码）。
    // Wi-Fi transfer (ui.transfer): Books opens "Wi-Fi 传书" with books/ only, taking TXT / EPUB; the status follows
    // arrivals; "停止" closes the page, stops the service and Books learns how many came. The launcher's "Wi-Fi 安装"
    // opens Apps/.inbox; when Wi-Fi fails it falls back to the hotspot (two codes).
    {
        open_app("library.books");
        tap_text("Wi-Fi 传书");
        settle_net();
        check("the transfer page opens", tos_ui_xfer_active());
        check("books opens books/ for TXT and EPUB",
              g_xfer_n == 1 && !strcmp(g_xfer_folders[0].dir, "/sdcard/books") && !strcmp(g_xfer_folders[0].exts, ".txt .epub"));
        check("the transfer service is on", tos_transfer_active());
        xfer_stub_received("新书.txt");
        usleep(600 * 1000);
        settle_net();
        shot("transfer_books");
        tap_xy(W / 2, H - 86);   // 停止 / Stop
        settle_net();
        check("stop closes the page and the service", !tos_ui_xfer_active() && !tos_transfer_active() && on("library.books"));
        int nx, ny;
        check("the app learns how many arrived", tos_ui_find_text("收到 1 本书", &nx, &ny) || file_has(ROOT "/library.books/data/store.json", "pos"));
        shot("transfer_books_after");

        launcher();
        tap_text("应用");
        g_net_wifi_fails = true;
        tap_text("Wi-Fi 安装");
        settle_net();
        settle_net();
        check("Wi-Fi install opens the inbox", g_xfer_n == 1 && !strcmp(g_xfer_folders[0].dir, "/sdcard/Apps/.inbox"));
        check("failing Wi-Fi falls back to the hotspot", tos_ui_xfer_active() && tos_transfer_active());
        shot("transfer_hotspot");
        tos_present_t xo = tos_ui_xfer_close();
        (void)xo;
        tos_js_event((tos_event_t){TOS_H_XFER_STOP, 0});
        pump();
        settle_net();
        check("closing with Back stops the service", !tos_transfer_active() && on("os.launcher"));
        g_net_wifi_fails = false;
    }

    // 文件管理：从卡根开始看；选择 → 复制一个文件夹 → 回到根粘贴（后台复制完）；再选中删掉（先确认）。
    // Files: browse from the card root; select, copy a folder, paste it at the root (copied in the background), then
    // delete it (after a confirmation).
    {
        mkdir("/sdcard/fm", 0755);
        mkdir("/sdcard/fm/sub", 0755);
        FILE* f = fopen("/sdcard/fm/sub/b.txt", "w");
        for (int i = 0; f && i < 4000; i++) fputs("文件管理复制测试。\n", f);
        if (f) fclose(f);
        put_inbox("library.files-current.tpk");
        launcher();
        tap_text("知道了");
        open_app("library.files");
        check("files opens at the card root", on("library.files"));
        shot("files_root");
        tap_text("fm");
        tap_text("选择");
        tap_text("sub");
        shot("files_pick");
        tap_text("复制");
        tos_js_event((tos_event_t){TOS_H_BACK, 0});
        pump();
        tap_text("粘贴到这里");
        for (int i = 0; i < 20; i++) settle_net();
        shot("files_pasted");
        struct stat a, b;
        check("paste copies the folder with its file", stat("/sdcard/sub/b.txt", &a) == 0 &&
                                                          stat("/sdcard/fm/sub/b.txt", &b) == 0 && a.st_size == b.st_size);
        tap_text("选择");
        tap_text("sub");
        tap_text("删除");
        check("delete asks first", exists("/sdcard/sub/b.txt"));
        shot("files_delete_confirm");
        tap_text("删除");
        for (int i = 0; i < 20; i++) settle_net();
        check("delete removes the folder and its contents", !exists("/sdcard/sub") && exists("/sdcard/fm/sub/b.txt"));
        shot("files_deleted");
        // 一个文件夹几百个文件：能打开，按自然顺序列出（第一页是 p1、p2……，不是 p1、p10、p100）。/ A folder with
        // hundreds of files opens in natural order (page one is p1, p2..., not p1, p10, p100).
        {
            mkdir("/sdcard/fm/0many", 0755);
            char mf[64];
            for (int i = 1; i <= 300; i++) {
                snprintf(mf, sizeof(mf), "/sdcard/fm/0many/p%d.txt", i);
                FILE* m = fopen(mf, "w");
                if (m) fclose(m);
            }
            int sx, sy;
            if (tos_ui_find_text("完成", &sx, &sy)) tap_text("完成");   // 退出选择模式 / Leave selection mode
            tap_text("fm");
            tap_text("0many");
            int ax, ay, bx, by;
            check("a folder with 300 files opens in natural order", on("library.files") &&
                  tos_ui_find_text("p1.txt", &ax, &ay) && tos_ui_find_text("p2.txt", &bx, &by) && ay < by);
            for (int i = 1; i <= 300; i++) {
                snprintf(mf, sizeof(mf), "/sdcard/fm/0many/p%d.txt", i);
                remove(mf);
            }
            rmdir("/sdcard/fm/0many");
        }
        remove("/sdcard/fm/sub/b.txt");
        rmdir("/sdcard/fm/sub");
        rmdir("/sdcard/fm");
    }

    // 渐进式 JPEG：内存够的（600×800）整张解开、只要灰度；太大的（1080×1440，电脑上按 4 MB 上限）解不开，原因里写清
    // 尺寸和“渐进式”。/ Progressive JPEG: one that fits (600x800) decodes whole in gray; a too-large one (1080x1440 against
    // the 4 MB host cap) is refused with the size and "progressive" in the reason.
    {
        check("a small progressive JPEG decodes", tos_ui_draw_picture("tools/render/fixtures/progressive-small.jpg"));
        shot("progressive_small");
        check("a large progressive JPEG is refused", !tos_ui_draw_picture("tools/render/fixtures/progressive.jpg"));
        printf("      reason: %s\n", book_image_last_error());
        check("the reason names the size", strstr(book_image_last_error(), "1080") && strstr(book_image_last_error(), "渐进式"));
    }

    // 开机画面：编进固件的那张能解开、铺满整屏。/ Boot splash: the one built into the firmware decodes and fills the
    // screen.
    {
        char* png = slurp("main/assets/splash.png");
        FILE* f = fopen("main/assets/splash.png", "rb");
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fclose(f);
        check("the boot splash decodes", tos_ui_draw_picture_mem((const uint8_t*)png, (size_t)n));
        shot("boot_splash");
        free(png);
    }

    lang_checks();

    // 卸载（保留数据）。/ Uninstall, keeping data.
    tos_pkg_uninstall("library.todo", true);
    tos_js_refresh_apps();
    check("uninstall removes the code and keeps the data",
          !tos_js_find("library.todo") && !exists(ROOT "/library.todo/code") && exists(ROOT "/library.todo/data/store.json"));

    bt_settings_checks(builtin, 1);
    tos_js_stop();
    printf("apps: %d need a look\n", s_bad);
    return s_bad ? 1 : 0;
}
