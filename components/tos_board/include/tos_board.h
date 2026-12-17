/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：板级接口。系统（main/）只经这里碰硬件：开机、墨水屏的板级时序、触摸、屏外按键、电源键、电量、睡眠和关机、声音、TF 卡。
 * 每块板在 boards/<板型>/components/board/ 里实现一份；芯片驱动在 drivers/，由板子自己挑。墨水屏统一用 EPDiy，所以
 * 屏幕尺寸、旋转和帧缓冲都经 EPDiy 拿。
 *
 * English: The board interface. The system (main/) touches hardware only through here: bring-up, the panel's board
 * timing, touch, keys outside the panel, the power key, battery, sleep and power-off, sound, and the TF card. Each board
 * implements it once in boards/<board>/components/board/, picking its chip drivers from drivers/. Every panel goes
 * through EPDiy, so the screen size, rotation and framebuffer come from EPDiy.
 *
 * 冻结：接口只说要做什么，不出现芯片名和引脚；板子没有的能力按各函数说明返回“没有”，不报错。
 * Frozen: the interface says what to do, never naming chips or pins; a capability a board lacks answers "none" as
 * each function describes, never an error.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "epd_highlevel.h"
#include "epdiy.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 开机 / Bring-up ---- */

/// 开机后板子交给系统的东西。/ What the board hands the system after bring-up.
typedef struct {
    EpdiyHighlevelState hl;   ///< 墨水屏高层状态，已经装好默认波形 / Panel high-level state with the default waveform
    uint8_t* framebuffer;     ///< 帧缓冲（EPDiy 的） / The framebuffer (EPDiy's)
    bool touch_ready;         ///< 触摸能用 / Touch works
} tos_board_hw_t;

/// 把整块板带起来：墨水屏（含 VCOM）、TF 卡探测、触摸、传感器、电源芯片。返回时屏幕高压轨已经打开。只有墨水屏起不来
/// 才返回错误，别的外设失败只是对应能力没有。/ Bring the whole board up: the panel (VCOM included), the TF card probe,
/// touch, sensors and the power chips. Returns with the panel rails on. Fails only when the panel cannot start; other
/// peripherals that fail just leave that capability absent.
esp_err_t tos_board_init(tos_board_hw_t* hw);

/* ---- 墨水屏 / Panel ---- */

/// 默认波形（整页、局部刷新都用它）。/ The default waveform, for page and partial refreshes.
const EpdWaveform* tos_board_waveform(void);

/// 跟手用的短波形；板子没有就返回 NULL。/ The short waveform for live tracking; NULL when the board has none.
const EpdWaveform* tos_board_follow_waveform(void);

/// 只分 8 级灰的快一点的波形（GL16 少几相），桌面翻页用；板子没有就返回 NULL。/ A faster waveform with only 8 gray
/// steps (GL16 with fewer phases), for launcher page turns; NULL when the board has none.
const EpdWaveform* tos_board_gray8_waveform(void);

/// 设置列表滚动用的 GL16 波形：在整页柔和表上撤掉末尾四相补白；原波形没有完整的 GL16 表就退回默认。/ The GL16
/// waveform for settings-list scrolling: the whole-page soft table with the four trailing whitening phases dropped;
/// falls back to the default when the original waveform has no full GL16 table.
const EpdWaveform* tos_board_settings_scroll_waveform(void);

/// 整页柔和波形：中灰到中灰的反向脉冲交错开，翻页和滚动都从它派生（照 mossread 的 display_main_normal_waveform）。
/// 板子没有就返回默认波形。/ The whole-page soft waveform: opposite pulse pairs of mid-gray transitions interleaved;
/// page turns and scrolling derive from it (as mossread's display_main_normal_waveform does). Boards without one return
/// the default waveform.
const EpdWaveform* tos_board_normal_waveform(void);

