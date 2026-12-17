/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：系统阅读页（原生组件 reader）。书本层（tos_book，从 Treader 搬来）负责解析和分页，这里只管整屏显示、翻页、
 * 工具条、目录和字号。点左边三分之一上一页，其余下一页，点中间一条出工具条；章首往前翻进上一章末页。
 * 每章先排到要显示的那一页，之后翻页时再一点点排完。EPUB 插图排在文字中间：排到一张图时只读文件头量大小，画哪一页
 * 才把这一页的图解成显示大小（别的页的图先放掉），解之前看 PSRAM 够不够，不够先解小一点再放大，还不够才画一个框，不会把
 * 内存用爆。
 *
 * English: The system reading page (native component reader). The book layer (tos_book, from Treader) parses and
 * paginates; this file only shows the full screen, turns pages and handles the toolbar, contents and font size. A tap
 * on the left third goes back, elsewhere forward, and a tap in the middle band opens the toolbar; turning back from a
 * chapter's first page opens the previous chapter's last. Each chapter is paginated up to the shown page first and the
 * rest a little at each turn. EPUB pictures sit inline in the text: pagination reads only an image's header for its
 * size, and drawing a page decodes just that page's pictures at display size (releasing other pages' first) after
 * checking PSRAM; when it is short the picture is decoded smaller and scaled up, and only failing that is a frame
 * drawn, so memory never runs out.
 *
 * 打开 .cbz 时是看漫画：一屏一张图，图按文件名的自然顺序排；每次只解当前这一页，铺满整屏（等比，小图放大），翻页和
 * 工具条同看书，位置是第几页。
 * Opening a .cbz shows a comic: one image per screen, images in natural file-name order; only the current page is
 * decoded, filling the screen (aspect kept, small images enlarged); turning and the toolbar work as for books and the
 * position is the page number.
 *
 * 看 pictures/ 里的图时按住：弹出菜单“删除 / 设为锁屏 / 设为桌面”，删除再确认一次；删了接着看下一张，删光了就关掉。
 * Holding a picture in pictures/ raises a menu (delete / set as wallpaper); delete asks once more, then shows the next
 * picture, closing once none is left.
 *
 * 打开时给了存图目录（应用的 ui.read saveTo）：漫画工具条多一个“存图”，把当前这张原样（不重新编码）存进去，文件名是
 * “包名-页码”。锁屏壁纸也借这里的铺满整屏画法（tread_draw_picture）。
 * With a save folder given at open (the app's ui.read saveTo), the comic toolbar gains "存图", which stores the current
 * image as it is (not re-encoded) under "<package>-<page>". The lock-screen wallpaper borrows the same fill-the-screen
 * drawing (tread_draw_picture).
 *
 * 冻结：不碰应用的数据，阅读位置只通过事件交给打开它的应用。
 * Frozen: never touches the app's data; the reading position reaches the opening app only through events.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ctype.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>

#include "book_image.h"
#include "book_jpegdec.h"
#include "book_layout.h"
#include "book_source.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "zip_reader.h"
#include "tos_i18n.h"
#include "tos_read_marks.h"
#include "tos_ui_priv.h"
#include "ttf_font.h"

static const char* TAG = "tos_read";

#define S(v) tui_S(v)
#define W tui_w()
#define H tui_h()

/* ---- 阅读方向 / Reading orientation ---- */

// 阅读方向不随书：竖屏、横屏·右、横屏·左三档，存在卡上，下次打开沿用。
// Reading orientation is global, not per book: portrait, landscape right and landscape left, kept on the card.
#define ROT_FILE "/sdcard/TreaderOS/reader.rot"
static int s_rot = EPD_ROT_INVERTED_PORTRAIT;

static bool rot_is_landscape(int rot) {
    return rot == EPD_ROT_LANDSCAPE || rot == EPD_ROT_INVERTED_LANDSCAPE;
}

static const char* rot_name(int rot) {
    switch (rot) {
        case EPD_ROT_INVERTED_LANDSCAPE: return T("横屏右");
        case EPD_ROT_LANDSCAPE: return T("横屏左");
        default: return T("竖屏");
    }
}

static void rot_load(void) {
    s_rot = EPD_ROT_INVERTED_PORTRAIT;
    FILE* f = fopen(ROT_FILE, "rb");
    if (!f) return;
    const int v = fgetc(f);
    fclose(f);
    if (v == EPD_ROT_INVERTED_LANDSCAPE || v == EPD_ROT_LANDSCAPE) s_rot = v;
}

static void rot_save(void) {
    FILE* f = fopen(ROT_FILE, "wb");
    if (!f) return;
    fputc(s_rot, f);
    fclose(f);
}

// UI 的宽高跟着面板旋转走；正文重排必须在改完宽高之后。
// The UI width/height follow the panel rotation; body re-layout must happen after the sizes change.
static void rot_dims(void) {
    tos_ui_init(tui_fb(), epd_rotated_display_width(), epd_rotated_display_height());
}

static void rot_restore_portrait(void) {
    s_rot = EPD_ROT_INVERTED_PORTRAIT;
    epd_set_rotation(EPD_ROT_INVERTED_PORTRAIT);
    rot_dims();
}

#define PX_MIN 18
#define PX_MAX 90   // 照 mossread 的字号范围 / Same range as mossread
#define TOC_ROWS 12
// 自动全刷间隔：翻这么多页整屏 GC16 一次清残影，0 是不强制；默认 15，由阅读设置改。
// Auto full-refresh interval: a full GC16 every this many turns to clear ghosting, 0 turns it off; 15 by default,
// changed from reading settings.
static int s_full_pages = 15;

typedef enum { V_PAGE, V_BAR, V_TOC, V_MENU, V_DELETE, V_TYPESET, V_MARKS } view_t;

/* ---- 排版样式（照 Treader）/ Typesetting style (after Treader) ---- */

// 六项：行距、段距、页边距三选一，首行缩进、下划线、空行二选一；所有书共用，存在卡上 TreaderOS/reader.cfg。
// Six settings: line spacing, paragraph spacing and margins pick one of three; first-line indent, underlines and
// blank lines one of two; shared by every book and kept on the card in TreaderOS/reader.cfg.
#define TYPESET_ROWS 6
#define STYLE_FILE "/sdcard/TreaderOS/reader.cfg"

/* ---- TXT 目录缓存 / TXT index cache ---- */

// 大 TXT 的目录存在 TF 卡 TreaderOS/txtidx/ 里，一本书一个文件（文件名是路径的哈希，文件里记着书的路径），同一本书再打开
// 就不用整本扫。最多留 IDX_KEEP 本，存新的时把最久没用的、原书已经不在的删掉；系统删书时也一起删。
// Big TXT indexes live in TreaderOS/txtidx/ on the TF card, one file per book (named by a hash of the path, with the
// book's path inside), so reopening a book skips the full scan. At most IDX_KEEP books are kept: saving a new one
// removes the longest unused and those whose book is gone, and deleting a book through the system removes its file
// too.
#define IDX_DIR "/sdcard/TreaderOS/txtidx"
#define IDX_KEEP 64
#define IDX_MAGIC "TXC1"

static void idx_name(const char* book, char* out, size_t cap) {
    uint64_t h = 1469598103934665603ull;
    for (const char* p = book; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ull;
    snprintf(out, cap, IDX_DIR "/%016llx.idx", (unsigned long long)h);
}

// 读文件头里的书路径。/ Read the book path from a file's header.
static bool idx_book_of(FILE* f, char* book, size_t cap) {
    char magic[4];
    uint16_t n = 0;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, IDX_MAGIC, 4) || fread(&n, 1, 2, f) != 2 || n >= cap) return false;
    if (fread(book, 1, n, f) != n) return false;
    book[n] = 0;
    return true;
}

static bool idx_load(const char* book, void* buf, size_t cap, size_t* len) {
    char name[96], path[300];
    idx_name(book, name, sizeof(name));
    FILE* f = fopen(name, "rb");
    if (!f) return false;
    bool ok = idx_book_of(f, path, sizeof(path)) && !strcmp(path, book);
    size_t n = 0;
    if (ok) {
        n = fread(buf, 1, cap, f);
        ok = n > 0 && n < cap;
    }
    fclose(f);
    if (ok) *len = n;
    return ok;
}

// 超过上限、原书不在了的删掉：先删原书不在的，还多就按修改时间删最旧的。/ Remove files over the limit and those whose
// book is gone: the gone ones first, then the oldest by modification time while still too many.
static void idx_prune(void) {
    DIR* d = opendir(IDX_DIR);
    if (!d) return;
    char oldest[300] = "";
    time_t oldest_t = 0;
    int count = 0;
    struct dirent* e;
    while ((e = readdir(d))) {
        const size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".idx")) continue;
        char name[300], path[300];
        snprintf(name, sizeof(name), IDX_DIR "/%s", e->d_name);
        FILE* f = fopen(name, "rb");
        const bool ok = f && idx_book_of(f, path, sizeof(path));
        if (f) fclose(f);
        struct stat st;
        if (!ok || stat(path, &st) != 0) {
            remove(name);
            continue;
        }
        count++;
        if (stat(name, &st) == 0 && (!oldest[0] || st.st_mtime < oldest_t)) {
            oldest_t = st.st_mtime;
            snprintf(oldest, sizeof(oldest), "%s", name);
        }
    }
    closedir(d);
    if (count > IDX_KEEP && oldest[0]) remove(oldest);
}

