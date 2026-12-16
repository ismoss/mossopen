/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：电脑上的联网替身：永远离线，每个请求马上以“连不上宿主”结束（用来测离线缓存和出错路径）。
 * English: Host stand-in for networking: always offline; every request finishes at once as "host unreachable" (to
 * test the offline cache and error paths).
 *
 * 冻结：只在电脑上跑。/ Frozen: host-only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "tos_net.h"
#include "tos_ota.h"
#include "lock_pin.h"

static tos_net_status_t s_st = {.desktop_fade = 1, .lock_idle = 2, .text_size = 1, .time_auto = true, .sound = true, .volume = 2,
                              .frontlight_brightness=50, .frontlight_warmth=50};

static int s_seq, s_ready[16], s_n, s_scan_job, s_link_job[16], s_link_mode[16], s_link_n;
static char s_path[16][160];   // 排着的请求的路径 / Paths of the queued requests
static char s_save[16][400];   // 要写进的文件（remote.save），空是不写 / File to write the body to (remote.save), empty for none
// 测试用：给了就按路径回答宿主请求（返回 NULL 仍是离线）。/ For tests: when set, answers host requests by path (NULL
// stays offline).
const char* (*g_net_answer)(const char* path);
// 测试用：为真时连 Wi-Fi 失败（看会不会改开热点）。/ For tests: when true, joining Wi-Fi fails (to see the hotspot
// fallback).
bool g_net_wifi_fails;
// 保存的网络（电脑上只在内存里）。/ Saved networks (in memory on the host).
static tos_wifi_known_t s_known[8];
static int s_known_n;

int tos_net_wifi_known(tos_wifi_known_t* out, int max) {
    int n = s_known_n < max ? s_known_n : max;
    memcpy(out, s_known, sizeof(*out) * (size_t)n);
    return n;
}
esp_err_t tos_net_wifi_save(const char* ssid, const char* pass) {
    for (int i = 0; i < s_known_n; i++)
        if (!strcmp(s_known[i].ssid, ssid)) return ESP_OK;
    if (s_known_n >= 8) return ESP_FAIL;
    memmove(s_known + 1, s_known, sizeof(*s_known) * (size_t)s_known_n++);
    memset(&s_known[0], 0, sizeof(s_known[0]));
    snprintf(s_known[0].ssid, sizeof(s_known[0].ssid), "%s", ssid);
    s_st.has_wifi = true;
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", ssid);
    return ESP_OK;
}
esp_err_t tos_net_wifi_forget(const char* ssid) {
    for (int i = 0; i < s_known_n; i++)
        if (!strcmp(s_known[i].ssid, ssid)) {
            memmove(s_known + i, s_known + i + 1, sizeof(*s_known) * (size_t)(--s_known_n - i));
            break;
        }
    s_st.has_wifi = s_known_n > 0;
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", s_known_n ? s_known[0].ssid : "");
    return ESP_OK;
}
esp_err_t tos_net_wifi_prefer(const char* ssid) {
    for (int i = 0; i < s_known_n; i++)
        if (!strcmp(s_known[i].ssid, ssid)) {
            const tos_wifi_known_t k = s_known[i];
            memmove(s_known + 1, s_known, sizeof(*s_known) * (size_t)i);
            s_known[0] = k;
            return ESP_OK;
        }
    return ESP_ERR_NOT_FOUND;
}
void tos_net_wifi_changed(void) {}
int tos_net_submit_link(int mode) {
    if (s_n >= 16 || s_link_n >= 16) return 0;
    s_ready[s_n++] = ++s_seq;
    s_link_job[s_link_n] = s_seq;
    s_link_mode[s_link_n++] = mode;
    return s_seq;
}

// 查最新固件：路径记成 github:release，测试用 g_net_answer 回答。/ The latest-firmware check: recorded as path
// github:release, answered by tests through g_net_answer.
int tos_net_submit_release(void) {
    if (s_n >= 16) return 0;
    snprintf(s_path[s_n], sizeof(s_path[0]), "github:release");
    s_save[s_n][0] = 0;
    s_ready[s_n++] = ++s_seq;
    return s_seq;
}

int tos_net_submit_scan(void) {
    if (s_n >= 16) return 0;
    s_path[s_n][0] = s_save[s_n][0] = 0;
    s_ready[s_n++] = ++s_seq;
    s_scan_job = s_seq;
    return s_seq;
}