/// 主页刷新模式「水波纹」的波形：黑白端点单向驱动、中灰保留 GL16 原相位（照 mossread）。/ The main refresh mode
/// "water" waveform: directional endpoints with the original GL16 midgray phases.
const EpdWaveform* tos_board_water_waveform(void);

/// 主页刷新模式「快刷」的波形：完整 DU 表只保留变化像素，等灰不驱动（照 mossread）。/ The main refresh mode
/// "fast" waveform: the full DU table with equal-grey transitions cleared.
const EpdWaveform* tos_board_bw_waveform(void);

/// GC16 补全刷、整屏刷和出错恢复用的波形；返回 NULL 就和日常一样用 tos_board_waveform()。/ The waveform for GC16
/// cleanups, full refreshes and recovery; NULL means the everyday tos_board_waveform().
const EpdWaveform* tos_board_cleanup_waveform(void);

/// 上次推屏以后 VCOM 换成了新读到的值就返回 true（读一次就清掉）：系统下一次推屏升成整屏 GC16，把旧 VCOM 留下的
/// 偏差刷掉。/ True once VCOM has switched to a newly read value since the last update (cleared when read): the
/// system turns the next update into a full-screen GC16 to wipe what the old VCOM left behind.
bool tos_board_epd_vcom_changed(void);

/// 每次推屏、打开高压轨之前调：按这次的波形和模式调好板级扫描时序。bulk_io 为真表示后台在大量读写 PSRAM（联网），
/// 需要给喂行多留余量。/ Call before every update, before the rails go on: set the board's scan timing for this
/// waveform and mode. bulk_io means the background is moving a lot through PSRAM (networking), so line feeding needs
/// more margin.
void tos_board_epd_prepare(const EpdWaveform* waveform, enum EpdDrawMode mode, bool bulk_io);

/// 阅读翻页（错相揭页）前调：板子支持 FAST 扫描就切过去。结束后调用方再调 tos_board_epd_prepare 恢复。
/// Call before a reader page-turn scan: switch to FAST scanning when the board supports it. Restore afterwards
/// with tos_board_epd_prepare.
void tos_board_epd_prepare_turn(const EpdWaveform* waveform);

/// 每次推屏之后调：撤掉面板驱动和 VCOM（高压轨由系统按空闲超时关）。返回 false 表示没撤掉，系统稍后再调。
/// Call after every update: release the panel drive and VCOM (the system drops the rails on its idle timeout).
/// false means it did not take; the system calls again shortly.
bool tos_board_epd_release_drive(void);

/// 推屏供数不足（EPD_DRAW_EMPTY_LINE_QUEUE）时调：退回确定安全的像素时钟。返回退回后的 MHz。
/// Call on an update underrun (EPD_DRAW_EMPTY_LINE_QUEUE): fall back to the known-safe pixel clock. Returns the MHz
/// in use afterwards.
int tos_board_epd_underrun(void);

/* ---- 触摸和按键 / Touch and keys ---- */

/// 一帧触摸，坐标是屏幕坐标（已按旋转换好）。/ One touch frame in screen coordinates (rotation applied).
typedef struct {
    bool touched;   ///< 有手指按着 / A finger is down
    uint8_t count;  ///< 按着的点数 / Number of points down
    uint16_t x;     ///< 第一个点 / First point
    uint16_t y;
} tos_touch_t;

/// 读一帧触摸。板子没有触摸时不会被调用（tos_board_hw_t.touch_ready 为假）。/ Read one touch frame. Not called when
/// the board has no touch (tos_board_hw_t.touch_ready is false).
esp_err_t tos_board_touch_read(tos_touch_t* out);

/// 屏外按键。/ Keys outside the panel.
typedef enum {
    TOS_KEY_BACK = 0,   ///< 返回 / Back
    TOS_KEY_HOME = 1,   ///< 主页（短按回桌面，长按整屏刷新） / Home (tap: launcher; hold: full refresh)
    TOS_KEY_RECENT = 2, ///< 最近用过 / Recent apps
} tos_key_t;

