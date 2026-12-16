// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct {
    void* context;
    // Read both interrupt sources before clearing them; idle means shared line high after acknowledgement.
    bool (*read)(void*, bool* power, bool* motion, bool* idle);
    bool (*sleep)(void*);
    void (*delay)(void*, unsigned ms);
    // 单调毫秒，只给带时限的浅睡算截止时间。/ Monotonic milliseconds; only the timed sleep uses it for its deadline.
    int64_t (*now_ms)(void*);
} metalio_sleep_io_t;
typedef enum { METALIO_SLEEP_ERROR=-1, METALIO_WAKE_KEY=0, METALIO_WAKE_PICKUP=1, METALIO_WAKE_TIMEOUT=2 } metalio_wake_t;
// timeout_ms 为 0 时一直睡到按键或拿起；非 0 时到点返回 METALIO_WAKE_TIMEOUT（先浅后深用）。
// With timeout_ms 0 it sleeps until the key or a lift; otherwise it returns METALIO_WAKE_TIMEOUT when due (for the
// staged shutdown).
metalio_wake_t metalio_sleep_wait(const metalio_sleep_io_t* io, bool pickup, unsigned timeout_ms);

typedef struct {
    void* context;
    bool (*read)(void*, uint16_t* input);
    int64_t (*now_ms)(void*);
    void (*delay)(void*, unsigned ms);
} metalio_lock_io_t;
// 准备失败仍保持锁屏，只接受新的完整电源键短按。/ Failed preparation remains locked until a fresh short power press.
void metalio_sleep_poll_key(const metalio_lock_io_t* io);
