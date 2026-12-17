/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：把一张 GL16 表里中灰到中灰的转换柔和化，只交错最多两对反向脉冲，不改相数、动作数量、保持相或首尾驱动。
 * 照搬 mossread 的 display_soften_gray_pair；放在头文件里是因为两个板子的板级实现都要用，而板级组件互不引用。
 *
 * English: Soften mid-gray to mid-gray transitions in a GL16 table by interleaving at most two opposite pulse pairs,
 * preserving the phase and action counts, the holds and both endpoints. Ported from mossread's
 * display_soften_gray_pair; header-only because both board implementations need it and board components do not
 * reference each other.
 */

#pragma once

#include "e0470_epaper_waveform.h"

/// 在 data（16 级灰度 × 每相四像素的 LUT）里把 to←from 这一对中灰转换的两对反向脉冲换成相邻相位，压掉可见的
/// 突变。data 必须是 original 的一份可写副本；original 只读，用来找原来的相位序列。/ Interleave up to two opposite
/// pulse pairs of the to<-from transition inside data (a 16-level, four-pixels-per-phase LUT) so the visible step is
/// spread out. data must be a writable copy of original; original stays read-only and is only scanned for its phases.
static inline void tos_board_soften_gray_pair(uint8_t* data, const EpdWaveformPhases* original, int to, int from) {
    const int byte = from / 4, shift = 2 * (3 - from % 4);
    int first = -1, end = -1, prefix_action = 0, prefix_end = 0, prefix_count = 0;
    for (int phase = 0; phase < original->phases; ++phase) {
        const int action = e0470_phase_action(original, phase, to, from);
        if (action && first < 0) {
            first = phase;
            prefix_action = action;
        }
        if (action) end = phase;
        if (first >= 0 && action && action != prefix_action) {
            prefix_end = phase;
            break;
        }
        if (action) ++prefix_count;
    }
    // 末尾那个主动相也不动，首尾都保持原样。/ Keep the final active phase too; both ends stay as they were.
    for (int phase = original->phases - 1; phase >= 0; --phase)
        if (e0470_phase_action(original, phase, to, from)) {
            end = phase;
            break;
        }
    if (!prefix_end || prefix_count < 5 || (prefix_action != 1 && prefix_action != 2)) return;
    int moved = 0, opposite = prefix_end;
    for (int phase = prefix_end - 1; phase > first && moved < 2; --phase) {
        if (e0470_phase_action(original, phase, to, from) != prefix_action) continue;
        while (opposite < end && e0470_phase_action(original, opposite, to, from) != 3 - prefix_action) ++opposite;
        if (opposite >= end) break;
        data[(phase * 16 + to) * 4 + byte] =
            (uint8_t)((data[(phase * 16 + to) * 4 + byte] & ~(3u << shift)) | ((3 - prefix_action) << shift));
        data[(opposite * 16 + to) * 4 + byte] =
            (uint8_t)((data[(opposite * 16 + to) * 4 + byte] & ~(3u << shift)) | (prefix_action << shift));
        ++opposite;
        ++moved;
        // 两对交换之间隔开一相，避免把峰值整体平移成另一个突变。/ Separate the two swaps so the peak is spread out
        // rather than shifted.
        --phase;
    }
}
