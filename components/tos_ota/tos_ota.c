/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：在线更新的实现。一个任务读清单、下镜像、算哈希、写非活动槽；状态放在静态变量里给界面轮询。
 * 检查和安装分成两个入口：只检查时读到新版本就停住，把地址、哈希、大小留在静态变量里等下一次安装任务用。
 *
 * English: The online update. One task reads the manifest, downloads the image, hashes it and writes the inactive slot;
 * the state lives in statics the UI polls. Checking and installing are separate entries: a check-only run stops at the
 * newer version and keeps its URL, hash and size in statics for the install task that may follow.
 *
 * 冻结：不重启、不碰活动槽、不在内存里存整包；任务栈必须在内部 RAM（TLS 不能跑在 PSRAM 上）。
 * Frozen: never restarts, never touches the running slot, never holds the whole image in memory; the task stack must be
 * in internal RAM (TLS must not run from PSRAM).
 */

#include "sdkconfig.h"
#include "tos_ota.h"
#include "tos_i18n.h"
#include "tos_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sha256.h"
#include "tos_net.h"

#define TAG          "tos_ota"
#define CHUNK        4096
#define TIMEOUT_MS   20000
#define MAX_URL      512
#define MAX_REDIRECT 3
#define MANIFEST_MAX 8192

static volatile tos_ota_state_t s_state = TOS_OTA_IDLE;
static volatile size_t s_done;
static volatile size_t s_total;
static volatile bool s_cancel;
static char s_error[96];
static char s_version[32];
// 更新说明按行排，一版几行，留够一整版的长度。/ Release notes are a few lines per version; leave room for a full one.
static char s_notes[1024];
static char s_manifest[MAX_URL];
static bool s_manifest_custom;
static bool s_manifest_backup;
// 检查到的新版本，等用户确认后直接用。/ The newer version found by a check, used as is once the user says yes.
static char s_img[MAX_URL];
static char s_sha[65];
static size_t s_size;

static void fail(const char* why) {
    snprintf(s_error, sizeof(s_error), "%s", why);
    s_state = TOS_OTA_FAILED;
}

// 十六进制小写字符。/ Lowercase hex.
static void hex(char* out, const uint8_t* b, size_t n) {
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = d[b[i] >> 4];
        out[i * 2 + 1] = d[b[i] & 15];
    }
    out[n * 2] = 0;
}

// 只许 https；局域网私网地址的 http 留给测试。/ https only; plain http is allowed for private LAN addresses for
// testing.
static bool url_allowed(const char* url) {
    if (!strncmp(url, "https://", 8)) return true;
    if (strncmp(url, "http://", 7)) return false;
    const char* host = url + 7;
    unsigned a = 0, b = 0;
    if (sscanf(host, "%u.%u.", &a, &b) != 2) return false;
    return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31);
}

// 打开 URL；遇到 3xx 跟 Location 重开（GitHub Release 的附件会跳一次）。返回 ESP_OK 时 c 已连上并取过头部。
// / Open the URL; follow a 3xx via Location (GitHub Release assets redirect once). On ESP_OK, c is connected with the
// headers fetched.
static esp_err_t open_url(esp_http_client_handle_t c, char* url) {
    for (int hop = 0; hop <= MAX_REDIRECT; hop++) {
        esp_http_client_set_url(c, url);
        esp_err_t err = esp_http_client_open(c, 0);
        if (err == ESP_OK && esp_http_client_fetch_headers(c) < 0) err = ESP_FAIL;
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "open failed: %s %s", url, esp_err_to_name(err));
            return err;
        }
        const int status = esp_http_client_get_status_code(c);
        if (status >= 300 && status < 400) {
            char* loc = NULL;
            if (esp_http_client_get_header(c, "Location", &loc) != ESP_OK || !loc || !loc[0]) {
                ESP_LOGW(TAG, "%d without Location", status);
                return ESP_ERR_INVALID_RESPONSE;
            }
            esp_http_client_close(c);
            if (loc[0] == '/') {
                // 相对跳转：拼上协议和主机。/ Relative hop: keep the scheme and host.
                char base[MAX_URL];
                snprintf(base, sizeof(base), "%s", url);
                char* p = strstr(base, "://");
                p = p ? strchr(p + 3, '/') : NULL;
                if (p) *p = 0;
                snprintf(url, MAX_URL, "%s%s", base, loc);
            } else {
                snprintf(url, MAX_URL, "%s", loc);
            }
            ESP_LOGI(TAG, "%d -> %s", status, url);
            continue;
        }
        if (status != 200) {
            ESP_LOGW(TAG, "status %d", status);
            return ESP_ERR_INVALID_RESPONSE;
        }
        return ESP_OK;
    }
    return ESP_ERR_INVALID_RESPONSE;
}

