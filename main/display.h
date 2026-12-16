/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 墨水屏刷新、HV 轨空闲超时、pclk 回退。
 *
 * EPD present, HV-rail idle timeout, and pclk fallback.
 */

#pragma once

#include <stdint.h>

#include "epd_highlevel.h"
#include "epdiy.h"
#include "e0470_page_turn.h"

#ifdef __cplusplus
extern "C" {
#endif

void rails_keepalive(void);
void rails_idle_check(int64_t now_ms);

/// 大量文件I/O期间增加扫描预填，调用方离开时恢复。/ Increase scan prefill during bulk file I/O; caller restores on exit.
void display_set_bulk_io(bool active);

enum EpdDrawError update_display_mode(EpdiyHighlevelState* hl, enum EpdDrawMode mode);
enum EpdDrawError update_display_from_white(EpdiyHighlevelState* hl);
enum EpdDrawError update_display_from_white_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode
);
/// 把前缓冲铺白再 GC16 全刷，物理屏回到白底。
/// Paint the front buffer white and GC16 the panel back to white.
enum EpdDrawError update_display_white(EpdiyHighlevelState* hl);
enum EpdDrawError update_display_full(EpdiyHighlevelState* hl);
enum EpdDrawError update_display_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode
);
/// 灰阶图还在屏上时置位：菜单盖上来或离页先刷白，避免从中间灰差分。
/// Set while a gray image is still on panel: wipe to white before the menu or leave so the next update is not a mid-gray differential.
void display_hold_white_exit(bool hold);
bool display_take_white_exit(void);
enum EpdDrawError update_display_area_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode,
    EpdRect area
);

/// 只驱动变化像素的局部刷：设置整页滚动用它，滚一格不会整块重写、也不会黑一下。/ A partial update driving changed
/// pixels only: the scrolling settings page uses it, so a notch neither rewrites the block nor flashes.
enum EpdDrawError update_display_area_diff_with(
    EpdiyHighlevelState* hl, const EpdWaveform* waveform, enum EpdDrawMode mode,
    EpdRect area
);

/// 阅读翻页动画：错相揭页，失败时退回常规 GL16。/ Reader page-turn animation (staggered page turn); falls back
/// to the usual GL16 on failure.
enum EpdDrawError update_display_page_turn(
    EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir
);

/// 主页刷新模式「水波纹」翻页：水波纹波形 + 8 带紧节拍。/ Main refresh mode "water" page turn.
enum EpdDrawError update_display_page_turn_water(
    EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir
);

/// 出现供数不足就让板子退回安全频率并整屏重刷，其它错误码原样忽略。
/// On underrun, have the board drop to the safe clock and full-refresh; other error bits are ignored.
void guard_draw_result(EpdiyHighlevelState* hl, enum EpdDrawError result);

#ifdef __cplusplus
}
#endif
