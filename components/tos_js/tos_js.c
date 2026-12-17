/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：JS 运行时实现。QuickJS 的分配全部落在打开应用时划出的那一块里（设备上用 multi_heap 管理），
 * 每次从 C 进 JS 都设一个截止时间，中断回调到点就打断。JS 交出的积木对象在这里转成 tos_ui 的树，
 * 里面的函数登记成编号，触摸事件按编号回调。
 *
 * English: JS runtime. Every QuickJS allocation lands in the block carved at launch (managed by multi_heap on the
 * device); each entry from C into JS sets a deadline that the interrupt callback enforces. Block objects from JS
 * become tos_ui trees here, with their functions registered as ids that touch events call back.
 *
 * 冻结：一次只有一个运行时；应用拿不到文件系统、网络和其他应用的数据，只有 ui / timer / storage / os / console。
 * Frozen: one runtime at a time; apps get no file system, network or other apps' data — only ui / timer / storage /
 * os / console.
 */

#include "tos_js.h"
#include "tos_i18n.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pinyin_ime.h"
#include "tos_bt.h"
#include "quickjs.h"
#include "tos_json.h"
#include "tos_net.h"
#include "tos_ota.h"
#include "ttf_font.h"
#include "tos_time.h"
#include "tos_pack.h"
#include "tos_pkg.h"
#include "tos_transfer.h"
#include "book_epub.h"
#include "book_image.h"
#include "zip_reader.h"
#include "tos_monitor.h"

// main/lock_pin.c 的锁屏密码接口（tos_js 只声明）。/ Lock-screen PIN API from main/lock_pin.c.
bool tos_lock_pin_enabled(void);
bool tos_lock_pin_verify(const char* pin);
bool tos_lock_pin_set(const char* old_pin, const char* new_pin);

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "ff.h"
#include "multi_heap.h"
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#define malloc_usable_size(p) malloc_size(p)
#else
#include <malloc.h>
#endif

#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif

static const char* TAG = "tos_js";

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ---- JS 堆 / JS heap ---- */

static size_t s_heap_size;
#ifdef ESP_PLATFORM
static void* s_block;
static multi_heap_handle_t s_heap;

static void* h_malloc(void* o, size_t n) { return multi_heap_malloc(s_heap, n ? n : 1); }
static void* h_calloc(void* o, size_t c, size_t n) {
    if (n && c > SIZE_MAX / n) return NULL;
    const size_t bytes = c * n;
    void* p = multi_heap_malloc(s_heap, bytes > 0 ? bytes : 1);
    if (p) memset(p, 0, bytes);
    return p;
}
static void h_free(void* o, void* p) {
    if (p) multi_heap_free(s_heap, p);
}
static void* h_realloc(void* o, void* p, size_t n) { return multi_heap_realloc(s_heap, p, n); }
static size_t h_usable(const void* p) { return p ? multi_heap_get_allocated_size(s_heap, (void*)p) : 0; }

// 应用区：开机划出的一整块，每个应用的 JS 堆都在它开头重新登记，退出时什么都不用还，也就不会碎。
// The app area: one block carved at boot; each app's JS heap is registered afresh at its start, so nothing is freed on
// exit and nothing fragments.
static void* s_arena;
static size_t s_arena_size;

bool tos_js_reserve_area(size_t bytes) {
    if (s_arena) return true;
    s_arena = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_arena) return false;
    s_arena_size = bytes;
    return true;
}
size_t tos_js_area_size(void) { return s_arena_size; }

// 应用区里 JS 堆后面剩下的那段：给系统组件（拼音词库等）用，跟 JS 堆一起在每个应用开始时重新登记。
// The rest of the app area after the JS heap: for system components (the pinyin lexicon and so on), registered afresh
// with the JS heap at each app's start.
static multi_heap_handle_t s_native;

void* tos_js_native_calloc(size_t n) {
    void* p = s_native ? multi_heap_malloc(s_native, n ? n : 1) : NULL;
    if (p) memset(p, 0, n);
    return p;
}
void tos_js_native_free(void* p) {
    if (p && s_native) multi_heap_free(s_native, p);
}
size_t tos_js_native_free_bytes(void) { return s_native ? multi_heap_free_size(s_native) : 0; }

static bool heap_open(size_t bytes) {
    s_native = NULL;
    if (s_arena) {
        if (bytes > s_arena_size) bytes = s_arena_size;
        bytes = (bytes + 15) & ~(size_t)15;
        s_block = s_arena;
        if (s_arena_size > bytes + 64 * 1024)
            s_native = multi_heap_register((uint8_t*)s_arena + bytes, s_arena_size - bytes);
    } else {
        s_block = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_block) return false;
    }
    s_heap = multi_heap_register(s_block, bytes);
    if (!s_heap) {
        if (s_block != s_arena) heap_caps_free(s_block);
        s_block = NULL;
        return false;
    }
    s_heap_size = bytes;
    return true;
}
static void heap_close(void) {
    // 桌面背景放在原生区里，原生区要作废了。/ The desktop background lives in the native area, which is about to go.
    tos_ui_desktop_release();
    s_native = NULL;
    if (s_block != s_arena) heap_caps_free(s_block);
    s_block = NULL;
    s_heap = NULL;
    s_heap_size = 0;
}
static size_t heap_used(void) {
    multi_heap_info_t i;
    multi_heap_get_info(s_heap, &i);
    return i.total_allocated_bytes;
}
static size_t heap_peak(void) {
    multi_heap_info_t i;
    multi_heap_get_info(s_heap, &i);
    return s_heap_size - i.minimum_free_bytes;
}
#else
// 电脑上：直接 malloc，记总量和峰值，超过上限就当分配失败。/ Host: plain malloc with a running total and peak;
// going over the size counts as a failed allocation.
static size_t s_used, s_peak;
static void count(long d) {
    s_used += d;
    if (s_used > s_peak) s_peak = s_used;
}
static void* h_malloc(void* o, size_t n) {
    if (s_used + n > s_heap_size) return NULL;
    void* p = malloc(n ? n : 1);
    if (p) count((long)malloc_usable_size(p));
    return p;
}
static void* h_calloc(void* o, size_t c, size_t n) {
    void* p = h_malloc(o, c * n);
    if (p) memset(p, 0, c * n);
    return p;
}
static void h_free(void* o, void* p) {
    if (!p) return;
    count(-(long)malloc_usable_size(p));
    free(p);
}
static void* h_realloc(void* o, void* p, size_t n) {
    const size_t old = p ? malloc_usable_size(p) : 0;
    if (s_used - old + n > s_heap_size) return NULL;
    void* q = realloc(p, n);
    if (q) count((long)malloc_usable_size(q) - (long)old);
    return q;
}
static size_t h_usable(const void* p) { return p ? malloc_usable_size((void*)p) : 0; }
static size_t s_arena_size;
bool tos_js_reserve_area(size_t bytes) {
    s_arena_size = bytes;
    return true;
}
size_t tos_js_area_size(void) { return s_arena_size; }
static bool heap_open(size_t bytes) {
    if (s_arena_size && bytes > s_arena_size) bytes = s_arena_size;
    s_heap_size = bytes;
    s_used = s_peak = 0;
    return true;
}
static void heap_close(void) {
    tos_ui_desktop_release();
    s_heap_size = 0;
}
// 电脑上系统组件直接用 calloc。/ On the host, system components use calloc directly.
void* tos_js_native_calloc(size_t n) { return calloc(n ? n : 1, 1); }
void tos_js_native_free(void* p) { free(p); }
size_t tos_js_native_free_bytes(void) { return s_arena_size > s_heap_size ? s_arena_size - s_heap_size : 0; }
static size_t heap_used(void) { return s_used; }
static size_t heap_peak(void) { return s_peak; }
#endif

static const JSMallocFunctions MALLOC = {h_calloc, h_malloc, h_free, h_realloc, h_usable};

/* ---- 状态 / State ---- */

static const tos_js_app_t* s_catalog;
static int s_catalog_n;
// 每个应用一个文件夹：<根>/<应用 id>/，数据在其中的 data/。/ One folder per app: <root>/<app id>/, with its data
// under data/.
static const char* s_data_root = "/sdcard/Apps";

static JSRuntime* s_rt;
static JSContext* s_ctx;
static const tos_js_app_t* s_app;
static const tos_js_app_t* s_switch;
static int64_t s_deadline;
static bool s_timed_out;
static int64_t s_launch_ms;
static int64_t s_started_ms;   // 应用开始运行的时刻，试用期用 / When the app started, for its trial
static bool s_confirmed;       // 试用期已经确认过 / Trial already confirmed
static void confirm_now(void);

static tos_tree_t* s_pending;
static tos_commit_t s_pending_how;
static char s_last_title[96];
static bool s_first_render;

static JSValue s_store;      // storage 的内容 / storage contents
static tos_sys_t s_system;   // 等主循环执行的系统动作 / System action waiting for the main loop
static JSValue s_on_back;    // app.onBack
static JSValue s_on_key;     // app.onKey
static JSValue s_kbd_fn = JS_UNDEFINED;
// ui.keyboard 的 Promise：resolve 函数，和等主循环打开的键盘参数。/ ui.keyboard's Promise: its resolve function and the
// keyboard options waiting for the main loop to open it.
static JSValue s_kbd_resolve = JS_UNDEFINED;
static tos_js_kbd_req_t s_kbd_req;
static bool s_kbd_req_on;
// ui.read：Promise 的 resolve、onProgress 回调和等主循环打开的阅读页参数。/ ui.read: the Promise's resolve, the
// onProgress callback and the reading-page options waiting for the main loop.
static JSValue s_read_resolve = JS_UNDEFINED;
static JSValue s_read_progress = JS_UNDEFINED;
static tos_js_read_req_t s_read_req;
static bool s_read_req_on;   // 键盘确定后要调的 onSubmit / onSubmit to call on keyboard Go

// 点按回调：一次 render 里的函数，按编号存。放在 PSRAM，可以多放：以前 160 个，书多了后面的书点不开。
// Tap callbacks: the functions of one render, stored by id. They live in PSRAM so there can be many: 160 used to leave
// the later books of a big shelf untappable.
#define MAX_HANDLERS 1024
typedef enum { HK_TAP, HK_INDEX, HK_TOGGLE, HK_INPUT, HK_POINT, HK_FRAME } hkind_t;
typedef struct {
    JSValue fn;
    hkind_t kind;
    int value;
} handler_t;
EXT_RAM_BSS_ATTR static handler_t s_handlers[MAX_HANDLERS];
EXT_RAM_BSS_ATTR static handler_t s_next_handlers[MAX_HANDLERS];
static int s_handler_n, s_next_handler_n;

// 定时器。/ Timers.
#define MAX_TIMERS 16
typedef struct {
    int id;
    int64_t due;
    int interval;
    JSValue fn;
} jtimer_t;
static jtimer_t s_timers[MAX_TIMERS];
static int s_timer_seq;

void tos_js_set_catalog(const tos_js_app_t* apps, int count) {
    s_catalog = apps;
    s_catalog_n = count;
}

// TF 卡上装的应用。/ Apps installed on the card.
static tos_pkg_app_t s_pkgs[TOS_PKG_MAX_APPS];
static tos_js_app_t s_pkg_apps[TOS_PKG_MAX_APPS];
static int s_pkg_n;

/* ---- 最近用过 / Recent apps ---- */

// 最近打开过的应用（新的在前，不含桌面），只存 id、只在内存里。每次重读应用列表（装、卸、换卡）都把已经不在的
// 去掉，所以卸掉的应用不会再出现在“最近”里。/ Recently opened apps (newest first, launcher excluded), ids only and
// in memory only. Every reread of the app list (install, uninstall, card swap) drops the ones no longer there, so an
// uninstalled app never shows up in Recents again.
#define RECENT_MAX 8
static char s_recent[RECENT_MAX][65];
static int s_recent_n;
static char s_start_page[16];

static void recent_remove(const char* id) {
    for (int i = 0; i < s_recent_n; i++) {
        if (strcmp(s_recent[i], id)) continue;
        memmove(&s_recent[i], &s_recent[i + 1], sizeof(s_recent[0]) * (size_t)(s_recent_n - i - 1));
        s_recent_n--;
        return;
    }
}

static void recent_push(const char* id) {
    recent_remove(id);
    if (s_recent_n == RECENT_MAX) s_recent_n--;
    memmove(&s_recent[1], &s_recent[0], sizeof(s_recent[0]) * (size_t)s_recent_n);
    snprintf(s_recent[0], sizeof(s_recent[0]), "%s", id);
    s_recent_n++;
}

void tos_js_set_start_page(const char* page) { snprintf(s_start_page, sizeof(s_start_page), "%s", page ? page : ""); }
bool tos_js_start_page_home(void) { return !s_start_page[0] || !strcmp(s_start_page, "home"); }

void tos_js_refresh_apps(void) {
    s_pkg_n = tos_pkg_list(s_pkgs, TOS_PKG_MAX_APPS);
    for (int i = 0; i < s_pkg_n; i++)
        s_pkg_apps[i] = (tos_js_app_t){s_pkgs[i].id, s_pkgs[i].name, NULL, (size_t)s_pkgs[i].heap_kb * 1024,
                                       s_pkgs[i].dir, NULL, 0};
    for (int i = s_recent_n - 1; i >= 0; i--)
        if (!tos_js_find(s_recent[i])) recent_remove(s_recent[i]);
}

// 应用列表是缓存的（不每次重扫卡）：试用通过、退回标记清掉时就地改这一条。/ The app list is cached (the card is
// not rescanned each time): when a trial passes or the rolled-back mark clears, update that entry in place.
static void pkg_flags_clear(const char* id, bool trial, bool rolled_back) {
    for (int i = 0; i < s_pkg_n; i++)
        if (!strcmp(s_pkgs[i].id, id)) {
            if (trial) s_pkgs[i].trial = false;
            if (rolled_back) s_pkgs[i].rolled_back = false;
        }
}

static const tos_pkg_app_t* pkg_of(const tos_js_app_t* a) {
    for (int i = 0; a && i < s_pkg_n; i++)
        if (a == &s_pkg_apps[i]) return &s_pkgs[i];
    return NULL;
}

const tos_js_app_t* tos_js_find(const char* id) {
    for (int i = 0; i < s_catalog_n; i++)
        if (!strcmp(s_catalog[i].id, id)) return &s_catalog[i];
    for (int i = 0; i < s_pkg_n; i++)
        if (!strcmp(s_pkg_apps[i].id, id)) return &s_pkg_apps[i];
    return NULL;
}

void tos_js_set_data_root(const char* dir) { s_data_root = dir; }
const tos_js_app_t* tos_js_current(void) { return s_app; }

/* ---- 进出 JS / Entering JS ---- */

static int on_interrupt(JSContext* c, void* opaque) {
    if (s_deadline && now_ms() > s_deadline) {
        s_timed_out = true;
        return 1;
    }
    return 0;
}

static int64_t s_entered;

static void enter(void) {
    s_entered = now_ms();
    s_deadline = s_entered + TOS_JS_SLICE_MS;
    s_timed_out = false;
}

static void quit_to_launcher(const char* why) {
    ESP_LOGE(TAG, "%s: %s", s_app ? s_app->id : "?", why);
    // 试用期内的新版本崩溃：记一次，满两次退回上一版。/ A new version crashing on trial: count it; two roll back.
    if (pkg_of(s_app) && tos_pkg_crashed(s_app->id)) tos_js_refresh_apps();
    if (s_catalog_n > 0 && s_app != &s_catalog[0]) s_switch = &s_catalog[0];
}

static void log_exception(void) {
    JSValue e = JS_GetException(s_ctx);
    const char* msg = JS_ToCString(s_ctx, e);
    JSValue st = JS_IsError(e) ? JS_GetPropertyStr(s_ctx, e, "stack") : JS_UNDEFINED;
    const char* stack = JS_IsUndefined(st) ? NULL : JS_ToCString(s_ctx, st);
    ESP_LOGE(TAG, "uncaught: %s%s%s", msg ? msg : "?", stack ? "\n" : "", stack ? stack : "");
    if (stack) JS_FreeCString(s_ctx, stack);
    if (msg) JS_FreeCString(s_ctx, msg);
    JS_FreeValue(s_ctx, st);
    JS_FreeValue(s_ctx, e);
}

static void run_jobs(void) {
    JSContext* c;
    for (int i = 0; i < 64; i++) {
        const int r = JS_ExecutePendingJob(s_rt, &c);
        if (r <= 0) {
            if (r < 0) log_exception();
            break;
        }
    }
}

static void store_flush(void);
static void stat_forget(void);

// 结束一次进入：处理异常、超时、Promise。返回 false 表示应用已经被结束。/ Finish one entry: exceptions, timeouts
// and Promise jobs. False means the app has been ended.
// 垃圾回收的保险。QuickJS 每回收完一次，把下次回收的门槛设成当时用量的 1.5 倍；常驻内存大的应用（常驻 1 MB 多）
// 这个门槛会超过 JS 内存区的容量（容量按物理算，连每块的开销），临时垃圾等不到回收就先把内存区占满，应用内存溢出退出。
// 所以每次回调结束时：内存区用了八成以上就在这里（时限之外）回收一次；门槛高过容量的 88% 就压回来，但至少比现在的
// 用量多 64 KB，免得常驻本身就大的应用每分配一次就回收一次。用量离容量远的应用不受影响。
// A garbage-collection guard. After each collection QuickJS sets the next threshold to 1.5 times the memory in use;
// for an app with a large resident set (over 1 MB) that lands beyond the capacity of the JS heap (physical, with
// per-block overhead), so short-lived garbage fills the heap before any collection and the app quits out of memory. So
// when each entry ends: with the heap over 80% used, collect here (outside the time limit); a threshold above 88% of
// the capacity is pulled back, but kept at least 64 KB above current use so an app whose resident set is itself large
// does not collect on every allocation. Apps far below the capacity are unaffected.
static void gc_guard(void) {
    if (!s_rt || !s_heap_size) return;
    if (heap_used() > s_heap_size / 100 * 80) {
        const int64_t t0 = now_ms();
        JS_RunGC(s_rt);
        ESP_LOGI(TAG, "%s: gc %lld ms, %u KB in use", s_app ? s_app->id : "?", (long long)(now_ms() - t0),
                 (unsigned)(heap_used() / 1024));
    }
    const size_t cap = s_heap_size / 100 * 88, floor_ = heap_used() + 64 * 1024;
    if (JS_GetGCThreshold(s_rt) > cap) JS_SetGCThreshold(s_rt, cap > floor_ ? cap : floor_);
}

static bool leave(JSValue result) {
    bool ok = true;
    if (JS_IsException(result)) {
        log_exception();
        ok = false;
    }
    JS_FreeValue(s_ctx, result);
    if (ok) run_jobs();
    s_deadline = 0;
    // 用了一半以上时限的记一行，查哪个应用快超时。/ Log entries that used over half the limit, to spot apps close to
    // timing out.
    const int64_t used = now_ms() - s_entered;
    if (used > TOS_JS_SLICE_MS / 2) ESP_LOGW(TAG, "%s: one entry took %lld ms", s_app ? s_app->id : "?", (long long)used);
    if (ok) gc_guard();
    // 这次进入里 storage.set 过的，在这里一次写卡，不算进应用的执行时间。/ Whatever storage.set changed during this
    // entry goes to the card once here, outside the app's time limit.
    store_flush();
    if (s_timed_out) {
        quit_to_launcher("no response within the time limit");
        return false;
    }
    if (!ok) quit_to_launcher("script error");
    return ok;
}

static void call0(JSValueConst fn, int argc, JSValueConst* argv) {
    if (!s_ctx || !JS_IsFunction(s_ctx, fn)) return;
    enter();
    leave(JS_Call(s_ctx, fn, JS_UNDEFINED, argc, argv));
}

/* ---- 积木对象 → 树 / Block objects to a tree ---- */

typedef struct {
    tos_tree_t* t;
    bool failed;
} build_t;

static const char* prop_str(build_t* b, JSValueConst o, const char* name) {
    JSValue v = JS_GetPropertyStr(s_ctx, o, name);
    const char* out = NULL;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        const char* s = JS_ToCString(s_ctx, v);
        if (s) {
            out = tos_str(b->t, s);
            JS_FreeCString(s_ctx, s);
        }
    }
    JS_FreeValue(s_ctx, v);
    return out;
}

static int prop_int(JSValueConst o, const char* name, int def) {
    JSValue v = JS_GetPropertyStr(s_ctx, o, name);
    int32_t out = def;
    if (JS_IsBool(v)) out = JS_ToBool(s_ctx, v);
    else if (JS_IsNumber(v)) JS_ToInt32(s_ctx, &out, v);
    JS_FreeValue(s_ctx, v);
    return out;
}

static bool prop_bool(JSValueConst o, const char* name) { return prop_int(o, name, 0) != 0; }

// 把函数属性登记成编号；没有就是 0。/ Register a function property as an id; 0 when absent.
static int prop_fn(JSValueConst o, const char* name, hkind_t kind, int value) {
    JSValue v = JS_GetPropertyStr(s_ctx, o, name);
    if (!JS_IsFunction(s_ctx, v) || s_next_handler_n >= MAX_HANDLERS) {
        JS_FreeValue(s_ctx, v);
        return 0;
    }
    s_next_handlers[s_next_handler_n] = (handler_t){v, kind, value};
    return ++s_next_handler_n;
}

static tos_kind_t kind_of(const char* t) {
    static const struct {
        const char* name;
        tos_kind_t kind;
    } K[] = {
        {"section", TOS_SECTION}, {"tabs", TOS_TABS},       {"row", TOS_ROW},         {"text", TOS_TEXT},
        {"button", TOS_BUTTON},   {"toggle", TOS_TOGGLE},   {"progress", TOS_PROGRESS}, {"input", TOS_INPUT},
        {"grid", TOS_GRID},       {"stack", TOS_STACK},     {"divider", TOS_DIVIDER}, {"spacer", TOS_SPACER},
        {"qr", TOS_QR},           {"apps", TOS_APPS},       {"post", TOS_POST},       {"canvas", TOS_CANVAS},
        {"frame", TOS_FRAME},      {"tarot", TOS_TAROT},     {"profile", TOS_PROFILE},
    };
    for (size_t i = 0; t && i < sizeof(K) / sizeof(K[0]); i++)
        if (!strcmp(t, K[i].name)) return K[i].kind;
    return 0;
}

static bool is_launcher(void);
static bool card_path(JSContext* c, const char* in, char* out, size_t cap);
static void build_block(build_t* b, tos_node_t* parent, JSValueConst o);

// 积木里的图片路径（data: / books: / comics: / pictures:）换成卡上路径；没权限或路径不对就当没有，不抛错。
// app: 是应用自己包里的文件（固件 0.0.11 起，只读、只给积木的图片用），比如 app:assets/sun.png；内置应用没有包，
// 当没有。/ A picture path in a block (data: / books: / comics: / pictures:) mapped to the card; without permission or
// with a bad path it is simply left out, without throwing. app: is a file in the app's own package (from firmware
// 0.0.11, read only and for block pictures only), such as app:assets/sun.png; built-in apps have no package and get
// nothing.
static const char* prop_card_path(build_t* b, JSValueConst o, const char* name) {
    const char* in = prop_str(b, o, name);
    if (!in) return NULL;
    char out[400];
    if (!strncmp(in, "app:", 4)) {
        if (!s_app || !s_app->dir) return NULL;
        // 用 data: 的检查（不许 ..、\、//、太长），再换成包的目录。/ Reuse the data: checks (no .., \, // or overlong
        // paths), then swap in the package folder.
        char probe[200];
        snprintf(probe, sizeof(probe), "data:%s", in + 4);
        if (!card_path(s_ctx, probe, out, sizeof(out))) {
            JS_FreeValue(s_ctx, JS_GetException(s_ctx));
            return NULL;
        }
        const char* rest = in + 4;
        while (*rest == '/') rest++;
        if (!*rest) return NULL;
        snprintf(out, sizeof(out), "%s/%s", s_app->dir, rest);
        return tos_str(b->t, out);
    }
    if (!card_path(s_ctx, in, out, sizeof(out))) {
        JS_FreeValue(s_ctx, JS_GetException(s_ctx));
        return NULL;
    }
    return tos_str(b->t, out);
}

/* ---- 画布 / Canvas ---- */

#define CANVAS_OPS_MAX 2048

static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// 一条指令：{tile, x, y | px, py}、{rect: [x, y, w, h], gray | stroke, width | pattern, radius}、{text, px, py, size, gray}。
// 认不出的跳过。/ One op: {tile, x, y | px, py}, {rect: [x, y, w, h], gray | stroke, width | pattern}, {text, px, py,
// size, gray}. Unrecognised ones are skipped.
static bool canvas_op(build_t* b, const tos_canvas_t* cv, JSValueConst o, tos_canvas_op_t* op) {
    memset(op, 0, sizeof(*op));
    const int step = cv->cell * cv->scale;
    JSValue v = JS_GetPropertyStr(s_ctx, o, "tile");
    const bool tile = JS_IsNumber(v);
    JS_FreeValue(s_ctx, v);
    JSValue rect = JS_GetPropertyStr(s_ctx, o, "rect");
    JSValue text = JS_GetPropertyStr(s_ctx, o, "text");
    bool ok = true;
    if (tile) {
        op->kind = TOS_OP_TILE;
        op->tile = (uint16_t)clamp_int(prop_int(o, "tile", 0), 0, 65535);
        JSValue px = JS_GetPropertyStr(s_ctx, o, "px");
        const bool pixels = JS_IsNumber(px);
        JS_FreeValue(s_ctx, px);
        op->x = (int16_t)clamp_int(pixels ? prop_int(o, "px", 0) : prop_int(o, "x", 0) * step, -4096, 4096);
        op->y = (int16_t)clamp_int(pixels ? prop_int(o, "py", 0) : prop_int(o, "y", 0) * step, -4096, 4096);
    } else if (JS_IsArray(rect)) {
        int r[4] = {0};
        for (int i = 0; i < 4; i++) {
            JSValue e = JS_GetPropertyUint32(s_ctx, rect, (uint32_t)i);
            int32_t x = 0;
            JS_ToInt32(s_ctx, &x, e);
            JS_FreeValue(s_ctx, e);
            r[i] = clamp_int(x, -4096, 4096);
        }
        op->x = (int16_t)r[0];
        op->y = (int16_t)r[1];
        op->w = (int16_t)(r[2] < 0 ? 0 : r[2]);
        op->h = (int16_t)(r[3] < 0 ? 0 : r[3]);
        op->radius = (uint8_t)clamp_int(prop_int(o, "radius", 0), 0, 255);
        JSValue st = JS_GetPropertyStr(s_ctx, o, "stroke"), pat = JS_GetPropertyStr(s_ctx, o, "pattern");
        if (JS_IsNumber(st)) {
            op->kind = TOS_OP_STROKE;
            op->gray = (uint8_t)clamp_int(prop_int(o, "stroke", 0), 0, 15);
            op->width = (uint8_t)clamp_int(prop_int(o, "width", 1), 1, 32);
        } else if (JS_IsString(pat)) {
            const char* ps = JS_ToCString(s_ctx, pat);
            op->kind = TOS_OP_PATTERN;
            op->pattern = ps && !strcmp(ps, "lines") ? 1 : 0;
            op->gray = (uint8_t)clamp_int(prop_int(o, "gray", 0), 0, 15);
            if (ps) JS_FreeCString(s_ctx, ps);
        } else {
            op->kind = TOS_OP_FILL;
            op->gray = (uint8_t)clamp_int(prop_int(o, "gray", 0), 0, 15);
        }
        JS_FreeValue(s_ctx, st);
        JS_FreeValue(s_ctx, pat);
    } else if (JS_IsString(text)) {
        op->kind = TOS_OP_TEXT;
        op->text = prop_str(b, o, "text");
        op->x = (int16_t)clamp_int(prop_int(o, "px", 0), -4096, 4096);
        op->y = (int16_t)clamp_int(prop_int(o, "py", 0), -4096, 4096);
        op->size = (uint16_t)clamp_int(prop_int(o, "size", 24), 12, 96);
        op->gray = (uint8_t)clamp_int(prop_int(o, "gray", 0), 0, 15);
    } else {
        ok = false;
    }
    JS_FreeValue(s_ctx, rect);
    JS_FreeValue(s_ctx, text);
    return ok;
}

static void build_canvas(build_t* b, tos_node_t* n, JSValueConst o) {
    tos_canvas_t* cv = tos_alloc(b->t, sizeof(*cv));
    if (!cv) {
        b->failed = true;
        return;
    }
    cv->width = clamp_int(prop_int(o, "width", 0), 0, 2000);
    cv->height = clamp_int(prop_int(o, "height", 0), 0, 2000);
    cv->cell = clamp_int(prop_int(o, "cell", 32), 1, 512);
    cv->scale = clamp_int(prop_int(o, "scale", 1), 1, 4);
    cv->bg = clamp_int(prop_int(o, "bg", 15), 0, 15);
    n->value = prop_card_path(b, o, "sheet");
    n->canvas = cv;
    JSValue ops = JS_GetPropertyStr(s_ctx, o, "ops");
    int64_t count = 0;
    if (JS_IsArray(ops)) JS_GetLength(s_ctx, ops, &count);
    if (count > CANVAS_OPS_MAX) {
        ESP_LOGW(TAG, "%s: canvas has %lld ops, drawing the first %d", s_app ? s_app->id : "?", (long long)count, CANVAS_OPS_MAX);
        count = CANVAS_OPS_MAX;
    }
    tos_canvas_op_t* list = count ? tos_alloc(b->t, sizeof(*list) * (size_t)count) : NULL;
    if (count && !list) {
        b->failed = true;
        JS_FreeValue(s_ctx, ops);
        return;
    }
    int used = 0;
    for (int64_t i = 0; i < count && !b->failed; i++) {
        JSValue e = JS_GetPropertyUint32(s_ctx, ops, (uint32_t)i);
        if (JS_IsObject(e) && canvas_op(b, cv, e, &list[used])) used++;
        JS_FreeValue(s_ctx, e);
    }
    JS_FreeValue(s_ctx, ops);
    cv->ops = list;
    cv->op_n = used;
    n->on_tap = prop_fn(o, "onTap", HK_POINT, 0);
}

/* ---- frame 积木 / Frame block ---- */

// 每个 frame（按 id）在 JS 这边记着：最新的设置、onApplied / onError、要的数据来源和正在下的任务。像素不进 JS：数据
// 在 C 里下载、交给 tos_ui_frame_apply 贴进缓冲。/ Each frame (by id) keeps on the JS side: the latest settings,
// onApplied / onError, the wanted source and the download under way. Pixels never enter JS: data is fetched in C and
// handed to tos_ui_frame_apply.
#define FRAME_JS_MAX 4
#define FRAME_MAX_BYTES (512 * 1024)
typedef struct {
    bool used;
    char id[32];
    tos_frame_t cfg;          // id 指向上面的 id / id points at the id above
    JSValue on_applied, on_error;
    char src[320];            // 最近要的来源："blob:<sha>" 或 "file:<卡上路径>" / Latest source wanted
    int job;                  // 正在下的 blob / The blob being fetched
    int64_t job_ms;
    char file[400];           // 等着读的卡上文件 / A card file waiting to be read
} frame_js_t;
static frame_js_t s_fjs[FRAME_JS_MAX];
static tos_present_t s_fpresent[4];   // 贴完要刷的，主循环来取 / Presents for the main loop to take
static int s_fpresent_n;

static frame_js_t* fjs_get(const char* id) {
    frame_js_t* free_slot = NULL;
    for (int i = 0; i < FRAME_JS_MAX; i++) {
        if (s_fjs[i].used && !strcmp(s_fjs[i].id, id)) return &s_fjs[i];
        if (!s_fjs[i].used && !free_slot) free_slot = &s_fjs[i];
    }
    if (!free_slot) return NULL;
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->used = true;
    free_slot->on_applied = free_slot->on_error = JS_UNDEFINED;
    snprintf(free_slot->id, sizeof(free_slot->id), "%s", id);
    return free_slot;
}

static void fjs_clear(void) {
    for (int i = 0; i < FRAME_JS_MAX; i++) {
        if (!s_fjs[i].used) continue;
        if (s_ctx) {
            JS_FreeValue(s_ctx, s_fjs[i].on_applied);
            JS_FreeValue(s_ctx, s_fjs[i].on_error);
        }
        memset(&s_fjs[i], 0, sizeof(s_fjs[i]));
    }
    s_fpresent_n = 0;
}

static JSValue fn_or_undef(JSValueConst o, const char* name) {
    JSValue v = JS_GetPropertyStr(s_ctx, o, name);
    if (JS_IsFunction(s_ctx, v)) return v;
    JS_FreeValue(s_ctx, v);
    return JS_UNDEFINED;
}

static bool is_sha(const char* s) {
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; s[i]; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}

static const tos_pkg_app_t* pkg_of(const tos_js_app_t* a);

// src 换了才动：blob 交给联网任务下到内存，卡上文件留到下一轮读。/ Act only when src changed: a blob goes to the
// network task into memory, a card file waits for the next tick.
static void frame_src(build_t* b, frame_js_t* e, JSValueConst o) {
    JSValue sv = JS_GetPropertyStr(s_ctx, o, "src");
    char key[320] = "";
    char sha[72] = "";
    const char* file = NULL;
    if (JS_IsObject(sv)) {
        JSValue bv = JS_GetPropertyStr(s_ctx, sv, "blob");
        if (!JS_IsString(bv)) {
            JS_FreeValue(s_ctx, bv);
            bv = JS_GetPropertyStr(s_ctx, sv, "$blob");
        }
        const char* h = JS_IsString(bv) ? JS_ToCString(s_ctx, bv) : NULL;
        if (h) {
            snprintf(sha, sizeof(sha), "%s", h);
            JS_FreeCString(s_ctx, h);
        }
        JS_FreeValue(s_ctx, bv);
        if (is_sha(sha)) snprintf(key, sizeof(key), "blob:%s", sha);
    } else if (JS_IsString(sv)) {
        file = prop_card_path(b, o, "src");
        if (file) snprintf(key, sizeof(key), "file:%s", file);
    }
    JS_FreeValue(s_ctx, sv);
    if (!key[0] || !strcmp(key, e->src)) return;
    snprintf(e->src, sizeof(e->src), "%s", key);
    e->file[0] = 0;
    e->job = 0;
    if (file) {
        snprintf(e->file, sizeof(e->file), "%s", file);
        return;
    }
    const tos_pkg_app_t* pkg = pkg_of(s_app);
    if (!pkg) return;
    char path[200];
    snprintf(path, sizeof(path), "/v1/apps/%s/blob/%s", pkg->id, sha);
    const tos_net_req_t req = {.path = path, .app_hash = pkg->hash, .max_body = FRAME_MAX_BYTES};
    e->job = tos_net_submit(&req);
    e->job_ms = now_ms();
}

