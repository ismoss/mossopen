/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：锁屏壁纸的整屏缓存（照 Treader 的 book_screen）。设壁纸时（和开机发现缓存不在时）把原图解码、等比铺满
 * 整屏（多出的边从中间裁掉）、误差扩散抖动成 16 级灰度，一行一行写进 TF 卡 TreaderOS/wallpaper.tws（文件头记原图
 * 路径、大小和修改时间），不占整屏大小的缓冲；锁屏只读这个文件画，不解码（锁屏时应用已停、内存最紧）。
 *
 * English: The full-screen cache for the lock wallpaper (after Treader's book_screen). Setting a wallpaper (and a
 * boot that finds the cache missing) decodes the picture, scales it to fill the screen keeping its proportions (the
 * overflow cropped from the middle), dithers it to 16 grays by error diffusion and writes it row by row as
 * TreaderOS/wallpaper.tws on the TF card (the header records the source path, size and mtime), with no
 * full-screen buffer; locking only reads that file, never decodes (the app is stopped and memory is tightest then).
 *
 * 冻结：只写 TF 卡，不写 flash；不改原图。/ Frozen: writes the TF card only, never flash; never touches the source.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "book_image.h"
#include "epdiy.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "tos_ui.h"
#include "tos_ui_priv.h"

static const char* TAG = "tos_wall";

#define WALL_FILE "/sdcard/TreaderOS/wallpaper.tws"
// 桌面背景另存一份，格式一样。/ The desktop background keeps its own cache in the same format.
#define DESK_FILE "/sdcard/TreaderOS/desktop.tws"

#ifndef ESP_PLATFORM
// 只给主机测试：上次是不是边解边写成的；设了 skip 就直接走整屏缓冲（用来对比两条路写出的文件一样）。/ Host tests
// only: whether the last build was written while decoding; skip goes straight to the full-screen buffer (to compare
// that both paths write the same file).
bool tos_wall_last_streamed, tos_wall_skip_stream;
#define SKIP_STREAM tos_wall_skip_stream
#else
#define SKIP_STREAM false
#endif
#define PSRAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

typedef struct {
    char magic[4];          // "TWS1"
    uint32_t src_size;
    uint32_t src_mtime;
    uint16_t w, h;
    char src[240];          // 原图路径 / Source path
} wall_head_t;

// 取原图第 y 行：整张缓冲区里直接算，边解边写时从滚动缓冲里拿。/ Fetch source row y: computed in a whole-image
// buffer, taken from the rolling buffer when writing while decoding.
typedef const uint8_t* (*row_fn)(const void* ctx, int y);

typedef struct {
    const uint8_t* px;
    int w;
} whole_t;

static const uint8_t* whole_row(const void* ctx, int y) {
    const whole_t* g = ctx;
    return g->px + (size_t)y * g->w;
}

// 铺满 dw×dh 时第 y 行要原图的哪几行（含两端）：和 fill_row 同一套算法。/ The source rows (inclusive) that row y needs
// when filling dw x dh: the same arithmetic as fill_row.
static void src_span(int sw, int sh, int dw, int dh, int y, int* lo, int* hi) {
    const float sx = (float)dw / sw, sy = (float)dh / sh;
    const float s = sx > sy ? sx : sy;
    const float oy = (sh - dh / s) / 2;
    if (s > 1.0f) {
        float fy = oy + (y + 0.5f) / s - 0.5f;
        if (fy < 0) fy = 0;
        const int y0 = (int)fy;
        *lo = y0;
        *hi = y0 + 1 < sh ? y0 + 1 : y0;
        return;
    }
    int y0 = (int)(oy + y / s), y1 = (int)(oy + (y + 1) / s);
    if (y1 <= y0) y1 = y0 + 1;
    if (y1 > sh) y1 = sh;
    if (y0 >= sh) y0 = sh - 1;
    *lo = y0;
    *hi = y1 - 1 > y0 ? y1 - 1 : y0;
}