/// 触摸点落在屏外按键区就返回是哪个键（tos_key_t），否则 -1。板子没有这种按键区就总是 -1。
/// If a touch point falls on a key area outside the panel, return which key (tos_key_t); otherwise -1. Always -1
/// on a board without such an area.
int tos_board_key_hit(int x, int y);

/// 电源键短按过一次就返回 true（读走就清掉）。系统每 200 ms 问一次。/ True once per short press of the power key
/// (cleared when read). The system asks every 200 ms.
bool tos_board_take_power_key(void);

/// 电源键事件种类：没有按键、短按（锁屏/亮屏）、长按（≥1.5 秒，弹出电源菜单）。读走就清掉。
/// Power-key event kind: none, short (lock/unlock), long (≥1.5 s, opens the power menu). Cleared when read.
#define TOS_POWER_KEY_NONE 0
#define TOS_POWER_KEY_SHORT 1
#define TOS_POWER_KEY_LONG 2
int tos_board_take_power_key_kind(void);

/// 实体翻页键（比如音量键）按过一次：+1 下一页，-1 上一页，没有就 0（读走就清掉）。只在阅读和看图时用。没有这种键
/// 的板子总是 0。/ A physical page key (such as a volume key) was pressed: +1 next page, -1 previous, 0 for none
/// (cleared when read). Used only while reading or viewing pictures. Always 0 on boards without such keys.
int tos_board_take_page_key(void);

/* ---- 电源 / Power ---- */

/// 电量 0..100 和是否在充电；读不到返回 false。/ Battery 0..100 and whether it is charging; false when unknown.
bool tos_board_battery(int* percent, bool* charging);

/// 系统给板子用的“到内部内存栈上去跑”：进浅睡那一下会暂停 flash 缓存，不能在栈在 PSRAM 的任务上做。
/// How the system lets the board run a step on an internal-memory stack: entering light sleep suspends the flash
/// cache, which a task with its stack in PSRAM cannot do.
typedef void (*tos_board_internal_call_t)(void (*fn)(void* arg), void* arg);
/// Register before bring-up; deep-sleep entry must also run on an internal-memory stack.
void tos_board_set_internal_call(tos_board_internal_call_t internal_call);

/// 浅睡：关屏轨、停外设、睡到按电源键（pickup_wake 为真且板子能拿起唤醒时，拿起也行）才返回。调用前锁屏画面要画好。
/// 返回怎么醒的；睡前准备失败时不睡，醒着等下一次按电源键，返回 TOS_WAKE_NONE。/ Light sleep: drop the panel rails,
/// park peripherals and sleep until the power key (or a lift, when pickup_wake is set and the board can sense it).
/// Draw the lock face first. Returns how it woke; when preparing for sleep fails it stays awake until the next power
/// press and returns TOS_WAKE_NONE.
typedef enum {
    TOS_WAKE_NONE,     ///< 没睡成，醒着等到按键 / Never slept; waited awake for the key
    TOS_WAKE_KEY,      ///< 按电源键醒 / Woken by the power key
    TOS_WAKE_PICKUP,   ///< 拿起醒 / Woken by a lift
    TOS_WAKE_TIMEOUT,  ///< 到点醒（只出现在带时限的浅睡）/ Woken by the deadline (timed light sleep only)
} tos_board_wake_t;
tos_board_wake_t tos_board_light_sleep(bool pickup_wake, tos_board_internal_call_t internal_call);

/// 带时限的浅睡：到 timeout_ms 醒来并返回 TOS_WAKE_TIMEOUT，其余同 tos_board_light_sleep()。关机睡眠的「先浅后深」用它。
/// Timed light sleep: wakes when timeout_ms elapses and returns TOS_WAKE_TIMEOUT; otherwise as tos_board_light_sleep().
/// The staged shutdown of the power menu uses it.
tos_board_wake_t tos_board_light_sleep_for(bool pickup_wake, tos_board_internal_call_t internal_call,
                                           uint32_t timeout_ms);

