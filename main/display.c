/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 来自 Treader main/display.c，去掉了对番茄联网任务的依赖。/ From Treader main/display.c, without the Tomato
 * network task dependency.
 *
 * 刷屏出口：按模式推屏、HV 轨空闲下电、pclk 欠载回退。
 *
 * Present path: push by mode, drop HV rails on idle, fall back pclk on
 * underrun.
 */

#include "perf_diag.h"
#include "display.h"

#include <stdbool.h>
#include <stdint.h>

#include "app_config.h"
#include "e0470_page_turn.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tos_board.h"

static const char* TAG = "read_pico";
static bool s_bulk_io;

void display_set_bulk_io(bool active) {
    s_bulk_io = active;
    ESP_LOGI(TAG, "bulk I/O scan margin %s", active ? "on" : "off");
}

// HV 轨道空闲多久才断电。断电要等 500ms 放电，再上电又要几十毫秒，
// 所以连续操作期间一直保持常开，只有真的没人动才关掉省电并卸掉 VCOM。
// How long HV rails stay up when idle. Power-off waits 500 ms to discharge,
// and power-on takes tens of ms, so keep them on during a burst of work and
// drop them — and VCOM — only when nothing is happening.
// 板子可以改短（board.cmake 的 BOARD_RAILS_IDLE_MS）：Metalio 的 TPS65185 在高压保持、VCOM 撤掉时，静置的画面会慢慢
// 发灰发黑，官方固件和 FreeInk 都是每刷一帧就断电。/ A board may shorten it (BOARD_RAILS_IDLE_MS in board.cmake): on
// Metalio's TPS65185 a still image drifts gray while the rails are held with VCOM released; the stock firmware and
// FreeInk power down after every frame.
#ifdef BOARD_RAILS_IDLE_MS
#define RAILS_IDLE_TIMEOUT_MS BOARD_RAILS_IDLE_MS
#else
#define RAILS_IDLE_TIMEOUT_MS 8000
#endif

// 0 表示轨道已断电；否则是到期时间（ms），到点后主循环断电。
// 0 means the rails are off; otherwise a deadline (ms) after which the loop powers them down.
static int64_t rails_deadline_ms;
// 撤驱动的 I2C 写失败时下次重试的时刻，0 表示不用重试。/ When to retry a failed drive release; 0 means none pending.
static int64_t drive_retry_ms;

// 每次推屏后都调（包括没有变化、刷新失败）：高压轨保留到空闲超时，面板驱动和 VCOM 马上撤掉。
// Called after every update (unchanged or failed ones too): the rails stay until the idle timeout, but the panel
// drive and VCOM are released at once.
void rails_keepalive(void) {
#if RAILS_IDLE_TIMEOUT_MS == 0
    // 板子要求刷完马上断电（Metalio）：连驱动带高压一起关。/ The board wants power off right after (Metalio): drop
    // the drive and the rails together.
    rails_deadline_ms = 0;
    drive_retry_ms = 0;
    epd_poweroff();
    return;
#endif
    const int64_t now_ms = esp_timer_get_time() / 1000;
    rails_deadline_ms = now_ms + RAILS_IDLE_TIMEOUT_MS;
    drive_retry_ms = tos_board_epd_release_drive() ? 0 : now_ms + 50;
}

void rails_idle_check(int64_t now_ms) {
    // I2C 偶发失败：每 50 ms 再撤一次驱动。/ Transient I2C failure: retry the drive release every 50 ms.
    if (drive_retry_ms != 0 && now_ms >= drive_retry_ms) {
        drive_retry_ms = tos_board_epd_release_drive() ? 0 : now_ms + 50;
    }
    if (rails_deadline_ms != 0 && now_ms >= rails_deadline_ms) {
        rails_deadline_ms = 0;
        drive_retry_ms = 0;
        epd_poweroff();
    }
}

// 板级扫描时序按这次的波形和模式调好。后台联网时 TLS 和 Wi-Fi 缓冲都在 PSRAM，和喂行抢带宽，由联网服务调
// display_set_bulk_io 打开。/ The board sets its scan timing for this waveform and mode. While online, TLS and Wi-Fi
// buffers in PSRAM compete with line feeding; the network service turns that on via display_set_bulk_io.
static void use_scan_for(const EpdWaveform* waveform, enum EpdDrawMode mode) {
    tos_board_epd_prepare(waveform, mode, s_bulk_io);
}

// 自上次 GC16 以来的差分刷（DU/GL16）次数。
// Soft (DU/GL16) updates since the last GC16.
static int s_soft_refreshes;

