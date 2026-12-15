/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：锁屏密码的保存与校验（见 lock_pin.h）。加盐哈希存 TF 卡 TreaderOS/lock_pin.txt，不存明文。
 *
 * English: lock-screen PIN storage and check (see lock_pin.h). A salted hash in
 * TreaderOS/lock_pin.txt on the TF card, never the PIN itself.
 */
#include "lock_pin.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_random.h"

#define LOCK_PIN_PATH "/sdcard/TreaderOS/lock_pin.txt"
#define LOCK_PIN_MAGIC 0x50494e31u
#define LOCK_PIN_ROUNDS 8192

typedef struct {
    uint32_t magic;
    uint32_t rounds;
    uint8_t salt[8];
    uint64_t digest;
} lock_pin_record_t;

static bool valid_pin(const char* p) {
    if (!p || strlen(p) != 4) return false;
    for (int i = 0; i < 4; i++)
        if (p[i] < '0' || p[i] > '9') return false;
    return true;
}

static uint64_t mix(uint64_t h, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t pin_digest(const char* pin, const uint8_t salt[8], uint32_t rounds) {
    uint64_t h = 1469598103934665603ull;
    h = mix(h, salt, 8);
    h = mix(h, pin, strlen(pin));
    for (uint32_t i = 0; i < rounds; i++) h = mix(h, &i, sizeof(i));
    return h;
}

static bool read_record(lock_pin_record_t* rec) {
    FILE* f = fopen(LOCK_PIN_PATH, "rb");
    if (!f) return false;
    const size_t n = fread(rec, 1, sizeof(*rec), f);
    fclose(f);
    if (n != sizeof(*rec)) return false;
    return rec->magic == LOCK_PIN_MAGIC && rec->rounds > 0 && rec->rounds <= 1000000;
}

bool tos_lock_pin_enabled(void) {
    lock_pin_record_t rec;
    return read_record(&rec);
}

bool tos_lock_pin_verify(const char* pin) {
    lock_pin_record_t rec;
    if (!read_record(&rec) || !valid_pin(pin)) return false;
    return pin_digest(pin, rec.salt, rec.rounds) == rec.digest;
}

bool tos_lock_pin_set(const char* old_pin, const char* new_pin) {
    const bool enabled = tos_lock_pin_enabled();
    if (enabled && (!old_pin || !tos_lock_pin_verify(old_pin))) return false;
    if (!new_pin || new_pin[0] == 0) {
        if (!enabled) return true;
        return remove(LOCK_PIN_PATH) == 0;
    }
    if (!valid_pin(new_pin)) return false;
    lock_pin_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic = LOCK_PIN_MAGIC;
    rec.rounds = LOCK_PIN_ROUNDS;
    for (int i = 0; i < 8; i++) rec.salt[i] = (uint8_t)(esp_random() & 0xff);
    rec.digest = pin_digest(new_pin, rec.salt, rec.rounds);
    mkdir("/sdcard/TreaderOS", 0777);
    FILE* f = fopen(LOCK_PIN_PATH, "wb");
    if (!f) return false;
    const bool ok = fwrite(&rec, 1, sizeof(rec), f) == sizeof(rec);
    fclose(f);
    return ok;
}