static void build_frame(build_t* b, tos_node_t* n, JSValueConst o) {
    const char* id = prop_str(b, o, "id");
    frame_js_t* e = id && id[0] ? fjs_get(id) : NULL;
    if (!e) {
        ESP_LOGW(TAG, "%s: frame needs an id (at most %d frames)", s_app ? s_app->id : "?", FRAME_JS_MAX);
        return;
    }
    tos_frame_t* f = tos_alloc(b->t, sizeof(*f));
    if (!f) {
        b->failed = true;
        return;
    }
    f->id = tos_str(b->t, e->id);
    f->width = clamp_int(prop_int(o, "width", 0), 0, 2000);
    f->height = clamp_int(prop_int(o, "height", 0), 0, 2000);
    f->scale = clamp_int(prop_int(o, "scale", 1), 1, 4);
    f->bg = clamp_int(prop_int(o, "bg", 15), 0, 15);
    f->ghost_every = clamp_int(prop_int(o, "ghostEvery", 20), 0, 1000);
    f->busy = prop_bool(o, "busy");
    const char* fb = prop_str(b, o, "feedback");
    f->feedback = !fb || !strcmp(fb, "invert") ? 1 : !strcmp(fb, "box") ? 2 : 0;
    // gestures 默认只有 tap。/ gestures default to tap only.
    f->gestures = TOS_FRAME_TAP;
    JSValue g = JS_GetPropertyStr(s_ctx, o, "gestures");
    if (JS_IsArray(g)) {
        f->gestures = 0;
        int64_t gn = 0;
        JS_GetLength(s_ctx, g, &gn);
        for (int64_t i = 0; i < gn && i < 8; i++) {
            JSValue it = JS_GetPropertyUint32(s_ctx, g, (uint32_t)i);
            const char* name = JS_IsString(it) ? JS_ToCString(s_ctx, it) : NULL;
            if (name) {
                if (!strcmp(name, "tap")) f->gestures |= TOS_FRAME_TAP;
                if (!strcmp(name, "long")) f->gestures |= TOS_FRAME_LONG;
                JS_FreeCString(s_ctx, name);
            }
            JS_FreeValue(s_ctx, it);
        }
    }
    JS_FreeValue(s_ctx, g);
    n->frame = f;
    n->on_tap = prop_fn(o, "onInput", HK_FRAME, 0);
    // 宽高不写就占满：先按屏幕算逻辑尺寸，排版时再按实际大小对齐。/ Unset size fills: the logical size follows the
    // screen here and the layout aligns the real one.
    e->cfg = *f;
    e->cfg.id = e->id;
    JS_FreeValue(s_ctx, e->on_applied);
    JS_FreeValue(s_ctx, e->on_error);
    e->on_applied = fn_or_undef(o, "onApplied");
    e->on_error = fn_or_undef(o, "onError");
    frame_src(b, e, o);
}

static const char* const FRAME_ERR[] = {"", "SEQ_MISMATCH", "BAD_FORMAT", "SIZE_MISMATCH", "UNSUPPORTED", "NO_MEMORY",
                                        "NETWORK"};

static void frame_report(frame_js_t* e, const tos_frame_result_t* r, size_t bytes, int64_t t0, const char* msg) {
    if (!s_ctx) return;
    JSValue o = JS_NewObject(s_ctx);
    JSValue fn;
    if (r->err == TOS_FRAME_OK) {
        JS_SetPropertyStr(s_ctx, o, "seq", JS_NewInt64(s_ctx, r->seq));
        JS_SetPropertyStr(s_ctx, o, "chunks", JS_NewInt32(s_ctx, r->chunks));
        JS_SetPropertyStr(s_ctx, o, "bytes", JS_NewInt64(s_ctx, (int64_t)bytes));
        JS_SetPropertyStr(s_ctx, o, "ms", JS_NewInt64(s_ctx, now_ms() - t0));
        JS_SetPropertyStr(s_ctx, o, "keyframe", JS_NewBool(s_ctx, r->keyframe));
        JS_SetPropertyStr(s_ctx, o, "idle", JS_NewBool(s_ctx, r->idle));
        fn = JS_DupValue(s_ctx, e->on_applied);
    } else {
        JS_SetPropertyStr(s_ctx, o, "code", JS_NewString(s_ctx, FRAME_ERR[r->err]));
        JS_SetPropertyStr(s_ctx, o, "message", JS_NewString(s_ctx, msg ? msg : FRAME_ERR[r->err]));
        fn = JS_DupValue(s_ctx, e->on_error);
        ESP_LOGW(TAG, "frame %s: %s", e->id, msg ? msg : FRAME_ERR[r->err]);
    }
    if (JS_IsFunction(s_ctx, fn)) call0(fn, 1, &o);
    if (s_ctx) {
        JS_FreeValue(s_ctx, fn);
        JS_FreeValue(s_ctx, o);
    }
}

static void frame_feed(frame_js_t* e, const uint8_t* data, size_t len, int64_t t0) {
    tos_frame_result_t r;
    const tos_present_t p = tos_ui_frame_apply(&e->cfg, data, len, &r);
    if (p.mode != TOS_REFRESH_NONE && s_fpresent_n < (int)(sizeof(s_fpresent) / sizeof(s_fpresent[0])))
        s_fpresent[s_fpresent_n++] = p;
    frame_report(e, &r, len, t0, NULL);
}

// 卡上的 .tfrm：下一轮读进来贴上（在 render 之外，免得回调里再 render）。/ A .tfrm on the card: read and applied on
// the next tick (outside render, so callbacks may render again).
static void frame_tick(void) {
    for (int i = 0; i < FRAME_JS_MAX && s_ctx; i++) {
        frame_js_t* e = &s_fjs[i];
        if (!e->used || !e->file[0]) continue;
        char path[400];
        snprintf(path, sizeof(path), "%s", e->file);
        e->file[0] = 0;
        const int64_t t0 = now_ms();
        // 按文件大小要内存（一帧一般几十 KB），不再固定要 512 KB：读书时 PSRAM 零碎，要不到那么大一块，每屏都会失败。
        // Allocate the file's size (a frame is usually tens of KB) rather than a fixed 512 KB: while reading, PSRAM is
        // fragmented and a block that large is often unavailable, which failed every screen.
        FILE* f = fopen(path, "rb");
        long size = -1;
        if (f && fseek(f, 0, SEEK_END) == 0) {
            size = ftell(f);
            fseek(f, 0, SEEK_SET);
        }
        const bool fits = size > 0 && size <= FRAME_MAX_BYTES;
        uint8_t* buf = fits ? heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        const size_t n = buf ? fread(buf, 1, (size_t)size, f) : 0;
        if (f) fclose(f);
        if (!n) {
            const tos_frame_result_t r = {.err = fits && !buf ? TOS_FRAME_NO_MEMORY : TOS_FRAME_BAD_FORMAT};
            frame_report(e, &r, 0, t0, !f ? "file not found" : size <= 0 ? "empty file" : !fits ? "file too large" :
                                       !buf ? "no memory for the file" : "read failed");
        } else {
            frame_feed(e, buf, n, t0);
        }
        heap_caps_free(buf);
    }
}

// 联网结果是不是哪个 frame 的 blob；是就贴上、报回去。/ Whether a network result is a frame's blob; if so, apply and
// report it.
static bool frame_net(tos_net_result_t* r) {
    for (int i = 0; i < FRAME_JS_MAX; i++) {
        frame_js_t* e = &s_fjs[i];
        if (!e->used || !e->job || e->job != r->job) continue;
        e->job = 0;
        if (r->err != ESP_OK || r->status != 200 || !r->body) {
            const tos_frame_result_t res = {.err = TOS_FRAME_NETWORK};
            char msg[160];
            snprintf(msg, sizeof(msg), "%s", r->error[0] ? r->error : r->status ? "HTTP error" : "network");
            frame_report(e, &res, 0, e->job_ms, msg);
        } else {
            frame_feed(e, (const uint8_t*)r->body, r->len, e->job_ms);
        }
        return true;
    }
    return false;
}

bool tos_js_take_present(tos_present_t* out) {
    if (!s_fpresent_n) return false;
    *out = s_fpresent[0];
    memmove(&s_fpresent[0], &s_fpresent[1], sizeof(s_fpresent[0]) * (size_t)(s_fpresent_n - 1));
    s_fpresent_n--;
    return true;
}

// ui.frameCaps()：设备能做什么，app 转给宿主。/ ui.frameCaps(): what the device can do, handed to the host by the app.
static JSValue js_frame_caps(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "version", JS_NewInt32(c, 1));
    JS_SetPropertyStr(c, o, "gray", JS_NewInt32(c, 16));
    JS_SetPropertyStr(c, o, "color", JS_FALSE);
    JS_SetPropertyStr(c, o, "maxWidth", JS_NewInt32(c, tos_ui_screen_w()));
    JS_SetPropertyStr(c, o, "maxHeight", JS_NewInt32(c, tos_ui_screen_h()));
    static const char* const ENC[] = {"g4", "g4z", "fill", "copy"};
    JSValue e = JS_NewArray(c);
    for (uint32_t i = 0; i < sizeof(ENC) / sizeof(ENC[0]); i++) JS_SetPropertyUint32(c, e, i, JS_NewString(c, ENC[i]));
    JS_SetPropertyStr(c, o, "encodings", e);
    JS_SetPropertyStr(c, o, "maxBytes", JS_NewInt32(c, FRAME_MAX_BYTES));
    return o;
}

static void build_list(build_t* b, tos_node_t* parent, JSValueConst arr) {
    if (!JS_IsArray(arr)) return;
    int64_t n = 0;
    JS_GetLength(s_ctx, arr, &n);
    for (int64_t i = 0; i < n && !b->failed; i++) {
        JSValue o = JS_GetPropertyUint32(s_ctx, arr, (uint32_t)i);
        if (JS_IsObject(o)) build_block(b, parent, o);
        JS_FreeValue(s_ctx, o);
    }
}

static void build_block(build_t* b, tos_node_t* parent, JSValueConst o) {
    const char* type = prop_str(b, o, "type");
    const tos_kind_t kind = kind_of(type);
    if (!kind) {
        ESP_LOGW(TAG, "unknown block type %s", type ? type : "(none)");
        return;
    }
    tos_node_t* n = tos_add(b->t, parent, kind, NULL);
    if (!n) {
        b->failed = true;
        return;
    }
    n->text = prop_str(b, o, "text");
    n->sub = prop_str(b, o, "sub");
    // text 的 style: "heading"：章名、小节名，粗体、比正文大（固件 0.0.36 起）。/ A text block's style: "heading": a
    // chapter or section heading, bold and larger than the body (firmware 0.0.36+).
    if (kind == TOS_TEXT) {
        const char* st = prop_str(b, o, "style");
        if (st && !strcmp(st, "heading")) n->flags |= TOS_F_HEADING;
    }
    switch (kind) {
    // 画布（runtime 2）：{type:"canvas", width, height, sheet, cell, scale, bg, ops, onTap(x, y)}。/ Canvas.
    case TOS_CANVAS: build_canvas(b, n, o); break;
    // frame：{type:"frame", id, width, height, scale, bg, src, gestures, feedback, busy, ghostEvery, onInput,
    // onApplied, onError}。/ Frame.
    case TOS_FRAME: build_frame(b, n, o); break;
    case TOS_ROW:
        n->value = prop_str(b, o, "value");
        // icon：左边的图标（照 Treader 设置页）；图片路径只认 os.apps() 给的、只有桌面能用。pill：右边小胶囊。
        // icon: a leading icon (as Treader's settings); picture paths (from os.apps()) for the launcher only. pill: a
        // small capsule on the right.
        n->meta = prop_str(b, o, "icon");
        if (n->meta && n->meta[0] == '/' && !is_launcher()) n->meta = NULL;
        n->foot = prop_str(b, o, "pill");
        if (prop_bool(o, "chevron")) n->flags |= TOS_F_CHEVRON;
        {
            JSValue c = JS_GetPropertyStr(s_ctx, o, "check");
            if (!JS_IsUndefined(c)) {
                n->flags |= TOS_F_CHECK;
                n->num = JS_ToBool(s_ctx, c) > 0;
            }
            JS_FreeValue(s_ctx, c);
        }
        if (prop_bool(o, "card")) n->flags |= TOS_F_CARD;
        // group：并进 mossread 设置页那种整块圆角卡片（连续几行都写就合成一块）。/ group: joins the one rounded card
        // of a mossread settings group (consecutive rows with it form one block).
        if (prop_bool(o, "group")) n->flags |= TOS_F_GROUP;
        // flat：平铺行，没有卡片也没有图标，名字在左、值在右、行下一道细线（mossread 的 WiFi 子页）。
        // / flat: a flat row with no card and no icon — name on the left, value on the right, a hairline under it
        // (mossread's WiFi sub-page).
    if (prop_bool(o, "flat")) n->flags |= TOS_F_FLAT;
    if (prop_bool(o, "disabled")) n->flags |= TOS_F_DISABLED;
    n->on_tap = prop_fn(o, "onTap", HK_TAP, 0);
    break;
    // 资料卡：{type:"profile", name, avatar, onTap}；name 是设备名，avatar 是头像图片（没给就画名字首字）。
    // / Profile card: {type:"profile", name, avatar, onTap}; name is the device name, avatar the picture (the name's
    // first character is drawn when absent).
    case TOS_PROFILE:
        n->value = prop_card_path(b, o, "avatar");
        n->on_tap = prop_fn(o, "onTap", HK_TAP, 0);
        break;
    // 帖子卡片：{type:"post", author, meta, text, lines, image, imageLeft, avatar, dot, foot, onTap}。/ Post card.
    case TOS_POST: {
        n->sub = prop_str(b, o, "author");
        n->meta = prop_str(b, o, "meta");
        n->foot = prop_str(b, o, "foot");
        n->value = prop_card_path(b, o, "image");
        n->num = prop_int(o, "lines", 4);
        if (prop_bool(o, "imageLeft")) n->flags |= TOS_F_SIDE;
        if (prop_bool(o, "dot")) n->flags |= TOS_F_DOT;
        {
            JSValue a = JS_GetPropertyStr(s_ctx, o, "avatar");
            if (JS_IsBool(a) && !JS_ToBool(s_ctx, a)) n->flags |= TOS_F_NOAVATAR;
            JS_FreeValue(s_ctx, a);
        }
        n->on_tap = prop_fn(o, "onTap", HK_TAP, 0);
        break;
    }
    case TOS_TABS: {
        JSValue items = JS_GetPropertyStr(s_ctx, o, "items");
        int64_t count = 0;
        if (JS_IsArray(items)) JS_GetLength(s_ctx, items, &count);
        // 标签多了由渲染层排成两行胶囊加“更多 ›”（照 Treader），这里只防极端情况。/ Many labels are laid out by the
        // renderer as two rows of chips plus "更多 ›" (as Treader); this only guards against extremes.
        if (count > 64) count = 64;
        const char** arr = tos_alloc(b->t, sizeof(char*) * (count ? count : 1));
        for (int64_t i = 0; arr && i < count; i++) {
            JSValue it = JS_GetPropertyUint32(s_ctx, items, (uint32_t)i);
            const char* s = JS_ToCString(s_ctx, it);
            arr[i] = tos_str(b->t, s ? s : "");
            if (s) JS_FreeCString(s_ctx, s);
            JS_FreeValue(s_ctx, it);
        }
        JS_FreeValue(s_ctx, items);
        n->items = arr;
        n->item_n = arr ? (int)count : 0;
        n->num = prop_int(o, "value", 0);
        n->on_tap = prop_fn(o, "onChange", HK_INDEX, 0);
        break;
    }
    case TOS_BUTTON:
        if (prop_bool(o, "primary")) n->flags |= TOS_F_PRIMARY;
        if (prop_bool(o, "disabled")) n->flags |= TOS_F_DISABLED;
        n->on_tap = prop_fn(o, "onTap", HK_TAP, 0);
        break;
    case TOS_TOGGLE:
        n->meta = prop_str(b, o, "icon");
        if (n->meta && n->meta[0] == '/' && !is_launcher()) n->meta = NULL;
        n->num = prop_bool(o, "value");
        if (prop_bool(o, "locked")) n->flags |= TOS_F_LOCKED;
        if (prop_bool(o, "card")) n->flags |= TOS_F_CARD;
        if (prop_bool(o, "group")) n->flags |= TOS_F_GROUP;
        n->on_tap = prop_fn(o, "onChange", HK_TOGGLE, n->num);
        break;
    case TOS_PROGRESS: n->num = prop_int(o, "value", 0); break;
    // 二维码：{type:"qr", value:"https://…", size:320}。/ QR code: {type:"qr", value:"https://…", size:320}.
    case TOS_QR:
        n->value = prop_str(b, o, "value");
        n->num = prop_int(o, "size", 320);
        break;
    case TOS_INPUT:
        n->value = prop_str(b, o, "value");
        n->sub = prop_str(b, o, "placeholder");
        // chinese: false 只开英文键盘（网址、密码）。/ chinese: false opens the English keyboard only (URLs, passwords).
        {
            JSValue c = JS_GetPropertyStr(s_ctx, o, "chinese");
            if (JS_IsBool(c) && !JS_ToBool(s_ctx, c)) n->flags |= TOS_F_LATIN;
            JS_FreeValue(s_ctx, c);
        }
        n->on_tap = prop_fn(o, "onSubmit", HK_INPUT, 0);
        break;
    case TOS_SPACER: n->num = prop_int(o, "height", 16); break;
    case TOS_GRID: {
        // style 照 mossread 的书架样式，只有书架类应用传：0 不画家具（默认，其它网格照旧）、1 深色书轨、
        // 2 亚克力书架、5 列表书架、6 液态玻璃（3、4 已并进 2）。
        // style follows mossread's shelf styles and only shelf-like apps pass it: 0 draws no furniture (the default,
        // other grids unchanged), 1 dark rails, 2 acrylic, 5 list, 6 glass (3 and 4 folded into 2).
        n->num = clamp_int(prop_int(o, "style", 0), 0, 6);
        JSValue cells = JS_GetPropertyStr(s_ctx, o, "cells");
        int64_t count = 0;
        if (JS_IsArray(cells)) JS_GetLength(s_ctx, cells, &count);
        for (int64_t i = 0; i < count && !b->failed; i++) {
            JSValue c = JS_GetPropertyUint32(s_ctx, cells, (uint32_t)i);
            tos_node_t* cell = tos_add(b->t, n, TOS_CELL, NULL);
            if (cell) {
                cell->text = prop_str(b, c, "text");
                cell->sub = prop_str(b, c, "badge");
                cell->meta = prop_str(b, c, "note");   // 列表书架的灰字（作者、格式）/ List shelf's gray line
                cell->value = prop_card_path(b, c, "image");
                cell->num = n->num;   // 每一格记住书架样式 / Each cell remembers the shelf style
                cell->on_tap = prop_fn(c, "onTap", HK_TAP, 0);
            }
            JS_FreeValue(s_ctx, c);
        }
        JS_FreeValue(s_ctx, cells);
        break;
    }
    case TOS_STACK: {
        JSValue items = JS_GetPropertyStr(s_ctx, o, "items");
        build_list(b, n, items);
        JS_FreeValue(s_ctx, items);
        break;
    }
    // 桌面图标网格：{type:"apps", items:[{text, icon, badge, onTap}]}；icon 是内置图形名，图片路径只认 os.apps() 给的
    // （只有桌面能用）。/ Launcher icon grid; icon is a built-in pictogram name, and picture paths (from os.apps()) are
    // honoured for the launcher only.
    case TOS_APPS: {
        JSValue items = JS_GetPropertyStr(s_ctx, o, "items");
        int64_t count = 0;
        if (JS_IsArray(items)) JS_GetLength(s_ctx, items, &count);
        for (int64_t i = 0; i < count && !b->failed; i++) {
            JSValue it = JS_GetPropertyUint32(s_ctx, items, (uint32_t)i);
            tos_node_t* a = tos_add(b->t, n, TOS_APP, NULL);
            if (a) {
                a->text = prop_str(b, it, "text");
                a->value = prop_str(b, it, "icon");
                if (a->value && a->value[0] == '/' && !is_launcher()) a->value = NULL;
                a->sub = prop_str(b, it, "badge");
                a->on_tap = prop_fn(it, "onTap", HK_TAP, 0);
            }
            JS_FreeValue(s_ctx, it);
        }
        JS_FreeValue(s_ctx, items);
        break;
    }
    default: break;
    }
}

static void handlers_free(handler_t* h, int* n) {
    for (int i = 0; i < *n; i++) JS_FreeValue(s_ctx, h[i].fn);
    *n = 0;
}

// ui.render(page, opts)：page 是 {title, back, actions, body}；opts.nav 强制当作换页。
// ui.render(page, opts): page is {title, back, actions, body}; opts.nav forces a page change.
static JSValue js_render(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c, "ui.render needs a page object");
    const int64_t t_render = now_ms();
    build_t b = {.t = tos_tree_new()};
    if (!b.t) return JS_ThrowOutOfMemory(c);
    handlers_free(s_next_handlers, &s_next_handler_n);
    JSValueConst page = argv[0];
    const char* title = prop_str(&b, page, "title");
    tos_node_t* root = tos_add(b.t, NULL, TOS_PAGE, title);
    if (prop_bool(page, "back")) root->flags |= TOS_F_BACK;
    // fullscreen：不要标题栏和状态栏（frame 这类整屏内容），底栏照留。/ fullscreen: no header or status bar (for
    // full-screen content such as a frame); the dock stays.
    if (prop_bool(page, "fullscreen")) root->flags |= TOS_F_FULL;
    // backdrop：铺桌面背景（只有桌面能用，0.0.37 起）。/ backdrop: draw the desktop background (launcher only, firmware 0.0.37+).
    if (prop_bool(page, "backdrop") && is_launcher()) root->flags |= TOS_F_BACKDROP;
    JSValue actions = JS_GetPropertyStr(c, page, "actions");
    if (JS_IsArray(actions)) {
        int64_t n = 0;
        JS_GetLength(c, actions, &n);
        for (int64_t i = 0; i < n && i < 3; i++) {
            JSValue a = JS_GetPropertyUint32(c, actions, (uint32_t)i);
            tos_node_t* an = tos_add(b.t, root, TOS_ACTION, NULL);
            if (an) {
                an->text = prop_str(&b, a, "text");
                // icon（0.0.17 起）：写了内置图标名就只画图形；老固件不认，照样画 text。/ icon (from 0.0.17): a
                // built-in icon name draws just the pictogram; older firmware ignores it and draws the text.
                an->value = prop_str(&b, a, "icon");
                // disabled（0.0.17 起）：变灰不能点（比如正在刷新）。/ disabled (from 0.0.17): grayed out and not
                // tappable (while refreshing, say).
                if (prop_bool(a, "disabled")) an->flags |= TOS_F_DISABLED;
                an->on_tap = prop_fn(a, "onTap", HK_TAP, 0);
            }
            JS_FreeValue(c, a);
        }
    }
    JS_FreeValue(c, actions);
    // 确认框：{title, text, buttons: [{text, primary, onTap}]}，最多 3 个按钮。/ Dialog: {title, text, buttons:
    // [{text, primary, onTap}]}, at most 3 buttons.
    JSValue dlg = JS_GetPropertyStr(c, page, "dialog");
    if (JS_IsObject(dlg)) {
        tos_node_t* dn = tos_add(b.t, root, TOS_DIALOG, NULL);
        if (dn) {
            dn->text = prop_str(&b, dlg, "title");
            dn->value = prop_str(&b, dlg, "text");
            JSValue btns = JS_GetPropertyStr(c, dlg, "buttons");
            int64_t n = 0;
            if (JS_IsArray(btns)) JS_GetLength(c, btns, &n);
            for (int64_t i = 0; i < n && i < 3; i++) {
                JSValue bo = JS_GetPropertyUint32(c, btns, (uint32_t)i);
                tos_node_t* bn = tos_add(b.t, dn, TOS_BUTTON, NULL);
                if (bn) {
                    bn->text = prop_str(&b, bo, "text");
                    if (prop_bool(bo, "primary")) bn->flags |= TOS_F_PRIMARY;
                    bn->on_tap = prop_fn(bo, "onTap", HK_TAP, 0);
                }
                JS_FreeValue(c, bo);
            }
            JS_FreeValue(c, btns);
        }
    }
    JS_FreeValue(c, dlg);
    // 底栏：dock: [{text, icon, onTap}]，最多 5 个，每页都在。/ Dock: dock: [{text, icon, onTap}], at most 5, on every
    // page.
    JSValue dock = JS_GetPropertyStr(c, page, "dock");
    if (JS_IsArray(dock)) {
        tos_node_t* dn = tos_add(b.t, root, TOS_DOCK, NULL);
        int64_t n = 0;
        JS_GetLength(c, dock, &n);
        for (int64_t i = 0; dn && i < n && i < 5; i++) {
            JSValue it = JS_GetPropertyUint32(c, dock, (uint32_t)i);
            tos_node_t* bn = tos_add(b.t, dn, TOS_BUTTON, NULL);
            if (bn) {
                bn->text = prop_str(&b, it, "text");
                bn->value = prop_str(&b, it, "icon");
                bn->on_tap = prop_fn(it, "onTap", HK_TAP, 0);
                // 变灰不能点（比如没配对宿主时的同步）。/ Grayed out and not tappable (such as sync before pairing).
                if (prop_bool(it, "disabled")) bn->flags |= TOS_F_DISABLED;
            }
            JS_FreeValue(c, it);
        }
    }
    JS_FreeValue(c, dock);
    // 正文放在确认框和底栏之后登记回调：书架这类长列表把回调用完时，底栏和确认框照样能点（以前正文在前，一百五十多
    // 格之后底栏和确认框都点不动）。确认框、底栏按种类单独排版，在子节点里的先后不影响画面。
    // The body registers its callbacks after the dialog and dock, so a long list (a big bookshelf) that runs out of
    // callbacks still leaves the dock and dialog tappable (with the body first, past about 150 cells neither
    // responded). The dialog and dock are laid out by kind, so their place among the children does not change the page.
    JSValue body = JS_GetPropertyStr(c, page, "body");
    build_list(&b, root, body);
    JS_FreeValue(c, body);
    if (b.failed) {
        tos_tree_free(b.t);
        handlers_free(s_next_handlers, &s_next_handler_n);
        return JS_ThrowOutOfMemory(c);
    }
    bool nav = s_first_render || strcmp(title ? title : "", s_last_title) != 0;
    if (argc > 1 && JS_IsObject(argv[1]) && prop_bool(argv[1], "nav")) nav = true;
    // opts.keepPage：true 按标题、字符串按这个名字记住页码。/ opts.keepPage: true keys the remembered page by the
    // title, a string by that name.
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue kp = JS_GetPropertyStr(c, argv[1], "keepPage");
        if (JS_IsString(kp)) {
            const char* k = JS_ToCString(c, kp);
            tos_tree_keep_page(b.t, k);
            if (k) JS_FreeCString(c, k);
        } else if (JS_ToBool(c, kp) > 0) {
            tos_tree_keep_page(b.t, title && title[0] ? title : "-");
        }
        JS_FreeValue(c, kp);
        // opts.tapTurn：点正文左右两边翻页；opts.text {size, lead}：正文比系统正文字号大几档、行距档位（固件 0.0.36
        // 起）。/ opts.tapTurn: tap the body's left or right side to turn pages; opts.text {size, lead}: body text steps
        // above the system body size and the line spacing level (firmware 0.0.36+).
        const bool tap = prop_bool(argv[1], "tapTurn");
        int step = 0, lead = 0;
        JSValue tx = JS_GetPropertyStr(c, argv[1], "text");
        if (JS_IsObject(tx)) {
            step = prop_int(tx, "size", 0);
            lead = prop_int(tx, "lead", 0);
        }
        JS_FreeValue(c, tx);
        tos_tree_page_opts(b.t, tap, step, lead);
        // opts.scroll：整页滚动（固件 0.0.44 起）。/ opts.scroll: the page scrolls as one page (firmware 0.0.44+).
        if (prop_bool(argv[1], "scroll")) tos_tree_scroll(b.t);
        // opts.openAt：第一次显示时翻到正文第几块所在的页（固件 0.0.36 起）。/ opts.openAt: open on the page holding
        // this body block when first shown (firmware 0.0.36+).
        JSValue oa = JS_GetPropertyStr(c, argv[1], "openAt");
        int32_t at = -1;
        if (JS_IsNumber(oa)) JS_ToInt32(c, &at, oa);
        JS_FreeValue(c, oa);
        tos_tree_open_at(b.t, at);
    }
    snprintf(s_last_title, sizeof(s_last_title), "%s", title ? title : "");
    s_first_render = false;
    // 页面很大时记一行：把一次进入的耗时拆成“转成积木”和应用自己的脚本。/ Log large pages: splits an entry's time
    // into converting the blocks and the app's own script.
    const int64_t t_built = now_ms() - t_render;
    if (t_built > 100) ESP_LOGI(TAG, "%s: ui.render built in %lld ms", s_app ? s_app->id : "?", (long long)t_built);
    // 新树和它的回调一起换上；还没取走的旧树作废。/ Swap in the new tree with its callbacks; an untaken old tree is
    // dropped.
    if (s_pending) {
        nav = nav || s_pending_how == TOS_COMMIT_NAV;
        tos_tree_free(s_pending);
    }
    s_pending = b.t;
    s_pending_how = nav ? TOS_COMMIT_NAV : TOS_COMMIT_UPDATE;
    handlers_free(s_handlers, &s_handler_n);
    memcpy(s_handlers, s_next_handlers, sizeof(handler_t) * s_next_handler_n);
    s_handler_n = s_next_handler_n;
    s_next_handler_n = 0;
    return JS_UNDEFINED;
}

/* ---- 定时器 / Timers ---- */

static JSValue add_timer(JSContext* c, int argc, JSValueConst* argv, bool repeat) {
    if (argc < 1 || !JS_IsFunction(c, argv[0])) return JS_ThrowTypeError(c, "timer needs a function");
    int32_t ms = 0;
    if (argc > 1) JS_ToInt32(c, &ms, argv[1]);
    if (ms < 0) ms = 0;
    if (repeat && ms < 1000) ms = 1000;   // 墨水屏不需要更快 / An e-ink screen needs nothing faster
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (s_timers[i].id) continue;
        s_timers[i] = (jtimer_t){++s_timer_seq, now_ms() + ms, repeat ? ms : 0, JS_DupValue(c, argv[0])};
        return JS_NewInt32(c, s_timers[i].id);
    }
    return JS_ThrowRangeError(c, "too many timers (max %d)", MAX_TIMERS);
}
static JSValue js_set_timeout(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return add_timer(c, argc, argv, false);
}
static JSValue js_set_interval(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return add_timer(c, argc, argv, true);
}
static JSValue js_clear_timer(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    int32_t id = 0;
    if (argc > 0) JS_ToInt32(c, &id, argv[0]);
    for (int i = 0; id && i < MAX_TIMERS; i++) {
        if (s_timers[i].id != id) continue;
        JS_FreeValue(c, s_timers[i].fn);
        s_timers[i] = (jtimer_t){0};
    }
    return JS_UNDEFINED;
}

/* ---- 存储 / Storage ---- */

static void data_dir(char* out, size_t cap) {
    snprintf(out, cap, "%s/%s/data", s_data_root, s_app ? s_app->id : "_");
}

static void mkdirs(const char* path) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char* p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(tmp, 0755);
        *p = '/';
    }
    mkdir(tmp, 0755);
}

static void store_load(void) {
    char dir[200], path[240];
    data_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/store.json", dir);
    s_store = JS_UNDEFINED;
    FILE* f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        char* buf = n > 0 && n < 1024 * 1024 ? heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        if (buf && fread(buf, 1, n, f) == (size_t)n) {
            buf[n] = 0;
            s_store = JS_ParseJSON(s_ctx, buf, n, "store.json");
            if (JS_IsException(s_store)) {
                log_exception();
                s_store = JS_UNDEFINED;
            }
        }
        free(buf);
        fclose(f);
    }
    if (!JS_IsObject(s_store)) {
        JS_FreeValue(s_ctx, s_store);
        s_store = JS_NewObject(s_ctx);
    }
}

// 整份写临时文件再改名，断电不会写坏。/ Write the whole store to a temp file and rename, safe on power loss.
static bool store_save(void) {
    char dir[200], path[240], tmp[248];
    data_dir(dir, sizeof(dir));
    mkdirs(dir);
    snprintf(path, sizeof(path), "%s/store.json", dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    stat_forget();
    JSValue json = JS_JSONStringify(s_ctx, s_store, JS_UNDEFINED, JS_UNDEFINED);
    size_t len = 0;
    const char* s = JS_IsException(json) ? NULL : JS_ToCStringLen(s_ctx, &len, json);
    bool ok = false;
    FILE* f = s ? fopen(tmp, "wb") : NULL;
    if (f) {
        ok = fwrite(s, 1, len, f) == len;
        ok = fclose(f) == 0 && ok;
        if (ok) {
            remove(path);
            ok = rename(tmp, path) == 0;
        }
    }
    if (s) JS_FreeCString(s_ctx, s);
    JS_FreeValue(s_ctx, json);
    if (!ok) ESP_LOGW(TAG, "storage save failed: %s (%d)", path, errno);
    return ok;
}

// storage.set 只记下要写；一次进入结束时（leave）整份写一次。以前每次 set 都整份写卡，一个应用存五个键就写五遍，
// 列表大了光写卡就超过执行时限，应用被结束。/ storage.set only marks the store dirty; it is written once when the
// entry ends (leave). Every set used to rewrite the whole store, so an app saving five keys wrote it five times, and
// with big lists the card writes alone ran past the time limit and the app was ended.
static bool s_store_dirty;

static void store_flush(void) {
    if (!s_store_dirty || !s_ctx || !JS_IsObject(s_store)) return;
    s_store_dirty = false;
    const int64_t t0 = now_ms();
    store_save();
    const int64_t ms = now_ms() - t0;
    if (ms > 300) ESP_LOGI(TAG, "storage written in %lld ms", (long long)ms);
}

static JSValue js_storage_get(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    const char* k = JS_ToCString(c, argv[0]);
    if (!k) return JS_EXCEPTION;
    JSValue v = JS_GetPropertyStr(c, s_store, k);
    JS_FreeCString(c, k);
    if (JS_IsUndefined(v) && argc > 1) return JS_DupValue(c, argv[1]);
    return v;
}

static JSValue js_storage_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(c, "storage.set(key, value)");
    const char* k = JS_ToCString(c, argv[0]);
    if (!k) return JS_EXCEPTION;
    JS_SetPropertyStr(c, s_store, k, JS_DupValue(c, argv[1]));
    JS_FreeCString(c, k);
    s_store_dirty = true;
    return JS_NewBool(c, true);
}