esp_err_t tos_net_start(void (*activity)(bool online)) { return ESP_OK; }
void tos_net_reload(void) {}
void tos_net_status(tos_net_status_t* out) { *out = s_st; }
esp_err_t tos_net_configure(const tos_net_config_t* c) {
    if (c->host) {
        snprintf(s_st.host, sizeof(s_st.host), "%s", c->host);
        s_st.has_host = c->host[0] != 0;
    }
    if (c->scale) s_st.scale = c->scale;
    if (c->wallpaper) snprintf(s_st.wallpaper, sizeof(s_st.wallpaper), "%s", c->wallpaper);
    if (c->desktop) snprintf(s_st.desktop, sizeof(s_st.desktop), "%s", c->desktop);
    if (c->desktop_fade > 0) s_st.desktop_fade = c->desktop_fade - 1;
    if (c->font) snprintf(s_st.font, sizeof(s_st.font), "%s", c->font);
    if (c->lock_idle >= 0) s_st.lock_idle = c->lock_idle;
    if (c->lock_mode >= 0) s_st.lock_mode = c->lock_mode;
    if (c->text_depth > 0) s_st.text_depth = c->text_depth - 1;
    if (c->text_size > 0) s_st.text_size = c->text_size - 1;
    if (c->pickup > 0) s_st.pickup_wake = c->pickup == 2;
    if (c->time_auto > 0) s_st.time_auto = c->time_auto == 2;
    if (c->tz > 0) s_st.tz = c->tz - 1;
    if (c->tarot > 0) s_st.tarot = c->tarot == 2;
    if (c->sound > 0) s_st.sound = c->sound == 2;
    if (c->touch_sound > 0) s_st.touch_sound = c->touch_sound == 2;
    if (c->volume >= 1 && c->volume <= 3) s_st.volume = c->volume;
    if (c->clear_wifi) {
        s_st.has_wifi = false;
        s_st.ssid[0] = 0;
    }
    if (c->ssid && c->ssid[0]) {
        snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", c->ssid);
        s_st.has_wifi = true;
    }
    return ESP_OK;
}
esp_err_t tos_net_set_token(const char* token) { return ESP_OK; }

int tos_net_submit(const tos_net_req_t* req) {
    if (s_n >= 16) return 0;
    snprintf(s_path[s_n], sizeof(s_path[0]), "%s", req->path ? req->path : "");
    snprintf(s_save[s_n], sizeof(s_save[0]), "%s", req->save_to ? req->save_to : "");
    s_ready[s_n++] = ++s_seq;
    return s_seq;
}

// 电脑上的替身没有真的下载：取消和进度什么也不做。/ The desktop stand-in downloads nothing: cancelling and
// progress do nothing.
void tos_net_cancel_all(void) {}
bool tos_net_progress(int job, size_t* done, size_t* total) { return false; }

