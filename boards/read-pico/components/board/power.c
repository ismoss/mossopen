/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：小纸 Pico 的睡眠和关机（tos_board.h 的电源部分，原 main/tos_power.c）。锁屏浅睡与唤醒。按键唤醒走
 * PMU → IO 扩展器中断 → ESP 醒来再向 PMU 确认；设置里开了抬起唤醒时，加速度计的运动中断（INT1，自己的引脚）也能
 * 叫醒。逻辑来自 Treader main/sleep.c（去掉了深睡关机和页面相关的部分）。
 *
 * English: Read Pico sleep and power-off (the power part of tos_board.h, formerly main/tos_power.c). Lock light
 * sleep and wake. Key wake goes PMU -> IO expander interrupt -> ESP wakes and confirms with the PMU; with
 * lift-to-wake on in settings, the accelerometer's motion interrupt (INT1, its own pin) wakes too. The logic comes
 * from Treader main/sleep.c without host power-down and page concerns.
 *
 * 冻结：不写 NVS、不写 PMU 里会保留的配置；只读 VCOM。
 * Frozen: no NVS writes and no persistent PMU configuration writes; VCOM is read only.
 */

#include "board_priv.h"
#include "tos_board.h"

#include "driver/gpio.h"
#include "epdiy.h"
#include "esp_log.h"
#include "esp_private/sleep_cpu.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "read_pico_board.h"
#include "read_pico_buzzer.h"
#include "read_pico_pmu.h"
#include "read_pico_pmu_protocol.h"
#include "sc7a20h_lab.h"

static const char* TAG = "tos_power";

// 疑似卡住时定时醒来直接问 PMU 的间隔。/ Fallback wake interval to ask the PMU directly when a stall is suspected.
#define KEY_FALLBACK_US (1500 * 1000)
// 睡前扩展器中断撤不掉时最多等几轮（每轮 20 ms）。/ Rounds (20 ms each) to wait for a stuck expander interrupt.
#define IOE_STUCK_ROUNDS 50

static cst836u_handle_t s_tp;
static sc7a20h_handle_t s_acc;
static bool s_acc_was_on;
static bool s_key_fallback;
// 先浅后深的截止时间（微秒，0 表示没有）与这一觉是不是到点醒的。/ Staged-shutdown deadline in microseconds (0 for none)
// and whether the last sleep ended because it came due.
static int64_t s_sleep_deadline;
static bool s_deadline_hit;

void board_power_bind(cst836u_handle_t tp, sc7a20h_handle_t acc) {
    s_tp = tp;
    s_acc = acc;
    // 没开 PM 时 IDF 不分配 CPU 保存区，这里手动申请一次。/ Without PM, IDF never allocates CPU retention; ask once.
    esp_err_t err = sleep_cpu_configure(true);
    if (err != ESP_OK) ESP_LOGW(TAG, "CPU light-sleep power-down off: %s", esp_err_to_name(err));
}

// 触摸、加速度计在常开 3V3 上，必须主动送进最低功耗态。/ Touch and accelerometer are on the always-on 3V3; park them.
static void periph_suspend(bool host_off) {
    tos_board_sound_stop();
    if (read_pico_buzzer_score_busy()) (void)read_pico_buzzer_score_stop();
    esp_err_t ioe = read_pico_ioe_sleep(host_off);
    if (ioe != ESP_OK) ESP_LOGW(TAG, "ioe sleep %s", esp_err_to_name(ioe));
    s_acc_was_on = s_acc != NULL && sc7a20h_powered(s_acc);
    if (s_acc_was_on) (void)sc7a20h_power_down(s_acc);
    if (s_tp != NULL && cst836u_get_mode(s_tp) != CST836U_MODE_DEEPSLEEP) {
        esp_err_t err = cst836u_set_mode(s_tp, CST836U_MODE_DEEPSLEEP);
        if (err != ESP_OK) ESP_LOGW(TAG, "touch deepsleep %s", esp_err_to_name(err));
    }
}

