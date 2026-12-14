/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：阅读书签的卡上文件：/sdcard/TreaderOS/bookmarks/<十六进制哈希>.bmk，一本书一个文件。文件头有书路径，防止
 * 同一哈希撞到别；后头是条数，每条两个 uint32（章、章内字节偏移）。
 *
 * English: The reading bookmarks' card files: one file per book at /sdcard/TreaderOS/bookmarks/<hex hash>.bmk. The
 * header carries the book path so a hash collision is caught; after it come the count and two uint32s per entry
 * (chapter, byte offset in the chapter).
 */
#include "tos_read_marks.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define MARK_DIR "/sdcard/TreaderOS/bookmarks"
#define MARK_MAGIC "TBK1"

static void mark_name(const char* book, char* out, size_t cap) {
    uint64_t h = 1469598103934665603ull;
    for (const char* p = book; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ull;
    snprintf(out, cap, MARK_DIR "/%016llx.bmk", (unsigned long long)h);
}

int tos_read_marks_load(const char* book, tos_read_mark_t* out, int cap) {
    if (!book || !*book || !out || cap <= 0) return 0;
    char name[96], path[512];
    mark_name(book, name, sizeof(name));
    FILE* f = fopen(name, "rb");
    if (!f) return 0;
    char magic[4];
    uint16_t n = 0;
    bool ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, MARK_MAGIC, 4) && fread(&n, 1, 2, f) == 2 && n;
    if (!ok || n >= sizeof(path)) {
        fclose(f);
        return 0;
    }
    if (fread(path, 1, n, f) != n) {
        fclose(f);
        return 0;
    }
    path[n] = 0;
    if (strcmp(path, book) != 0) {
        fclose(f);
        return 0;
    }
    uint16_t cnt = 0;
    int count = 0;
    if (fread(&cnt, 1, 2, f) == 2) {
        for (int i = 0; i < (int)cnt && i < cap; i++) {
            uint32_t v[2];
            if (fread(v, 1, sizeof(v), f) != sizeof(v)) break;
            out[count].chapter = v[0];
            out[count].offset = v[1];
            count++;
        }
    }
    fclose(f);
    return count;
}

bool tos_read_marks_save(const char* book, const tos_read_mark_t* marks, int count) {
    if (!book || !*book || count < 0 || count > TOS_READ_MARKS_MAX || (count && !marks)) return false;
    mkdir("/sdcard/TreaderOS", 0755);
    mkdir(MARK_DIR, 0755);
    char name[96], tmp[100];
    mark_name(book, name, sizeof(name));
    snprintf(tmp, sizeof(tmp), "%s.tmp", name);
    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    const size_t blen = strlen(book);
    bool ok = blen <= 0xFFFF && fwrite(MARK_MAGIC, 1, 4, f) == 4;
    const uint16_t n = (uint16_t)blen;
    if (ok) ok = fwrite(&n, 1, 2, f) == 2 && fwrite(book, 1, n, f) == n;
    const uint16_t c = (uint16_t)count;
    if (ok) ok = fwrite(&c, 1, 2, f) == 2;
    for (int i = 0; ok && i < count; i++) {
        const uint32_t v[2] = {marks[i].chapter, marks[i].offset};
        ok = fwrite(v, 1, sizeof(v), f) == sizeof(v);
    }
    if (fclose(f) != 0) ok = false;
    if (ok) {
        remove(name);
        ok = rename(tmp, name) == 0;
    }
    if (!ok) remove(tmp);
    return ok;
}

void tos_read_marks_forget(const char* book) {
    if (!book || !*book) return;
    char name[96];
    mark_name(book, name, sizeof(name));
    remove(name);
}