// 铺满 dw×dh 时第 y 行（从中间裁；放大双线性，缩小取平均）。/ Row y when filling dw x dh (cropped from the middle;
// bilinear when enlarging, averaged when shrinking).
static void fill_row(row_fn get, const void* ctx, int sw, int sh, int dw, int dh, int y, uint8_t* out) {
    const float sx = (float)dw / sw, sy = (float)dh / sh;
    const float s = sx > sy ? sx : sy;
    const float ox = (sw - dw / s) / 2, oy = (sh - dh / s) / 2;
    if (s > 1.0f) {
        float fy = oy + (y + 0.5f) / s - 0.5f;
        if (fy < 0) fy = 0;
        const int y0 = (int)fy, y1 = y0 + 1 < sh ? y0 + 1 : y0;
        const float wy = fy - y0;
        const uint8_t* r0 = get(ctx, y0);
        const uint8_t* r1 = get(ctx, y1);
        for (int x = 0; x < dw; x++) {
            float fx = ox + (x + 0.5f) / s - 0.5f;
            if (fx < 0) fx = 0;
            const int x0 = (int)fx, x1 = x0 + 1 < sw ? x0 + 1 : x0;
            const float wx = fx - x0;
            const float top = r0[x0] * (1 - wx) + r0[x1] * wx;
            const float bot = r1[x0] * (1 - wx) + r1[x1] * wx;
            out[x] = (uint8_t)(top * (1 - wy) + bot * wy + 0.5f);
        }
        return;
    }
    int y0 = (int)(oy + y / s), y1 = (int)(oy + (y + 1) / s);
    if (y1 <= y0) y1 = y0 + 1;
    if (y1 > sh) y1 = sh;
    if (y0 >= sh) y0 = sh - 1;
    for (int x = 0; x < dw; x++) {
        int x0 = (int)(ox + x / s), x1 = (int)(ox + (x + 1) / s);
        if (x1 <= x0) x1 = x0 + 1;
        if (x1 > sw) x1 = sw;
        if (x0 >= sw) x0 = sw - 1;
        uint32_t sum = 0, cnt = 0;
        for (int yy = y0; yy < y1; yy++) {
            const uint8_t* r = get(ctx, yy);
            for (int xx = x0; xx < x1; xx++) {
                sum += r[xx];
                cnt++;
            }
        }
        out[x] = (uint8_t)(cnt ? sum / cnt : 255);
    }
}

// 一行 Floyd–Steinberg 抖动到 16 级，两个像素一个字节；cur 是这一行累积的误差，next 收下一行的。/ One row of
// Floyd-Steinberg dithering to 16 levels, two pixels per byte; cur holds this row's carried error, next gathers the
// next row's.
static void dither_row(const uint8_t* row, int w, int16_t* cur, int16_t* next, uint8_t* packed) {
    memset(next - 1, 0, ((size_t)w + 2) * sizeof(int16_t));
    memset(packed, 0, (size_t)w / 2);
    for (int x = 0; x < w; x++) {
        int v = row[x] + cur[x] / 16;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        const int q = (v * 15 + 127) / 255;
        const int e = v - q * 17;
        cur[x + 1] += (int16_t)(e * 7);
        next[x - 1] += (int16_t)(e * 3);
        next[x] += (int16_t)(e * 5);
        next[x + 1] += (int16_t)e;
        uint8_t* b = &packed[x / 2];
        *b = (x & 1) ? (uint8_t)((*b & 0xF0) | q) : (uint8_t)((q << 4) | (*b & 0x0F));
    }
}

// 边解边收像素：第一次拿到输出大小时要缓冲区，要不到就记下、后面的点都丢掉。/ Collect pixels while decoding: the
// buffer is allocated once the output size is first known; without it, note that and drop the rest.
typedef struct {
    uint8_t* px;
    unsigned w, h;
    bool oom;
} sink_t;

static void sink_put(void* user, unsigned x, unsigned y, uint8_t v, unsigned w, unsigned h) {
    sink_t* s = user;
    if (!s->px && !s->oom) {
        s->px = book_image_big_alloc((size_t)w * h);
        if (!s->px) {
            s->oom = true;
            return;
        }
        memset(s->px, 255, (size_t)w * h);
        s->w = w;
        s->h = h;
    }
    if (s->px && x < s->w && y < s->h) s->px[(size_t)y * s->w + x] = v;
}

