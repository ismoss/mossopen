/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：P2 原型的开机与主循环：拉起板级硬件、读 VCOM、开内置字体，然后跑 JS 应用（先打开桌面）。
 * 触摸交给 tos_ui 做命中和按下态，事件交给当前 JS 应用；应用交出的树由 tos_ui 排版并决定刷新方式，这里只推屏。
 * 左右滑和屏下左右键翻页（第一页时左键返回），中键整屏 GC16，电源键锁屏浅睡。
 *
 * English: P2 prototype boot and loop: board bring-up, VCOM and the built-in font, then JS apps (the launcher first).
 * Touches go to tos_ui for hits and the pressed state, and events to the current JS app; the trees it hands over are
 * laid out by tos_ui, which also picks the refresh, and this file only presents. Horizontal swipes and the left/right
 * keys turn pages (the left key goes back on the first page), the middle key does a full GC16 and the power key locks
 * into light sleep.
 *
 * 冻结：不初始化、不读写 NVS，也不写 PMU 里的 VCOM（见设计文档 §3.2）。
 * Frozen: neither initialises nor touches NVS and never writes the PMU VCOM (see the design document §3.2).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "display.h"
#include "epd_highlevel.h"
#include "epdiy.h"
#include "esp_heap_caps.h"
#include "heap_diag.h"
#include "tos_mem.h"
#include "tos_mem_diag.h"
#include "esp_psram.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#if CONFIG_IDF_TARGET_ESP32S31
#include "soc/lp_system_reg.h"
#else
#include "soc/rtc_cntl_reg.h"
#endif
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "tos_fonts.h"
#include "pinyin_ime.h"
#include "app_touch.h"
#include <time.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "esp_ota_ops.h"
#include "tos_js.h"
#include "tos_net.h"
#include "tos_time.h"
#include "tos_pkg.h"
#include "tos_crash.h"
#include "tos_startup.h"
#include "tos_board.h"
#include "tos_bt.h"
#include "tos_i18n.h"
#include "book_image.h"
#include "tos_transfer.h"
#include "lock_pin.h"
#include "tos_monitor.h"
#include "tos_ui.h"
#include "ttf_font.h"

static const char* TAG = "tos";

#define LOOP_MS 20
#define POWER_KEY_POLL_MS 200
// 唤醒或开机后这段时间里的电源键短按不算。/ Ignore power-key shorts this long after boot or wake.
#define KEY_IGNORE_MS 2000
// 横向移动超过这么多算滑动翻页，超过 TAP_SLOP 算滑出、取消点按。两个数都跟 mossread 的
// UI_SWIPE_MIN_PX / UI_TOUCH_SLOP_PX 对齐；容差按二维距离算，动了就再也回不到轻点。
// Horizontal travel past this is a page swipe; past TAP_SLOP the tap is cancelled. Both match mossread's
// UI_SWIPE_MIN_PX / UI_TOUCH_SLOP_PX, and the slop is a two-dimensional distance: once the finger moved, it can never
// become a tap again.
#define SWIPE_PX 120
#define TAP_SLOP 24

// 阅读横屏时触摸报点仍是竖屏逻辑坐标，先换算到横屏逻辑；屏下三键条（按竖屏坐标）不换算。
// In landscape reading, touch reports are still portrait-logical; map them into the landscape grid. The key strip
// below the screen keeps portrait coordinates and is not mapped.
static void map_touch_landscape(uint16_t* x, uint16_t* y) {
    const enum EpdRotation r = epd_get_rotation();
    if (r == EPD_ROT_LANDSCAPE) {
        const int hx = *y, hy = epd_height() - 1 - (int)*x;
        *x = (uint16_t)hx;
        *y = (uint16_t)hy;
    } else if (r == EPD_ROT_INVERTED_LANDSCAPE) {
        const int hx = epd_width() - 1 - (int)*y, hy = (int)*x;
        *x = (uint16_t)hx;
        *y = (uint16_t)hy;
    }
}

// 内置应用只有桌面；其他应用装在 TF 卡 Apps/ 下。/ The launcher is the only built-in app; others are installed under
// Apps/ on the TF card.
extern const char launcher_js[] asm("_binary_launcher_js_start");
#ifdef TOS_LAUNCHER_BC
// 编固件时用同一份 QuickJS 预编译好的桌面字节码（main/CMakeLists.txt），在 flash 里只读，开机不用再编译。
// The launcher's bytecode, precompiled at build time with the same QuickJS (main/CMakeLists.txt); read-only in flash,
// so nothing is compiled at boot.
extern const uint8_t launcher_bc_start[] asm("_binary_launcher_bc_start");
extern const uint8_t launcher_bc_end[] asm("_binary_launcher_bc_end");
#endif

// 桌面的 JS 堆：设置页最重（五组同页约 705 KB，2026-12-16 在渲染台量得），给 1 MB 留余量；它和别的应用不同时跑，
// 用的是同一块应用区（PSRAM）。/ The launcher's JS heap: the settings page is the heaviest (the five groups on one
// page measure about 705 KB, taken on the render bench on 2026-12-16), so 1 MB leaves headroom; it never runs
// alongside another app and uses the same app area (PSRAM).
// 字节码地址开机时填（两个符号相减不是编译期常量）。/ The bytecode is filled in at boot (the difference of two
// symbols is not a compile-time constant).
static tos_js_app_t APPS[] = {
    {"os.launcher", N_("桌面"), launcher_js, 1024 * 1024, NULL, NULL, 0},
};

static EpdiyHighlevelState s_hl;
static uint8_t* s_fb;
static int s_w, s_h;


static void present(tos_present_t p) {
    if (p.mode == TOS_REFRESH_NONE) return;
    const int64_t t0 = esp_timer_get_time();
    enum EpdDrawError err;
    const bool whole = p.area.x == 0 && p.area.y == 0 && p.area.width >= s_w && p.area.height >= s_h;
    // 翻页（滑动、点底部箭头、按键都算）在桌面上用 8 级灰的波形：30 相比 37 相每页快约 70 ms，图标和大字看不出
    // 差别；别的应用和阅读、看图照旧 16 级。/ Page turns (swipe, the bottom arrows or keys) on the launcher use the
    // 8-gray waveform: 30 phases instead of 37, about 70 ms faster a page, with no visible difference on icons and
    // large text; other apps, reading and pictures keep 16 grays.
    int main_refresh = 0;
    if (tos_js_current() == &APPS[0]) {
        tos_net_status_t ns;
        tos_net_status(&ns);
        main_refresh = ns.main_refresh;
    }
    const EpdWaveform* gray8 = p.gray8 && tos_js_current() == &APPS[0] ? tos_board_gray8_waveform() : NULL;
    if (p.turn != 0 && main_refresh == 0) {
        err = update_display_page_turn(&s_hl, p.area, p.turn > 0 ? E0470_TURN_RTL : E0470_TURN_LTR);
        guard_draw_result(&s_hl, err);
        ESP_LOGI(TAG, "present turn %s %dx%d+%d+%d in %lld ms", p.turn > 0 ? "rtl" : "ltr", p.area.width,
                 p.area.height, p.area.x, p.area.y, (esp_timer_get_time() - t0) / 1000);
        return;
    }
    if (p.turn != 0 && main_refresh == 2) {
        err = update_display_page_turn_water(&s_hl, p.area, p.turn > 0 ? E0470_TURN_RTL : E0470_TURN_LTR);
        guard_draw_result(&s_hl, err);
        ESP_LOGI(TAG, "present turn(water) %s %dx%d+%d+%d in %lld ms", p.turn > 0 ? "rtl" : "ltr", p.area.width,
                 p.area.height, p.area.x, p.area.y, (esp_timer_get_time() - t0) / 1000);
        return;
    }
    switch (p.mode) {
    case TOS_REFRESH_DU: err = update_display_area_with(&s_hl, tos_board_waveform(), MODE_DU, p.area); break;
    case TOS_REFRESH_GC16: err = update_display_full(&s_hl); break;
    default:
        err = main_refresh == 1 ? update_display_area_with(&s_hl, tos_board_bw_waveform(), MODE_DU, p.area)
              : main_refresh == 2 ? update_display_area_with(&s_hl, tos_board_gray8_waveform(), MODE_GL16, p.area)
              : gray8   ? update_display_area_with(&s_hl, gray8, MODE_GL16, p.area)
              : p.diff  ? update_display_area_diff_with(&s_hl, tos_board_settings_scroll_waveform(), MODE_GL16, p.area)
              : p.scroll ? update_display_area_diff_with(&s_hl, tos_board_settings_scroll_waveform(), MODE_GL16, p.area)
              : whole ? update_display_mode(&s_hl, MODE_GL16)
                      : update_display_area_with(&s_hl, tos_board_waveform(), MODE_GL16, p.area);
        break;
    }
    guard_draw_result(&s_hl, err);
    // 画布里隔得远的几处：一块一块局部刷。/ Far-apart canvas spots: one partial refresh each.
    for (int i = 0; i < p.more_n && i < TOS_PRESENT_MORE && p.mode != TOS_REFRESH_GC16; i++) {
        err = update_display_area_with(&s_hl, tos_board_waveform(), p.mode == TOS_REFRESH_DU ? MODE_DU : MODE_GL16, p.more[i]);
        guard_draw_result(&s_hl, err);
    }
    ESP_LOGI(TAG, "present %s %dx%d+%d+%d%s in %lld ms",
             p.mode == TOS_REFRESH_DU ? "DU" : p.mode == TOS_REFRESH_GC16 ? "GC16" : gray8 ? "GL16/8" : p.scroll ? "GL16/scroll" : "GL16", p.area.width,
             p.area.height, p.area.x, p.area.y, p.more_n ? " (+ more)" : "", (esp_timer_get_time() - t0) / 1000);
}

static void launch(const tos_js_app_t* app, bool boot);
static bool s_wake_shown;   // 深睡唤醒时已经先刷出了存下的桌面 / The saved desktop was shown early on a deep wake
static bool s_home_compare; // 屏上是存下的桌面首页：桌面画好后和屏上比，一样就不刷 / The saved home is on screen:
                            // compare the launcher's first picture with it and skip the refresh when equal
static bool s_home_capture; // 桌面首页画好后存一份 / Save the home page once the launcher has drawn it
static size_t fb_bytes(void);
static void home_face_show(void);
static void home_face_save(void);

// 状态栏：电量、充电、时间（对过时才显示）、联网时的网络名。/ Status bar: battery, charging, time (once set) and the
// network name while online.
static tos_status_t read_status(void) {
    tos_status_t st = {.battery = -1};
    {
        int battery;
        bool charging;
        if (tos_board_battery(&battery, &charging)) {
            st.battery = battery;
            st.charging = charging;
        }
    }
    const time_t now = time(NULL);
    if (now > 1735689600) {
        struct tm tm;
        localtime_r(&now, &tm);
        snprintf(st.clock, sizeof(st.clock), "%02d:%02d", tm.tm_hour, tm.tm_min);
    }
    tos_net_status_t ns;
    tos_net_status(&ns);
    st.wifi_always = ns.wifi_always;
    st.wifi_rssi = ns.wifi_rssi;
    snprintf(st.signature, sizeof(st.signature), "%s", ns.signature);
    return st;
}

