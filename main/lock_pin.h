/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：锁屏密码（4 位数字）的保存与校验。密码不存明文，只存加盐哈希，文件在 TF 卡
 * TreaderOS/lock_pin.txt。不碰 NVS（tos_main.c 冻结：不读写 NVS）。
 *
 * English: storage and check for the 4-digit lock-screen PIN. Only a salted hash is kept, in
 * TreaderOS/lock_pin.txt on the TF card. No NVS here (tos_main.c is frozen: no NVS access).
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/// 是否设置了锁屏密码。/ Whether a lock-screen PIN is set.
bool tos_lock_pin_enabled(void);

/// 校验 4 位数字密码。未设置或读不到文件时返回 false。/ Check a 4-digit PIN. False when unset or unreadable.
bool tos_lock_pin_verify(const char* pin);

/// 设置、修改或清除锁屏密码：new_pin 为 NULL 或 "" 表示清除（要先验 old_pin，已设置时）。
/// 成功返回 true；旧密码不对、不是 4 位数字或写文件失败返回 false。
/// / Set, change or clear the PIN: new_pin NULL or "" clears (old_pin is checked when one is set).
/// True when it worked; a wrong old PIN, a non-4-digit PIN or a write failure return false.
bool tos_lock_pin_set(const char* old_pin, const char* new_pin);

#ifdef __cplusplus
}
#endif