/* ---- os、app、console ---- */

static void put_str(JSContext* c, JSValueConst o, const char* k, const char* v) {
    JS_SetPropertyStr(c, o, k, JS_NewString(c, v ? v : ""));
}

// os.apps()：内置应用（桌面除外）加上 TF 卡上装的。/ os.apps(): built-ins (except the launcher) plus installed apps.
// 图标：内置图形名原样给；包里的图片换成卡上路径（文件在才给）。/ Icon: a built-in name as is; a package picture as
// its card path (only when the file is there).
static void put_icon(JSContext* c, JSValue o, const tos_pkg_app_t* pkg) {
    const char* ic = pkg ? pkg->icon : "";
    if (ic[0] && !strchr(ic, '/') && !strchr(ic, '.')) put_str(c, o, "icon", ic);
    else if (ic[0] && !strstr(ic, "..") && ic[0] != '/') {
        char p[300];
        struct stat st;
        snprintf(p, sizeof(p), "%s/%s", pkg->dir, ic);
        if (stat(p, &st) == 0 && !S_ISDIR(st.st_mode)) put_str(c, o, "icon", p);
    }
}

// os.recent() → [{id, name, icon}]：最近打开过、现在还装着的应用，新的在前；只有桌面能用。os.clearRecent() 清空。
// os.startPage() 是这次打开桌面要先显示的页（"recents" 或 ""），读一次就清掉。
// os.recent() → [{id, name, icon}]: apps opened lately and still installed, newest first; launcher only.
// os.clearRecent() empties it. os.startPage() is the page the launcher should show first this time ("recents" or ""),
// cleared once read.
static JSValue js_recent(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    JSValue arr = JS_NewArray(c);
    uint32_t k = 0;
    for (int i = 0; i < s_recent_n; i++) {
        const tos_js_app_t* a = tos_js_find(s_recent[i]);
        if (!a || a == &s_catalog[0]) continue;
        JSValue o = JS_NewObject(c);
        put_str(c, o, "id", a->id);
        put_str(c, o, "name", a->name);
        put_icon(c, o, pkg_of(a));
        JS_SetPropertyUint32(c, arr, k++, o);
    }
    return arr;
}
static JSValue js_clear_recent(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    s_recent_n = 0;
    return JS_UNDEFINED;
}
static JSValue js_start_page(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JSValue v = JS_NewString(c, is_launcher() ? s_start_page : "");
    s_start_page[0] = 0;
    return v;
}

static JSValue js_apps(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JSValue arr = JS_NewArray(c);
    uint32_t k = 0;
    for (int i = 1; i < s_catalog_n; i++) {
        JSValue o = JS_NewObject(c);
        put_str(c, o, "id", s_catalog[i].id);
        put_str(c, o, "name", T(s_catalog[i].name));
        JS_SetPropertyStr(c, o, "builtin", JS_NewBool(c, true));
        JS_SetPropertyUint32(c, arr, k++, o);
    }
    for (int i = 0; i < s_pkg_n; i++) {
        JSValue o = JS_NewObject(c);
        put_str(c, o, "id", s_pkgs[i].id);
        put_str(c, o, "name", s_pkgs[i].name);
        put_str(c, o, "version", s_pkgs[i].version);
        put_str(c, o, "hash", s_pkgs[i].hash);
        put_icon(c, o, &s_pkgs[i]);
        JS_SetPropertyStr(c, o, "trial", JS_NewBool(c, s_pkgs[i].trial));
        JS_SetPropertyStr(c, o, "rolledBack", JS_NewBool(c, s_pkgs[i].rolled_back));
        JS_SetPropertyUint32(c, arr, k++, o);
    }
    return arr;
}

// os.install()：装收件箱里的包，返回每个包的结果。/ os.install(): install the inbox, returning each result.
static JSValue js_install(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    stat_forget();
    static tos_pkg_result_t res[8];
    // 装包可能要好几秒，不算进应用的执行时间。/ Installing can take seconds; it does not count against the app.
    const int64_t saved = s_deadline;
    s_deadline = 0;
    const int n = tos_pkg_install_inbox(res, 8);
    s_deadline = saved ? now_ms() + TOS_JS_SLICE_MS : 0;
    // 收件箱里真有包才重新列应用：列一遍要逐个读卡上的清单，桌面每次打开都会调这里，开机时系统也刚列过。
    // Re-list apps only when the inbox had packages: listing reads every manifest on the card, the launcher calls
    // this every time it opens, and boot has just listed them.
    bool any_ok = false;
    for (int i = 0; i < n; i++) any_ok |= res[i].ok;
    if (any_ok) tos_js_refresh_apps();
    JSValue arr = JS_NewArray(c);
    for (int i = 0; i < n; i++) {
        JSValue o = JS_NewObject(c);
        put_str(c, o, "file", res[i].file);
        put_str(c, o, "id", res[i].id);
        put_str(c, o, "version", res[i].version);
        JS_SetPropertyStr(c, o, "ok", JS_NewBool(c, res[i].ok));
        put_str(c, o, "error", res[i].error);
        JS_SetPropertyUint32(c, arr, i, o);
    }
    return arr;
}

// os.restart() / os.powerOff()：只有桌面（第一个内置应用）能用。/ Only the launcher (first built-in) may use these.
static JSValue request_system(JSContext* c, tos_sys_t what) {
    if (s_catalog_n == 0 || s_app != &s_catalog[0]) return JS_ThrowTypeError(c, "only the launcher can do this");
    s_system = what;
    return JS_UNDEFINED;
}
static JSValue js_restart(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return request_system(c, TOS_SYS_RESTART);
}
static JSValue js_power_off(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return request_system(c, TOS_SYS_POWER_OFF);
}
// os.bootloader()：重启进 BOOT 模式（USB 完整刷机用）。/ Restart into BOOT mode for a full USB flash.
static JSValue js_bootloader(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return request_system(c, TOS_SYS_BOOTLOADER);
}

// os.uninstall(id, keepData)。/ os.uninstall(id, keepData).
static JSValue js_uninstall(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* id = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!id) return JS_EXCEPTION;
    const bool keep = argc > 1 && JS_ToBool(c, argv[1]) > 0;
    const bool builtin = tos_js_find(id) && !pkg_of(tos_js_find(id));
    const bool ok = !builtin && tos_pkg_uninstall(id, keep);
    tos_pack_recheck();
    stat_forget();
    JS_FreeCString(c, id);
    tos_js_refresh_apps();
    return JS_NewBool(c, ok);
}

static JSValue js_open(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* id = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!id) return JS_EXCEPTION;
    const tos_js_app_t* a = tos_js_find(id);
    JS_FreeCString(c, id);
    if (!a) return JS_ThrowRangeError(c, "no such app");
    confirm_now();
    s_switch = a;
    return JS_UNDEFINED;
}

// 应用自己正常离开，也算通过试用。/ Leaving normally also passes the trial.
static void confirm_now(void) {
    if (s_confirmed || !s_app) return;
    s_confirmed = true;
    tos_pkg_confirm(s_app->id);
    pkg_flags_clear(s_app->id, true, false);
}

static JSValue js_exit(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    confirm_now();
    if (s_catalog_n > 0) s_switch = &s_catalog[0];
    return JS_UNDEFINED;
}

// app.onKey(fn)：设了以后屏下左右两键交给应用，fn("key1") / fn("key3")；中键（Home、按住整屏刷新）还归系统。
// app.onKey(fn): once set, the left and right keys below the panel go to the app as fn("key1") / fn("key3"); the
// middle key (Home, hold for a full refresh) stays with the system.
static JSValue js_on_key(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JS_FreeValue(c, s_on_key);
    s_on_key = argc > 0 && JS_IsFunction(c, argv[0]) ? JS_DupValue(c, argv[0]) : JS_UNDEFINED;
    return JS_UNDEFINED;
}

bool tos_js_key(const char* name) {
    if (!s_ctx || !JS_IsFunction(s_ctx, s_on_key)) return false;
    JSValue fn = JS_DupValue(s_ctx, s_on_key);
    JSValue arg = JS_NewString(s_ctx, name);
    call0(fn, 1, &arg);
    if (s_ctx) {
        JS_FreeValue(s_ctx, arg);
        JS_FreeValue(s_ctx, fn);
    }
    return true;
}

static JSValue js_on_back(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JS_FreeValue(c, s_on_back);
    s_on_back = argc > 0 && JS_IsFunction(c, argv[0]) ? JS_DupValue(c, argv[0]) : JS_UNDEFINED;
    return JS_UNDEFINED;
}

static JSValue js_log(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    char line[256];
    size_t n = 0;
    line[0] = 0;
    for (int i = 0; i < argc && n < sizeof(line) - 1; i++) {
        const char* s = JS_ToCString(c, argv[i]);
        n += snprintf(line + n, sizeof(line) - n, "%s%s", i ? " " : "", s ? s : "?");
        if (s) JS_FreeCString(c, s);
    }
    ESP_LOGI("js", "[%s] %s", s_app ? s_app->id : "?", line);
    return JS_UNDEFINED;
}

static JSValue js_now(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewFloat64(c, (double)now_ms());
}

// os.mem()：应用堆 {heap, used, peak}，外加内存诊断要的系统内存 {dramFree, dramLargest, dramMin,
// psramFree, psramLargest}，全部按字节。/ os.mem(): the app heap {heap, used, peak} plus the system figures the
// memory page shows {dramFree, dramLargest, dramMin, psramFree, psramLargest}, all in bytes.
static JSValue js_mem(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "heap", JS_NewFloat64(c, (double)s_heap_size));
    JS_SetPropertyStr(c, o, "used", JS_NewFloat64(c, (double)heap_used()));
    JS_SetPropertyStr(c, o, "peak", JS_NewFloat64(c, (double)heap_peak()));
#ifdef ESP_PLATFORM
    JS_SetPropertyStr(c, o, "dramFree", JS_NewFloat64(c, (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    JS_SetPropertyStr(c, o, "dramLargest",
                      JS_NewFloat64(c, (double)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
    JS_SetPropertyStr(c, o, "dramMin", JS_NewFloat64(c, (double)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
    JS_SetPropertyStr(c, o, "psramFree", JS_NewFloat64(c, (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    JS_SetPropertyStr(c, o, "psramLargest",
                      JS_NewFloat64(c, (double)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
#else
    // 电脑上没分这两块，报 0，页面按“拿不到”处理。/ The host has no such pools; report 0 and let the page say so.
    JS_SetPropertyStr(c, o, "dramFree", JS_NewFloat64(c, 0));
    JS_SetPropertyStr(c, o, "dramLargest", JS_NewFloat64(c, 0));
    JS_SetPropertyStr(c, o, "dramMin", JS_NewFloat64(c, 0));
    JS_SetPropertyStr(c, o, "psramFree", JS_NewFloat64(c, 0));
    JS_SetPropertyStr(c, o, "psramLargest", JS_NewFloat64(c, 0));
#endif
    return o;
}

static void put_fn(JSValueConst obj, const char* name, JSCFunction* fn, int argc) {
    JS_SetPropertyStr(s_ctx, obj, name, JS_NewCFunction(s_ctx, fn, name, argc));
}


/* ---- 联网（异步，Promise）/ Networking (async, Promises) ---- */

// 发出去还没回来的请求：回来时按编号找到对应的 Promise。/ Requests in flight; results find their Promise by id.
typedef enum { PK_CALL, PK_HOST, PK_DOWNLOAD, PK_PAIR_POLL, PK_SCAN, PK_PACK, PK_RELEASE, PK_UNPACK } pkind_t;
#define MAX_PENDING 8
typedef struct {
    int job;
    pkind_t kind;
    JSValue resolve, reject;
    JSValue progress;     // remote.save 的 onProgress（没有是 0 值）/ remote.save's onProgress (zero when absent)
    int64_t progress_ms;  // 上次报进度的时间 / When progress was last reported
    size_t progress_done;
    char cache[260];   // remote.call 的缓存文件，或 PK_PACK 要存进的打包缓存路径 / remote.call cache file, or the pack
                       // cache path a PK_PACK download goes into
} pending_t;
static pending_t s_pending_calls[MAX_PENDING];
static char* s_manifest;   // 当前应用的 manifest（判断哪些函数能缓存）/ Current app's manifest (which calls cache)

static JSValue promise_for(JSContext* c, int job, pkind_t kind, const char* cache) {
    if (!job) return JS_ThrowInternalError(c, "network queue is full");
    for (int i = 0; i < MAX_PENDING; i++) {
        pending_t* q = &s_pending_calls[i];
        if (q->job) continue;
        JSValue fns[2];
        JSValue promise = JS_NewPromiseCapability(c, fns);
        if (JS_IsException(promise)) return promise;
        *q = (pending_t){.job = job, .kind = kind, .resolve = fns[0], .reject = fns[1]};
        snprintf(q->cache, sizeof(q->cache), "%s", cache ? cache : "");
        return promise;
    }
    return JS_ThrowInternalError(c, "too many requests in flight");
}

static void pending_clear(void) {
    for (int i = 0; i < MAX_PENDING; i++) {
        pending_t* q = &s_pending_calls[i];
        if (!q->job) continue;
        if (s_ctx) {
            JS_FreeValue(s_ctx, q->resolve);
            JS_FreeValue(s_ctx, q->reject);
            if (JS_IsFunction(s_ctx, q->progress)) JS_FreeValue(s_ctx, q->progress);
        }
        *q = (pending_t){0};
    }
}

static const tos_pkg_app_t* pkg_of(const tos_js_app_t* a);

static JSValue error_value(JSContext* c, const char* msg) {
    JSValue e = JS_NewError(c);
    JS_SetPropertyStr(c, e, "message", JS_NewString(c, msg));
    return e;
}

static char* read_text(const char* path, size_t max) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    char* buf = heap_caps_malloc(max + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const size_t n = buf ? fread(buf, 1, max, f) : 0;
    fclose(f);
    if (buf) buf[n] = 0;
    return buf;
}

// remote.call(fn, args)：调本应用 server.js 里的函数；manifest 的 remote.cache 里列了的函数，成功结果存起来，
// 连不上时拿缓存（结果上带 $cachedAt）。/ remote.call(fn, args): call a function of this app's server.js; for
// functions listed in manifest remote.cache, successful results are stored and served when the host is unreachable
// (with $cachedAt on the result).
static JSValue js_remote_call(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const tos_pkg_app_t* pkg = pkg_of(s_app);
    if (!pkg) return JS_ThrowTypeError(c, "remote.call is only for installed apps");
    const char* fn = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!fn) return JS_EXCEPTION;
    bool ok_name = fn[0] && strlen(fn) < 64;
    for (const char* q = fn; *q && ok_name; q++)
        ok_name = (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_';
    if (!ok_name) {
        JS_FreeCString(c, fn);
        return JS_ThrowTypeError(c, "bad function name");
    }
    JSValue wrap = JS_NewObject(c);
    JS_SetPropertyStr(c, wrap, "args", argc > 1 ? JS_DupValue(c, argv[1]) : JS_NewObject(c));
    JSValue json = JS_JSONStringify(c, wrap, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(c, wrap);
    const char* body = JS_IsException(json) ? NULL : JS_ToCString(c, json);
    JS_FreeValue(c, json);
    if (!body) {
        JS_FreeCString(c, fn);
        return JS_EXCEPTION;
    }
    char path[160], cache[200] = "";
    snprintf(path, sizeof(path), "/v1/apps/%s/call/%s", pkg->id, fn);
    const char* cache_list = s_manifest ? tos_json_find(tos_json_find(s_manifest, "remote"), "cache") : NULL;
    if (cache_list && *cache_list == '{' && tos_json_find(cache_list, fn)) {
        uint32_t h = 2166136261u;
        for (const char* q = body; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
        // 离线缓存存进打包缓存（一个应用两个段文件），不一次调用一个小文件。/ The offline cache goes into a pack
        // cache (two segment files per app), not one small file per call.
        snprintf(cache, sizeof(cache), "%s/%s/cache/call.pack#%.30s-%08x", s_data_root, pkg->id, fn, (unsigned)h);
    }
    const tos_net_req_t req = {.path = path, .body = body, .app_hash = pkg->hash};
    const int job = tos_net_submit(&req);
    JS_FreeCString(c, body);
    JS_FreeCString(c, fn);
    return promise_for(c, job, PK_CALL, cache);
}

/* ---- 卡上文件 / Card files ---- */

// manifest.permissions 里有没有这一项。/ Whether manifest.permissions lists this one.
static bool has_perm(const char* name) {
    const char* perms = s_manifest ? tos_json_find(s_manifest, "permissions") : NULL;
    if (!perms || *perms != '[') return false;
    char want[40];
    snprintf(want, sizeof(want), "\"%s\"", name);
    const char* end = strchr(perms, ']');
    const char* hit = strstr(perms, want);
    return hit && (!end || hit < end);
}

static bool is_launcher(void);

// 应用给的路径换成卡上路径：“data:”是应用自己的数据目录，“books:”是卡上书库（要 library 权限），“comics:”是卡上
// 漫画（要 comics 权限），“pictures:”是共享图片（要 pictures 权限，桌面也能用）。不许 ..、反斜杠和空段。
// Map an app path to a card path: "data:" is the app's own data folder, "books:" the card library (needs the library
// permission), "comics:" the card comics (needs the comics permission) and "pictures:" the shared pictures (needs the
// pictures permission; the launcher may too). No "..", backslashes or empty segments.
static bool card_path(JSContext* c, const char* in, char* out, size_t cap) {
    const char* rest;
    char base[200];
    if (!strncmp(in, "data:", 5)) {
        rest = in + 5;
        data_dir(base, sizeof(base));
    } else if (!strncmp(in, "books:", 6)) {
        if (!has_perm("library")) {
            JS_ThrowTypeError(c, "books: needs the library permission");
            return false;
        }
        rest = in + 6;
        snprintf(base, sizeof(base), "/sdcard/books");
    } else if (!strncmp(in, "comics:", 7)) {
        if (!has_perm("comics")) {
            JS_ThrowTypeError(c, "comics: needs the comics permission");
            return false;
        }
        rest = in + 7;
        snprintf(base, sizeof(base), "/sdcard/comics");
    } else if (!strncmp(in, "card:", 5)) {
        // 整张卡（文件管理器用）：要 files 权限。/ The whole card (for a file manager): needs the files permission.
        if (!has_perm("files")) {
            JS_ThrowTypeError(c, "card: needs the files permission");
            return false;
        }
        rest = in + 5;
        snprintf(base, sizeof(base), "/sdcard");
    } else if (!strncmp(in, "pictures:", 9)) {
        if (!has_perm("pictures") && !is_launcher()) {
            JS_ThrowTypeError(c, "pictures: needs the pictures permission");
            return false;
        }
        rest = in + 9;
        snprintf(base, sizeof(base), "/sdcard/pictures");
    } else {
        JS_ThrowTypeError(c, "path must start with data:, books:, comics:, pictures: or card:");
        return false;
    }
    while (*rest == '/') rest++;
    // 长度只看拼好的整条路径放不放得进调用方的缓冲区（多是 400 字节，书名一百多个汉字也够），不再另设 160 字节：
    // 以前书名超过约 50 个汉字就打不开、删不掉。/ Length is checked only against the caller's buffer for the whole
    // path (mostly 400 bytes, enough for a title of over a hundred Chinese characters), with no separate 160-byte cap:
    // that used to leave books with titles over about 50 Chinese characters unable to open or be deleted.
    if (strchr(rest, '\\') || strstr(rest, "//") || strlen(base) + 1 + strlen(rest) >= cap) {
        JS_ThrowTypeError(c, "bad path");
        return false;
    }
    for (const char* p = rest; *p;) {
        const char* seg_end = strchr(p, '/');
        const size_t n = seg_end ? (size_t)(seg_end - p) : strlen(p);
        if ((n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) {
            JS_ThrowTypeError(c, "bad path");
            return false;
        }
        p += n + (seg_end ? 1 : 0);
    }
    // 上面已经确认放得下，直接拼。/ Already known to fit, so join directly.
    const size_t bl = strlen(base), rl = strlen(rest);
    memcpy(out, base, bl);
    size_t o = bl;
    if (rl) {
        out[o++] = '/';
        memcpy(out + o, rest, rl);
        o += rl;
    }
    out[o] = 0;
    return true;
}

// 读卡的时间不算进应用的执行时间：时限往后顺延读卡花掉的那么多。目录大时 FAT 上查一个文件要从目录头找起，书多的
// 书架光列目录、查封面就能用掉好几秒，以前会超时被结束。只顺延、不重置，应用自己的死循环照样会超时。
// Card reads do not count against the app: the deadline moves back by the time the read took. In a big FAT directory
// each lookup walks from the start, so a large bookshelf could spend seconds just listing and checking covers and
// used to be ended for timing out. The deadline is extended, not reset, so a runaway loop still times out.
typedef struct {
    int64_t saved, t0;
} io_pause_t;

static io_pause_t io_pause(void) {
    io_pause_t p = {s_deadline, now_ms()};
    s_deadline = 0;
    return p;
}

static void io_resume(io_pause_t p) {
    s_deadline = p.saved ? p.saved + (now_ms() - p.t0) : 0;
}

#ifdef ESP_PLATFORM
// 直接用 FatFs 一遍读完目录：逐项读的时候名字、大小、是不是文件夹都在，不用再一个个 stat（FAT 上每次 stat 都从目录头
// 找起，几百个文件就要好几秒）。只管 TF 卡（/sdcard，FatFs 0 号盘，设备上唯一的 FAT）；打不开返回 false，调用方退回
// readdir + stat。名字编码和 readdir 给的一样（都是 FatFs 的 UTF-8）。/ Read the directory in one pass with FatFs:
// each entry already carries the name, size and folder flag, so no stat per file (on FAT every stat walks from the
// directory start, seconds for a few hundred files). TF card only (/sdcard, FatFs drive 0, the device's only FAT);
// returns false when it will not open and the caller falls back to readdir + stat. Names come in the same encoding as
// readdir's (FatFs UTF-8 in both).
static bool fat_list(JSContext* c, const char* path, JSValue arr, uint32_t* n) {
    if (strncmp(path, "/sdcard", 7) != 0 || (path[7] && path[7] != '/')) return false;
    char fp[420];
    snprintf(fp, sizeof(fp), "0:%s", path[7] ? path + 7 : "/");
    FF_DIR dir;
    if (f_opendir(&dir, fp) != FR_OK) return false;
    FILINFO fi;
    while (*n < 2000 && f_readdir(&dir, &fi) == FR_OK && fi.fname[0]) {
        if (fi.fname[0] == '.') continue;
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "name", JS_NewString(c, fi.fname));
        JS_SetPropertyStr(c, o, "size", JS_NewFloat64(c, (double)fi.fsize));
        JS_SetPropertyStr(c, o, "dir", JS_NewBool(c, (fi.fattrib & AM_DIR) != 0));
        JS_SetPropertyUint32(c, arr, (*n)++, o);
    }
    f_closedir(&dir);
    return true;
}
#endif

/* ---- fs.stat 的目录快照 / Directory snapshots for fs.stat ---- */

// FAT 上每次 stat 都从目录头找起：书架画一百本书、每本查两个封面，就是几百次从头找，界面卡一两秒。fs.stat 第一次问到
// 一个文件夹时用 FatFs 一遍读完它（名字、大小、是不是文件夹），存成快照，之后同一个文件夹里的都在内存里查。快照两秒
// 过期；应用写、删、复制、下载文件，装卸应用，传书结束，都马上作废。名字按 FAT 的规矩不分大小写（ASCII）；含非 ASCII
// 字母或短名（~）在快照里没找到时，照旧问一次卡。只在设备上（FatFs）。
// On FAT every stat walks the directory from its start: a shelf drawing a hundred books with two cover checks each
// walks it hundreds of times and holds the screen for a second or two. The first fs.stat into a folder reads it in
// one FatFs pass (names, sizes, folder flags) into a snapshot; later checks in that folder are answered from memory.
// Snapshots expire after two seconds and are dropped at once when an app writes, removes, copies or downloads files,
// on installs and uninstalls, and when a transfer ends. Names compare case-insensitively (ASCII) as FAT does; a name
// with non-ASCII bytes or a short-name tilde that the snapshot lacks is still asked of the card. Device only (FatFs).
#define SNAP_N 4
#define SNAP_MS 2000
#define SNAP_MAX 2000

typedef struct {
    uint32_t hash;
    uint32_t size;
    uint32_t name;   // 名字在 names 里的偏移 / Offset of the name in names
    bool dir;
} snap_ent_t;

typedef struct {
    char path[400];
    int64_t at;      // 0 是空 / 0 is empty
    snap_ent_t* v;
    int n;
    char* names;
} snap_t;

static snap_t s_snaps[SNAP_N];

static void stat_forget(void) {
    for (int i = 0; i < SNAP_N; i++) {
        heap_caps_free(s_snaps[i].v);
        heap_caps_free(s_snaps[i].names);
        memset(&s_snaps[i], 0, sizeof(s_snaps[i]));
    }
}

#ifdef ESP_PLATFORM
static uint32_t name_hash(const char* k) {
    uint32_t h = 2166136261u;
    for (; *k; k++) {
        uint8_t ch = (uint8_t)*k;
        if (ch >= 'A' && ch <= 'Z') ch = (uint8_t)(ch + 32);
        h = (h ^ ch) * 16777619u;
    }
    return h;
}

static snap_t* snap_take(const char* dirpath) {
    const int64_t now = now_ms();
    snap_t* free_s = &s_snaps[0];
    for (int i = 0; i < SNAP_N; i++) {
        snap_t* sn = &s_snaps[i];
        if (sn->at && now - sn->at < SNAP_MS && !strcmp(sn->path, dirpath)) return sn;
        if (!sn->at || sn->at < free_s->at) free_s = sn;
    }
    if (strncmp(dirpath, "/sdcard", 7) != 0 || (dirpath[7] && dirpath[7] != '/')) return NULL;
    char fp[420];
    snprintf(fp, sizeof(fp), "0:%s", dirpath[7] ? dirpath + 7 : "/");
    FF_DIR dir;
    if (f_opendir(&dir, fp) != FR_OK) return NULL;
    snap_t* sn = free_s;
    heap_caps_free(sn->v);
    heap_caps_free(sn->names);
    memset(sn, 0, sizeof(*sn));
    size_t cap = 64, ncap = 4096, nlen = 0;
    sn->v = heap_caps_malloc(cap * sizeof(snap_ent_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    sn->names = heap_caps_malloc(ncap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = sn->v && sn->names;
    FILINFO fi;
    while (ok && f_readdir(&dir, &fi) == FR_OK && fi.fname[0]) {
        if (sn->n >= SNAP_MAX) {
            ok = false;   // 太大不缓存，照旧问卡 / Too big to snapshot; ask the card as before
            break;
        }
        const size_t l = strlen(fi.fname) + 1;
        if ((size_t)sn->n == cap) {
            snap_ent_t* v = heap_caps_realloc(sn->v, cap * 2 * sizeof(snap_ent_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!v) ok = false;
            else sn->v = v, cap *= 2;
        }
        if (ok && nlen + l > ncap) {
            while (nlen + l > ncap) ncap *= 2;
            char* nm = heap_caps_realloc(sn->names, ncap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!nm) ok = false;
            else sn->names = nm;
        }
        if (!ok) break;
        memcpy(sn->names + nlen, fi.fname, l);
        sn->v[sn->n++] = (snap_ent_t){.hash = name_hash(fi.fname), .size = (uint32_t)fi.fsize, .name = (uint32_t)nlen,
                                      .dir = (fi.fattrib & AM_DIR) != 0};
        nlen += l;
    }
    f_closedir(&dir);
    if (!ok) {
        heap_caps_free(sn->v);
        heap_caps_free(sn->names);
        memset(sn, 0, sizeof(*sn));
        return NULL;
    }
    snprintf(sn->path, sizeof(sn->path), "%s", dirpath);
    sn->at = now;
    return sn;
}

// 用快照回答：1 有、0 没有、-1 说不准（调用方去问卡）。/ Answer from a snapshot: 1 present, 0 absent, -1 unsure (the
// caller asks the card).
static int snap_stat(const char* path, uint32_t* size, bool* is_dir) {
    const char* slash = strrchr(path, '/');
    if (!slash || slash == path || !slash[1] || (size_t)(slash - path) >= sizeof(s_snaps[0].path)) return -1;
    char dirpath[400];
    memcpy(dirpath, path, (size_t)(slash - path));
    dirpath[slash - path] = 0;
    const char* name = slash + 1;
    snap_t* sn = snap_take(dirpath);
    if (!sn) return -1;
    const uint32_t h = name_hash(name);
    for (int i = 0; i < sn->n; i++) {
        if (sn->v[i].hash != h || strcasecmp(sn->names + sn->v[i].name, name)) continue;
        *size = sn->v[i].size;
        *is_dir = sn->v[i].dir;
        return 1;
    }
    for (const char* q = name; *q; q++)
        if ((uint8_t)*q >= 0x80 || *q == '~') return -1;
    return 0;
}
#endif

// fs.list(dir) → [{name, size, dir}]，没有这个目录给空数组。/ An empty array when the folder does not exist.
static JSValue js_fs_list(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* in = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!in) return JS_EXCEPTION;
    char path[400];
    const bool ok = card_path(c, in, path, sizeof(path));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(c);
    const io_pause_t io = io_pause();
    uint32_t i = 0;
#ifdef ESP_PLATFORM
    if (fat_list(c, path, arr, &i)) {
        const int64_t ms = now_ms() - io.t0;
        if (ms > 100) ESP_LOGI(TAG, "fs.list %s: %u entries in %lld ms", path, (unsigned)i, (long long)ms);
        io_resume(io);
        return arr;
    }
#endif
    DIR* d = opendir(path);
#ifdef ESP_PLATFORM
    // 目录在、FatFs 却打不开：记一行（目录不存在时两种都打不开，不记）。/ The folder exists yet FatFs will not open
    // it: log a line (a missing folder fails both ways and is not logged).
    if (d) ESP_LOGW(TAG, "fs.list %s: FatFs listing unavailable, using readdir", path);
#endif
    struct dirent* e;
    while (d && (e = readdir(d)) && i < 2000) {
        if (e->d_name[0] == '.') continue;
        char full[700];
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "name", JS_NewString(c, e->d_name));
        JS_SetPropertyStr(c, o, "size", JS_NewFloat64(c, (double)st.st_size));
        JS_SetPropertyStr(c, o, "dir", JS_NewBool(c, S_ISDIR(st.st_mode)));
        JS_SetPropertyUint32(c, arr, i++, o);
    }
    if (d) closedir(d);
    io_resume(io);
    return arr;
}

// fs.stat(path) → {size, dir} 或 null。/ {size, dir} or null.
static JSValue js_fs_stat(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* in = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!in) return JS_EXCEPTION;
    char path[400];
    const bool ok = card_path(c, in, path, sizeof(path));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    size_t plen = 0;
    char pb[200], pk[64];
    if (tos_pack_split(path, pb, sizeof(pb), pk, sizeof(pk))) {
        // 打包缓存里的一条。/ An entry in a pack cache.
        if (!tos_pack_stat(path, &plen)) return JS_NULL;
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "size", JS_NewFloat64(c, (double)plen));
        JS_SetPropertyStr(c, o, "dir", JS_FALSE);
        return o;
    }
    struct stat st;
    const io_pause_t io = io_pause();
#ifdef ESP_PLATFORM
    uint32_t ssize = 0;
    bool sdir = false;
    const int known = snap_stat(path, &ssize, &sdir);
    if (known >= 0) {
        io_resume(io);
        if (!known) return JS_NULL;
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "size", JS_NewFloat64(c, (double)ssize));
        JS_SetPropertyStr(c, o, "dir", JS_NewBool(c, sdir));
        return o;
    }
#endif
    const int rc = stat(path, &st);
    io_resume(io);
    if (rc != 0) return JS_NULL;
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "size", JS_NewFloat64(c, (double)st.st_size));
    JS_SetPropertyStr(c, o, "dir", JS_NewBool(c, S_ISDIR(st.st_mode)));
    return o;
}

// fs.readText(path) → 字符串，没有给 null；fs.writeText(path, text) → 是否写好。都认打包缓存（"….pack#key"），
// 正文、评论这类按条缓存的文字存那里，不在卡上一条一个小文件。最多 256 KB。
// fs.readText(path) → a string, null when absent; fs.writeText(path, text) → whether it was written. Both understand
// pack caches ("….pack#key"), where per-entry text such as post bodies and comments belongs instead of one small file
// each on the card. At most 256 KB.
#define TEXT_MAX (256 * 1024)
static JSValue js_fs_read_text(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* in = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!in) return JS_EXCEPTION;
    char path[400];
    const bool ok = card_path(c, in, path, sizeof(path));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    char pb[200], pk[64];
    size_t len = 0;
    uint8_t* data = NULL;
    if (tos_pack_split(path, pb, sizeof(pb), pk, sizeof(pk))) {
        data = tos_pack_read(path, &len);
    } else {
        FILE* f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            data = n >= 0 && n <= TEXT_MAX ? heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
            if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
                heap_caps_free(data);
                data = NULL;
            }
            len = data ? (size_t)n : 0;
            fclose(f);
        }
    }
    if (!data) return JS_NULL;
    JSValue s = JS_NewStringLen(c, (const char*)data, len);
    heap_caps_free(data);
    return s;
}

static JSValue js_fs_write_text(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    stat_forget();
    const char* in = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!in) return JS_EXCEPTION;
    char path[400];
    const bool ok = card_path(c, in, path, sizeof(path));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    size_t len = 0;
    const char* text = argc > 1 ? JS_ToCStringLen(c, &len, argv[1]) : NULL;
    if (!text) return JS_EXCEPTION;
    bool done = false;
    char pb[200], pk[64];
    if (len > TEXT_MAX) {
        done = false;
    } else if (tos_pack_split(path, pb, sizeof(pb), pk, sizeof(pk))) {
        done = tos_pack_put(path, (const uint8_t*)text, len);
    } else {
        char tmp[408];
        snprintf(tmp, sizeof(tmp), "%s.tmp", path);
        FILE* f = fopen(tmp, "wb");
        done = f && fwrite(text, 1, len, f) == len;
        if (f) done = fclose(f) == 0 && done;
        if (done) {
            remove(path);
            done = rename(tmp, path) == 0;
        }
        if (!done) remove(tmp);
    }
    JS_FreeCString(c, text);
    return JS_NewBool(c, done);
}

// fs.remove(path) → 是否删掉（只删文件）。/ Whether it was removed (files only).
static JSValue js_fs_remove(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* in = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!in) return JS_EXCEPTION;
    char path[400];
    const bool ok = card_path(c, in, path, sizeof(path));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    char pb[200], pk[64];
    if (tos_pack_split(path, pb, sizeof(pb), pk, sizeof(pk))) return JS_NewBool(c, tos_pack_stat(path, NULL) && tos_pack_put(path, NULL, 0));
    struct stat st;
    stat_forget();
    const bool removed = stat(path, &st) == 0 && !S_ISDIR(st.st_mode) && remove(path) == 0;
    // 删的是书：它在卡上存的目录一起删。/ A book was removed: its stored index goes too.
    if (removed) {
        tos_ui_read_index_forget(path);
        tos_pack_recheck();
    }
    return JS_NewBool(c, removed);
}

// remote.save(ref, dest) → Promise<true>：把 server.js 存的 blob 下载到卡上（先写 .part 再改名）。
// remote.save(ref, dest) → Promise<true>: download a blob stored by server.js to the card (.part first, then
// renamed).
static JSValue js_remote_save(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const tos_pkg_app_t* pkg = pkg_of(s_app);
    if (!pkg) return JS_ThrowTypeError(c, "remote.save is only for installed apps");
    char sha[72] = "";
    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValue v = JS_GetPropertyStr(c, argv[0], "$blob");
        const char* s = JS_IsString(v) ? JS_ToCString(c, v) : NULL;
        if (s) {
            snprintf(sha, sizeof(sha), "%s", s);
            JS_FreeCString(c, s);
        }
        JS_FreeValue(c, v);
    }
    bool hex = strlen(sha) == 64;
    for (int i = 0; hex && sha[i]; i++) hex = (sha[i] >= '0' && sha[i] <= '9') || (sha[i] >= 'a' && sha[i] <= 'f');
    if (!hex) return JS_ThrowTypeError(c, "remote.save needs a blob reference from server.js");
    const char* in = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    if (!in) return JS_EXCEPTION;
    char dest[400];
    const bool ok = card_path(c, in, dest, sizeof(dest));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    char path[200];
    snprintf(path, sizeof(path), "/v1/apps/%s/blob/%s", pkg->id, sha);
    // 存进打包缓存（"….pack#key"）：下到内存、最多 2 MB，回来再追加。/ Into a pack cache ("….pack#key"): fetched into
    // memory, up to 2 MB, and appended on return.
    char pb[200], pk[64];
    if (tos_pack_split(dest, pb, sizeof(pb), pk, sizeof(pk))) {
        const tos_net_req_t req = {.path = path, .app_hash = pkg->hash, .max_body = 2 * 1024 * 1024};
        return promise_for(c, tos_net_submit(&req), PK_PACK, dest);
    }
    const tos_net_req_t req = {.path = path, .save_to = dest, .app_hash = pkg->hash};
    const int job = tos_net_submit(&req);
    JSValue p = promise_for(c, job, PK_DOWNLOAD, NULL);
    // remote.save(ref, dest, {onProgress})：下载中大约每半秒报一次 {done, total}（字节，宿主没给长度时 total 为 0）。
    // remote.save(ref, dest, {onProgress}): about every half second while downloading, {done, total} in bytes (total 0
    // when the host gave no length).
    if (!JS_IsException(p) && argc > 2 && JS_IsObject(argv[2])) {
        JSValue fn = JS_GetPropertyStr(c, argv[2], "onProgress");
        pending_t* q = NULL;
        for (int i = 0; i < MAX_PENDING; i++)
            if (s_pending_calls[i].job == job) q = &s_pending_calls[i];
        if (q && JS_IsFunction(c, fn)) q->progress = fn;
        else JS_FreeValue(c, fn);
    }
    return p;
}

// remote.unpack(blob, "data:thumbs.pack") → Promise<条数>：宿主用 ctx.zip 打的一包（只用存储方式）下到内存，每个条目
// 追加进这个打包缓存，键是条目名去掉扩展名（"123.jpg" 存成 "thumbs.pack#123"）。一批缩略图一次取完，不用每张都来回
// 三趟。固件 0.0.22 起；老固件没有，应用写 if (remote.unpack)。/ remote.unpack(blob, "data:thumbs.pack") →
// Promise<count>: a stored-only zip from ctx.zip is fetched into memory and each entry appended to this pack cache
// keyed by its name without the extension ("123.jpg" becomes "thumbs.pack#123"). A batch of thumbnails in one go
// instead of three round trips each. Firmware 0.0.22 on; older firmware lacks it, so apps check if (remote.unpack).
static JSValue js_remote_unpack(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const tos_pkg_app_t* pkg = pkg_of(s_app);
    if (!pkg) return JS_ThrowTypeError(c, "remote.unpack is only for installed apps");
    char sha[72] = "";
    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValue v = JS_GetPropertyStr(c, argv[0], "$blob");
        const char* s = JS_IsString(v) ? JS_ToCString(c, v) : NULL;
        if (s) {
            snprintf(sha, sizeof(sha), "%s", s);
            JS_FreeCString(c, s);
        }
        JS_FreeValue(c, v);
    }
    bool hex = strlen(sha) == 64;
    for (int i = 0; hex && sha[i]; i++) hex = (sha[i] >= '0' && sha[i] <= '9') || (sha[i] >= 'a' && sha[i] <= 'f');
    if (!hex) return JS_ThrowTypeError(c, "remote.unpack needs a blob reference from server.js");
    const char* in = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    if (!in) return JS_EXCEPTION;
    char dest[400];
    const bool ok = card_path(c, in, dest, sizeof(dest));
    JS_FreeCString(c, in);
    if (!ok) return JS_EXCEPTION;
    const size_t dl = strlen(dest);
    if (dl < 6 || strcmp(dest + dl - 5, ".pack") || strchr(dest, '#')) {
        return JS_ThrowTypeError(c, "remote.unpack needs a pack name such as data:thumbs.pack");
    }
    char path[200];
    snprintf(path, sizeof(path), "/v1/apps/%s/blob/%s", pkg->id, sha);
    const tos_net_req_t req = {.path = path, .app_hash = pkg->hash, .max_body = 2 * 1024 * 1024};
    return promise_for(c, tos_net_submit(&req), PK_UNPACK, dest);
}

static uint16_t zip16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t zip32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// 解内存里一个只用存储方式的 zip，按中央目录逐条追加进打包缓存 pack；条目名只认字母、数字、点、横线、下划线，压缩过
// 的、越界的跳过。返回存进去几条，格式不对返回 -1。/ Unpack a stored-only zip in memory into the pack cache, entry by
// entry from the central directory; names may hold only letters, digits, dot, dash and underscore, and compressed or
// out-of-range entries are skipped. Returns how many were stored, -1 when the format is wrong.
static int unpack_stored_zip(const uint8_t* z, size_t n, const char* pack) {
    if (!z || n < 22) return -1;
    size_t e = n - 22;
    while (zip32(z + e) != 0x06054b50) {
        if (e == 0 || n - e > 22 + 65535) return -1;
        e--;
    }
    const unsigned count = zip16(z + e + 10);
    const size_t cd_size = zip32(z + e + 12), cd_off = zip32(z + e + 16);
    if (cd_off > e || cd_size > e - cd_off) return -1;
    size_t p = cd_off;
    int saved = 0;
    for (unsigned i = 0; i < count; i++) {
        if (p + 46 > e || zip32(z + p) != 0x02014b50) return saved ? saved : -1;
        const unsigned method = zip16(z + p + 10);
        const size_t csize = zip32(z + p + 20), usize = zip32(z + p + 24);
        const unsigned nlen = zip16(z + p + 28), xlen = zip16(z + p + 30), clen = zip16(z + p + 32);
        const size_t loff = zip32(z + p + 42);
        const char* name = (const char*)z + p + 46;
        p += 46 + (size_t)nlen + xlen + clen;
        if (p > e || method != 0 || csize != usize || nlen == 0 || nlen > 63 || loff + 30 > n || zip32(z + loff) != 0x04034b50)
            continue;
        const size_t data = loff + 30 + zip16(z + loff + 26) + zip16(z + loff + 28);
        if (data > n || csize > n - data) continue;
        unsigned klen = nlen;
        for (unsigned k = nlen; k > 0; k--)
            if (name[k - 1] == '.') {
                klen = k - 1;
                break;
            }
        bool good = klen > 0;
        for (unsigned k = 0; good && k < klen; k++) {
            const char ch = name[k];
            good = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '-' || ch == '_' || ch == '.';
        }
        if (!good) continue;
        char path[330];
        snprintf(path, sizeof(path), "%s#%.*s", pack, (int)klen, name);
        if (tos_pack_put(path, z + data, csize)) saved++;
    }
    return saved;
}

static int prop_int_or(JSContext* c, JSValueConst o, const char* key, int def) {
    JSValue v = JS_GetPropertyStr(c, o, key);
    int32_t n = def;
    if (JS_IsNumber(v)) JS_ToInt32(c, &n, v);
    JS_FreeValue(c, v);
    return n;
}

// ui.read({src, chapter, offset, px, saveTo, onProgress}) → Promise<{chapter, offset, pct, px} | {error}>：整屏打开系统
// 阅读页；src 是卡上路径（TXT、EPUB、CBZ 或单张 JPEG / PNG）；saveTo 给一个目录（一般是 pictures:…）时看漫画工具条有
// “存图”；读的时候换章或翻几页调一次 onProgress，退出时 Promise 交回最后的位置。
// Opens the system reading page full screen; src is a card path (TXT, EPUB, CBZ or a single JPEG / PNG); with saveTo
// (a folder, usually pictures:…) the comic toolbar offers "存图"; onProgress runs on a chapter change or every few
// turns, and on exit the Promise gives the last position.
// ui.note(text)：当前页下方马上亮一个小提示（比如“正在打开…”），页面下次重画时消失；固件 0.0.22 起，老固件没有，
// 应用写 ui.note && ui.note(...)。/ ui.note(text): flash a small note at the bottom of the current page at once (such
// as "正在打开…"), gone the next time the page draws; firmware 0.0.22 on, older firmware lacks it, so apps write
// ui.note && ui.note(...).
// ui.page() → {page, pages}：当前显示的是第几页（从 0 数）、一共几页；列表应用拿它先取眼前这一页的缩略图。固件
// 0.0.22 起。/ ui.page() → {page, pages}: the page shown (from 0) and the page count; list apps use it to fetch the
// thumbnails in view first. Firmware 0.0.22 on.
static JSValue js_page(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "page", JS_NewInt32(c, tos_ui_page()));
    JS_SetPropertyStr(c, o, "pages", JS_NewInt32(c, tos_ui_pages()));
    // at {block, offset}：这一页从正文第几块、这一块的第几个字开始（固件 0.0.36 起）。/ at {block, offset}: the body
    // block and character this page starts at (firmware 0.0.36+).
    int block, offset;
    if (tos_ui_page_top(&block, &offset)) {
        JSValue at = JS_NewObject(c);
        JS_SetPropertyStr(c, at, "block", JS_NewInt32(c, block));
        JS_SetPropertyStr(c, at, "offset", JS_NewInt32(c, offset));
        JS_SetPropertyStr(c, o, "at", at);
    }
    return o;
}

static JSValue js_note(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const char* s = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!s) return JS_UNDEFINED;
    const tos_present_t p = tos_ui_toast(s);
    JS_FreeCString(c, s);
    if (p.mode != TOS_REFRESH_NONE && s_fpresent_n < (int)(sizeof(s_fpresent) / sizeof(s_fpresent[0])))
        s_fpresent[s_fpresent_n++] = p;
    return JS_UNDEFINED;
}

static JSValue js_read(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (JS_IsFunction(c, s_read_resolve)) return JS_ThrowTypeError(c, "a book is already open");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c, "ui.read({src})");
    JSValue sv = JS_GetPropertyStr(c, argv[0], "src");
    const char* src = JS_IsString(sv) ? JS_ToCString(c, sv) : NULL;
    JS_FreeValue(c, sv);
    if (!src) return JS_ThrowTypeError(c, "ui.read needs src");
    memset(&s_read_req, 0, sizeof(s_read_req));
    const bool ok = card_path(c, src, s_read_req.path, sizeof(s_read_req.path));
    JS_FreeCString(c, src);
    if (!ok) return JS_EXCEPTION;
    s_read_req.chapter = prop_int_or(c, argv[0], "chapter", 0);
    s_read_req.offset = prop_int_or(c, argv[0], "offset", 0);
    s_read_req.px = prop_int_or(c, argv[0], "px", 40);
    // 漫画：rtl 从右往左翻；prev / next 为真时工具条亮“上一话 / 下一话”，点了 Promise 交回 action。/ Comics: rtl turns
    // right to left; with prev / next the toolbar lights "上一话 / 下一话", whose tap resolves with action.
    s_read_req.rtl = prop_bool(argv[0], "rtl");
    s_read_req.prev = prop_bool(argv[0], "prev");
    s_read_req.next = prop_bool(argv[0], "next");
    JSValue to = JS_GetPropertyStr(c, argv[0], "saveTo");
    const char* save = JS_IsString(to) ? JS_ToCString(c, to) : NULL;
    JS_FreeValue(c, to);
    if (save) {
        const bool save_ok = card_path(c, save, s_read_req.save_dir, sizeof(s_read_req.save_dir));
        JS_FreeCString(c, save);
        if (!save_ok) return JS_EXCEPTION;
    }
    JS_FreeValue(c, s_read_progress);
    s_read_progress = JS_GetPropertyStr(c, argv[0], "onProgress");
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(c, fns);
    if (JS_IsException(p)) return p;
    s_read_resolve = fns[0];
    JS_FreeValue(c, fns[1]);
    s_read_req_on = true;
    return p;
}

bool tos_js_take_read(tos_js_read_req_t* out) {
    if (!s_read_req_on) return false;
    s_read_req_on = false;
    *out = s_read_req;
    return true;
}

static JSValue read_pos_value(JSContext* c) {
    const tos_read_pos_t p = tos_ui_read_position();
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "chapter", JS_NewInt32(c, p.chapter));
    JS_SetPropertyStr(c, o, "offset", JS_NewInt32(c, p.offset));
    JS_SetPropertyStr(c, o, "pct", JS_NewInt32(c, p.pct));
    JS_SetPropertyStr(c, o, "px", JS_NewInt32(c, p.px));
    if (p.action) JS_SetPropertyStr(c, o, "action", JS_NewString(c, p.action < 0 ? "prev" : "next"));
    return o;
}

