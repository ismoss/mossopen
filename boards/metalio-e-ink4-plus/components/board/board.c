/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：Metalio E-Ink4-Plus 的 tos_board.h 实现：I2C 和 TCA9555、墨水屏（EPDiy 板子定义加 TPS65185 上电顺序）、
 * FT6336U 触摸和边框虚拟键、电源键和音量键、BQ27220 电量和 CX25601N 充电状态、TF 卡、浅睡 / 深睡 / 关机。引脚和顺序
 * 照 Metalio 官方固件（MIT）和 Free-Ink SDK 的 BoardConfig/MetalioPlusEpd。实物验收范围见 README.md。
 *
 * English: Metalio E-Ink4-Plus implementation of tos_board.h: I2C and the TCA9555, the panel (EPDiy board
 * definition plus the TPS65185 power-up order), FT6336U touch and the bezel virtual keys, the power and volume keys,
 * BQ27220 battery and CX25601N charge state, the TF card, light sleep / deep sleep / power-off. Pins and sequences
 * follow the Metalio stock firmware (MIT) and the Free-Ink SDK's BoardConfig/MetalioPlusEpd. See README.md for
 * the current scope of hardware acceptance.
 *
 * 冻结：不写充电芯片的充电参数和私有寄存器；VCOM 只用出厂值或默认值，不提供修改入口。
 * Frozen: no charger settings or private registers are written; VCOM uses the factory or default value with no way
 * to change it.
 */

#include "tos_board.h"

#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include "metalio_sleep.h"
#include "metalio_keys.h"
#include "metalio_power.h"
#include "metalio_sound.h"
#include "metalio_wake_snapshot.h"
#include "tos_net.h"

#include "bq27220.h"
#include "cx25601n.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/sdmmc_host.h"
#include "e0470_epaper_waveform.h"
#include "epd_display.h"
#include "epdiy.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_private/regi2c_ctrl.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
#include "soc/regi2c_bias.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "fca9555.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ft6336u.h"
#include "frontlight_pwm.h"
#include "pcf8563.h"
#include "output_lcd/lcd_driver.h"
#include "sc7a20h.h"
#include "sdmmc_cmd.h"
#include "tos_board_waveform_smooth.h"
#include "tps65185.h"

static const char* TAG = "metalio";

/* ---- 引脚 / Pins ---- */

#define PIN_I2C_SDA GPIO_NUM_0
#define PIN_I2C_SCL GPIO_NUM_1
// TCA9555 的中断，和加速度计 INT1 线与。/ TCA9555 interrupt, wired-AND with the accelerometer INT1.
#define PIN_EXP_INT GPIO_NUM_2
#define I2C_HZ 100000

static const gpio_num_t PIN_DATA[8] = {GPIO_NUM_8, GPIO_NUM_9, GPIO_NUM_10, GPIO_NUM_11,
                                       GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_14, GPIO_NUM_15};
#define PIN_XCL GPIO_NUM_16
#define PIN_XLE GPIO_NUM_17
#define PIN_XOE GPIO_NUM_18
#define PIN_XSTL GPIO_NUM_4
#define PIN_MODE GPIO_NUM_19
#define PIN_SPV GPIO_NUM_35
#define PIN_BORDER GPIO_NUM_37
#define PIN_CKV GPIO_NUM_40

#define PIN_SD_CLK GPIO_NUM_24
#define PIN_SD_CMD GPIO_NUM_25
#define PIN_SD_D0 GPIO_NUM_20

// TCA9555 各脚（FCA9555 驱动兼容）。/ TCA9555 pins (the FCA9555 driver is compatible).
#define X_VCOM_CTRL FCA9555_P00
#define X_PWRUP FCA9555_P01
#define X_WAKEUP FCA9555_P02
#define X_PA_EN FCA9555_P04
#define X_SCREEN_EN FCA9555_P05  // 屏幕和摄像头电源 / Screen and camera rail
#define X_PWR_GOOD FCA9555_P07   // 输入 / Input
#define X_VOL_UP FCA9555_P10     // 输入，低有效 / Input, active low
#define X_VOL_DOWN FCA9555_P11   // 输入，低有效 / Input, active low
#define X_TOUCH_RST FCA9555_P12  // 高 = 运行（和 4G、摄像头共用）/ High = run (shared with 4G and camera)
#define X_POWER_OFF FCA9555_P13  // 关机脉冲给电源芯片 / Power-off pulses to the power IC
#define X_SHARED_EN FCA9555_P14  // 共享外围电源；本机 TPS 应答依赖此轨 / Shared peripheral rail; required for TPS ACK
#define X_POWER_KEY FCA9555_P17  // 输入，低有效 / Input, active low
// 输入脚：P0.6 P0.7 / P1.0 P1.1 P1.5 P1.6 P1.7，其余输出。/ Inputs: P0.6 P0.7 / P1.0 P1.1 P1.5 P1.6 P1.7; the rest are
// outputs.
#define X_INPUT_MASK METALIO_INPUT_MASK

/* ---- 面板 / Panel ---- */

// E0470A14-AF：1216×684，8 位总线，20 MHz。/ E0470A14-AF: 1216x684, 8-bit bus, 20 MHz.
static const EpdDisplay_t METALIO_DISPLAY = {
    .width = 1216,
    .height = 684,
    .bus_width = 8,
    .bus_speed = 20,
    .default_waveform = NULL,
};
// 一行 340 个像素钟（17.0 µs）：304 数据 + LE 9 + 前沿 4 + 行尾 23；CKV 高 15.9 µs。照官方固件的行时序。
// A 340-clock line (17.0 us): 304 data + LE 9 + porch 4 + end 23; CKV high 15.9 us. The stock firmware's line timing.
#define LINE_LE 9
#define LINE_PORCH 4
#define LINE_END 23
#define LINE_CKV_HIGH 159
// Default -1.20 V when the read-only factory record is absent or invalid.
#define DEFAULT_VCOM_MV 1200
// TPS65185 上电顺序（官方固件）。/ TPS65185 power-up order (stock firmware).
#define TPS_UPSEQ0 0xE4
#define TPS_UPSEQ1 0x55
#define PANEL_PCLK_SAFE_MHZ 16

/* ---- 触摸与按键 / Touch and keys ---- */

// 边框虚拟键在触摸坐标 y≈1600，x 在 100 / 200 / 300 附近。/ Bezel virtual keys at touch y about 1600, x near 100 / 200
// / 300.
#define VKEY_Y 1600
#define VKEY_TOL 40
static const int VKEY_X[3] = {100, 200, 300};
// 电源键按住超过这么久不算短按（再久电源芯片会强制关机）。/ A power-key hold longer than this is not a short press
// (longer still and the power IC forces power off).

/* ---- 电量 / Battery ---- */

// 放电曲线（mV，每 10 % 一点），照官方固件的实测。/ Discharge curve (mV, one point per 10 %), from the stock
// firmware's measurement.
static const uint16_t DISCHARGE_MV[11] = {3300, 3481, 3565, 3624, 3663, 3702, 3757, 3828, 3919, 4021, 4211};

/* ---- 状态 / State ---- */

static i2c_master_bus_handle_t s_bus;
static fca9555_handle_t s_exp;
static tps65185_handle_t s_tps;
static ft6336u_handle_t s_touch;
static bq27220_handle_t s_gauge;
static cx25601n_handle_t s_charger;
static sc7a20h_handle_t s_acc;
static pcf8563_handle_t s_rtc;
static frontlight_pwm_t s_light;
static tos_board_internal_call_t s_internal_call;
void tos_board_set_internal_call(tos_board_internal_call_t call) { s_internal_call=call; }
static metalio_panel_state_t s_panel;
static SemaphoreHandle_t s_io_lock, s_key_gate;
static portMUX_TYPE s_event_lock = portMUX_INITIALIZER_UNLOCKED;
static uint16_t s_out;  // TCA9555 输出脚当前值 / Current TCA9555 output levels
static int s_vcom_mv = DEFAULT_VCOM_MV;
// 上电时换成了新读到的 VCOM（见 tos_board_epd_vcom_changed）。/ VCOM switched to a newly read value at power-on (see
// tos_board_epd_vcom_changed).
static volatile bool s_vcom_changed;
static sdmmc_card_t* s_card;
static int64_t s_card_retry_ms;