static void idx_save(const char* book, const void* buf, size_t len) {
    mkdir("/sdcard/TreaderOS", 0755);
    mkdir(IDX_DIR, 0755);
    char name[96], tmp[100];
    idx_name(book, name, sizeof(name));
    snprintf(tmp, sizeof(tmp), "%s.tmp", name);
    FILE* f = fopen(tmp, "wb");
    if (!f) return;
    const uint16_t n = (uint16_t)strlen(book);
    bool ok = fwrite(IDX_MAGIC, 1, 4, f) == 4 && fwrite(&n, 1, 2, f) == 2 && fwrite(book, 1, n, f) == n &&
              fwrite(buf, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    remove(name);
    if (!ok || rename(tmp, name) != 0) {
        remove(tmp);
        return;
    }
    idx_prune();
}

void tos_ui_read_index_forget(const char* book) {
    if (!book) return;
    char name[96];
    idx_name(book, name, sizeof(name));
    remove(name);
    tos_read_marks_forget(book);
}

void tos_ui_read_index_sweep(void) { idx_prune(); }

static void idx_store_on(void) {
    static const book_index_store_t store = {.load = idx_load, .save = idx_save};
    book_set_index_store(&store);
}
static const int LINE_PCT[3] = {130, 150, 180};
static const int MARGIN_PX[3] = {24, 40, 64};
static int s_style[TYPESET_ROWS] = {1, 1, 1, 1, 0, 0};   // 行距 段距 边距 缩进 下划线 空行 / line para margin indent underline blank

static void style_load(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    FILE* f = fopen(STYLE_FILE, "r");
    if (!f) return;
    int v[TYPESET_ROWS];
    if (fscanf(f, "%d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == TYPESET_ROWS)
        for (int i = 0; i < TYPESET_ROWS; i++)
            if (v[i] >= 0 && v[i] < (i < 3 ? 3 : 2)) s_style[i] = v[i];
    fclose(f);
}

static void style_save(void) {
    mkdir("/sdcard/TreaderOS", 0755);
    FILE* f = fopen(STYLE_FILE ".part", "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d %d %d\n", s_style[0], s_style[1], s_style[2], s_style[3], s_style[4], s_style[5]);
    if (fclose(f) == 0) {
        remove(STYLE_FILE);
        rename(STYLE_FILE ".part", STYLE_FILE);
    }
}

static void style_apply(void) {
    book_layout_set_style(LINE_PCT[s_style[0]], s_style[1], s_style[3] != 0, s_style[4] != 0, s_style[5] == 0);
}

static struct {
    bool on;
    view_t view;
    char title[96];        // 当前章名 / Current chapter title
    size_t chapter, page, chapters;
    int px;
    html_text_t text;      // 当前章的正文和块表（排版借用）/ The chapter's text and blocks (borrowed by layout)
    int turns;
    int toc_first;
    char error[160];
    bool moved;            // 翻页以来位置变了，下次报进度 / Position moved since the last report
    int since_report;
    // 漫画 / Comic
    bool comic;
    zip_reader_t* zip;
    int* pics;             // 图片在包里的下标，按名字排好 / Image entry indexes, sorted by name
    int npics;
    char pic_path[400];    // 单张图片或图片文件夹的路径（不是漫画包）/ A single picture or a picture folder (not a package)
    char** files;          // 文件夹里的图片名，自然顺序 / Picture names in the folder, in natural order
    const char* note;      // 这一页底部的提示（设了壁纸、删了图）/ A note at the bottom of this page (wallpaper, delete)
    bool rtl;              // 漫画从右往左翻 / Comic pages turn right to left
    bool has_prev, has_next;   // 应用有上一话 / 下一话 / The app has a previous / next episode
    int action;            // 退出时：-1 上一话 1 下一话 0 普通返回 / On exit: -1 previous, 1 next, 0 plain back
    char save_dir[400];    // 存图目录，空就不显示“存图” / Save folder; empty hides "存图"
    bool saved;            // 这一页已经存过 / This page has been saved
    // 书签 / Bookmarks
    tos_read_mark_t marks[TOS_READ_MARKS_MAX];
    int nmarks;
    int mark_first;
    char book[400];        // 当前书路径，书签文件按它命名 / Open book path; names its bookmark file
} R;

// 书名和页码在顶上一条，底下只留一道细进度线；正文的高度和以前一样（只是整体往下挪），分页位置不变。/ The title and
// page number sit in a strip at the top and only a thin progress line at the bottom; the body keeps its old height
// (just moved down), so page breaks do not change.
// 全屏时把页眉和页脚都收起来，正文占满整屏（阅读手势里可以切）。/ Full screen drops the header strip and the footer
// line so the text fills the screen (toggleable from the reading gestures).
static bool s_fullscreen;
static int footer_h(void) { return s_fullscreen ? 0 : S(56); }
static EpdRect body_rect(void) {
    const int m = MARGIN_PX[s_style[2]];
    if (s_fullscreen) return (EpdRect){m, 8, W - 2 * m, H - 16};
    return (EpdRect){m, footer_h() + 8, W - 2 * m, H - footer_h() - 8 - 24};
}

/* ---- 书签 / Bookmarks ---- */

// 把这一页的起始位置记成一条书签（这一页已经有就不重复）并存盘。/ Record this page's start as a bookmark (not twice
// for the same page) and save it.
static bool marks_add(void) {
    const size_t off = book_layout_page_start_offset(R.page);
    for (int i = 0; i < R.nmarks; i++)
        if (R.marks[i].chapter == (uint32_t)R.chapter && R.marks[i].offset == (uint32_t)off) return false;
    if (R.nmarks >= TOS_READ_MARKS_MAX) return false;
    R.marks[R.nmarks].chapter = (uint32_t)R.chapter;
    R.marks[R.nmarks].offset = (uint32_t)off;
    R.nmarks++;
    return tos_read_marks_save(R.book, R.marks, R.nmarks);
}

/* ---- 插图 / Inline pictures ---- */

// 一页上最多解几张图；每次解之前要留出的 PSRAM（解码器的工作区、别的模块）。/ Most pictures decoded for one page;
// PSRAM kept free beyond the picture itself before each decode (decoder work area, everyone else).
#define PAGE_PICS 6
#define PIC_MARGIN (320 * 1024)

static blk_t* s_pics[PAGE_PICS];   // 现在挂着像素的图块 / Image blocks currently holding pixels
static size_t s_npics;
static size_t s_size_chapter;      // 量图回调对应的章 / Chapter the sizer measures for

// 量过的图记住大小（按章和引用），改字号、排版重排这一章时不再读文件。/ Remember measured sizes (by chapter and
// reference) so re-paginating a chapter after a size or style change does not read the files again.
#define DIM_CACHE 128
static struct { uint32_t key; uint16_t w, h; } s_dims[DIM_CACHE];
static size_t s_ndims;

static uint32_t dim_key(size_t chapter, const char* src) {
    uint32_t h = 2166136261u ^ (uint32_t)chapter;
    for (const unsigned char* p = (const unsigned char*)src; *p; p++) h = (h ^ *p) * 16777619u;
    return h ? h : 1;
}

static void measure(blk_t* b) {
    const uint32_t key = dim_key(s_size_chapter, b->image_src);
    for (size_t i = 0; i < s_ndims; i++) {
        if (s_dims[i].key != key) continue;
        b->image_width = s_dims[i].w;
        b->image_height = s_dims[i].h;
        b->image_probe = s_dims[i].w ? 1 : 2;
        return;
    }
    uint16_t w = 0, h = 0;
    if (book_chapter_image_size(s_size_chapter, b->image_src, &w, &h) != ESP_OK) w = h = 0;
    b->image_width = w;
    b->image_height = h;
    b->image_probe = w && h ? 1 : 2;
    s_dims[s_ndims % DIM_CACHE] = (typeof(s_dims[0])){key, w, h};
    s_ndims++;
    if (s_ndims > DIM_CACHE) s_ndims = DIM_CACHE;
}

static void drop_pic(blk_t* b) {
    free(b->image);
    b->image = NULL;
    b->pix_width = b->pix_height = 0;
}

// 画这一页之前：放掉不在这页上的图，再把这页的图一张张解成显示大小。要连续的只有放像素的那一块（另加一点余量），
// 解码器和读进来的文件另外要的 PIC_MARGIN 只看总的空闲；连续的一块不够就按 3/4、1/2 解小一点，画的时候放大填满
// 原来的位置（糊一点，但看得到图），还不够才画框。
// Before drawing this page: release pictures not on it, then decode this page's pictures one by one at display
// size. Only the pixel buffer must be one contiguous block (plus a little slack); the decoder and the file read in,
// PIC_MARGIN, only need total free memory. When the largest block is too small the picture is decoded at 3/4 or
// 1/2 size and scaled up into its place when drawn (softer, but visible); only failing that is it drawn as a frame.
static void prepare_pics(void) {
    blk_t* want[PAGE_PICS];
    const size_t n = book_layout_page_images(R.page, want, PAGE_PICS);
    size_t keep = 0;
    for (size_t i = 0; i < s_npics; i++) {
        bool on = false;
        for (size_t k = 0; k < n; k++) on |= s_pics[i] == want[k];
        if (on) s_pics[keep++] = s_pics[i];
        else drop_pic(s_pics[i]);
    }
    s_npics = keep;
    static const int SCALE[3] = {100, 75, 50};
    for (size_t k = 0; k < n; k++) {
        blk_t* b = want[k];
        if (b->image) continue;
        int w, h;
        book_layout_image_display_size(b, &w, &h);
        if (w <= 0 || h <= 0) continue;
        uint8_t* px = NULL;
        uint16_t pw = 0, ph = 0;
        for (int i = 0; i < 3 && !px; i++) {
            const int sw = w * SCALE[i] / 100, sh = h * SCALE[i] / 100;
            if (sw <= 0 || sh <= 0) break;
            const size_t need = (size_t)sw * (size_t)sh;
            const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            const size_t total = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            if (largest < need + 48 * 1024 || total < need + PIC_MARGIN) continue;
            if (book_chapter_load_image_fit(R.chapter, b->image_src, (unsigned)sw, (unsigned)sh, &px, &pw, &ph) != ESP_OK
                || !px) {
                free(px);
                px = NULL;
                ESP_LOGW(TAG, "picture %s: %s", b->image_src, book_image_last_error());
                break;   // 解不开不是内存的事，缩小也没用 / Not a memory problem; smaller will not help
            }
            if (i) ESP_LOGW(TAG, "picture %dx%d decoded at %d%%: largest PSRAM block %u KB", w, h, SCALE[i],
                            (unsigned)(largest / 1024));
        }
        if (!px) {
            ESP_LOGW(TAG, "picture %dx%d skipped: largest PSRAM block %u KB, free %u KB", w, h,
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024),
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
            continue;
        }
        b->image = px;
        b->pix_width = pw;
        b->pix_height = ph;
        s_pics[s_npics++] = b;
    }
}

/* ---- 预读下一页（照 Treader）/ Next-page prefetch (after Treader) ---- */

// 看着这一页时，空闲的主循环把下一页的正文（书的文字或漫画的图）先画进一块备用缓冲区（一整屏，约 416 KB）；翻过去时
// 直接拷过来，页脚和工具条照旧现画。缓冲区只在阅读页开着时有，申请不到就不预读。排版、换章、删图都会让旧的作废。
// While this page is shown, the idle main loop draws the next page's body (a book's text or a comic's picture) into a
// spare buffer (one screen, about 416 KB); a turn copies it straight in, with the footer and toolbar drawn fresh as
// before. The buffer exists only while the reader is open, and no memory means no prefetch. Layout, chapter changes
// and deletions invalidate it.
static uint8_t* s_pre;
static bool s_pre_ok, s_pre_off;
static size_t s_pre_page, s_pre_chapter;
static unsigned s_gen, s_pre_gen;

static size_t fb_bytes(void) { return (size_t)W * (size_t)H / 2; }
static void pre_drop(void) { s_gen++; s_pre_ok = false; }
static void fit_free(void);
static void pre_free(void) {
    fit_free();
    free(s_pre);
    s_pre = NULL;
    s_pre_ok = false;
    s_pre_off = false;
}

// 翻到的这一页预读过：拷进屏幕缓冲区。/ The page turned to was prefetched: copy it into the framebuffer.
static bool pre_take(void) {
    if (!s_pre || !s_pre_ok || s_pre_gen != s_gen || s_pre_page != R.page || s_pre_chapter != R.chapter) return false;
    memcpy(tui_fb(), s_pre, fb_bytes());
    s_pre_ok = false;
    return true;
}

static void free_text(void) {
    pre_drop();
    s_npics = 0;   // 像素随块表一起释放 / Pixels are freed with the blocks
    book_layout_free();
    html_text_free(&R.text);
}

// 加载一章并排到 offset 所在页（last 为真时排完整章停在末页）。/ Load a chapter and paginate up to the page holding
// offset (with last, the whole chapter, stopping on the last page).
static bool load_chapter(size_t chapter, size_t offset, bool last) {
    html_text_t loaded = {0};
    esp_err_t err = book_chapter_load_blocks(chapter, &loaded);
    if (err != ESP_OK) {
        snprintf(R.error, sizeof(R.error), T("这一章读不出来（%s）"), esp_err_to_name(err));
        return false;
    }
    book_layout_free();
    s_size_chapter = chapter;
    book_layout_set_image_sizer(measure);
    bool ok = book_layout_begin_blocks(loaded.utf8, loaded.len, loaded.blocks, loaded.count, body_rect(), R.px);
    while (ok && !book_layout_complete() && (last || book_layout_page_start_offset(book_layout_page_count()) <= offset))
        ok = book_layout_extend(2);
    if (!ok) {
        html_text_free(&loaded);
        snprintf(R.error, sizeof(R.error), "%s", T("排版失败：内存不足或章节太长"));
        return false;
    }
    pre_drop();
    s_npics = 0;   // 旧章的像素随旧块表一起释放 / The old chapter's pixels go with its blocks
    html_text_free(&R.text);
    R.text = loaded;
    R.chapter = chapter;
    R.page = last ? book_layout_page_count() - 1 : book_layout_page_for_offset(offset);
    if (book_chapter_title(chapter, R.title, sizeof(R.title)) != ESP_OK || !R.title[0])
        snprintf(R.title, sizeof(R.title), T("第 %u 节"), (unsigned)chapter + 1);
    R.moved = true;
    return true;
}

// 换一个阅读方向：按当前页起始位置重排并回到同一页；新方向排不下就回旧方向。
// Switch the reading orientation: re-layout from the current page start and stay on that page; fall back when it
// does not fit.
static tread_result_t rot_step(bool* settle) {
    const int prev = s_rot;
    const int next = prev == EPD_ROT_INVERTED_PORTRAIT ? EPD_ROT_INVERTED_LANDSCAPE
                     : prev == EPD_ROT_INVERTED_LANDSCAPE ? EPD_ROT_LANDSCAPE
                                                           : EPD_ROT_INVERTED_PORTRAIT;
    const size_t off = R.on && !R.comic ? book_layout_page_start_offset(R.page) : 0;
    s_rot = next;
    epd_set_rotation((enum EpdRotation)next);
    rot_dims();
    pre_drop();
    if (R.on && !R.comic && !load_chapter(R.chapter, off, false)) {
        s_rot = prev;
        epd_set_rotation((enum EpdRotation)prev);
        rot_dims();
        (void)load_chapter(R.chapter, off, false);
        R.note = T("这个方向排不下");
        tread_draw();
        return TREAD_REDRAW;
    }
    rot_save();
    tread_draw();
    if (settle) *settle = true;
    return TREAD_REDRAW;
}

/* ---- 后台目录 / Background index ---- */

// 大 TXT 第一次打开：先只有开头一段（目录在后台扫）。扫完就换上真目录，按原文件位置把当前页换算过去；wait 为真时等它
// 扫完（翻到开头那段的末尾、退出要存进度时）。返回是否换了。
// A big TXT opened for the first time starts with only its opening stretch (the index scans in the background). Once
// done the real index is swapped in and the current page is carried over by its source offset; with wait set it waits
// for the scan (turning past the stretch, or exiting with the progress to save). Returns whether it swapped.
static bool index_check(bool wait) {
    if (!R.on || R.comic || !book_index_pending()) return false;
    if (!book_index_wait(wait ? 10 * 60 * 1000 : 0)) return false;
    const uint32_t src = book_source_at(R.chapter, book_layout_page_start_offset(R.page));
    if (book_index_poll() != 1) return false;
    R.chapters = book_chapter_count();
    size_t ch = 0, u8 = 0;
    if (!book_locate(src, &ch, &u8) || !load_chapter(ch, u8, false)) load_chapter(0, 0, false);
    ESP_LOGI(TAG, "index ready: %u chapters, now chapter %u", (unsigned)R.chapters, (unsigned)R.chapter);
    return true;
}

bool tread_settle_index(void) { return index_check(true); }

/* ---- 漫画 / Comic ---- */

// 文件名自然排序：数字按数值比。/ Natural file-name order: digits compare by value.
static int natural_cmp(const char* a, const char* b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            size_t na = 0, nb = 0;
            while (isdigit((unsigned char)a[na])) na++;
            while (isdigit((unsigned char)b[nb])) nb++;
            if (na != nb) return na < nb ? -1 : 1;
            const int c = strncmp(a, b, na);
            if (c) return c;
            a += na;
            b += nb;
            continue;
        }
        const int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static const zip_reader_t* s_sort_zip;
static int pic_cmp(const void* x, const void* y) {
    return natural_cmp(zip_entry_name(s_sort_zip, *(const int*)x), zip_entry_name(s_sort_zip, *(const int*)y));
}

static bool is_pic(const char* name) {
    const char* base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (!base[0] || base[0] == '.' || !strncmp(name, "__MACOSX", 8)) return false;
    const char* dot = strrchr(base, '.');
    return dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"));
}

static bool comic_open(const char* path, size_t page) {
    const int64_t t0 = esp_timer_get_time();
    if (zip_open(path, &R.zip) != ESP_OK) {
        snprintf(R.error, sizeof(R.error), "%s", T("打不开这个漫画包"));
        return false;
    }
    const size_t n = zip_entry_count(R.zip);
    R.pics = heap_caps_calloc(n ? n : 1, sizeof(int), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    for (size_t i = 0; R.pics && i < n; i++)
        if (is_pic(zip_entry_name(R.zip, (int)i))) R.pics[R.npics++] = (int)i;
    if (!R.npics) {
        snprintf(R.error, sizeof(R.error), "%s", T("漫画包里没有图片"));
        return false;
    }
    s_sort_zip = R.zip;
    qsort(R.pics, (size_t)R.npics, sizeof(int), pic_cmp);
    ESP_LOGI(TAG, "comic index: %d pages in %lld ms", R.npics, (long long)((esp_timer_get_time() - t0) / 1000));
    R.comic = true;
    R.page = page < (size_t)R.npics ? page : 0;
    const char* base = strrchr(path, '/');
    snprintf(R.title, sizeof(R.title), "%s", base ? base + 1 : path);
    char* dot = strrchr(R.title, '.');
    if (dot) *dot = 0;
    return true;
}

static void comic_free(void) {
    for (int i = 0; R.files && i < R.npics; i++) free(R.files[i]);
    heap_caps_free(R.files);
    R.files = NULL;
    if (R.zip) zip_close(R.zip);
    R.zip = NULL;
    heap_caps_free(R.pics);
    R.pics = NULL;
    R.npics = 0;
}

// 解一张 JPEG / PNG 并铺满整屏（等比、居中，小图用最近邻放大）；解不开返回 false，屏幕已经刷白。
// Decode a JPEG / PNG and fill the screen (aspect kept, centered, small images enlarged with nearest neighbour); false
// when it cannot be decoded, with the screen already white.
// 边解边画：解码器每给一个像素，就按“装进整屏、居中、小图放大”的规则画进屏幕缓冲区，不要整张图那么大的一块内存。
// Draw while decoding: each pixel from the decoder goes straight into the framebuffer, fitted inside the screen,
// centred and enlarged when small, so no whole-picture block of memory is needed.
// 解出来的图（ow×oh）在屏幕上的位置和放大倍数，同一张图只算一次；每个像素只查表。/ Where the decoded picture (ow x
// oh) lands on screen and how much it is enlarged, worked out once per picture; each pixel only looks it up.
static struct {
    unsigned ow, oh;
    int x0, y0;
    uint16_t* sx;   // 第 x 列在屏幕上从哪一列开始，sx[ow] 是结尾 / Screen column where source column x starts; sx[ow] ends
    uint16_t* sy;
} s_fit;

static bool fit_prepare(unsigned ow, unsigned oh) {
    if (s_fit.ow == ow && s_fit.oh == oh && s_fit.sx) return true;
    // 放 PSRAM：几 KB 的小块用 malloc 会落到内部 RAM，内部 RAM 要留给 Wi-Fi 和 https。/ In PSRAM: a few-KB malloc
    // would land in internal RAM, which Wi-Fi and https need.
    free(s_fit.sx);
    free(s_fit.sy);
    s_fit.sx = heap_caps_malloc((ow + 1) * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fit.sy = heap_caps_malloc((oh + 1) * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fit.sx || !s_fit.sy) {
        free(s_fit.sx);
        free(s_fit.sy);
        s_fit.sx = s_fit.sy = NULL;
        return false;
    }
    int dw = W, dh = (int)((int64_t)oh * W / ow);
    if (dh > H) {
        dh = H;
        dw = (int)((int64_t)ow * H / oh);
    }
    s_fit.x0 = (W - dw) / 2;
    s_fit.y0 = (H - dh) / 2;
    for (unsigned x = 0; x <= ow; x++) s_fit.sx[x] = (uint16_t)((int64_t)x * dw / ow);
    for (unsigned y = 0; y <= oh; y++) s_fit.sy[y] = (uint16_t)((int64_t)y * dh / oh);
    s_fit.ow = ow;
    s_fit.oh = oh;
    return true;
}

// 边解边画：解码器每给一个像素，就照上面的表画进屏幕缓冲区（放大时一个像素盖住一小块），不要整张图那么大的内存。
// Draw while decoding: each pixel from the decoder goes into the framebuffer through the table above (one pixel
// covering a small block when enlarged), so no whole-picture block of memory is needed.
// 设备是倒置竖屏：界面上的 (x, y) 在面板上是 (y, 面板高 − 1 − x)，每两点一个字节、奇数点在高四位。按这个直接写
// 缓冲区，省掉 epd_draw_pixel 每个点的旋转、查尺寸和函数调用；旋转不是这种时照旧用 epd_draw_pixel。
// The device is in inverted portrait: UI (x, y) is panel (y, panel height - 1 - x), two dots per byte with odd dots in
// the high nibble. Writing the buffer directly saves epd_draw_pixel's per-dot rotation, size lookups and call; any
// other rotation still uses epd_draw_pixel.
// 离开阅读页时放掉映射表。/ Release the mapping tables on leaving the reader.
static void fit_free(void) {
    free(s_fit.sx);
    free(s_fit.sy);
    s_fit.sx = s_fit.sy = NULL;
    s_fit.ow = s_fit.oh = 0;
}

static int s_pw, s_ph;
static bool s_direct;

static inline void dot(uint8_t* fb, int x, int y, uint8_t v) {
    if (!s_direct) {
        epd_draw_pixel(x, y, v, fb);
        return;
    }
    if ((unsigned)x >= (unsigned)s_ph || (unsigned)y >= (unsigned)s_pw) return;
    const int px = y, py = s_ph - 1 - x;
    uint8_t* b = fb + (size_t)py * (size_t)(s_pw / 2) + (size_t)(px / 2);
    *b = (px & 1) ? (uint8_t)((*b & 0x0F) | (v & 0xF0)) : (uint8_t)((*b & 0xF0) | (v >> 4));
}

// 一整块（不缩放、一比一落在屏幕上时）：按面板内存的顺序写。界面上同一列的点在面板上是同一行里挨着的，所以外层走列、
// 内层走行，连着写同一段内存，缓存一次装进来就用完；一个点一个点按界面的行写，几乎每个点都要重新从 PSRAM 读一次。
// A whole block (unscaled, landing one to one on screen): write it in panel memory order. Dots in one UI column sit
// next to each other in one panel row, so walk columns outside and rows inside, writing one stretch of memory the
// cache loads once; writing dot by dot along UI rows makes nearly every dot fetch PSRAM again.
static bool put_block(void* user, unsigned x, unsigned y, unsigned w, unsigned h, const uint8_t* px, unsigned stride,
                      unsigned ow, unsigned oh) {
    if (!s_direct || !fit_prepare(ow, oh)) return false;
    // 只接一比一的：宽高都没放大。/ One to one only: neither side enlarged.
    if (s_fit.sx[ow] != (uint16_t)ow || s_fit.sy[oh] != (uint16_t)oh) return false;
    uint8_t* fb = user;
    const size_t row_bytes = (size_t)(s_pw / 2);
    for (unsigned c = 0; c < w; c++) {
        const int sx = s_fit.x0 + (int)(x + c);
        if ((unsigned)sx >= (unsigned)s_ph) continue;
        uint8_t* line = fb + (size_t)(s_ph - 1 - sx) * row_bytes;
        for (unsigned r = 0; r < h; r++) {
            const int sy = s_fit.y0 + (int)(y + r);
            if ((unsigned)sy >= (unsigned)s_pw) continue;
            const uint8_t v = px[(size_t)r * stride + c];
            uint8_t* b = line + (sy >> 1);
            *b = (sy & 1) ? (uint8_t)((*b & 0x0F) | (v & 0xF0)) : (uint8_t)((*b & 0xF0) | (v >> 4));
        }
    }
    return true;
}

static void put_fit(void* user, unsigned x, unsigned y, uint8_t v, unsigned ow, unsigned oh) {
    if (x >= ow || y >= oh || !fit_prepare(ow, oh)) return;
    uint8_t* fb = user;
    const int sx0 = s_fit.sx[x], sx1 = s_fit.sx[x + 1] > sx0 ? s_fit.sx[x + 1] : sx0 + 1;
    const int sy0 = s_fit.sy[y], sy1 = s_fit.sy[y + 1] > sy0 ? s_fit.sy[y + 1] : sy0 + 1;
    for (int sy = sy0; sy < sy1; sy++)
        for (int sx = sx0; sx < sx1; sx++) dot(fb, s_fit.x0 + sx, s_fit.y0 + sy, v);
}

static bool draw_fit(const uint8_t* data, size_t len) {
    tui_fill((EpdRect){0, 0, W, H}, TUI_WHITE);
    uint16_t w = 0, h = 0;
    // 普通（基线）JPEG 直接画进屏幕，几乎不占内存：Wi-Fi 传的图、宿主转好的图、漫画包都是这种。/ Plain (baseline)
    // JPEGs draw straight to the screen with almost no memory: pictures sent over Wi-Fi, converted by the host, and
    // comic packages are all of this kind.
    s_pw = epd_width();
    s_ph = epd_height();
    s_direct = epd_get_rotation() == EPD_ROT_INVERTED_PORTRAIT && s_ph == W && s_pw == H;
    book_image_block_sink = put_block;
    const bool streamed = data && book_image_draw_fit(data, len, (unsigned)W, (unsigned)H, put_fit, tui_fb(), &w, &h) && w && h;
    book_image_block_sink = NULL;
    if (streamed) return true;
    tui_fill((EpdRect){0, 0, W, H}, TUI_WHITE);
    uint8_t* px = NULL;
    bool ok = data && book_image_decode_fit(data, len, (unsigned)W, (unsigned)H, false, &px, &w, &h) && w && h;
    if (!ok && data) {
        // 整屏图要一大块连续 PSRAM：放掉列表缩略图缓存再试一次。/ A full-screen picture needs one large PSRAM block:
        // free the list thumbnail cache and try once more.
        free(px);
        px = NULL;
        ticon_flush_thumbs();
        ok = book_image_decode_fit(data, len, (unsigned)W, (unsigned)H, false, &px, &w, &h) && w && h;
    }
    if (!ok) {
        free(px);
        return false;
    }
    // 放大到刚好装进整屏。/ Scale up to just fit the screen.
    int dw = W, dh = (int)((int64_t)h * W / w);
    if (dh > H) {
        dh = H;
        dw = (int)((int64_t)w * H / h);
    }
    const int x0 = (W - dw) / 2, y0 = (H - dh) / 2;
    uint8_t* fb = tui_fb();
    for (int y = 0; y < dh; y++) {
        const uint8_t* row = px + (size_t)((int64_t)y * h / dh) * w;
        for (int x = 0; x < dw; x++) epd_draw_pixel(x0 + x, y0 + y, row[(int64_t)x * w / dw], fb);
    }
    free(px);
    return true;
}

// 当前页原样取出来，调用方 heap_caps_free。/ The current page's bytes as stored; the caller frees them.
static uint8_t* read_file(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* data = n > 0 && n <= 8 * 1024 * 1024 ? heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        heap_caps_free(data);
        data = NULL;
    }
    fclose(f);
    *len = data ? (size_t)n : 0;
    return data;
}

// 当前这张图片的卡上路径（图片模式）。/ The current picture's card path (picture mode).
static void current_picture(char* out, size_t cap) {
    if (R.files) snprintf(out, cap, "%s/%s", R.pic_path, R.files[R.page]);
    else snprintf(out, cap, "%s", R.pic_path);
}

static uint8_t* comic_page_bytes(size_t* len) {
    if (!R.zip) {
        char p[700];
        current_picture(p, sizeof(p));
        return read_file(p, len);
    }
    const int idx = R.pics[R.page];
    *len = zip_entry_size(R.zip, idx);
    uint8_t* data = *len && *len <= 8 * 1024 * 1024 ? heap_caps_malloc(*len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (data && zip_extract(R.zip, idx, data, *len) != ESP_OK) {
        heap_caps_free(data);
        data = NULL;
    }
    return data;
}

static void comic_draw_page(void) {
    size_t len = 0;
    const int64_t t0 = esp_timer_get_time();
    uint8_t* data = comic_page_bytes(&len);
    const int64_t t1 = esp_timer_get_time();
    const bool ok = draw_fit(data, len);
    heap_caps_free(data);
    // 每页的耗时：从卡上读出来、解码加画。/ Per-page time: reading from the card, decoding plus drawing.
    ESP_LOGI(TAG, "page %u/%d: read %u KB %lld ms, decode+draw %lld ms", (unsigned)R.page + 1, R.npics, (unsigned)(len / 1024),
             (long long)((t1 - t0) / 1000), (long long)((esp_timer_get_time() - t1) / 1000));
    if (!ok) {
        tui_text(W / 2, H / 2 - S(60), S(30), T("这一页解不开"), EPD_DRAW_ALIGN_CENTER, TUI_GRAY, TUI_WHITE, false);
        const char* why = book_image_last_error();
        ESP_LOGW(TAG, "page %u cannot be decoded (%u bytes): %s", (unsigned)R.page + 1, (unsigned)len,
                 why && why[0] ? why : "no reason given");
        char buf[160];
        if (why && why[0])
            tui_text(W / 2, H / 2, S(22), tui_fit(why, S(22), W - 64, buf, sizeof(buf)), EPD_DRAW_ALIGN_CENTER, TUI_GRAY,
                     TUI_WHITE, false);
        // 共享图片里的单张图：提示用 Wi-Fi 重新传，上传时会自动缩小转好。/ A single picture: suggest re-sending it over
        // Wi-Fi, which shrinks and converts it on the way.
        if (!R.zip)
            tui_text(W / 2, H / 2 + S(44), S(22), T("用“Wi-Fi 传图”重新传一次，会自动缩小转好"), EPD_DRAW_ALIGN_CENTER,
                     TUI_GRAY, TUI_WHITE, false);
    }
}

bool tread_draw_picture_mem(const uint8_t* data, size_t len) { return data && len && draw_fit(data, len); }

bool tread_draw_picture(const char* path) {
    size_t n = 0;
    uint8_t* data = read_file(path, &n);
    const bool ok = data && draw_fit(data, n);
    heap_caps_free(data);
    return ok;
}

// 单张 JPEG / PNG 当一页的漫画看（设置里预览壁纸用）。/ A single JPEG / PNG viewed as a one-page comic (wallpaper
// preview in Settings).
static int name_cmp(const void* a, const void* b) { return natural_cmp(*(char* const*)a, *(char* const*)b); }

// 单张图片，或者一个文件夹里的全部 JPEG / PNG（自然顺序，从第 page 张开始，左右翻）。
// A single picture, or every JPEG / PNG in a folder (natural order, starting at picture page, turned left and right).
static bool picture_open(const char* path, size_t page) {
    struct stat st;
    if (stat(path, &st) != 0) {
        snprintf(R.error, sizeof(R.error), "%s", T("找不到这张图"));
        return false;
    }
    snprintf(R.pic_path, sizeof(R.pic_path), "%s", path);
    R.comic = true;
    R.npics = 1;
    const char* base = strrchr(path, '/');
    snprintf(R.title, sizeof(R.title), "%s", base ? base + 1 : path);
    if (!S_ISDIR(st.st_mode)) return true;
    DIR* d = opendir(path);
    int cap = 0;
    R.npics = 0;
    struct dirent* e;
    while (d && (e = readdir(d)) && R.npics < 2000) {
        if (!is_pic(e->d_name)) continue;
        if (R.npics == cap) {
            cap = cap ? cap * 2 : 64;
            char** v = heap_caps_realloc(R.files, sizeof(char*) * (size_t)cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!v) break;
            R.files = v;
        }
        R.files[R.npics] = strdup(e->d_name);
        if (R.files[R.npics]) R.npics++;
    }
    if (d) closedir(d);
    if (!R.npics) {
        snprintf(R.error, sizeof(R.error), "%s", T("这个文件夹里没有图片"));
        return false;
    }
    qsort(R.files, (size_t)R.npics, sizeof(char*), name_cmp);
    R.page = page < (size_t)R.npics ? page : 0;
    return true;
}

// 一级级建目录。/ Create the folders level by level.
static void mkdirs(const char* dir) {
    char p[sizeof(R.save_dir)];
    snprintf(p, sizeof(p), "%s", dir);
    for (char* s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        mkdir(p, 0755);
        *s = '/';
    }
    mkdir(p, 0755);
}

// 当前这张原样存进存图目录：先写 .part 再改名。/ Store the current image as it is in the save folder: .part first,
// then renamed.
static bool comic_save_page(void) {
    const char* name = R.zip ? zip_entry_name(R.zip, R.pics[R.page]) : R.pic_path;
    const char* dot = name ? strrchr(name, '.') : NULL;
    char ext[8];
    snprintf(ext, sizeof(ext), "%s", dot && strlen(dot) < sizeof(ext) ? dot : ".jpg");
    for (char* e = ext; *e; e++) *e = (char)tolower((unsigned char)*e);
    // 存图目录最长 400 字节，再加书名、页码和后缀。/ The save folder reaches 400 bytes, plus the title, page and
    // extension.
    char path[520], part[528];
    snprintf(path, sizeof(path), "%s/%s-%u%s", R.save_dir, R.title, (unsigned)R.page + 1, ext);
    snprintf(part, sizeof(part), "%s.part", path);
    size_t len = 0;
    uint8_t* data = comic_page_bytes(&len);
    if (!data) return false;
    mkdirs(R.save_dir);
    FILE* f = fopen(part, "wb");
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    heap_caps_free(data);
    if (ok) {
        remove(path);
        ok = rename(part, path) == 0;
    }
    if (!ok) remove(part);
    ESP_LOGI(TAG, "save %s: %s", path, ok ? "ok" : "failed");
    return ok;
}

static bool s_next_rtl, s_next_prev, s_next_next;
void tread_set_comic(bool rtl, bool has_prev, bool has_next) {
    s_next_rtl = rtl;
    s_next_prev = has_prev;
    s_next_next = has_next;
}
int tread_action(void) { return R.action; }

bool tread_open(const char* path, size_t chapter, size_t offset, int px, const char* save_dir) {
    memset(&R, 0, sizeof(R));
    snprintf(R.book, sizeof(R.book), "%s", path);
    pre_drop();
    R.rtl = s_next_rtl;
    R.has_prev = s_next_prev;
    R.has_next = s_next_next;
    s_next_rtl = s_next_prev = s_next_next = false;
    if (save_dir) snprintf(R.save_dir, sizeof(R.save_dir), "%s", save_dir);
    // 先应用保存的方向，后面的排版按新宽高算；失败分支统一恢复竖屏。
    // Apply the saved orientation first so pagination uses the new sizes; failure paths restore portrait.
    rot_load();
    epd_set_rotation((enum EpdRotation)s_rot);
    rot_dims();
    const char* dot = strrchr(path, '.');
    if (dot && (!strcasecmp(dot, ".cbz") || !strcasecmp(dot, ".zip"))) {
        if (!comic_open(path, offset)) {
            comic_free();
            rot_restore_portrait();
            return false;
        }
        R.on = true;
        ESP_LOGI(TAG, "open comic %s: %d pages, page %u", path, R.npics, (unsigned)R.page + 1);
        return true;
    }
    struct stat st;
    const bool dir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    if (dir || (dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png")))) {
        if (!picture_open(path, offset)) {
            comic_free();
            rot_restore_portrait();
            return false;
        }
        R.on = true;
        return true;
    }
    R.px = px >= PX_MIN && px <= PX_MAX ? px : 40;
    // 量图的缓存按书清空（不同的书里常有同名的图）。/ The size cache is per book (different books often reuse
    // picture names).
    s_ndims = 0;
    s_npics = 0;
    // 排版样式照 Treader 的默认：行距 150%、小段距、首行缩进、忽略空行。/ Treader's default style: 150% line height,
    // small paragraph gap, first-line indent, blank lines skipped.
    style_load();
    style_apply();
    idx_store_on();
    const int64_t t_open = esp_timer_get_time();
    // 从头开始读的大 TXT 不等目录：先开开头一段，目录在后台扫（目录按钮变灰）。/ A big TXT read from the start does not
    // wait for its index: the opening stretch opens first and the index scans in the background (contents grayed).
    esp_err_t err = book_open_ex(path, chapter == 0 && offset == 0);
    const int64_t t_index = esp_timer_get_time();
    if (err != ESP_OK) {
        snprintf(R.error, sizeof(R.error), T("打不开这本书（%s）"), esp_err_to_name(err));
        rot_restore_portrait();
        return false;
    }
    R.chapters = book_chapter_count();
    if (!R.chapters) {
        book_close();
        snprintf(R.error, sizeof(R.error), "%s", T("这本书里没有内容"));
        rot_restore_portrait();
        return false;
    }
    if (chapter >= R.chapters) chapter = 0, offset = 0;
    if (!load_chapter(chapter, offset, false)) {
        book_close();
        rot_restore_portrait();
        return false;
    }
    R.on = true;
    R.nmarks = tos_read_marks_load(R.book, R.marks, TOS_READ_MARKS_MAX);
    ESP_LOGI(TAG, "open %s: %u chapters, chapter %u page %u (index %lld ms, first page %lld ms)", path,
             (unsigned)R.chapters, (unsigned)R.chapter, (unsigned)R.page, (long long)((t_index - t_open) / 1000),
             (long long)((esp_timer_get_time() - t_index) / 1000));
    return true;
}

bool tread_active(void) { return R.on; }
const char* tread_error(void) { return R.error; }

// 整本只有一章（笔记、没有章节的 TXT、单篇 EPUB）：进度条在这一章里按比例跳。大 TXT 目录还在后台扫时也只有一章，
// 不算。/ The whole book is one chapter (a note, a TXT without chapters, a one-piece EPUB): the track jumps
// proportionally inside it. A big TXT whose index is still scanning has one chapter too and does not count.
static bool single_chapter(void) { return !R.comic && R.chapters == 1 && !book_index_pending(); }

void tread_position(size_t* chapter, size_t* offset, int* pct, int* px) {
    if (R.comic) {
        *chapter = 0;
        *offset = R.page;
        *pct = R.npics > 1 ? (int)(R.page * 100 / (size_t)(R.npics - 1)) : 100;
        *px = R.px;
        return;
    }
    *chapter = R.chapter;
    *offset = book_layout_page_start_offset(R.page);
    if (single_chapter()) {
        // 只有一章：按正文读到哪算，进度条上的点就落在点的地方。/ A single chapter: counted through the text, so
        // the dot on the track lands where it was tapped.
        *pct = R.text.len ? (int)((uint64_t)*offset * 100 / R.text.len) : 0;
        if (book_layout_complete() && R.page + 1 >= book_layout_page_count()) *pct = 100;
        *px = R.px;
        return;
    }
    const uint32_t total = book_total_bytes();
    const uint64_t at = (uint64_t)book_chapter_byte_offset(R.chapter) + *offset;
    *pct = total ? (int)(at * 100 / total) : 0;
    if (R.chapter + 1 == R.chapters && book_layout_complete() && R.page + 1 >= book_layout_page_count()) *pct = 100;
    *px = R.px;
}

void tread_close(void) {
    if (!R.on) return;
    R.on = false;
    // 阅读页退出一律回竖屏，随后由应用/桌面按竖屏重绘。
    // Leaving the reader always returns to portrait; the app/launcher redraws at that size.
    rot_restore_portrait();
    pre_free();   // 备用缓冲区只在阅读页开着时有 / The spare buffer lives only while the reader is open
    if (R.comic) {
        comic_free();
        return;
    }
    free_text();
    book_close();
}

/* ---- 绘制 / Drawing ---- */

static void draw_footer(void) {
    if (R.comic || s_fullscreen) return;
    const int y = 0;
    tui_fill((EpdRect){0, y, W, footer_h()}, TUI_WHITE);
    size_t ch, off;
    int pct, px;
    tread_position(&ch, &off, &pct, &px);
    char right[48];
    if (book_layout_complete()) snprintf(right, sizeof(right), "%u/%u  %d%%", (unsigned)R.page + 1, (unsigned)book_layout_page_count(), pct);
    else snprintf(right, sizeof(right), "%u  %d%%", (unsigned)R.page + 1, pct);
    const int fpx = S(24);
    const int rw = ttf_text_width_px(fpx, right);
    tui_text(W - 32, y + (footer_h() - fpx) / 2, fpx, right, EPD_DRAW_ALIGN_RIGHT, 0x33, TUI_WHITE, false);
    char buf[160];
    tui_text(32, y + (footer_h() - fpx) / 2, fpx, tui_fit(R.title, fpx, W - 64 - rw - S(24), buf, sizeof(buf)),
             EPD_DRAW_ALIGN_LEFT, 0x33, TUI_WHITE, false);
    // 底下的进度线：全书百分比，读过的部分黑色。/ The progress line at the bottom: the whole-book percent, read part
    // in black.
    const int ly = H - 14, lw = W - 64;
    tui_fill((EpdRect){0, H - 24, W, 24}, TUI_WHITE);
    tui_fill((EpdRect){32, ly, lw, 2}, TUI_LINE);
    const int done = lw * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100;
    if (done > 0) tui_fill((EpdRect){32, ly - 1, done, 4}, TUI_BLACK);
}

// 工具条：上面是返回和书名，下面是目录和字号。/ The toolbar: back and the title on top; contents and font size below.
static EpdRect bar_top(void) { return (EpdRect){0, 0, W, S(110)}; }
static EpdRect bar_bottom(void) { return (EpdRect){0, H - S(210), W, S(210)}; }
// 书的工具条（照 Treader）：第一行“上一章 / 进度条 / 下一章”，第二行“目录 / A− / A+ / 排版”。/ The book toolbar (after
// Treader): "上一章 / track / 下一章" on the first row and "目录 / A− / A+ / 排版" on the second.
static EpdRect chap_btn(int dir) {
    const EpdRect b = bar_bottom();
    const int w = S(130);
    return (EpdRect){dir < 0 ? 32 : W - 32 - w, b.y + S(20), w, S(60)};
}
static EpdRect track_rect(void) {
    const EpdRect l = chap_btn(-1), r = chap_btn(1);
    return (EpdRect){l.x + l.width + S(20), l.y, r.x - S(20) - (l.x + l.width + S(20)), l.height};
}
static EpdRect tool_btn(int i) {
    const EpdRect b = bar_bottom();
    const int gap = S(14), w = (W - 64 - 3 * gap) / 4;
    return (EpdRect){32 + i * (w + gap), b.y + S(110), w, S(72)};
}
static EpdRect mark_btn(void) { return (EpdRect){W - 32 - S(120), S(30), S(120), S(56)}; }
// 方向按钮：漫画没有书签，方向按钮就占最右；书里排在书签左边。
// Orientation button: comics have no bookmark button, so it takes the right edge; in books it sits left of it.
static EpdRect rot_btn(void) {
    if (R.comic) return mark_btn();
    return (EpdRect){W - 32 - S(120) - S(12) - S(120), S(30), S(120), S(56)};
}

static void draw_bar(void) {
    const EpdRect t = bar_top(), b = bar_bottom();
    tui_fill(t, TUI_WHITE);
    tui_fill((EpdRect){0, t.y + t.height - 2, W, 2}, TUI_LINE);
    const EpdRect back = tui_back_rect();
    tui_chevron(back.x + S(24), S(30) + back.height / 2, S(36), -1, S(4), TUI_BLACK);
    char buf[160];
    tui_bold(true);
    const int x = back.x + back.width + S(4);
    const int tw = W - 32 - x - S(16) - S(120) - (R.comic ? 0 : S(12) + S(120));
    tui_text(x, S(36), S(36), tui_fit(R.title, S(36), tw, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT, TUI_BLACK,
             TUI_WHITE, false);
    tui_bold(false);
    {
        const EpdRect r = rot_btn();
        tui_stroke_round(r, r.height / 2, S(2), TUI_BLACK, TUI_WHITE);
        tui_text(r.x + r.width / 2, r.y + (r.height - S(24)) / 2, S(24), rot_name(s_rot), EPD_DRAW_ALIGN_CENTER,
                 TUI_BLACK, TUI_WHITE, true);
    }
    if (!R.comic) {
        const EpdRect m = mark_btn();
        tui_stroke_round(m, m.height / 2, S(2), TUI_BLACK, TUI_WHITE);
        tui_text(m.x + m.width / 2, m.y + (m.height - S(28)) / 2, S(26), T("书签"), EPD_DRAW_ALIGN_CENTER, TUI_BLACK,
                 TUI_WHITE, true);
    }
    tui_fill(b, TUI_WHITE);
    tui_fill((EpdRect){0, b.y, W, 2}, TUI_LINE);
    // 两行之间一道细线；按钮不描边，只写字（单色 Material 风格）。/ A hairline between the two rows; buttons are
    // plain labels without outlines (the monochrome Material style).
    tui_fill((EpdRect){32, b.y + S(98), W - 64, 1}, TUI_LINE);
    if (R.comic) {
        // 漫画（照 Treader）：第一行“上一话 / 页码条 / 下一话”（应用说有才亮），第二行左边页码、右边“存图”。
        // Comics (after Treader): "上一话 / page track / 下一话" on the first row (lit only when the app has them), the
        // page number on the left and "存图" on the right of the second.
        static const char* const EP[2] = {N_("‹ 上一话"), N_("下一话 ›")};
        for (int i = 0; i < 2; i++) {
            const EpdRect r = chap_btn(i ? 1 : -1);
            const bool ok = i ? R.has_next : R.has_prev;
            tui_text(r.x + r.width / 2, r.y + (r.height - S(28)) / 2, S(26), T(EP[i]), EPD_DRAW_ALIGN_CENTER,
                     ok ? TUI_BLACK : TUI_LINE, TUI_WHITE, true);
        }
        {
            const EpdRect t = track_rect();
            const EpdRect line = {t.x, t.y + t.height / 2 - S(4), t.width, S(8)};
            tui_stroke_round(line, line.height / 2, 1, TUI_BLACK, TUI_WHITE);
            const int frac = R.npics > 1 ? (int)(R.page * 1000 / (size_t)(R.npics - 1)) : 1000;
            const int fx = R.rtl ? line.x + line.width - line.width * frac / 1000 : line.x + line.width * frac / 1000;
            tui_fill_round((EpdRect){fx - S(12), line.y + line.height / 2 - S(12), S(24), S(24)}, S(12), TUI_BLACK);
        }
        char label[96];
        snprintf(label, sizeof(label), "%u / %d%s", (unsigned)R.page + 1, R.npics, R.rtl ? T("  从右往左") : "");
        const int ly = b.y + S(110) + (S(72) - S(32)) / 2;
        tui_text(32, ly, S(30), label, EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, true);
        if (!R.save_dir[0]) return;
        // 有存图目录：右边“存图”（存过变“已存”）。/ With a save folder: "存图" on the right ("已存" once saved).
        const EpdRect r = tool_btn(3);
        if (R.saved) tui_fill_round(r, r.height / 2, TUI_BLACK);
        else tui_stroke_round(r, r.height / 2, S(2), TUI_BLACK, TUI_WHITE);
        tui_text(r.x + r.width / 2, r.y + (r.height - S(30)) / 2, S(28), R.saved ? T("已存") : T("存图"), EPD_DRAW_ALIGN_CENTER,
                 R.saved ? TUI_WHITE : TUI_BLACK, R.saved ? TUI_BLACK : TUI_WHITE, true);
        return;
    }
    static const char* const CHAP[2] = {N_("‹ 上一章"), N_("下一章 ›")};
    for (int i = 0; i < 2; i++) {
        const EpdRect r = chap_btn(i ? 1 : -1);
        const bool ok = i ? R.chapter + 1 < R.chapters : R.chapter > 0;
        tui_text(r.x + r.width / 2, r.y + (r.height - S(28)) / 2, S(26), T(CHAP[i]), EPD_DRAW_ALIGN_CENTER,
                 ok ? TUI_BLACK : TUI_LINE, TUI_WHITE, true);
    }
    // 进度条：全书百分比，点哪里跳到那附近的章。/ The track: whole-book percent; a tap jumps to the chapter near there.
    {
        const EpdRect t = track_rect();
        size_t ch, off;
        int pct, px;
        tread_position(&ch, &off, &pct, &px);
        const EpdRect line = {t.x, t.y + t.height / 2 - S(4), t.width, S(8)};
        tui_stroke_round(line, line.height / 2, 1, TUI_BLACK, TUI_WHITE);
        const int fx = line.x + line.width * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100;
        tui_fill_round((EpdRect){line.x, line.y, fx - line.x > line.height ? fx - line.x : line.height, line.height}, line.height / 2,
                       TUI_BLACK);
        tui_fill_round((EpdRect){fx - S(12), line.y + line.height / 2 - S(12), S(24), S(24)}, S(12), TUI_BLACK);
    }
    static const char* const LABELS[4] = {N_("目录"), "A−", "A+", N_("排版")};
    for (int i = 0; i < 4; i++) {
        const EpdRect r = tool_btn(i);
        // 字号到头的那一边变灰，点了不动也看得出来。/ The size button at its limit turns gray, so a tap that does
        // nothing is visibly expected.
        // 目录还在后台扫时“目录”也变灰。/ "目录" is gray too while the index scans in the background.
        const bool off = (i == 0 && book_index_pending()) || (i == 1 && R.px - 4 < PX_MIN) || (i == 2 && R.px + 4 > PX_MAX);
        tui_bold(!off);
        tui_text(r.x + r.width / 2, r.y + (r.height - S(32)) / 2, S(30), T(LABELS[i]), EPD_DRAW_ALIGN_CENTER,
                 off ? TUI_GRAY : TUI_BLACK, TUI_WHITE, !off);
        tui_bold(false);
    }
}

/* ---- 排版面板 / Typesetting panel ---- */

// 排版面板按屏高收缩：竖屏还是 84，横屏按可用高度均分，避免面板超出屏幕。
// The typesetting panel shrinks with the screen: 84 in portrait, shared evenly in landscape so it never overflows.
static int ts_row_h(void) {
    const int avail = H - S(130) - S(110);
    const int h = avail / TYPESET_ROWS;
    return h < S(84) ? (h > 1 ? h : 1) : S(84);
}
static int ts_pill_h(void) {
    const int h = ts_row_h() - S(16);
    return h > S(30) ? h : S(30);
}
static EpdRect ts_panel(void) { return (EpdRect){0, H - S(130) - TYPESET_ROWS * ts_row_h() - S(110), W, TYPESET_ROWS * ts_row_h() + S(110)}; }
static int ts_choices(int row) { return row < 3 ? 3 : 2; }
static EpdRect ts_pill(int row, int opt) {
    const EpdRect p = ts_panel();
    const int n = ts_choices(row), gap = S(12), x0 = S(200), w = (W - 32 - x0 - gap * (n - 1)) / n;
    return (EpdRect){x0 + opt * (w + gap), p.y + S(96) + row * ts_row_h(), w, ts_pill_h()};
}
static EpdRect ts_done(void) {
    const EpdRect p = ts_panel();
    return (EpdRect){W - 32 - S(140), p.y + S(20), S(140), S(60)};
}

static void draw_typeset(void) {
    static const char* const NAMES[TYPESET_ROWS] = {N_("行距"), N_("段距"), N_("页边距"), N_("首行缩进"), N_("下划线"), N_("空行")};
    static const char* const CHOICES[TYPESET_ROWS][3] = {
        {N_("紧凑"), N_("标准"), N_("宽松")}, {N_("无"), N_("小"), N_("大")}, {N_("窄"), N_("中"), N_("宽")},
        {N_("按原文"), N_("缩进两字"), ""}, {N_("无"), N_("有"), ""}, {N_("忽略"), N_("保留"), ""},
    };
    const EpdRect p = ts_panel();
    tui_fill(p, TUI_WHITE);
    tui_fill((EpdRect){0, p.y, W, 2}, TUI_BLACK);
    tui_bold(true);
    tui_text(32, p.y + S(30), S(32), T("排版"), EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, false);
    tui_bold(false);
    const EpdRect d = ts_done();
    tui_fill_round(d, d.height / 2, TUI_BLACK);
    tui_text(d.x + d.width / 2, d.y + (d.height - S(28)) / 2, S(26), T("完成"), EPD_DRAW_ALIGN_CENTER, TUI_WHITE, TUI_BLACK, true);
    for (int row = 0; row < TYPESET_ROWS; row++) {
        tui_text(32, p.y + S(96) + row * ts_row_h() + S(14), S(28), T(NAMES[row]), EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, false);
        for (int opt = 0; opt < ts_choices(row); opt++) {
            const EpdRect r = ts_pill(row, opt);
            const bool on = s_style[row] == opt;
            if (on) tui_fill_round(r, r.height / 2, TUI_BLACK);
            else tui_stroke_round(r, r.height / 2, S(2), TUI_BLACK, TUI_WHITE);
            tui_text(r.x + r.width / 2, r.y + (r.height - S(28)) / 2, S(26), T(CHOICES[row][opt]), EPD_DRAW_ALIGN_CENTER,
                     on ? TUI_WHITE : TUI_BLACK, on ? TUI_BLACK : TUI_WHITE, true);
        }
    }
}

static int toc_row_h(void) { return (H - S(110) - S(110)) / TOC_ROWS; }

// 目录右上角的跳转按钮（照 Treader 1.2.2）：不在最后一页写“最后一章”、点了翻到最后一页；在最后一页写“第一章”、点了
// 回第一页；目录只有一页时没有。/ The TOC jump button at the top right (as Treader 1.2.2): "最后一章" before the last
// page turns to it, "第一章" on the last page goes back to page one; absent for a one-page TOC.
static int toc_pages(void) { return (int)((R.chapters + TOC_ROWS - 1) / TOC_ROWS); }
static bool toc_on_last(void) { return R.toc_first / TOC_ROWS + 1 >= toc_pages(); }
static const char* toc_jump_label(void) { return toc_on_last() ? T("第一章") : T("最后一章"); }
static EpdRect toc_jump_rect(void) {
    // 按两种写法里宽的那个定宽，翻到最后一页按钮不变宽窄。/ Sized by the wider of the two labels so the button keeps
    // its width on the last page.
    const int w1 = ttf_text_width_px(S(26), T("最后一章")), w2 = ttf_text_width_px(S(26), T("第一章"));
    const int w = (w1 > w2 ? w1 : w2) + S(40), h = S(56);
    return (EpdRect){W - 32 - w, S(30), w, h};
}

static void draw_toc(void) {
    tui_fill((EpdRect){0, 0, W, H}, TUI_WHITE);
    const EpdRect back = tui_back_rect();
    tui_chevron(back.x + S(24), S(30) + back.height / 2, S(36), -1, S(4), TUI_BLACK);
    tui_bold(true);
    tui_text(back.x + back.width + S(4), S(36), S(36), T("目录"), EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, false);
    tui_bold(false);
    if (toc_pages() > 1) {
        const EpdRect j = toc_jump_rect();
        tui_stroke_round(j, j.height / 2, S(2), TUI_BLACK, TUI_WHITE);
        tui_bold(true);
        tui_text(j.x + j.width / 2, j.y + (j.height - S(28)) / 2, S(26), toc_jump_label(), EPD_DRAW_ALIGN_CENTER, TUI_BLACK,
                 TUI_WHITE, true);
        tui_bold(false);
    }
    const int rh = toc_row_h(), top = S(110);
    char title[96], buf[160];
    for (int i = 0; i < TOC_ROWS && R.toc_first + i < (int)R.chapters; i++) {
        const size_t ch = (size_t)(R.toc_first + i);
        if (book_chapter_title(ch, title, sizeof(title)) != ESP_OK || !title[0])
            snprintf(title, sizeof(title), T("第 %u 节"), (unsigned)ch + 1);
        const int y = top + i * rh;
        tui_bold(ch == R.chapter);
        tui_text(32, y + (rh - S(30)) / 2, S(30), tui_fit(title, S(30), W - 64, buf, sizeof(buf)), EPD_DRAW_ALIGN_LEFT,
                 TUI_BLACK, TUI_WHITE, false);
        tui_bold(false);
        tui_fill((EpdRect){32, y + rh - 1, W - 64, 1}, TUI_LINE);
    }
    char pager[32];
    snprintf(pager, sizeof(pager), "%d / %d", R.toc_first / TOC_ROWS + 1, (int)((R.chapters + TOC_ROWS - 1) / TOC_ROWS));
    const int py = H - S(110);
    tui_chevron(32 + S(40), py + S(55), S(28), -1, S(4), R.toc_first > 0 ? TUI_BLACK : TUI_LINE);
    tui_chevron(W - 32 - S(40), py + S(55), S(28), 1, S(4),
                R.toc_first + TOC_ROWS < (int)R.chapters ? TUI_BLACK : TUI_LINE);
    tui_text(W / 2, py + S(40), S(28), pager, EPD_DRAW_ALIGN_CENTER, TUI_BLACK, TUI_WHITE, true);
}

/* ---- 书签列表 / Bookmark list ---- */

static EpdRect mark_add_rect(void) {
    const int w = ttf_text_width_px(S(26), T("加书签")) + S(40);
    return (EpdRect){W - 32 - w, S(30), w, S(56)};
}
static EpdRect mark_del_rect(int i) {
    const int rh = toc_row_h();
    const int w = ttf_text_width_px(S(24), T("删除")) + S(24);
    return (EpdRect){W - 32 - w, S(110) + i * rh + (rh - S(44)) / 2, w, S(44)};
}

static void draw_marks(void) {
    tui_fill((EpdRect){0, 0, W, H}, TUI_WHITE);
    const EpdRect back = tui_back_rect();
    tui_chevron(back.x + S(24), S(30) + back.height / 2, S(36), -1, S(4), TUI_BLACK);
    tui_bold(true);
    tui_text(back.x + back.width + S(4), S(36), S(36), T("书签"), EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, false);
    tui_bold(false);
    const EpdRect a = mark_add_rect();
    tui_stroke_round(a, a.height / 2, S(2), TUI_BLACK, TUI_WHITE);
    tui_text(a.x + a.width / 2, a.y + (a.height - S(28)) / 2, S(26), T("加书签"), EPD_DRAW_ALIGN_CENTER, TUI_BLACK,
             TUI_WHITE, true);
    if (!R.nmarks) {
        tui_text(W / 2, H / 2 - S(20), S(30), T("还没有书签"), EPD_DRAW_ALIGN_CENTER, TUI_GRAY, TUI_WHITE, false);
        return;
    }
    const int rh = toc_row_h(), top = S(110);
    char title[96], buf[160];
    for (int i = 0; i < TOC_ROWS && R.mark_first + i < R.nmarks; i++) {
        const tos_read_mark_t* m = &R.marks[R.mark_first + i];
        if (book_chapter_title(m->chapter, title, sizeof(title)) != ESP_OK || !title[0])
            snprintf(title, sizeof(title), T("第 %u 节"), (unsigned)m->chapter + 1);
        const int y = top + i * rh;
        tui_text(32, y + (rh - S(30)) / 2, S(30), tui_fit(title, S(30), W - 64 - S(120), buf, sizeof(buf)),
                 EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, false);
        const EpdRect d = mark_del_rect(i);
        tui_text(d.x + d.width / 2, d.y + (d.height - S(24)) / 2, S(24), T("删除"), EPD_DRAW_ALIGN_CENTER, TUI_GRAY,
                 TUI_WHITE, false);
        tui_fill((EpdRect){32, y + rh - 1, W - 64, 1}, TUI_LINE);
    }
    char pager[32];
    snprintf(pager, sizeof(pager), "%d / %d", R.mark_first / TOC_ROWS + 1, (R.nmarks + TOC_ROWS - 1) / TOC_ROWS);
    const int py = H - S(110);
    tui_chevron(32 + S(40), py + S(55), S(28), -1, S(4), R.mark_first > 0 ? TUI_BLACK : TUI_LINE);
    tui_chevron(W - 32 - S(40), py + S(55), S(28), 1, S(4), R.mark_first + TOC_ROWS < R.nmarks ? TUI_BLACK : TUI_LINE);
    tui_text(W / 2, py + S(40), S(28), pager, EPD_DRAW_ALIGN_CENTER, TUI_BLACK, TUI_WHITE, true);
}

// 按住图片的菜单（取消 / 删除 / 设为锁屏 / 设为桌面）和删除确认（取消 / 删除），都从底部弹出。/ The hold menu (cancel / delete /
// set as wallpaper) and the delete confirmation (cancel / delete), both rising from the bottom.
static int panel_buttons(void) { return R.view == V_MENU ? 4 : 2; }
static EpdRect panel_rect(void) { return (EpdRect){32, H - S(300), W - 64, S(260)}; }
static EpdRect panel_btn(int i) {
    const EpdRect p = panel_rect();
    const int n = panel_buttons(), gap = S(16), w = (p.width - S(64) - gap * (n - 1)) / n;
    return (EpdRect){p.x + S(32) + i * (w + gap), p.y + p.height - S(32) - S(72), w, S(72)};
}

static void draw_panel(void) {
    const EpdRect p = panel_rect();
    tui_fill_round((EpdRect){p.x - S(4), p.y - S(4), p.width + S(8), p.height + S(8)}, S(26), TUI_WHITE);
    tui_stroke_round(p, S(22), S(3), TUI_BLACK, TUI_WHITE);
    const bool menu = R.view == V_MENU;
    char name[160], buf[160];
    if (R.files) snprintf(name, sizeof(name), "%s", R.files[R.page]);
    else snprintf(name, sizeof(name), "%s", R.title);
    tui_bold(true);
    tui_text(p.x + S(32), p.y + S(28), S(34), menu ? tui_fit(name, S(34), p.width - S(64), buf, sizeof(buf)) : T("删掉这张图？"),
             EPD_DRAW_ALIGN_LEFT, TUI_BLACK, TUI_WHITE, false);
    tui_bold(false);
    tui_text(p.x + S(32), p.y + S(88), S(26), menu ? T("删除，或者设成锁屏壁纸、桌面背景。") : T("从 TF 卡上删掉，删了找不回来。"),
             EPD_DRAW_ALIGN_LEFT, TUI_GRAY, TUI_WHITE, false);
    static const char* const MENU[4] = {N_("取消"), N_("删除"), N_("设为锁屏"), N_("设为桌面")};
    static const char* const CONFIRM[2] = {N_("取消"), N_("删除")};
    const int n = panel_buttons();
    for (int i = 0; i < n; i++) {
        const EpdRect r = panel_btn(i);
        const bool primary = i == n - 1;
        if (primary) tui_fill_round(r, r.height / 2, TUI_BLACK);
        else tui_stroke_round(r, r.height / 2, S(2), TUI_BLACK, TUI_WHITE);
        tui_text(r.x + r.width / 2, r.y + (r.height - S(30)) / 2, S(28), T(menu ? MENU[i] : CONFIRM[i]),
                 EPD_DRAW_ALIGN_CENTER, primary ? TUI_WHITE : TUI_BLACK, primary ? TUI_BLACK : TUI_WHITE, true);
    }
}

static void draw_note(const char* s) {
    const int px = S(26), w = ttf_text_width_px(px, s) + S(48);
    const EpdRect r = {(W - w) / 2, H - S(120), w, S(60)};
    tui_fill_round(r, r.height / 2, TUI_BLACK);
    tui_text(W / 2, r.y + (r.height - px) / 2 - S(2), px, s, EPD_DRAW_ALIGN_CENTER, TUI_WHITE, TUI_BLACK, true);
}

void tread_draw(void) {
    if (R.view == V_TOC) {
        draw_toc();
        return;
    }
    if (R.view == V_MARKS) {
        draw_marks();
        if (R.note) draw_note(R.note);
        return;
    }
    if (pre_take()) {
        // 下一页已经画好了。/ The next page is already drawn.
    } else if (R.comic) comic_draw_page();
    else {
        tui_fill((EpdRect){0, 0, W, H}, TUI_WHITE);
        prepare_pics();
        book_layout_draw_page(tui_fb(), R.page, body_rect(), R.px);
    }
    draw_footer();
    if (R.view == V_BAR) draw_bar();
    if (R.view == V_TYPESET) {
        draw_bar();
        draw_typeset();
    }
    if (R.view == V_MENU || R.view == V_DELETE) draw_panel();
    else if (R.note) draw_note(R.note);
}

bool tread_prefetch(void) {
    index_check(false);
    if (!R.on || R.view != V_PAGE || s_pre_off) return false;
    const size_t next = R.page + 1;
    if (s_pre && s_pre_ok && s_pre_gen == s_gen && s_pre_page == next && s_pre_chapter == R.chapter) return false;
    if (R.comic) {
        if (next >= (size_t)R.npics) return false;
    } else {
        if (!book_layout_complete() && next >= book_layout_page_count()) book_layout_extend(2);
        if (next >= book_layout_page_count()) return false;
        // 下一页有插图的先不预读：解它会把这一页的图放掉。/ Skip a next page with pictures: decoding them would release
        // this page's.
        blk_t* pics[1];
        if (book_layout_page_images(next, pics, 1)) return false;
    }
    if (!s_pre) {
        // 只在最大一块放得下还有余量时才要。/ Take it only when the largest block holds it with room to spare.
        const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (largest < fb_bytes() + 256 * 1024) {
            ESP_LOGW(TAG, "no prefetch: largest PSRAM block %u KB", (unsigned)(largest / 1024));
            s_pre_off = true;
            return false;
        }
        s_pre = heap_caps_aligned_alloc(16, fb_bytes(), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_pre) {
            s_pre_off = true;
            return false;
        }
    }
    const int64_t t0 = esp_timer_get_time();
    const size_t here = R.page;
    uint8_t* const screen = tui_swap_fb(s_pre);
    R.page = next;
    bool ok = true;
    if (R.comic) {
        size_t len = 0;
        uint8_t* data = comic_page_bytes(&len);
        ok = draw_fit(data, len);
        heap_caps_free(data);
    } else {
        tui_fill((EpdRect){0, 0, W, H}, TUI_WHITE);
        book_layout_draw_page(tui_fb(), next, body_rect(), R.px);
    }
    R.page = here;
    tui_swap_fb(screen);
    s_pre_ok = ok;
    s_pre_page = next;
    s_pre_chapter = R.chapter;
    s_pre_gen = s_gen;
    ESP_LOGI(TAG, "prefetched page %u in %lld ms%s", (unsigned)next + 1, (long long)((esp_timer_get_time() - t0) / 1000),
             ok ? "" : " (failed)");
    return true;
}

// 只有共享图片 pictures/ 里的单张图（不是漫画包里的页）能设成壁纸。/ Only a single picture in the shared pictures/
// (not a page inside a comic package) can become the wallpaper.
static bool wallpaper_ok(void) {
    if (!R.on || !R.comic || R.zip) return false;
    char p[700];
    current_picture(p, sizeof(p));
    return !strncmp(p, "/sdcard/pictures/", 17);
}

tread_result_t tread_hold(void) {
    if (R.view != V_PAGE || !wallpaper_ok()) return TREAD_NONE;
    R.view = V_MENU;
    tread_draw();
    return TREAD_REDRAW;
}

// 删掉当前这张：文件夹里的从列表去掉、停在下一张（删的是最后一张就停在新的最后一张），删光了或者只开了一张就关掉。
// Delete the current picture: in a folder it leaves the list and the next one shows (the new last one when it was
// last); with none left, or a single picture open, the page closes.
static tread_result_t delete_current(void) {
    pre_drop();
    char p[700];
    current_picture(p, sizeof(p));
    if (strncmp(p, "/sdcard/pictures/", 17) || remove(p) != 0) {
        ESP_LOGW(TAG, "cannot delete %s", p);
        R.note = T("这张图删不掉");
        tread_draw();
        return TREAD_REDRAW;
    }
    ESP_LOGI(TAG, "deleted %s", p);
    if (!R.files || R.npics <= 1) return TREAD_EXIT;
    free(R.files[R.page]);
    memmove(&R.files[R.page], &R.files[R.page + 1], sizeof(char*) * (size_t)(R.npics - R.page - 1));
    R.npics--;
    if (R.page >= (size_t)R.npics) R.page = (size_t)R.npics - 1;
    R.saved = false;
    R.moved = true;
    R.note = T("已删除");
    tread_draw();
    return TREAD_DELETED;
}

bool tread_picture_path(char* out, size_t cap) {
    if (!wallpaper_ok()) return false;
    current_picture(out, cap);
    return true;
}

/* ---- 翻页和触摸 / Turning and touch ---- */

// 翻一页：章内往前往后，到头进上一章 / 下一章。返回是否动了。/ Turn one page, crossing into the previous or next
// chapter at the ends. Returns whether it moved.
static bool turn(int dir) {
    if (R.comic) {
        const int next = (int)R.page + dir;
        if (next < 0 || next >= R.npics) return false;
        R.page = (size_t)next;
        R.saved = false;
        R.note = NULL;
        R.moved = true;
        return true;
    }
    if (dir > 0) {
        if (!book_layout_complete() && R.page + 1 >= book_layout_page_count()) book_layout_extend(2);
        if (R.page + 1 < book_layout_page_count()) {
            R.page++;
        } else if (R.chapter + 1 < R.chapters) {
            if (!load_chapter(R.chapter + 1, 0, false)) return false;
        } else if (book_index_pending()) {
            // 开头那一段翻完了：等目录扫完再接着翻。/ The opening stretch is done: wait for the index, then go on.
            if (!index_check(true)) return false;
            return turn(dir);
        } else {
            return false;
        }
    } else {
        if (R.page > 0) R.page--;
        else if (R.chapter > 0) {
            if (!load_chapter(R.chapter - 1, 0, true)) return false;
        } else {
            return false;
        }
    }
    // 每翻一页顺手往后排两页，翻到后面不用等。/ Each turn paginates two more pages ahead so later turns never wait.
    if (!book_layout_complete()) book_layout_extend(2);
    R.moved = true;
    return true;
}

tread_result_t tread_turn(int dir, bool* settle) {
    *settle = false;
    if (R.view != V_PAGE) return TREAD_NONE;
    if (R.comic && R.rtl) dir = -dir;
    if (!turn(dir)) {
        // 漫画翻到最后一页再往后：有下一话就打开工具条，“下一话 ›”就在手边（照 Treader）。/ Turning past a comic's last
        // page: with a next episode, open the toolbar so "下一话 ›" is right there (after Treader).
        if (R.comic && dir > 0 && R.has_next) {
            R.view = V_BAR;
            tread_draw();
            return TREAD_REDRAW;
        }
        return TREAD_NONE;
    }
    *settle = s_full_pages > 0 && ++R.turns % s_full_pages == 0;
    tread_draw();
    return TREAD_REDRAW;
}

static bool in_rect(EpdRect r, int x, int y) {
    return r.width > 0 && x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

/* ---- 阅读手势 / Reading gestures ---- */

// 设置里的五个手势（左滑、右滑、上滑、下滑、长按）：0 是内置行为，1–7 见 tos_read_gesture_t。默认全是 0，也就是
// 手指怎么动都还是原来那套（左右滑翻页、按住看图的菜单）。
// The five gestures from Settings (left, right, up, down, hold): 0 is the built-in behaviour and 1-7 are
// tos_read_gesture_t. All default to 0, so fingers keep doing what they always did (side swipes turn pages, holding a
// picture raises its menu).
static int s_gesture[TOS_READ_GESTURE_SLOTS];
// 三键动作：左 / 中 / 右；0 是内置行为。/ Three key actions: left, middle, right; 0 is the built-in behaviour.
static int s_key[TOS_READ_KEY_SLOTS];

void tread_set_gestures(const int* slots) {
    for (int i = 0; i < TOS_READ_GESTURE_SLOTS; i++) {
        const int v = slots ? slots[i] : 0;
        s_gesture[i] = v >= TOS_READ_GESTURE_DEFAULT && v <= TOS_READ_GESTURE_NONE ? v : TOS_READ_GESTURE_DEFAULT;
    }
}

void tread_set_keys(const int* slots) {
    for (int i = 0; i < TOS_READ_KEY_SLOTS; i++) {
        const int v = slots ? slots[i] : 0;
        s_key[i] = v >= TOS_READ_GESTURE_DEFAULT && v <= TOS_READ_GESTURE_NONE ? v : TOS_READ_GESTURE_DEFAULT;
    }
}

void tread_set_full_pages(int pages) {
    s_full_pages = pages == 0 || pages == 5 || pages == 10 || pages == 15 || pages == 30 ? pages : 15;
}

// 电源键翻页：正文显示中短按电源键翻下一页，长按还是电源菜单；默认关。
// Power-key page turn: a short power press turns the next page while the text is showing, a long press still opens
// the power menu; off by default.
static bool s_power_turn;

void tread_set_power_turn(bool on) { s_power_turn = on; }

bool tread_power_turn(void) { return s_power_turn && R.on && R.view == V_PAGE; }

// 全屏：页眉页脚收起，正文占满整屏。换排版后按原来的页首位置回到同一页。
// Full screen: the header strip and footer line go away and the text fills the screen. The layout is redone from the
// current page start so the reader stays on the same page.
static void toggle_fullscreen(void) {
    s_fullscreen = !s_fullscreen;
    if (R.on && !R.comic) {
        const size_t off = book_layout_page_start_offset(R.page);
        if (!load_chapter(R.chapter, off, false)) {
            s_fullscreen = !s_fullscreen;
            R.note = T("全屏排不下");
        }
    }
    tread_draw();
}

tread_result_t tread_do(int action) {
    if (!R.on || action < TOS_READ_GESTURE_PREV || action > TOS_READ_GESTURE_NONE) return TREAD_NONE;
    switch (action) {
        case TOS_READ_GESTURE_PREV:
        case TOS_READ_GESTURE_NEXT:
            // 工具条、目录、菜单开着时先收起，手势不叠在它们上面翻页。/ A toolbar, contents page or menu closes
            // first; the gesture never turns pages underneath it.
            if (R.view != V_PAGE) {
                R.view = V_PAGE;
                tread_draw();
                return TREAD_REDRAW;
            }
            if (!turn(action == TOS_READ_GESTURE_NEXT ? 1 : -1)) return TREAD_NONE;
            tread_draw();
            return TREAD_REDRAW;
        case TOS_READ_GESTURE_TOOLS:
            R.view = R.view == V_BAR ? V_PAGE : V_BAR;
            tread_draw();
            return TREAD_REDRAW;
        case TOS_READ_GESTURE_FULLSCREEN:
            toggle_fullscreen();
            return TREAD_REDRAW;
        case TOS_READ_GESTURE_HOME:
            return TREAD_EXIT;
        case TOS_READ_GESTURE_REFRESH:
            tread_draw();
            return TREAD_SETTLE;
        case TOS_READ_GESTURE_NONE:
            return TREAD_NONE;
        default:
            return TREAD_NONE;
    }
}

tread_result_t tread_gesture(int slot) {
    if (!R.on || slot < 0 || slot >= TOS_READ_GESTURE_SLOTS) return TREAD_NONE;
    return tread_do(s_gesture[slot]);
}

// 换字号：保持当前页首的位置重新排版。/ Change the font size, keeping the current page's first character.
static void set_px(int px) {
    if (px < PX_MIN || px > PX_MAX || px == R.px) return;
    const size_t off = book_layout_page_start_offset(R.page);
    const int old = R.px;
    R.px = px;
    if (!load_chapter(R.chapter, off, false)) {
        ESP_LOGW(TAG, "font size %d -> %d failed in chapter %u: %s", old, px, (unsigned)R.chapter, R.error);
        R.px = old;
        load_chapter(R.chapter, off, false);
    }
}

tread_result_t tread_back(void) {
    if (R.view == V_PAGE) return TREAD_EXIT;
    if (R.view == V_MARKS) R.note = NULL;
    R.view = V_PAGE;
    tread_draw();
    return TREAD_REDRAW;
}

tread_result_t tread_tap(int x, int y, bool* settle) {
    *settle = false;
    if (R.view == V_MENU) {
        // 菜单：“设为锁屏”“设为桌面”交给系统去存，“删除”再问一次，点别处都算取消。/ Menu: "设为壁纸" goes to the system to
        // save, "删除" asks once more, anywhere else cancels.
        const bool set = in_rect(panel_btn(2), x, y), desk = in_rect(panel_btn(3), x, y), del = in_rect(panel_btn(1), x, y);
        R.view = del ? V_DELETE : V_PAGE;
        R.note = set ? T("已设为锁屏壁纸") : desk ? T("已设为桌面背景") : NULL;
        tread_draw();
        return set ? TREAD_WALLPAPER : desk ? TREAD_DESKTOP : TREAD_REDRAW;
    }
    if (R.view == V_DELETE) {
        const bool del = in_rect(panel_btn(1), x, y);
        R.view = V_PAGE;
        R.note = NULL;
        if (del) return delete_current();
        tread_draw();
        return TREAD_REDRAW;
    }
    if (R.view == V_TYPESET) {
        // 点一项马上按当前位置重排并存下；点“完成”或面板外面收起。/ A choice re-paginates at the current position at
        // once and is saved; "完成" or a tap outside closes the panel.
        if (in_rect(ts_done(), x, y) || !in_rect(ts_panel(), x, y)) {
            R.view = in_rect(ts_done(), x, y) ? V_BAR : V_PAGE;
            tread_draw();
            return TREAD_REDRAW;
        }
        for (int row = 0; row < TYPESET_ROWS; row++)
            for (int opt = 0; opt < ts_choices(row); opt++) {
                if (!in_rect(ts_pill(row, opt), x, y) || s_style[row] == opt) continue;
                s_style[row] = opt;
                style_save();
                style_apply();
                const size_t off = book_layout_page_start_offset(R.page);
                load_chapter(R.chapter, off, false);
                tread_draw();
                return TREAD_REDRAW;
            }
        return TREAD_NONE;
    }
    if (R.view == V_TOC) {
        if (y < S(110)) {
            if (x < W / 3) {
                R.view = V_PAGE;
                tread_draw();
                return TREAD_REDRAW;
            }
            const EpdRect j = toc_jump_rect();
            if (toc_pages() > 1 && x >= j.x - S(16) && y < j.y + j.height + S(16)) {
                R.toc_first = toc_on_last() ? 0 : (toc_pages() - 1) * TOC_ROWS;
                draw_toc();
                return TREAD_REDRAW;
            }
            return TREAD_NONE;
        }
        if (y >= H - S(110)) {
            const int step = x < W / 2 ? -TOC_ROWS : TOC_ROWS;
            const int next = R.toc_first + step;
            if (next < 0 || next >= (int)R.chapters) return TREAD_NONE;
            R.toc_first = next;
            draw_toc();
            return TREAD_REDRAW;
        }
        const int i = (y - S(110)) / toc_row_h();
        const int ch = R.toc_first + i;
        if (i < 0 || i >= TOC_ROWS || ch >= (int)R.chapters) return TREAD_NONE;
        if (!load_chapter((size_t)ch, 0, false)) return TREAD_NONE;
        R.view = V_PAGE;
        *settle = true;
        tread_draw();
        return TREAD_REDRAW;
    }
    if (R.view == V_MARKS) {
        if (y < S(110)) {
            if (x < W / 3) {
                R.note = NULL;
                R.view = V_PAGE;
                tread_draw();
                return TREAD_REDRAW;
            }
            if (in_rect(mark_add_rect(), x, y)) {
                R.note = marks_add() ? T("已加书签") : T("书签已满或加不上");
                tread_draw();
                return TREAD_REDRAW;
            }
            return TREAD_NONE;
        }
        if (y >= H - S(110)) {
            const int step = x < W / 2 ? -TOC_ROWS : TOC_ROWS;
            const int next = R.mark_first + step;
            if (next < 0 || next >= R.nmarks) return TREAD_NONE;
            R.mark_first = next;
            R.note = NULL;
            draw_marks();
            return TREAD_REDRAW;
        }
        const int i = (y - S(110)) / toc_row_h();
        const int k = R.mark_first + i;
        if (i < 0 || i >= TOC_ROWS || k >= R.nmarks) return TREAD_NONE;
        if (in_rect(mark_del_rect(i), x, y)) {
            memmove(&R.marks[k], &R.marks[k + 1], (size_t)(R.nmarks - k - 1) * sizeof(R.marks[0]));
            R.nmarks--;
            if (R.mark_first >= R.nmarks) R.mark_first = R.nmarks > 0 ? (R.nmarks - 1) / TOC_ROWS * TOC_ROWS : 0;
            tos_read_marks_save(R.book, R.marks, R.nmarks);
            R.note = T("已删书签");
            tread_draw();
            return TREAD_REDRAW;
        }
        if (!load_chapter(R.marks[k].chapter, R.marks[k].offset, false)) return TREAD_NONE;
        R.note = NULL;
        R.view = V_PAGE;
        *settle = true;
        tread_draw();
        return TREAD_REDRAW;
    }
    if (R.view == V_BAR) {
        if (in_rect(bar_top(), x, y)) {
            if (x < W / 3) return TREAD_EXIT;
            if (in_rect(rot_btn(), x, y)) return rot_step(settle);
            if (!R.comic && in_rect(mark_btn(), x, y)) {
                R.view = V_MARKS;
                R.mark_first = 0;
                R.note = NULL;
                tread_draw();
                return TREAD_REDRAW;
            }
            return TREAD_NONE;
        }
        if (in_rect(bar_bottom(), x, y)) {
            if (R.comic) {
                for (int dir = -1; dir <= 1; dir += 2) {
                    if (!in_rect(chap_btn(dir), x, y) || !(dir < 0 ? R.has_prev : R.has_next)) continue;
                    R.action = dir;
                    return TREAD_EXIT;
                }
                const EpdRect tr = track_rect();
                if (in_rect((EpdRect){tr.x - S(10), tr.y, tr.width + S(20), tr.height}, x, y) && R.npics > 1) {
                    long frac = (long)(x - tr.x) * 1000 / (tr.width > 0 ? tr.width : 1);
                    if (R.rtl) frac = 1000 - frac;
                    long pg = (frac * (R.npics - 1) + 500) / 1000;
                    if (pg < 0) pg = 0;
                    if (pg >= R.npics) pg = R.npics - 1;
                    R.page = (size_t)pg;
                    R.saved = false;
                    R.note = NULL;
                    R.moved = true;
                    *settle = true;
                    tread_draw();
                    return TREAD_REDRAW;
                }
                if (!R.save_dir[0] || R.saved || !in_rect(tool_btn(3), x, y)) return TREAD_NONE;
                if (!comic_save_page()) {
                    snprintf(R.error, sizeof(R.error), "%s", T("这张图存不进 TF 卡"));
                    return TREAD_NONE;
                }
                R.saved = true;
                draw_bar();
                return TREAD_REDRAW;
            }
            for (int dir = -1; dir <= 1; dir += 2) {
                if (!in_rect(chap_btn(dir), x, y)) continue;
                const long ch = (long)R.chapter + dir;
                if (ch < 0 || ch >= (long)R.chapters || !load_chapter((size_t)ch, 0, false)) return TREAD_NONE;
                *settle = true;
                tread_draw();
                return TREAD_REDRAW;
            }
            const EpdRect tr = track_rect();
            if (in_rect((EpdRect){tr.x - S(10), tr.y, tr.width + S(20), tr.height}, x, y) && single_chapter()) {
                // 只有一章：跳到这一章里点的那个比例的位置。/ A single chapter: jump to the tapped fraction of it.
                long frac = (long)(x - tr.x) * 1000 / (tr.width > 0 ? tr.width : 1);
                if (frac < 0) frac = 0;
                if (frac > 1000) frac = 1000;
                const size_t off = (size_t)((uint64_t)R.text.len * (uint64_t)frac / 1000);
                if (!load_chapter(0, off, false)) return TREAD_NONE;
                *settle = true;
                tread_draw();
                return TREAD_REDRAW;
            }
            if (in_rect((EpdRect){tr.x - S(10), tr.y, tr.width + S(20), tr.height}, x, y) && R.chapters > 1) {
                long ch = (long)(x - tr.x) * (long)R.chapters / (tr.width > 0 ? tr.width : 1);
                if (ch < 0) ch = 0;
                if (ch >= (long)R.chapters) ch = (long)R.chapters - 1;
                if (!load_chapter((size_t)ch, 0, false)) return TREAD_NONE;
                *settle = true;
                tread_draw();
                return TREAD_REDRAW;
            }
            if (in_rect(tool_btn(0), x, y)) {
                if (book_index_pending() && !index_check(false)) return TREAD_NONE;
                R.view = V_TOC;
                R.toc_first = (int)(R.chapter / TOC_ROWS) * TOC_ROWS;
                draw_toc();
                return TREAD_REDRAW;
            }
            if (in_rect(tool_btn(1), x, y)) set_px(R.px - 4);
            else if (in_rect(tool_btn(2), x, y)) set_px(R.px + 4);
            else if (in_rect(tool_btn(3), x, y)) R.view = V_TYPESET;
            else return TREAD_NONE;
            tread_draw();
            return TREAD_REDRAW;
        }
        // 点正文收起工具条。/ A tap on the text hides the toolbar.
        R.view = V_PAGE;
        tread_draw();
        return TREAD_REDRAW;
    }
    // 正文：中间一条出工具条，左边三分之一往前，其余往后。/ The text: the middle band opens the toolbar, the left third
    // goes back and the rest forward.
    if (y > H / 3 && y < H * 2 / 3 && x > W / 3 && x < W * 2 / 3) {
        R.view = V_BAR;
        tread_draw();
        return TREAD_REDRAW;
    }
    return tread_turn(x < W / 3 ? -1 : 1, settle);
}

bool tread_take_report(void) {
    // 换章或每翻 5 页报一次进度，退出时另报。/ Report on a chapter change or every five turns; exit reports separately.
    // 目录还在后台扫时先不报：这时的位置是按开头那一段算的。/ Not while the index scans: positions then count from the
    // opening stretch.
    if (!R.moved || book_index_pending()) return false;
    if (++R.since_report < 5) return false;
    R.since_report = 0;
    R.moved = false;
    return true;
}