// os.host.*：只有桌面能用。/ os.host.*: launcher only.
static bool is_launcher(void) { return s_catalog_n > 0 && s_app == &s_catalog[0]; }

static JSValue js_host_status(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "hasWifi", JS_NewBool(c, st.has_wifi));
    JS_SetPropertyStr(c, o, "wifiFromTreader", JS_NewBool(c, st.wifi_from_treader));
    JS_SetPropertyStr(c, o, "ssid", JS_NewString(c, st.ssid));
    JS_SetPropertyStr(c, o, "hasHost", JS_NewBool(c, st.has_host));
    JS_SetPropertyStr(c, o, "host", JS_NewString(c, st.host));
    JS_SetPropertyStr(c, o, "paired", JS_NewBool(c, st.paired));
    JS_SetPropertyStr(c, o, "online", JS_NewBool(c, st.online));
    JS_SetPropertyStr(c, o, "wifiAlways", JS_NewBool(c, st.wifi_always));
    JS_SetPropertyStr(c, o, "wifiRssi", JS_NewInt32(c, st.wifi_rssi));
    JS_SetPropertyStr(c, o, "error", JS_NewString(c, st.last_error));
    return o;
}

// os.host.configure({host, ssid, password, useTreaderWifi})：改卡上 config.json，只有桌面能用。成功返回 true，写不进去
// 返回 false。/ Change config.json on the card; launcher only. true on success, false when it cannot be written.
static JSValue js_host_configure(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c, "configure({host, ssid, password})");
    const char* keys[3] = {"host", "ssid", "password"};
    const char* vals[3] = {NULL, NULL, NULL};
    for (int i = 0; i < 3; i++) {
        JSValue v = JS_GetPropertyStr(c, argv[0], keys[i]);
        if (JS_IsString(v)) vals[i] = JS_ToCString(c, v);
        JS_FreeValue(c, v);
    }
    JSValue u = JS_GetPropertyStr(c, argv[0], "useTreaderWifi");
    // wifiAlways 只在真的给了布尔值时才改；没给不动（0 不改，1 关，2 开）。/ wifiAlways changes only when a boolean is
    // actually given; otherwise keep it (0 keeps, 1 off, 2 on).
    JSValue wa = JS_GetPropertyStr(c, argv[0], "wifiAlways");
    const int wifi_always = JS_IsBool(wa) ? (JS_ToBool(c, wa) > 0 ? 2 : 1) : 0;
    JS_FreeValue(c, wa);
    const tos_net_config_t cfg = {.host = vals[0], .ssid = vals[1], .password = vals[2],
                                  .clear_wifi = JS_ToBool(c, u) > 0, .lock_idle = -1, .lock_mode = -1,
                                  .wifi_always = wifi_always};
    JS_FreeValue(c, u);
    const esp_err_t err = tos_net_configure(&cfg);
    for (int i = 0; i < 3; i++)
        if (vals[i]) JS_FreeCString(c, vals[i]);
    return JS_NewBool(c, err == ESP_OK);
}

/* ---- 键盘 / Keyboard ---- */

// ui.keyboard({title, value, placeholder, chinese}) → Promise<string|null>：直接打开系统键盘，确定给文字、取消给 null。
// 键盘由主循环在这一轮末尾打开（tos_js_take_kbd）。/ Opens the system keyboard directly; Go gives the text and cancel
// null. The main loop opens it at the end of this round (tos_js_take_kbd).
static JSValue js_keyboard(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (JS_IsFunction(c, s_kbd_resolve)) return JS_ThrowTypeError(c, "keyboard already open");
    memset(&s_kbd_req, 0, sizeof(s_kbd_req));
    s_kbd_req.chinese = true;
    if (argc > 0 && JS_IsObject(argv[0])) {
        const char* keys[3] = {"title", "value", "placeholder"};
        char* outs[3] = {s_kbd_req.title, s_kbd_req.value, s_kbd_req.placeholder};
        const size_t caps[3] = {sizeof(s_kbd_req.title), sizeof(s_kbd_req.value), sizeof(s_kbd_req.placeholder)};
        for (int i = 0; i < 3; i++) {
            JSValue v = JS_GetPropertyStr(c, argv[0], keys[i]);
            const char* s = JS_IsString(v) ? JS_ToCString(c, v) : NULL;
            if (s) {
                snprintf(outs[i], caps[i], "%s", s);
                JS_FreeCString(c, s);
            }
            JS_FreeValue(c, v);
        }
        JSValue ch = JS_GetPropertyStr(c, argv[0], "chinese");
        if (JS_IsBool(ch)) s_kbd_req.chinese = JS_ToBool(c, ch) > 0;
        JS_FreeValue(c, ch);
    }
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(c, fns);
    if (JS_IsException(p)) return p;
    s_kbd_resolve = fns[0];
    JS_FreeValue(c, fns[1]);
    s_kbd_req_on = true;
    return p;
}

bool tos_js_take_kbd(tos_js_kbd_req_t* out) {
    if (!s_kbd_req_on) return false;
    s_kbd_req_on = false;
    *out = s_kbd_req;
    return true;
}

/* ---- 显示与系统信息 / Display and system info ---- */

static char s_info_version[32], s_info_font[64];
static char s_info_device[64];
static bool s_info_updates=true;
void tos_js_set_device(const char* name, bool firmware_updates) {
    snprintf(s_info_device,sizeof(s_info_device),"%s",name?name:"");
    s_info_updates=firmware_updates;
}
void tos_js_set_info(const char* version, const char* font) {
    snprintf(s_info_version, sizeof(s_info_version), "%s", version ? version : "");
    snprintf(s_info_font, sizeof(s_info_font), "%s", font ? font : "");
}

// os.info() → {version, font, ime}：ime 表示键盘有拼音（词库编进固件后不再看卡上的文件）。/ ime tells whether the
// keyboard has pinyin (with the lexicon built into the firmware, the card file no longer matters).
static JSValue js_info(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "version", JS_NewString(c, s_info_version));
    // 内建字体的名字是 ttf_font_display_name() 给的中文“内建”（tos_font 不依赖 tos_i18n），在这里按当前语言换。
    // The built-in font is named "内建" in Chinese by ttf_font_display_name() (tos_font does not depend on tos_i18n);
    // it is swapped for the current language here.
    JS_SetPropertyStr(c, o, "font", JS_NewString(c, strcmp(s_info_font, "内建") ? s_info_font : T("内建")));
    JS_SetPropertyStr(c,o,"device",JS_NewString(c,s_info_device));
    JS_SetPropertyStr(c,o,"firmwareUpdates",JS_NewBool(c,s_info_updates));
    // 设备支持的应用运行时版本（固件 0.0.12 起；没有这一项就是 1）。/ The app runtime version the device supports
    // (from firmware 0.0.12; absent means 1).
    JS_SetPropertyStr(c, o, "runtime", JS_NewInt32(c, TOS_RUNTIME_VERSION));
    JS_SetPropertyStr(c, o, "ime", JS_NewBool(c, pinyin_ime_available()));
    // 蓝牙能力名的数组（固件 0.0.26 之后才有；没有蓝牙是空数组）。/ Array of Bluetooth capability names (firmware
    // after 0.0.26; an empty array without Bluetooth).
    JSValue bt = JS_NewArray(c);
    const uint32_t caps = tos_bt_caps();
    uint32_t n = 0;
    for (int i = 0; i < TOS_BT_CAP_COUNT; i++)
        if (caps & (1u << i)) JS_SetPropertyUint32(c, bt, n++, JS_NewString(c, tos_bt_cap_name(i)));
    JS_SetPropertyStr(c, o, "bt", bt);
    return o;
}

// 蓝牙（固件 0.0.26 之后）：os.bt.supported() 有没有蓝牙；os.bt.state() 开没开、连着谁；os.bt.bonds() 配对过的设备。
// 开关、扫描、连接、忘记、学按键只有桌面（设置）能调。/ Bluetooth (firmware after 0.0.26): os.bt.supported() whether
// there is Bluetooth; os.bt.state() whether it is on and what is connected; os.bt.bonds() the paired devices.
// Switching, scanning, connecting, forgetting and learning keys are launcher (Settings) only.
static JSValue js_bt_supported(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewBool(c, tos_bt_caps() != 0);
}
static JSValue js_bt_state(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_bt_state_t st;
    tos_bt_state(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "on", JS_NewBool(c, st.on));
    JS_SetPropertyStr(c, o, "running", JS_NewBool(c, st.running));
    JS_SetPropertyStr(c, o, "scanning", JS_NewBool(c, st.scanning));
    JS_SetPropertyStr(c, o, "connecting", JS_NewBool(c, st.connecting));
    JS_SetPropertyStr(c, o, "connected", JS_NewBool(c, st.connected));
    JS_SetPropertyStr(c, o, "name", JS_NewString(c, st.name));
    JS_SetPropertyStr(c, o, "addr", JS_NewString(c, st.addr));
    JS_SetPropertyStr(c, o, "learning", JS_NewInt32(c, st.learning));
    JS_SetPropertyStr(c, o, "passkey", JS_NewInt32(c, (int32_t)st.passkey));
    JS_SetPropertyStr(c, o, "error", JS_NewString(c, st.error));
    return o;
}
static JSValue js_bt_bonds(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_bt_bond_t b[8];
    const int n = tos_bt_bonds(b, 8);
    JSValue a = JS_NewArray(c);
    for (int i = 0; i < n; i++) {
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "addr", JS_NewString(c, b[i].addr));
        JS_SetPropertyStr(c, o, "name", JS_NewString(c, b[i].name));
        JS_SetPropertyUint32(c, a, (uint32_t)i, o);
    }
    return a;
}
static JSValue js_bt_set_enabled(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const bool on = argc > 0 && JS_ToBool(c, argv[0]);
    const esp_err_t err = tos_bt_set_enabled(on);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .bluetooth = on ? 2 : 1};
    tos_net_configure(&cfg);
    return JS_NewBool(c, err == ESP_OK);
}
static JSValue js_bt_scan(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    return JS_NewBool(c, tos_bt_scan(argc > 0 && JS_ToBool(c, argv[0])) == ESP_OK);
}
static JSValue js_bt_devices(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    tos_bt_device_t* d = malloc(sizeof(tos_bt_device_t) * 24);
    const int n = d ? tos_bt_devices(d, 24) : 0;
    JSValue a = JS_NewArray(c);
    for (int i = 0; i < n; i++) {
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "addr", JS_NewString(c, d[i].addr));
        JS_SetPropertyStr(c, o, "name", JS_NewString(c, d[i].name));
        JS_SetPropertyStr(c, o, "rssi", JS_NewInt32(c, d[i].rssi));
        JS_SetPropertyStr(c, o, "named", JS_NewBool(c, d[i].named));
        JS_SetPropertyStr(c, o, "hid", JS_NewBool(c, d[i].hid));
        JS_SetPropertyStr(c, o, "bonded", JS_NewBool(c, d[i].bonded));
        JS_SetPropertyUint32(c, a, (uint32_t)i, o);
    }
    free(d);
    return a;
}
static JSValue js_bt_connect(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* addr = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!addr) return JS_FALSE;
    const esp_err_t err = tos_bt_connect(addr);
    JS_FreeCString(c, addr);
    return JS_NewBool(c, err == ESP_OK);
}
static JSValue js_bt_disconnect(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    tos_bt_disconnect();
    return JS_UNDEFINED;
}
static JSValue js_bt_forget(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* addr = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!addr) return JS_FALSE;
    const esp_err_t err = tos_bt_forget(addr);
    JS_FreeCString(c, addr);
    return JS_NewBool(c, err == ESP_OK);
}
static JSValue js_bt_learn(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t dir = 0;
    if (argc > 0 && JS_ToInt32(c, &dir, argv[0])) return JS_EXCEPTION;
    return JS_NewBool(c, tos_bt_learn(dir < 0 ? -1 : dir > 0 ? 1 : 0) == ESP_OK);
}

// 当遥控器（0.0.26 之后，要 bluetooth 权限）：os.bt.remote.start(name) 广播让电视盒子这类设备搜到、配对，配对过的会
// 自己连回来；key(name) 按一下，press / release 按住和松开（对方自己连发）；state() 看状态；stop() 不当了，应用退出时
// 系统也会停。/ Acting as a remote (after 0.0.26, needs the bluetooth permission): os.bt.remote.start(name) advertises
// so a TV box or the like finds and pairs it, and a paired one reconnects by itself; key(name) taps, press / release
// hold and let go (the other side repeats); state() reads the state; stop() ends it, and the system ends it when the
// app exits.
static bool bt_allowed(JSContext* c) {
    if (has_perm("bluetooth")) return true;
    JS_ThrowTypeError(c, "os.bt.remote needs the bluetooth permission");
    return false;
}
static JSValue js_bt_remote_start(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!bt_allowed(c)) return JS_EXCEPTION;
    const char* name = argc > 0 && JS_IsString(argv[0]) ? JS_ToCString(c, argv[0]) : NULL;
    const esp_err_t err = tos_bt_remote_start(name);
    if (name) JS_FreeCString(c, name);
    return JS_NewBool(c, err == ESP_OK);
}
static JSValue js_bt_remote_stop(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!bt_allowed(c)) return JS_EXCEPTION;
    tos_bt_remote_stop();
    return JS_UNDEFINED;
}
static JSValue bt_remote_send(JSContext* c, int argc, JSValueConst* argv, int action) {
    if (!bt_allowed(c)) return JS_EXCEPTION;
    const char* key = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!key) return JS_FALSE;
    const esp_err_t err = tos_bt_remote_key(key, action);
    JS_FreeCString(c, key);
    return JS_NewBool(c, err == ESP_OK);
}
static JSValue js_bt_remote_key(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return bt_remote_send(c, argc, argv, TOS_BT_KEY_TAP);
}
static JSValue js_bt_remote_press(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return bt_remote_send(c, argc, argv, TOS_BT_KEY_DOWN);
}
static JSValue js_bt_remote_release(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return bt_remote_send(c, argc, argv, TOS_BT_KEY_UP);
}
static JSValue js_bt_remote_state(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!bt_allowed(c)) return JS_EXCEPTION;
    tos_bt_remote_t st;
    tos_bt_remote_state(&st);
    tos_bt_state_t bt;
    tos_bt_state(&bt);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "supported", JS_NewBool(c, (tos_bt_caps() & TOS_BT_CAP_HID_DEVICE) != 0));
    JS_SetPropertyStr(c, o, "on", JS_NewBool(c, bt.on && bt.running));
    JS_SetPropertyStr(c, o, "active", JS_NewBool(c, st.active));
    JS_SetPropertyStr(c, o, "advertising", JS_NewBool(c, st.advertising));
    JS_SetPropertyStr(c, o, "connected", JS_NewBool(c, st.connected));
    JS_SetPropertyStr(c, o, "ready", JS_NewBool(c, st.ready));
    JS_SetPropertyStr(c, o, "peer", JS_NewString(c, st.peer));
    JS_SetPropertyStr(c, o, "passkey", JS_NewInt32(c, (int32_t)st.passkey));
    JS_SetPropertyStr(c, o, "error", JS_NewString(c, st.error));
    JS_SetPropertyStr(c, o, "pairLeft", JS_NewInt32(c, st.pair_left));
    return o;
}

// 当遥控器配对过的设备：hosts() 列出（最近用的在前），forget(addr) 忘掉一台，pairNew() 让新设备配对一分钟。桌面
// （设置页）也能列和忘。/ Devices paired while acting as a remote: hosts() lists them (most recent first), forget(addr)
// drops one, pairNew() lets a new device pair for a minute. The launcher (Settings) may list and forget too.
static bool bt_hosts_allowed(JSContext* c) { return is_launcher() || bt_allowed(c); }
static JSValue js_bt_remote_hosts(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!bt_hosts_allowed(c)) return JS_EXCEPTION;
    tos_bt_host_t h[8];
    const int n = tos_bt_remote_hosts(h, 8);
    JSValue a = JS_NewArray(c);
    for (int i = 0; i < n; i++) {
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "addr", JS_NewString(c, h[i].addr));
        JS_SetPropertyStr(c, o, "name", JS_NewString(c, h[i].name));
        JS_SetPropertyStr(c, o, "connected", JS_NewBool(c, h[i].connected));
        JS_SetPropertyUint32(c, a, (uint32_t)i, o);
    }
    return a;
}
static JSValue js_bt_remote_forget(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!bt_hosts_allowed(c)) return JS_EXCEPTION;
    const char* addr = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!addr) return JS_FALSE;
    const esp_err_t err = tos_bt_remote_forget(addr);
    JS_FreeCString(c, addr);
    return JS_NewBool(c, err == ESP_OK);
}
static JSValue js_bt_remote_pair_new(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!bt_allowed(c)) return JS_EXCEPTION;
    return JS_NewBool(c, tos_bt_remote_pair_new() == ESP_OK);
}

/* ---- 多语言 / Languages ---- */

// 应用的翻译：包里的 i18n/<语言>.json 和 i18n/en.json（{"中文原文": "译文"}），第一次 os.t 时读，应用退出时放掉。
// 内置应用（桌面）没有包，只用系统表。/ App translations: i18n/<lang>.json and i18n/en.json in the package
// ({"Chinese original": "translation"}), read on the first os.t and freed when the app exits. Built-in apps (the
// launcher) have no package and use the system table only.
static JSValue s_tr_dict[2] = {JS_UNDEFINED, JS_UNDEFINED};   // [0] 系统语言 / system language, [1] 英文 / English
static int s_tr_loaded = -1;   // 读过的是哪个语言，-1 没读 / Which language was loaded, -1 none

static JSValue tr_read(JSContext* c, const char* code) {
    if (!s_app || !s_app->dir || s_app->code) return JS_UNDEFINED;
    char p[240];
    snprintf(p, sizeof(p), "%s/i18n/%s.json", s_app->dir, code);
    char* txt = read_text(p, 256 * 1024);
    if (!txt) return JS_UNDEFINED;
    JSValue v = JS_ParseJSON(c, txt, strlen(txt), p);
    heap_caps_free(txt);
    if (JS_IsException(v)) {
        JS_FreeValue(c, JS_GetException(c));
        ESP_LOGW(TAG, "%s: %s is not valid JSON", s_app->id, p);
        return JS_UNDEFINED;
    }
    return v;
}

static void tr_free(JSContext* c) {
    for (int i = 0; i < 2; i++) {
        JS_FreeValue(c, s_tr_dict[i]);
        s_tr_dict[i] = JS_UNDEFINED;
    }
    s_tr_loaded = -1;
}

static void tr_ensure(JSContext* c) {
    const tos_lang_t lang = tos_lang();
    if (s_tr_loaded == (int)lang) return;
    tr_free(c);
    s_tr_loaded = lang;
    if (lang == TOS_LANG_ZH) return;
    s_tr_dict[0] = tr_read(c, tos_lang_code(lang));
    if (lang != TOS_LANG_EN) s_tr_dict[1] = tr_read(c, "en");
}

// 字典里的非空字符串译文，没有返回 JS_UNDEFINED。/ A non-empty string translation from a dictionary, else undefined.
static JSValue tr_dict_get(JSContext* c, JSValueConst dict, const char* key) {
    if (!JS_IsObject(dict)) return JS_UNDEFINED;
    JSValue v = JS_GetPropertyStr(c, dict, key);
    if (JS_IsString(v)) {
        size_t n = 0;
        const char* s = JS_ToCStringLen(c, &n, v);
        if (s) JS_FreeCString(c, s);
        if (n) return v;
    }
    JS_FreeValue(c, v);
    return JS_UNDEFINED;
}