static uint8_t* read_all(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    // 解码器只收 8 MB 以内（同看图）。/ The decoder takes at most 8 MB (as the viewer does).
    uint8_t* data = n > 0 && n <= 8 * 1024 * 1024 ?heap_caps_malloc((size_t)n, PSRAM) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        heap_caps_free(data);
        data = NULL;
    }
    fclose(f);
    *len = data ? (size_t)n : 0;
    return data;
}

// 缓存还对得上这张图吗；对得上就把文件停在像素开头交回去。/ Does the cache still match this picture? If so, return the
// file positioned at the pixels.
static FILE* open_cache(const char* file, const char* path, int w, int h) {
    struct stat st;
    if (!path || !path[0] || stat(path, &st) != 0) return NULL;
    FILE* f = fopen(file, "rb");
    if (!f) return NULL;
    wall_head_t head;
    const bool ok = fread(&head, sizeof(head), 1, f) == 1 && !memcmp(head.magic, "TWS1", 4) &&
                    head.src_size == (uint32_t)st.st_size && head.src_mtime == (uint32_t)st.st_mtime &&
                    head.w == w && head.h == h && !strncmp(head.src, path, sizeof(head.src) - 1);
    if (!ok) {
        fclose(f);
        return NULL;
    }
    return f;
}

/* ---- 写缓存文件 / Writing the cache file ---- */

// 一行一行铺满、抖动、写文件：只多要一行灰度、两行误差和一行输出。/ Fill, dither and write row by row: only one
// gray row, two error rows and one output row on top.
typedef struct {
    const char* file;   // 缓存文件 / The cache file
    FILE* out;
    uint8_t* row;
    uint8_t* packed;
    int16_t* err;
    int16_t *cur, *next;
    int W, H, y;   // y：下一行要写的屏幕行 / y: the next screen row to write
    bool ok;
} writer_t;

static bool writer_open(writer_t* wr, const char* file, const char* path, const struct stat* st, int W, int H) {
    *wr = (writer_t){.file = file, .W = W, .H = H};
    wr->row = heap_caps_malloc((size_t)W, PSRAM);
    wr->packed = wr->row ? heap_caps_malloc((size_t)W / 2, PSRAM) : NULL;
    wr->err = wr->packed ? heap_caps_calloc(2 * ((size_t)W + 2), sizeof(int16_t), PSRAM) : NULL;
    if (wr->err) {
        mkdir("/sdcard/TreaderOS", 0755);
        wall_head_t head = {.magic = {'T', 'W', 'S', '1'}, .src_size = (uint32_t)st->st_size,
                            .src_mtime = (uint32_t)st->st_mtime, .w = (uint16_t)W, .h = (uint16_t)H};
        snprintf(head.src, sizeof(head.src), "%s", path);
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%s.tmp", file);
        wr->out = fopen(tmp, "wb");
        wr->ok = wr->out && fwrite(&head, sizeof(head), 1, wr->out) == 1;
    }
    wr->cur = wr->err ? wr->err + 1 : NULL;
    wr->next = wr->err ? wr->err + W + 3 : NULL;
    return wr->ok;
}

static void writer_row(writer_t* wr, row_fn get, const void* ctx, int sw, int sh) {
    if (!wr->ok || wr->y >= wr->H) return;
    fill_row(get, ctx, sw, sh, wr->W, wr->H, wr->y, wr->row);
    dither_row(wr->row, wr->W, wr->cur, wr->next, wr->packed);
    wr->ok = fwrite(wr->packed, 1, (size_t)wr->W / 2, wr->out) == (size_t)wr->W / 2;
    int16_t* t = wr->cur;
    wr->cur = wr->next;
    wr->next = t;
    wr->y++;
}

