// SPDX-FileCopyrightText: 2026 Treader contributors
// SPDX-License-Identifier: Apache-2.0
//
// 中文：阅读书签存储的主机测试。在仓库根运行（带 -include tools/render/host_fs.h，看 build/sdcard/）。
// English: Host test for reading bookmark storage. Run from the repository root (with -include
// tools/render/host_fs.h, which maps /sdcard to build/sdcard/).
#include <stdio.h>
#include <string.h>

#include "tos_read_marks.h"

static int failed;
#define CHECK(c)                                                        \
    do {                                                                \
        if (!(c)) {                                                     \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);          \
            failed++;                                                   \
        } else {                                                        \
            printf("ok %s\n", #c);                                      \
        }                                                               \
    } while (0)

int main(void) {
    const char* a = "/sdcard/books/bookmark_test_a.txt";
    const char* b = "/sdcard/books/bookmark_test_b.txt";
    tos_read_mark_t in[4] = {{2, 100}, {3, 900}, {4095u, 123456u}, {0, 0}};
    tos_read_mark_t out[8];

    tos_read_marks_forget(a);
    tos_read_marks_forget(b);
    CHECK(tos_read_marks_load(a, out, 8) == 0);
    CHECK(tos_read_marks_save(a, in, 3));
    CHECK(tos_read_marks_load(a, out, 8) == 3);
    CHECK(out[0].chapter == 2 && out[0].offset == 100);
    CHECK(out[1].chapter == 3 && out[1].offset == 900);
    CHECK(out[2].chapter == 4095u && out[2].offset == 123456u);
    CHECK(tos_read_marks_load(b, out, 8) == 0);
    CHECK(tos_read_marks_load(a, out, 2) == 2);
    CHECK(tos_read_marks_save(a, in, 2));
    CHECK(tos_read_marks_load(a, out, 8) == 2);
    CHECK(tos_read_marks_save(b, in, 1));
    CHECK(tos_read_marks_load(b, out, 8) == 1 && out[0].chapter == 2);
    tos_read_marks_forget(a);
    CHECK(tos_read_marks_load(a, out, 8) == 0);
    CHECK(tos_read_marks_load(b, out, 8) == 1);
    CHECK(!tos_read_marks_save(a, in, TOS_READ_MARKS_MAX + 1));
    CHECK(tos_read_marks_save(a, NULL, 0));
    CHECK(tos_read_marks_load(a, out, 8) == 0);
    tos_read_marks_forget(b);

    printf("%s (%d failure%s)\n", failed ? "FAILED" : "PASSED", failed, failed == 1 ? "" : "s");
    return failed ? 1 : 0;
}