// 所有按 fb 刷屏的出口都经这里。GL16 必须全像素（白底补 1 帧靠它打到）。
// 差分刷攒够 APP_GC16_EVERY 次就把这一次升为全像素 GC16：区域、fb 都不变，只换模式，
// 屏上内容仍由 fb 决定，不会丢；全像素是为了让未变化像素也过一遍 LUT，否则压不掉灰底。
// 跟随 DU 波形只有 DU 一张表，不计数也不升级。
// Every fb present goes through here. GL16 must be full-pixel (the extra white
// frame depends on that). After APP_GC16_EVERY soft updates, this one is
// promoted to full-pixel GC16: area and fb stay the same, only the mode
// changes, so content is not lost. Full-pixel is so unchanged pixels also run
// the LUT; otherwise the gray floor will not clear. FOLLOW DU has only a DU
// table and does not count or promote.
// 恢复没成功时屏上可能留着半截驱动，back_fb 却已被当成全白；下一次推屏前先再恢复一次，别按错的底稿做差分。
// When recovery fails the panel may hold a half-driven frame while back_fb already claims all white; recover again
// before the next update instead of diffing against a wrong baseline.
static bool s_baseline_dirty;
static bool recover_baseline(EpdiyHighlevelState* hl);

static enum EpdDrawError hl_update(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode, bool full,
    const EpdRect* area, bool allow_gl16_diff
) {
    // 上次恢复没成：先恢复（会把当前目标整屏画好），再照常推这次。/ The last recovery failed: recover first (it
    // draws the current target in full), then push this update as usual.
    if (s_baseline_dirty) {
        if (!recover_baseline(hl)) return EPD_DRAW_EMPTY_LINE_QUEUE;
        use_scan_for(waveform, mode);
    }
    // GL16 默认整块重写（灰底才清得干净）；allow_gl16_diff 的调用方（设置滚动）要的是只驱动变化的像素，
    // 滚多少次都不会黑一下。/ GL16 normally rewrites the whole area so the gray floor clears; callers passing
    // allow_gl16_diff (settings scrolling) want only changed pixels driven, so any number of notches never wipes.
    full = full || ((mode & 0xF) == MODE_GL16 && !allow_gl16_diff);
    // VCOM 换了新值：这一次升成整屏 GC16。/ VCOM changed: make this one a full-screen GC16.
    if (tos_board_epd_vcom_changed()) {
        mode = (enum EpdDrawMode)((mode & ~0xF) | MODE_GC16);
        full = true;
        area = NULL;
        ESP_LOGI(TAG, "VCOM changed: full GC16");
    }
    // 只有整屏刷才计数：局部滚动、局部进度这类差分刷本来就不会累积整屏灰底，让它们攒数只会
    // 在滚动途中突然整屏 GC16 黑一下。跟随 DU 只有 DU 一张表，同样不计数也不升级。
    // Only whole-screen updates count: partial updates such as scrolling and progress never build a screen-wide gray
    // floor, so letting them count only makes a scroll suddenly go full-screen GC16. FOLLOW DU has only a DU table and
    // neither counts nor promotes.
    if (waveform != tos_board_follow_waveform() && area == NULL) {
        if ((mode & 0xF) == MODE_GC16) {
            s_soft_refreshes = 0;
        } else if (APP_GC16_EVERY > 0 && ++s_soft_refreshes >= APP_GC16_EVERY) {
            s_soft_refreshes = 0;
            mode = (enum EpdDrawMode)((mode & ~0xF) | MODE_GC16);
            full = true;
            ESP_LOGI(TAG, "promote to GC16 after %d soft refreshes", APP_GC16_EVERY);
        }
    }
#ifdef TREADER_PERF_DIAG
    long glyphs, glyph_us;
    perf_glyph_take(&glyphs, &glyph_us);
    PERF_T0(t_update);
#endif
    // GC16 用板子的补全波形（Metalio 是完整 48 相表），刷完换回这次的波形。/ GC16 uses the board's cleanup
    // waveform (the full 48-phase tables on Metalio); this update's waveform goes back afterwards.
    const EpdWaveform* cleanup = (mode & 0xF) == MODE_GC16 ? tos_board_cleanup_waveform() : NULL;
    if (cleanup != NULL) epd_hl_waveform(hl, cleanup);
    enum EpdDrawError err;
    if (area != NULL) {
        err = full ? epd_hl_update_area_full(hl, mode, 25, *area)
                   : epd_hl_update_area(hl, mode, 25, *area);
    } else {
        err = full ? epd_hl_update_screen_full(hl, mode, 25) : epd_hl_update_screen(hl, mode, 25);
    }
    if (cleanup != NULL) epd_hl_waveform(hl, waveform);
    PERF_LOG("refresh mode %d%s %dx%d: %ld ms; glyphs since last %ld in %ld ms", mode & 0xF, full ? " full" : "",
             area ? area->width : 0, area ? area->height : 0, PERF_US(t_update) / 1000, glyphs, glyph_us / 1000);
    return err;
}

