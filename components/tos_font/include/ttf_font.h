/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * TTF 字形缓存：可变字体使用变体字重，静态字体补足抗锯齿笔画覆盖率。
 *
 * TTF glyph cache: variable outlines or antialiased bitmap weight synthesis
 * for static faces, rasterized at the current weight onto the framebuffer.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "epdiy.h"
#include "esp_err.h"

#define TTF_SIZE_SMALL 0
#define TTF_SIZE_LARGE 1

#define TTF_FONT_MAX 24
#define TTF_FONT_NAME_MAX 64
#define TTF_FONT_PATH_MAX 160

typedef struct {
    char name[TTF_FONT_NAME_MAX];
    char path[TTF_FONT_PATH_MAX];
} ttf_font_item_t;

typedef struct {
    uint32_t glyphs;
    uint32_t hits;
    uint32_t misses;
    int64_t read_us;
    int64_t raster_us;
    int64_t total_us;
} ttf_bench_stats_t;

#define TTF_FONT_BUILTIN "builtin"

/// 卡上这个字体是不是和内置字体同一个家族（按 name 表的家族名）。/ Whether this card font is the built-in font's
/// family (by the family name in its name table).
bool ttf_font_path_is_builtin_family(const char* path);

/// 灰阶字覆盖率伽马。小于 1 抬中间覆盖率，抗锯齿边缘更深；满墨仍是 0。
/// Coverage gamma for gray glyphs. Below 1 lifts mid coverage so AA edges are darker; full ink stays 0.
#ifndef TTF_COVER_GAMMA
#define TTF_COVER_GAMMA 0.6f
#endif

esp_err_t ttf_font_init(void);
esp_err_t ttf_font_open(const char* path);
esp_err_t ttf_font_open_builtin(void);
/// 控制任务独占传字体时切内置并暂停 SD 打开；停服后解除，保留字体设置。/ Switch to built-in and suspend SD opens on the owner task for font transfer; resume after stop without changing settings.
esp_err_t ttf_font_suspend_sd(bool suspend);
/// SD 字体是否正处于暂停（传书期间）。/ Whether SD font opens are suspended (during transfer).
bool ttf_font_sd_suspended(void);
bool ttf_font_is_builtin(void);
bool ttf_font_path_is_builtin(const char* path);
void ttf_font_unload(void);
/// 别的任务（阅读页预排版）用字体画字时拿着这把锁，换字体和卸字体会等它放开；主循环自己画字不用拿。
/// Other tasks (the reader's prep) hold this while drawing glyphs, so switching or unloading the font waits for them;
/// the main loop's own drawing needs no lock.
void ttf_font_lock(void);
void ttf_font_unlock(void);
int ttf_font_scan(void);
int ttf_font_count(void);
const ttf_font_item_t* ttf_font_item(int index);
const char* ttf_font_path(void);
const char* ttf_font_display_name(void);
bool ttf_font_ready(void);
int ttf_ascender(int size);
int ttf_ascender_px(int pixel_height);

/// Colors use 8-bit EPD shades: 0x00 black, 0xFF white; output uses the high nibble.
void ttf_draw_text(
    uint8_t* framebuffer, int x, int y, int size, const char* text,
    enum EpdFontFlags align, uint8_t fg, uint8_t bg
);

void ttf_draw_text_px(
    uint8_t* framebuffer, int x, int y, int pixel_height, const char* text,
    enum EpdFontFlags align, uint8_t fg, uint8_t bg
);
/// 覆盖率过半才落墨，像素只有 fg/bg。/ Ink only when coverage is over half; pixels are fg/bg only.
void ttf_draw_text_px_bw(
    uint8_t* framebuffer, int x, int y, int pixel_height, const char* text,
    enum EpdFontFlags align, uint8_t fg, uint8_t bg
);

void ttf_measure_line(int size, const char* text, int* above, int* below);
void ttf_measure_line_px(int pixel_height, const char* text, int* above, int* below);
int ttf_text_width_px(int pixel_height, const char* text);
void ttf_set_weight(int wght);
int ttf_get_weight(void);
/// 基础字重：加载字体时和各页用完粗体后恢复到它（设置 › 显示 › 系统对比度）。/ Base weight: applied when a font loads and
/// restored by pages after bold text (Settings › Display › System contrast).
void ttf_set_base_weight(int wght);
int ttf_base_weight(void);
/// 文字平滑（设置 › 显示 › 文字平滑，默认开）。关掉时字的每个像素按墨量取整成全黑或全白（和黑白画字同一个阈值），屏上只剩黑白，
/// 翻页不留灰边残影；字形缓存不变，换了马上生效。/ Text smoothing (Settings › Display › Smooth text, on by default). Off rounds every
/// glyph pixel to full ink or none (the same threshold as black-and-white text), leaving only black and white on the
/// panel so page turns leave no gray-edge ghosting; the glyph cache is unchanged and the switch applies at once.
void ttf_set_smooth(bool on);
bool ttf_smooth(void);

void ttf_font_cache_clear(void);
void ttf_bench_begin(void);
void ttf_bench_end(ttf_bench_stats_t* out);