// 读清单：版本、更新说明、镜像地址、整包哈希、大小。/ Read the manifest: version, notes, image URL, hash and size.
static esp_err_t read_manifest(char* img_url, char* sha, size_t* size) {
    esp_http_client_config_t cfg = {
        .url = s_manifest,
        .method = HTTP_METHOD_GET,
        .timeout_ms = TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = CHUNK,
        .buffer_size_tx = 1024,
        .user_agent = "TreaderOS",
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;
    char url[MAX_URL];
    snprintf(url, sizeof(url), "%s", s_manifest);
    esp_err_t err = open_url(c, url);
    if (err != ESP_OK) {
        esp_http_client_cleanup(c);
        return err;
    }
    char* body = heap_caps_malloc(MANIFEST_MAX, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!body) {
        esp_http_client_cleanup(c);
        return ESP_ERR_NO_MEM;
    }
    size_t len = 0;
    while (len < MANIFEST_MAX - 1) {
        const int n = esp_http_client_read(c, body + len, (int)(MANIFEST_MAX - 1 - len));
        if (n < 0) {
            err = ESP_FAIL;
            break;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    body[len] = 0;
    if (err != ESP_OK) {
        heap_caps_free(body);
        return err;
    }
    if (!tos_json_valid(body)) {
        heap_caps_free(body);
        return ESP_ERR_INVALID_RESPONSE;
    }
    err = ESP_ERR_INVALID_RESPONSE;
    if (tos_json_get_str(body, "version", s_version, sizeof(s_version)) &&
        tos_json_get_str(body, "url", img_url, MAX_URL) && tos_json_get_str(body, "sha256", sha, 65)) {
        const char* p = tos_json_find(body, "size");
        *size = p ? (size_t)strtoull(p, NULL, 10) : 0;
        err = ESP_OK;
    }
    // 说明可以不写：老清单没有这个键，界面上就不显示那一段。/ Notes are optional: older manifests lack the key.
    if (err == ESP_OK && !tos_json_get_str(body, "notes", s_notes, sizeof(s_notes))) s_notes[0] = 0;
    heap_caps_free(body);
    return err;
}

// 下镜像、写非活动槽、校验、切槽。/ Download, write the inactive slot, verify and switch.
static void fetch_image(const char* img_url, const char* sha, size_t expect) {
    esp_http_client_config_t cfg = {
        .url = img_url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = CHUNK,
        .buffer_size_tx = 1024,
        .user_agent = "TreaderOS",
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        fail(T("内存不足"));
        return;
    }
    esp_http_client_set_header(c, "Accept", "application/octet-stream");

    char url[MAX_URL];
    snprintf(url, sizeof(url), "%s", img_url);
    if (open_url(c, url) != ESP_OK) {
        fail(T("连不上更新镜像"));
        goto out;
    }
    s_total = expect ? expect : (esp_http_client_get_content_length(c) > 0
                                    ? (size_t)esp_http_client_get_content_length(c)
                                    : 0);

    const esp_partition_t* part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        fail(T("没有可写的更新槽"));
        goto out;
    }
    uint8_t* buf = heap_caps_malloc(CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        fail(T("内存不足"));
        goto out;
    }
    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(part, s_total ? s_total : OTA_SIZE_UNKNOWN, &ota);
    if (err != ESP_OK) {
        heap_caps_free(buf);
        fail(T("更新槽打不开"));
        goto out;
    }
    ESP_LOGI(TAG, "writing %s (%u KB)", part->label, (unsigned)(s_total / 1024));

    sha256_t h;
    sha256_init(&h);
    while (!s_cancel) {
        const int n = esp_http_client_read(c, (char*)buf, CHUNK);
        if (n < 0) {
            err = ESP_FAIL;
            break;
        }
        if (n == 0) break;
        if (expect && s_done + (size_t)n > expect) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        sha256_update(&h, buf, (size_t)n);
        err = esp_ota_write(ota, buf, (size_t)n);
        if (err != ESP_OK) break;
        s_done += (size_t)n;
    }
    heap_caps_free(buf);

    if (s_cancel) {
        esp_ota_abort(ota);
        fail(T("已取消"));
        goto out;
    }
    if (err != ESP_OK) {
        esp_ota_abort(ota);
        fail(err == ESP_ERR_INVALID_SIZE ? T("下到的比清单说的大") : T("下载中途断了"));
        goto out;
    }
    if (expect && s_done != expect) {
        esp_ota_abort(ota);
        fail(T("下到的比清单说的小"));
        goto out;
    }
    if (esp_ota_end(ota) != ESP_OK) {
        fail(T("镜像本身不对"));
        goto out;
    }
    if (sha && sha[0]) {
        uint8_t d[32];
        char got[65];
        sha256_final(&h, d);
        hex(got, d, 32);
        if (strcasecmp(got, sha) != 0) {
            ESP_LOGW(TAG, "sha %s != %s", got, sha);
            fail(T("校验和不符"));
            goto out;
        }
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        fail(T("切不到新槽"));
        goto out;
    }
    ESP_LOGI(TAG, "ready: %s, %u bytes", part->label, (unsigned)s_done);
    s_state = TOS_OTA_READY;

out:
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
}

// 检查清单。install 为真时读到新版本就接着下；为假时停在新版本等用户点。
// Check the manifest. With install set a newer version is downloaded at once; without it the run stops at the newer
// version and waits for the user.
static void ota_task(void* arg) {
    const bool install = (intptr_t)arg != 0;
    if (tos_net_wifi_ensure() != ESP_OK) {
        fail(T("没连上 Wi-Fi"));
        goto done;
    }
    s_state = TOS_OTA_CHECKING;
    char img[MAX_URL];
    char sha[65];
    size_t size = 0;
    img[0] = sha[0] = 0;
    if (read_manifest(img, sha, &size) != ESP_OK) {
        if (s_manifest_custom) {
            fail(T("清单读不出来"));
            goto done;
        }
        ESP_LOGW(TAG, "default manifest unavailable, trying backup");
        snprintf(s_manifest, sizeof(s_manifest), "%s", TOS_OTA_MANIFEST_BACKUP);
        s_manifest_backup = true;
        if (read_manifest(img, sha, &size) != ESP_OK) {
            fail(T("清单读不出来"));
            goto done;
        }
    }
    ESP_LOGI(TAG, "manifest: %s, %u bytes", s_version, (unsigned)size);
    if (!url_allowed(img)) {
        fail(T("清单给的地址不安全"));
        goto done;
    }
    if (!strcmp(s_version, esp_app_get_description()->version)) {
        s_state = TOS_OTA_UP_TO_DATE;
        goto done;
    }
    snprintf(s_img, sizeof(s_img), "%s", img);
    snprintf(s_sha, sizeof(s_sha), "%s", sha);
    s_size = size;
    s_total = size;
    if (!install) {
        s_state = TOS_OTA_AVAILABLE;
        goto done;
    }
    s_state = TOS_OTA_RUNNING;
    fetch_image(img, sha, size);

done:
    tos_net_wifi_release();
    vTaskDelete(NULL);
}

// 装刚检查到的版本，不再读清单。/ Install the version a check found; the manifest is not read again.
static void install_task(void* arg) {
    (void)arg;
    if (tos_net_wifi_ensure() != ESP_OK) {
        fail(T("没连上 Wi-Fi"));
        tos_net_wifi_release();
        vTaskDelete(NULL);
        return;
    }
    fetch_image(s_img, s_sha, s_size);
    tos_net_wifi_release();
    vTaskDelete(NULL);
}

// 起任务前的共同准备：清进度、清取消、进检查态。/ Shared setup before a task: clear progress and cancel, enter
// checking.
static esp_err_t begin(const char* manifest_url, void (*task)(void*), void* arg) {
    if (s_state == TOS_OTA_CHECKING || s_state == TOS_OTA_RUNNING) return ESP_ERR_INVALID_STATE;
    const char* m = (manifest_url && manifest_url[0]) ? manifest_url : TOS_OTA_MANIFEST_DEFAULT;
    if (strlen(m) >= MAX_URL || !url_allowed(m)) return ESP_ERR_INVALID_ARG;
    snprintf(s_manifest, sizeof(s_manifest), "%s", m);
    s_manifest_custom = manifest_url && manifest_url[0];
    s_manifest_backup = false;
    s_done = 0;
    s_total = 0;
    s_version[0] = 0;
    s_notes[0] = 0;
    s_cancel = false;
    s_error[0] = 0;
    s_state = TOS_OTA_CHECKING;
    // 栈放内部 RAM：TLS 握手不能从 PSRAM 跑。/ Stack in internal RAM: TLS must not run from PSRAM.
    if (xTaskCreate(task, "tos_ota", 12288, arg, 3, NULL) != pdPASS) {
        fail(T("内存不足"));
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t tos_ota_check(const char* manifest_url) { return begin(manifest_url, ota_task, (void*)0); }

esp_err_t tos_ota_start(const char* manifest_url) { return begin(manifest_url, ota_task, (void*)1); }

esp_err_t tos_ota_install(void) {
    if (s_state != TOS_OTA_AVAILABLE) return ESP_ERR_INVALID_STATE;
    // 地址和哈希已经在上一次检查里存好，这里只清进度和取消。/ The URL and hash came from the last check; only progress
    // and cancel are reset here.
    s_done = 0;
    s_total = s_size;
    s_cancel = false;
    s_error[0] = 0;
    s_state = TOS_OTA_RUNNING;
    if (xTaskCreate(install_task, "tos_ota", 12288, NULL, 3, NULL) != pdPASS) {
        fail(T("内存不足"));
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

tos_ota_state_t tos_ota_state(void) { return s_state; }
const char* tos_ota_version(void) { return s_version; }
const char* tos_ota_notes(void) { return s_notes; }
size_t tos_ota_done(void) { return s_done; }
size_t tos_ota_total(void) { return s_total; }
const char* tos_ota_error(void) { return s_error; }
const char* tos_ota_source(void) { return s_manifest_backup ? "backup" : (s_manifest_custom ? "custom" : "default"); }

void tos_ota_abort(void) {
    if (s_state == TOS_OTA_CHECKING || s_state == TOS_OTA_RUNNING) s_cancel = true;
}