// 联网时 TLS 和 Wi-Fi 的缓冲在 PSRAM 里和刷屏抢带宽，刷屏多留余量（同 Treader）。/ While online, TLS and Wi-Fi
// buffers in PSRAM compete with presenting, so give the refresh more margin (as in Treader).
static volatile bool s_status_dirty; // 联网状态变了：主循环下一轮马上更新状态栏 / Network changed: refresh the status bar next round
static void on_net(bool online) {
    display_set_bulk_io(online);
    s_status_dirty = true;
}

#if CONFIG_IDF_TARGET_ESP32S31
// S31：第一次初始化 Wi-Fi 内部内存不够时，蓝牙先让出开机预留的控制器内存。蓝牙的开关都在主循环里做，联网任务只提
// 请求、等主循环做完（最多 5 秒）；Wi-Fi 启动后再请主循环按设置把蓝牙开回来（这时现申请，内存不够就报错）。小纸不用：
// 它的 Wi-Fi 固定缓冲已经收小，开机预留以后两边都放得下。/ S31: when the first Wi-Fi init runs out of internal memory,
// Bluetooth gives back the controller memory reserved at boot. Bluetooth is switched only in the main loop, so the
// network task asks and waits for the main loop (at most 5 s); once Wi-Fi has started it asks the main loop to bring
// Bluetooth back per Settings (allocating on the spot, reporting an error if memory is short). Read Pico does not need
// this: its smaller fixed Wi-Fi buffers leave room for both after the boot reservation.
static volatile bool s_bt_yield_ask, s_bt_yield_done, s_bt_yield_ok, s_bt_restore_ask;

static bool bt_yield_for_wifi(void) {
    s_bt_yield_done = false;
    s_bt_yield_ask = true;
    for (int i = 0; i < 250 && !s_bt_yield_done; i++) vTaskDelay(pdMS_TO_TICKS(20));
    s_bt_yield_ask = false;
    return s_bt_yield_done && s_bt_yield_ok;
}

static void bt_restore_after_wifi(void) { s_bt_restore_ask = true; }

// 主循环每轮调。/ Called every main-loop round.
static void bt_wifi_requests(void) {
    if (s_bt_yield_ask && !s_bt_yield_done) {
        s_bt_yield_ok = tos_bt_release_memory();
        ESP_LOGI(TAG, "bluetooth made room for wifi: %d", (int)s_bt_yield_ok);
        s_bt_yield_done = true;
    }
    if (s_bt_restore_ask) {
        s_bt_restore_ask = false;
        tos_bt_resume();
    }
}
#else
static void bt_wifi_requests(void) {}
#endif

static bool frontlight_get(bool* enabled, int* brightness, int* warmth) {
    tos_frontlight_t state;
    if (!tos_board_frontlight_get(&state)) return false;
    *enabled=state.enabled; *brightness=state.brightness; *warmth=state.warmth;
    return true;
}
static bool frontlight_set(bool enabled, int brightness, int warmth) {
    tos_frontlight_t previous;
    if (!tos_board_frontlight_get(&previous)) return false;
    const tos_frontlight_t next={enabled,brightness,warmth};
    if (tos_board_frontlight_set(&next) != ESP_OK) return false;
    const tos_net_config_t cfg={.lock_idle=-1,.lock_mode=-1,
        .frontlight_enabled=enabled?2:1,.frontlight_brightness=brightness+1,.frontlight_warmth=warmth+1};
    if (tos_net_configure(&cfg) == ESP_OK) return true;
    (void)tos_board_frontlight_set(&previous);
    return false;
}

// 取走应用交出的树并推屏；有切换请求就换应用。force >= 0 时用它当提交方式。/ Take the app's tree and present it;
// switch apps on request. force >= 0 overrides the commit kind.
static void pump(int force) {
    tos_commit_t how;
    tos_tree_t* t = tos_js_take(&how);
    if (t) {
        tos_present_t p = tos_ui_commit(t, force >= 0 ? (tos_commit_t)force : how);
        if (s_home_compare) {
            s_home_compare = false;
            if (p.mode != TOS_REFRESH_NONE) {
                // 和屏上存下的首页一样就不刷；不一样（整点换了问候、装了应用）照常刷，只有变了的点会动，先前按着存图
                // 点的也不算了。/ Equal to the saved home on screen: no refresh. Different (the greeting changed on
                // the hour, an app was installed): refresh as usual, where only changed pixels move, and taps made on
                // the saved picture are dropped.
                if (!memcmp(s_hl.front_fb, s_hl.back_fb, fb_bytes())) p.mode = TOS_REFRESH_NONE;
                else app_touch_flush();
            }
        }
        present(p);
        if (s_home_capture) {
            s_home_capture = false;
            home_face_save();
        }
    }
    tos_js_kbd_req_t kr;
    if (tos_js_take_kbd(&kr)) present(tos_ui_kbd_open(kr.title, kr.value, kr.placeholder, kr.chinese));
    static tos_js_read_req_t rr;
    if (tos_js_take_read(&rr)) {
        // 书（TXT、EPUB）打开要读卡、排版：先在屏幕下面亮一个“正在打开…”，不让人以为没点到。/ A book (TXT, EPUB)
        // reads the card and paginates before it shows: flash "正在打开…" at the bottom first so the tap does not look
        // lost.
        const char* dot = strrchr(rr.path, '.');
        if (dot && (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".epub"))) present(tos_ui_note(T("正在打开…")));
        tos_ui_read_comic(rr.rtl, rr.prev, rr.next);
        const tos_present_t p = tos_ui_read_open(rr.path, rr.chapter, rr.offset, rr.px, rr.save_dir);
        if (p.mode == TOS_REFRESH_NONE) tos_js_event((tos_event_t){.handler = TOS_H_READ_DONE, .index = 1});
        else present(p);
    }
    // 应用开着 ui.transfer：画（或更新）系统传文件页。/ An app has ui.transfer open: draw (or update) the system
    // transfer page.
    tos_xfer_view_t xv;
    if (tos_js_take_xfer(&xv)) present(tos_ui_xfer_show(&xv));
    // frame 贴完数据：刷变了的那块。/ A frame applied data: present the changed area.
    tos_present_t fp;
    while (tos_js_take_present(&fp)) present(fp);
    const tos_js_app_t* next = tos_js_take_switch();
    if (next) launch(next, false);
}

// 关掉传文件页并停服务（返回键、Home、锁屏前）；应用收到 Promise 结果。/ Close the transfer page and stop the
// service (Back, Home, before locking); the app gets its Promise result.
static void xfer_stop(void) {
    if (!tos_ui_xfer_active()) return;
    present(tos_ui_xfer_close());
    tos_js_event((tos_event_t){.handler = TOS_H_XFER_STOP, .index = 0});
    pump(-1);
}