enum EpdDrawError update_display_mode(
    EpdiyHighlevelState* hl, enum EpdDrawMode mode
) {
    use_scan_for(tos_board_waveform(), mode);
    epd_poweron();
    enum EpdDrawError result = hl_update(hl, tos_board_waveform(), mode, false, NULL, false);
    rails_keepalive();
    return result;
}

enum EpdDrawError update_display_from_white_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode
) {
    use_scan_for(waveform, mode);
    epd_poweron();
    const EpdWaveform* cleanup = (mode & 0xF) == MODE_GC16 && waveform == tos_board_waveform()
                                     ? tos_board_cleanup_waveform() : NULL;
    epd_hl_waveform(hl, cleanup != NULL ? cleanup : waveform);
    enum EpdDrawError result = epd_hl_update_screen_from_white(hl, mode, 25);
    epd_hl_waveform(hl, tos_board_waveform());
    s_soft_refreshes = 0;
    rails_keepalive();
    return result;
}

enum EpdDrawError update_display_from_white(EpdiyHighlevelState* hl) {
    return update_display_from_white_with(hl, tos_board_waveform(), MODE_GC16);
}

enum EpdDrawError update_display_white(EpdiyHighlevelState* hl) {
    epd_hl_set_all_white(hl);
    return update_display_full(hl);
}

static bool s_white_exit;

void display_hold_white_exit(bool hold) {
    s_white_exit = hold;
}

bool display_take_white_exit(void) {
    const bool hold = s_white_exit;
    s_white_exit = false;
    return hold;
}

enum EpdDrawError update_display_full(EpdiyHighlevelState* hl) {
    use_scan_for(tos_board_waveform(), MODE_GC16);
    epd_poweron();
    enum EpdDrawError result = hl_update(hl, tos_board_waveform(), MODE_GC16, true, NULL, false);
    rails_keepalive();
    return result;
}

// 指定波形整屏刷一次，刷完把默认波形装回去。用来 A/B 两条灰阶表。
// Present the whole screen with a given waveform, then restore the default. Used to A/B two gray tables.
enum EpdDrawError update_display_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode
) {
    use_scan_for(waveform, mode);
    epd_poweron();
    epd_hl_waveform(hl, waveform);
    enum EpdDrawError result = hl_update(hl, waveform, mode, false, NULL, false);
    epd_hl_waveform(hl, tos_board_waveform());
    rails_keepalive();
    return result;
}

enum EpdDrawError update_display_area_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode,
    EpdRect area
) {
    use_scan_for(waveform, mode);
    epd_poweron();
    epd_hl_waveform(hl, waveform);
    enum EpdDrawError result = hl_update(hl, waveform, mode, false, &area, false);
    epd_hl_waveform(hl, tos_board_waveform());
    rails_keepalive();
    return result;
}

// 只驱动变化像素的局部刷：设置整页滚动用它，滚一格只重画移动了的那几行。/ A partial update that drives changed
// pixels only: the scrolling settings page uses it, so one notch redraws only the rows that moved.
enum EpdDrawError update_display_area_diff_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode,
    EpdRect area
) {
    use_scan_for(waveform, mode);
    epd_poweron();
    epd_hl_waveform(hl, waveform);
    enum EpdDrawError result = hl_update(hl, waveform, mode, false, &area, true);
    epd_hl_waveform(hl, tos_board_waveform());
    rails_keepalive();
    return result;
}

