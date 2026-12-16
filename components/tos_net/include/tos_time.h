/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：时间和时区（照 Treader 的 tr_time）：时区表、联网对时（SNTP）、手动设置。断电也走的时钟在板子上，由主循环
 * 经 tos_board 读写：开机时系统时间无效就从那里读回，对过时或手动设过就写回去。
 *
 * English: Time and time zones (after Treader's tr_time): the zone table, network sync (SNTP) and manual setting.
 * The clock that keeps running without power is on the board and the main loop reads and writes it through
 * tos_board: at boot it restores an invalid system time from there, and after a sync or a manual set writes it back.
 *
 * 冻结：时区和自动校时存在卡上 config.json，不写 NVS。
 * Frozen: the zone and the auto-time switch live in config.json on the card, never in NVS.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 时区个数。/ Number of zones.
int tos_time_zone_count(void);
/// 第 i 个时区的名字（如“北京、上海”）和偏移（如“UTC+8”）。/ The name (such as "北京、上海") and offset (such as
/// "UTC+8") of zone i.
const char* tos_time_zone_name(int i);
const char* tos_time_zone_offset(int i);

/// 按设置生效：时区（设好 TZ）和要不要联网对时。/ Apply the settings: the zone (sets TZ) and whether to sync online.
void tos_time_apply(int zone, bool auto_sync);

/// 系统时间有没有设过（晚于 2025-01-01）。/ Whether the system time has been set (after 2025-01-01).
bool tos_time_valid(void);

/// 手动设时间（按当前时区的本地时间）。之后 tos_time_take_changed() 会报一次，主循环把它写进板上的时钟。
/// Set the time by hand (local time in the current zone). tos_time_take_changed() then reports it once so the main
/// loop writes it to the board clock.
esp_err_t tos_time_set_local(int year, int month, int day, int hour, int minute);

/// 开着自动校时就对一次时（联网任务连上 Wi-Fi 后调），最多等 wait_ms。/ Sync once if auto time is on (the network
/// task calls it after joining Wi-Fi), waiting at most wait_ms.
void tos_time_sync_online(int wait_ms);

/// 立刻对一次时，不看自动校时开关（设置里“立即同步”用）；对上返回 true。/ Sync now regardless of the auto switch
/// (the “sync now” row in settings); true once the clock is valid.
bool tos_time_sync_now(int wait_ms);

/// 时间刚被改过（联网对时或手动设置）就返回 true，读走就清掉。/ True once after the time was changed (network sync or
/// manual set); cleared when read.
bool tos_time_take_changed(void);

#ifdef __cplusplus
}
#endif