static void launch(const tos_js_app_t* app, bool boot) {
    tos_crash_note_app(app->id);
    ESP_LOGI(TAG, "open %s (PSRAM free %u KB, largest %u KB)", app->id,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    tos_mem_internal_log("open app");
#ifdef TOS_HEAP_DIAG
    {
        // 诊断版：打开每个应用前打一份 PSRAM 清单（上一个应用已经退出）。/ Diagnostic builds: a PSRAM report before each
        // launch (the previous app has already exited).
        char why[48];
        snprintf(why, sizeof(why), "open %s", app->id);
        heap_diag_dump(why);
    }
#endif
    // 回桌面首页：先把上次存下的首页刷上去，桌面脚本在后面起来。/ Back to the launcher home: show the home saved last
    // time first while the launcher script starts behind it.
    const bool home = app == &APPS[0] && tos_js_start_page_home();
    s_home_compare = false;
    if (home && !boot) home_face_show();
    s_home_capture = home;
    app_touch_flush();
    if (!tos_js_start(app)) {
        // 打开失败：回桌面；桌面自己也失败就停在原画面。/ Launch failed: back to the launcher; if the launcher itself
        // fails, keep the current picture.
        if (app != &APPS[0]) launch(&APPS[0], boot);
        return;
    }
    // 唤醒时桌面已经先刷出来：这一次整页灰阶刷，只有变了的点会动，不再闪。/ With the desktop already shown on
    // waking, this one is a whole-page gray refresh where only changed pixels move, with no flash.
    const bool enter = boot && !s_wake_shown;
    s_wake_shown = false;
    tos_net_status_t hst;
    tos_net_status(&hst);
    pump(enter || (home && hst.home_full) ? TOS_COMMIT_ENTER : TOS_COMMIT_NAV);
}

// TF 卡能不能用（板子负责等探测、重新挂载）。/ Whether the TF card is usable (the board waits for the probe and
// remounts).
static bool card_ready(void) { return tos_board_card_ready(); }

// 蓝牙的配对信息：TF 卡 TreaderOS/bt-<名字>.bin，和保存的 Wi-Fi 一样加密（同一个设备钥匙，另派生一把）。没插卡时读写都
// 算失败，免得之后插上卡把卡上的配对盖掉。/ Bluetooth pairings: TreaderOS/bt-<name>.bin on the TF card, encrypted like
// the saved Wi-Fi (the same device key, another derived key). Without a card both load and save fail, so a card
// inserted later never has its pairings overwritten.
static esp_err_t bt_store_load(const char* name, void* buf, size_t cap, size_t* len) {
    if (!card_ready()) return ESP_FAIL;
    char path[64];
    snprintf(path, sizeof(path), "/sdcard/TreaderOS/bt-%s.bin", name);
    return tos_secret_load(path, "tos-bt-v1", buf, cap, len);
}
static esp_err_t bt_store_save(const char* name, const void* data, size_t len) {
    if (!card_ready()) return ESP_FAIL;
    char path[64];
    snprintf(path, sizeof(path), "/sdcard/TreaderOS/bt-%s.bin", name);
    return tos_secret_save(path, "tos-bt-v1", data, len);
}
static const tos_bt_storage_t BT_STORE = {bt_store_load, bt_store_save};

// 回到桌面（Home）或最近用过的应用：先让当前应用收尾——阅读页关掉并把位置交给它、键盘取消——再打开桌面。
// Go to the launcher (Home) or the recent apps: first let the current app wind down (the reading page closes and
// hands it the position, the keyboard cancels), then open the launcher.
static void to_launcher(const char* page) {
    if (tos_ui_xfer_active()) {
        tos_ui_xfer_close();
        tos_js_event((tos_event_t){.handler = TOS_H_XFER_STOP, .index = 0});
        tos_js_tick();
    }
    if (tos_ui_read_active()) {
        tos_ui_read_close();
        tos_js_event((tos_event_t){.handler = TOS_H_READ_DONE, .index = 0});
        tos_js_tick();
    }
    if (tos_ui_kbd_active()) {
        tos_ui_kbd_cancel();
        tos_js_event((tos_event_t){.handler = TOS_H_KBD_CANCEL, .index = 0});
        tos_js_tick();
    }
    tos_js_set_start_page(page);
    launch(&APPS[0], false);
}

// 屏下三键：左返回、中 Home（按住 0.5 秒整屏刷新）、右向下翻页（和点底部那条的下一页键一样，翻不了就什么都不做；
// 阅读页里是下一页）。以前右键是“最近用过的应用”，系统不跑多任务，这一下只会误按。阅读页（看书、漫画、大图）返回
// 先收起工具条，在正文就退出回到原来的应用。
// 阅读正文里的三键自定义动作（设置 › 个性化功能 › 阅读 › 阅读设置 › 阅读按键）：0 是内置行为，1–7 同阅读手势动作。
// Custom reader key actions (Settings › Features › Reading › Reading settings › Reader keys): 0 is the built-in behaviour and
// 1-7 are the reading gesture actions.
static bool reader_key_action(int key) {
    if (!tos_ui_read_active()) return false;
    tos_net_status_t st;
    tos_net_status(&st);
    const int action = st.reader_key[key];
    if (action <= 0) return false;
    // 「不操作」也吞掉这次按键，不落回内置行为。/ "Nothing" consumes the key too instead of falling back.
    if (action == TOS_READ_GESTURE_NONE) return true;
    bool handled = false, home = false;
    present(tos_ui_read_action(action, &handled, &home));
    if (home) to_launcher(NULL);
    return handled || home;
}

// 阅读正文以外三键自定义动作（设置 › 个性化功能 › 阅读 › 阅读设置 › 系统按键）：0 是内置行为，1–7 同阅读手势动作。
// Custom key actions outside the reader (Settings › Features › Reading › Reading settings › System keys): 0 is the built-in
// behaviour and 1-7
// are the reading gesture actions.
static bool system_key_action(int key) {
    if (tos_ui_read_active() || tos_ui_kbd_active() || tos_ui_xfer_active()) return false;
    tos_net_status_t st;
    tos_net_status(&st);
    const int action = st.system_key[key];
    if (action <= 0) return false;
    // 「不操作」也吞掉这次按键，不落回内置行为。/ "Nothing" consumes the key too instead of falling back.
    if (action == TOS_READ_GESTURE_NONE) return true;
    // 桌面和应用的页面上没有阅读工具条和阅读全屏，这两档在这里什么也不做；其余按动作执行。
    // A launcher or app page has no reading toolbar or reader full screen, so those two do nothing here; the rest run
    // their action.
    switch (action) {
    case TOS_READ_GESTURE_PREV:
    case TOS_READ_GESTURE_NEXT: {
        const tos_present_t p = tos_ui_turn(action == TOS_READ_GESTURE_NEXT ? 1 : -1);
        if (p.mode == TOS_REFRESH_NONE) return false;
        present(p);
        return true;
    }
    case TOS_READ_GESTURE_HOME:
        to_launcher(NULL);
        return true;
    case TOS_READ_GESTURE_REFRESH:
        present(tos_ui_redraw(TOS_REFRESH_GC16));
        return true;
    default:
        return false;
    }
}

// The keys below the panel: left is Back, middle is Home (hold 0.5 s for a full refresh), right turns to the next page
// (as the bar's next-page key does, nothing when it cannot; the next page in the reader). The right key used to open
// the recent apps, but the system runs no multitasking and it was mostly pressed by mistake. On the reading page
// (books, comics, pictures) Back closes the toolbar first and from the text returns to the app.
static void on_key(int k) {
    // 应用用 app.onKey 接了左右键（比如 frame 游戏）：先交给它。阅读页、键盘、传文件开着时照旧。/ An app that took the
    // left and right keys with app.onKey (a frame game, say) gets them first; not while the reader, keyboard or
    // transfer is open.
    if (!tos_ui_read_active() && !tos_ui_kbd_active() && !tos_ui_xfer_active() &&
        (k == TOS_KEY_BACK || k == TOS_KEY_RECENT) && tos_js_key(k == TOS_KEY_BACK ? "key1" : "key3")) {
        pump(-1);
        return;
    }
    if (k == TOS_KEY_BACK && tos_ui_xfer_active()) {
        xfer_stop();
        return;
    }
    if (k == TOS_KEY_BACK) {
        if (reader_key_action(0)) return;
        if (system_key_action(0)) return;
        if (tos_ui_read_active()) {
            bool done = false;
            present(tos_ui_read_back(&done));
            if (done) {
                tos_js_event((tos_event_t){.handler = TOS_H_READ_DONE, .index = 0});
                pump(-1);
            }
        } else if (tos_ui_kbd_active()) {
            present(tos_ui_kbd_cancel());
            tos_js_event((tos_event_t){.handler = TOS_H_KBD_CANCEL, .index = 0});
            pump(-1);
        } else {
            tos_js_event((tos_event_t){.handler = TOS_H_BACK, .index = 0});
            pump(-1);
        }
    } else if (k == TOS_KEY_RECENT) {
        if (!reader_key_action(2) && !system_key_action(2)) present(tos_ui_turn(1));
    }
}

#define HOME_HOLD_MS 500

// 关机或重启前画一张提示，墨水屏断电后画面还留着。/ Draw a notice before powering off or restarting; the e-ink keeps
// it after power is gone.
static void system_face(const char* line1, const char* line2) {
    app_touch_pause();
    epd_hl_set_all_white(&s_hl);
    ttf_draw_text_px(s_fb, s_w / 2, s_h / 2 - 60 + ttf_ascender_px(56), 56, line1, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    ttf_draw_text_px(s_fb, s_w / 2, s_h / 2 + 30 + ttf_ascender_px(30), 30, line2, EPD_DRAW_ALIGN_CENTER, 0x77, 0xFF);
    epd_poweron();
    epd_clear();
    guard_draw_result(&s_hl, epd_hl_update_screen_from_white(&s_hl, MODE_GC16, 25));
    rails_keepalive(); // 撤驱动和 VCOM，空闲后断高压 / Release drive and VCOM; rails drop when idle
}

// A board returning NOT_FINISHED has left SD mounted and powered because a worker
// still owns it. Keep a lock face and let the board's safe shallow fallback wait
// for a fresh power press; never restart or unmount over that writer.
static void power_down_busy(void) {
    system_face(T("暂时无法休眠"), T("短按电源键返回桌面"));
    tos_board_light_sleep(false,tos_internal_call);
    tos_bt_resume();
    tos_net_resume();
    launch(&APPS[0],false);
    app_touch_flush();
    app_touch_resume();
}

static void do_system(tos_sys_t what) {
    if (what == TOS_SYS_NONE) return;
    tos_js_stop();
    if (what == TOS_SYS_RESTART) {
        system_face("TreaderOS", T("正在重启…"));
        epd_poweroff();
        esp_restart();
    }
    if (what == TOS_SYS_BOOTLOADER) {
        system_face("TreaderOS", T("正在进入 BOOT 模式…"));
        epd_poweroff();
#if CONFIG_IDF_TARGET_ESP32S31
        REG_WRITE(LP_SYSTEM_REG_SYS_CTRL_REG, REG_READ(LP_SYSTEM_REG_SYS_CTRL_REG) | LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);
#else
        REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
#endif
        esp_restart();
    }
    system_face(T("已关机"), T("长按电源键约 1 秒开机"));
    tos_crash_note_stage("power off");
    tos_bt_suspend();
    if(tos_board_power_off()==ESP_ERR_NOT_FINISHED) { power_down_busy();return; }
    // 关不掉（PMU 没回应）：重启回到桌面。先断屏幕高压，扩展器的输出复位后还保持着。/ Could not power off (no PMU
    // answer): restart into the launcher. Drop the panel rails first; the expander outputs survive the reset.
    epd_poweroff();
    esp_restart();
}

/* ---- 长按电源菜单 / Power menu on a long power press ---- */
// 长按电源键弹出的小菜单：只画屏幕，不碰文件、不切应用；点“取消”或空白处整页重画回当前页。
// The small menu shown on a long power press: it only paints the screen, touches no file and switches no app;
// tapping "Cancel" or empty space redraws the current page in full.
static bool s_ps_menu;

static void lock_and_sleep_timeout(uint32_t timeout_ms);
// 关机睡眠里的「先浅后深」：浅睡十分钟，没人按电源键就自己进深睡。/ The staged shutdown: light sleep for ten minutes
// and go deep on its own when nobody presses the power key.
#define STAGED_SHUTDOWN_MS (10U * 60U * 1000U)

static int ps_top(void) { return s_h * 3 / 10; }
static int ps_row(void) { return s_h / 8; }

static void draw_power_menu(void) {
    epd_hl_set_all_white(&s_hl);
    char buf[64];
    snprintf(buf, sizeof(buf), "%s", T("电源"));
    ttf_draw_text_px(s_fb, s_w / 2, s_h / 6 + ttf_ascender_px(44), 44, buf, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    const char* items[3] = {T("取消"), T("重启"), T("关机")};
    for (int i = 0; i < 3; i++) {
        snprintf(buf, sizeof(buf), i == 0 ? "【%s】" : "%s", items[i]);
        const int cy = ps_top() + i * ps_row();
        ttf_draw_text_px(s_fb, s_w / 2, cy + ttf_ascender_px(40), 40, buf, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    }
    epd_poweron();
    epd_clear();
    guard_draw_result(&s_hl, epd_hl_update_screen_from_white(&s_hl, MODE_GC16, 25));
    rails_keepalive();
}

// 返回 true 表示这一下已经由菜单处理（调用方不再交给页面）。/ True when the menu consumed the tap.
static bool power_menu_tap(int x, int y) {
    if (!s_ps_menu) return false;
    s_ps_menu = false;
    const int row = ps_row();
    int idx = (y - ps_top() + row / 2) / row;
    if (idx < 0 || idx > 2) idx = 0; // 点到空白：默认取消 / Empty space cancels
    if (idx == 1) {
        do_system(TOS_SYS_RESTART);
    } else if (idx == 2) {
        // 关机睡眠选「先浅后深」时，关机改成锁屏浅睡十分钟再深睡；否则彻底断电。/ With the staged shutdown chosen,
        // "power off" locks and light-sleeps for ten minutes before going deep; otherwise the host is cut at once.
        tos_net_status_t st;
        tos_net_status(&st);
        if (st.staged_shutdown) lock_and_sleep_timeout(STAGED_SHUTDOWN_MS);
        else do_system(TOS_SYS_POWER_OFF);
    } else {
        present(tos_ui_redraw(TOS_REFRESH_GC16));
    }
    return true;
}

// 开机画面：logo 和口号（main/assets/splash.png，由 tools/splash/make_splash.mjs 从 Treaderos.png 做出来），像手机
// 开机一样一直留到桌面画好。/ Boot splash: the logo and slogan (main/assets/splash.png, made from Treaderos.png by
// tools/splash/make_splash.mjs), kept like a phone's boot screen until the launcher is drawn.
extern const uint8_t splash_png_start[] asm("_binary_splash_png_start");
extern const uint8_t splash_png_end[] asm("_binary_splash_png_end");

// 深睡标记：深睡断电前在 TF 卡上留一个文件，开机看到它就是深睡唤醒，不画开机画面（只有关机后开机才画）。文件里
// 存的就是锁屏画面（帧缓冲原样），唤醒时读回来当作屏上的现状，不用重新解壁纸、画塔罗（省半秒）；旧固件留下的空
// 标记照旧重画。浅睡不重启，本来就没有开机画面。/ Deep-sleep marker: a file left on the TF card before deep sleep cuts
// the power; a boot that finds it is a deep-sleep wake and skips the splash (only a boot after power-off draws it).
// The file holds the lock face itself (the framebuffer as is), read back on waking as what is on screen instead of
// decoding the wallpaper and drawing the tarot again (half a second saved); an empty marker from older firmware is
// redrawn as before. Light sleep never restarts, so it never had a splash.
#define DEEP_MARK "/sdcard/TreaderOS/.deepsleep"

static size_t fb_bytes(void) { return (size_t)epd_width() * (size_t)epd_height() / 2; }

static void deep_mark_set(bool on) {
    if (!on) {
        remove(DEEP_MARK);
        return;
    }
    mkdir("/sdcard/TreaderOS", 0755);
    FILE* f = fopen(DEEP_MARK, "wb");
    if (!f) return;
    // 写不全就留个空标记：照样算深睡唤醒，只是醒来重画。/ A short write leaves an empty marker: still a deep wake,
    // just redrawn on waking.
    const bool ok = fwrite(s_hl.front_fb, 1, fb_bytes(), f) == fb_bytes();
    fclose(f);
    if (!ok) {
        f = fopen(DEEP_MARK, "wb");
        if (f) fclose(f);
    }
}

static bool deep_mark_seen(void) {
    struct stat st;
    return stat(DEEP_MARK, &st) == 0;
}

// 把存下的锁屏画面读进 dst，读完删掉标记；没有画面（空标记、大小不对、读错）返回 false。/ Read the saved lock face
// into dst and remove the marker; false without a face (empty marker, wrong size, read error).
static bool deep_mark_take_face(uint8_t* dst) {
    bool ok = false;
    FILE* f = fopen(DEEP_MARK, "rb");
    if (f) {
        struct stat st;
        ok = fstat(fileno(f), &st) == 0 && (size_t)st.st_size == fb_bytes() && fread(dst, 1, fb_bytes(), f) == fb_bytes();
        fclose(f);
    }
    remove(DEEP_MARK);
    return ok;
}

// 唤醒桌面：深睡前锁屏刷好以后，在后台把桌面首页画进内存存到卡上；唤醒时屏幕一就绪就先刷出这张，字体、应用、
// 桌面脚本在后面接着起来，起来后只补刷变了的地方（状态栏时间之类）。读完就删，只用一次。
// Wake desktop: after the lock face is up before deep sleep, the launcher home is drawn in memory and saved to the
// card; on waking it is shown as soon as the panel is ready, while fonts, apps and the launcher script start behind
// it, and only what changed (the status bar clock and such) is refreshed once they are up. Removed once read; used
// once.
#define WAKE_FACE "/sdcard/TreaderOS/.wakeface"

static void wake_face_save(void) {
    remove(WAKE_FACE);
    if (!card_ready()) return;
    // 阅读页、键盘开着时整页不画：先关掉（应用已经停了，醒来本来就回桌面）。/ The reader or keyboard being open
    // keeps the page from drawing: close them first (the app has stopped, and waking goes to the launcher anyway).
    if (tos_ui_read_active()) tos_ui_read_close();
    if (tos_ui_kbd_active()) tos_ui_kbd_cancel();
    tos_js_set_start_page("home");
    if (!tos_js_start(&APPS[0])) return;
    tos_commit_t how;
    tos_tree_t* t = tos_js_take(&how);
    if (t) {
        (void)tos_ui_commit(t, TOS_COMMIT_ENTER);   // 只画进内存，不刷屏 / Drawn in memory only, not presented
        FILE* f = fopen(WAKE_FACE, "wb");
        if (f) {
            const bool ok = fwrite(s_hl.front_fb, 1, fb_bytes(), f) == fb_bytes();
            fclose(f);
            if (!ok) remove(WAKE_FACE);
        }
    }
    tos_js_stop();
}

static bool wake_face_take(uint8_t* dst) {
    bool ok = false;
    FILE* f = fopen(WAKE_FACE, "rb");
    if (f) {
        ok = fread(dst, 1, fb_bytes(), f) == fb_bytes();
        fclose(f);
    }
    remove(WAKE_FACE);
    return ok;
}

/* ---- 回桌面先显示存好的首页 / Home shows the saved home first ---- */

// 桌面首页每次从首页启动画好后存一份（游程压缩，大部分是白底，放 PSRAM）；按 Home 回来先把它刷上去、换上现在的
// 状态栏，桌面脚本起来后画的和屏上一样就不再刷。有对话框时不存；压缩后太大（图多）也不存。
// The launcher home is saved each time it is drawn from a home start (run-length packed, mostly white, in PSRAM);
// Home shows it first with the current status bar, and once the launcher script is up nothing is refreshed when its
// picture equals the screen. Not saved with a dialog open, nor when it packs too large (many pictures).
#define HOME_FACE_MAX (256 * 1024)
static uint8_t* s_home_face;
static size_t s_home_face_len;
// 铺了桌面背景的首页和背景按位异或后再压：只剩图标、文字那些点，和白底的页面一样小。/ A home page over the desktop
// background is XORed with the background before packing: only the icons and text remain, as small as a white page.
static bool s_home_face_xor;
static int s_home_face_gen;

// 游程：每段两个字节，长度（1–255）和值；dst 为空时只算长度。/ Runs of two bytes each, length (1–255) and value;
// with dst NULL only the length is counted.
static size_t rle_pack(const uint8_t* src, const uint8_t* base, size_t n, uint8_t* dst) {
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t v = base ? (uint8_t)(src[i] ^ base[i]) : src[i];
        size_t run = 1;
        while (i + run < n && run < 255 && (base ? (uint8_t)(src[i + run] ^ base[i + run]) : src[i + run]) == v) run++;
        if (dst) {
            dst[o] = (uint8_t)run;
            dst[o + 1] = v;
        }
        o += 2;
        i += run;
    }
    return o;
}

// on_bg 为真时 dst 里已经是背景，解出来的和它按位异或。/ With on_bg, dst already holds the background and the unpacked
// bytes are XORed onto it.
static bool rle_unpack(const uint8_t* src, size_t len, bool on_bg, uint8_t* dst, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i + 1 < len; i += 2) {
        if (o + src[i] > n) return false;
        if (on_bg) {
            if (src[i + 1])
                for (size_t k = 0; k < src[i]; k++) dst[o + k] ^= src[i + 1];
        } else {
            memset(dst + o, src[i + 1], src[i]);
        }
        o += src[i];
    }
    return o == n;
}

static void home_face_drop(void) {
    heap_caps_free(s_home_face);
    s_home_face = NULL;
    s_home_face_len = 0;
}

static void home_face_save(void) {
    if (tos_ui_has_dialog()) return;
    int gen = 0;
    const uint8_t* base = tos_ui_desktop_shown() ? tos_ui_desktop_fb(&gen) : NULL;
    const size_t len = rle_pack(s_hl.back_fb, base, fb_bytes(), NULL);
    home_face_drop();
    if (len > HOME_FACE_MAX) {
        ESP_LOGI(TAG, "home face not kept: %u KB packed", (unsigned)(len / 1024));
        return;
    }
    s_home_face = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_home_face) return;
    s_home_face_len = rle_pack(s_hl.back_fb, base, fb_bytes(), s_home_face);
    s_home_face_xor = base != NULL;
    s_home_face_gen = gen;
    ESP_LOGI(TAG, "home face kept: %u KB", (unsigned)(len / 1024));
}

static void home_face_show(void) {
    if (!s_home_face) return;
    // 按背景压的：背景跟着桌面的原生区已经放掉了，先从卡上读回来铺好再异或上去；背景换过了这份就不能用。
    // Packed against the background: that went with the launcher's native area, so read it back from the card first
    // and XOR onto it; a background changed since makes this one unusable.
    if (s_home_face_xor) {
        int gen = 0;
        tos_ui_desktop_fb(&gen);
        if (gen != s_home_face_gen || !tos_ui_desktop_load_into(s_hl.front_fb)) {
            home_face_drop();
            return;
        }
    }
    if (!rle_unpack(s_home_face, s_home_face_len, s_home_face_xor, s_hl.front_fb, fb_bytes())) {
        home_face_drop();
        return;
    }
    const tos_status_t st = read_status();
    tos_ui_paint_status(&st);
    s_home_compare = true;
    // 屏上已经是它（在首页按 Home）就不刷。/ Already on screen (Home on the home page): no refresh.
    if (!memcmp(s_hl.front_fb, s_hl.back_fb, fb_bytes())) return;
    present((tos_present_t){.mode = TOS_REFRESH_GL16, .area = {0, 0, s_w, s_h}});
}

// os.sound.play 的音（成对的频率、毫秒）转成板级的音符。/ Turn os.sound.play's notes (frequency and ms pairs) into
// board notes.
static bool js_sound_play(const uint16_t* hz_ms, int count) {
    tos_note_t notes[64];
    if (count > 64) count = 64;
    for (int i = 0; i < count; i++) notes[i] = (tos_note_t){.hz = hz_ms[2 * i], .ms = hz_ms[2 * i + 1]};
    return tos_board_sound_play(notes, count) == ESP_OK;
}

// 触摸音：手指一按下就“嗒”一声，全局（应用里也响）。应用正在放声音时不打断它。/ Touch click: a tick as soon as a
// finger lands, everywhere (inside apps too). An app's sound that is playing is not cut off.
static void touch_click(bool on) {
    if (!on || !tos_board_sound_ready() || tos_board_sound_busy()) return;
    const tos_note_t click = {.hz = 4000, .ms = 8};
    (void)tos_board_sound_play(&click, 1);
}

static void boot_splash(void) {
    epd_hl_set_all_white(&s_hl);
    if (!tos_ui_draw_picture_mem(splash_png_start, (size_t)(splash_png_end - splash_png_start))) {
        ESP_LOGW(TAG, "boot splash cannot be decoded");
        return;
    }
    guard_draw_result(&s_hl, epd_hl_update_screen_from_white(&s_hl, MODE_GC16, 25));
    rails_keepalive(); // 撤驱动和 VCOM，空闲后断高压 / Release drive and VCOM; rails drop when idle
}

// 锁屏画面：设置里选了壁纸就铺满整屏画它，没选或解不开显示 TreaderOS；深睡时下面加一行“短按电源键开机”。
// The lock face: the wallpaper picked in Settings fills the screen, else TreaderOS; deep sleep adds a "短按电源键开机"
// line.
// 锁屏上的文字照 Treader 的锁屏：底下偏暗就白字黑边，否则黑字白边，先在八个方向画描边再画字，粗体。
// Lock text as on Treader's lock screen: white with a black outline over a darkish area, else black with a white
// outline; the outline in eight directions first, then the bold text.
static void lock_text(int x, int y_top, int px, const char* text) {
    const int w = ttf_text_width_px(px, text);
    const int lum = tos_ui_wallpaper_lum(x - w / 2, y_top, x + w / 2, y_top + px);
    const bool dark = lum >= 0 && lum < 128;
    const uint8_t ink = dark ? 0xFF : 0x00, halo = dark ? 0x00 : 0xFF;
    ttf_set_weight(ttf_base_weight() >= 600 ? 800 : 750);
    const int base = y_top + ttf_ascender_px(px), r = px >= 36 ? 3 : 2;
    if (lum >= 0)
        for (int dy = -r; dy <= r; dy += r)
            for (int dx = -r; dx <= r; dx += r)
                if (dx || dy) ttf_draw_text_px(s_fb, x + dx, base + dy, px, text, EPD_DRAW_ALIGN_CENTER, halo, halo);
    ttf_draw_text_px(s_fb, x, base, px, text, EPD_DRAW_ALIGN_CENTER, ink, halo);
    ttf_set_weight(ttf_base_weight());
}

static void draw_lock_face(bool deep) {
    epd_hl_set_all_white(&s_hl);
    tos_net_status_t st;
    tos_net_status(&st);
    const int style = st.lock_style >= 0 && st.lock_style <= 5 ? st.lock_style : 1;
    if (style == 4) return; // 关闭锁屏：只清屏 / Lock off: blank only
    if (style == 5) {
        // 极简时钟：大号时间 + 日期。/ Minimal clock: a big time and a date.
        const time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char hm[8], dt[40];
        snprintf(hm, sizeof(hm), "%02d:%02d", tm.tm_hour, tm.tm_min);
        snprintf(dt, sizeof(dt), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
        ttf_set_weight(ttf_base_weight() >= 600 ? 800 : 750);
        ttf_draw_text_px(s_fb, s_w / 2, s_h / 2 - 120, 92, hm, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
        ttf_draw_text_px(s_fb, s_w / 2, s_h / 2 + 20, 28, dt, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
        ttf_set_weight(ttf_base_weight());
        if (deep) lock_text(s_w / 2, s_h - 96, 30, T("深睡中 · 短按电源键开机"));
        return;
    }
    char wp[260] = "";
    if (st.wallpaper[0]) snprintf(wp, sizeof(wp), "/sdcard/pictures/%s", st.wallpaper);
    const bool pic = tos_ui_draw_wallpaper(wp);
    // 今日塔罗（照 Treader）：开着就画在底部提示上面，有没有壁纸都画；没壁纸时名字挪到上面让出位置。
    // Daily tarot (after Treader): when on, drawn above the bottom hint with or without a wallpaper; without one the
    // name moves up to make room.
    const bool tarot = st.tarot && tos_ui_tarot_today();
    if (tarot) tos_ui_draw_tarot(s_h - 140);
    if (!pic) {
        const int px = 56;
        lock_text(s_w / 2, tarot ? s_h / 4 - 60 : s_h / 2 - 60, px, "TreaderOS");
    }
    if (deep) {
        const int px = 30, y = pic || tarot ? s_h - 96 : s_h / 2 + 40;
        lock_text(s_w / 2, y, px, T("深睡中 · 短按电源键开机"));
    }
}

/* ---- 锁屏密码键盘 / Lock-screen PIN pad ---- */

static void pinpad_geo(int* x0, int* y0, int* bw, int* bh, int* gap) {
    *bw = s_w / 6;
    *bh = s_h / 10;
    *gap = s_w / 40;
    *x0 = (s_w - (3 * *bw + 2 * *gap)) / 2;
    *y0 = s_h / 4;
}

static int pinpad_hit(int x, int y) {
    int x0, y0, bw, bh, gap;
    pinpad_geo(&x0, &y0, &bw, &bh, &gap);
    for (int i = 0; i < 12; i++) {
        const int cx = x0 + (i % 3) * (bw + gap), cy = y0 + (i / 3) * (bh + gap);
        if (x >= cx && x < cx + bw && y >= cy && y < cy + bh) return i;
    }
    return -1;
}

static void pinpad_draw(const char* msg, const char* entered) {
    epd_hl_set_all_white(&s_hl);
    const int tx = s_w / 2, tpx = s_h / 15;
    ttf_draw_text_px(s_fb, tx, s_h / 16 + ttf_ascender_px(tpx), tpx, T("锁屏密码"), EPD_DRAW_ALIGN_CENTER, 0x00,
                     0xFF);
    ttf_draw_text_px(s_fb, tx, s_h / 16 + tpx + 18, s_h / 30, msg, EPD_DRAW_ALIGN_CENTER, 0x55, 0xFF);
    char dots[16] = "";
    const int n = (int)strlen(entered);
    for (int i = 0; i < n; i++) strcat(dots, "● ");
    ttf_draw_text_px(s_fb, tx, s_h / 10 + tpx, s_h / 16, dots, EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    int x0, y0, bw, bh, gap;
    pinpad_geo(&x0, &y0, &bw, &bh, &gap);
    const int px = s_h / 22;
    for (int i = 0; i < 12; i++) {
        const int cx = x0 + (i % 3) * (bw + gap), cy = y0 + (i / 3) * (bh + gap);
        const EpdRect r = {cx, cy, bw, bh};
        epd_draw_rect(r, 0x00, s_fb);
        char label[8] = "";
        if (i < 9) {
            label[0] = (char)('1' + i);
            label[1] = 0;
        } else if (i == 9) {
            strcpy(label, T("退格"));
        } else if (i == 10) {
            label[0] = '0';
            label[1] = 0;
        } else {
            strcpy(label, T("确定"));
        }
        ttf_draw_text_px(s_fb, cx + bw / 2, cy + (bh - px) / 2 + ttf_ascender_px(px), px, label,
                         EPD_DRAW_ALIGN_CENTER, 0x00, 0xFF);
    }
}

// 输入 4 位数字解锁；对了返回 true。在浅睡醒来和开机（深睡/关机）后调用。
// / Ask for the 4-digit PIN; true once it matches. Called after a light-sleep wake and at boot.
static bool pin_prompt(void) {
    char buf[6] = "";
    int n = 0;
    const char* msg = T("请输入 4 位数字密码");
    for (;;) {
        pinpad_draw(msg, buf);
        tos_present_t p = {0};
        p.mode = TOS_REFRESH_GC16;
        p.area = (EpdRect){0, 0, s_w, s_h};
        present(p);
        bool down = false;
        int hit = -1;
        for (;;) {
            tos_touch_t t = {0};
            int64_t t_ms = 0;
            if (app_touch_read(&t, &t_ms) == ESP_OK) {
                if (t.touched && !down) {
                    down = true;
                } else if (!t.touched && down) {
                    down = false;
                    uint16_t ux = t.x, uy = t.y;
                    if (tos_board_key_hit(t.x, t.y) < 0) map_touch_landscape(&ux, &uy);
                    hit = pinpad_hit(ux, uy);
                    if (hit >= 0) break;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (hit < 9) {
            if (n < 4) {
                buf[n++] = (char)('1' + hit);
                buf[n] = 0;
            }
        } else if (hit == 10) {
            if (n < 4) {
                buf[n++] = '0';
                buf[n] = 0;
            }
        } else if (hit == 9) {
            if (n > 0) buf[--n] = 0;
            continue;
        }
        if (n == 4) {
            if (tos_lock_pin_verify(buf)) return true;
            n = 0;
            buf[0] = 0;
            msg = T("密码不对，请重试");
        }
    }
}

// 深睡（照 Treader）：画好锁屏画面，主机断电；短按电源键开机，重新启动。PMU 没回应就退回浅睡。/ Deep sleep (after
// Treader): draw the lock face and cut the host; a short press boots, restarting. Without a PMU answer, fall back to
// light sleep.
static void deep_sleep(void) {
    ESP_LOGI(TAG, "deep sleep");
    xfer_stop();
    app_touch_pause();
    tos_js_stop();
    tos_crash_note_stage("deep lock face");
    draw_lock_face(true);
    if (card_ready()) deep_mark_set(true);
    epd_poweron();
    epd_clear();
    guard_draw_result(&s_hl, epd_hl_update_screen_from_white(&s_hl, MODE_GC16, 25));
    rails_keepalive(); // 撤驱动和 VCOM，空闲后断高压 / Release drive and VCOM; rails drop when idle
    // 锁屏已经在屏上：这时候画好唤醒用的桌面，看不出多花的时间。/ The lock face is up: draw the wake desktop now,
    // where the extra time goes unseen.
    tos_crash_note_stage("save wake face");
    wake_face_save();
    tos_crash_note_stage("deep sleep");
    tos_bt_suspend();
    // 深睡前主动断 Wi-Fi：唤醒后常开逻辑自己重连。/ Drop Wi-Fi before deep sleep; the always-on path reconnects on wake.
    tos_net_suspend(3000);
    tos_net_radio_off(3000);
    const esp_err_t result=tos_board_deep_sleep();
    if(result==ESP_ERR_NOT_FINISHED) {
        deep_mark_set(false);remove(WAKE_FACE); // explicit untouched/mounted contract
        power_down_busy();return;
    }
    // Other errors may follow SD unmount. Restart without touching that volume;
    // startup rejects the stale marker after a software reset and removes it.
    ESP_LOGW(TAG, "deep sleep failed, restarting");
    epd_poweroff();
    esp_restart();
}

// timeout_ms 非 0 时是「先浅后深」：浅睡到点后直接进深睡。/ A non-zero timeout_ms is the staged shutdown: after the
// light sleep comes due it goes straight to deep sleep.
static void lock_and_sleep_timeout(uint32_t timeout_ms) {
    ESP_LOGI(TAG, "lock");
    // 锁屏会关 Wi-Fi，传文件先停掉。/ Locking turns Wi-Fi off, so stop a transfer first.
    xfer_stop();
    app_touch_pause();
    tos_crash_note_stage("light lock face");
    draw_lock_face(false);
    epd_poweron();
    epd_clear();
    guard_draw_result(&s_hl, epd_hl_update_screen_from_white(&s_hl, MODE_GC16, 25));
    rails_keepalive(); // 撤驱动和 VCOM，空闲后断高压 / Release drive and VCOM; rails drop when idle
    {
        tos_net_status_t ns;
        tos_net_status(&ns);
        tos_crash_note_stage("light sleep");
        // 蓝牙睡前停、醒后按设置恢复。/ Bluetooth stops before sleeping and comes back per Settings on waking.
        tos_bt_suspend();
        // Wi-Fi 睡前断开省电；醒来放开准入，常开时网络任务重连。/ Wi-Fi drops for the sleep; on waking admission reopens
        // and the always-on path reconnects.
        tos_net_suspend(3000);
        tos_net_radio_off(3000);
        // 没睡成（睡前准备失败、醒着等的按键）不算一次浅睡醒来。/ A sleep that never happened (preparation failed,
        // the key was awaited awake) is not counted as a light-sleep wake.
        const tos_board_wake_t how = timeout_ms ? tos_board_light_sleep_for(ns.pickup_wake, tos_internal_call, timeout_ms)
                                                : tos_board_light_sleep(ns.pickup_wake, tos_internal_call);
        if (how == TOS_WAKE_TIMEOUT) {
            // 没人看着的时候到点：锁屏画面重画一次进深睡，屏幕内容不丢。/ It came due with nobody watching: draw the
            // lock face again and go deep; the screen keeps the same picture.
            tos_net_resume();
            tos_bt_resume();
            tos_crash_note_stage(NULL);
            deep_sleep();
            return;
        }
        if (how != TOS_WAKE_NONE) tos_crash_note_wake();
        if (how == TOS_WAKE_KEY && ns.wake_presses == 2) {
            // 双击解锁：第一次按电源键只亮屏，再按一次才回到原页。/ Double-press unlock: the first power press only
            // wakes the screen; a second press returns to the page.
            const tos_board_wake_t again = tos_board_light_sleep(false, tos_internal_call);
            if (again != TOS_WAKE_NONE) tos_crash_note_wake();
        }
        tos_net_resume();
        tos_bt_resume();
    }
    tos_crash_note_stage("wake redraw");
    const int64_t woke = esp_timer_get_time();
    // 浅睡不重启，屏幕驱动还记得屏上是锁屏画面：不先清屏，直接全像素 GC16 刷回原来的页面，醒来没有白屏。
    // Light sleep does not restart and the driver still knows the screen shows the lock face: no clear first, a
    // full-pixel GC16 goes straight back to the page, with no white screen on waking.
    epd_poweron();
    if (tos_lock_pin_enabled()) {
        app_touch_resume();
        pin_prompt();
        app_touch_flush();
    }
    {
        const tos_status_t st = read_status();
        tos_ui_set_status(&st);
    }
    present(tos_ui_redraw(TOS_REFRESH_GC16));
    ESP_LOGI(TAG, "time wake redraw: %lld ms after waking", (long long)((esp_timer_get_time() - woke) / 1000));
    app_touch_flush();
    app_touch_resume();
    tos_crash_note_stage(NULL);
}

static void lock_and_sleep(void) { lock_and_sleep_timeout(0); }

// 锁屏照设置（照 Treader 三选一）：浅睡（短按回到当前页）、深睡（断电，短按开机）、关机（断电，长按约 1 秒开机）。
// Locking per Settings (Treader's three choices): light sleep (a short press resumes), deep sleep (power cut, a short
// press boots) or power off (power cut, a hold of about 1 s boots).
static void lock_or_off(int mode) {
    if (mode == 1) {
        xfer_stop();
        do_system(TOS_SYS_POWER_OFF);
        return;
    }
    if (mode == 2) {
        deep_sleep();
        return;
    }
    lock_and_sleep();
}

// 开机和唤醒各步的耗时（看唤醒慢在哪）。/ Timing of boot and wake steps (to see where waking is slow).
static void mark(const char* what) { ESP_LOGI(TAG, "time %s: %lld ms", what, (long long)(esp_timer_get_time() / 1000)); }

// 标记当前 OTA 分区有效。读 otadata 要 mmap flash，映射前会冻结缓存，PSRAM 栈上的桌面任务做不了这件事，
// 所以只在内部内存栈的帮手上跑。/ Marking the running OTA slot valid maps otadata, whose mapping freezes the
// flash cache; the launcher task lives on a PSRAM stack and cannot do that, so this runs on the internal helper.
static void ota_mark_valid_call(void* unused) {
    (void)unused;
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err != ESP_OK) ESP_LOGW(TAG, "ota mark valid: %s", esp_err_to_name(err));
}

static void ui_run(void) {
    // 板子带起来以后屏幕高压轨已经打开。/ The panel rails are on once the board is up.
    tos_board_hw_t hw;
    tos_board_set_internal_call(tos_internal_call);
    if (tos_board_init(&hw) != ESP_OK) return;
    tos_bt_set_internal_call(tos_internal_call);
    tos_bt_init();
    tos_bt_set_storage(&BT_STORE);

    s_hl = hw.hl;
    s_fb = hw.framebuffer;
    s_w = epd_rotated_display_width();
    s_h = epd_rotated_display_height();
    // 远程监看出图要的直读布局：只有倒置竖屏时帧缓冲才能按 nibble 直接读（与 tos_ui 的 fb_nibble 同一判据）。
    // The direct layout the remote monitor needs: only inverted portrait lets the nibble framebuffer be read straight
    // (the same test tos_ui's fb_nibble uses).
    const bool fb_direct = epd_get_rotation() == EPD_ROT_INVERTED_PORTRAIT && epd_height() == s_w && epd_width() == s_h;

    // 深睡唤醒：不清屏，锁屏壁纸一直留着（墨水屏断电也保持），桌面准备好了再清屏画桌面，中间没有长白屏；关机后开机
    // 照旧清屏、显示开机画面。/ Waking from deep sleep: no clear, so the lock wallpaper stays up (e-paper keeps it
    // unpowered) until the launcher is ready, then clear and draw it, with no long white screen; a boot after power-off
    // clears and shows the splash as before.
    const bool mounted=card_ready();
    const bool deep_wake=tos_startup_deep_wake(mounted && deep_mark_seen(),esp_reset_reason());
    if(mounted && !deep_wake) { deep_mark_set(false);remove(WAKE_FACE); }
    if (!deep_wake) epd_clear();
    epd_hl_set_all_white(&s_hl);
    mark("display up");
    // 深睡唤醒：屏上的锁屏读回来当现状，存下的桌面马上刷上去。/ Deep wake: read back the lock face as what is on
    // screen and show the saved desktop right away.
    bool lock_face_known = false;
    if (deep_wake) {
        // 屏上现状（锁屏）进 back，要刷上去的桌面进 front。/ What is on screen (the lock face) goes into back, the
        // desktop to show into front.
        lock_face_known = deep_mark_take_face(s_hl.back_fb);
        if (lock_face_known && wake_face_take(s_hl.front_fb)) {
            guard_draw_result(&s_hl, update_display_full(&s_hl));
            s_wake_shown = true;
            mark("wake desktop shown");
        } else {
            remove(WAKE_FACE);
        }
    }
    // 正文字重照 Treader 标准档（500，粗体 750）：400 的细字在墨水屏上偏淡。/ Body weight as Treader's standard level
    // (500, bold 750): 400 looks faint on e-ink.
    ttf_set_base_weight(500);
    ttf_font_init();
    tos_ui_init(s_fb, s_w, s_h);
    tos_transfer_set_screen(s_w, s_h);
    if (deep_wake) ESP_LOGI(TAG, "woke from deep sleep, keeping the lock face");
    else boot_splash();
    // 联网服务先起来（只建队列和任务，不连网），状态栏要读它的状态。/ Start the network service first (queues and
    // the task only, no connection); the status bar reads its state.
    if (tos_net_start(on_net) != ESP_OK) ESP_LOGE(TAG, "network service did not start");
#if CONFIG_IDF_TARGET_ESP32S31
    tos_net_set_memory_yield(bt_yield_for_wifi, bt_restore_after_wifi);
#endif
    tos_mem_internal_log("boot");
    // 有蓝牙的板子：趁还没联网、内存是整的，先把蓝牙要的内部内存拿到（不管设置开没开），之后随时开关都不看碎片的运气。
    // 这份内存由收小的 Wi-Fi 固定缓冲腾出来（boards/read-pico/sdkconfig.defaults）。/ Boards with Bluetooth: take its
    // internal memory now, before networking, while memory is whole (whether or not Settings has it on), so switching it on
    // and off any time never depends on fragmentation. The room comes from the smaller fixed Wi-Fi buffers
    // (boards/read-pico/sdkconfig.defaults).
    tos_bt_prepare();
    tos_js_set_frontlight(frontlight_get,frontlight_set);
    tos_js_set_device(TOS_BOARD_NAME,TOS_BOARD_RELEASED!=0);
    {
        tos_net_status_t ns;
        tos_net_status(&ns);
        const tos_frontlight_t state={ns.frontlight_enabled,ns.frontlight_brightness,ns.frontlight_warmth};
        tos_frontlight_t available;
        if (tos_board_frontlight_get(&available) && tos_board_frontlight_set(&state) != ESP_OK)
            ESP_LOGW(TAG,"frontlight restore failed");
    }
    // 时区跟着联网服务读的设置生效了；系统时间还没设（刚上电）就从板上断电也走的时钟读回（照 Treader）。/ The zone took
    // effect with the settings the network service read; with no system time yet (just powered on), read it back from
    // the board clock that keeps running without power (after Treader).
    if (!tos_time_valid()) {
        int64_t rtc = 0;
        if (tos_board_rtc_get(&rtc) && rtc > 1735689600) {
            struct timeval tv = {.tv_sec = (time_t)rtc};
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "time restored from the board clock");
        }
    }
    // 换上卡上的完整字体（要等 NVS 初始化好、卡挂上），在划应用区之前，字体表的内存算在系统那份里。
    // Switch to the full card font (needs NVS initialized and the card mounted), before carving the app area so the
    // font tables count against the system share.
    if (card_ready()) tos_fonts_open_card();
    mark("card font");
    // 上次是崩溃、看门狗或电压不足重启的，记到卡上 TreaderOS/crash.log。/ A crash, watchdog or brownout last time is
    // recorded in TreaderOS/crash.log on the card.
    tos_crash_report(card_ready());
    {
        // 设置里存的系统字号。/ The system font size saved in settings.
        tos_net_status_t ns;
        tos_net_status(&ns);
        if (ns.scale >= 100 && ns.scale <= 200) tos_ui_set_scale(ns.scale);
        // 设置里存的文字深浅（照 Treader）。/ The text darkness saved in settings (as Treader).
        tos_ui_set_text_depth(ns.text_depth);
        // 设置里的书内图片开关。/ The in-book images switch from settings.
        tos_ui_set_book_images(ns.book_images);
        // 设置里的正文字号。/ The body text size saved in settings.
        tos_ui_set_body_size(ns.text_size);
        // 设置里的文字平滑。/ The text smoothing saved in settings.
        ttf_set_smooth(ns.smooth);
        // 设置里的阅读手势。/ The reading gestures saved in settings.
        tos_ui_read_set_gestures(ns.reader_gesture);
        // 设置里的自动全刷间隔和电源键翻页。/ The auto full-refresh interval and power-key page turn from settings.
        tos_ui_read_set_full_pages(ns.reader_full_pages);
        tos_ui_read_set_power_turn(ns.reader_power_turn);
        tos_ui_read_set_keys(ns.reader_key);
        tos_js_set_info(esp_app_get_description()->version, ttf_font_display_name());
    }
    {
        const tos_status_t st = read_status();
        tos_ui_set_status(&st);
    }
    // 应用区：开机就划出来，之后每个应用都用它，不会因为碎片打不开。大小按 PSRAM 总量定（tos_mem.h，8 MB 的板子
    // 3 MB），不再是“当时最大的块减 1.5 MB”，别处省下的内存留在公共区给看图、解码；划的时候仍给系统留够
    // tos_mem_system_reserve()，且不超过 PSRAM 容量减 3.5 MB。/ App area: carved at boot and used by every app from
    // then on, so fragmentation never blocks a launch. Its size follows the PSRAM size (tos_mem.h; 3 MB on 8 MB boards)
    // rather than "the largest block then, minus 1.5 MB", so memory saved elsewhere stays common for pictures and
    // decoding; carving still leaves tos_mem_system_reserve() to the system and stays under the PSRAM size minus 3.5 MB.
    {
        const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        const size_t psram = esp_psram_get_size();
        const size_t cap = psram > 3584 * 1024 ? psram - 3584 * 1024 : 0;
        const size_t reserve = tos_mem_system_reserve();
        size_t area = largest > reserve ? largest - reserve : 0;
        if (area > cap) area = cap;
        if (area > tos_mem_app_area()) area = tos_mem_app_area();
        area &= ~(size_t)0xFFF;
        const bool ok = area >= 1024 * 1024 && tos_js_reserve_area(area);
        ESP_LOGI(TAG, "app area %s: %u KB (PSRAM largest block was %u KB)", ok ? "reserved" : "NOT reserved",
                 (unsigned)(area / 1024), (unsigned)(largest / 1024));
    }
    // 刷屏期间由采样任务替主循环读触摸，点的下一下不丢。/ While presenting, the sampling task reads touch for the loop
    // so the next tap is not lost.
    if (hw.touch_ready) app_touch_start();
    // 拼音词库放进应用区里 JS 堆后面那段，跟着应用一起管。/ The pinyin lexicon goes into the app area after the JS
    // heap and is managed with the app.
    pinyin_ime_set_allocator(tos_js_native_calloc, tos_js_native_free);
    // 整张解的大图（渐进式 JPEG 等）公共 PSRAM 不够时，借应用区里空着的那段，解完就还。/ Whole-image decodes
    // (progressive JPEG and the like) borrow the app area's idle part when common PSRAM runs short, and give it back.
    book_image_set_borrow(tos_js_native_calloc, tos_js_native_free, tos_js_native_free_bytes);
    // 桌面背景（0.0.37 起）只在桌面运行时用，放进桌面的原生区，不占公共 PSRAM。/ The desktop background (firmware 0.0.37+) is
    // only used while the launcher runs, so it lives in the launcher's native area, not common PSRAM.
    tos_ui_set_desktop_alloc(tos_js_native_calloc, tos_js_native_free);
    // 应用的 os.sound 经板级接口发声。/ Apps' os.sound goes through the board interface.
    tos_js_set_sound(tos_board_sound_ready, js_sound_play, tos_board_sound_stop, tos_board_sound_set_volume);
    {
        tos_net_status_t ns;
        tos_net_status(&ns);
        tos_board_sound_set_volume(ns.volume);
    }
#ifdef TOS_LAUNCHER_BC
    APPS[0].bc = launcher_bc_start;
    APPS[0].bc_len = (size_t)(launcher_bc_end - launcher_bc_start);
#endif
    tos_js_set_catalog(APPS, sizeof(APPS) / sizeof(APPS[0]));
    tos_js_set_data_root("/sdcard/Apps");
    tos_pkg_set_root("/sdcard/Apps");
    tos_pkg_set_card_check(card_ready);
    mark("before apps");
    tos_js_refresh_apps();
    mark("apps listed");
    if (deep_wake) {
        // 屏上还是深睡前的锁屏画面：在内存里照样画一遍，当作屏上的现状交给屏幕驱动，桌面直接从它全像素刷过去，
        // 不用先清屏（省一秒、少闪一次，和浅睡醒来一样）。/ The screen still shows the lock face from before deep
        // sleep: draw it again in memory and hand it to the driver as what is on screen, so the launcher refreshes
        // straight over it pixel by pixel without a clear first (a second saved, one flash fewer, as on a light wake).
        if (s_wake_shown || lock_face_known) {
            // 屏上的现状已经在 back 里（存下的桌面或锁屏）。/ What is on screen is already in back (the saved
            // desktop or the lock face).
        } else {
            draw_lock_face(true);
            memcpy(s_hl.back_fb, s_hl.front_fb, fb_bytes());
        }
    }
    if (tos_lock_pin_enabled()) {
        pin_prompt();
        app_touch_flush();
    }
    {
        // 桌面背景（0.0.37 起）：缓存不在就现在补做，再交给界面；桌面首页画的时候才读进内存。/ Desktop background
        // (firmware 0.0.37+): build a missing cache now and hand it to the UI; it is read into memory when the launcher home
        // is drawn.
        tos_net_status_t ns;
        tos_net_status(&ns);
        char dp[260] = "";
        if (ns.desktop[0] && card_ready()) {
            snprintf(dp, sizeof(dp), "/sdcard/pictures/%s", ns.desktop);
            tos_ui_desktop_build(dp);
        }
        tos_ui_set_desktop(dp, ns.desktop_fade);
    }
    launch(&APPS[0], true);
    mark("launcher shown");
    tos_mem_internal_log("launcher shown");
    {
        // 首次成功启动到桌面，标记当前 OTA 分区有效并取消回滚。这里必须走内部内存栈的帮手：
        // 直接调用会 mmap otadata 并冻结 flash 缓存，而本任务的栈在 PSRAM 上，IDF 会断言失败。
        // 首次 boot to the launcher marks the running OTA slot valid and cancels the rollback. It has to go
        // through the internal-stack helper: called inline it maps otadata and freezes the flash cache, while
        // this task's stack is in PSRAM, and IDF asserts on exactly that.
        tos_internal_call(ota_mark_valid_call, NULL);
    }
    {
        // 设置里开着蓝牙就起来（桌面先出来，不拖慢开机画面）。/ Bring Bluetooth up when Settings has it on (after the
        // launcher shows, so boot is not slowed).
        tos_net_status_t ns;
        tos_net_status(&ns);
        if (ns.bluetooth) {
            const esp_err_t bt = tos_bt_boot(true);
            ESP_LOGI(TAG, "bluetooth: %s", esp_err_to_name(bt));
            mark("bluetooth");
        }
    }
    {
        // 壁纸缓存不在（刚升级、换了卡、在电脑上换了图）就现在补做，锁屏时只画不解码。/ Build a missing wallpaper
        // cache now (just upgraded, card swapped, picture replaced on a computer); locking only draws.
        tos_net_status_t ns;
        tos_net_status(&ns);
        if (ns.wallpaper[0] && card_ready()) {
            char wp[260];
            snprintf(wp, sizeof(wp), "/sdcard/pictures/%s", ns.wallpaper);
            tos_ui_wallpaper_build(wp);
        }
    }

    if (!hw.touch_ready) ESP_LOGE(TAG, "no touch controller");

    bool down = false, on_key_strip = false, key_held = false, scroll_drag = false;
    int key_down = -1;
    int64_t key_down_ms = 0;
    int x0 = 0, y0 = 0, lx = 0, ly = 0;
    int64_t last_status_ms = esp_timer_get_time() / 1000;
    int64_t last_key_poll_ms = 0, ignore_key_until = esp_timer_get_time() / 1000 + KEY_IGNORE_MS;
    // 自动锁屏（照 Treader）：最后一次碰屏幕或按键以后过了设置的分钟数就锁；传文件、应用在等联网或后台文件操作时
    // 不算空闲。/ Auto-lock (after Treader): lock once the set minutes pass since the last touch or key; an open
    // transfer, an app waiting on the network or a background file job do not count as idle.
    int64_t last_input_ms = esp_timer_get_time() / 1000, last_power_cfg_ms = 0;
    tos_net_status_t power = {.lock_idle = 2};
    int64_t loop_prev_ms = esp_timer_get_time() / 1000;
    for (;;) {
        const int64_t now = esp_timer_get_time() / 1000;
        // 主循环一轮超过 1 秒记一笔（这期间点的可能被丢掉）。/ A loop round over a second is logged (taps made then
        // may be dropped).
        if (now - loop_prev_ms > 1000) ESP_LOGI(TAG, "main loop busy %lld ms", (long long)(now - loop_prev_ms));
        loop_prev_ms = now;
        rails_idle_check(now);
        // 远程监看：记下帧缓冲，按开关和联网状态起停服务。/ Remote monitor: record the framebuffer and start or stop
        // the service from the switch and network readiness.
        tos_monitor_tick(s_fb, s_w, s_h, fb_direct);
        if (now - last_power_cfg_ms >= 1000) {
            last_power_cfg_ms = now;
            tos_net_status(&power);
        }
        if (down || tos_ui_xfer_active() || tos_js_busy()) last_input_ms = now;
        if (!s_ps_menu && power.lock_idle > 0 && now - last_input_ms >= (int64_t)power.lock_idle * 60000) {
            ESP_LOGI(TAG, "auto-lock after %d min idle", power.lock_idle);
            lock_or_off(power.lock_mode);
            down = false;
            last_input_ms = esp_timer_get_time() / 1000;
            ignore_key_until = last_input_ms + KEY_IGNORE_MS;
            continue;
        }

        tos_touch_t t = {0};
        int64_t t_ms = 0;
        if (hw.touch_ready && app_touch_read(&t, &t_ms) == ESP_OK) {
            if (s_ps_menu) {
                uint16_t ux = t.x, uy = t.y;
                if (tos_board_key_hit(t.x, t.y) < 0) map_touch_landscape(&ux, &uy);
                if (t.touched && !down) {
                    down = true;
                    x0 = lx = ux;
                    y0 = ly = uy;
                } else if (t.touched) {
                    lx = ux;
                    ly = uy;
                } else if (down) {
                    down = false;
                    power_menu_tap(lx, ly);
                }
            } else if (t.touched && !down) {
                down = true;
                scroll_drag = false;
                touch_click(power.touch_sound);
                const int k = tos_board_key_hit(t.x, t.y);
                on_key_strip = k >= 0;
                uint16_t ux = t.x, uy = t.y;
                if (!on_key_strip) map_touch_landscape(&ux, &uy);
                x0 = lx = ux;
                y0 = ly = uy;
                key_down = k;
                key_down_ms = now;
                key_held = false;
                // 中键等松手（短按 Home）或按满 0.5 秒（整屏刷新）。/ The middle key waits for the release (Home)
                // or a 0.5 s hold (full refresh).
                if (on_key_strip && k != TOS_KEY_HOME) on_key(k);
                else if (!on_key_strip) present(tos_ui_press(ux, uy));
            } else if (t.touched) {
                uint16_t ux = t.x, uy = t.y;
                if (!on_key_strip) map_touch_landscape(&ux, &uy);
                lx = ux;
                ly = uy;
                // 竖直手势越过起滚阈值：这一次手势只推一格，按位移给步长，不逐像素跟手。
                // / A vertical gesture past the start threshold pushes exactly one notch, sized by its travel; the
                // page never follows the finger pixel by pixel.
                const int gy = ly - y0, gx = lx - x0;
                // 起手点要在正文里：题头、底栏、翻页键上开始的滑动不算滚动（照 mossread 的视口判定）。
                // / The gesture must start in the body: one beginning on the header, the bar or the page keys is not a
                // scroll (mossread's viewport test).
                if (down && !on_key_strip && !scroll_drag && tos_ui_scroll_start_ok(y0) && abs(gy) > TOS_SCROLL_START &&
                    abs(gy) > abs(gx)) {
                    tos_present_t out;
                    tos_ui_release(false, &out);
                    present(out);
                    const int travel = abs(gy);
                    const int step = travel < TOS_SCROLL_NOTCH_MIN ? TOS_SCROLL_NOTCH_MIN
                                     : travel > TOS_SCROLL_NOTCH_MAX ? TOS_SCROLL_NOTCH_MAX
                                                                     : travel;
                    present(tos_ui_scroll_by(gy < 0 ? step : -step));
                    scroll_drag = true;
                }
            } else if (down) {
                down = false;
                if (on_key_strip && key_down == TOS_KEY_HOME && !key_held && !reader_key_action(1) &&
                    !system_key_action(1)) to_launcher(NULL);
                if (!on_key_strip) {
                    const int dx = lx - x0, dy = ly - y0;
                    tos_present_t out;
                    // 在 frame 上滑不翻页（frame 自己处理触摸）。/ A swipe on a frame turns no page (the frame
                    // handles its own touches).
                    if (scroll_drag) {
                        // 这一格已经推过了，松手不再补刷。/ This gesture's notch is already on screen; nothing more.
                        scroll_drag = false;
                        tos_ui_release(false, &out);
                        present(out);
                    } else if (abs(dx) > SWIPE_PX && abs(dx) > abs(dy) * 2 && !tos_ui_frame_pressed()) {
                        tos_ui_release(false, &out);
                        present(out);
                        // 阅读正文里设了手势就先照手势：左滑是槽位 0、右滑是槽位 1；没设或不在正文照旧翻页。
                        // / A configured reading gesture goes first in the reader text: a left swipe is slot 0, a
                        // right swipe slot 1; otherwise the old page turn applies.
                        bool handled = false, home = false;
                        tos_present_t gp = {.mode = TOS_REFRESH_NONE, .area = {0}};
                        if (tos_ui_read_active())
                            gp = tos_ui_read_gesture(dx < 0 ? 0 : 1, &handled, &home);
                        present(gp);
                        if (home) to_launcher(NULL);
                        else if (!handled) present(tos_ui_turn(dx < 0 ? 1 : -1));
                    } else if (tos_ui_read_active() && abs(dy) > SWIPE_PX && abs(dy) > abs(dx) * 2 &&
                               !tos_ui_frame_pressed()) {
                        // 阅读正文里上滑是槽位 2、下滑是槽位 3；没配手势就什么都不做（正文里本来也没有竖向滚动）。
                        // / In the reader text an up swipe is slot 2 and a down swipe slot 3; with no gesture
                        // configured nothing happens (the text has no vertical scrolling anyway).
                        tos_ui_release(false, &out);
                        present(out);
                        bool handled = false, home = false;
                        const tos_present_t gp = tos_ui_read_gesture(dy < 0 ? 2 : 3, &handled, &home);
                        present(gp);
                        if (home) to_launcher(NULL);
                    } else {
                        // 滚动页上把「算点击」的容差减半：没到起滚阈值前的一点点挪动不该当成点进了某一行。
                        // Halve the tap slop on scrolling pages: a tiny wobble before the scroll threshold must not
                        // count as tapping a row.
                        const int slop = tos_ui_scrollable() ? TAP_SLOP / 2 : TAP_SLOP;
                        const bool inside = abs(dx) <= slop && abs(dy) <= slop;
                        const tos_event_t ev = tos_ui_release(inside, &out);
                        if (ev.handler != TOS_H_NONE && ev.handler != TOS_H_PAGE) tos_js_event(ev);
                        // 应用重画了就由那次提交擦掉按下态，否则单独擦。/ If the app redrew, that commit clears the
                        // pressed state; otherwise clear it on its own.
                        tos_commit_t how;
                        tos_tree_t* tree = tos_js_take(&how);
                        const tos_js_app_t* next = tos_js_take_switch();
                        if (next) {
                            // 马上换应用：新应用整页刷会盖掉按下态，这里只交接画面不刷屏，省一次 GL16（约 0.4 秒）。
                            // / Switching apps: the new app's whole-page refresh covers the pressed state, so hand
                            // over the page without refreshing and save one GL16 (about 0.4 s).
                            if (tree) (void)tos_ui_commit(tree, how);
                            launch(next, false);
                        } else if (tree) {
                            present(tos_ui_commit(tree, how));
                        } else {
                            present(out);
                        }
                    }
                }
            }
        }

        // 看图时按住不动 0.6 秒：pictures/ 里的图片问要不要设成锁屏壁纸。/ Holding still for 0.6 s on a picture:
        // offer to make a picture in pictures/ the lock wallpaper.
        if (down && !on_key_strip && !key_held && tos_ui_read_active() && now - key_down_ms >= 600 &&
            abs(lx - x0) <= TAP_SLOP && abs(ly - y0) <= TAP_SLOP) {
            key_held = true;
            // 长按是手势槽位 4：设了就照手势，没设还是看图的菜单。/ A hold is gesture slot 4: a configured action
            // runs first, otherwise the picture menu opens as before.
            bool handled = false, home = false;
            const tos_present_t gp = tos_ui_read_gesture(4, &handled, &home);
            present(gp);
            if (home) to_launcher(NULL);
            else if (!handled) present(tos_ui_read_hold());
        }
        // frame 上按住不动 0.5 秒：开了 long 就给应用一个 long（松手不再给 tap）。/ Holding still on a frame for 0.5 s:
        // with long enabled the app gets a long (the release then gives no tap).
        if (down && !on_key_strip && !key_held && tos_ui_frame_pressed() && now - key_down_ms >= 500 &&
            abs(lx - x0) <= TAP_SLOP && abs(ly - y0) <= TAP_SLOP) {
            key_held = true;
            tos_event_t fev;
            tos_present_t fo;
            const bool held = tos_ui_frame_hold(&fev, &fo);
            present(fo);
            if (held) {
                tos_js_event(fev);
                pump(-1);
            }
        }
        if (down && on_key_strip && key_down == TOS_KEY_HOME && !key_held && now - key_down_ms >= HOME_HOLD_MS) {
            key_held = true;
            present(tos_ui_redraw(TOS_REFRESH_GC16));
        }

        if (!s_ps_menu) {
            tos_js_tick();
            pump(-1);
        }
        // 蓝牙遥控器：翻页键和左右滑一样翻页（阅读、看图、列表都认）。/ Bluetooth remotes: page keys turn pages like a
        // left or right swipe (reading, pictures and lists all take it).
        bt_wifi_requests();
        tos_bt_tick();
        for (tos_bt_event_t bev; tos_bt_poll(&bev);) {
            if (s_ps_menu || bev.type != TOS_BT_EV_PAGE || down) continue;
            last_input_ms = now;
            present(tos_ui_turn(bev.value > 0 ? 1 : -1));
        }
        // 阅读页翻了几页或换了章：把位置报给应用。/ The reading page turned a few pages or changed chapter: report the
        // position to the app.
        if (tos_ui_read_take_report()) tos_js_event((tos_event_t){.handler = TOS_H_READ_PROGRESS, .index = 0});
        // 状态栏每分钟更新一次（联网状态变了也会在这一轮显示）。/ The status bar updates once a minute (network
        // changes show up on that round too).
        if (!s_ps_menu && !down && s_status_dirty) {
            s_status_dirty = false;
            const tos_status_t st = read_status();
            present(tos_ui_set_status(&st));
        }
        if (!s_ps_menu && !down && now - last_status_ms >= 60000) {
            last_status_ms = now;
            // 每分钟一行内部内存，串口上看它随使用怎么变。/ One internal RAM line a minute, to follow it on the serial port.
            tos_mem_internal_log("minute");
            const tos_status_t st = read_status();
            present(tos_ui_set_status(&st));
        }
        do_system(tos_js_take_system());
        // 阅读页空闲时把下一页先画好，翻过去就不用等读卡和解码（照 Treader）。/ While the reader is idle, draw the next
        // page ahead so turning to it waits for neither the card nor the decoder (after Treader).
        // 预读没事做时，把网格里解得慢的缩略图写一张进卡上缓存。/ With no prefetch to do, write one slow grid
        // thumbnail into the card cache.
        if (!s_ps_menu && !down && !tos_ui_read_prefetch()) tos_ui_thumbs_idle();

        // 刚联网对过时或手动设过：写进板上的时钟，状态栏马上换。/ Just synced online or set by hand: write it to the
        // board clock and refresh the status bar now.
        if (tos_time_take_changed()) {
            const esp_err_t rtc = tos_board_rtc_set((int64_t)time(NULL));
            ESP_LOGI(TAG, "board clock set: %s", esp_err_to_name(rtc));
            last_status_ms = 0;
        }
        if (now - last_key_poll_ms >= POWER_KEY_POLL_MS) {
            last_key_poll_ms = now;
            // 实体翻页键（有的板子拿音量键当）只在阅读和看图时翻页。/ Physical page keys (volume keys on some boards)
            // turn pages only while reading or viewing pictures.
            const int page = tos_board_take_page_key();
            if (!s_ps_menu && page != 0 && tos_ui_read_active()) {
                last_input_ms = now;
                present(tos_ui_turn(page));
            }
            const int pk = tos_board_take_power_key_kind();
            if (pk) {
                if (now < ignore_key_until) {
                    ESP_LOGI(TAG, "ignore power key right after wake");
                } else if (s_ps_menu && pk == TOS_POWER_KEY_SHORT) {
                    s_ps_menu = false;
                    present(tos_ui_redraw(TOS_REFRESH_GC16));
                    last_input_ms = esp_timer_get_time() / 1000;
                } else if (pk == TOS_POWER_KEY_LONG) {
                    if (!s_ps_menu) {
                        s_ps_menu = true;
                        draw_power_menu();
                    }
                    down = false;
                    last_input_ms = esp_timer_get_time() / 1000;
                    ignore_key_until = last_input_ms + KEY_IGNORE_MS;
                } else if (tos_ui_xfer_active()) {
                    // 传文件时不锁屏不休眠（锁屏会关 Wi-Fi）；点“停止”以后再按。/ No lock or sleep during a transfer
                    // (locking turns Wi-Fi off); press again after "停止".
                    ESP_LOGI(TAG, "ignore power key during a Wi-Fi transfer");
                } else if (pk == TOS_POWER_KEY_SHORT && tos_ui_read_power_turn()) {
                    // 电源键翻页：正文里短按翻下一页，长按还是电源菜单。/ Power-key page turn: a short press turns the
                    // next page in the text, a long press still opens the power menu.
                    present(tos_ui_turn(1));
                    down = false;
                    last_input_ms = esp_timer_get_time() / 1000;
                } else {
                    lock_or_off(power.lock_mode);
                    down = false;
                    last_input_ms = esp_timer_get_time() / 1000;
                    ignore_key_until = last_input_ms + KEY_IGNORE_MS;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(LOOP_MS));
    }
}

// 桌面和应用的主循环跑在栈放 PSRAM 的任务上：QuickJS 和解图要 48 KB 栈，放内部内存会挤掉 Wi-Fi 和 TF 卡 DMA
// 要用的那点内部内存（Wi-Fi 开着时读卡报 allocate_dma_buf 失败）。会暂停 flash 缓存的事（NVS、浅睡、OTA 标记）经
// tos_internal_call 交给内部内存栈上的帮手。/ The launcher and app loop run on a task whose stack is in PSRAM:
// QuickJS and image decoding need a 48 KB stack, and in internal memory it crowds out the little Wi-Fi and TF-card DMA
// need (card reads failed allocate_dma_buf with Wi-Fi on). Anything that suspends the flash cache (NVS, light sleep,
// the OTA mark) goes through tos_internal_call to the helper on an internal stack.

static void ui_task(void* unused) {
    ui_run();
    vTaskDelete(NULL);
}

void app_main(void) {
    tos_crash_boot_begin();
    // 诊断版从这里开始记每块内存是谁分的；正式版是空函数。/ Diagnostic builds start recording who allocates what from
    // here; an empty function in product builds.
    heap_diag_start();
    tos_start_ui(ui_task);
}
