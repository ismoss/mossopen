/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：SHA-256，只用于应用包内容哈希。/ English: SHA-256 for app package content hashes only.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sha256_t;

void sha256_init(sha256_t* s);
void sha256_update(sha256_t* s, const void* data, size_t len);
void sha256_final(sha256_t* s, uint8_t out[32]);