// 把 {名字} 换成 args.名字（没有这个键的原样留着）。/ Replace {name} with args.name (unknown keys stay as written).
static JSValue tr_fill(JSContext* c, JSValue str, JSValueConst args) {
    size_t n = 0;
    const char* s = JS_ToCStringLen(c, &n, str);
    if (!s) return str;
    if (!strchr(s, '{')) {
        JS_FreeCString(c, s);
        return str;
    }
    size_t cap = n + 64, len = 0;
    char* out = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        JS_FreeCString(c, s);
        return str;
    }
    for (size_t i = 0; i < n;) {
        const char* piece = s + i;
        size_t plen = 1;
        char* rep = NULL;
        const char* rs = NULL;
        size_t rn = 0;
        JSValue rv = JS_UNDEFINED;
        if (s[i] == '{') {
            size_t j = i + 1;
            while (j < n && j - i <= 32 && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
            if (j < n && s[j] == '}' && j > i + 1) {
                char name[34];
                memcpy(name, s + i + 1, j - i - 1);
                name[j - i - 1] = 0;
                JSValue v = JS_GetPropertyStr(c, args, name);
                if (!JS_IsUndefined(v)) {
                    rv = JS_ToString(c, v);
                    rs = JS_IsException(rv) ? NULL : JS_ToCStringLen(c, &rn, rv);
                    plen = j - i + 1;
                }
                JS_FreeValue(c, v);
            }
        }
        if (rs) {
            piece = rs;
        } else {
            rn = plen;
        }
        if (len + rn + 1 > cap) {
            cap = (len + rn + 1) * 2;
            rep = heap_caps_realloc(out, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!rep) {
                if (rs) JS_FreeCString(c, rs);
                JS_FreeValue(c, rv);
                break;
            }
            out = rep;
        }
        memcpy(out + len, piece, rn);
        len += rn;
        if (rs) {
            JS_FreeCString(c, rs);
        }
        JS_FreeValue(c, rv);
        i += plen;
    }
    JS_FreeCString(c, s);
    JSValue res = JS_NewStringLen(c, out, len);
    heap_caps_free(out);
    JS_FreeValue(c, str);
    return res;
}

// os.t(中文, {占位}) → 当前语言的文字：应用的 i18n/<语言>.json、系统表，再退回英文（应用的、系统的），最后中文原文；
// {名字} 换成第二个参数里的值（固件 0.0.28 起）。/ os.t(chinese, {placeholders}) -> text in the current language: the
// app's i18n/<lang>.json, the system table, then English (the app's, the system's), finally the Chinese original;
// {name} is replaced from the second argument (from firmware 0.0.28).
static JSValue js_os_t(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewString(c, "");
    if (!JS_IsString(argv[0])) return JS_ToString(c, argv[0]);
    JSValue out = JS_UNDEFINED;
    const tos_lang_t lang = tos_lang();
    if (lang != TOS_LANG_ZH) {
        const char* key = JS_ToCString(c, argv[0]);
        if (!key) return JS_EXCEPTION;
        tr_ensure(c);
        out = tr_dict_get(c, s_tr_dict[0], key);
        if (JS_IsUndefined(out)) {
            const char* sys = tos_tr_exact(key, lang);
            if (sys) out = JS_NewString(c, sys);
        }
        if (JS_IsUndefined(out) && lang != TOS_LANG_EN) {
            out = tr_dict_get(c, s_tr_dict[1], key);
            if (JS_IsUndefined(out)) {
                const char* sys = tos_tr_exact(key, TOS_LANG_EN);
                if (sys) out = JS_NewString(c, sys);
            }
        }
        JS_FreeCString(c, key);
    }
    if (JS_IsUndefined(out)) out = JS_DupValue(c, argv[0]);
    if (argc >= 2 && JS_IsObject(argv[1])) out = tr_fill(c, out, argv[1]);
    return out;
}

// os.lang() → "zh" | "en" | "ja" | "ko"（固件 0.0.28 起）。/ os.lang(), from firmware 0.0.28.
static JSValue js_os_lang(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewString(c, tos_lang_code(tos_lang()));
}

// os.setLang(代码) 改系统语言并存进 config.json，只有桌面能改；应用名跟着重读。/ os.setLang(code) changes the system
// language and saves it to config.json, launcher only; app names are reread.
static JSValue js_os_set_lang(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* code = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!code) return JS_EXCEPTION;
    const int l = tos_lang_parse(code);
    JS_FreeCString(c, code);
    if (l < 0) return JS_ThrowRangeError(c, "language is zh, en, ja or ko");
    tos_lang_set((tos_lang_t)l);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .lang = tos_lang_code((tos_lang_t)l)};
    const bool ok = tos_net_configure(&cfg) == ESP_OK;
    tos_js_refresh_apps();
    return JS_NewBool(c, ok);
}

// os.display.scale() 读系统字号；os.display.setScale(100..200 每 10 一档) 改并存进 config.json，只有桌面能改。
// os.display.scale() reads the system font size; os.display.setScale(100..200 in steps of 10) changes it and
// saves it to config.json, launcher only.
static JSValue js_display_scale(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewInt32(c, tos_ui_scale());
}
static JSValue js_display_set_scale(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t pct = 100;
    if (argc < 1 || JS_ToInt32(c, &pct, argv[0])) return JS_EXCEPTION;
    if (pct < 100 || pct > 200) return JS_ThrowRangeError(c, "scale is 100..200");
    tos_ui_set_scale(pct);
    const tos_net_config_t cfg = {.scale = pct, .lock_idle = -1, .lock_mode = -1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

    // os.display.textDepth() 读系统对比度（0 柔和…4 高对比）；os.display.setTextDepth(0..4) 改并存进
    // config.json，只有桌面能改。/ os.display.textDepth() reads system contrast (0 soft…4 high);
    // os.display.setTextDepth(0..4) changes it and saves it to config.json, launcher only.
static JSValue js_display_depth(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewInt32(c, tos_ui_text_depth());
}
static JSValue js_display_set_depth(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t level = 0;
    if (argc < 1 || JS_ToInt32(c, &level, argv[0])) return JS_EXCEPTION;
    if (level < 0 || level > 4) return JS_ThrowRangeError(c, "text depth is 0 to 4");
    tos_ui_set_text_depth(level);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .text_depth = level + 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.textSize() 读系统正文字号（0 小、1 标准、2 大、3 特大）；os.display.setTextSize(0..3) 改、马上生效
// 并存进 config.json，只有桌面能改（固件 0.0.36 起）。/ os.display.textSize() reads the system body text size (0
// small, 1 standard, 2 large, 3 extra large); os.display.setTextSize(0..3) changes it at once and saves it to
// config.json, launcher only (firmware 0.0.36+).
static JSValue js_display_text_size(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewInt32(c, tos_ui_body_size());
}
static JSValue js_display_set_text_size(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t level = TOS_BODY_SIZE_DEFAULT;
    if (argc < 1 || JS_ToInt32(c, &level, argv[0])) return JS_EXCEPTION;
    if (level < 0 || level >= TOS_BODY_SIZE_N) return JS_ThrowRangeError(c, "text size is 0, 1, 2 or 3");
    tos_ui_set_body_size(level);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .text_size = level + 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.bookImages() 读书内图片开关（默认 true）；os.display.setBookImages(bool) 改、马上生效并存进
// config.json，只有桌面能改。/ os.display.bookImages() reads the in-book images setting (on by default);
// os.display.setBookImages(bool) changes it at once and saves it to config.json, launcher only.
static JSValue js_display_book_images(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewBool(c, tos_ui_book_images());
}
static JSValue js_display_set_book_images(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const bool on = argc > 0 && JS_ToBool(c, argv[0]);
    tos_ui_set_book_images(on);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .book_images = on ? 2 : 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.smooth() 读文字平滑（抗锯齿）开没开；os.display.setSmooth(bool) 改、马上生效并存进 config.json，只有
// 桌面能改。（固件 0.0.35 起）/ os.display.smooth() reads whether text smoothing (antialiasing) is on;
// os.display.setSmooth(bool) changes it at once and saves it to config.json, launcher only. (Firmware 0.0.35+)
static JSValue js_display_smooth(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewBool(c, ttf_smooth());
}
static JSValue js_display_set_smooth(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const bool on = argc > 0 && JS_ToBool(c, argv[0]);
    ttf_set_smooth(on);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .smooth = on ? 2 : 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.readerGestures() → [左滑, 右滑, 上滑, 下滑, 长按] 的动作编号（0 默认、1 上一页、2 下一页、3 阅读工具栏、
// 4 切换全屏、5 返回主页、6 手动全刷、7 不操作）；os.display.setReaderGesture(slot, action) 改一个槽并存进
// config.json，只有桌面能改。/ os.display.readerGestures() → [left, right, up, down, hold] action numbers (0 default,
// 1 previous, 2 next, 3 reading tools, 4 toggle full screen, 5 go home, 6 manual full refresh, 7 nothing);
// os.display.setReaderGesture(slot, action) changes one slot and saves it to config.json, launcher only.
static JSValue js_display_reader_gestures(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue arr = JS_NewArray(c);
    for (int i = 0; i < TOS_READ_GESTURE_SLOTS; i++) JS_SetPropertyUint32(c, arr, (uint32_t)i, JS_NewInt32(c, st.reader_gesture[i]));
    return arr;
}
static JSValue js_display_set_reader_gesture(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t slot = 0, action = 0;
    if (argc < 2 || JS_ToInt32(c, &slot, argv[0]) || JS_ToInt32(c, &action, argv[1])) return JS_EXCEPTION;
    if (slot < 0 || slot >= TOS_READ_GESTURE_SLOTS) return JS_ThrowRangeError(c, "gesture slot is 0 to 4");
    if (action < 0 || action > 7) return JS_ThrowRangeError(c, "gesture action is 0 to 7");
    const tos_net_config_t cfg = {
        .lock_idle = -1, .lock_mode = -1, .reader_gesture_slot = (int)slot, .reader_gesture_value = (int)action};
    if (tos_net_configure(&cfg) != ESP_OK) return JS_NewBool(c, false);
    // 保存成功就立即应用到已打开的阅读页。/ Apply to an open reader as soon as it is saved.
    tos_net_status_t st;
    tos_net_status(&st);
    tos_ui_read_set_gestures(st.reader_gesture);
    return JS_NewBool(c, true);
}

// os.display.readerKeys() → [左键, 中键, 右键] 的动作编号（0 默认、1 上一页、2 下一页、3 阅读工具栏、4 切换全屏、
// 5 返回主页、6 手动全刷、7 不操作）；os.display.setReaderKey(slot, action) 改一个键并存进 config.json，只有桌面能改。
// / os.display.readerKeys() → [left, middle, right] action numbers (0 default, 1 previous, 2 next, 3 reading tools,
// 4 toggle full screen, 5 go home, 6 manual full refresh, 7 nothing); os.display.setReaderKey(slot, action) changes
// one key and saves it to config.json, launcher only.
static JSValue js_display_reader_keys(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue arr = JS_NewArray(c);
    for (int i = 0; i < TOS_READ_KEY_SLOTS; i++) JS_SetPropertyUint32(c, arr, (uint32_t)i, JS_NewInt32(c, st.reader_key[i]));
    return arr;
}
static JSValue js_display_set_reader_key(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t slot = 0, action = 0;
    if (argc < 2 || JS_ToInt32(c, &slot, argv[0]) || JS_ToInt32(c, &action, argv[1])) return JS_EXCEPTION;
    if (slot < 0 || slot >= TOS_READ_KEY_SLOTS) return JS_ThrowRangeError(c, "key slot is 0 to 2");
    if (action < 0 || action > 7) return JS_ThrowRangeError(c, "key action is 0 to 7");
    const tos_net_config_t cfg = {
        .lock_idle = -1, .lock_mode = -1, .reader_key_slot = (int)slot, .reader_key_value = (int)action};
    if (tos_net_configure(&cfg) != ESP_OK) return JS_NewBool(c, false);
    // 保存成功就立即应用到已打开的阅读页。/ Apply to an open reader as soon as it is saved.
    tos_net_status_t st;
    tos_net_status(&st);
    tos_ui_read_set_keys(st.reader_key);
    return JS_NewBool(c, true);
}

// 阅读正文以外的三键：os.display.systemKeys() → [左, 中, 右]（0 默认，1–7 同手势动作）；
// os.display.setSystemKey(slot, action) 改一个键并存进 config.json，只有桌面能改。系统下一轮按键就用新值。
// / Keys outside the reader: os.display.systemKeys() → [left, middle, right] (0 default, 1-7 as the actions);
// os.display.setSystemKey(slot, action) changes one and saves it to config.json, launcher only. The next key press
// uses the new value.
static JSValue js_display_system_keys(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue arr = JS_NewArray(c);
    for (int i = 0; i < TOS_READ_KEY_SLOTS; i++) JS_SetPropertyUint32(c, arr, (uint32_t)i, JS_NewInt32(c, st.system_key[i]));
    return arr;
}
static JSValue js_display_set_system_key(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t slot = 0, action = 0;
    if (argc < 2 || JS_ToInt32(c, &slot, argv[0]) || JS_ToInt32(c, &action, argv[1])) return JS_EXCEPTION;
    if (slot < 0 || slot >= TOS_READ_KEY_SLOTS) return JS_ThrowRangeError(c, "key slot is 0 to 2");
    if (action < 0 || action > 7) return JS_ThrowRangeError(c, "key action is 0 to 7");
    const tos_net_config_t cfg = {
        .lock_idle = -1, .lock_mode = -1, .system_key_slot = (int)slot, .system_key_value = (int)action};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.readerFullPages() 读自动全刷间隔（0 不强制、5/10/15/30 页）；os.display.setReaderFullPages(n) 改并存进
// config.json，只有桌面能改。/ os.display.readerFullPages() reads the auto full-refresh interval (0 off, 5/10/15/30
// pages); os.display.setReaderFullPages(n) changes it and saves to config.json, launcher only.
static JSValue js_display_reader_full_pages(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewInt32(c, st.reader_full_pages);
}
static JSValue js_display_set_reader_full_pages(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t pages = 15;
    if (argc < 1 || JS_ToInt32(c, &pages, argv[0])) return JS_EXCEPTION;
    int code = 0;
    if (pages == 0) code = 1;
    else if (pages == 5) code = 2;
    else if (pages == 10) code = 3;
    else if (pages == 15) code = 4;
    else if (pages == 30) code = 5;
    else return JS_ThrowRangeError(c, "readerFullPages must be 0, 5, 10, 15 or 30");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .reader_full_pages = code};
    if (tos_net_configure(&cfg) != ESP_OK) return JS_NewBool(c, false);
    // 保存成功就立即应用到已打开的阅读页。/ Apply to an open reader as soon as it is saved.
    tos_ui_read_set_full_pages((int)pages);
    return JS_NewBool(c, true);
}

// os.display.readerPowerTurn() 读电源键翻页开关；os.display.setReaderPowerTurn(on) 改并存进 config.json，只有桌面能改。
// / os.display.readerPowerTurn() reads the power-key page-turn switch; os.display.setReaderPowerTurn(on) changes it and
// saves to config.json, launcher only.
static JSValue js_display_reader_power_turn(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewBool(c, st.reader_power_turn);
}
static JSValue js_display_set_reader_power_turn(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const bool on = argc > 0 && JS_ToBool(c, argv[0]);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .reader_power_turn = on ? 2 : 1};
    if (tos_net_configure(&cfg) != ESP_OK) return JS_NewBool(c, false);
    // 保存成功就立即应用到已打开的阅读页。/ Apply to an open reader as soon as it is saved.
    tos_ui_read_set_power_turn(on);
    return JS_NewBool(c, true);
}

// os.monitor.status() → {on, url, base, token}：远程监看现在开着没有、带密钥的地址、不带密钥的地址和密钥本身
// （没起来时后三个都是空串）。os.monitor.set(on) 改开关，打开时现生成一个密钥，关掉时清掉；都不存盘，重启回到关。
// 只有桌面能改。/ os.monitor.status() → {on, url, base, token}: whether the remote monitor is on, the URL with the
// token, the URL without it, and the token itself (the last three are empty while it is not serving). os.monitor.set(on)
// changes the switch, minting a token when turning on and clearing it when off; nothing is persisted and a restart
// returns to off. Launcher only for the setter.
static JSValue js_monitor_status(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    char url[96], base[48], token[33];
    tos_monitor_url(url, sizeof(url));
    tos_monitor_base_url(base, sizeof(base));
    tos_monitor_token(token, sizeof(token));
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "on", JS_NewBool(c, tos_monitor_enabled()));
    JS_SetPropertyStr(c, o, "url", JS_NewString(c, url));
    JS_SetPropertyStr(c, o, "base", JS_NewString(c, base));
    JS_SetPropertyStr(c, o, "token", JS_NewString(c, token));
    return o;
}
static JSValue js_monitor_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    if (argc < 1) return JS_ThrowTypeError(c, "os.monitor.set(on)");
    return JS_NewBool(c, tos_monitor_set_enabled(JS_ToBool(c, argv[0])));
}

// os.display.fonts() → [{name, path}]：卡上 fonts/ 里的字体；os.display.font() → {picked, current}：设置里选的
// （"" 没选过，"builtin" 内置，否则路径）和现在用的（"builtin" 或路径）；os.display.setFont("builtin" | 路径 | "") 存进
// config.json（"" 回到没选过），重启生效，只有桌面能改。（固件 0.0.35 起）/ os.display.fonts() → [{name, path}]: the fonts in fonts/
// on the card; os.display.font() → {picked, current}: the one picked in Settings ("" never, "builtin", or a path) and
// the one in use ("builtin" or a path); os.display.setFont("builtin" | path | "") saves to config.json ("" goes back
// to never picked) and applies on restart, launcher only. (Firmware 0.0.35+)
static JSValue js_display_fonts(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const int n = ttf_font_scan();
    JSValue arr = JS_NewArray(c);
    for (int i = 0; i < n; i++) {
        const ttf_font_item_t* it = ttf_font_item(i);
        if (!it) continue;
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "name", JS_NewString(c, it->name));
        JS_SetPropertyStr(c, o, "path", JS_NewString(c, it->path));
        JS_SetPropertyUint32(c, arr, (uint32_t)i, o);
    }
    return arr;
}
static JSValue js_display_font(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "picked", JS_NewString(c, st.font));
    const char* cur = ttf_font_path();
    JS_SetPropertyStr(c, o, "current",
                      JS_NewString(c, ttf_font_is_builtin() || ttf_font_path_is_builtin(cur) ? TTF_FONT_BUILTIN : cur));
    return o;
}
static JSValue js_display_set_font(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* v = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!v) return JS_EXCEPTION;
    // 只认空（自动，回到没选过）、内置或 fonts/ 里扫得到的字体。/ Only empty (automatic: back to never picked), the
    // built-in one or a font the fonts/ scan finds.
    bool ok = !v[0] || !strcmp(v, TTF_FONT_BUILTIN);
    for (int i = 0, n = ok ? 0 : ttf_font_scan(); i < n && !ok; i++) {
        const ttf_font_item_t* it = ttf_font_item(i);
        ok = it && !strcmp(it->path, v);
    }
    if (ok) {
        const tos_net_config_t cfg = {.font = v, .lock_idle = -1, .lock_mode = -1};
        ok = tos_net_configure(&cfg) == ESP_OK;
    }
    JS_FreeCString(c, v);
    return JS_NewBool(c, ok);
}

// os.display.tarot() 读锁屏的今日塔罗开没开；os.display.setTarot(bool) 改并存进 config.json，只有桌面能改。
// os.display.tarot() reads whether the lock screen shows the daily tarot; os.display.setTarot(bool) changes it and
// saves it to config.json, launcher only.
static JSValue js_display_tarot(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewBool(c, st.tarot);
}
static JSValue js_display_set_tarot(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .tarot = argc > 0 && JS_ToBool(c, argv[0]) ? 2 : 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.homeFull() 读首页强刷开没开；os.display.setHomeFull(bool) 改并存进 config.json，只有桌面能改。
// os.display.homeFull() reads whether entering the home page forces a full GC16 refresh; os.display.setHomeFull(bool)
// changes it and saves it to config.json, launcher only.
static JSValue js_display_home_full(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewBool(c, st.home_full);
}
static JSValue js_display_set_home_full(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .home_full = argc > 0 && JS_ToBool(c, argv[0]) ? 2 : 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.lockStyle() 读锁屏样式（1 壁纸、4 关闭、5 极简时钟等 mossread 六档）；os.display.setLockStyle(n) 改并存进
// config.json，只有桌面能改。/ os.display.lockStyle() reads the lock style (mossread's six values, e.g. 1 wallpaper,
// 4 off, 5 minimal clock); os.display.setLockStyle(n) changes it and saves to config.json, launcher only.
static JSValue js_display_lock_style(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewInt32(c, st.lock_style);
}
static JSValue js_display_set_lock_style(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t v = -1;
    if (argc > 0 && JS_ToInt32(c, &v, argv[0]) != 0) return JS_EXCEPTION;
    if (v < 0 || v > 5) return JS_ThrowTypeError(c, "lockStyle must be 0..5");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .lock_style = (int)v + 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.shelfStyle() 读书架样式（1 深色书轨、2 亚克力书架、5 列表书架、6 液态玻璃）；os.display.setShelfStyle(n)
// 改并存进 config.json，只有桌面能改。3、4 是 mossread 撤掉的档，存进来一并落到 2。
// os.display.shelfStyle() reads the shelf style (1 dark rails, 2 acrylic, 5 list, 6 glass); os.display.setShelfStyle(n)
// changes it and saves to config.json, launcher only. 3 and 4 are retired in mossread and fold into 2.
static JSValue js_display_shelf_style(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewInt32(c, st.shelf_style);
}
static JSValue js_display_set_shelf_style(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t v = -1;
    if (argc > 0 && JS_ToInt32(c, &v, argv[0]) != 0) return JS_EXCEPTION;
    if (v < 1 || v > 6) return JS_ThrowTypeError(c, "shelfStyle must be 1..6");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .shelf_style = v};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.mainRefresh() 读主页刷新模式（0 普通、1 快刷、2 水波纹）；os.display.setMainRefresh(n) 改并存进
// config.json，只有桌面能改。/ os.display.mainRefresh() reads the main refresh mode (0 normal, 1 fast, 2 ripple);
// os.display.setMainRefresh(n) changes it and saves to config.json, launcher only.
static JSValue js_display_main_refresh(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewInt32(c, st.main_refresh);
}
static JSValue js_display_set_main_refresh(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t v = -1;
    if (argc > 0 && JS_ToInt32(c, &v, argv[0]) != 0) return JS_EXCEPTION;
    if (v < 0 || v > 2) return JS_ThrowTypeError(c, "mainRefresh must be 0..2");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .main_refresh = v + 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.display.signature() 读状态栏签名；os.display.setSignature(text) 改并存进 config.json（"" 清除），只有桌面能改。
// os.display.signature() reads the status-bar signature; os.display.setSignature(text) changes it and saves it to
// config.json ("" clears it), launcher only.
static JSValue js_display_signature(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewString(c, st.signature);
}
static JSValue js_display_set_signature(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* v = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!v) return JS_EXCEPTION;
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .signature = v};
    const bool ok = tos_net_configure(&cfg) == ESP_OK;
    JS_FreeCString(c, v);
    return JS_NewBool(c, ok);
}

// os.display.deviceName() 读资料卡的设备名（没设过是空串，页面自己回落到 os.info().device）；
// os.display.setDeviceName(text) 改并存进 config.json（"" 回到板子的名字），只有桌面能改。
// os.display.deviceName() reads the profile card's device name (empty when never set; the page falls back to
// os.info().device); os.display.setDeviceName(text) changes and saves it to config.json ("" back to the board's name),
// launcher only.
static JSValue js_display_device_name(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewString(c, st.device_name);
}
static JSValue js_display_set_device_name(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* v = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!v) return JS_EXCEPTION;
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .device_name = v};
    const bool ok = tos_net_configure(&cfg) == ESP_OK;
    JS_FreeCString(c, v);
    return JS_NewBool(c, ok);
}

// os.display.avatar() 读资料卡头像（pictures/ 下的相对路径，空是没有）；os.display.setAvatar(path) 改并存进
// config.json（"" 回到默认图标），只有桌面能改。/ os.display.avatar() reads the profile avatar (a path under
// pictures/, empty for none); os.display.setAvatar(path) changes and saves it to config.json ("" back to the default
// icon), launcher only.
static JSValue js_display_avatar(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewString(c, st.avatar);
}
static JSValue js_display_set_avatar(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* v = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!v) return JS_EXCEPTION;
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .avatar = v};
    const bool ok = tos_net_configure(&cfg) == ESP_OK;
    JS_FreeCString(c, v);
    return JS_NewBool(c, ok);
}

// os.display.lockPin() → bool：有没有设置锁屏密码；os.display.setLockPin(old, new) 设置、修改或清除
// （new 为 "" 清除，要先验 old），只有桌面能调。/ os.display.lockPin() → bool: whether a lock-screen PIN is set;
// os.display.setLockPin(old, new) sets, changes or clears it ("" clears; old is checked first), launcher only.
static JSValue js_display_lock_pin(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewBool(c, tos_lock_pin_enabled());
}
static JSValue js_display_set_lock_pin(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* oldp = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const char* newp = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    if (argc > 0 && !oldp) return JS_EXCEPTION;
    if (argc > 1 && !newp) {
        if (oldp) JS_FreeCString(c, oldp);
        return JS_EXCEPTION;
    }
    const bool ok = tos_lock_pin_set(oldp ? oldp : "", newp ? newp : "");
    if (oldp) JS_FreeCString(c, oldp);
    if (newp) JS_FreeCString(c, newp);
    return JS_NewBool(c, ok);
}

// os.display.panelRepair() → bool：整屏 GC16 重画当前页（屏幕修复用），只有桌面能调。
// os.display.panelRepair() → bool: redraw the current page with a full GC16 (panel repair); launcher only.
static JSValue js_display_panel_repair(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const tos_present_t p = tos_ui_redraw(TOS_REFRESH_GC16);
    if (p.mode != TOS_REFRESH_NONE && s_fpresent_n < (int)(sizeof(s_fpresent) / sizeof(s_fpresent[0])))
        s_fpresent[s_fpresent_n++] = p;
    return JS_NewBool(c, p.mode != TOS_REFRESH_NONE);
}

// 声音（固件 0.0.20 起）：板子有发声硬件、设置里开着时 os.sound.available() 为真；os.sound.beep(hz, ms) 响一声，
// os.sound.play([[hz, ms], ...]) 在后台按顺序放（hz 为 0 是休止，最多 64 个音、每个最长 2 秒），os.sound.stop() 停。
// 应用退出、锁屏时系统会停掉。os.sound.enabled() / setEnabled(bool) 是设置里的总开关，只有桌面能改。
// Sound (firmware 0.0.20+): os.sound.available() is true when the board has sound hardware and Settings allow it;
// os.sound.beep(hz, ms) sounds once, os.sound.play([[hz, ms], ...]) plays in order in the background (hz 0 is a rest,
// at most 64 notes of up to 2 s each), os.sound.stop() stops. The system stops it when the app exits or the device
// locks. os.sound.enabled() / setEnabled(bool) is the master switch in Settings, launcher only for changes.
#define SOUND_MAX_NOTES 64
#define SOUND_MAX_MS 2000
static bool (*s_snd_ready)(void);
static bool (*s_snd_play)(const uint16_t* hz_ms, int count);
static void (*s_snd_stop)(void);
static void (*s_snd_volume)(int level);

void tos_js_set_sound(bool (*ready)(void), bool (*play)(const uint16_t* hz_ms, int count), void (*stop)(void),
                      void (*volume)(int level)) {
    s_snd_ready = ready;
    s_snd_play = play;
    s_snd_stop = stop;
    s_snd_volume = volume;
}

static bool sound_on(void) {
    tos_net_status_t st;
    tos_net_status(&st);
    return s_snd_ready && s_snd_play && s_snd_ready() && st.sound;
}

static uint16_t clamp_u16(JSContext* c, JSValueConst v, int max, int def) {
    int32_t n = def;
    if (!JS_IsUndefined(v) && JS_ToInt32(c, &n, v) != 0) n = def;
    return (uint16_t)(n < 0 ? 0 : n > max ? max : n);
}

// os.sound.supported()：板子有没有发声硬件（不管设置开没开），设置页用来决定显不显示开关。/ Whether the board has
// sound hardware at all (regardless of the setting); Settings uses it to show the switch.
static JSValue js_sound_supported(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewBool(c, s_snd_ready && s_snd_ready());
}
static JSValue js_sound_available(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    return JS_NewBool(c, sound_on());
}
static JSValue js_sound_beep(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!sound_on()) return JS_FALSE;
    const uint16_t n[2] = {clamp_u16(c, argc > 0 ? argv[0] : JS_UNDEFINED, 20000, 2000),
                           clamp_u16(c, argc > 1 ? argv[1] : JS_UNDEFINED, SOUND_MAX_MS, 120)};
    return JS_NewBool(c, n[1] > 0 && s_snd_play(n, 1));
}
static JSValue js_sound_play(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsArray(argv[0])) return JS_ThrowTypeError(c, "notes must be an array of [hz, ms]");
    if (!sound_on()) return JS_FALSE;
    int64_t len = 0;
    if (JS_GetLength(c, argv[0], &len) != 0) return JS_EXCEPTION;
    if (len > SOUND_MAX_NOTES) len = SOUND_MAX_NOTES;
    uint16_t notes[SOUND_MAX_NOTES * 2];
    int n = 0;
    for (int64_t i = 0; i < len; i++) {
        JSValue e = JS_GetPropertyInt64(c, argv[0], i);
        JSValue hz = JS_GetPropertyUint32(c, e, 0), ms = JS_GetPropertyUint32(c, e, 1);
        notes[2 * n] = clamp_u16(c, hz, 20000, 0);
        notes[2 * n + 1] = clamp_u16(c, ms, SOUND_MAX_MS, 0);
        JS_FreeValue(c, hz);
        JS_FreeValue(c, ms);
        JS_FreeValue(c, e);
        if (JS_HasException(c)) return JS_EXCEPTION;
        if (notes[2 * n + 1]) n++;
    }
    return JS_NewBool(c, n > 0 && s_snd_play(notes, n));
}
static JSValue js_sound_stop(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (s_snd_stop) s_snd_stop();
    return JS_UNDEFINED;
}
static JSValue js_sound_enabled(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewBool(c, st.sound);
}
static JSValue js_sound_set_enabled(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const bool on = argc > 0 && JS_ToBool(c, argv[0]);
    if (!on && s_snd_stop) s_snd_stop();
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .sound = on ? 2 : 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}
// os.sound.touch() / setTouch(bool)：触摸音（全局，系统自己放，不经应用）；os.sound.volume() / setVolume(1..3)：
// 音量档，改了马上生效。只有桌面能改。/ os.sound.touch() / setTouch(bool): the touch click (global, played by the
// system, not apps); os.sound.volume() / setVolume(1..3): the volume level, applied at once. Launcher only for changes.
static JSValue js_sound_touch(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewBool(c, st.touch_sound);
}
static JSValue js_sound_set_touch(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .touch_sound = argc > 0 && JS_ToBool(c, argv[0]) ? 2 : 1};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}
static JSValue js_sound_volume(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewInt32(c, st.volume);
}
static JSValue js_sound_set_volume(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t v = 2;
    if (argc < 1 || JS_ToInt32(c, &v, argv[0]) != 0) return JS_EXCEPTION;
    if (v < 1 || v > 3) return JS_ThrowRangeError(c, "volume is 1, 2 or 3");
    if (s_snd_volume) s_snd_volume(v);
    // 按新音量响一声试听，应用提示音关着也响（触摸音也用这个音量）。/ Preview the new volume, even with app sounds
    // off (the touch click uses this volume too).
    static const uint16_t preview[2] = {2000, 120};
    if (s_snd_ready && s_snd_ready() && s_snd_play) s_snd_play(preview, 1);
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .volume = v};
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

// os.time.get() → {auto, zone, valid, now, zones}：自动校时、时区序号、时间有没有设过、现在（毫秒）、时区表
// [{name, offset}]；os.time.set({auto, zone}) 改并存进 config.json；os.time.setLocal(年, 月, 日, 时, 分) 按当前时区
// 手动设时间。只有桌面能改。/ os.time.get() → {auto, zone, valid, now, zones}: auto time, the zone index, whether the
// time is set, now (ms) and the zone table [{name, offset}]; os.time.set({auto, zone}) changes and saves to
// config.json; os.time.setLocal(year, month, day, hour, minute) sets the time by hand in the current zone. Launcher
// only for changes.
static JSValue js_time_get(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "auto", JS_NewBool(c, st.time_auto));
    JS_SetPropertyStr(c, o, "zone", JS_NewInt32(c, st.tz));
    JS_SetPropertyStr(c, o, "valid", JS_NewBool(c, tos_time_valid()));
    struct timeval tv;
    gettimeofday(&tv, NULL);
    JS_SetPropertyStr(c, o, "now", JS_NewFloat64(c, (double)tv.tv_sec * 1000.0 + tv.tv_usec / 1000));
    JSValue zones = JS_NewArray(c);
    for (int i = 0; i < tos_time_zone_count(); i++) {
        JSValue z = JS_NewObject(c);
        JS_SetPropertyStr(c, z, "name", JS_NewString(c, tos_time_zone_name(i)));
        JS_SetPropertyStr(c, z, "offset", JS_NewString(c, tos_time_zone_offset(i)));
        JS_SetPropertyUint32(c, zones, (uint32_t)i, z);
    }
    JS_SetPropertyStr(c, o, "zones", zones);
    return o;
}
static JSValue js_time_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c, "os.time.set({auto, zone})");
    tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1};
    JSValue a = JS_GetPropertyStr(c, argv[0], "auto");
    if (JS_IsBool(a)) cfg.time_auto = JS_ToBool(c, a) ? 2 : 1;
    JS_FreeValue(c, a);
    JSValue z = JS_GetPropertyStr(c, argv[0], "zone");
    int32_t zone;
    if (JS_IsNumber(z) && !JS_ToInt32(c, &zone, z) && zone >= 0 && zone < tos_time_zone_count()) cfg.tz = zone + 1;
    JS_FreeValue(c, z);
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}
static JSValue js_time_set_local(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t v[5] = {0};
    for (int i = 0; i < 5; i++)
        if (argc <= i || JS_ToInt32(c, &v[i], argv[i])) return JS_ThrowTypeError(c, "os.time.setLocal(y, m, d, h, min)");
    return JS_NewBool(c, tos_time_set_local(v[0], v[1], v[2], v[3], v[4]) == ESP_OK);
}
// os.time.sync() → 立刻联网对一次时（不看自动校时开关），对上返回 true。只有桌面能调。
// os.time.sync() → sync the clock online now regardless of the auto switch; true when it landed. Launcher only.
static JSValue js_time_sync(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    return JS_NewBool(c, tos_time_sync_now(6000));
}