/// 深睡：断电，短按电源键重新开机。只在失败时返回。调用前锁屏画面要画好。/ Deep sleep: power is cut and a short
/// press of the power key boots again. Returns only on failure. Draw the lock face first.
/// ESP_ERR_NOT_FINISHED specifically means refused before any board teardown:
/// SD remains mounted/powered and shallow-lock fallback is safe. Other errors
/// may leave drivers shut down; callers must restart without accessing SD.
esp_err_t tos_board_deep_sleep(void);

/// 关机：断电，长按电源键开机。只在失败时返回。调用前关机画面要画好。/ Power off: power is cut and holding the power
/// key boots. Returns only on failure. Draw the power-off face first.
/// Same ESP_ERR_NOT_FINISHED / teardown contract as tos_board_deep_sleep().
esp_err_t tos_board_power_off(void);

/* ---- 时钟 / Clock ---- */

/// 读断电也在走的时钟（UTC 秒）。板子没有这种时钟或它还没设过时返回 false。只在主循环里调。/ Read the clock that keeps
/// running without power (UTC seconds). false when the board has none or it was never set. Call from the main loop
/// only.
bool tos_board_rtc_get(int64_t* unix_sec);

/// 把现在的时间写进这个时钟（联网对时或手动设置之后）。没有时钟返回 ESP_ERR_NOT_SUPPORTED。只在主循环里调。/ Write
/// the current time to that clock (after a network sync or a manual set). ESP_ERR_NOT_SUPPORTED without one. Call
/// from the main loop only.
esp_err_t tos_board_rtc_set(int64_t unix_sec);

/* ---- 声音 / Sound ---- */

/// 一个音：频率（Hz，0 是休止）和时长（毫秒）。/ One note: frequency (Hz, 0 for a rest) and length (ms).
typedef struct {
    uint16_t hz;
    uint16_t ms;
} tos_note_t;

/// 这块板能不能发声。/ Whether this board can make a sound.
bool tos_board_sound_ready(void);

/// 在后台按顺序放这些音，马上返回；正在放的先停掉。板子拷走音符，调用方的数组可以马上放掉。没有发声硬件返回
/// ESP_ERR_NOT_SUPPORTED。/ Play these notes in order in the background and return at once, stopping whatever was
/// playing. The board copies the notes, so the caller's array may go right away. ESP_ERR_NOT_SUPPORTED without sound
/// hardware.
esp_err_t tos_board_sound_play(const tos_note_t* notes, int count);

/// 停掉正在放的声音，返回时已经不响了。没在放或没有发声硬件就什么也不做。/ Stop whatever is playing; silent by the
/// time it returns. Does nothing when idle or without sound hardware.
void tos_board_sound_stop(void);

/// 现在是不是在响。/ Whether something is sounding right now.
bool tos_board_sound_busy(void);

/// 音量档：1 低、2 中、3 高，之后放的音都用它。每档多响由板子定。/ Volume level: 1 low, 2 medium, 3 high, used by
/// every note played afterwards. How loud each level is is up to the board.
void tos_board_sound_set_volume(int level);
/// Optional frontlight. Percentages 0..100; get returns false when unavailable.
typedef struct { bool enabled; int brightness; int warmth; } tos_frontlight_t;
bool tos_board_frontlight_get(tos_frontlight_t* out);
esp_err_t tos_board_frontlight_set(const tos_frontlight_t* state);

/* ---- TF 卡 / TF card ---- */

/// TF 卡能不能用（挂在 /sdcard）：开机探测还没完就等一会儿；插着却没挂上（拔了又插回）就重新挂载。
/// Whether the TF card is usable (mounted at /sdcard): wait a little while the boot probe finishes; remount a card
/// that is present but not mounted (pulled and reinserted).
bool tos_board_card_ready(void);

#ifdef __cplusplus
}
#endif