// 收尾：keep 为真且整屏都写好才换上新缓存，否则删掉临时文件、旧缓存不动。/ Finish: the new cache replaces the old
// one only when keep is set and every row was written; otherwise the temporary file goes and the old cache stays.
static bool writer_close(writer_t* wr, bool keep) {
    bool ok = keep && wr->ok && wr->y == wr->H;
    if (wr->out) ok = fclose(wr->out) == 0 && ok;
    heap_caps_free(wr->row);
    heap_caps_free(wr->packed);
    heap_caps_free(wr->err);
    if (wr->out) {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%s.tmp", wr->file);
        if (ok) {
            remove(wr->file);
            ok = rename(tmp, wr->file) == 0;
        }
        if (!ok) remove(tmp);
    }
    *wr = (writer_t){0};
    return ok;
}

/* ---- 边解边写 / Writing while decoding ---- */

// 普通 JPEG 按 MCU 一块块吐像素：一排块写完，往下那几行原图就齐了，够铺满的屏幕行马上抖动写进文件。只留最近
// RING_ROWS 行原图（一排块放大后最多 32 行，加上铺满要的上下两行），不要整屏缓冲：应用开着时 PSRAM 很少有一大块连续
// 空闲。/ Baseline JPEG hands out pixels one MCU block at a time: once a block row is done, the source rows it covers
// are complete and every screen row they are enough for is dithered and written at once. Only the latest RING_ROWS
// source rows are kept (one block row is at most 32 rows after enlarging, plus the two the fill needs), with no
// full-screen buffer: while an app runs, PSRAM rarely has one large free block.
#define RING_ROWS 96

typedef struct {
    writer_t* wr;
    uint8_t* ring;      // RING_ROWS 行原图，第 y 行在 y % RING_ROWS / RING_ROWS source rows, row y at y % RING_ROWS
    uint16_t* count;    // 每行原图已经收到几个点 / Pixels received per source row
    int sw, sh;
    int done;           // 从 0 起已经齐了的原图行数 / Source rows complete from 0
    bool bad;           // 内存不够、超出滚动范围或写失败 / Out of memory, outside the rolling window or a write failed
    const char* file;
    const char* path;   // 收到第一个点才开文件（PNG 这类不碰卡）/ The file opens on the first pixel (PNG and the like
    const struct stat* st;  // never touch the card)
    int W, H;
} stream_t;

static const uint8_t* ring_row(const void* ctx, int y) {
    const stream_t* s = ctx;
    return s->ring + (size_t)(y % RING_ROWS) * s->sw;
}

// 还要用到的最上面一行原图；屏幕行都写完了就是 sh。/ The topmost source row still needed; sh once every screen row
// is written.
static int stream_base(const stream_t* s) {
    if (s->wr->y >= s->wr->H) return s->sh;
    int lo, hi;
    src_span(s->sw, s->sh, s->wr->W, s->wr->H, s->wr->y, &lo, &hi);
    return lo;
}

// 把原图已经够用的屏幕行都写出去。/ Write every screen row the complete source rows are enough for.
static void stream_drain(stream_t* s) {
    while (s->wr->ok && s->wr->y < s->wr->H) {
        int lo, hi;
        src_span(s->sw, s->sh, s->wr->W, s->wr->H, s->wr->y, &lo, &hi);
        if (hi >= s->done) break;
        writer_row(s->wr, ring_row, s, s->sw, s->sh);
    }
    if (!s->wr->ok) s->bad = true;
}

static void stream_put(void* user, unsigned x, unsigned y, uint8_t v, unsigned w, unsigned h) {
    stream_t* s = user;
    if (s->bad) return;
    if (!s->ring) {
        s->sw = (int)w;
        s->sh = (int)h;
        s->ring = heap_caps_malloc((size_t)w * RING_ROWS, PSRAM);
        s->count = s->ring ? heap_caps_calloc(h, sizeof(uint16_t), PSRAM) : NULL;
        if (!s->count || w > 65535 || !writer_open(s->wr, s->file, s->path, s->st, s->W, s->H)) {
            s->bad = true;
            return;
        }
    }
    if ((int)w != s->sw || (int)h != s->sh || x >= w || y >= h) {
        s->bad = true;
        return;
    }
    // 上面裁掉的、已经用完的行只记数不存；太靠下的放不进滚动范围就算失败。/ Rows cropped off the top or already used
    // are counted but not stored; a row too far down for the rolling window fails.
    const int base = stream_base(s);
    if ((int)y >= base + RING_ROWS) {
        s->bad = true;
        return;
    }
    if ((int)y >= base) {
        uint8_t* r = s->ring + (size_t)(y % RING_ROWS) * w;
        if (!s->count[y]) memset(r, 255, w);
        r[x] = v;
    }
    if (++s->count[y] != w) return;
    while (s->done < s->sh && s->count[s->done] >= s->sw) s->done++;
    stream_drain(s);
}

