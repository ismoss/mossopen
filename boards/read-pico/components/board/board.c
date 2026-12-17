/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：小纸 Pico 的 tos_board.h 实现（睡眠和关机在 power.c）：开机、墨水屏扫描时序、触摸、屏下三键、PMU 电源键和电量、
 * TF 卡。代码原样搬自 main/tos_main.c 和 main/display.c，行为不变。
 *
 * English: Read Pico's tos_board.h implementation (sleep and power-off are in power.c): bring-up, panel scan timing,
 * touch, the three keys below the panel, the PMU power key and battery, and the TF card. The code moved as is from
 * main/tos_main.c and main/display.c, with unchanged behavior.
 *
 * 冻结：VCOM 只从 PMU 读，不写；不写 SY7636A 的 VCOM / VLDO / 放电 / 延时。
 * Frozen: VCOM is only read from the PMU, never written; no writes to the SY7636A VCOM / VLDO / discharge / delay.
 */

#include "tos_board.h"

#include "board_priv.h"
#include "e0470_epaper_waveform.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pico_battery.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "read_pico_board.h"
#include "read_pico_epd_timing.h"
#include "read_pico_init.h"
#include "read_pico_pmu.h"
#include "read_pico_pmu_protocol.h"
#include "read_pico_sd.h"
#include "tos_board_waveform_smooth.h"

// 日志标签沿用系统的，日志内容和搬家前一样。/ Keeps the system's log tag so logs read as before the move.
static const char* TAG = "tos";

// 屏下三键：触摸坐标 y ≥ 1300，每键 160 宽（同 Treader ui_menu）。/ Keys below the panel: touch y >= 1300, 160 wide each
// (as in Treader ui_menu).
#define KEY_AREA_TOP 1300
#define KEY_PITCH 160
#define KEY_COUNT 3

static read_pico_handle_t s_hw;

/* ---- 开机 / Bring-up ---- */

esp_err_t tos_board_init(tos_board_hw_t* out) {
    const esp_err_t err = read_pico_init(&s_hw);
    if (err != ESP_OK) return err;
    int vcom = 0;
    bool vcom_ok = false;
    for (int i = 0; i < 3 && s_hw.pmu_ready; i++) {
        if (read_pico_pmu_vcom_get(&vcom) == ESP_OK) {
            epd_set_vcom((uint16_t)vcom);
            vcom_ok = true;
            break;
        }
    }
    if (!vcom_ok) ESP_LOGW(TAG, "panel VCOM unset, keeping board default");
    board_power_bind(s_hw.touch, s_hw.sensor);

    out->hl = s_hw.hl;
    out->framebuffer = s_hw.framebuffer;
    out->touch_ready = s_hw.touch_ready;

    epd_poweron();
    // 屏幕轨打开后 SY7636A 才在线，I2C 普查放在这之后。/ The SY7636A answers only with the rails on, so the I2C
    // census comes after.
    read_pico_i2c_census_take();
    return ESP_OK;
}

/* ---- 墨水屏 / Panel ---- */

const EpdWaveform* tos_board_waveform(void) { return &E0470_WAVEFORM; }

