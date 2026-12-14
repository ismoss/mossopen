/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：阅读书签的持久化（一本书一个文件，存章号和章内字节偏移）。只管卡上文件的读写，不管界面。
 *
 * English: Persistence for reading bookmarks (one file per book; chapter and in-chapter byte offset). Card file I/O
 * only; no UI.
 *
 * 冻结：不改书，不碰应用数据；文件只在 /sdcard/TreaderOS/bookmarks/ 下。
 * Frozen: never touches books or app data; files live only under /sdcard/TreaderOS/bookmarks/.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define TOS_READ_MARKS_MAX 64

/// 一条书签：章号和章内字节偏移。/ One bookmark: chapter number and byte offset inside it.
typedef struct {
    uint32_t chapter;
    uint32_t offset;
} tos_read_mark_t;

/// 读这本书的书签；返回条数（0 = 没有或读不了）。/ Load this book's bookmarks; returns the count (0 if none).
int tos_read_marks_load(const char* book, tos_read_mark_t* out, int cap);
/// 存这本书的书签（覆盖旧文件，先写 .tmp 再改名）；返回是否成功。/ Save this book's bookmarks; true on success.
bool tos_read_marks_save(const char* book, const tos_read_mark_t* marks, int count);
/// 删掉这本书的书签文件（删书时用）。/ Remove this book's bookmark file (when the book is deleted).
void tos_read_marks_forget(const char* book);