// 边解边写整张；成功时缓存已经写好。PNG、渐进 JPEG 和超出滚动范围的返回 false，什么也没换。/ Decode and write the
// whole picture in one pass; on success the cache is written. PNG, progressive JPEG and anything outside the rolling
// window return false with nothing replaced.
static bool build_streamed(const char* file, const uint8_t* data, size_t len, const char* path, const struct stat* st, int W,
                           int H) {
    writer_t wr = {0};
    stream_t s = {.wr = &wr, .file = file, .path = path, .st = st, .W = W, .H = H};
    uint16_t w = 0, h = 0;
    bool ok = book_image_draw_cover(data, len, (unsigned)W, (unsigned)H, stream_put, &s, &w, &h) && w && h && s.ring &&
              !s.bad && w == s.sw && h == s.sh;
    if (ok) {
        // 解码器没碰到的行（不该有）当白的：还在滚动范围里才补，不然算失败。/ Rows the decoder never touched (there
        // should be none) count as white, filled only while still inside the rolling window, otherwise it fails.
        const int base = stream_base(&s);
        for (int r = s.done > base ? s.done : base; ok && r < s.sh; r++) {
            if (s.count[r]) continue;
            if (r >= base + RING_ROWS) ok = false;
            else memset(s.ring + (size_t)(r % RING_ROWS) * s.sw, 255, (size_t)s.sw);
        }
        if (ok) {
            s.done = s.sh;
            stream_drain(&s);
            ok = !s.bad;
        }
    }
    if (!ok && data) ESP_LOGI(TAG, "wallpaper %s: not streamed (%s)", path,
                              s.bad ? (wr.out ? "outside the rolling rows or a write failed" : "no memory or card")
                                    : s.ring ? book_image_last_error() : "not a baseline JPEG");
    heap_caps_free(s.ring);
    heap_caps_free(s.count);
#ifndef ESP_PLATFORM
    tos_wall_last_streamed = ok;
#endif
    return writer_close(&wr, ok);
}

// 整张图在内存里时一次写完。/ Write it all at once when the whole picture is in memory.
static bool build_whole(const char* file, const uint8_t* gray, int w, int h, const char* path, const struct stat* st, int W,
                        int H) {
    writer_t wr;
    const whole_t g = {gray, w};
    if (writer_open(&wr, file, path, st, W, H))
        for (int y = 0; y < H; y++) writer_row(&wr, whole_row, &g, w, h);
    return writer_close(&wr, true);
}