const EpdWaveform* tos_board_follow_waveform(void) { return &E0470_FOLLOW_WAVEFORM; }
const EpdWaveform* tos_board_gray8_waveform(void) { return &E0470_GRAY8_WAVEFORM; }
// 整页柔和表：中灰到中灰的两对反向脉冲交错开（照 mossread 的 display_main_normal_waveform）。主页翻页和设置滚动
// 都从它派生，没有可用的 37 相 GL16 表就退回默认。/ The whole-page soft table: two opposite pulse pairs of each
// mid-gray transition are interleaved (as mossread's display_main_normal_waveform does). Launcher page turns and
// settings scrolling both derive from it; falls back to the default without a usable 37-phase GL16 table.
const EpdWaveform* tos_board_normal_waveform(void) {
    static EpdWaveformPhases phases;
    static const EpdWaveformPhases* ranges[] = {&phases};
    static EpdWaveformMode mode = {MODE_GL16, 1, ranges};
    static const EpdWaveformMode* modes[] = {&mode};
    static EpdWaveform waveform = {.num_modes = 1, .num_temp_ranges = 1, .mode_data = modes};
    if (phases.luts) return &waveform;
    const EpdWaveform* base = tos_board_water_waveform();
    const EpdWaveformPhases* original = e0470_waveform_phases(base, MODE_GL16);
    if (!original || !original->luts || original->phases != E0470_GL16_FRAMES || original->phase_times) return base;
    uint8_t* data = heap_caps_malloc(E0470_GL16_FRAMES * 16 * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return base;
    memcpy(data, original->luts, E0470_GL16_FRAMES * 16 * 4);
    for (int to = 1; to < 15; ++to)
        for (int from = 0; from < 16; ++from)
            if (to != from) tos_board_soften_gray_pair(data, original, to, from);
    phases = (EpdWaveformPhases){E0470_GL16_FRAMES, data, NULL};
    waveform.temp_intervals = base->temp_intervals;
    return &waveform;
}
// 设置滚动在整页柔和表上再撤掉末尾四相补白（照 mossread 的 display_settings_scroll_waveform）：滚多少格都不累积
// 灰底。/ Settings scrolling additionally drops the four trailing whitening phases from the soft table (as mossread's
// display_settings_scroll_waveform does), so any number of notches never builds a gray floor.
const EpdWaveform* tos_board_settings_scroll_waveform(void) {
    static EpdWaveformPhases phases;
    static const EpdWaveformPhases* ranges[] = {&phases};
    static EpdWaveformMode mode = {MODE_GL16, 1, ranges};
    static const EpdWaveformMode* modes[] = {&mode};
    static EpdWaveform waveform = {.num_modes = 1, .num_temp_ranges = 1, .mode_data = modes};
    if (phases.luts) return &waveform;
    const EpdWaveform* base = tos_board_normal_waveform();
    const EpdWaveformPhases* original = e0470_waveform_phases(base, MODE_GL16);
    if (!original || !original->luts || original->phases != E0470_GL16_FRAMES || original->phase_times) return base;
    uint8_t* data = heap_caps_malloc(E0470_GL16_FRAMES * 16 * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return base;
    memcpy(data, original->luts, E0470_GL16_FRAMES * 16 * 4);
    for (int f = E0470_FULL_DU_FRAMES; f < E0470_GL16_FRAMES; ++f) memset(data + (f * 16 + 15) * 4, 0, 4);
    phases = (EpdWaveformPhases){E0470_GL16_FRAMES, data, NULL};
    waveform.temp_intervals = base->temp_intervals;
    return &waveform;
}
// 主页刷新模式「水波纹」：黑/白端点单向驱动，中灰用原 GL16 相位（照 mossread display_main_water_waveform）。/ Main
// refresh mode "water": directional endpoints with the original GL16 midgray phases.
static int board_water_endpoint_action(const EpdWaveformPhases* bw, int f, int to, int from) {
    if (to == from) return 0;
    if (f < bw->phases) return e0470_phase_action(bw, f, to, from);
    return to == 15 && f < bw->phases + 4 ? 2 : 0;
}
const EpdWaveform* tos_board_water_waveform(void) {
    static uint8_t data[E0470_GL16_FRAMES][16][4];
    static EpdWaveformPhases phases;
    static const EpdWaveformPhases* ranges[] = {&phases};
    static EpdWaveformMode mode = {MODE_GL16, 1, ranges};
    static const EpdWaveformMode* modes[] = {&mode};
    static EpdWaveform waveform = {.num_modes = 1, .num_temp_ranges = 1, .mode_data = modes};
    if (phases.luts) return &waveform;
    const EpdWaveformPhases* bw = e0470_waveform_phases(&E0470_WAVEFORM, MODE_DU);
    const EpdWaveformPhases* gl = e0470_waveform_phases(&E0470_WAVEFORM, MODE_GL16);
    if (!bw || !gl || !bw->luts || !gl->luts || bw->phases != E0470_FULL_DU_FRAMES ||
        gl->phases != E0470_GL16_FRAMES || bw->phase_times || gl->phase_times)
        return &E0470_WAVEFORM;
    memset(data, 0, sizeof(data));
    for (int to = 0; to < 16; ++to)
        for (int from = 0; from < 16; ++from)
            for (int f = 0; f < E0470_GL16_FRAMES; ++f) {
                const int action = to == from ? 0 : to == 0 || to == 15
                    ? board_water_endpoint_action(bw, f, to, from) : e0470_phase_action(gl, f, to, from);
                data[f][to][from / 4] |= (uint8_t)(action << (6 - 2 * (from % 4)));
            }
    phases = (EpdWaveformPhases){E0470_GL16_FRAMES, (const uint8_t*)data, NULL};
    waveform.temp_intervals = E0470_WAVEFORM.temp_intervals;
    return &waveform;
}
// 主页刷新模式「快刷」：完整 DU 表只留变化像素，等灰不驱动（照 mossread display_main_bw_waveform）。/ Main refresh
// mode "fast": the full DU table with equal-grey transitions cleared.
const EpdWaveform* tos_board_bw_waveform(void) {
    static uint8_t data[E0470_FULL_DU_FRAMES][16][4];
    static EpdWaveformPhases phases;
    static const EpdWaveformPhases* ranges[] = {&phases};
    static EpdWaveformMode mode = {MODE_DU, 1, ranges};
    static const EpdWaveformMode* modes[] = {&mode};
    static EpdWaveform waveform = {.num_modes = 1, .num_temp_ranges = 1, .mode_data = modes};
    if (phases.luts) return &waveform;
    const EpdWaveformPhases* bw = e0470_waveform_phases(&E0470_WAVEFORM, MODE_DU);
    if (!bw || !bw->luts || bw->phases != E0470_FULL_DU_FRAMES || bw->phase_times) return &E0470_WAVEFORM;
    memcpy(data, bw->luts, sizeof(data));
    for (int f = 0; f < E0470_FULL_DU_FRAMES; ++f)
        for (int v = 0; v < 16; ++v)
            data[f][v][v / 4] &= (uint8_t)~(3u << (6 - 2 * (v % 4)));
    phases = (EpdWaveformPhases){E0470_FULL_DU_FRAMES, (const uint8_t*)data, NULL};
    waveform.temp_intervals = E0470_WAVEFORM.temp_intervals;
    return &waveform;
}
// 小纸官方固件补全刷也用裁剪过的表，VCOM 开机读一次不再变。/ The Read Pico vendor firmware cleans up with the trimmed
// tables too, and VCOM is read once at boot.
const EpdWaveform* tos_board_cleanup_waveform(void) { return NULL; }
bool tos_board_epd_vcom_changed(void) { return false; }

// 20 相完整/原厂 DU 按厂家时序走 FULL；只有触摸笔迹用的 8 帧跟随 DU 走 FAST。
// 20-phase full / vendor DU uses FULL timing; the 8-frame FOLLOW DU used for ink trails uses FAST.
void tos_board_epd_prepare(const EpdWaveform* waveform, enum EpdDrawMode mode, bool bulk_io) {
    const bool fast = (mode & 0xF) == MODE_DU && waveform == &E0470_FOLLOW_WAVEFORM;
    read_pico_epd_use_scan(fast ? READ_PICO_EPD_SCAN_FAST : READ_PICO_EPD_SCAN_FULL);
    // 高层刷新保持整屏扫描；两条63行可用队列在第127行入队前启动。后台联网时 TLS 和 Wi-Fi 缓冲都在 PSRAM，和喂行抢带宽。
    // High-level updates scan the full panel; two 63-slot queues start before line 127 is enqueued. While online, TLS
    // and Wi-Fi buffers in PSRAM compete with line feeding.
    epd_lcd_set_prefill_lines(bulk_io ? 127 : (fast ? 64 : 32));
}

void tos_board_epd_prepare_turn(const EpdWaveform* waveform) {
    (void)waveform;
    read_pico_epd_use_scan(READ_PICO_EPD_SCAN_FAST);
    epd_lcd_set_prefill_lines(127);
}

bool tos_board_epd_release_drive(void) { return read_pico_epd_release_drive(); }

int tos_board_epd_underrun(void) {
    read_pico_epd_set_pclk(READ_PICO_EPD_PCLK_MIN_MHZ);
    return READ_PICO_EPD_PCLK_MIN_MHZ;
}

/* ---- 触摸和按键 / Touch and keys ---- */

esp_err_t tos_board_touch_read(tos_touch_t* out) {
    cst836u_touch_t t = {0};
    const esp_err_t err = cst836u_read(s_hw.touch, &t);
    if (err != ESP_OK) return err;
    out->touched = t.touched;
    out->count = t.count;
    out->x = t.x;
    out->y = t.y;
    return ESP_OK;
}

int tos_board_key_hit(int x, int y) {
    if (y < KEY_AREA_TOP) return -1;
    const int k = x / KEY_PITCH;
    return k < KEY_COUNT ? k : -1;
}

int tos_board_take_power_key_kind(void) {
    if (!s_hw.pmu_ready) return 0;
    const int k = read_pico_pmu_take_power_key();
    return k == 2 ? 2 : (k == 1 ? 1 : 0);
}
bool tos_board_take_power_key(void) { return tos_board_take_power_key_kind() == 1; }

// 小纸 Pico 没有实体翻页键。/ Read Pico has no physical page keys.
int tos_board_take_page_key(void) { return 0; }

/* ---- 电源 / Power ---- */

// 电量按电池静置电压查表（pico_battery.c），不用电源芯片自己算的百分比：它的表中低段偏高，3.7 V 只剩一成左右时还显示
// 四成多。/ The level comes from the battery's rest voltage via a table (pico_battery.c), not the power chip's own
// percentage: its table reads high in the middle and low range, still showing over 40% at 3.7 V with about a tenth left.
static pico_battery_t s_battery;

bool tos_board_battery(int* percent, bool* charging) {
    if (!s_hw.pmu_ready || read_pico_pmu_refresh() != ESP_OK) return false;
    const pmu_snapshot_t* p = read_pico_pmu_get();
    if (!(p->flags & PMU_STATUS_BATTERY_VALID) || p->battery_mv == 0) return false;
    const bool on_charge = p->charge_state == PMU_CHARGE_CHARGING;
    const bool full = p->charge_state == PMU_CHARGE_FULL_INFERRED;
    *percent = pico_battery_update(&s_battery, p->battery_mv, on_charge, full, esp_timer_get_time() / 1000);
    *charging = on_charge;
    return true;
}

/* ---- 时钟 / Clock ---- */

// 时钟在 PMU 里（CW32 的 RTC），断电也走。/ The clock lives in the PMU (the CW32 RTC) and runs without power.
bool tos_board_frontlight_get(tos_frontlight_t* out) { (void)out; return false; }
void tos_board_set_internal_call(tos_board_internal_call_t call) { (void)call; }
esp_err_t tos_board_frontlight_set(const tos_frontlight_t* state) { (void)state; return ESP_ERR_NOT_SUPPORTED; }

bool tos_board_rtc_get(int64_t* unix_sec) {
    if (!s_hw.pmu_ready || read_pico_pmu_cmd(PMU_CMD_TIME_GET, NULL, 0) != ESP_OK) return false;
    const pmu_snapshot_t* p = read_pico_pmu_get();
    if (!p || !p->time_synced || !p->unix_sec) return false;
    *unix_sec = p->unix_sec;
    return true;
}

esp_err_t tos_board_rtc_set(int64_t unix_sec) {
    if (!s_hw.pmu_ready) return ESP_ERR_INVALID_STATE;
    const uint32_t t = (uint32_t)unix_sec;
    const uint8_t payload[4] = {(uint8_t)t, (uint8_t)(t >> 8), (uint8_t)(t >> 16), (uint8_t)(t >> 24)};
    return read_pico_pmu_cmd(PMU_CMD_TIME_SYNC, payload, sizeof(payload));
}

/* ---- TF 卡 / TF card ---- */

bool tos_board_card_ready(void) {
    read_pico_sd_check();
    read_pico_sd_info_t info;
    esp_err_t err = read_pico_sd_get_info(&info);
    for (int i = 0; i < 150 && err == ESP_ERR_NOT_FINISHED; i++) {
        vTaskDelay(pdMS_TO_TICKS(20));
        err = read_pico_sd_get_info(&info);
    }
    if (err == ESP_OK && info.mounted) return true;
    if (!info.present) return false;
    ESP_LOGI(TAG, "card present but not mounted, remounting");
    if (read_pico_sd_remount() != ESP_OK) return false;
    return read_pico_sd_get_info(&info) == ESP_OK && info.mounted;
}
