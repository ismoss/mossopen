/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：电脑上的翻页替身。电脑上没有 EPD 面板和波形表，翻页引擎只在真机上跑；这里只留接口，让渲染台和
 * 应用测试照常链接（目前只有离开阅读时的释放会被调到）。
 *
 * English: Page-turn stand-in for the host. There is no EPD panel or waveform table on a computer, so the engine
 * only runs on the device; this keeps the interface so the render bench and app tests still link (only the release
 * on leaving the reader is reached today).
 *
 * 冻结：只在电脑上跑，不做任何绘制。/ Frozen: host-only; draws nothing.
 */
#include "e0470_page_turn.h"

static int s_tick_us = E0470_TURN_DEFAULT_TICK_US;

const char* e0470_turn_dir_name(e0470_turn_dir_t dir) {
    switch (dir) {
    case E0470_TURN_LTR: return "ltr";
    case E0470_TURN_RTL: return "rtl";
    case E0470_TURN_TTB: return "ttb";
    default: return "btt";
    }
}

void e0470_page_turn_set_tick_us(int us) { s_tick_us = us > 0 ? us : E0470_TURN_DEFAULT_TICK_US; }
int e0470_page_turn_tick_us(void) { return s_tick_us; }
void e0470_page_turn_release(void) {}

enum EpdDrawError e0470_page_turn(EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir) {
    (void)hl;
    (void)area;
    (void)dir;
    return EPD_DRAW_NO_PHASES_AVAILABLE;
}

enum EpdDrawError e0470_page_turn_with_waveform(EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir,
                                               const EpdWaveform* waveform, unsigned bands) {
    (void)hl;
    (void)area;
    (void)dir;
    (void)waveform;
    (void)bands;
    return EPD_DRAW_NO_PHASES_AVAILABLE;
}

enum EpdDrawError e0470_page_turn_with_waveform_compact(EpdiyHighlevelState* hl, EpdRect area, e0470_turn_dir_t dir,
                                                       const EpdWaveform* waveform, unsigned bands) {
    return e0470_page_turn_with_waveform(hl, area, dir, waveform, bands);
}

enum EpdDrawError e0470_update_regions(EpdiyHighlevelState* hl, EpdRect area, EpdRect strong_area,
                                       const EpdWaveform* soft_waveform, const EpdWaveform* strong_waveform,
                                       enum EpdDrawMode strong_mode) {
    (void)hl;
    (void)area;
    (void)strong_area;
    (void)soft_waveform;
    (void)strong_waveform;
    (void)strong_mode;
    return EPD_DRAW_NO_PHASES_AVAILABLE;
}
