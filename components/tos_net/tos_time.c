/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：时区表、联网对时和手动设置，见 tos_time.h。时区表照 Treader（main/settings.c）。
 *
 * English: The zone table, network sync and manual setting; see tos_time.h. The zone table follows Treader
 * (main/settings.c).
 */

#include "tos_time.h"

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "tos_i18n.h"
#ifdef ESP_PLATFORM
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#endif

static const char* TAG = "tos_time";

#define VALID_AFTER 1735689600   // 2025-01-01

static const struct {
    const char* name;
    const char* offset;
    const char* posix;
} ZONES[] = {
    {N_("北京、上海"), "UTC+8", "CST-8"},
    {N_("香港、台北"), "UTC+8", "HKT-8"},
    {N_("东京、首尔"), "UTC+9", "JST-9"},
    {N_("新加坡、吉隆坡"), "UTC+8", "SGT-8"},
    {N_("曼谷、河内"), "UTC+7", "ICT-7"},
    {N_("新德里"), "UTC+5:30", "IST-5:30"},
    {N_("迪拜"), "UTC+4", "GST-4"},
    {N_("莫斯科"), "UTC+3", "MSK-3"},
    {N_("柏林、巴黎"), "UTC+1/+2", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {N_("伦敦"), "UTC+0/+1", "GMT0BST,M3.5.0/1,M10.5.0"},
    {N_("协调世界时"), "UTC", "UTC0"},
    {N_("纽约"), "UTC-5/-4", "EST5EDT,M3.2.0,M11.1.0"},
    {N_("芝加哥"), "UTC-6/-5", "CST6CDT,M3.2.0,M11.1.0"},
    {N_("洛杉矶"), "UTC-8/-7", "PST8PDT,M3.2.0,M11.1.0"},
    {N_("悉尼"), "UTC+10/+11", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
};
#define ZONE_N ((int)(sizeof(ZONES) / sizeof(ZONES[0])))

static volatile bool s_auto = true;
static volatile bool s_changed;
#ifdef ESP_PLATFORM
static bool s_sntp;
#endif

int tos_time_zone_count(void) { return ZONE_N; }
// 名字按当前语言给（表里是中文）。/ The name in the current language (the table holds Chinese).
const char* tos_time_zone_name(int i) { return i >= 0 && i < ZONE_N ? T(ZONES[i].name) : ""; }
const char* tos_time_zone_offset(int i) { return i >= 0 && i < ZONE_N ? ZONES[i].offset : ""; }

void tos_time_apply(int zone, bool auto_sync) {
    if (zone < 0 || zone >= ZONE_N) zone = 0;
    setenv("TZ", ZONES[zone].posix, 1);
    tzset();
    s_auto = auto_sync;
}

bool tos_time_valid(void) { return time(NULL) > VALID_AFTER; }

esp_err_t tos_time_set_local(int year, int month, int day, int hour, int minute) {
    struct tm tm = {.tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day, .tm_hour = hour, .tm_min = minute,
                    .tm_isdst = -1};
    const time_t t = mktime(&tm);
    if (t <= VALID_AFTER) return ESP_ERR_INVALID_ARG;
    struct timeval tv = {.tv_sec = t};
    if (settimeofday(&tv, NULL) != 0) return ESP_FAIL;
    ESP_LOGI(TAG, "time set by hand");
    s_changed = true;
    return ESP_OK;
}

#ifdef ESP_PLATFORM
// 对时成功的回调：等待超时以后才对上的也算，主循环照样把它写进板上的时钟。/ Sync callback: a sync that lands
// after the wait timed out still counts, so the main loop writes it to the board clock all the same.
static void on_synced(struct timeval* tv) {
    (void)tv;
    if (tos_time_valid()) s_changed = true;
}
#endif

// 用阿里云的 NTP，国内外都连得上（同 Treader）。/ Aliyun's NTP, reachable both in China and abroad (as Treader).
void tos_time_sync_online(int wait_ms) {
    if (!s_auto) return;
#ifdef ESP_PLATFORM
    if (!s_sntp) {
        esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        sc.sync_cb = on_synced;
        if (esp_netif_sntp_init(&sc) != ESP_OK) return;
        s_sntp = true;
    }
    // 时间已经有效就不等，对上了由回调记下（不拖住联网任务）；从没对过时才最多等 wait_ms。/ With a valid time
    // already, don't wait: the callback notes the sync (the network task is not held up); only a never-set clock
    // waits up to wait_ms.
    if (tos_time_valid()) return;
    if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(wait_ms)) != ESP_OK || !tos_time_valid()) {
        ESP_LOGW(TAG, "network time sync did not finish");
        return;
    }
    ESP_LOGI(TAG, "time synced online");
#else
    (void)wait_ms;   // 电脑上的测试不联网对时。/ Host tests never sync online.
#endif
}

// 设置里点“立即同步”：不看自动校时开关，直接对一次，最多等 wait_ms。/ “Sync now” in settings: sync once
// regardless of the auto switch, waiting at most wait_ms.
bool tos_time_sync_now(int wait_ms) {
#ifdef ESP_PLATFORM
    if (!s_sntp) {
        esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        sc.sync_cb = on_synced;
        if (esp_netif_sntp_init(&sc) != ESP_OK) return false;
        s_sntp = true;
    }
    if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(wait_ms)) != ESP_OK || !tos_time_valid()) return false;
    s_changed = true;
    return true;
#else
    (void)wait_ms;   // 电脑上的测试不联网对时。/ Host tests never sync online.
    return false;
#endif
}

bool tos_time_take_changed(void) {    const bool changed = s_changed;
    s_changed = false;
    return changed;
}