// force：不看缓存头对不对得上，照样重做（应用覆盖了同一张图，大小和修改时间可能都没变）。/ force: rebuild even when the
// cache header still matches (an app overwrote the same picture, possibly with the same size and mtime).
static bool wallpaper_build(const char* file, const char* path, bool force) {
    const int W = tui_w(), H = tui_h();
    FILE* hit = force ? NULL : open_cache(file, path, W, H);
    if (hit) {
        fclose(hit);
        return true;
    }
    struct stat st;
    if (!path || !path[0] || stat(path, &st) != 0) return false;
    size_t len = 0;
    uint8_t* data = read_all(path, &len);
    // 普通 JPEG 边解边写，只要几十行的滚动缓冲（应用开着、在看图时都很少有一大块连续 PSRAM）。不行再收进整屏大小的
    // 缓冲区（公共 PSRAM 不够就借应用区）；PNG、渐进 JPEG 只能整张解码，失败就放掉缩略图缓存再试一次。/ Baseline JPEG
    // is written while decoding with only a few dozen rolling rows (one large free PSRAM block is rare while an app
    // runs or a picture is open). Failing that it is collected into a full-screen buffer (borrowed from the app area
    // when common PSRAM falls short); PNG and progressive JPEG can only decode whole, retrying once after freeing the
    // thumbnail cache.
    bool ok = data && !SKIP_STREAM && build_streamed(file, data, len, path, &st, W, H);
    if (!ok && data) {
        uint8_t* gray = NULL;
        uint16_t w = 0, h = 0;
        bool borrowed = false;
        sink_t sk = {0};
        bool got = book_image_draw_cover(data, len, (unsigned)W, (unsigned)H, sink_put, &sk, &w, &h) && w && h &&
                   sk.px && sk.w == w && sk.h == h;
        if (got) {
            gray = sk.px;
            borrowed = true;
        } else {
            book_image_big_free(sk.px);
            got = book_image_decode_fit(data, len, (unsigned)W, (unsigned)H, true, &gray, &w, &h) && w && h;
            if (!got) {
                free(gray);
                gray = NULL;
                ticon_flush_thumbs();
                got = book_image_decode_fit(data, len, (unsigned)W, (unsigned)H, true, &gray, &w, &h) && w && h;
            }
        }
        if (!got) ESP_LOGW(TAG, "wallpaper %s: cannot decode (%s)", path, book_image_last_error());
        ok = got && build_whole(file, gray, w, h, path, &st, W, H);
        if (borrowed) book_image_big_free(gray);
        else free(gray);
    }
    heap_caps_free(data);
    ESP_LOGI(TAG, "wallpaper %s: %s", path, ok ? "cached" : "failed");
    return ok;
}

bool tos_ui_wallpaper_build(const char* path) { return wallpaper_build(WALL_FILE, path, false); }

bool tos_ui_wallpaper_rebuild(const char* path) { return wallpaper_build(WALL_FILE, path, true); }

bool tos_ui_desktop_build(const char* path) { return wallpaper_build(DESK_FILE, path, false); }

bool tos_ui_desktop_rebuild(const char* path) { return wallpaper_build(DESK_FILE, path, true); }

// 画壁纸时顺手记下每 32×32 格的平均亮度，锁屏文字按底下的亮度选黑字白边或白字黑边（照 Treader 的锁屏）。
// While drawing, the average brightness of each 32x32 cell is noted, so lock text picks black on a white outline or
// white on a black outline from what lies beneath (as Treader's lock screen does).
#define LUM_CELL 32
#define LUM_W 32
#define LUM_H 40
static uint8_t s_lum[LUM_H][LUM_W];
static bool s_lum_ok;

int tos_ui_wallpaper_lum(int x0, int y0, int x1, int y1) {
    if (!s_lum_ok) return -1;
    const int c0 = x0 < 0 ? 0 : x0 / LUM_CELL, r0 = y0 < 0 ? 0 : y0 / LUM_CELL;
    const int c1 = (x1 - 1) / LUM_CELL, r1 = (y1 - 1) / LUM_CELL;
    uint32_t sum = 0, n = 0;
    for (int r = r0; r <= r1 && r < LUM_H; r++)
        for (int c = c0; c <= c1 && c < LUM_W; c++) {
            sum += s_lum[r][c];
            n++;
        }
    return n ? (int)(sum / n) : -1;
}

