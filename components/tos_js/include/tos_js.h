/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：TreaderOS 的 JS 运行时。一次只跑一个应用：打开时从 PSRAM 划一整块给它当 JS 堆，退出时连引擎一起整块还回去。
 * 应用用 ui.render 交出积木树，用 setTimeout / setInterval 定时，用 storage 存自己的数据；
 * 每次进 JS 都有执行时间上限，超时或出错只结束这个应用。
 *
 * English: TreaderOS JS runtime. One app at a time: on launch it gets a whole PSRAM block as its JS heap, and on exit
 * the block goes back together with the engine. Apps hand over block trees with ui.render, time with setTimeout /
 * setInterval and keep their own data with storage. Every entry into JS has a time limit; a timeout or an error only
 * ends that app.
 *
 * 冻结：只在调用方的任务里运行，不自己起任务；不碰硬件、不刷屏，渲染交给 tos_ui，推屏交给调用方。
 * Frozen: runs only on the caller's task and starts none of its own; no hardware access and no presenting — rendering
 * goes to tos_ui and presenting to the caller.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tos_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 一个应用：id、显示名、源码（以 0 结尾）、申请的 JS 堆大小（0 用默认）。/ One app: id, display name, source
/// (NUL-terminated) and the requested JS heap size (0 for the default).
typedef struct {
    const char* id;
    const char* name;
    const char* code;   ///< 内置应用的源码；装在 TF 卡上的为 NULL / Built-in source; NULL for apps on the card
    size_t heap;
    const char* dir;    ///< 装在 TF 卡上的应用的代码目录 / Code folder of an app installed on the card
    /// 内置应用编固件时预编译好的字节码（在 flash 里，只读）；没有为 NULL，现场编译 code。/ Bytecode of a built-in
    /// app precompiled with the firmware (read-only, in flash); NULL when absent, and code is compiled on the device.
    const uint8_t* bc;
    size_t bc_len;
} tos_js_app_t;

/// 重新读 TF 卡上已装的应用。/ Re-read the apps installed on the card.
void tos_js_refresh_apps(void);

#define TOS_JS_HEAP_DEFAULT (1536 * 1024)
/// 开机划出固定的应用区（PSRAM 里一整块），之后每个应用的 JS 堆都放在里面，不再临时申请；应用申请的 JS 堆最多到
/// 应用区大小。不调用时退回每次临时申请。/ Reserve the fixed app area at boot (one PSRAM block); every app's JS heap
/// lives in it from then on, never allocated ad hoc, and an app may ask for up to its size. Without it, heaps are
/// allocated per launch.
bool tos_js_reserve_area(size_t bytes);
size_t tos_js_area_size(void);
/// 应用区里 JS 堆后面那段，给系统组件（拼音词库等）用：分配的内存清零，当前应用退出时整段作废，用的组件要在
/// 那之前放掉（tos_js_stop 会先调 tos_ui_kbd_reset）。没有剩余时返回 NULL。
/// / The part of the app area after the JS heap, for system components (the pinyin lexicon and so on): allocations
/// are zeroed and the whole part is void once the current app exits, so users free it before then (tos_js_stop calls
/// tos_ui_kbd_reset first). NULL when nothing is left.
/// 系统信息，给设置页的 os.info()：固件版本、正在用的字体名。/ System info for os.info() on the settings page:
/// firmware version and the font in use.
void tos_js_set_info(const char* version, const char* font);
void tos_js_set_device(const char* name, bool firmware_updates);

// System callbacks run on the caller's main task; JS has no board dependency.
void tos_js_set_frontlight(bool (*get)(bool* enabled, int* brightness, int* warmth),
                          bool (*set)(bool enabled, int brightness, int warmth));

/// os.sound 用的发声：ready 板子能不能响；play 在后台放 count 个音（hz_ms 是成对的频率和毫秒，调用后可以放掉），
/// 成功返回 true；stop 停下。不设就是没有声音。/ Sound for os.sound: ready says whether the board can sound; play
/// starts count notes in the background (hz_ms holds frequency and ms pairs, free once it returns), true on success;
/// stop silences it; volume sets the level (1..3) at once when Settings change it. Unset means no sound.
void tos_js_set_sound(bool (*ready)(void), bool (*play)(const uint16_t* hz_ms, int count), void (*stop)(void),
                      void (*volume)(int level));

/// ui.keyboard 请求打开键盘时的参数；主循环取走后用 tos_ui_kbd_open 打开。/ Options of a ui.keyboard request; the
/// main loop takes them and opens the keyboard with tos_ui_kbd_open.
typedef struct {
    char title[96];
    char value[256];
    char placeholder[96];
    bool chinese;
} tos_js_kbd_req_t;
bool tos_js_take_kbd(tos_js_kbd_req_t* out);