bool tos_net_take(tos_net_result_t* out) {
    if (!s_n) return false;
    memset(out, 0, sizeof(*out));
    out->job = s_ready[0];
    char path[160];
    memcpy(path, s_path[0], sizeof(path));
    char save[400];
    memcpy(save, s_save[0], sizeof(save));
    memmove(s_path, s_path + 1, sizeof(s_path[0]) * (size_t)(s_n - 1));
    memmove(s_save, s_save + 1, sizeof(s_save[0]) * (size_t)(s_n - 1));
    memmove(s_ready, s_ready + 1, sizeof(int) * --s_n);
    for (int i = 0; i < s_link_n; i++) {
        if (s_link_job[i] != out->job) continue;
        const int mode = s_link_mode[i];
        memmove(s_link_job + i, s_link_job + i + 1, sizeof(int) * (size_t)(s_link_n - i - 1));
        memmove(s_link_mode + i, s_link_mode + i + 1, sizeof(int) * (size_t)(s_link_n - i - 1));
        s_link_n--;
        // 传文件的连接：Wi-Fi 给一个局域网地址，热点给 192.168.4.1。/ Transfer links: a LAN address on Wi-Fi,
        // 192.168.4.1 on the hotspot.
        const char* body = mode == 2 ? "{\"mode\":\"ap\",\"ip\":\"192.168.4.1\",\"ssid\":\"ReadPico-ABCD\",\"password\":\"readpico\"}"
                         : mode == 1 ? "{\"mode\":\"wifi\",\"ip\":\"192.168.1.50\",\"ssid\":\"Home-5G\"}" : "{}";
        if (mode == 1 && g_net_wifi_fails) {
            out->err = ESP_FAIL;
            strcpy(out->error, "附近没有保存过的 Wi-Fi");
            return true;
        }
        out->status = 200;
        out->body = strdup(body);
        out->len = strlen(body);
        return true;
    }
    if (out->job == s_scan_job) {
        // 扫描给一份固定的附近网络。/ A scan returns a fixed set of nearby networks.
        static const char list[] = "[{\"ssid\":\"Home-5G\",\"rssi\":-48,\"secure\":true},"
                                   "{\"ssid\":\"Cafe\",\"rssi\":-70,\"secure\":false}]";
        out->status = 200;
        out->body = strdup(list);
        out->len = strlen(list);
        return true;
    }
    const char* answer = g_net_answer && path[0] ? g_net_answer(path) : NULL;
    // “@file:路径”：把这个文件当响应体（二进制，如 TFRM 帧）；要存文件时照样写进 save_to。/ "@file:path": that file
    // is the body (binary, a TFRM frame say); with save_to it is written there as well.
    if (answer && !strncmp(answer, "@file:", 6)) {
        FILE* f = fopen(answer + 6, "rb");
        if (!f) return out->err = ESP_FAIL, strcpy(out->error, "test file missing"), true;
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        out->body = malloc((size_t)n + 1);
        out->len = fread(out->body, 1, (size_t)n, f);
        out->body[out->len] = 0;
        fclose(f);
        out->status = 200;
        if (save[0]) {
            // 和设备一样先建好上级文件夹。/ Make the parent folders first, as the device does.
            char dir[400];
            snprintf(dir, sizeof(dir), "%s", save);
            for (char* q = dir + 1; *q; q++)
                if (*q == '/') {
                    *q = 0;
                    mkdir(dir, 0755);
                    *q = '/';
                }
            FILE* w = fopen(save, "wb");
            if (w) {
                fwrite(out->body, 1, out->len, w);
                fclose(w);
            }
        }
        return true;
    }
    if (answer) {
        out->status = 200;
        out->body = strdup(answer);
        out->len = strlen(answer);
        return true;
    }
    out->err = ESP_FAIL;
    strcpy(out->error, "offline");
    return true;
}

void tos_net_free(tos_net_result_t* r) {
    free(r->body);
    r->body = NULL;
}

// 电脑上的校验钥匙是固定的（设备上由设备钥匙和固件 ELF 哈希派生）。/ A fixed authentication key on the host (on the
// device it is derived from the device key and the firmware's ELF hash).
bool tos_secret_build_key(const char* purpose, uint8_t key[32]) {
    if (!purpose || !purpose[0]) return false;
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(i * 7 + (unsigned char)purpose[i % strlen(purpose)]);
    return true;
}

// 电脑上的 OTA 替身：不真的读清单或写槽，状态一直空闲。/ OTA stand-in on the host: never reads a manifest or writes a
// slot; the state stays idle.
esp_err_t tos_ota_start(const char* manifest_url) {
    (void)manifest_url;
    return ESP_OK;
}
tos_ota_state_t tos_ota_state(void) { return TOS_OTA_IDLE; }
const char* tos_ota_version(void) { return ""; }
size_t tos_ota_done(void) { return 0; }
size_t tos_ota_total(void) { return 0; }
const char* tos_ota_error(void) { return ""; }
const char* tos_ota_source(void) { return "default"; }
void tos_ota_abort(void) {}
esp_err_t tos_ota_check(const char* manifest_url) {
    (void)manifest_url;
    return ESP_OK;
}
esp_err_t tos_ota_install(void) { return ESP_ERR_INVALID_STATE; }
const char* tos_ota_notes(void) { return ""; }

// 电脑上的锁屏密码替身：没设过，设不了，验不过。/ Lock-PIN stand-in on the host: never set, cannot be set, never
// checks out.
bool tos_lock_pin_enabled(void) { return false; }
bool tos_lock_pin_verify(const char* pin) {
    (void)pin;
    return false;
}
bool tos_lock_pin_set(const char* old_pin, const char* new_pin) {
    (void)old_pin;
    (void)new_pin;
    return false;
}