static void periph_resume(void) {
    (void)read_pico_ioe_wake();
    if (s_tp != NULL && cst836u_get_mode(s_tp) == CST836U_MODE_DEEPSLEEP) {
        esp_err_t err = cst836u_wake(s_tp);
        if (err != ESP_OK) ESP_LOGW(TAG, "touch wake %s", esp_err_to_name(err));
    }
    if (s_acc_was_on) (void)sc7a20h_power_up(s_acc);
    s_acc_was_on = false;
}

static void arm_ioe_wakeup(void) {
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << READ_PICO_IOE_INT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    read_pico_clear_ioe_int();
    gpio_wakeup_enable((gpio_num_t)READ_PICO_IOE_INT_GPIO, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
}

// 等电源键松开、中断线回高，免得刚睡下就被同一下按键叫醒。/ Wait for the key release and the interrupt line to go
// high so the same press does not wake us right away.
static void wait_key_idle(int timeout_ms) {
    const int64_t start = esp_timer_get_time() / 1000;
    int64_t high_from = 0;
    while (esp_timer_get_time() / 1000 - start < timeout_ms) {
        read_pico_pmu_drain_events();
        read_pico_clear_ioe_int();
        bool held = false;
        if (read_pico_pmu_poll() == ESP_OK) held = (read_pico_pmu_get()->key_state & 0x01) != 0;
        const bool int_high = gpio_get_level((gpio_num_t)READ_PICO_IOE_INT_GPIO) != 0;
        if (!held && int_high) {
            if (high_from == 0) high_from = esp_timer_get_time() / 1000;
            if (esp_timer_get_time() / 1000 - high_from >= 150) return;
        } else {
            high_from = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static bool pmu_poll_retry(void) {
    for (int i = 0; i < 5; i++) {
        if (read_pico_pmu_poll() == ESP_OK) return true;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    return false;
}

static bool pmu_events_stuck(void) {
    if (!pmu_poll_retry()) return true;
    const pmu_snapshot_t* snap = read_pico_pmu_get();
    return snap->pending_events > 0 || (snap->flags & PMU_STATUS_CW_INT_ASSERTED) != 0;
}

// 定时唤醒取较近的一个：兜底轮询和先浅后深的截止时间。/ The wake timer takes the nearer of the stall fallback and a
// staged deadline.
static void sleep_timer_sync(void) {
    if (!s_key_fallback && s_sleep_deadline == 0) {
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
        return;
    }
    uint64_t us = KEY_FALLBACK_US;
    if (s_sleep_deadline != 0) {
        const int64_t left = s_sleep_deadline - esp_timer_get_time();
        if (left <= 0) us = 1;
        else if ((uint64_t)left < us) us = (uint64_t)left;
    }
    esp_sleep_enable_timer_wakeup(us);
}

static void key_fallback_set(bool on) {
    if (on == s_key_fallback) return;
    s_key_fallback = on;
    sleep_timer_sync();
    ESP_LOGW(TAG, "key wake fallback timer %s", on ? "on" : "off");
}

// 醒来后确认是不是电源键；别的事件 ACK 掉，清不干净就打开定时保底。/ After waking, check for the power key; ack
// other events and turn the fallback timer on while the queue will not clear.
static bool key_wake_check(const char* why) {
    const bool ok = pmu_poll_retry();
    const bool held = ok && (read_pico_pmu_get()->key_state & 0x01) != 0;
    const bool key = ok && read_pico_pmu_take_key_wakeup();
    if (key || held) {
        ESP_LOGI(TAG, "key wake (%s)%s", why, held ? " held" : "");
        return true;
    }
    if (ok) read_pico_pmu_drain_events();
    key_fallback_set(pmu_events_stuck());
    return false;
}

static void ensure_panel_off(void) {
    for (int attempt = 0; attempt < 3; attempt++) {
        if (read_pico_epd_verify_poweroff() == ESP_OK) return;
        vTaskDelay(pdMS_TO_TICKS(20));
        if (read_pico_epd_verify_poweroff() == ESP_OK) return;
        epd_poweroff();
    }
    if (read_pico_epd_verify_poweroff() != ESP_OK) ESP_LOGE(TAG, "panel power-off not confirmed before sleep");
}

static void light_sleep_call(void* unused) { esp_light_sleep_start(); }

/* ---- 抬起唤醒（照 Treader）/ Lift to wake (after Treader) ---- */

static void pickup_ack(sc7a20h_handle_t acc) {
    sc7a20h_events_t ev;
    sc7a20h_read_events(acc, &ev);
    sc7a20h_ack_int(acc);
}

static bool pickup_ia(sc7a20h_handle_t acc) {
    sc7a20h_events_t ev;
    sc7a20h_aoi_src_t aoi;
    if (sc7a20h_read_events(acc, &ev) != ESP_OK) return false;
    sc7a20h_aoi_decode(ev.aoi1_src, &aoi);
    return aoi.ia;
}

// 第一次低电平不够：高通余波还会再拉高，要连续安静一段时间。/ A first low is not enough: high-pass ringing can rise
// again, so wait for a quiet stretch.
static bool pickup_wait_quiet(sc7a20h_handle_t acc, int quiet_ms, int timeout_ms) {
    const int64_t start = esp_timer_get_time() / 1000;
    int64_t low_from = 0;
    while (esp_timer_get_time() / 1000 - start < timeout_ms) {
        if (sc7a20h_int1_level(acc) == 0) {
            if (low_from == 0) low_from = esp_timer_get_time() / 1000;
            if (esp_timer_get_time() / 1000 - low_from >= quiet_ms) return true;
        } else {
            pickup_ack(acc);
            low_from = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

// 设好运动中断、等它安静下来再让 INT1 当唤醒源；一直静不下来就只靠按键。返回抬起唤醒有没有生效。
// Arm the motion interrupt and let INT1 wake only once it is quiet; if it never settles, rely on the key alone.
// Returns whether lift-to-wake is armed.
static bool pickup_arm(sc7a20h_handle_t acc) {
    sc7a20h_motion_cfg_t motion = SC7A20H_MOTION_DEFAULT();
    motion.ths_mg = 350;
    motion.duration = 3;
    if (sc7a20h_arm_pickup_wake(acc, &motion) != ESP_OK) {
        ESP_LOGW(TAG, "pickup arm failed, key only");
        return false;
    }
    pickup_ack(acc);
    if (!pickup_wait_quiet(acc, 400, 2000)) {
        ESP_LOGW(TAG, "pickup INT1 stuck high, key only");
        return false;
    }
    sc7a20h_config_light_sleep_wakeup(acc);
    if (!pickup_wait_quiet(acc, 400, 1500)) {
        gpio_wakeup_disable(sc7a20h_int1_gpio(acc));
        ESP_LOGW(TAG, "pickup INT1 re-asserted, key only");
        return false;
    }
    // 安静窗口里 INT1 闪过的话 ESP 会留着一个高电平唤醒，关掉再打开清掉。/ If INT1 glitched in the quiet window the ESP
    // keeps a high-level wake pending; disable then re-enable to clear it.
    gpio_wakeup_disable(sc7a20h_int1_gpio(acc));
    sc7a20h_config_light_sleep_wakeup(acc);
    if (sc7a20h_int1_level(acc) > 0) {
        gpio_wakeup_disable(sc7a20h_int1_gpio(acc));
        ESP_LOGW(TAG, "pickup INT1 high at sleep, key only");
        return false;
    }
    return true;
}

// 浅睡本体：timeout_ms 非 0 时到点醒来，返回 TOS_WAKE_TIMEOUT（先浅后深用）。/ The sleep itself: with a non-zero
// timeout it wakes when due and returns TOS_WAKE_TIMEOUT (for the staged shutdown).
static tos_board_wake_t light_sleep_until(bool pickup_wake, tos_board_internal_call_t internal_call, uint32_t timeout_ms) {
    s_sleep_deadline = timeout_ms ? esp_timer_get_time() + (int64_t)timeout_ms * 1000 : 0;
    s_deadline_hit = false;
    wait_key_idle(800);
    epd_poweroff();
    ensure_panel_off();
    periph_suspend(false);
    arm_ioe_wakeup();
    const bool acc_armed = pickup_wake && s_acc != NULL;
    const bool pickup = acc_armed && pickup_arm(s_acc);
    ESP_LOGI(TAG, "light sleep, wake on IOE_INT GPIO%d%s", READ_PICO_IOE_INT_GPIO, pickup ? " or pickup" : "");
    bool lifted = false;

    read_pico_pmu_drain_events();
    key_fallback_set(pmu_events_stuck());
    bool slept = false, ioe_stuck = false;
    int ioe_low_rounds = 0;
    for (;;) {
        read_pico_clear_ioe_int();
        const bool ioe_low = !ioe_stuck && gpio_get_level((gpio_num_t)READ_PICO_IOE_INT_GPIO) == 0;
        if (!slept && ioe_low) {
            read_pico_pmu_drain_events();
            read_pico_clear_ioe_int();
            if (++ioe_low_rounds >= IOE_STUCK_ROUNDS) {
                ESP_LOGW(TAG, "IOE_INT stuck low before sleep, timer fallback");
                gpio_wakeup_disable((gpio_num_t)READ_PICO_IOE_INT_GPIO);
                ioe_stuck = true;
                key_fallback_set(true);
                continue;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        // 睡前 INT1 又起来了：确认掉，等它落下再睡。/ INT1 rose again before sleeping: acknowledge and wait for it to
        // fall before sleeping.
        if (!slept && pickup && sc7a20h_int1_level(s_acc) > 0) {
            pickup_ack(s_acc);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (slept && ioe_low) {
            if (key_wake_check("ioe low")) break;
            read_pico_clear_ioe_int();
            if (gpio_get_level((gpio_num_t)READ_PICO_IOE_INT_GPIO) == 0) {
                ESP_LOGW(TAG, "IOE_INT stuck low, timer fallback");
                gpio_wakeup_disable((gpio_num_t)READ_PICO_IOE_INT_GPIO);
                ioe_stuck = true;
                key_fallback_set(true);
            }
            continue;
        }
        // 浅睡会暂停缓存，主循环的栈在 PSRAM 里，交给内部内存栈上的帮手去睡。/ Light sleep suspends the cache and
        // the loop's stack is in PSRAM, so the helper on an internal stack does the sleeping.
        sleep_timer_sync();
        const int64_t t0 = esp_timer_get_time();
        internal_call(light_sleep_call, NULL);
        slept = true;
        const int64_t dt_ms = (esp_timer_get_time() - t0) / 1000;
        const bool by_timer = (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_TIMER)) != 0;
        if (by_timer && ioe_stuck) {
            read_pico_clear_ioe_int();
            if (gpio_get_level((gpio_num_t)READ_PICO_IOE_INT_GPIO) != 0) {
                gpio_wakeup_enable((gpio_num_t)READ_PICO_IOE_INT_GPIO, GPIO_INTR_LOW_LEVEL);
                ioe_stuck = false;
                ESP_LOGI(TAG, "IOE_INT recovered");
            }
        }
        read_pico_clear_ioe_int();
        if (key_wake_check(by_timer ? "timer" : "sleep")) break;
        if (s_sleep_deadline != 0 && esp_timer_get_time() >= s_sleep_deadline) {
            s_deadline_hit = true;
            ESP_LOGI(TAG, "sleep timeout");
            break;
        }
        if (pickup && sc7a20h_int1_level(s_acc) > 0 && pickup_ia(s_acc)) {
            // 刚睡下就醒的是放下设备时的余震，不算。/ A wake right after falling asleep is the jolt of putting the
            // device down; ignore it.
            if (dt_ms < 80) {
                ESP_LOGW(TAG, "pickup ignored, slept %lld ms", (long long)dt_ms);
                pickup_ack(s_acc);
                pickup_wait_quiet(s_acc, 400, 1500);
                continue;
            }
            lifted = true;
            ESP_LOGI(TAG, "pickup wake");
            break;
        }
        if (pickup && sc7a20h_int1_level(s_acc) > 0) {
            pickup_ack(s_acc);
            pickup_wait_quiet(s_acc, 400, 1500);
        }
    }

    s_sleep_deadline = 0;
    gpio_wakeup_disable((gpio_num_t)READ_PICO_IOE_INT_GPIO);
    key_fallback_set(false);
    if (acc_armed) {
        // 收回运动中断，加速度计回到睡前的状态（periph_resume 按睡前开没开再上电）。/ Take back the motion interrupt;
        // the accelerometer returns to its pre-sleep state (periph_resume powers it up if it was on).
        gpio_wakeup_disable(sc7a20h_int1_gpio(s_acc));
        sc7a20h_events_t ev;
        sc7a20h_read_events(s_acc, &ev);
        sc7a20h_power_down(s_acc);
        sc7a20h_int1_begin(s_acc);
    }
    periph_resume();
    read_pico_pmu_drain_events();
    ESP_LOGI(TAG, "woke%s", lifted ? " (pickup)" : "");
    // 这里的循环至少睡一次才会退出。/ The loop above sleeps at least once before it exits.
    if (s_deadline_hit) return TOS_WAKE_TIMEOUT;
    return lifted ? TOS_WAKE_PICKUP : TOS_WAKE_KEY;
}

tos_board_wake_t tos_board_light_sleep(bool pickup_wake, tos_board_internal_call_t internal_call) {
    return light_sleep_until(pickup_wake, internal_call, 0);
}

tos_board_wake_t tos_board_light_sleep_for(bool pickup_wake, tos_board_internal_call_t internal_call, uint32_t timeout_ms) {
    return light_sleep_until(pickup_wake, internal_call, timeout_ms);
}

// PMU 收到关机后会拉低 EN，主机在这之前停住；等这么久还没断电就算失败。/ After the power-off command the PMU drops EN
// and the host stops before that; still powered after this long counts as a failure.
#define HOST_EN_DROP_WAIT_MS 5000

esp_err_t tos_board_power_off(void) {
    // 先关屏轨和 VCOM，再让 PMU 断主机（同 Treader：否则面板会慢慢变黑）。/ Drop the panel rails and VCOM before the
    // PMU cuts the host (as in Treader; otherwise the panel slowly darkens).
    wait_key_idle(800);
    epd_poweroff();
    ensure_panel_off();
    periph_suspend(true);
    esp_err_t err = read_pico_pmu_power_off();
    ESP_LOGI(TAG, "power off %s", esp_err_to_name(err));
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(HOST_EN_DROP_WAIT_MS));
        err = ESP_ERR_TIMEOUT;
        ESP_LOGE(TAG, "EN still high after PMU ack");
    }
    periph_resume();
    return err;
}

esp_err_t tos_board_deep_sleep(void) {
    // 先关屏轨和 VCOM，再让 PMU 断主机（同 Treader：否则面板会慢慢变黑）。/ Drop the panel rails and VCOM before the
    // PMU cuts the host (as in Treader; otherwise the panel slowly darkens).
    wait_key_idle(800);
    epd_poweroff();
    ensure_panel_off();
    periph_suspend(true);
    esp_err_t err = read_pico_pmu_report_sleep();
    ESP_LOGI(TAG, "deep sleep (SOFT_SLEEP) %s", esp_err_to_name(err));
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(HOST_EN_DROP_WAIT_MS));
        err = ESP_ERR_TIMEOUT;
        ESP_LOGE(TAG, "EN still high after PMU ack");
    }
    periph_resume();
    return err;
}