// Retained read-only evidence: no calibration/register changes or wake policy.
#define DEEP_TRACE_MAGIC 0x4d445431u
static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint16_t input,output;
    uint32_t uptime_ms;
    int irq;
} s_deep_trace;
static char s_wake_snapshot[240],s_deep_previous[200];

static SemaphoreHandle_t s_key_sem;
static metalio_keys_t s_keys;
static bool s_keys_paused=true;
static bool s_key_irq_ready;

/* ---- TCA9555 ---- */

static bool exp_write(uint16_t mask, uint16_t value) {
    if (s_exp == NULL) return false;
    xSemaphoreTake(s_io_lock, portMAX_DELAY);
    const uint16_t next = (uint16_t)((s_out & ~mask) | (value & mask));
    for (int attempt = 0; attempt < 3; attempt++) {
        if (fca9555_set_output(s_exp, 0, next & 0xFF) == ESP_OK && fca9555_set_output(s_exp, 1, next >> 8) == ESP_OK) {
            s_out = next;
            xSemaphoreGive(s_io_lock);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    ESP_LOGE(TAG, "TCA9555 write failed");
    xSemaphoreGive(s_io_lock);
    return false;
}

static bool exp_read(uint16_t* in) {
    uint8_t p0 = 0, p1 = 0;
    if (!s_exp) return false;
    xSemaphoreTake(s_io_lock, portMAX_DELAY);
    const bool ok = fca9555_read_input(s_exp, 0, &p0) == ESP_OK && fca9555_read_input(s_exp, 1, &p1) == ESP_OK;
    xSemaphoreGive(s_io_lock);
    if (!ok) return false;
    *in = (uint16_t)(p0 | (p1 << 8));
    // 其他读端口的操作也会清掉 INT，必须保留其按键采样。/ Any port read clears INT, so preserve key observations here.
    bool changed=false;
    const int64_t now=esp_timer_get_time()/1000;
    portENTER_CRITICAL(&s_event_lock);
    if (!s_keys_paused && s_key_sem) {
        changed=!s_keys.valid || ((s_keys.candidate^*in)&METALIO_KEYS_MASK)!=0;
        metalio_keys_sample(&s_keys,*in,now);
    }
    portEXIT_CRITICAL(&s_event_lock);
    if (changed) xSemaphoreGive(s_key_sem);
    return true;
}

/* ---- EPDiy 板子定义 / EPDiy board definition ---- */

static void drive_low(gpio_num_t pin) {
    gpio_reset_pin(pin);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    gpio_set_level(pin, 0);
}

static void epd_board_init(uint32_t row_width) {
    (void)row_width;
    drive_low(PIN_XOE);
    drive_low(PIN_MODE);
    drive_low(PIN_BORDER);
    lcd_bus_config_t bus = {0};
    // 8 位面板：用不到的高 8 根重复 D7（同官方固件）。/ 8-bit panel: the unused upper lanes repeat D7 (as in the stock
    // firmware).
    for (int i = 0; i < 16; i++) bus.data[i] = PIN_DATA[i < 8 ? i : 7];
    bus.clock = PIN_XCL;
    bus.ckv = PIN_CKV;
    bus.start_pulse = PIN_XSTL;
    bus.leh = PIN_XLE;
    bus.stv = PIN_SPV;
    const LcdEpdConfig_t config = {
        .pixel_clock = (size_t)METALIO_DISPLAY.bus_speed * 1000 * 1000,
        .line = {.le_high_time = LINE_LE, .line_front_porch = LINE_PORCH, .line_end = LINE_END,
                 .ckv_high_time = LINE_CKV_HIGH},
        .bus_width = METALIO_DISPLAY.bus_width,
        .bus = bus,
    };
    epd_lcd_init(&config, METALIO_DISPLAY.width, METALIO_DISPLAY.height);
}

static void epd_board_deinit(void) {
    gpio_set_level(PIN_XOE, 0);
    gpio_set_level(PIN_MODE, 0);
    epd_lcd_deinit();
    exp_write(X_VCOM_CTRL | X_PWRUP | X_WAKEUP, 0);
}

static void epd_board_set_ctrl(epd_ctrl_state_t* state, const epd_ctrl_state_t* const mask) {
    if (mask->ep_output_enable) gpio_set_level(PIN_XOE, state->ep_output_enable ? 1 : 0);
    if (mask->ep_mode) gpio_set_level(PIN_MODE, state->ep_mode ? 1 : 0);
}

static bool wait_power_good_pin(int timeout_ms) {
    for (int t = 0; t < timeout_ms; t++) {
        uint16_t in = 0;
        if (exp_read(&in) && (in & X_PWR_GOOD)) return true;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

static bool wait_rails_good(int timeout_ms) {
    for (int t = 0; t < timeout_ms; t++) {
        bool good = false;
        if (tps65185_rails_good(s_tps, &good) == ESP_OK && good) return true;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

static bool panel_stop(void* context) {
    epd_ctrl_state_t* state=context;
    const epd_ctrl_state_t mask = {.ep_output_enable = true, .ep_mode = true, .ep_stv = true};
    state->ep_stv = false;
    state->ep_output_enable = false;
    state->ep_mode = false;
    epd_board_set_ctrl(state, &mask);
    // 面板手册：XOE 拉低至少 12 µs 后才能断高压。/ Panel datasheet: XOE low for at least 12 us before the rails drop.
    esp_rom_delay_us(12);
    bool ok = exp_write(X_VCOM_CTRL | X_PWRUP, 0);
    bool down = false;
    for (int i=0; i<40; i++) {
        uint16_t in;
        if (exp_read(&in) && !(in & X_PWR_GOOD)) { down=true; break; }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ok = exp_write(X_WAKEUP, 0) && ok;
    if (!ok || !down) ESP_LOGE(TAG, "panel power-off unconfirmed; next refresh will retry");
    vTaskDelay(pdMS_TO_TICKS(100));
    return ok && down;
}

static void epd_board_poweroff(epd_ctrl_state_t* state) {
    const metalio_panel_io_t io={.context=state,.stop=panel_stop};
    (void)metalio_panel_poweroff(&s_panel,&io);
}

// WAKEUP 拉高、PWRUP 低时芯片待机，能走 I2C；PWRUP 的上升沿开升压。/ WAKEUP high with PWRUP low is standby, where I2C
// works; the rising edge of PWRUP starts the boost converters.
static bool epd_power_on_once(epd_ctrl_state_t* state) {
    const epd_ctrl_state_t mask = {.ep_output_enable = true, .ep_mode = true, .ep_stv = true};
    gpio_set_level(PIN_BORDER, 0);
    state->ep_output_enable = false;
    state->ep_stv = true;
    state->ep_mode = false;
    epd_board_set_ctrl(state, &mask);
    if (!exp_write(X_WAKEUP | X_PWRUP | X_VCOM_CTRL, X_WAKEUP)) return false;
    // 唤醒后等 50 ms 再走 I2C，和官方固件（以及 kiikoread、CrossMux）一致；原来只等 5 ms，芯片没就绪时上电顺序可能写不进。
    // 只在冷上电时花这一次（刷新之间高压保持着）。/ Wait 50 ms after WAKEUP before I2C, as the stock firmware (and
    // kiikoread, CrossMux) do; 5 ms could write the power-up sequence before the chip is ready. Paid only on a cold
    // power-up (the rails stay up between refreshes).
    vTaskDelay(pdMS_TO_TICKS(50));
    if (s_tps == NULL && tps65185_init(s_bus, TPS65185_ADDR_DEFAULT, I2C_HZ, &s_tps) != ESP_OK) {
        ESP_LOGE(TAG, "TPS65185 does not answer");
        return false;
    }
    if (tps65185_set_power_up_sequence(s_tps, TPS_UPSEQ0, TPS_UPSEQ1) != ESP_OK) return false;
    if (!exp_write(X_PWRUP | X_VCOM_CTRL, X_PWRUP | X_VCOM_CTRL)) return false;
    if (!wait_power_good_pin(200)) {
        ESP_LOGE(TAG, "TPS65185 PWR_GOOD did not rise");
        return false;
    }
    if (tps65185_set_enable(s_tps, TPS65185_ENABLE_ALL) != ESP_OK) return false;
    // The UART worker only caches calibration. Adopt it at a full power-on,
    // before panel output, never in the middle of a refresh or warm resume.
    unsigned factory_vcom;
    if(metalio_sound_vcom(&factory_vcom) && (int)factory_vcom!=s_vcom_mv) {
        // 高压轨现在每刷一次就断，新值下一次上电就生效；再让系统整屏 GC16 一次（照 Metalio 官方固件）。/ The rails
        // now drop after every update, so a new value takes effect at the next power-on; also have the system do one
        // full GC16 (after the Metalio vendor firmware).
        ESP_LOGI(TAG,"VCOM %d -> %u mV",s_vcom_mv,factory_vcom);
        s_vcom_mv=(int)factory_vcom;
        s_vcom_changed=true;
    }
    if (tps65185_set_vcom_mv(s_tps, (unsigned)s_vcom_mv) != ESP_OK) return false;
    if (!wait_rails_good(200)) {
        ESP_LOGE(TAG, "TPS65185 rails not good");
        return false;
    }
    state->ep_output_enable = true;
    const epd_ctrl_state_t oe = {.ep_output_enable = true};
    epd_board_set_ctrl(state, &oe);
    return true;
}

static bool warm_power_good(void* context) { (void)context; return wait_power_good_pin(50); }
static bool warm_rails_good(void* context) { (void)context; return wait_rails_good(50); }
static bool warm_vcom(void* context) {
    (void)context;
    return tps65185_set_enable(s_tps,TPS65185_ENABLE_ALL)==ESP_OK && exp_write(X_VCOM_CTRL,X_VCOM_CTRL);
}
static void warm_output(void* context) {
    epd_ctrl_state_t* state=context;
    state->ep_output_enable=true;
    gpio_set_level(PIN_XOE,1);
}
static bool panel_resume(void* context) {
    const metalio_power_io_t io={context,warm_power_good,warm_rails_good,warm_vcom,warm_output};
    return metalio_power_resume(&io);
}
static bool panel_start(void* context) { return epd_power_on_once(context); }
static void panel_delay(void* context,unsigned ms) { (void)context;vTaskDelay(pdMS_TO_TICKS(ms)); }
static void epd_board_poweron(epd_ctrl_state_t* state) {
    const metalio_panel_io_t io={state,panel_resume,panel_start,panel_stop,panel_delay};
    if (!metalio_panel_poweron(&s_panel,&io)) ESP_LOGE(TAG,"panel power-on failed; next refresh will retry");
}

static void epd_board_measure_vcom(epd_ctrl_state_t* state) { (void)state; }

// 官方固件也按 25 °C 选波形。/ The stock firmware also assumes 25 C for the waveform.
static float epd_board_temperature(void) { return 25.0f; }

static void epd_board_set_vcom(int mv) { s_vcom_mv = mv; }
static bool panel_ready(void) { return s_panel.ready && !s_panel.fault; }

static const EpdBoardDefinition METALIO_EPD_BOARD = {
    .init = epd_board_init,
    .deinit = epd_board_deinit,
    .set_ctrl = epd_board_set_ctrl,
    .poweron = epd_board_poweron,
    .measure_vcom = epd_board_measure_vcom,
    .poweroff = epd_board_poweroff,
    .set_vcom = epd_board_set_vcom,
    .get_temperature = epd_board_temperature,
    .gpio_set_direction = NULL,
    .gpio_read = NULL,
    .gpio_write = NULL,
    .power_ready = panel_ready,
};

/* ---- 按键任务 / Key task ---- */

// 扩展口中断一来就读一次按键脚，记下电源键短按和音量键按下；有键按着时每 50 ms 再看，免得漏了松开。
// When the expander interrupt fires, read the key pins once and record power-key short presses and volume-key presses;
// while a key is held, look again every 50 ms so a release is not missed.
static void IRAM_ATTR exp_isr(void* arg) {
    (void)arg;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_key_sem, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void key_task(void* arg) {
    (void)arg;
    bool read_ok=true;
    for (;;) {
        portENTER_CRITICAL(&s_event_lock);
        const bool irq_idle=s_key_irq_ready && gpio_get_level(PIN_EXP_INT)!=0;
        const unsigned wait_ms=metalio_keys_wait_ms(&s_keys,read_ok,irq_idle);
        portEXIT_CRITICAL(&s_event_lock);
        // 空闲等中断；消抖、按住、读取失败或 IRQ 卡低时轮询。/ Poll while debouncing, held, retrying or IRQ remains low.
        xSemaphoreTake(s_key_sem,wait_ms ? pdMS_TO_TICKS(wait_ms) : portMAX_DELAY);
        xSemaphoreTake(s_key_gate, portMAX_DELAY);
        uint16_t in = 0;
        read_ok=exp_read(&in);
        xSemaphoreGive(s_key_gate);
    }
}

/* ---- 开机 / Bring-up ---- */

static bool sound_amplifier(bool enabled) {
    return exp_write(X_PA_EN,enabled ? X_PA_EN : 0);
}

static void release_holds(void) {
    // 深睡时锁住的脚开机后还锁着，会把总线拉死。/ Pins latched for deep sleep stay latched after reset and would
    // pin the bus.
    const gpio_num_t pins[] = {GPIO_NUM_6, GPIO_NUM_7, PIN_DATA[0], PIN_DATA[1], PIN_DATA[2], PIN_DATA[3], PIN_DATA[4], PIN_DATA[5],
                               PIN_DATA[6], PIN_DATA[7], PIN_XCL, PIN_XLE, PIN_XOE, PIN_XSTL, PIN_SPV, PIN_CKV,
                               PIN_MODE, PIN_BORDER, PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, GPIO_NUM_21, GPIO_NUM_22, GPIO_NUM_23, PIN_I2C_SDA, PIN_I2C_SCL};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) gpio_hold_dis(pins[i]);
}

// S31 软重启（包括崩溃后的重启）不复位外设：上次留下的 GPIO 中断使能、唤醒设置和挂着的中断标志还在，装中断服务前先清掉
// （照 Metalio 官方固件）。2 是扩展口中断，3、5、61 是官方用作中断的脚，这里一并清。/ A software reset on the S31
// (including the one after a crash) does not reset peripherals: GPIO interrupt enables, wake settings and pending flags
// from the last run remain, so clear them before installing the ISR service (after the Metalio vendor firmware). Pin 2
// is the expander interrupt; 3, 5 and 61 are the pins the vendor firmware uses for interrupts.
static void clear_retained_irqs(void) {
    const gpio_num_t pins[] = {PIN_EXP_INT, GPIO_NUM_3, GPIO_NUM_5, GPIO_NUM_61};
    uint64_t retained = 0;
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        const gpio_num_t pin = pins[i];
        if (GPIO.pin[pin].int_ena) retained |= 1ull << pin;
        gpio_intr_disable(pin);
        gpio_wakeup_disable(pin);
        gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
        if (pin < 32) gpio_ll_clear_intr_status(&GPIO, 1u << pin);
        else gpio_ll_clear_intr_status_high(&GPIO, 1u << (pin - 32));
    }
    if (retained) ESP_LOGW(TAG, "boot: cleared retained GPIO interrupts 0x%llx", (unsigned long long)retained);
}

// S31 MPLL 校准要的启动偏置（12/12，乐鑫提交 9726078b；醒来时由 tools/idf_s31_sleep_clock.py 补进 IDF 的代码重写）。
// The startup bias the S31 MPLL calibration needs (12/12, Espressif commit 9726078b; rewritten on every wake by the IDF
// fix in tools/idf_s31_sleep_clock.py).
static void s31_bias_init(void) {
    REGI2C_WRITE_MASK(I2C_BIAS, I2C_BIAS_DREG_1P1, 12);
    REGI2C_WRITE_MASK(I2C_BIAS, I2C_BIAS_DREG_1P1_PVT, 12);
    ESP_LOGI(TAG, "S31 MPLL bias %u/%u", (unsigned)REGI2C_READ_MASK(I2C_BIAS, I2C_BIAS_DREG_1P1),
             (unsigned)REGI2C_READ_MASK(I2C_BIAS, I2C_BIAS_DREG_1P1_PVT));
}

static bool boot_shared(void* context) { (void)context; return exp_write(X_SHARED_EN,X_SHARED_EN); }
static bool boot_screen(void* context) { (void)context; return exp_write(X_SCREEN_EN,X_SCREEN_EN); }
static void boot_settle(void* context,unsigned ms) { (void)context;vTaskDelay(pdMS_TO_TICKS(ms)); }
static esp_err_t init_expander(void) {
    fca9555_config_t cfg = FCA9555_CONFIG_DEFAULT();
    cfg.i2c_addr = 0x20;
    cfg.scl_speed_hz = I2C_HZ;
    cfg.int_gpio = PIN_EXP_INT;
    esp_err_t err = fca9555_init(s_bus, &cfg, &s_exp);
    if (err != ESP_OK) return err;
    // Sample retained hardware BEFORE normal boot changes latches, directions or
    // rails. Reading both inputs acknowledges INT only after its level is saved.
    const int irq_before=gpio_get_level(PIN_EXP_INT);
    fca9555_map_t raw={0};
    const esp_err_t sampled=metalio_wake_snapshot(s_exp,&raw);
    const uint32_t causes=esp_sleep_get_wakeup_causes();
    snprintf(s_wake_snapshot,sizeof(s_wake_snapshot),"wake snapshot: causes=0x%lx ext1=0x%llx irq=%d raw=%s in=0x%04x out=0x%04x cfg=0x%04x",
             (unsigned long)causes,(unsigned long long)esp_sleep_get_ext1_wakeup_status(),irq_before,
             sampled==ESP_OK ? "ok" : esp_err_to_name(sampled),raw.input,raw.output,raw.config);
    if((causes&(1u<<ESP_SLEEP_WAKEUP_EXT1)) && s_deep_trace.magic==DEEP_TRACE_MAGIC) {
        snprintf(s_deep_previous,sizeof(s_deep_previous),"deep retained: in=0x%04x out=0x%04x irq=%d uptime=%lu ms changed_inputs=0x%04x",
                 s_deep_trace.input,s_deep_trace.output,s_deep_trace.irq,(unsigned long)s_deep_trace.uptime_ms,
                 sampled==ESP_OK ? (raw.input^s_deep_trace.input)&X_INPUT_MASK : 0);
    }
    s_deep_trace.magic=0;
    // 先定输出值再改方向；依次恢复 P14、P5 后才访问 SD/TPS。/ Set latches before directions, then restore
    // shared P14 before screen P5; SD and TPS must wait until both have settled.
    s_out = 0;
    if (!exp_write(0xFFFF, X_TOUCH_RST)) return ESP_FAIL;
    if (fca9555_set_config(s_exp, 0, X_INPUT_MASK & 0xFF) != ESP_OK) return ESP_FAIL;
    if (fca9555_set_config(s_exp, 1, X_INPUT_MASK >> 8) != ESP_OK) return ESP_FAIL;
    const metalio_boot_rails_io_t io={NULL,boot_shared,boot_screen,boot_settle};
    return metalio_power_boot_rails(&io) ? ESP_OK : ESP_FAIL;
}

static void init_touch(void) {
    // 复位脉冲：低 10 ms，再等 300 ms 芯片起来。/ Reset pulse: low for 10 ms, then 300 ms for the chip to start.
    exp_write(X_TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    exp_write(X_TOUCH_RST, X_TOUCH_RST);
    vTaskDelay(pdMS_TO_TICKS(300));
    if (ft6336u_init(s_bus, FT6336U_ADDR_DEFAULT, I2C_HZ, &s_touch) != ESP_OK) {
        s_touch = NULL;
        ESP_LOGW(TAG, "FT6336U not ready");
    }
}

static void init_keys(void) {
    s_key_sem = xSemaphoreCreateBinary();
    if (s_key_sem == NULL) return;
    const gpio_config_t io = {
        .pin_bit_mask = 1ull << PIN_EXP_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&io);
    gpio_install_isr_service(0);
    s_key_irq_ready=gpio_isr_handler_add(PIN_EXP_INT, exp_isr, NULL)==ESP_OK;
    uint16_t initial=0xffff;
    if (exp_read(&initial)) metalio_keys_reset(&s_keys,initial,esp_timer_get_time()/1000);
    else metalio_keys_reset_unknown(&s_keys,esp_timer_get_time()/1000);
    if (xTaskCreate(key_task, "metalio_keys", 3072, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "key task allocation failed");
        gpio_isr_handler_remove(PIN_EXP_INT);
        vSemaphoreDelete(s_key_sem);
        s_key_sem=NULL;
        return;
    }
    portENTER_CRITICAL(&s_event_lock);
    s_keys_paused=false;
    portEXIT_CRITICAL(&s_event_lock);
    xSemaphoreGive(s_key_sem);
}

// TF 卡 DMA 中转缓冲。文件缓冲在 PSRAM，SDMMC 读写时每次都要临时借一块内部 DMA 内存（默认一次 8 KB）再还，
// 内部内存因此被切碎；这里第一次挂载时拿 4 KB 一直留着反复用，拿不到就照旧临时借。/ TF-card DMA bounce buffer. File
// buffers live in PSRAM, so every SDMMC transfer otherwise borrows internal DMA memory (8 KB by default) and gives it
// back, fragmenting internal RAM; this takes 4 KB on the first mount and keeps reusing it, falling back to borrowing
// when it cannot be had.
#define SD_DMA_BOUNCE 4096
static void* sd_dma_bounce(void) {
    static void* buf;
    if (!buf) buf = heap_caps_aligned_alloc(64, SD_DMA_BOUNCE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    return buf;
}

// 只有片内的缓冲才让 TF 卡 DMA 直接读写；PSRAM 里的数据一律经上面的片内中转缓冲（照 Metalio 官方固件）：S31 上 DMA
// 和缓存同时访问 PSRAM 不稳。/ Only internal buffers go straight to the card DMA; PSRAM data always passes through the
// internal bounce buffer above (after the Metalio vendor firmware): DMA and the cache touching PSRAM together is not
// reliable on the S31.
static bool sd_buffer_ok(int slot, const void* buf, size_t size) {
    return esp_ptr_internal(buf) && sdmmc_host_check_buffer_alignment(slot, buf, size);
}

static esp_err_t mount_card(void) {
    if (s_card != NULL) return ESP_OK;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    // 1 线 20 MHz：同型号板子 4 线写入测过失败（CrossMux 记录）。/ 1-bit at 20 MHz: 4-bit writes failed on this
    // board model (CrossMux notes).
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    host.dma_aligned_buffer = sd_dma_bounce();
    host.check_buffer_alignment = sd_buffer_ok;
    // 中转一次搬 8 块（4 KB），不是默认的 1 块。/ Eight blocks (4 KB) per bounce, not the default one.
    host.unaligned_multi_block_rw_max_chunk_size = SD_DMA_BOUNCE / 512;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = PIN_SD_CLK;
    slot.cmd = PIN_SD_CMD;
    slot.d0 = PIN_SD_D0;
    slot.d1 = slot.d2 = slot.d3 = GPIO_NUM_NC;
    slot.cd = slot.wp = GPIO_NUM_NC;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_sdmmc_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };
    const esp_err_t err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mount, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        ESP_LOGW(TAG, "card mount failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t tos_board_init(tos_board_hw_t* out) {
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    s_io_lock=xSemaphoreCreateMutex();
    s_key_gate=xSemaphoreCreateMutex();
    if (!s_io_lock || !s_key_gate) return ESP_ERR_NO_MEM;
    s31_bias_init();
    release_holds();
    // 浅睡时射频电源域保持通电（Wi-Fi 照样关着，只是不断电）：没开自动省电时 IDF 不保存射频寄存器，断电后射频时钟开关
    // 全清零，可驱动记的时钟引用还在，醒来开 Wi-Fi 不再重开这几路时钟，esp_phy_enable 断言崩溃（0.0.34 crash.log）。
    // 代价是浅睡多一点静态漏电。/ Keep the modem power domain up in light sleep (Wi-Fi still off, just not unpowered):
    // without power management IDF saves no modem registers, so a power-down clears the modem clock gates while the
    // driver's clock references remain; on waking, starting Wi-Fi does not re-enable those clocks and esp_phy_enable
    // asserts (0.0.34 crash.log). The cost is a little static leakage in light sleep.
    if (esp_sleep_pd_config(ESP_PD_DOMAIN_MODEM,ESP_PD_OPTION_ON)!=ESP_OK) ESP_LOGW(TAG,"modem domain pin failed");
    clear_retained_irqs();
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = -1,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) return err;
    if (init_expander() != ESP_OK) {
        // 没有扩展口就开不了屏电源。/ Without the expander the panel cannot be powered.
        ESP_LOGE(TAG, "TCA9555 not found");
        return ESP_FAIL;
    }

    // UART settling/handshake overlaps the remaining peripheral bring-up.
    // NVS/cache access uses the existing internal-stack helper. A retained or
    // persistent factory value is available before the very first panel rail-on.
    if(s_internal_call) s_internal_call(metalio_sound_load_vcom,NULL);
    const esp_err_t sound=metalio_sound_init(sound_amplifier);
    if(sound!=ESP_OK) ESP_LOGW(TAG,"sound unavailable: %s",esp_err_to_name(sound));
    epd_init(&METALIO_EPD_BOARD, &METALIO_DISPLAY, EPD_LUT_64K);
    epd_set_rotation(EPD_ROT_INVERTED_PORTRAIT);
    esp_log_level_set("epdiy", ESP_LOG_WARN);
    epd_set_vcom(DEFAULT_VCOM_MV);
    e0470_waveform_init();
    epd_set_leading_skip(true);
    out->hl = epd_hl_init(&E0470_WAVEFORM);
    out->framebuffer = epd_hl_get_framebuffer(&out->hl);
    if (out->framebuffer == NULL) return ESP_ERR_NO_MEM;

    init_touch();
    out->touch_ready = s_touch != NULL;

    // 加速度计 INT1 和扩展口中断线与：先关掉，免得它误报唤醒。/ The accelerometer INT1 is wired-AND with the
    // expander interrupt; power it down so it cannot raise false wakes.
    sc7a20h_config_t acc = {.i2c_addr = SC7A20H_ADDR_DEFAULT, .int1_gpio = GPIO_NUM_NC, .sensor = SC7A20H_CONFIG_IDLE};
    if (sc7a20h_init(s_bus, &acc, &s_acc) == ESP_OK) {
        // GPIO2 is shared even when pickup is disabled; retain open-drain/low policy for cleanup retries.
        (void)sc7a20h_set_interrupt_mode(s_acc,true,true);
        const esp_err_t disabled=sc7a20h_disable_motion(s_acc);
        const esp_err_t powered=sc7a20h_power_down(s_acc);
        if (disabled!=ESP_OK || powered!=ESP_OK) ESP_LOGW(TAG,"IMU park incomplete; sleep will recheck IRQ");
    } else s_acc = NULL;

    if (bq27220_init(s_bus, BQ27220_ADDR_DEFAULT, I2C_HZ, &s_gauge) != ESP_OK) s_gauge = NULL;
    if (cx25601n_init(s_bus, CX25601N_ADDR_DEFAULT, I2C_HZ, &s_charger) != ESP_OK) s_charger = NULL;
    if (pcf8563_init(s_bus, 0x51, I2C_HZ, &s_rtc) != ESP_OK) s_rtc=NULL;
    if (frontlight_pwm_init(&s_light, GPIO_NUM_6, GPIO_NUM_7) != ESP_OK) ESP_LOGW(TAG, "frontlight unavailable");
    init_keys();
    (void)mount_card();
    ESP_LOGI(TAG,"peripherals: touch=%d motion=%d gauge=%d charger=%d rtc=%d frontlight=%d sd=%d",
             s_touch!=NULL,s_acc!=NULL,s_gauge!=NULL,s_charger!=NULL,s_rtc!=NULL,s_light.ready,s_card!=NULL);
    // USB can enumerate after the early snapshot was taken. Emit it only now,
    // and keep a bounded card log so wake evidence survives a missed USB window.
    ESP_LOGI(TAG,"%s",s_wake_snapshot);
    if(s_deep_previous[0]) ESP_LOGI(TAG,"%s",s_deep_previous);
    if(s_card) {
        struct stat trace_file;
        if(stat("/sdcard/TreaderOS/deep-wake.log",&trace_file)!=0 || trace_file.st_size<16384) {
            FILE* trace=fopen("/sdcard/TreaderOS/deep-wake.log","ab");
            if(trace) {
                fprintf(trace,"%s\n%s\n",s_wake_snapshot,s_deep_previous);
                fclose(trace);
            }
        }
    }
    // Read the independent clock even on warm boots, when ESP system time may survive reset.
    if (s_rtc) {
        int64_t utc=0;
        const esp_err_t clock=pcf8563_get(s_rtc,&utc);
        if (clock==ESP_OK) ESP_LOGI(TAG,"RTC UTC seconds: %lld",(long long)utc);
        else ESP_LOGW(TAG,"RTC calendar unavailable at boot: %s",esp_err_to_name(clock));
    }

    epd_poweron();
    // 保留输入/电源处理，屏幕暂时故障由后续刷新重试。/ Keep input and power handling alive; refreshes retry the panel.
    if (!panel_ready()) ESP_LOGW(TAG,"panel unavailable at boot; UI and power keys remain active");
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
// 设置滚动在整页柔和表上再撤掉末尾四相补白（照 mossread）：滚多少格都不累积灰底。/ Settings scrolling additionally
// drops the four trailing whitening phases from the soft table (as in mossread), so any number of notches never builds a
// gray floor.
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
// 补全刷、整屏刷和恢复用完整的 48 相表（照 Metalio 官方固件）：裁剪表省时间，但压残影不如完整表。/ Cleanups, full
// refreshes and recovery use the full 48-phase tables (after the Metalio vendor firmware): the trimmed ones save time
// but clear ghosting less well.
const EpdWaveform* tos_board_cleanup_waveform(void) { return &E0470_FULL_WAVEFORM; }
bool tos_board_epd_vcom_changed(void) {
    const bool changed=s_vcom_changed;
    s_vcom_changed=false;
    return changed;
}

// 行队列 104 格，预填最多约 200 行；联网时多预填。/ Line queues hold 104 slots, so prefill stays under about 200
// lines; more while online.
// 供数不足时退到 16 MHz，以前一直退着到重启。这块板的行长是固定钟数，16 MHz 下每帧长 25%，波形每一相都多驱动
// 25%，日常刷屏偏离原厂节奏，残影和发灰更重（小纸退频时按目标帧时长重算行长，帧长不变）。现在不在联网（喂行最紧张的时候）、
// 又连续 PCLK_RESTORE_AFTER 次刷屏没出事，就回到 20 MHz；回去后又欠载，下次要等的次数翻倍。
// An underrun drops to 16 MHz, which used to last until reboot. This board's line length is a fixed clock count, so at
// 16 MHz every frame is 25% longer and each waveform phase drives 25% more, off the stock timing, with heavier ghosting
// and graying (Read Pico recomputes the line length for its target frame time, so its frame length holds). Now, away
// from networking (when feeding is tightest) and after PCLK_RESTORE_AFTER updates without trouble, it returns to
// 20 MHz; an underrun after that doubles the wait next time.
#define PCLK_RESTORE_AFTER 20
#define PCLK_RESTORE_MAX 320
static bool s_pclk_slow;
static bool s_pclk_restored;
static int s_pclk_clean;
static int s_pclk_wait = PCLK_RESTORE_AFTER;

void tos_board_epd_prepare(const EpdWaveform* waveform, enum EpdDrawMode mode, bool bulk_io) {
    (void)waveform;
    (void)mode;
    if (s_pclk_slow) {
        if (bulk_io) s_pclk_clean = 0;
        else if (++s_pclk_clean > s_pclk_wait) {
            epd_set_lcd_pixel_clock_MHz(METALIO_DISPLAY.bus_speed);
            s_pclk_slow = false;
            s_pclk_restored = true;
            ESP_LOGI(TAG, "pixel clock back to %d MHz after %d clean updates", METALIO_DISPLAY.bus_speed, s_pclk_wait);
        }
    }
    epd_lcd_set_prefill_lines(bulk_io ? 192 : 128);
}

void tos_board_epd_prepare_turn(const EpdWaveform* waveform) {
    tos_board_epd_prepare(waveform, MODE_GL16, false);
}

// 面板驱动随高压轨一起由 EPDiy 断。/ The panel drive drops with the rails through EPDiy.
bool tos_board_epd_release_drive(void) {
    epd_ctrl_state_t* state=epd_ctrl_state();
    state->ep_output_enable=false;
    state->ep_mode=false;
    gpio_set_level(PIN_XOE,0);
    gpio_set_level(PIN_MODE,0);
    s_panel.ready=false;
    if (!s_panel.rails_on) return !s_panel.fault;
    const bool pin=exp_write(X_VCOM_CTRL,0);
    const bool reg=tps65185_set_enable(s_tps, TPS65185_ENABLE_ALL & ~TPS65185_ENABLE_VCOM) == ESP_OK;
    return pin && reg;
}

int tos_board_epd_underrun(void) {
    if (!s_pclk_slow && s_pclk_restored && s_pclk_wait < PCLK_RESTORE_MAX) s_pclk_wait *= 2;
    s_pclk_slow = true;
    s_pclk_clean = 0;
    epd_set_lcd_pixel_clock_MHz(PANEL_PCLK_SAFE_MHZ);
    return PANEL_PCLK_SAFE_MHZ;
}

/* ---- 触摸和按键 / Touch and keys ---- */

// 芯片坐标本来就是竖屏（0..683 × 0..1215），边框虚拟键在 y≈1600，不截断。/ Chip coordinates are already portrait
// (0..683 x 0..1215); the bezel keys sit at y about 1600, so nothing is clamped.
esp_err_t tos_board_touch_read(tos_touch_t* out) {
    ft6336u_touch_t t;
    const esp_err_t err = ft6336u_read(s_touch, &t);
    if (err != ESP_OK) return err;
    out->touched = t.count > 0;
    out->count = t.count;
    out->x = t.x;
    out->y = t.y;
    return ESP_OK;
}

// 按位置对应：左 = 返回，中 = 主页，右 = 最近。/ Mapped by position: left = back, middle = home, right = recent.
int tos_board_key_hit(int x, int y) {
    if (y < VKEY_Y - VKEY_TOL || y > VKEY_Y + VKEY_TOL) return -1;
    for (int k = 0; k < 3; k++) {
        if (x >= VKEY_X[k] - VKEY_TOL && x <= VKEY_X[k] + VKEY_TOL) return k;
    }
    return -1;
}

int tos_board_take_power_key_kind(void) {
    portENTER_CRITICAL(&s_event_lock);
    const int kind=metalio_keys_take_power_kind(&s_keys);
    portEXIT_CRITICAL(&s_event_lock);
    return kind;
}
bool tos_board_take_power_key(void) { return tos_board_take_power_key_kind() == 1; }

int tos_board_take_page_key(void) {
    portENTER_CRITICAL(&s_event_lock);
    const int page=metalio_keys_take_page(&s_keys);
    portEXIT_CRITICAL(&s_event_lock);
    return page;
}

/* ---- 电源 / Power ---- */

static int voltage_to_percent(int mv) {
    if (mv <= DISCHARGE_MV[0]) return 0;
    for (int i = 1; i < 11; i++) {
        if (mv <= DISCHARGE_MV[i]) {
            return (i - 1) * 10 + (mv - DISCHARGE_MV[i - 1]) * 10 / (DISCHARGE_MV[i] - DISCHARGE_MV[i - 1]);
        }
    }
    return 100;
}

bool tos_board_battery(int* percent, bool* charging) {
    uint16_t mv = 0;
    if (s_gauge == NULL || bq27220_voltage_mv(s_gauge, &mv) != ESP_OK) return false;
    // 优先用电量计自己累计的百分比：按电压换算时，插着线电压被抬到 4.2 V 左右，一直显示 100%。读不到或不合理才退回电压。
    // Prefer the gauge's own coulomb-counted percent: from voltage, a plugged-in cable lifts it to about 4.2 V and the
    // icon sits at 100%. Fall back to voltage only when the gauge has no sane value.
    uint16_t soc = 0;
    // 电量计还没学好时可能报 0，电压明明还高就不信它。/ An unlearned gauge may report 0; distrust it while the voltage
    // is clearly above empty.
    const bool read = bq27220_soc_percent(s_gauge, &soc) == ESP_OK;
    if (read && soc <= 100 && !(soc == 0 && mv > DISCHARGE_MV[1])) *percent = soc;
    else *percent = voltage_to_percent(mv);
    static bool logged;
    if (!logged) {
        logged = true;
        ESP_LOGI(TAG, "battery: gauge %u%%, %u mV (voltage table %d%%)", soc, mv, voltage_to_percent(mv));
    }
    cx25601n_charge_t state = CX25601N_CHARGE_OFF;
    if (s_charger != NULL && cx25601n_charge_state(s_charger, &state) == ESP_OK) {
        *charging = state != CX25601N_CHARGE_OFF;
    } else {
        int16_t ma = 0;
        *charging = bq27220_current_ma(s_gauge, &ma) == ESP_OK && ma > 5;
    }
    return true;
}

// slept：至少真睡下去过一次。deadline_ms 非 0 时是带时限的浅睡（先浅后深）。/ slept: it really went to sleep at
// least once. A non-zero deadline_ms makes it a timed sleep (the staged shutdown).
typedef struct {
    tos_board_internal_call_t call; bool motion; bool slept; esp_err_t result;
    int64_t deadline_ms;
} sleep_context_t;
static void light_sleep_call(void* arg) {
    sleep_context_t* ctx=arg;
    ctx->result=esp_light_sleep_start();
}
static bool wait_power_key_up(int timeout_ms) {
    for (int t=0;t<timeout_ms;t+=20) {
        uint16_t in;
        if (!exp_read(&in)) return false;
        if (in & X_POWER_KEY) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}
static void keys_resume(void) {
    uint16_t in=0xffff;
    const bool sampled=exp_read(&in);
    portENTER_CRITICAL(&s_event_lock);
    if (sampled) metalio_keys_reset(&s_keys,in,esp_timer_get_time()/1000);
    else metalio_keys_reset_unknown(&s_keys,esp_timer_get_time()/1000);
    s_keys_paused=false;
    portEXIT_CRITICAL(&s_event_lock);
    gpio_set_intr_type(PIN_EXP_INT,GPIO_INTR_NEGEDGE);
    if (s_key_sem) {
        const bool irq_ready=gpio_isr_handler_add(PIN_EXP_INT,exp_isr,NULL)==ESP_OK;
        portENTER_CRITICAL(&s_event_lock);
        s_key_irq_ready=irq_ready;
        portEXIT_CRITICAL(&s_event_lock);
        xSemaphoreGive(s_key_sem);
    }
    xSemaphoreGive(s_key_gate);
}
static bool sleep_read(void* arg, bool* power, bool* motion, bool* idle) {
    sleep_context_t* ctx=arg;
    uint16_t in;
    // Both source values are captured before the next sleep, without the key task consuming them.
    if (!exp_read(&in)) return false;
    *power=!(in & X_POWER_KEY);
    *motion=false;
    if (ctx->motion && sc7a20h_motion_pending(s_acc,motion)!=ESP_OK) return false;
    *idle=gpio_get_level(PIN_EXP_INT)!=0;
    return true;
}
static bool sleep_once(void* arg) {
    sleep_context_t* ctx=arg;
    ctx->result=ESP_FAIL;
    // 带时限的浅睡给定时器留到截止时间；其余情况不碰定时器。/ A timed sleep arms the timer for its deadline; other
    // sleeps leave the timer alone.
    if (ctx->deadline_ms>0) {
        const int64_t left=ctx->deadline_ms-esp_timer_get_time()/1000;
        esp_sleep_enable_timer_wakeup(left>0 ? (uint64_t)left*1000 : 1000);
    }
    ctx->call(light_sleep_call,ctx);
    if (ctx->result==ESP_OK) ctx->slept=true;
    return ctx->result==ESP_OK;
}
static void sleep_delay(void* arg, unsigned ms) { (void)arg; vTaskDelay(pdMS_TO_TICKS(ms)); }
static int64_t sleep_now(void* arg) { (void)arg; return esp_timer_get_time()/1000; }
static bool locked_read(void* context,uint16_t* input) { (void)context;return exp_read(input); }
static int64_t locked_now(void* context) { (void)context;return esp_timer_get_time()/1000; }
static bool audio_suspend(void* context) { (void)context;return metalio_sound_suspend()==ESP_OK; }
static bool audio_force_mute(void* context) { (void)context;return sound_amplifier(false); }
static bool park_audio(void) {
    const metalio_audio_park_io_t io={NULL,audio_suspend,audio_force_mute};
    bool clean;
    const bool muted=metalio_power_park_audio(&io,&clean);
    if(!muted) ESP_LOGE(TAG,"audio cleanup and forced PA off failed; amplifier may remain enabled");
    else if(!clean) ESP_LOGW(TAG,"audio cleanup incomplete; forced PA off confirmed");
    return muted;
}

tos_board_wake_t tos_board_light_sleep_for(bool pickup_wake, tos_board_internal_call_t internal_call, uint32_t timeout_ms) {
    const bool network_parked=tos_net_suspend(2000);
    // 进浅睡前关掉 Wi-Fi（照 Metalio 官方固件）：射频开着睡下去、醒来时 PHY 和时钟一起恢复，是 S31 上醒后出错的一个来
    // 源。醒来后下一个请求会自己重新连。/ Turn Wi-Fi off before light sleep (after the Metalio vendor firmware): sleeping
    // with the radio up and restoring the PHY together with the clocks on wake is one source of post-wake faults on the
    // S31. The next request reconnects by itself.
    // Wi-Fi 没关完（网络任务还在半路）就不睡：睡下去它停在半截，醒来接着做，射频状态对不上。/ If Wi-Fi did not
    // finish stopping (the network task is midway), do not sleep: it would freeze half done and carry on after waking
    // with the radio state out of step.
    const bool radio_off=network_parked && tos_net_radio_off(3000);
    if (network_parked && !radio_off) ESP_LOGW(TAG,"wifi did not stop before sleep; staying awake");
    // Taking the gate is the acknowledgement that no key read is still in flight.
    xSemaphoreTake(s_key_gate,portMAX_DELAY);
    portENTER_CRITICAL(&s_event_lock);
    s_keys_paused=true;
    portEXIT_CRITICAL(&s_event_lock);
    gpio_isr_handler_remove(PIN_EXP_INT);
    const tos_frontlight_t saved={s_light.enabled,s_light.brightness,s_light.warmth};
    sleep_context_t ctx={.call=internal_call};
    if (timeout_ms) ctx.deadline_ms=esp_timer_get_time()/1000+(int64_t)timeout_ms;
    metalio_wake_t reason=METALIO_SLEEP_ERROR;
    const bool audio_parked=park_audio();
    // Light sleep keeps SD powered; writers own their stream flush/close.
    // S31 picolibc fflush(NULL) dereferences NULL instead of flushing all streams.
    bool ready=radio_off && audio_parked && internal_call && wait_power_key_up(3000);
    if (s_light.ready && frontlight_pwm_set(&s_light,false,saved.brightness,saved.warmth)!=ESP_OK) ready=false;
    epd_poweroff();
    if (s_panel.fault) ready=false;
    if (s_acc) {
        if (pickup_wake && sc7a20h_set_interrupt_mode(s_acc,true,true)==ESP_OK &&
            sc7a20h_arm_pickup_wake(s_acc,NULL)==ESP_OK) ctx.motion=true;
        if (!ctx.motion) {
            const esp_err_t disabled=sc7a20h_disable_motion(s_acc);
            const esp_err_t powered=sc7a20h_power_down(s_acc);
            if (disabled!=ESP_OK || powered!=ESP_OK) ready=false;
        }
    }
    if (ready && gpio_wakeup_enable(PIN_EXP_INT,GPIO_INTR_LOW_LEVEL)==ESP_OK && esp_sleep_enable_gpio_wakeup()==ESP_OK) {
        const metalio_sleep_io_t io={&ctx,sleep_read,sleep_once,sleep_delay,sleep_now};
        reason=metalio_sleep_wait(&io,ctx.motion,timeout_ms);
    }
    ESP_LOGI(TAG,"light sleep result: %s, pickup armed=%d",
             reason==METALIO_WAKE_KEY ? "power key" : reason==METALIO_WAKE_PICKUP ? "pickup" :
             reason==METALIO_WAKE_TIMEOUT ? "timeout" : "preparation/IRQ error",ctx.motion);
    gpio_wakeup_disable(PIN_EXP_INT);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    if (timeout_ms) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    if (s_acc) {
        const esp_err_t disabled=sc7a20h_disable_motion(s_acc);
        const esp_err_t powered=sc7a20h_power_down(s_acc);
        if (disabled!=ESP_OK || powered!=ESP_OK) ESP_LOGW(TAG,"motion shutdown failed");
    }
    if (reason==METALIO_SLEEP_ERROR) {
        ESP_LOGW(TAG,"sleep preparation/IRQ failed; remain locked until a new power-key press");
        const metalio_lock_io_t io={NULL,locked_read,locked_now,sleep_delay};
        metalio_sleep_poll_key(&io);
    }
    (void)wait_power_key_up(3000);
    keys_resume();
    metalio_sound_resume();
    tos_net_resume();
    if (s_light.ready && tos_board_frontlight_set(&saved)!=ESP_OK) ESP_LOGW(TAG,"frontlight wake restore failed");
    // 睡前就按了电源键（没真睡）也算没睡成。/ A power press before it ever slept also counts as never slept.
    if (!ctx.slept) return TOS_WAKE_NONE;
    if (reason==METALIO_WAKE_TIMEOUT) return TOS_WAKE_TIMEOUT;
    return reason==METALIO_WAKE_PICKUP ? TOS_WAKE_PICKUP : TOS_WAKE_KEY;
}

tos_board_wake_t tos_board_light_sleep(bool pickup_wake, tos_board_internal_call_t internal_call) {
    return tos_board_light_sleep_for(pickup_wake, internal_call, 0);
}

static esp_err_t prepare_power_down(void) {
    xSemaphoreTake(s_key_gate,portMAX_DELAY);
    portENTER_CRITICAL(&s_event_lock);
    s_keys_paused=true;
    portEXIT_CRITICAL(&s_event_lock);
    gpio_isr_handler_remove(PIN_EXP_INT);
    (void)park_audio(); // Best effort: audio must not veto deep sleep/power-off.
    // 先断屏幕高压：后面任何一步失败，调用方都会软重启，而扩展器的输出复位后还保持着。/ Drop the panel rails first:
    // if any later step fails the caller restarts, and the expander outputs survive the reset.
    epd_poweroff();
    if (s_panel.fault) return ESP_FAIL;
    if (!wait_power_key_up(3000)) return ESP_FAIL;
    if (s_light.ready && frontlight_pwm_set(&s_light,false,s_light.brightness,s_light.warmth)!=ESP_OK) return ESP_FAIL;
    if (s_acc && (sc7a20h_disable_motion(s_acc)!=ESP_OK || sc7a20h_power_down(s_acc)!=ESP_OK)) return ESP_FAIL;
    if (s_card) {
        esp_err_t err=esp_vfs_fat_sdcard_unmount("/sdcard",s_card);
        if (err!=ESP_OK) return err;
        s_card=NULL;
    }
    return ESP_OK;
}
static void park_pin(gpio_num_t pin) {
    gpio_hold_dis(pin);
    gpio_reset_pin(pin);
    gpio_set_direction(pin,GPIO_MODE_OUTPUT);
    gpio_set_level(pin,0);
    gpio_hold_en(pin);
}
static void deep_sleep_call(void* arg) {
    (void)arg;
    int probe;
    if (!esp_ptr_internal(&probe)) { ESP_LOGE(TAG,"deep sleep requires internal stack"); return; }
    ESP_LOGI(TAG,"entering deep sleep: GPIO2 EXT1 low");
    if(gpio_get_level(PIN_EXP_INT)==0) {
        ESP_LOGW(TAG,"deep IRQ changed after qualification; sleep refused");return;
    }
    esp_deep_sleep_start();
}
static bool deep_configure(void* context,unsigned port,uint8_t inputs) {
    (void)context;
    xSemaphoreTake(s_io_lock,portMAX_DELAY);
    const esp_err_t err=fca9555_set_config(s_exp,port,inputs);
    xSemaphoreGive(s_io_lock);
    return err==ESP_OK;
}
static bool deep_idle(void* context) {
    (void)context;
    uint16_t in;
    // 读两端口清除电源轨/音量键变化的中断。/ Acknowledge both ports after rail and volume transitions.
    return exp_read(&in) && (in&X_POWER_KEY) && gpio_get_level(PIN_EXP_INT)!=0;
}
static bool deep_quiet_sample(void* context,uint16_t* input,bool* idle) {
    (void)context;
    const bool before=gpio_get_level(PIN_EXP_INT)!=0;
    if(!exp_read(input)) return false;
    *idle=before && gpio_get_level(PIN_EXP_INT)!=0;
    return true;
}
static bool deep_arm(void* context) {
    (void)context;
    return esp_sleep_enable_ext1_wakeup_io(1ull<<PIN_EXP_INT,ESP_EXT1_WAKEUP_ANY_LOW)==ESP_OK;
}
static bool deep_screen_off(void* context) { (void)context;return exp_write(X_SCREEN_EN|X_TOUCH_RST,0); }
static bool deep_shared_off(void* context) { (void)context;return exp_write(X_SHARED_EN,0); }
static esp_err_t enter_deep_sleep(void) {
    if (!s_internal_call) return ESP_ERR_INVALID_STATE;
    const metalio_deep_io_t io={NULL,deep_configure,deep_idle,deep_arm,deep_screen_off,deep_shared_off,sleep_delay};
    if (!metalio_power_prepare_deep(&io)) return ESP_FAIL;
    uint16_t in;
    const gpio_num_t pins[]={GPIO_NUM_6,GPIO_NUM_7,PIN_SD_CLK,PIN_SD_CMD,PIN_SD_D0,GPIO_NUM_21,GPIO_NUM_22,GPIO_NUM_23,
        PIN_XCL,PIN_XLE,PIN_XOE,PIN_XSTL,PIN_SPV,PIN_CKV,PIN_MODE,PIN_BORDER};
    for (unsigned i=0;i<sizeof(pins)/sizeof(*pins);i++) park_pin(pins[i]);
    for (int i=0;i<8;i++) park_pin(PIN_DATA[i]);
    // Account for delayed input changes after peripheral power falls, before
    // accepting the final input/IRQ state and handing it to the sleep helper.
    const metalio_deep_quiet_io_t quiet={NULL,deep_quiet_sample,sleep_delay,locked_now};
    if(!metalio_power_deep_quiet(&quiet,&in)) return ESP_FAIL;
    // Recheck after cutting peripheral rails; otherwise a stuck line instantly reboots.
    if (gpio_get_level(PIN_EXP_INT)==0) return ESP_FAIL;
    s_deep_trace.input=in;s_deep_trace.output=s_out;
    s_deep_trace.irq=gpio_get_level(PIN_EXP_INT);
    s_deep_trace.uptime_ms=(uint32_t)(esp_timer_get_time()/1000);
    s_deep_trace.magic=DEEP_TRACE_MAGIC;
    ESP_LOGI(TAG,"deep pre-entry: in=0x%04x out=0x%04x irq=%d",in,s_out,s_deep_trace.irq);
    s_internal_call(deep_sleep_call,NULL);
    return ESP_FAIL;
}

esp_err_t tos_board_deep_sleep(void) {
    if(!tos_net_suspend(2000)) return ESP_ERR_NOT_FINISHED;
    esp_err_t err=prepare_power_down();
    if (err==ESP_OK) err=enter_deep_sleep();
    // The system restarts on a failed deep transition; no stale LCD/card drivers are reused.
    keys_resume();
    return err;
}

esp_err_t tos_board_power_off(void) {
    if(!tos_net_suspend(2000)) return ESP_ERR_NOT_FINISHED;
    esp_err_t err=prepare_power_down();
    if (err==ESP_OK) {
        for (int train=0;train<2;train++) {
            for (int i=0;i<15;i++) {
                if (!exp_write(X_POWER_OFF,X_POWER_OFF)) { err=ESP_FAIL; break; }
                vTaskDelay(pdMS_TO_TICKS(100));
                if (!exp_write(X_POWER_OFF,0)) { err=ESP_FAIL; break; }
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            if (err!=ESP_OK) break;
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        if (err==ESP_OK) err=enter_deep_sleep();
    }
    keys_resume();
    return err;
}

/* ---- 时钟 / Clock ---- */

// UTC-only PCF8563: reads never modify clock state; only trusted system calibration writes it.
bool tos_board_rtc_get(int64_t* unix_sec) {
    if (!s_rtc) return false;
    const esp_err_t err=pcf8563_get(s_rtc,unix_sec);
    if (err!=ESP_OK) ESP_LOGW(TAG,"RTC calendar unavailable: %s",esp_err_to_name(err));
    return err==ESP_OK;
}

esp_err_t tos_board_rtc_set(int64_t unix_sec) {
    if (!s_rtc) return ESP_ERR_NOT_SUPPORTED;
    const esp_err_t err=pcf8563_set(s_rtc,unix_sec);
    if (err==ESP_OK) {
        int64_t utc=0;
        if (pcf8563_get(s_rtc,&utc)==ESP_OK) ESP_LOGI(TAG,"RTC UTC seconds: %lld",(long long)utc);
    }
    return err;
}

bool tos_board_frontlight_get(tos_frontlight_t* out) {
    if (!out || !s_light.ready) return false;
    *out=(tos_frontlight_t){s_light.enabled,s_light.brightness,s_light.warmth};
    return true;
}
esp_err_t tos_board_frontlight_set(const tos_frontlight_t* state) {
    if (!state) return ESP_ERR_INVALID_ARG;
    return frontlight_pwm_set(&s_light,state->enabled,state->brightness,state->warmth);
}

/* ---- TF 卡 / TF card ---- */

// 没有卡检测脚：挂不上就隔 2 秒再试，免得每次问都卡一下。/ No card-detect pin: after a failed mount wait 2 s before
// trying again, so asking does not stall every time.
bool tos_board_card_ready(void) {
    if (s_card != NULL) return true;
    const int64_t now = esp_timer_get_time() / 1000;
    if (now < s_card_retry_ms) return false;
    if (mount_card() == ESP_OK) return true;
    s_card_retry_ms = now + 2000;
    return false;
}