enum EpdDrawError update_display_page_turn(
    EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir
) {
    tos_board_epd_prepare_turn(tos_board_waveform());
    epd_poweron();
    const int prior_tick = e0470_page_turn_tick_us();
    e0470_page_turn_set_tick_us(E0470_TURN_FAST_TICK_US);
    const enum EpdDrawError result =
        e0470_page_turn_with_waveform_compact(hl, area, dir, tos_board_waveform(), E0470_TURN_FAST_BANDS);
    e0470_page_turn_set_tick_us(prior_tick);
    if (result == EPD_DRAW_SUCCESS) {
        if (APP_GC16_EVERY > 0 && ++s_soft_refreshes >= APP_GC16_EVERY) {
            s_soft_refreshes = 0;
            return update_display_full(hl);
        }
        rails_keepalive();
        return result;
    }
    if (result == EPD_DRAW_NO_PHASES_AVAILABLE) {
        use_scan_for(tos_board_waveform(), MODE_GL16);
        return update_display_area_with(hl, tos_board_waveform(), MODE_GL16, area);
    }
    if (result & EPD_DRAW_EMPTY_LINE_QUEUE) tos_board_epd_underrun();
    use_scan_for(tos_board_waveform(), MODE_GC16);
    epd_clear();
    const enum EpdDrawError recovered = epd_hl_update_screen_from_white(hl, MODE_GC16, 25);
    s_soft_refreshes = 0;
    rails_keepalive();
    ESP_LOGW(TAG, "page turn failed (%d), recovery=%d", result, recovered);
    return recovered;
}

// 主页刷新模式「水波纹」翻页：水波纹波形 + 8 带紧节拍（照 mossread main_begin 的水波纹分支）。/ The main refresh
// mode "water" page turn: the water waveform with eight fast bands.
enum EpdDrawError update_display_page_turn_water(
    EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir
) {
    tos_board_epd_prepare_turn(tos_board_water_waveform());
    epd_poweron();
    const int prior_tick = e0470_page_turn_tick_us();
    e0470_page_turn_set_tick_us(E0470_TURN_FAST_TICK_US);
    const enum EpdDrawError result =
        e0470_page_turn_with_waveform_compact(hl, area, dir, tos_board_water_waveform(), E0470_TURN_FAST_BANDS);
    e0470_page_turn_set_tick_us(prior_tick);
    e0470_page_turn_release();
    if (result == EPD_DRAW_SUCCESS) {
        rails_keepalive();
        return result;
    }
    if (result == EPD_DRAW_NO_PHASES_AVAILABLE) {
        use_scan_for(tos_board_waveform(), MODE_GL16);
        return update_display_area_with(hl, tos_board_waveform(), MODE_GL16, area);
    }
    if (result & EPD_DRAW_EMPTY_LINE_QUEUE) tos_board_epd_underrun();
    use_scan_for(tos_board_waveform(), MODE_GC16);
    epd_clear();
    const enum EpdDrawError recovered = epd_hl_update_screen_from_white(hl, MODE_GC16, 25);
    s_soft_refreshes = 0;
    rails_keepalive();
    ESP_LOGW(TAG, "water page turn failed (%d), recovery=%d", result, recovered);
    return recovered;
}

// 清屏再从白底整屏重画，最多 3 次；返回成没成。/ Clear, then redraw the whole frame from white, up to 3 times;
// returns whether it worked.
static bool recover_baseline(EpdiyHighlevelState* hl) {
    use_scan_for(tos_board_waveform(), MODE_GC16);
    const EpdWaveform* cleanup = tos_board_cleanup_waveform();
    for (int attempt = 0; attempt < 3; attempt++) {
        epd_poweron();
        epd_clear();
        // 清物理屏后仅重置旧帧基准，保留目标页；否则局部刷新会留下整页白屏。/ Reset only the old-frame baseline
        // after clearing; preserving the target prevents blank pages after partial updates.
        if (cleanup != NULL) epd_hl_waveform(hl, cleanup);
        const enum EpdDrawError err = epd_hl_update_screen_from_white(hl, MODE_GC16, 25);
        if (cleanup != NULL) epd_hl_waveform(hl, tos_board_waveform());
        if (err == EPD_DRAW_SUCCESS) {
            s_baseline_dirty = false;
            s_soft_refreshes = 0;
            return true;
        }
        ESP_LOGW(TAG, "panel recovery attempt %d failed: 0x%x", attempt + 1, (unsigned)err);
    }
    s_baseline_dirty = true;
    return false;
}

// 供数不足时的兜底：把频率退回安全值，整屏白一次，让后面的差分刷有干净参考帧。
// Underrun fallback: drop to the safe clock and wipe the panel white so later differentials have a clean reference.
void guard_draw_result(EpdiyHighlevelState* hl, enum EpdDrawError result) {
    if (result == EPD_DRAW_SUCCESS) s_baseline_dirty = false;  // 整屏画成了，底稿可信 / Drawn: baseline trusted
    if (!(result & EPD_DRAW_EMPTY_LINE_QUEUE)) return;
    const int pclk_mhz = tos_board_epd_underrun();
    const bool ok = recover_baseline(hl);
    rails_keepalive();
    ESP_LOGW(TAG, "line queue underrun, pclk back to %d MHz, recovery %s", pclk_mhz, ok ? "done" : "pending");
}