// os.wallpaper.get() → 锁屏壁纸（pictures/ 下的相对路径，"" 是不用）；os.wallpaper.set(name) 改并存进 config.json，
// name 要是 pictures/ 里有的 JPEG / PNG，"" 是不用。只有桌面能用。
// os.wallpaper.get() → the lock wallpaper (relative to pictures/, "" for none); os.wallpaper.set(name) changes it and
// saves it to config.json; name must be a JPEG / PNG in pictures/, "" for none. Launcher only.
static JSValue js_wallpaper_get(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    return JS_NewString(c, st.wallpaper);
}
static JSValue js_wallpaper_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* name = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!name) return JS_EXCEPTION;
    char in[220], path[400];
    snprintf(in, sizeof(in), "pictures:%s", name);
    bool ok = !name[0];
    if (!ok) {
        const char* dot = strrchr(name, '.');
        struct stat st;
        ok = strlen(name) < 200 && dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"))
             && card_path(c, in, path, sizeof(path)) && stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
        if (JS_HasException(c)) {
            JS_FreeCString(c, name);
            return JS_EXCEPTION;
        }
    }
    if (ok) {
        const tos_net_config_t cfg = {.wallpaper = name, .lock_idle = -1, .lock_mode = -1};
        ok = tos_net_configure(&cfg) == ESP_OK;
        // 设的时候就做好整屏缓存，锁屏直接画；解大图可能要几秒，不算进应用的执行时间。/ Build the full-screen cache
        // now so locking just draws it; decoding a large picture may take seconds and does not count against the app.
        if (ok && name[0]) {
            const io_pause_t p = io_pause();
            tos_ui_wallpaper_build(path);
            io_resume(p);
        }
    }
    JS_FreeCString(c, name);
    return JS_NewBool(c, ok);
}

// os.wallpaper.desktop() → {name, fade}：桌面背景（0.0.37 起；pictures/ 下的相对路径，"" 是不用；fade 0 不淡、1 淡一些、
// 2 很淡）；os.wallpaper.setDesktop(name, fade) 改并存进 config.json，name 给 undefined 不改图。只有桌面能用。
// os.wallpaper.desktop() → {name, fade}: the desktop background (firmware 0.0.37+; relative to pictures/, "" for none; fade
// 0 none, 1 lighter, 2 much lighter); os.wallpaper.setDesktop(name, fade) changes and saves them, an undefined name
// keeps the picture. Launcher only.
static void desktop_apply(void) {
    tos_net_status_t st;
    tos_net_status(&st);
    char path[260] = "";
    if (st.desktop[0]) snprintf(path, sizeof(path), "/sdcard/pictures/%s", st.desktop);
    tos_ui_set_desktop(path, st.desktop_fade);
}
static JSValue js_desktop_get(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "name", JS_NewString(c, st.desktop));
    JS_SetPropertyStr(c, o, "fade", JS_NewInt32(c, st.desktop_fade));
    return o;
}
static JSValue js_desktop_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    int32_t fade = -1;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && JS_ToInt32(c, &fade, argv[1])) return JS_EXCEPTION;
    const char* name = argc > 0 && !JS_IsUndefined(argv[0]) ? JS_ToCString(c, argv[0]) : NULL;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !name) return JS_EXCEPTION;
    char in[220], path[400] = "";
    bool ok = !name || !name[0];
    if (!ok) {
        snprintf(in, sizeof(in), "pictures:%s", name);
        const char* dot = strrchr(name, '.');
        struct stat st;
        ok = strlen(name) < 200 && dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"))
             && card_path(c, in, path, sizeof(path)) && stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
        if (JS_HasException(c)) {
            JS_FreeCString(c, name);
            return JS_EXCEPTION;
        }
    }
    if (ok) {
        const tos_net_config_t cfg = {.desktop = name, .desktop_fade = fade >= 0 && fade <= 2 ? fade + 1 : 0,
                                      .lock_idle = -1, .lock_mode = -1};
        ok = tos_net_configure(&cfg) == ESP_OK;
        // 设的时候就做好整屏缓存（解大图可能要几秒，不算进应用的执行时间）。/ Build the full-screen cache now
        // (decoding a large picture may take seconds and does not count against the app).
        if (ok && name && name[0]) {
            const io_pause_t p = io_pause();
            ok = tos_ui_desktop_build(path);
            io_resume(p);
        }
        desktop_apply();
    }
    if (name) JS_FreeCString(c, name);
    return JS_NewBool(c, ok);
}

// os.wallpaper.refresh() → bool：按 config.json 里已经设好的那张壁纸重做锁屏缓存，给覆盖了这张图的应用用（不然要到
// 下次开机才换）。不收路径、改不了选的是哪张；要 pictures 权限（桌面也能用）。没设壁纸、没卡或图解不开返回 false。
// os.wallpaper.refresh() → bool: rebuild the lock cache from the wallpaper already set in config.json, for an app
// that overwrote that picture (otherwise it changes only at the next boot). Takes no path and cannot change which
// picture is chosen; needs the pictures permission (the launcher may too). false with no wallpaper set, no card or a
// picture that cannot be decoded.
static JSValue js_wallpaper_refresh(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!has_perm("pictures") && !is_launcher()) return JS_ThrowTypeError(c, "os.wallpaper.refresh needs the pictures permission");
    tos_net_status_t st;
    tos_net_status(&st);
    if (!st.wallpaper[0]) return JS_FALSE;
    char path[260];
    snprintf(path, sizeof(path), "/sdcard/pictures/%s", st.wallpaper);
    // 解大图可能要几秒，不算进应用的执行时间。/ Decoding a large picture may take seconds; it does not count against
    // the app.
    const io_pause_t p = io_pause();
    const bool ok = tos_ui_wallpaper_rebuild(path);
    io_resume(p);
    return JS_NewBool(c, ok);
}

// os.power.get() → {idle, mode, pickup, wakePresses}：自动锁屏分钟（0 从不）、锁屏方式（"sleep" 浅睡 / "deep" 深睡 /
// "off" 关机）、浅睡时拿起唤醒、双击解锁（1 单次、2 双击）；os.power.set({idle, mode, pickup, wakePresses}) 改并存进
// config.json。只有桌面能用。/ os.power.get() → {idle, mode, pickup, wakePresses}: auto-lock minutes (0 never), the
// lock ("sleep" light sleep / "deep" / "off" power off), lift-to-wake in light sleep and unlock presses (1 single,
// 2 double); os.power.set({idle, mode, pickup, wakePresses}) changes them and saves to config.json. Launcher only.
static const char* prop_cstr(JSContext* c, JSValueConst o, const char* key);
static bool (*s_light_get)(bool*,int*,int*);
static bool (*s_light_set)(bool,int,int);
void tos_js_set_frontlight(bool (*get)(bool*,int*,int*), bool (*set)(bool,int,int)) {
    s_light_get=get;
    s_light_set=set;
}
static JSValue js_frontlight_get(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    bool enabled=false;
    int brightness=50,warmth=50;
    const bool available=s_light_get && s_light_get(&enabled,&brightness,&warmth);
    JSValue o=JS_NewObject(c);
    JS_SetPropertyStr(c,o,"available",JS_NewBool(c,available));
    JS_SetPropertyStr(c,o,"enabled",JS_NewBool(c,enabled));
    JS_SetPropertyStr(c,o,"brightness",JS_NewInt32(c,brightness));
    JS_SetPropertyStr(c,o,"warmth",JS_NewInt32(c,warmth));
    return o;
}
static JSValue js_frontlight_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c,"only the launcher can do this");
    if (argc<1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c,"os.frontlight.set({enabled,brightness,warmth})");
    bool enabled=false;
    int brightness=50,warmth=50;
    if (!s_light_get || !s_light_set || !s_light_get(&enabled,&brightness,&warmth)) return JS_FALSE;
    JSValue v=JS_GetPropertyStr(c,argv[0],"enabled");
    if (JS_IsException(v)) return JS_EXCEPTION;
    if (!JS_IsUndefined(v) && !JS_IsBool(v)) { JS_FreeValue(c,v); return JS_ThrowTypeError(c,"enabled must be boolean"); }
    if (JS_IsBool(v)) enabled=JS_ToBool(c,v);
    JS_FreeValue(c,v);
    const char* names[]={"brightness","warmth"};
    int* values[]={&brightness,&warmth};
    for (int i=0;i<2;i++) {
        v=JS_GetPropertyStr(c,argv[0],names[i]);
        if (JS_IsException(v)) return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            double n=0;
            const bool ok=JS_IsNumber(v) && !JS_ToFloat64(c,&n,v) && isfinite(n) && n>=0 && n<=100 && n==(int)n;
            JS_FreeValue(c,v);
            if (!ok) return JS_ThrowRangeError(c,"frontlight percentages must be integers 0..100");
            *values[i]=(int)n;
        } else JS_FreeValue(c,v);
    }
    return JS_NewBool(c,s_light_set(enabled,brightness,warmth));
}
static JSValue js_power_get(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "idle", JS_NewInt32(c, st.lock_idle));
    JS_SetPropertyStr(c, o, "mode", JS_NewString(c, st.lock_mode == 1 ? "off" : st.lock_mode == 2 ? "deep" : "sleep"));
    JS_SetPropertyStr(c, o, "pickup", JS_NewBool(c, st.pickup_wake));
    JS_SetPropertyStr(c, o, "wakePresses", JS_NewInt32(c, st.wake_presses));
    JS_SetPropertyStr(c, o, "stagedShutdown", JS_NewBool(c, st.staged_shutdown));
    return o;
}
static JSValue js_power_set(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c, "os.power.set({idle, mode})");
    tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1};
    JSValue v = JS_GetPropertyStr(c, argv[0], "idle");
    int32_t idle;
    if (JS_IsNumber(v) && !JS_ToInt32(c, &idle, v)) {
        if (idle < 0 || idle > 600) {
            JS_FreeValue(c, v);
            return JS_ThrowRangeError(c, "idle is 0 to 600 minutes");
        }
        cfg.lock_idle = idle;
    }
    JS_FreeValue(c, v);
    const char* mode = prop_cstr(c, argv[0], "mode");
    if (mode) {
        cfg.lock_mode = !strcmp(mode, "off") ? 1 : !strcmp(mode, "deep") ? 2 : 0;
        JS_FreeCString(c, mode);
    }
    JSValue pk = JS_GetPropertyStr(c, argv[0], "pickup");
    if (JS_IsBool(pk)) cfg.pickup = JS_ToBool(c, pk) ? 2 : 1;
    JS_FreeValue(c, pk);
    JSValue wp = JS_GetPropertyStr(c, argv[0], "wakePresses");
    int32_t presses = 0;
    if (JS_IsNumber(wp) && !JS_ToInt32(c, &presses, wp) && (presses == 1 || presses == 2))
        cfg.wake_presses = (int)presses;
    JS_FreeValue(c, wp);
    JSValue st = JS_GetPropertyStr(c, argv[0], "stagedShutdown");
    if (JS_IsBool(st)) cfg.staged_shutdown = JS_ToBool(c, st) ? 2 : 1;
    JS_FreeValue(c, st);
    return JS_NewBool(c, tos_net_configure(&cfg) == ESP_OK);
}

static JSValue js_host_reload(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    tos_net_reload();
    return JS_UNDEFINED;
}

// os.host.request(path, body?) → Promise<{status, body}>（body 是解析好的 JSON）。/ → Promise<{status, body}> with the
// body parsed as JSON.
static JSValue js_host_request(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* path = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    if (!path) return JS_EXCEPTION;
    const char* body = NULL;
    JSValue json = JS_UNDEFINED;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        json = JS_JSONStringify(c, argv[1], JS_UNDEFINED, JS_UNDEFINED);
        body = JS_IsException(json) ? NULL : JS_ToCString(c, json);
    }
    const bool poll = !strcmp(path, "/v1/pair/poll");
    const tos_net_req_t req = {.path = path, .body = body};
    const int job = path[0] == '/' ? tos_net_submit(&req) : 0;
    if (body) JS_FreeCString(c, body);
    JS_FreeValue(c, json);
    JS_FreeCString(c, path);
    return promise_for(c, job, poll ? PK_PAIR_POLL : PK_HOST, NULL);
}

// os.host.download(id, short) → Promise<bool>：把宿主上的包下到 Apps/.inbox，之后 os.install() 装。
// → Promise<bool>: fetch the package from the host into Apps/.inbox for os.install() to install.
static JSValue js_host_download(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* id = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const char* sh = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    int job = 0;
    if (id && sh && strlen(id) < 65 && strlen(sh) == 16 && !strchr(id, '/') && !strchr(sh, '/')) {
        char path[160], dest[220];
        snprintf(path, sizeof(path), "/v1/apps/%s/pkg/%s.tpk", id, sh);
        snprintf(dest, sizeof(dest), "%s/.inbox/%s-%s.tpk", s_data_root, id, sh);
        const tos_net_req_t req = {.path = path, .save_to = dest};
        job = tos_net_submit(&req);
    }
    if (id) JS_FreeCString(c, id);
    if (sh) JS_FreeCString(c, sh);
    return promise_for(c, job, PK_DOWNLOAD, NULL);
}

/* ---- Wi-Fi（只有桌面能用；密码只进不出）/ Wi-Fi (launcher only; passwords go in, never out) ---- */

// os.wifi.known() → [{ssid, source: "own" | "config" | "treader", lastOk}]，按联网时试的顺序。/ In joining order.
static JSValue js_wifi_known(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    tos_wifi_known_t* k = heap_caps_calloc(24, sizeof(*k), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const int n = k ? tos_net_wifi_known(k, 24) : 0;
    JSValue arr = JS_NewArray(c);
    for (int i = 0; i < n; i++) {
        JSValue o = JS_NewObject(c);
        JS_SetPropertyStr(c, o, "ssid", JS_NewString(c, k[i].ssid));
        JS_SetPropertyStr(c, o, "source", JS_NewString(c, k[i].source == TOS_WIFI_OWN ? "own"
                                                           : k[i].source == TOS_WIFI_CONFIG ? "config" : "treader"));
        JS_SetPropertyStr(c, o, "lastOk", JS_NewFloat64(c, (double)k[i].last_ok * 1000.0));
        JS_SetPropertyUint32(c, arr, (uint32_t)i, o);
    }
    heap_caps_free(k);
    return arr;
}

// os.wifi.scan() → Promise<[{ssid, rssi, secure}]>，信号从强到弱。/ Strongest first.
static JSValue js_wifi_scan(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    return promise_for(c, tos_net_submit_scan(), PK_SCAN, NULL);
}

// os.wifi.save(ssid, password) → 是否存好；存好后下次联网重新挑网络。/ Whether it was saved; the next connection picks a
// network again.
static JSValue js_wifi_save(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* ssid = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const char* pass = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    const bool ok = ssid && pass && tos_net_wifi_save(ssid, pass) == ESP_OK;
    if (ssid) JS_FreeCString(c, ssid);
    if (pass) JS_FreeCString(c, pass);
    if (ok) {
        tos_net_wifi_changed();
        tos_net_reload();
    }
    return JS_NewBool(c, ok);
}

// os.firmware.latest() → Promise<{name, body, published}>：GitHub 上的“最新构建”。只有桌面能用。/ The latest build
// on GitHub. Launcher only.
static JSValue js_firmware_latest(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    return promise_for(c, tos_net_submit_release(), PK_RELEASE, NULL);
}

// os.firmware.check(manifest?) → 只问清单，有新版本就停在 available，不动下载槽。只有桌面能用。
// / Ask the manifest only; a newer version stops at available without touching the update slot. Launcher only.
static JSValue js_firmware_check(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* manifest = (argc > 0 && JS_IsString(argv[0])) ? JS_ToCString(c, argv[0]) : NULL;
    const esp_err_t err = tos_ota_check(manifest);
    if (manifest) JS_FreeCString(c, manifest);
    if (err != ESP_OK) return JS_ThrowTypeError(c, "%s", esp_err_to_name(err));
    return JS_TRUE;
}

// os.firmware.apply() → 装 check() 找到的那个版本；状态不是 available 时报错。只有桌面能用。
// / Install the version check() found; anything but available is an error. Launcher only.
static JSValue js_firmware_apply(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const esp_err_t err = tos_ota_install();
    if (err != ESP_OK) return JS_ThrowTypeError(c, "%s", esp_err_to_name(err));
    return JS_TRUE;
}

// os.firmware.install(manifest?) → 按清单把新固件装进非活动槽；校验过才切槽，不重启。检查到新版本就直接下，不给界面
// 确认的机会，所以只有应用用它，界面自己走 check() + apply()。
// / Install the new firmware named by the manifest into the inactive slot; the boot partition switches only after
// verification and nothing restarts. It downloads as soon as a newer version shows up, leaving no room for a
// confirmation, so apps use it and the UI itself goes through check() + apply().
static JSValue js_firmware_install(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* manifest = (argc > 0 && JS_IsString(argv[0])) ? JS_ToCString(c, argv[0]) : NULL;
    const esp_err_t err = tos_ota_start(manifest);
    if (manifest) JS_FreeCString(c, manifest);
    if (err != ESP_OK) return JS_ThrowTypeError(c, "%s", esp_err_to_name(err));
    return JS_TRUE;
}

// os.firmware.status() → {state, version, notes, done, total, error, source}：界面轮询进度用。state 是
// idle / checking / available / running / upToDate / ready / failed。
// / state (idle / checking / available / running / upToDate / ready / failed), the target version and its notes, bytes
// received, total size, the error and the source, for the UI to poll.
static JSValue js_firmware_status(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    const tos_ota_state_t st = tos_ota_state();
    JSValue o = JS_NewObject(c);
    const char* name = "idle";
    if (st == TOS_OTA_CHECKING) name = "checking";
    else if (st == TOS_OTA_AVAILABLE) name = "available";
    else if (st == TOS_OTA_RUNNING) name = "running";
    else if (st == TOS_OTA_UP_TO_DATE) name = "upToDate";
    else if (st == TOS_OTA_READY) name = "ready";
    else if (st == TOS_OTA_FAILED) name = "failed";
    put_str(c, o, "state", name);
    put_str(c, o, "version", tos_ota_version());
    put_str(c, o, "notes", tos_ota_notes());
    JS_SetPropertyStr(c, o, "done", JS_NewFloat64(c, (double)tos_ota_done()));
    JS_SetPropertyStr(c, o, "total", JS_NewFloat64(c, (double)tos_ota_total()));
    put_str(c, o, "error", tos_ota_error());
    put_str(c, o, "source", tos_ota_source());
    return o;
}

// os.firmware.abort()：放弃正在进行的安装，活动槽不变。/ Abandon the install in progress; the running slot is untouched.
static JSValue js_firmware_abort(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    tos_ota_abort();
    return JS_TRUE;
}

// os.firmware.tfCheck() → {ok, version, size, path, message}：只看 TF 卡根目录的升级包，不写任何分区。只有桌面能用。
// / Look at the package at the card root only; nothing is written. Launcher only.
static JSValue js_firmware_tf_check(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const esp_err_t err = tos_ota_tf_check();
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "ok", JS_NewBool(c, err == ESP_OK));
    put_str(c, o, "version", tos_ota_tf_version());
    JS_SetPropertyStr(c, o, "size", JS_NewFloat64(c, (double)tos_ota_tf_size()));
    put_str(c, o, "path", tos_ota_tf_path());
    put_str(c, o, "message", tos_ota_tf_message());
    return o;
}

// os.firmware.tfInstall()：装 tfCheck() 认下的那个包；没认下时报错。只有桌面能用。
// / Install the package tfCheck() accepted; without an accepted one it throws. Launcher only.
static JSValue js_firmware_tf_install(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const esp_err_t err = tos_ota_tf_install();
    if (err != ESP_OK) return JS_ThrowTypeError(c, "%s", esp_err_to_name(err));
    return JS_TRUE;
}

// os.wifi.prefer(ssid)：排到最前，下次联网先用它（连着别的网络时，下个请求前断开重连）。/ Moves it to the front so the
// next connection uses it (when on another network, it drops and rejoins before the next request).
static JSValue js_wifi_prefer(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* ssid = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const bool ok = ssid && tos_net_wifi_prefer(ssid) == ESP_OK;
    if (ssid) JS_FreeCString(c, ssid);
    if (ok) tos_net_wifi_changed();
    return JS_NewBool(c, ok);
}

// os.wifi.forget(ssid)：只删自己保存的。/ Removes only our own saved network.
static JSValue js_wifi_forget(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* ssid = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const bool ok = ssid && tos_net_wifi_forget(ssid) == ESP_OK;
    if (ssid) JS_FreeCString(c, ssid);
    if (ok) {
        tos_net_wifi_changed();
        tos_net_reload();
    }
    return JS_NewBool(c, ok);
}

static JSValue js_host_unpair(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    return JS_NewBool(c, tos_net_set_token(NULL) == ESP_OK);
}

// os.host.dns() 读设置里选的 DNS：{main, backup}，两个都是空串表示跟随路由器。
// os.host.dns() reads the DNS picked in Settings: {main, backup}; both empty means it follows the router.
static JSValue js_host_dns(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    tos_net_status_t st;
    tos_net_status(&st);
    JSValue o = JS_NewObject(c);
    JS_SetPropertyStr(c, o, "main", JS_NewString(c, st.dns_main));
    JS_SetPropertyStr(c, o, "backup", JS_NewString(c, st.dns_backup));
    return o;
}

// os.host.setDns(main, backup)：存进 config.json 并立刻生效；两个都给空串就回到跟随路由器，只有桌面能改。
// os.host.setDns(main, backup) saves it to config.json and applies it at once; two empty strings go back to following
// the router; launcher only.
static JSValue js_host_set_dns(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (!is_launcher()) return JS_ThrowTypeError(c, "only the launcher can do this");
    const char* main_ip = argc > 0 && JS_IsString(argv[0]) ? JS_ToCString(c, argv[0]) : NULL;
    const char* backup_ip = argc > 1 && JS_IsString(argv[1]) ? JS_ToCString(c, argv[1]) : NULL;
    const tos_net_config_t cfg = {.lock_idle = -1, .lock_mode = -1, .dns_main = main_ip, .dns_backup = backup_ip};
    const bool ok = tos_net_configure(&cfg) == ESP_OK;
    if (main_ip) JS_FreeCString(c, main_ip);
    if (backup_ip) JS_FreeCString(c, backup_ip);
    return JS_NewBool(c, ok);
}