/// ui.read 请求打开阅读页时的参数（path 已经换成卡上路径）；主循环取走后用 tos_ui_read_open 打开。
/// / Options of a ui.read request (path already mapped to the card); the main loop takes them and opens the reading
/// page with tos_ui_read_open.
typedef struct {
    char path[400];
    int chapter;
    int offset;
    int px;
    char save_dir[400];   ///< 存图目录（卡上路径），空是不存 / Save folder (card path); empty for none
    bool rtl;             ///< 漫画从右往左 / Comic right to left
    bool prev, next;      ///< 应用有上一话 / 下一话 / The app has a previous / next episode
} tos_js_read_req_t;
bool tos_js_take_read(tos_js_read_req_t* out);
void* tos_js_native_calloc(size_t n);
void tos_js_native_free(void* p);
size_t tos_js_native_free_bytes(void);
/// 单次进入 JS 的时间上限。/ Time limit for one entry into JS.
#define TOS_JS_SLICE_MS 2000

/// 内置应用（固件里的）；第一项是桌面，应用退出时回到它。os.apps() 列出内置应用加上 TF 卡上装的。
/// / Built-in apps (in the firmware); the first is the launcher apps return to. os.apps() lists them plus the apps
/// installed on the card.
void tos_js_set_catalog(const tos_js_app_t* apps, int count);
const tos_js_app_t* tos_js_find(const char* id);

/// 设置应用文件夹的根目录（设备上是 /sdcard/Apps，每个应用在 <根>/<id>/）。/ Root of the app folders
/// (/sdcard/Apps on the device; each app lives in <root>/<id>/).
void tos_js_set_data_root(const char* dir);

/// 打开应用：划 JS 堆、执行源码。失败返回 false（日志里有原因）。/ Launch an app: carve the heap and run the source.
/// Returns false on failure (the log says why).
bool tos_js_start(const tos_js_app_t* app);
/// 下次打开桌面时先显示哪一页（"recents" 是最近用过的应用，NULL 或 "" 是首页）。/ The page the launcher shows first
/// next time it opens ("recents" for recent apps, NULL or "" for home).
void tos_js_set_start_page(const char* page);
/// 下次启动桌面时是不是开在首页（没指定或指定 "home"）。/ Whether the next launcher start opens on the home page
/// (none given, or "home").
bool tos_js_start_page_home(void);
/// 传文件页要画的内容（ui.transfer 开着、有变化时返回 true）；主循环拿去 tos_ui_xfer_show。/ What the transfer page
/// should show (true while ui.transfer is open and something changed); the loop passes it to tos_ui_xfer_show.
bool tos_js_take_xfer(tos_xfer_view_t* out);
/// frame 贴完数据要刷的区域（有就返回 true，主循环拿去刷）。/ An area to present after a frame applied data (true
/// when there is one; the loop presents it).
bool tos_js_take_present(tos_present_t* out);
/// 屏下左右键交给应用（app.onKey 设了才收，返回 true 表示应用接了）。name 是 "key1" 或 "key3"。/ Hand the left or
/// right key below the panel to the app (only with app.onKey set; true when the app took it). name is "key1" or "key3".
bool tos_js_key(const char* name);
/// 应用在等东西（联网请求没回来、后台复制删除、传文件开着）：这时不自动锁屏。/ The app is waiting on something (a
/// network request, a background copy or delete, an open transfer): no automatic lock then.
bool tos_js_busy(void);
/// 退出当前应用，整块释放。/ End the current app and free everything.
void tos_js_stop(void);
const tos_js_app_t* tos_js_current(void);

/// 把触摸事件交给应用（点按、返回）。/ Hand a touch event to the app (tap, back).
void tos_js_event(tos_event_t ev);
/// 每轮主循环调：到点的定时器、Promise 后续。/ Call every loop: due timers and Promise jobs.
void tos_js_tick(void);

/// 应用上次 ui.render 之后还没取走的树；没有返回 NULL。how 是建议的提交方式。
/// / The tree from the app's last ui.render not yet taken, or NULL; how is the suggested commit kind.
tos_tree_t* tos_js_take(tos_commit_t* how);
/// 应用请求切换（os.open、app.exit、出错）；没有返回 NULL。/ A pending app switch (os.open, app.exit, a crash), or
/// NULL.
const tos_js_app_t* tos_js_take_switch(void);

/// 应用请求的系统动作（只有桌面能发起）。/ System actions requested by an app (the launcher only).
typedef enum {
    TOS_SYS_NONE = 0,
    TOS_SYS_RESTART,    ///< 重启 / Restart
    TOS_SYS_POWER_OFF,  ///< 关机 / Power off
    TOS_SYS_BOOTLOADER, ///< 进入 BOOT 模式 / Enter BOOT mode
} tos_sys_t;
tos_sys_t tos_js_take_system(void);

typedef struct {
    size_t heap;        ///< 划给应用的 JS 堆 / JS heap carved for the app
    size_t used;        ///< 现在用了多少 / In use now
    size_t peak;        ///< 打开以来最多用过 / Most used since launch
    int64_t launch_ms;  ///< 打开用了多久 / Time to launch
} tos_js_stats_t;
void tos_js_stats(tos_js_stats_t* out);

#ifdef __cplusplus
}
#endif
