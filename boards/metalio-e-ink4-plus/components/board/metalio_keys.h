// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>
#define METALIO_KEYS_MASK 0x8300u
typedef struct {
    uint16_t last,candidate;
    int64_t candidate_at,power_at;
    bool tracking,power_short,power_long,valid;
    int8_t pages[8];
    unsigned head,count;
} metalio_keys_t;
static inline void metalio_keys_reset(metalio_keys_t* k,uint16_t input,int64_t now) {
    *k=(metalio_keys_t){.last=input,.candidate=input,.candidate_at=now,.valid=true};
}
static inline void metalio_keys_reset_unknown(metalio_keys_t* k,int64_t now) {
    *k=(metalio_keys_t){.candidate_at=now};
}
static inline void metalio_keys_sample(metalio_keys_t* k,uint16_t input,int64_t now) {
    if (!k->valid) { metalio_keys_reset(k,input,now); return; }
    const uint16_t mask=METALIO_KEYS_MASK;
    input &= mask;
    if (input != (k->candidate & mask)) { k->candidate=input; k->candidate_at=now; return; }
    if (now-k->candidate_at<30) return;
    const uint16_t pressed=k->last & ~input, released=~k->last & input;
    if (pressed & 0x8000) { k->tracking=true; k->power_at=now; }
    if (released & 0x8000) {
        if (k->tracking) {
            const int64_t held=now-k->power_at;
            if (held<1500) k->power_short=true;
            else if (held<3000) k->power_long=true;
        }
        k->tracking=false;
    }
    const int page=(pressed & 0x0200) ? 1 : (pressed & 0x0100) ? -1 : 0;
    if (page && k->count<8) { k->pages[(k->head+k->count)%8]=(int8_t)page; k->count++; }
    k->last=input;
}
static inline bool metalio_keys_needs_poll(const metalio_keys_t* k) {
    return !k->valid || (k->last&METALIO_KEYS_MASK)!=METALIO_KEYS_MASK ||
           ((k->candidate^k->last)&METALIO_KEYS_MASK)!=0;
}
// 共享 INT 卡低时没有新下降沿，仍需定时读取。/ An asserted shared IRQ has no new falling edge; keep polling it.
static inline unsigned metalio_keys_wait_ms(const metalio_keys_t* k,bool read_ok,bool irq_high) {
    return !read_ok || !irq_high || metalio_keys_needs_poll(k) ? 20 : 0;
}
static inline int metalio_keys_take_page(metalio_keys_t* k) {
    if (!k->count) return 0;
    const int page=k->pages[k->head]; k->head=(k->head+1)%8; k->count--; return page;
}
static inline bool metalio_keys_take_power(metalio_keys_t* k) {
    const bool power=k->power_short; k->power_short=false; return power;
}
static inline int metalio_keys_take_power_kind(metalio_keys_t* k) {
    const int kind=k->power_long?2:(k->power_short?1:0);
    k->power_short=false; k->power_long=false; return kind;
}