// 结果回来：按种类变成 JS 值，再兑现 Promise。/ A result came back: turn it into a JS value per kind and settle the
// Promise.
static void settle(pending_t* q, tos_net_result_t* r) {
    JSContext* c = s_ctx;
    bool ok = false;
    JSValue v = JS_UNDEFINED;
    if (q->kind == PK_CALL) {
        if (r->err == ESP_OK && r->status == 200 && r->body) {
            JSValue parsed = JS_ParseJSON(c, r->body, r->len, "remote");
            if (!JS_IsException(parsed)) {
                v = JS_GetPropertyStr(c, parsed, "result");
                ok = true;
                if (q->cache[0]) {
                    // 记录开头一行是存的时间（毫秒，没对时为 0），后面是原样的回复。/ The record starts with a line
                    // holding when it was stored (ms, 0 before the clock is set), then the reply as received.
                    const time_t now = time(NULL);
                    char head[24];
                    const int hn = snprintf(head, sizeof(head), "%lld\n", now > 1735689600 ? (long long)now * 1000 : 0LL);
                    uint8_t* rec = heap_caps_malloc((size_t)hn + r->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (rec) {
                        memcpy(rec, head, (size_t)hn);
                        memcpy(rec + hn, r->body, r->len);
                        tos_pack_put(q->cache, rec, (size_t)hn + r->len);
                        heap_caps_free(rec);
                    }
                }
            } else {
                JS_FreeValue(c, JS_GetException(c));
                v = error_value(c, T("宿主的回复看不懂"));
            }
            JS_FreeValue(c, parsed);
        } else if (r->err != ESP_OK && q->cache[0]) {
            // 连不上：有缓存就用缓存。/ Unreachable: fall back to the cache.
            size_t clen = 0;
            uint8_t* cached = tos_pack_read(q->cache, &clen);
            const char* nl = cached ? memchr(cached, '\n', clen) : NULL;
            const double at = nl ? atof((const char*)cached) : 0;
            JSValue parsed = nl ? JS_ParseJSON(c, nl + 1, clen - (size_t)(nl + 1 - (const char*)cached), "cache") : JS_UNDEFINED;
            heap_caps_free(cached);
            if (JS_IsObject(parsed)) {
                v = JS_GetPropertyStr(c, parsed, "result");
                if (JS_IsObject(v) && at > 0) JS_SetPropertyStr(c, v, "$cachedAt", JS_NewFloat64(c, at));
                ok = true;
            } else {
                if (JS_IsException(parsed)) JS_FreeValue(c, JS_GetException(c));
                v = error_value(c, r->error[0] ? r->error : T("连不上宿主"));
            }
            JS_FreeValue(c, parsed);
        } else {
            char msg[160];
            // 宿主出错时回 {"error": 原因}：应用自己的原因（比如“微信读书登录过期了”）照原样显示。以前 401 一律当成设备没
            // 配对，应用用 401 表示自己的登录过期时也显示“设备还没有配对”。/ On errors the host answers {"error": reason}:
            // an app's own reason (say its sign-in expired) is shown as is. Every 401 used to read as an unpaired device,
            // even when an app used 401 for its own expired sign-in.
            char why[100] = "";
            if (r->err == ESP_OK && r->body && r->len > 0 && r->len < 4096) {
                JSValue ej = JS_ParseJSON(c, r->body, r->len, "error");
                if (JS_IsObject(ej)) {
                    JSValue ev = JS_GetPropertyStr(c, ej, "error");
                    const char* es = JS_IsString(ev) ? JS_ToCString(c, ev) : NULL;
                    if (es) {
                        snprintf(why, sizeof(why), "%s", es);
                        JS_FreeCString(c, es);
                    }
                    JS_FreeValue(c, ev);
                } else if (JS_IsException(ej)) {
                    JS_FreeValue(c, JS_GetException(c));
                }
                JS_FreeValue(c, ej);
            }
            const bool unpaired = r->status == 401 && (!why[0] || strstr(why, "not paired"));
            if (r->err != ESP_OK) snprintf(msg, sizeof(msg), "%s", r->error[0] ? r->error : T("连不上宿主"));
            else if (r->status == 409) snprintf(msg, sizeof(msg), "%s", T("应用需要更新"));
            else if (unpaired) snprintf(msg, sizeof(msg), "%s", T("设备还没有配对"));
            else if (why[0]) snprintf(msg, sizeof(msg), "%s", why);
            else snprintf(msg, sizeof(msg), T("宿主出错（%d）"), r->status);
            v = error_value(c, msg);
        }
    } else if (q->kind == PK_SCAN) {
        JSValue list = r->err == ESP_OK && r->body ? JS_ParseJSON(c, r->body, r->len, "scan") : JS_UNDEFINED;
        if (JS_IsArray(list)) {
            v = list;
            ok = true;
        } else {
            if (JS_IsException(list)) JS_FreeValue(c, JS_GetException(c));
            JS_FreeValue(c, list);
            v = error_value(c, r->error[0] ? r->error : T("扫描失败"));
        }
    } else if (q->kind == PK_RELEASE) {
        // 最新固件：只交出发布名和说明（版本号在名字里，更新记录在说明末尾）。/ Latest firmware: only the release
        // name and notes go to JS (the version is in the name, the changelog at the end of the notes).
        JSValue rel = r->err == ESP_OK && r->status == 200 && r->body ? JS_ParseJSON(c, r->body, r->len, "release") : JS_UNDEFINED;
        if (JS_IsObject(rel)) {
            v = JS_NewObject(c);
            JS_SetPropertyStr(c, v, "name", JS_GetPropertyStr(c, rel, "name"));
            JS_SetPropertyStr(c, v, "body", JS_GetPropertyStr(c, rel, "body"));
            JS_SetPropertyStr(c, v, "published", JS_GetPropertyStr(c, rel, "published_at"));
            ok = true;
        } else {
            if (JS_IsException(rel)) JS_FreeValue(c, JS_GetException(c));
            v = error_value(c, r->err != ESP_OK ? (r->error[0] ? r->error : T("连不上 GitHub，稍后再试"))
                             : r->status == 404 ? T("最新固件正在发布，过几分钟再试")
                             : r->status == 403 || r->status == 429 ? T("GitHub 暂时不让查（次数太多），过一会儿再试")
                                                                    : T("GitHub 出错，稍后再试"));
        }
        JS_FreeValue(c, rel);
    } else if (q->kind == PK_PACK) {
        // 下到内存里，再追加进打包缓存（不在卡上建小文件）。/ Downloaded into memory, then appended to the pack cache
        // (no small file on the card).
        ok = r->err == ESP_OK && r->status == 200 && r->body && tos_pack_put(q->cache, (const uint8_t*)r->body, r->len);
        v = ok ? JS_NewBool(c, true)
               : error_value(c, r->error[0] ? r->error : r->status == 200 ? T("写不进 TF 卡") : T("下载失败"));
    } else if (q->kind == PK_UNPACK) {
        const int n = r->err == ESP_OK && r->status == 200 && r->body
                          ? unpack_stored_zip((const uint8_t*)r->body, r->len, q->cache)
                          : -2;
        ok = n >= 0;
        v = ok ? JS_NewInt32(c, n)
               : error_value(c, r->error[0] ? r->error : n == -1 ? T("宿主给的包格式不对") : T("下载失败"));
    } else if (q->kind == PK_DOWNLOAD) {
        ok = r->err == ESP_OK && r->status == 200;
        v = ok ? JS_NewBool(c, true) : error_value(c, r->error[0] ? r->error : T("下载失败"));
    } else {
        if (r->err == ESP_OK) {
            // 配对批准：令牌只在 C 里存，不交给 JS。/ Pairing approved: the token is kept in C, never handed to JS.
            if (q->kind == PK_PAIR_POLL && r->status == 200 && r->body) {
                char token[96] = "";
                if (tos_json_get_str(r->body, "token", token, sizeof(token)) && token[0]) tos_net_set_token(token);
                memset(token, 0, sizeof(token));
                memset(r->body, 0, r->len);
                v = JS_NewObject(c);
                JS_SetPropertyStr(c, v, "status", JS_NewInt32(c, 200));
                JSValue b = JS_NewObject(c);
                JS_SetPropertyStr(c, b, "status", JS_NewString(c, "approved"));
                JS_SetPropertyStr(c, v, "body", b);
            } else {
                v = JS_NewObject(c);
                JS_SetPropertyStr(c, v, "status", JS_NewInt32(c, r->status));
                JSValue b = r->body && r->len ? JS_ParseJSON(c, r->body, r->len, "host") : JS_NULL;
                if (JS_IsException(b)) {
                    JS_FreeValue(c, JS_GetException(c));
                    b = JS_NULL;
                }
                JS_SetPropertyStr(c, v, "body", b);
            }
            ok = true;
        } else {
            v = error_value(c, r->error[0] ? r->error : T("连不上宿主"));
        }
    }
    JSValue fn = ok ? q->resolve : q->reject;
    enter();
    JSValue ret = JS_Call(c, fn, JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(c, v);
    JS_FreeValue(c, q->resolve);
    JS_FreeValue(c, q->reject);
    if (JS_IsFunction(c, q->progress)) JS_FreeValue(c, q->progress);
    *q = (pending_t){0};
    leave(ret);
}

static void xfer_link_done(tos_net_result_t* r);
static bool xfer_is_link(int job);

static void net_tick(void) {
    tos_net_result_t r;
    while (tos_net_take(&r)) {
        // 请求做完了（下载、存文件可能在卡上添了文件）。/ A request finished (a download or save may have added files).
        stat_forget();
        if (xfer_is_link(r.job)) {
            xfer_link_done(&r);
            tos_net_free(&r);
            continue;
        }
        if (s_ctx && frame_net(&r)) {
            tos_net_free(&r);
            continue;
        }
        pending_t* q = NULL;
        for (int i = 0; i < MAX_PENDING; i++)
            if (s_pending_calls[i].job == r.job) q = &s_pending_calls[i];
        // 应用已经换了：结果没人要了。/ The app changed meanwhile: nobody wants the result.
        if (q && s_ctx) settle(q, &r);
        tos_net_free(&r);
    }
    // 下载进度：变了、离上次报过了半秒，就调一次 onProgress。/ Download progress: once it changed and half a second
    // passed since the last report, call onProgress.
    for (int i = 0; s_ctx && i < MAX_PENDING; i++) {
        pending_t* q = &s_pending_calls[i];
        size_t done = 0, total = 0;
        if (!q->job || !JS_IsFunction(s_ctx, q->progress) || !tos_net_progress(q->job, &done, &total)) continue;
        const int64_t now = now_ms();
        if (done == q->progress_done || now - q->progress_ms < 500) continue;
        q->progress_done = done;
        q->progress_ms = now;
        JSValue o = JS_NewObject(s_ctx);
        JS_SetPropertyStr(s_ctx, o, "done", JS_NewFloat64(s_ctx, (double)done));
        JS_SetPropertyStr(s_ctx, o, "total", JS_NewFloat64(s_ctx, (double)total));
        JSValue fn = JS_DupValue(s_ctx, q->progress);
        enter();
        JSValue ret = JS_Call(s_ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&o);
        JS_FreeValue(s_ctx, fn);
        JS_FreeValue(s_ctx, o);
        if (!leave(ret)) return;
    }
}

// 对象的字符串属性（调用方 JS_FreeCString）；不是字符串返回 NULL。/ A string property of an object (the caller
// frees it with JS_FreeCString); NULL when it is not a string.
static const char* prop_cstr(JSContext* c, JSValueConst o, const char* key) {
    JSValue v = JS_GetPropertyStr(c, o, key);
    const char* s = JS_IsString(v) ? JS_ToCString(c, v) : NULL;
    JS_FreeValue(c, v);
    return s;
}

/* ---- 封面 / Covers ---- */

// 漫画包按名字（数字按大小）排第一的那张图，原样取出。/ The first picture of a comic package by name (digits by
// value), taken as stored.
static int cover_natural(const char* a, const char* b) {
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            long x = strtol(a, (char**)&a, 10), y = strtol(b, (char**)&b, 10);
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        const int ca = tolower((unsigned char)*a++), cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static uint8_t* cbz_first_page(const char* path, size_t* len) {
    zip_reader_t* z = NULL;
    if (zip_open(path, &z) != ESP_OK) return NULL;
    int best = -1;
    for (int i = 0; i < (int)zip_entry_count(z); i++) {
        const char* n = zip_entry_name(z, i);
        const char* dot = n ? strrchr(n, '.') : NULL;
        const char* base = n ? strrchr(n, '/') : NULL;
        base = base ? base + 1 : n;
        if (!dot || !base || base[0] == '.' || !strncmp(n, "__MACOSX", 8) ||
            (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") && strcasecmp(dot, ".png")))
            continue;
        if (best < 0 || cover_natural(n, zip_entry_name(z, best)) < 0) best = i;
    }
    uint8_t* data = NULL;
    if (best >= 0) {
        const size_t n = zip_entry_size(z, best);
        data = n && n <= 4 * 1024 * 1024 ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        if (data && zip_extract(z, best, data, n) != ESP_OK) {
            heap_caps_free(data);
            data = NULL;
        }
        if (data) *len = n;
    }
    zip_close(z);
    return data;
}

// fs.makeCover(src, dst) → 是否做成：把书的封面（EPUB 里的封面图，或者一张 JPEG / PNG）缩成 300×400 灰度（铺满后
// 裁边），存成 dst（“.cov”：4 字节 TRC1、2 字节宽、2 字节高，再一个字节一个像素）。网格的 image 可以直接用它。
// fs.makeCover(src, dst) → whether it worked: shrink a book's cover (the cover image inside an EPUB, or a JPEG / PNG)
// to 300x400 gray (filled and cropped) and write it to dst (".cov": 4-byte TRC1, 2-byte width, 2-byte height, then one
// byte per pixel). A grid's image can use it directly.
static JSValue js_fs_make_cover(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    stat_forget();
    const char* a = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const char* b = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    char src[400], dst[400];
    const bool ok = a && b && card_path(c, a, src, sizeof(src)) && card_path(c, b, dst, sizeof(dst));
    if (a) JS_FreeCString(c, a);
    if (b) JS_FreeCString(c, b);
    if (!ok) return JS_HasException(c) ? JS_EXCEPTION : JS_ThrowTypeError(c, "fs.makeCover(src, dst)");
    // 解码可能要几百毫秒，不算进应用的执行时间。/ Decoding may take a few hundred ms; it does not count against the app.
    const int64_t saved = s_deadline;
    s_deadline = 0;
    size_t len = 0;
    uint8_t* data = NULL;
    const size_t sl = strlen(src);
    if (sl > 5 && !strcasecmp(src + sl - 5, ".epub")) {
        data = book_epub_cover_bytes(src, &len);
    } else if (sl > 4 && (!strcasecmp(src + sl - 4, ".cbz") || !strcasecmp(src + sl - 4, ".zip"))) {
        data = cbz_first_page(src, &len);
    } else {
        FILE* f = fopen(src, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            data = n > 0 && n <= 4 * 1024 * 1024 ? heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
            if (data && fread(data, 1, (size_t)n, f) == (size_t)n) len = (size_t)n;
            fclose(f);
        }
    }
    uint8_t* px = NULL;
    uint16_t w = 0, h = 0;
    bool done = data && len && book_image_decode_fit(data, len, 300, 400, true, &px, &w, &h) && w && h;
    heap_caps_free(data);
    if (done) {
        // 铺满后居中裁成 300×400。/ Filled, then centre-cropped to 300x400.
        const int cw = w < 300 ? w : 300, ch = h < 400 ? h : 400, x0 = (w - cw) / 2, y0 = (h - ch) / 2;
        char part[410];
        snprintf(part, sizeof(part), "%s.part", dst);
        char dir[400];
        snprintf(dir, sizeof(dir), "%s", dst);
        char* slash = strrchr(dir, '/');
        if (slash) {
            *slash = 0;
            mkdirs(dir);
        }
        FILE* f = fopen(part, "wb");
        const uint8_t head[8] = {'T', 'R', 'C', '1', (uint8_t)(cw & 0xFF), (uint8_t)(cw >> 8), (uint8_t)(ch & 0xFF), (uint8_t)(ch >> 8)};
        done = f && fwrite(head, 1, 8, f) == 8;
        for (int y = 0; done && y < ch; y++) done = fwrite(px + (size_t)(y0 + y) * w + x0, 1, (size_t)cw, f) == (size_t)cw;
        if (f && fclose(f) != 0) done = false;
        if (done) {
            remove(dst);
            done = rename(part, dst) == 0;
        }
        if (!done) remove(part);
    }
    free(px);
    s_deadline = saved ? now_ms() + TOS_JS_SLICE_MS : 0;
    return JS_NewBool(c, done);
}

/* ---- 后台文件操作 / Background file jobs ---- */

// fs.copy(src, dstDir, {onProgress}) → Promise<{name, files, bytes}>：把文件或整个文件夹复制进 dstDir（同名自动改成
// “名字 (2)”）；fs.removeTree(path, {onProgress}) → Promise<{files}>：删掉文件或整个文件夹。都在主循环里每轮做一小段
// （不卡界面），onProgress({done, total, bytes}) 大约每半秒一次；同一时间只有一个，应用退出就停（复制到一半的文件
// 删掉）。路径和读写一样查权限。/ fs.copy copies a file or a whole folder into dstDir (renaming to "name (2)" on a
// clash); fs.removeTree deletes a file or a whole folder. Both run a slice per loop round (the UI stays responsive),
// call onProgress({done, total, bytes}) about every half second, run one at a time and stop with the app (a
// half-copied file is removed). Paths are permission checked as for file access.
#define FJ_MAX 20000

typedef struct {
    char* src;   // 复制：源；删除：要删的 / Copy: source; delete: the target
    char* dst;   // 复制：目标（文件夹为 NULL 表示只建目录）/ Copy: destination
    bool dir;
} fj_item_t;

static struct {
    bool on, copy;
    fj_item_t* items;
    int n, at;
    FILE *in, *out;
    uint64_t bytes;
    char part[480], name[256];
    JSValue resolve, reject, progress;
    int64_t last_report;
} F;

static void fj_free(void) {
    if (F.in) fclose(F.in);
    if (F.out) {
        fclose(F.out);
        remove(F.part);
    }
    F.in = F.out = NULL;
    for (int i = 0; i < F.n; i++) {
        free(F.items[i].src);
        free(F.items[i].dst);
    }
    heap_caps_free(F.items);
    F.items = NULL;
    F.n = F.at = 0;
    F.on = false;
}

static bool fj_add(const char* src, const char* dst, bool dir) {
    if (F.n >= FJ_MAX) return false;
    if (F.n % 256 == 0) {
        fj_item_t* v = heap_caps_realloc(F.items, sizeof(*v) * (size_t)(F.n + 256), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!v) return false;
        F.items = v;
    }
    F.items[F.n] = (fj_item_t){strdup(src), dst ? strdup(dst) : NULL, dir};
    return F.items[F.n++].src != NULL;
}

// 先序列出：文件夹在它的内容前面。/ Pre-order listing: a folder before its contents.
static bool fj_walk(const char* src, const char* dst) {
    struct stat st;
    if (stat(src, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return fj_add(src, dst, false);
    if (!fj_add(src, dst, true)) return false;
    DIR* d = opendir(src);
    struct dirent* e;
    bool ok = d != NULL;
    while (ok && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char s2[480], d2[480];
        snprintf(s2, sizeof(s2), "%.220s/%.255s", src, e->d_name);
        if (dst) snprintf(d2, sizeof(d2), "%.220s/%.255s", dst, e->d_name);
        ok = fj_walk(s2, dst ? d2 : NULL);
    }
    if (d) closedir(d);
    return ok;
}

static void fj_settle(bool ok, const char* why) {
    stat_forget();
    JSValue fn = ok ? F.resolve : F.reject;
    JSValue arg;
    if (ok) {
        arg = JS_NewObject(s_ctx);
        int files = 0;
        for (int i = 0; i < F.n; i++) files += !F.items[i].dir;
        JS_SetPropertyStr(s_ctx, arg, "files", JS_NewInt32(s_ctx, files));
        JS_SetPropertyStr(s_ctx, arg, "bytes", JS_NewFloat64(s_ctx, (double)F.bytes));
        if (F.name[0]) JS_SetPropertyStr(s_ctx, arg, "name", JS_NewString(s_ctx, F.name));
    } else {
        arg = error_value(s_ctx, why);
    }
    JSValue res = F.resolve, rej = F.reject, prog = F.progress;
    F.resolve = F.reject = F.progress = JS_UNDEFINED;
    // 整个文件夹删掉以后，书不在了的目录缓存清掉。/ After a folder removal, drop the indexes whose books are gone.
    if (ok && !F.copy) {
        tos_ui_read_index_sweep();
        tos_pack_recheck();
    }
    fj_free();
    call0(fn, 1, &arg);
    if (s_ctx) {
        JS_FreeValue(s_ctx, arg);
        JS_FreeValue(s_ctx, res);
        JS_FreeValue(s_ctx, rej);
        JS_FreeValue(s_ctx, prog);
    }
}

static void fj_report(void) {
    if (!JS_IsFunction(s_ctx, F.progress) || now_ms() - F.last_report < 500) return;
    F.last_report = now_ms();
    JSValue arg = JS_NewObject(s_ctx);
    JS_SetPropertyStr(s_ctx, arg, "done", JS_NewInt32(s_ctx, F.at));
    JS_SetPropertyStr(s_ctx, arg, "total", JS_NewInt32(s_ctx, F.n));
    JS_SetPropertyStr(s_ctx, arg, "bytes", JS_NewFloat64(s_ctx, (double)F.bytes));
    JSValue fn = JS_DupValue(s_ctx, F.progress);
    call0(fn, 1, &arg);
    if (s_ctx) {
        JS_FreeValue(s_ctx, arg);
        JS_FreeValue(s_ctx, fn);
    }
}

// 每轮最多做 40 ms。删除：先删文件，最后倒着删文件夹。/ At most 40 ms per round. Delete: files first, then the
// folders in reverse.
static void fj_tick(void) {
    if (!F.on || !s_ctx) return;
    const int64_t until = now_ms() + 40;
    // 只是拷文件的缓冲，放 PSRAM：小纸内部内存很紧，Wi-Fi 的固定接收缓冲要 12 KB 连续块。
    // Plain file-copy buffer, kept in PSRAM: the Read Pico is short on internal RAM and Wi-Fi needs 12 KB
    // of contiguous static RX buffers.
    EXT_RAM_BSS_ATTR static uint8_t buf[32 * 1024];
    while (F.on && now_ms() < until) {
        if (F.copy) {
            if (F.out) {
                const size_t n = fread(buf, 1, sizeof(buf), F.in);
                if (n && fwrite(buf, 1, n, F.out) != n) return fj_settle(false, T("写不进 TF 卡（空间不够？）"));
                F.bytes += n;
                if (n == sizeof(buf)) continue;
                fclose(F.in);
                F.in = NULL;
                const bool closed = fclose(F.out) == 0;
                F.out = NULL;
                if (!closed || rename(F.part, F.items[F.at].dst) != 0) {
                    remove(F.part);
                    return fj_settle(false, T("写不进 TF 卡"));
                }
                F.at++;
                continue;
            }
            if (F.at >= F.n) return fj_settle(true, NULL);
            const fj_item_t* it = &F.items[F.at];
            if (it->dir) {
                mkdir(it->dst, 0755);
                F.at++;
                continue;
            }
            F.in = fopen(it->src, "rb");
            snprintf(F.part, sizeof(F.part), "%.470s.part", it->dst);
            F.out = F.in ? fopen(F.part, "wb") : NULL;
            if (!F.in || !F.out) return fj_settle(false, F.in ? T("写不进 TF 卡") : T("读不出源文件"));
        } else {
            if (F.at >= F.n) return fj_settle(true, NULL);
            // 先文件后文件夹：文件按顺序，文件夹在所有文件删完后倒着删。/ Files in order, folders in reverse once
            // every file is gone.
            const fj_item_t* it = &F.items[F.at];
            if (!it->dir && remove(it->src) != 0) return fj_settle(false, T("有文件删不掉"));
            F.at++;
            if (F.at == F.n)
                for (int i = F.n - 1; i >= 0; i--)
                    if (F.items[i].dir && rmdir(F.items[i].src) != 0) return fj_settle(false, T("有文件夹删不掉"));
        }
    }
    fj_report();
}

// 目标目录里不重名的名字：“名字 (2)”、“名字 (3)”……扩展名留在后面。/ A name not taken in the target folder:
// "name (2)", "name (3)"… keeping the extension last.
static void unique_name(const char* dir, const char* base, char* out, size_t cap) {
    char path[480];
    struct stat st;
    snprintf(out, cap, "%.250s", base);
    snprintf(path, sizeof(path), "%.220s/%.255s", dir, out);
    const char* dot = strrchr(base, '.');
    size_t stem = dot && dot != base ? (size_t)(dot - base) : strlen(base);
    if (stem > 220) stem = 220;
    for (int i = 2; stat(path, &st) == 0 && i < 1000; i++) {
        snprintf(out, cap, "%.*s (%d)%.16s", (int)stem, base, i, base + stem);
        snprintf(path, sizeof(path), "%.220s/%.255s", dir, out);
    }
}

static JSValue fj_start(JSContext* c, JSValueConst opts) {
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(c, fns);
    if (JS_IsException(p)) {
        fj_free();
        return p;
    }
    F.resolve = fns[0];
    F.reject = fns[1];
    F.progress = JS_IsObject(opts) ? JS_GetPropertyStr(c, opts, "onProgress") : JS_UNDEFINED;
    F.on = true;
    F.last_report = now_ms();
    return p;
}

static JSValue js_fs_copy(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    stat_forget();
    if (F.on) return JS_ThrowTypeError(c, "a file job is already running");
    const char* a = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    const char* b = argc > 1 ? JS_ToCString(c, argv[1]) : NULL;
    char src[400], dir[400];
    const bool ok = a && b && card_path(c, a, src, sizeof(src)) && card_path(c, b, dir, sizeof(dir));
    if (a) JS_FreeCString(c, a);
    if (b) JS_FreeCString(c, b);
    if (!ok) return JS_HasException(c) ? JS_EXCEPTION : JS_ThrowTypeError(c, "fs.copy(src, dstDir)");
    struct stat st;
    if (stat(src, &st) != 0) return JS_ThrowTypeError(c, "no such file");
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return JS_ThrowTypeError(c, "the destination is not a folder");
    // 不许把文件夹复制进它自己。/ A folder may not be copied into itself.
    const size_t sl = strlen(src);
    if (!strncmp(dir, src, sl) && (dir[sl] == 0 || dir[sl] == '/')) return JS_ThrowTypeError(c, "cannot copy a folder into itself");
    const char* base = strrchr(src, '/');
    unique_name(dir, base ? base + 1 : src, F.name, sizeof(F.name));
    char dst[480];
    snprintf(dst, sizeof(dst), "%.220s/%.255s", dir, F.name);
    // 列文件可能要一会儿，不算进应用的执行时间。/ Listing may take a while; it does not count against the app.
    const int64_t saved = s_deadline;
    s_deadline = 0;
    F.copy = true;
    F.bytes = 0;
    const bool walked = fj_walk(src, dst);
    s_deadline = saved ? now_ms() + TOS_JS_SLICE_MS : 0;
    if (!walked) {
        fj_free();
        return JS_ThrowRangeError(c, "too many files (at most %d) or unreadable", FJ_MAX);
    }
    return fj_start(c, argc > 2 ? argv[2] : JS_UNDEFINED);
}

static JSValue js_fs_remove_tree(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    stat_forget();
    if (F.on) return JS_ThrowTypeError(c, "a file job is already running");
    const char* a = argc > 0 ? JS_ToCString(c, argv[0]) : NULL;
    char path[400];
    const bool ok = a && card_path(c, a, path, sizeof(path));
    if (a) JS_FreeCString(c, a);
    if (!ok) return JS_HasException(c) ? JS_EXCEPTION : JS_ThrowTypeError(c, "fs.removeTree(path)");
    // 卡根不许删。/ The card root may not be removed.
    if (!strcmp(path, "/sdcard") || !strcmp(path, "/sdcard/")) return JS_ThrowTypeError(c, "cannot remove the card root");
    const int64_t saved = s_deadline;
    s_deadline = 0;
    F.copy = false;
    F.bytes = 0;
    F.name[0] = 0;
    const bool walked = fj_walk(path, NULL);
    s_deadline = saved ? now_ms() + TOS_JS_SLICE_MS : 0;
    if (!walked) {
        fj_free();
        return JS_ThrowRangeError(c, "too many files (at most %d) or unreadable", FJ_MAX);
    }
    return fj_start(c, argc > 1 ? argv[1] : JS_UNDEFINED);
}

/* ---- Wi-Fi 传文件 / Wi-Fi transfer ---- */

// ui.transfer({title, folders: [{path, label, exts}], network}) → Promise<{count}>：打开系统传文件页，手机或电脑在
// 网页上把文件传进给的目录，点“停止”后交回这次收了几个。path 和读写一样查权限（books: / comics: / pictures: /
// data:），inbox:（装应用的收件箱）和 fonts:（字体）只有桌面能用；exts 是扩展名（如 [".txt", ".epub"]）。network
// 默认 "auto"：有保存的 Wi-Fi 先连，连不上开设备热点；"wifi" / "hotspot" 只用那一种。
// ui.transfer({title, folders: [{path, label, exts}], network}) → Promise<{count}>: opens the system transfer page; a
// phone or computer uploads files on a web page into the given folders, and "停止" resolves with how many arrived.
// path is permission checked as for file access (books: / comics: / pictures: / data:); inbox: (the install inbox) and
// fonts: are for the launcher only; exts are extensions (such as [".txt", ".epub"]). network defaults to "auto": saved
// Wi-Fi first, the device hotspot when that fails; "wifi" / "hotspot" use only that one.
static struct {
    bool on;
    int net;           // 0 自动 1 Wi-Fi 2 热点 / 0 auto 1 Wi-Fi 2 hotspot
    int link_job, link_mode;
    bool server;
    tos_transfer_folder_t folders[TOS_TRANSFER_MAX_FOLDERS];
    int n;
    tos_xfer_view_t view;
    bool dirty;
    JSValue resolve;
    int64_t poll_ms;
} X;

static bool xfer_is_link(int job) { return X.on && job && job == X.link_job; }

static bool xfer_dir(JSContext* c, const char* in, char* out, size_t cap) {
    const bool inbox = !strncmp(in, "inbox:", 6), fonts = !strncmp(in, "fonts:", 6);
    if (inbox || fonts) {
        if (!is_launcher()) {
            JS_ThrowTypeError(c, "%s is for the launcher only", inbox ? "inbox:" : "fonts:");
            return false;
        }
        snprintf(out, cap, "%s", inbox ? "/sdcard/Apps/.inbox" : "/sdcard/fonts");
        return true;
    }
    return card_path(c, in, out, cap);
}

static void xfer_set(const char* line, const char* detail, int pct) {
    if (strcmp(X.view.line, line) || strcmp(X.view.detail, detail) || X.view.pct != pct) X.dirty = true;
    snprintf(X.view.line, sizeof(X.view.line), "%s", line);
    snprintf(X.view.detail, sizeof(X.view.detail), "%s", detail);
    X.view.pct = pct;
}

static void xfer_fail(const char* why) {
    X.view.state = 2;
    xfer_set(why, T("点“关闭”回去。"), -1);
    X.dirty = true;
}

static void xfer_link_done(tos_net_result_t* r) {
    X.link_job = 0;
    if (r->err == ESP_OK && r->status == 200 && r->body) {
        char mode[8] = "", ip[20] = "";
        tos_json_get_str(r->body, "mode", mode, sizeof(mode));
        tos_json_get_str(r->body, "ip", ip, sizeof(ip));
        tos_json_get_str(r->body, "ssid", X.view.ssid, sizeof(X.view.ssid));
        tos_json_get_str(r->body, "password", X.view.password, sizeof(X.view.password));
        X.view.hotspot = !strcmp(mode, "ap");
        snprintf(X.view.url, sizeof(X.view.url), "http://%s", ip);
        if (tos_transfer_start(X.folders, X.n) != ESP_OK) {
            tos_net_submit_link(0);
            xfer_fail(T("传文件服务开不起来"));
            return;
        }
        X.server = true;
        X.view.state = 1;
        xfer_set(T("等待上传…"), T("传的时候不会锁屏，传完点“停止”。"), -1);
        X.dirty = true;
        return;
    }
    // 自动：Wi-Fi 连不上就改开设备热点。/ Auto: when Wi-Fi fails, open the device hotspot instead.
    if (X.net == 0 && X.link_mode == 1) {
        char line[160];
        snprintf(line, sizeof(line), "%s", T("连不上 Wi-Fi，改开设备热点…"));
        X.link_mode = 2;
        X.link_job = tos_net_submit_link(2);
        xfer_set(line, r->error, -1);
        if (!X.link_job) xfer_fail(T("开不了设备热点"));
        return;
    }
    char line[160];
    snprintf(line, sizeof(line), T("连不上：%s"), r->error[0] ? r->error : T("网络出错"));
    tos_net_submit_link(0);
    xfer_fail(line);
}

// 每半秒看一下服务的状态，变了才重画。/ Check the service every half second; redraw only on a change.
static void xfer_poll(void) {
    if (!X.on || !X.server || now_ms() - X.poll_ms < 500) return;
    X.poll_ms = now_ms();
    tos_transfer_status_t st;
    tos_transfer_status(&st);
    char line[160], detail[160];
    if (st.uploading) {
        snprintf(line, sizeof(line), T("正在收：%s"), st.name);
        snprintf(detail, sizeof(detail), T("已收好 %d 个"), st.done);
        xfer_set(line, detail, st.total ? (int)(st.got * 100 / st.total) : 0);
        return;
    }
    if (st.done) snprintf(line, sizeof(line), T("已收好 %d 个文件"), st.done);
    else snprintf(line, sizeof(line), "%s", T("等待上传…"));
    if (st.error[0]) snprintf(detail, sizeof(detail), T("上次出错：%s"), st.error);
    else if (st.last[0]) snprintf(detail, sizeof(detail), T("最近：%s"), st.last);
    else snprintf(detail, sizeof(detail), "%s", T("传的时候不会锁屏，传完点“停止”。"));
    xfer_set(line, detail, -1);
}

// 收尾：停服务、放开网络，call_js 时把收了几个交给应用。/ Wind down: stop the service and let the network go; with
// call_js, hand the app how many arrived.
static void xfer_finish(bool call_js) {
    if (!X.on) return;
    int done = 0;
    if (X.server) {
        tos_transfer_status_t st;
        tos_transfer_status(&st);
        done = st.done;
        tos_transfer_stop();
    }
    tos_net_submit_link(0);
    JSValue res = X.resolve;
    X.resolve = JS_UNDEFINED;
    X.on = X.server = false;
    X.link_job = 0;
    if (!s_ctx) return;
    if (call_js && JS_IsFunction(s_ctx, res)) {
        JSValue arg = JS_NewObject(s_ctx);
        JS_SetPropertyStr(s_ctx, arg, "count", JS_NewInt32(s_ctx, done));
        call0(res, 1, &arg);
        if (s_ctx) JS_FreeValue(s_ctx, arg);
    }
    if (s_ctx) JS_FreeValue(s_ctx, res);
}

bool tos_js_take_xfer(tos_xfer_view_t* out) {
    if (!X.on || !X.dirty) return false;
    X.dirty = false;
    *out = X.view;
    return true;
}

// 只有收图片扩展名的目录才默认开启相册转换；应用包、书籍这类目录不该把 image/* 混进 accept。
// Default album conversion only for folders that accept pictures; app/book folders must not pull image/* into accept.
static bool xfer_exts_have_picture(const char* list) {
    static const char* const pics[] = { ".jpg", ".jpeg", ".png", ".bmp", ".gif", ".webp" };
    const char* p = list;
    while (*p) {
        const char* end = p;
        while (*end && *end != ' ') end++;
        size_t len = (size_t)(end - p);
        for (size_t k = 0; k < sizeof(pics) / sizeof(pics[0]); k++) {
            if (strlen(pics[k]) == len && !strncmp(p, pics[k], len)) return true;
        }
        p = *end ? end + 1 : end;
    }
    return false;
}

static JSValue js_transfer(JSContext* c, JSValueConst t, int argc, JSValueConst* argv) {
    if (X.on) return JS_ThrowTypeError(c, "a transfer is already open");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(c, "ui.transfer({folders})");
    memset(X.folders, 0, sizeof(X.folders));
    memset(&X.view, 0, sizeof(X.view));
    X.n = 0;
    JSValue fl = JS_GetPropertyStr(c, argv[0], "folders");
    int64_t count = 0;
    if (JS_IsArray(fl)) JS_GetLength(c, fl, &count);
    if (count < 1 || count > TOS_TRANSFER_MAX_FOLDERS) {
        JS_FreeValue(c, fl);
        return JS_ThrowRangeError(c, "folders: 1 to %d entries", TOS_TRANSFER_MAX_FOLDERS);
    }
    char desc[200];
    snprintf(desc, sizeof(desc), "%s", T("收："));
    for (int64_t i = 0; i < count; i++) {
        JSValue f = JS_GetPropertyUint32(c, fl, (uint32_t)i);
        tos_transfer_folder_t* d = &X.folders[X.n];
        const char* path = JS_IsObject(f) ? prop_cstr(c, f, "path") : NULL;
        const bool ok = path && xfer_dir(c, path, d->dir, sizeof(d->dir));
        if (path) JS_FreeCString(c, path);
        if (!ok) {
            JS_FreeValue(c, f);
            JS_FreeValue(c, fl);
            return JS_HasException(c) ? JS_EXCEPTION : JS_ThrowTypeError(c, "folders[%d].path", (int)i);
        }
        const char* label = prop_cstr(c, f, "label");
        snprintf(d->label, sizeof(d->label), "%s", label ? label : T("文件"));
        if (label) JS_FreeCString(c, label);
        // exts：数组或空格分开的字符串，统一成小写。/ exts: an array or a space-separated string, lower-cased.
        JSValue ex = JS_GetPropertyStr(c, f, "exts");
        char list[96] = "";
        if (JS_IsArray(ex)) {
            int64_t en = 0;
            JS_GetLength(c, ex, &en);
            for (int64_t k = 0; k < en; k++) {
                JSValue e = JS_GetPropertyUint32(c, ex, (uint32_t)k);
                const char* s = JS_ToCString(c, e);
                if (s) {
                    if (strlen(list) + strlen(s) + 2 < sizeof(list)) {
                        if (list[0]) strcat(list, " ");
                        strcat(list, s);
                    }
                    JS_FreeCString(c, s);
                }
                JS_FreeValue(c, e);
            }
        } else if (JS_IsString(ex)) {
            const char* s = JS_ToCString(c, ex);
            if (s) {
                snprintf(list, sizeof(list), "%s", s);
                JS_FreeCString(c, s);
            }
        }
        JS_FreeValue(c, ex);
        JS_FreeValue(c, f);
        for (char* p = list; *p; p++)
            if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
        // 每个扩展名都要合格。/ Every extension must pass.
        bool exts_ok = list[0] != 0;
        char tmp[96];
        snprintf(tmp, sizeof(tmp), "%s", list);
        for (char* tok = strtok(tmp, " "); tok && exts_ok; tok = strtok(NULL, " ")) exts_ok = tos_transfer_ext_ok(tok);
        if (!exts_ok || strlen(list) >= sizeof(d->exts)) {
            JS_FreeValue(c, fl);
            return JS_ThrowTypeError(c, "folders[%d].exts: extensions like \".txt\"", (int)i);
        }
        snprintf(d->exts, sizeof(d->exts), "%s", list);
        // 收图片的目录默认在手机上先缩小转灰度（convert: false 关掉，传原图）；不收图片的目录默认不转，网页也就不加
        // image/*（否则安卓浏览器直接打开相册选不了 .tpk 这类文件）。/ Folders taking pictures shrink and gray them on the
        // phone by default (convert: false sends originals); other folders default to off, so the page adds no image/*
        // (which makes Android browsers open the photo picker and hides files like .tpk).
        {
            JSValue fo = JS_GetPropertyUint32(c, fl, (uint32_t)i);
            JSValue cv = JS_GetPropertyStr(c, fo, "convert");
            // 显式 convert: true/false 照旧；只有没写时才按收不收图片决定默认值。
            // Explicit convert: true/false is honored; only the default depends on extensions.
            d->convert = JS_IsBool(cv) ? (bool)JS_ToBool(c, cv) : xfer_exts_have_picture(list);
            JS_FreeValue(c, cv);
            JS_FreeValue(c, fo);
        }
        char part[100];
        snprintf(part, sizeof(part), T("%s%s（%s）"), X.n ? T("、") : "", d->label, d->exts);
        if (strlen(desc) + strlen(part) < sizeof(desc)) strcat(desc, part);
        X.n++;
    }
    JS_FreeValue(c, fl);
    const char* title = prop_cstr(c, argv[0], "title");
    snprintf(X.view.title, sizeof(X.view.title), "%s", title ? title : T("Wi-Fi 传文件"));
    if (title) JS_FreeCString(c, title);
    const char* net = prop_cstr(c, argv[0], "network");
    X.net = net && !strcmp(net, "wifi") ? 1 : net && !strcmp(net, "hotspot") ? 2 : 0;
    if (net) JS_FreeCString(c, net);
    snprintf(X.view.folders, sizeof(X.view.folders), "%s", desc);
    tos_wifi_known_t known[1];
    X.link_mode = X.net ? X.net : tos_net_wifi_known(known, 1) > 0 ? 1 : 2;
    X.link_job = tos_net_submit_link(X.link_mode);
    if (!X.link_job) return JS_ThrowInternalError(c, "network queue is full");
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(c, fns);
    if (JS_IsException(p)) return p;
    X.resolve = fns[0];
    JS_FreeValue(c, fns[1]);
    X.on = true;
    X.server = false;
    X.view.state = 0;
    xfer_set(X.link_mode == 2 ? T("正在开设备热点…") : T("正在连 Wi-Fi…"), "", -1);
    X.dirty = true;
    return p;
}

static void install_api(void) {
    JSValue g = JS_GetGlobalObject(s_ctx);
    JSValue ui = JS_NewObject(s_ctx);
    put_fn(ui, "render", js_render, 2);
    put_fn(ui, "frameCaps", js_frame_caps, 0);
    put_fn(ui, "keyboard", js_keyboard, 1);
    put_fn(ui, "read", js_read, 1);
    put_fn(ui, "note", js_note, 1);
    put_fn(ui, "page", js_page, 0);
    put_fn(ui, "transfer", js_transfer, 1);
    JS_SetPropertyStr(s_ctx, g, "ui", ui);
    put_fn(g, "setTimeout", js_set_timeout, 2);
    put_fn(g, "setInterval", js_set_interval, 2);
    put_fn(g, "clearTimeout", js_clear_timer, 1);
    put_fn(g, "clearInterval", js_clear_timer, 1);
    JSValue st = JS_NewObject(s_ctx);
    put_fn(st, "get", js_storage_get, 2);
    put_fn(st, "set", js_storage_set, 2);
    JS_SetPropertyStr(s_ctx, g, "storage", st);
    JSValue os = JS_NewObject(s_ctx);
    put_fn(os, "apps", js_apps, 0);
    put_fn(os, "recent", js_recent, 0);
    put_fn(os, "clearRecent", js_clear_recent, 0);
    put_fn(os, "startPage", js_start_page, 0);
    put_fn(os, "open", js_open, 1);
    put_fn(os, "now", js_now, 0);
    put_fn(os, "mem", js_mem, 0);
    put_fn(os, "install", js_install, 0);
    put_fn(os, "uninstall", js_uninstall, 2);
put_fn(os, "restart", js_restart, 0);
put_fn(os, "powerOff", js_power_off, 0);
put_fn(os, "bootloader", js_bootloader, 0);
    JSValue host = JS_NewObject(s_ctx);
    put_fn(host, "status", js_host_status, 0);
    put_fn(host, "reload", js_host_reload, 0);
    put_fn(host, "configure", js_host_configure, 1);
    put_fn(os, "info", js_info, 0);
    put_fn(os, "t", js_os_t, 2);
    put_fn(os, "lang", js_os_lang, 0);
    put_fn(os, "setLang", js_os_set_lang, 1);
    JSValue display = JS_NewObject(s_ctx);
    put_fn(display, "scale", js_display_scale, 0);
    put_fn(display, "setScale", js_display_set_scale, 1);
    put_fn(display, "textDepth", js_display_depth, 0);
    put_fn(display, "setTextDepth", js_display_set_depth, 1);
    put_fn(display, "textSize", js_display_text_size, 0);
    put_fn(display, "setTextSize", js_display_set_text_size, 1);
    put_fn(display, "bookImages", js_display_book_images, 0);
    put_fn(display, "setBookImages", js_display_set_book_images, 1);
    put_fn(display, "tarot", js_display_tarot, 0);
put_fn(display, "setTarot", js_display_set_tarot, 1);
put_fn(display, "homeFull", js_display_home_full, 0);
put_fn(display, "setHomeFull", js_display_set_home_full, 1);
    put_fn(display, "lockStyle", js_display_lock_style, 0);
    put_fn(display, "setLockStyle", js_display_set_lock_style, 1);
    put_fn(display, "shelfStyle", js_display_shelf_style, 0);
    put_fn(display, "setShelfStyle", js_display_set_shelf_style, 1);
    put_fn(display, "mainRefresh", js_display_main_refresh, 0);
    put_fn(display, "setMainRefresh", js_display_set_main_refresh, 1);
    put_fn(display, "signature", js_display_signature, 0);
    put_fn(display, "setSignature", js_display_set_signature, 1);
    put_fn(display, "deviceName", js_display_device_name, 0);
    put_fn(display, "setDeviceName", js_display_set_device_name, 1);
    put_fn(display, "avatar", js_display_avatar, 0);
    put_fn(display, "setAvatar", js_display_set_avatar, 1);
    put_fn(display, "lockPin", js_display_lock_pin, 0);
    put_fn(display, "setLockPin", js_display_set_lock_pin, 2);
    put_fn(display, "panelRepair", js_display_panel_repair, 0);
    put_fn(display, "smooth", js_display_smooth, 0);
    put_fn(display, "setSmooth", js_display_set_smooth, 1);
    put_fn(display, "readerGestures", js_display_reader_gestures, 0);
    put_fn(display, "setReaderGesture", js_display_set_reader_gesture, 2);
    put_fn(display, "readerKeys", js_display_reader_keys, 0);
    put_fn(display, "setReaderKey", js_display_set_reader_key, 2);
    put_fn(display, "systemKeys", js_display_system_keys, 0);
    put_fn(display, "setSystemKey", js_display_set_system_key, 2);
    put_fn(display, "readerFullPages", js_display_reader_full_pages, 0);
    put_fn(display, "setReaderFullPages", js_display_set_reader_full_pages, 1);
    put_fn(display, "readerPowerTurn", js_display_reader_power_turn, 0);
    put_fn(display, "setReaderPowerTurn", js_display_set_reader_power_turn, 1);
    put_fn(display, "fonts", js_display_fonts, 0);
    put_fn(display, "font", js_display_font, 0);
    put_fn(display, "setFont", js_display_set_font, 1);
    JS_SetPropertyStr(s_ctx, os, "display", display);
    JSValue sound = JS_NewObject(s_ctx);
    put_fn(sound, "supported", js_sound_supported, 0);
    put_fn(sound, "available", js_sound_available, 0);
    put_fn(sound, "beep", js_sound_beep, 2);
    put_fn(sound, "play", js_sound_play, 1);
    put_fn(sound, "stop", js_sound_stop, 0);
    put_fn(sound, "enabled", js_sound_enabled, 0);
    put_fn(sound, "setEnabled", js_sound_set_enabled, 1);
    put_fn(sound, "touch", js_sound_touch, 0);
    put_fn(sound, "setTouch", js_sound_set_touch, 1);
    put_fn(sound, "volume", js_sound_volume, 0);
    put_fn(sound, "setVolume", js_sound_set_volume, 1);
    JS_SetPropertyStr(s_ctx, os, "sound", sound);
    // 没有蓝牙的固件也有 os.bt（supported() 为 false）。/ Firmware without Bluetooth has os.bt too (supported() false).
    JSValue bt = JS_NewObject(s_ctx);
    put_fn(bt, "supported", js_bt_supported, 0);
    put_fn(bt, "state", js_bt_state, 0);
    put_fn(bt, "bonds", js_bt_bonds, 0);
    put_fn(bt, "setEnabled", js_bt_set_enabled, 1);
    put_fn(bt, "scan", js_bt_scan, 1);
    put_fn(bt, "devices", js_bt_devices, 0);
    put_fn(bt, "connect", js_bt_connect, 1);
    put_fn(bt, "disconnect", js_bt_disconnect, 0);
    put_fn(bt, "forget", js_bt_forget, 1);
    put_fn(bt, "learn", js_bt_learn, 1);
    JSValue btr = JS_NewObject(s_ctx);
    put_fn(btr, "start", js_bt_remote_start, 1);
    put_fn(btr, "stop", js_bt_remote_stop, 0);
    put_fn(btr, "key", js_bt_remote_key, 1);
    put_fn(btr, "press", js_bt_remote_press, 1);
    put_fn(btr, "release", js_bt_remote_release, 1);
    put_fn(btr, "state", js_bt_remote_state, 0);
    put_fn(btr, "hosts", js_bt_remote_hosts, 0);
    put_fn(btr, "forget", js_bt_remote_forget, 1);
    put_fn(btr, "pairNew", js_bt_remote_pair_new, 0);
    JS_SetPropertyStr(s_ctx, bt, "remote", btr);
    JS_SetPropertyStr(s_ctx, os, "bt", bt);
    JSValue tm = JS_NewObject(s_ctx);
    put_fn(tm, "get", js_time_get, 0);
    put_fn(tm, "set", js_time_set, 1);
    put_fn(tm, "setLocal", js_time_set_local, 5);
    put_fn(tm, "sync", js_time_sync, 0);
    JS_SetPropertyStr(s_ctx, os, "time", tm);
    JSValue power = JS_NewObject(s_ctx);
    put_fn(power, "get", js_power_get, 0);
    put_fn(power, "set", js_power_set, 1);
    JS_SetPropertyStr(s_ctx, os, "power", power);
    JSValue light=JS_NewObject(s_ctx);
    put_fn(light,"get",js_frontlight_get,0);
    put_fn(light,"set",js_frontlight_set,1);
    JS_SetPropertyStr(s_ctx,os,"frontlight",light);
    JSValue wallpaper = JS_NewObject(s_ctx);
    put_fn(wallpaper, "get", js_wallpaper_get, 0);
    put_fn(wallpaper, "set", js_wallpaper_set, 1);
    put_fn(wallpaper, "refresh", js_wallpaper_refresh, 0);
    put_fn(wallpaper, "desktop", js_desktop_get, 0);
    put_fn(wallpaper, "setDesktop", js_desktop_set, 2);
    JS_SetPropertyStr(s_ctx, os, "wallpaper", wallpaper);
    put_fn(host, "request", js_host_request, 2);
    put_fn(host, "download", js_host_download, 2);
    put_fn(host, "unpair", js_host_unpair, 0);
    put_fn(host, "dns", js_host_dns, 0);
    put_fn(host, "setDns", js_host_set_dns, 2);
    JS_SetPropertyStr(s_ctx, os, "host", host);
    JSValue wifi = JS_NewObject(s_ctx);
    put_fn(wifi, "known", js_wifi_known, 0);
    put_fn(wifi, "scan", js_wifi_scan, 0);
    put_fn(wifi, "save", js_wifi_save, 2);
    put_fn(wifi, "forget", js_wifi_forget, 1);
    put_fn(wifi, "prefer", js_wifi_prefer, 1);
    JS_SetPropertyStr(s_ctx, os, "wifi", wifi);
    JSValue monitor = JS_NewObject(s_ctx);
    put_fn(monitor, "status", js_monitor_status, 0);
    put_fn(monitor, "set", js_monitor_set, 1);
    JS_SetPropertyStr(s_ctx, os, "monitor", monitor);
    JSValue fw = JS_NewObject(s_ctx);
    put_fn(fw, "latest", js_firmware_latest, 0);
    put_fn(fw, "check", js_firmware_check, 1);
    put_fn(fw, "apply", js_firmware_apply, 0);
    put_fn(fw, "install", js_firmware_install, 1);
    put_fn(fw, "status", js_firmware_status, 0);
    put_fn(fw, "abort", js_firmware_abort, 0);
    put_fn(fw, "tfCheck", js_firmware_tf_check, 0);
    put_fn(fw, "tfInstall", js_firmware_tf_install, 0);
    JS_SetPropertyStr(s_ctx, os, "firmware", fw);
    JS_SetPropertyStr(s_ctx, g, "os", os);
    JSValue remote = JS_NewObject(s_ctx);
    put_fn(remote, "call", js_remote_call, 2);
    put_fn(remote, "save", js_remote_save, 2);
    put_fn(remote, "unpack", js_remote_unpack, 2);
    JSValue fs = JS_NewObject(s_ctx);
    put_fn(fs, "list", js_fs_list, 1);
    put_fn(fs, "stat", js_fs_stat, 1);
    put_fn(fs, "remove", js_fs_remove, 1);
    put_fn(fs, "readText", js_fs_read_text, 1);
    put_fn(fs, "writeText", js_fs_write_text, 2);
    put_fn(fs, "copy", js_fs_copy, 3);
    put_fn(fs, "makeCover", js_fs_make_cover, 2);
    put_fn(fs, "removeTree", js_fs_remove_tree, 2);
    JS_SetPropertyStr(s_ctx, g, "fs", fs);
    JS_SetPropertyStr(s_ctx, g, "remote", remote);
    JSValue app = JS_NewObject(s_ctx);
    JS_SetPropertyStr(s_ctx, app, "id", JS_NewString(s_ctx, s_app->id));
    put_fn(app, "exit", js_exit, 0);
    put_fn(app, "onBack", js_on_back, 1);
    put_fn(app, "onKey", js_on_key, 1);
    JS_SetPropertyStr(s_ctx, g, "app", app);
    JSValue con = JS_NewObject(s_ctx);
    put_fn(con, "log", js_log, 1);
    JS_SetPropertyStr(s_ctx, g, "console", con);
    JS_FreeValue(s_ctx, g);
}

/* ---- 生命周期 / Lifecycle ---- */

/* ---- 字节码 / Bytecode ---- */

// 卡上应用的字节码缓存：第一次打开时编译，存成 code/app.bc（和版本目录同级，换版本、退回上一版都覆盖这一份，卸载时随
// code/ 删掉），之后直接载入，不再解析源码。文件头记版本目录名和 app.js 长度，对不上就重编。QuickJS 载入字节码时几乎
// 不做检查，卡上的文件可能被改过，所以整份用本机钥匙做 HMAC（钥匙随固件变，换固件旧缓存自然作废），校验不过当没有。
// The bytecode cache of card apps: compiled on the first open and kept as code/app.bc (beside the version folders;
// a new version or a rollback overwrites the same file, and it goes with code/ on uninstall), then loaded instead of
// parsing the source. The header names the version folder and app.js's length; a mismatch recompiles. QuickJS barely
// checks bytecode it loads and a card file may have been altered, so the whole file carries an HMAC under this
// device's key (which changes with the firmware, retiring old caches); a file that fails it counts as absent.
#define BC_MAGIC "TOSBC1\n"
#define BC_MAX (4 * 1024 * 1024)
typedef struct {
    char magic[8];
    uint32_t src_len;   // app.js 的长度 / app.js's length
    uint32_t bc_len;
    char src_id[40];    // 版本目录名（内容哈希前 16 位）/ Version folder name (first 16 hex of the content hash)
    uint8_t mac[32];    // 上面各项加字节码的 HMAC-SHA256 / HMAC-SHA256 of the fields above and the bytecode
} bc_head_t;

static uint8_t s_bc_key[32];
static int s_bc_key_state;   // 0 还没取，1 有，-1 取不到（这次开机不用缓存）/ 0 not yet, 1 have it, -1 unavailable

static bool bc_key(void) {
    if (s_bc_key_state == 0) s_bc_key_state = tos_secret_build_key("tos-bytecode-v1", s_bc_key) ? 1 : -1;
    return s_bc_key_state > 0;
}

static void bc_mac(const bc_head_t* h, const uint8_t* bc, uint8_t out[32]) {
    tos_pkg_hmac_sha256(s_bc_key, h, offsetof(bc_head_t, mac), bc, h->bc_len, out);
}

// 卡上应用的缓存路径和来源名：dir 是 .../code/<版本>，缓存是 .../code/app.bc。/ A card app's cache path and source
// name: dir is .../code/<version>, the cache is .../code/app.bc.
static bool bc_where(const tos_js_app_t* app, char* path, size_t cap, char* id, size_t id_cap) {
    const char* slash = app->dir ? strrchr(app->dir, '/') : NULL;
    if (!slash || !slash[1] || strlen(slash + 1) >= id_cap) return false;
    const int n = snprintf(path, cap, "%.*s/app.bc", (int)(slash - app->dir), app->dir);
    if (n <= 0 || (size_t)n >= cap) return false;
    snprintf(id, id_cap, "%s", slash + 1);
    return true;
}

// 读缓存：文件头、来源、长度和 HMAC 都对上才返回字节码（PSRAM，调用方放）。/ Read the cache: returns the bytecode
// (PSRAM; caller frees) only when the header, source, length and HMAC all match.
static uint8_t* bc_load(const char* path, const char* id, size_t src_len, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    bc_head_t h;
    uint8_t* bc = NULL;
    if (fread(&h, 1, sizeof(h), f) == sizeof(h) && !memcmp(h.magic, BC_MAGIC, sizeof(h.magic)) &&
        h.src_len == src_len && h.bc_len > 0 && h.bc_len <= BC_MAX && !strncmp(h.src_id, id, sizeof(h.src_id)) &&
        bc_key()) {
        bc = heap_caps_malloc(h.bc_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (bc && fread(bc, 1, h.bc_len, f) == h.bc_len) {
            uint8_t mac[32];
            bc_mac(&h, bc, mac);
            uint8_t diff = 0;
            for (int i = 0; i < 32; i++) diff |= mac[i] ^ h.mac[i];
            if (diff) {
                ESP_LOGW(TAG, "%s: bytecode cache fails its check, recompiling", path);
                heap_caps_free(bc);
                bc = NULL;
            } else {
                *len = h.bc_len;
            }
        } else {
            heap_caps_free(bc);
            bc = NULL;
        }
    }
    fclose(f);
    return bc;
}

// 写缓存：整份写临时文件再改名，断电不会留下半个。/ Write the cache to a temp file and rename it, so a power cut
// never leaves half of one.
static void bc_save(const char* path, const char* id, size_t src_len, const uint8_t* bc, size_t len) {
    if (len == 0 || len > BC_MAX || !bc_key()) return;
    bc_head_t h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, BC_MAGIC, sizeof(h.magic));
    h.src_len = (uint32_t)src_len;
    h.bc_len = (uint32_t)len;
    snprintf(h.src_id, sizeof(h.src_id), "%s", id);
    bc_mac(&h, bc, h.mac);
    char tmp[272];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE* f = fopen(tmp, "wb");
    bool ok = false;
    if (f) {
        ok = fwrite(&h, 1, sizeof(h), f) == sizeof(h) && fwrite(bc, 1, len, f) == len;
        ok = fclose(f) == 0 && ok;
        if (ok) {
            remove(path);
            ok = rename(tmp, path) == 0;
        }
        if (!ok) remove(tmp);
    }
    if (!ok) ESP_LOGW(TAG, "%s: bytecode cache not saved (%d)", path, errno);
}

// 内置桌面没有预编译字节码时（编固件的电脑上没有 C 编译器）：开机后第一次启动时编好，存在 PSRAM（约 80 KB），之后
// 每次回桌面直接载入。有预编译字节码时直接从 flash 载入，不占这块内存。
// When the built-in launcher has no precompiled bytecode (the build machine had no C compiler): compiled on its first
// start after boot and kept in PSRAM (about 80 KB), then loaded on every return to the desktop. With precompiled
// bytecode it loads straight from flash and this memory is not used.
static uint8_t* s_launcher_bc;
static size_t s_launcher_bc_len;
static const char* s_launcher_bc_src;   // 编出这份字节码的源码（地址和长度对上才用）/ The source it came from
static size_t s_launcher_bc_src_len;

// 跑内置桌面的源码：有字节码就载入，没有就编译、留一份字节码再跑。/ Run the built-in launcher: load the bytecode
// when there is one, else compile, keep the bytecode and run.
static JSValue eval_launcher(const char* code, const char* name) {
    const size_t code_len = strlen(code);
    if (s_launcher_bc && (s_launcher_bc_src != code || s_launcher_bc_src_len != code_len)) {
        heap_caps_free(s_launcher_bc);
        s_launcher_bc = NULL;
        s_launcher_bc_len = 0;
    }
    if (s_launcher_bc) {
        JSValue fn = JS_ReadObject(s_ctx, s_launcher_bc, s_launcher_bc_len, JS_READ_OBJ_BYTECODE);
        if (!JS_IsException(fn)) return JS_EvalFunction(s_ctx, fn);
        // 读不出来（不该发生）：丢掉，照源码来。/ Unreadable (should not happen): drop it and use the source.
        JS_FreeValue(s_ctx, JS_GetException(s_ctx));
        heap_caps_free(s_launcher_bc);
        s_launcher_bc = NULL;
        s_launcher_bc_len = 0;
    }
    JSValue fn = JS_Eval(s_ctx, code, code_len, name, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(fn)) return fn;
    size_t n = 0;
    uint8_t* bc = JS_WriteObject(s_ctx, &n, fn, JS_WRITE_OBJ_BYTECODE);
    if (bc) {
        s_launcher_bc = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_launcher_bc) {
            memcpy(s_launcher_bc, bc, n);
            s_launcher_bc_len = n;
            s_launcher_bc_src = code;
            s_launcher_bc_src_len = code_len;
        }
        js_free(s_ctx, bc);
    }
    return JS_EvalFunction(s_ctx, fn);
}

// 跑一个应用的代码：内置的有预编译字节码就从 flash 载入，没有就用内存里那份（eval_launcher）；卡上的先试缓存，没有
// 或不对就编译、存一份再跑。from 记用了哪种，写日志用。/ Run an app's code: a built-in one loads its precompiled
// bytecode from flash, else the copy in memory (eval_launcher); a card app tries its cache first, and compiles, saves
// a copy and runs when there is none or it does not match. from records which, for the log.
static const char* const FROM[] = {"", " (bytecode)", " (flash bytecode)", " (card bytecode)", " (compiled, cached)"};
static JSValue run_code(const tos_js_app_t* app, const char* code, size_t code_len, int* from) {
    *from = 0;
    if (app->code) {
        if (app->bc && app->bc_len) {
            JSValue fn = JS_ReadObject(s_ctx, app->bc, app->bc_len, JS_READ_OBJ_BYTECODE);
            if (!JS_IsException(fn)) {
                *from = 2;
                return JS_EvalFunction(s_ctx, fn);
            }
            // 读不出来（不该发生，字节码和引擎是一起编的）：照源码来。/ Unreadable (should not happen: the bytecode
            // and the engine are built together): use the source.
            JS_FreeValue(s_ctx, JS_GetException(s_ctx));
            ESP_LOGW(TAG, "%s: precompiled bytecode unreadable, compiling the source", app->id);
        }
        if (is_launcher()) {
            *from = s_launcher_bc && s_launcher_bc_src == code && s_launcher_bc_src_len == code_len ? 1 : 0;
            return eval_launcher(code, app->id);
        }
        return JS_Eval(s_ctx, code, code_len, app->id, JS_EVAL_TYPE_GLOBAL);
    }
    char path[256], id[40];
    if (!bc_where(app, path, sizeof(path), id, sizeof(id))) return JS_Eval(s_ctx, code, code_len, app->id, JS_EVAL_TYPE_GLOBAL);
    size_t n = 0;
    uint8_t* cached = bc_load(path, id, code_len, &n);
    if (cached) {
        JSValue fn = JS_ReadObject(s_ctx, cached, n, JS_READ_OBJ_BYTECODE);
        heap_caps_free(cached);
        if (!JS_IsException(fn)) {
            *from = 3;
            return JS_EvalFunction(s_ctx, fn);
        }
        JS_FreeValue(s_ctx, JS_GetException(s_ctx));
    }
    JSValue fn = JS_Eval(s_ctx, code, code_len, app->id, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(fn)) return fn;
    uint8_t* bc = JS_WriteObject(s_ctx, &n, fn, JS_WRITE_OBJ_BYTECODE);
    if (bc) {
        bc_save(path, id, code_len, bc, n);
        js_free(s_ctx, bc);
        *from = 4;
    } else {
        // 堆不够写不出字节码：这次不存，照常跑。/ Not enough heap to write the bytecode: skip saving, run as usual.
        JS_FreeValue(s_ctx, JS_GetException(s_ctx));
    }
    return JS_EvalFunction(s_ctx, fn);
}

bool tos_js_start(const tos_js_app_t* app) {
    stat_forget();
    tos_js_stop();
    const int64_t t0 = now_ms();
    size_t bytes = app->heap ? app->heap : TOS_JS_HEAP_DEFAULT;
    if (!heap_open(bytes)) {
        ESP_LOGE(TAG, "%s: cannot reserve %u KB for the JS heap", app->id, (unsigned)(bytes / 1024));
        return false;
    }
    s_rt = JS_NewRuntime2(&MALLOC, NULL);
    if (!s_rt) {
        heap_close();
        return false;
    }
    JS_SetMemoryLimit(s_rt, bytes - 64 * 1024);
    JS_SetMaxStackSize(s_rt, 24 * 1024);
    JS_SetInterruptHandler(s_rt, on_interrupt, NULL);
    s_ctx = JS_NewContext(s_rt);
    if (!s_ctx) {
        JS_FreeRuntime(s_rt);
        s_rt = NULL;
        heap_close();
        return false;
    }
    s_app = app;
    s_switch = NULL;
    s_first_render = true;
    s_last_title[0] = 0;
    tos_ui_forget_pages();
    s_on_back = s_on_key = JS_UNDEFINED;
    memset(s_timers, 0, sizeof(s_timers));
    install_api();
    store_load();
    // TF 卡上的应用：现读 app.js，执行完就放掉源码。/ Apps on the card: read app.js now and free the source after
    // running it.
    size_t code_len = 0;
    char* loaded = app->code ? NULL : tos_pkg_read_code(app->dir, &code_len);
    const char* code = app->code ? app->code : loaded;
    if (!code) {
        ESP_LOGE(TAG, "%s: cannot read app.js from %s", app->id, app->dir ? app->dir : "?");
        tos_js_stop();
        return false;
    }
    if (pkg_of(app)) {
        tos_pkg_started(app->id);
        pkg_flags_clear(app->id, false, true);
        char mp[240];
        snprintf(mp, sizeof(mp), "%s/manifest.json", app->dir);
        s_manifest = read_text(mp, 16 * 1024);
    }
    s_started_ms = now_ms();
    s_confirmed = !pkg_of(app);
    enter();
    int from = 0;
    const bool ok = leave(run_code(app, code, app->code ? strlen(code) : code_len, &from));
    heap_caps_free(loaded);
    s_launch_ms = now_ms() - t0;
    ESP_LOGI(TAG, "%s started in %lld ms%s: heap %u KB, used %u KB", app->id, (long long)s_launch_ms,
             FROM[from], (unsigned)(bytes / 1024), (unsigned)(heap_used() / 1024));
    // 打开成功的应用记进“最近”（桌面不记）。/ A successfully opened app goes into Recents (the launcher does not).
    if (ok && s_catalog_n > 0 && app != &s_catalog[0]) recent_push(app->id);
    return ok;
}

void tos_js_stop(void) {
    stat_forget();
    if (!s_rt) return;
    // 后台文件操作跟着应用停（复制到一半的删掉）。/ A file job stops with its app (a half copy is removed).
    if (F.on) {
        JS_FreeValue(s_ctx, F.resolve);
        JS_FreeValue(s_ctx, F.reject);
        JS_FreeValue(s_ctx, F.progress);
        F.resolve = F.reject = F.progress = JS_UNDEFINED;
        fj_free();
    }
    // 应用退出时传文件一起停，网络放开。/ A transfer stops with its app and the network is let go.
    if (X.on) {
        xfer_finish(false);
        tos_ui_xfer_close();
    }
    // 应用放的声音跟着停。/ The app's sound stops with it.
    if (s_snd_stop) s_snd_stop();
    // 应用开的“当遥控器”也跟着停。/ Acting as a remote, if the app started it, stops with it too.
    tos_bt_remote_stop();
    // 键盘和词库在应用区里，先关掉。/ The keyboard and lexicon live in the app area; close them first.
    tos_ui_kbd_reset();
    // 墓碑：这个应用排的请求一起作废，正在下的停下、删掉临时文件，网络马上让给下一个应用。/ Tombstone: this app's
    // requests are void; the download under way stops with its temporary file removed, freeing the network for the
    // next app at once.
    tos_net_cancel_all();
    pending_clear();
    heap_caps_free(s_manifest);
    s_manifest = NULL;
    ESP_LOGI(TAG, "%s stopped: peak %u KB of %u KB", s_app ? s_app->id : "?", (unsigned)(heap_peak() / 1024),
             (unsigned)(s_heap_size / 1024));
    for (int i = 0; i < MAX_TIMERS; i++)
        if (s_timers[i].id) JS_FreeValue(s_ctx, s_timers[i].fn);
    memset(s_timers, 0, sizeof(s_timers));
    handlers_free(s_handlers, &s_handler_n);
    handlers_free(s_next_handlers, &s_next_handler_n);
    store_flush();
    s_store_dirty = false;
    JS_FreeValue(s_ctx, s_store);
    JS_FreeValue(s_ctx, s_on_back);
    JS_FreeValue(s_ctx, s_on_key);
    s_on_key = JS_UNDEFINED;
    tr_free(s_ctx);
    fjs_clear();
    JS_FreeValue(s_ctx, s_kbd_fn);
    JS_FreeValue(s_ctx, s_kbd_resolve);
    JS_FreeValue(s_ctx, s_read_resolve);
    JS_FreeValue(s_ctx, s_read_progress);
    s_store = s_on_back = s_kbd_fn = s_kbd_resolve = s_read_resolve = s_read_progress = JS_UNDEFINED;
    s_kbd_req_on = s_read_req_on = false;
    if (s_pending) {
        tos_tree_free(s_pending);
        s_pending = NULL;
    }
    JS_FreeContext(s_ctx);
    JS_FreeRuntime(s_rt);
    s_ctx = NULL;
    s_rt = NULL;
    s_app = NULL;
    heap_close();
}

// 设了的壁纸文件已经不在（看图时删了）：改成不用壁纸。/ The wallpaper file is gone (deleted while viewing): switch
// to no wallpaper.
static void wallpaper_check(void) {
    tos_net_status_t st;
    tos_net_status(&st);
    if (st.desktop[0]) {
        // 桌面背景那张也删了：改回白底。/ The desktop background was deleted too: back to white.
        char d[260];
        struct stat db;
        snprintf(d, sizeof(d), "/sdcard/pictures/%s", st.desktop);
        if (stat(d, &db) != 0) {
            const tos_net_config_t cfg = {.desktop = "", .lock_idle = -1, .lock_mode = -1};
            ESP_LOGI(TAG, "desktop background %s is gone, cleared", st.desktop);
            tos_net_configure(&cfg);
            desktop_apply();
        }
    }
    if (!st.wallpaper[0]) return;
    char p[260];
    struct stat sb;
    snprintf(p, sizeof(p), "/sdcard/pictures/%s", st.wallpaper);
    if (stat(p, &sb) == 0) return;
    const tos_net_config_t cfg = {.wallpaper = "", .lock_idle = -1, .lock_mode = -1};
    ESP_LOGI(TAG, "wallpaper %s is gone, cleared", st.wallpaper);
    tos_net_configure(&cfg);
}

void tos_js_event(tos_event_t ev) {
    if (!s_ctx) return;
    // 键盘按了确定：把文字交给打开它的输入框的 onSubmit。/ Keyboard Go: hand the text to the onSubmit of the input
    // that opened it.
    // 阅读页：报进度给 onProgress；退出（或打不开，index 为 1）时兑现 ui.read 的 Promise。/ The reading page: report
    // progress to onProgress; on exit (or a failed open, index 1) settle the ui.read Promise.
    if (ev.handler == TOS_H_XFER_STOP) {
        stat_forget();   // 传进来的书和文件 / Books and files that came in
        xfer_finish(true);
        return;
    }
    // 看图时删了图：壁纸要是那张就不用了。/ A picture was deleted while viewing: drop the wallpaper if it was that one.
    if (ev.handler == TOS_H_READ_DELETED) {
        wallpaper_check();
        return;
    }
    // 看图时长按设壁纸：系统自己存（只认 pictures/ 里的），不经过应用。/ Long-press wallpaper while viewing: the system
    // saves it itself (pictures/ only), not the app.
    if (ev.handler == TOS_H_READ_WALLPAPER) {
        char p[400];
        if (tos_ui_read_picture(p, sizeof(p)) && !strncmp(p, "/sdcard/pictures/", 17)) {
            const tos_net_config_t cfg = {.wallpaper = p + 17, .lock_idle = -1, .lock_mode = -1};
            const bool saved = tos_net_configure(&cfg) == ESP_OK;
            ESP_LOGI(TAG, "wallpaper %s: %s", p + 17, saved ? "saved" : "not saved");
            if (saved) tos_ui_wallpaper_build(p);
        }
        return;
    }
    // 看图时长按设桌面背景（0.0.37 起）：同样由系统存、做好缓存。/ Long-press desktop background while viewing (firmware
    // 0.0.37+): saved and cached by the system as well.
    if (ev.handler == TOS_H_READ_DESKTOP) {
        char p[400];
        if (tos_ui_read_picture(p, sizeof(p)) && !strncmp(p, "/sdcard/pictures/", 17)) {
            const tos_net_config_t cfg = {.desktop = p + 17, .lock_idle = -1, .lock_mode = -1};
            const bool saved = tos_net_configure(&cfg) == ESP_OK;
            ESP_LOGI(TAG, "desktop background %s: %s", p + 17, saved ? "saved" : "not saved");
            if (saved) tos_ui_desktop_build(p);
            desktop_apply();
        }
        return;
    }
    if (ev.handler == TOS_H_READ_PROGRESS) {
        if (JS_IsFunction(s_ctx, s_read_progress)) {
            JSValue fn = JS_DupValue(s_ctx, s_read_progress);
            JSValue arg = read_pos_value(s_ctx);
            call0(fn, 1, &arg);
            if (s_ctx) {
                JS_FreeValue(s_ctx, arg);
                JS_FreeValue(s_ctx, fn);
            }
        }
        return;
    }
    if (ev.handler == TOS_H_READ_DONE) {
        wallpaper_check();
        JSValue res = s_read_resolve;
        s_read_resolve = JS_UNDEFINED;
        JS_FreeValue(s_ctx, s_read_progress);
        s_read_progress = JS_UNDEFINED;
        if (JS_IsFunction(s_ctx, res)) {
            JSValue arg;
            if (ev.index == 1) {
                arg = JS_NewObject(s_ctx);
                JS_SetPropertyStr(s_ctx, arg, "error", JS_NewString(s_ctx, tos_ui_read_error()));
            } else {
                arg = read_pos_value(s_ctx);
            }
            call0(res, 1, &arg);
            if (s_ctx) JS_FreeValue(s_ctx, arg);
        }
        if (s_ctx) JS_FreeValue(s_ctx, res);
        return;
    }
    if (ev.handler == TOS_H_KBD_CANCEL || (ev.handler == TOS_H_KBD && JS_IsFunction(s_ctx, s_kbd_resolve))) {
        // ui.keyboard 打开的：确定给文字，取消给 null；输入框的取消什么都不做。/ Opened by ui.keyboard: Go gives the text and
        // cancel null; an input's cancel does nothing.
        JSValue res = s_kbd_resolve;
        s_kbd_resolve = JS_UNDEFINED;
        if (JS_IsFunction(s_ctx, res)) {
            JSValue arg = ev.handler == TOS_H_KBD ? JS_NewString(s_ctx, tos_ui_kbd_text()) : JS_NULL;
            call0(res, 1, &arg);
            if (s_ctx) JS_FreeValue(s_ctx, arg);
        }
        if (s_ctx) JS_FreeValue(s_ctx, res);
        return;
    }
    if (ev.handler == TOS_H_KBD) {
        JSValue fn = s_kbd_fn;
        s_kbd_fn = JS_UNDEFINED;
        if (JS_IsFunction(s_ctx, fn)) {
            JSValue arg = JS_NewString(s_ctx, tos_ui_kbd_text());
            call0(fn, 1, &arg);
            if (s_ctx) JS_FreeValue(s_ctx, arg);
        }
        if (s_ctx) JS_FreeValue(s_ctx, fn);
        return;
    }
    if (ev.handler == TOS_H_BACK) {
        if (JS_IsFunction(s_ctx, s_on_back)) call0(s_on_back, 0, NULL);
        else if (s_catalog_n > 0 && s_app != &s_catalog[0]) {
            confirm_now();
            s_switch = &s_catalog[0];
        }
        return;
    }
    if (ev.handler <= 0 || ev.handler > s_handler_n) return;
    // 先复制一份：回调里可能 render，换掉回调表。/ Copy first: the callback may render and replace the table.
    handler_t h = s_handlers[ev.handler - 1];
    // 输入框刚打开键盘：先记下 onSubmit（之后页面重画会换掉回调表）。/ An input just opened the keyboard: keep its
    // onSubmit now (later renders replace the handler table).
    if (h.kind == HK_INPUT) {
        if (ev.index == TOS_EV_INPUT_OPEN) {
            JS_FreeValue(s_ctx, s_kbd_fn);
            s_kbd_fn = JS_DupValue(s_ctx, h.fn);
        }
        return;
    }
    JSValue fn = JS_DupValue(s_ctx, h.fn);
    // frame：onInput({type, x, y, t})，逻辑坐标。/ Frame: onInput({type, x, y, t}) in logical coordinates.
    if (h.kind == HK_FRAME) {
        JSValue o = JS_NewObject(s_ctx);
        JS_SetPropertyStr(s_ctx, o, "type", JS_NewString(s_ctx, ev.index == 1 ? "long" : "tap"));
        JS_SetPropertyStr(s_ctx, o, "x", JS_NewInt32(s_ctx, ev.x));
        JS_SetPropertyStr(s_ctx, o, "y", JS_NewInt32(s_ctx, ev.y));
        JS_SetPropertyStr(s_ctx, o, "t", JS_NewInt64(s_ctx, now_ms()));
        call0(fn, 1, &o);
        if (s_ctx) {
            JS_FreeValue(s_ctx, o);
            JS_FreeValue(s_ctx, fn);
        }
        return;
    }
    // 画布：onTap(x, y)，画布坐标。/ Canvas: onTap(x, y) in canvas coordinates.
    if (h.kind == HK_POINT) {
        JSValue xy[2] = {JS_NewInt32(s_ctx, ev.x), JS_NewInt32(s_ctx, ev.y)};
        call0(fn, 2, xy);
        if (s_ctx) JS_FreeValue(s_ctx, fn);
        return;
    }
    JSValue arg;
    int argc = 0;
    if (h.kind == HK_INDEX) {
        arg = JS_NewInt32(s_ctx, ev.index);
        argc = 1;
    } else if (h.kind == HK_TOGGLE) {
        arg = JS_NewBool(s_ctx, !h.value);
        argc = 1;
    } else {
        arg = JS_UNDEFINED;
    }
    call0(fn, argc, &arg);
    if (s_ctx) {
        JS_FreeValue(s_ctx, arg);
        JS_FreeValue(s_ctx, fn);
    }
}

void tos_js_tick(void) {
    if (!s_ctx) {
        tos_net_result_t r;
        while (tos_net_take(&r)) tos_net_free(&r);
        return;
    }
    net_tick();
    xfer_poll();
    fj_tick();
    frame_tick();
    if (!s_ctx) return;
    const int64_t now = now_ms();
    // 新版本稳定跑过 10 秒就算通过试用。/ A new version that runs 10 seconds passes its trial.
    if (!s_confirmed && now - s_started_ms > 10000) {
        s_confirmed = true;
        tos_pkg_confirm(s_app->id);
        pkg_flags_clear(s_app->id, true, false);
    }
    for (int i = 0; i < MAX_TIMERS && s_ctx; i++) {
        jtimer_t* t = &s_timers[i];
        if (!t->id || now < t->due) continue;
        JSValue fn = JS_DupValue(s_ctx, t->fn);
        if (t->interval) {
            t->due = now + t->interval;
        } else {
            JS_FreeValue(s_ctx, t->fn);
            *t = (jtimer_t){0};
        }
        call0(fn, 0, NULL);
        if (s_ctx) JS_FreeValue(s_ctx, fn);
    }
}

tos_tree_t* tos_js_take(tos_commit_t* how) {
    tos_tree_t* t = s_pending;
    if (t && how) *how = s_pending_how;
    s_pending = NULL;
    return t;
}

tos_sys_t tos_js_take_system(void) {
    const tos_sys_t s = s_system;
    s_system = TOS_SYS_NONE;
    return s;
}

const tos_js_app_t* tos_js_take_switch(void) {
    const tos_js_app_t* a = s_switch;
    s_switch = NULL;
    return a;
}

void tos_js_stats(tos_js_stats_t* out) {
    *out = (tos_js_stats_t){0};
    if (!s_rt) return;
    out->heap = s_heap_size;
    out->used = heap_used();
    out->peak = heap_peak();
    out->launch_ms = s_launch_ms;
}

bool tos_js_busy(void) {
    if (F.on || X.on) return true;
    for (int i = 0; i < MAX_PENDING; i++)
        if (s_pending_calls[i].job) return true;
    return false;
}