// 把缓存画进帧缓冲；lum 为真时顺手记下各格亮度（锁屏用）。/ Draw a cache into the framebuffer; with lum, note each
// cell's brightness on the way (for the lock screen).
static bool draw_cache(const char* file, const char* path, bool lum) {
    if (lum) s_lum_ok = false;
    const int W = tui_w(), H = tui_h();
    // 只画缓存，不解码：锁屏时内存最紧，解码放在设壁纸和开机时。/ Draw the cache only, never decode: memory is
    // tightest when locking, so decoding happens when setting the wallpaper and at boot.
    FILE* f = open_cache(file, path, W, H);
    if (!f) {
        ESP_LOGW(TAG, "wallpaper %s: no cache", path ? path : "");
        return false;
    }
    // 一次读 32 行画，不占一整块整屏内存。/ Read and draw 32 rows at a time, without a whole-screen buffer.
    const int rows = LUM_CELL;
    const size_t stride = (size_t)W / 2;
    uint8_t* buf = heap_caps_malloc(stride * rows, PSRAM);
    bool ok = buf != NULL;
    uint8_t* fb = tui_fb();
    // 面板是倒置竖屏、尺寸对得上才直接写，否则照旧用 epd_draw_pixel。/ Write directly only when the panel is inverted
    // portrait with matching sizes; otherwise use epd_draw_pixel as before.
    const bool direct = epd_get_rotation() == EPD_ROT_INVERTED_PORTRAIT && epd_height() == W && epd_width() == H;
    uint32_t sums[LUM_W];
    for (int y = 0; ok && y < H; y += rows) {
        memset(sums, 0, sizeof(sums));
        const int n = y + rows <= H ? rows : H - y;
        if (fread(buf, 1, stride * n, f) != stride * n) {
            ok = false;
            break;
        }
        for (int r = 0; r < n; r++) {
            const uint8_t* row = buf + stride * r;
            for (int x = 0; x < W; x += 2) {
                const uint8_t b = row[x / 2];
                if (!direct) {
                    epd_draw_pixel(x, y + r, (uint8_t)((b >> 4) * 17), fb);
                    epd_draw_pixel(x + 1, y + r, (uint8_t)((b & 0x0F) * 17), fb);
                }
                if (x / LUM_CELL < LUM_W) sums[x / LUM_CELL] += ((b >> 4) + (b & 0x0F)) * 17;
            }
        }
        // 倒置竖屏时按面板内存的顺序写：界面上同一列的点在面板上是同一行里挨着的，两行凑一个字节直接写，比一个点一个点
        // 调 epd_draw_pixel 快得多（那样几乎每个点都要重新读一次 PSRAM）。/ In inverted portrait, write in panel memory
        // order: dots of one UI column sit next to each other in one panel row, so two rows make one byte written
        // directly, far faster than epd_draw_pixel dot by dot (which refetches PSRAM for nearly every dot).
        if (direct)
            for (int x = 0; x < W; x++) {
                uint8_t* line = fb + (size_t)(W - 1 - x) * (size_t)(H / 2) + (size_t)(y / 2);
                const int shift = (x & 1) ? 0 : 4;   // 缓存里偶数点在高四位 / Even dots are the high nibble in the cache
                for (int r = 0; r + 1 < n; r += 2) {
                    const uint8_t a = (buf[stride * r + x / 2] >> shift) & 0x0F;
                    const uint8_t c = (buf[stride * (r + 1) + x / 2] >> shift) & 0x0F;
                    line[r / 2] = (uint8_t)(a | (c << 4));
                }
                if (n & 1) {
                    const uint8_t a = (buf[stride * (n - 1) + x / 2] >> shift) & 0x0F;
                    uint8_t* b = line + (n - 1) / 2;
                    *b = (uint8_t)((*b & 0xF0) | a);
                }
            }
        // rows 等于 LUM_CELL，一批正好一行格子。/ rows equals LUM_CELL, so one batch is one row of cells.
        if (lum && y / LUM_CELL < LUM_H)
            for (int c = 0; c < LUM_W; c++) {
                const int cw = W - c * LUM_CELL < LUM_CELL ? W - c * LUM_CELL : LUM_CELL;
                const uint32_t cnt = cw > 0 ? (uint32_t)cw * n : 0;
                s_lum[y / LUM_CELL][c] = (uint8_t)(cnt ? sums[c] / cnt : 255);
            }
    }
    if (lum) s_lum_ok = ok;
    heap_caps_free(buf);
    fclose(f);
    return ok;
}

bool tos_ui_draw_wallpaper(const char* path) { return draw_cache(WALL_FILE, path, true); }

bool tos_ui_desktop_draw_into(const char* path, uint8_t* fb) {
    uint8_t* old = tui_swap_fb(fb);
    const bool ok = draw_cache(DESK_FILE, path, false);
    tui_swap_fb(old);
    return ok;
}
