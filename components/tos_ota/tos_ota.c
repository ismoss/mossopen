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
#include <sys/stat.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sha256.h"
#include "tos_net.h"
#include "tos_board.h"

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
// 这一次的镜像是从 TF 卡来的（源就报 "tf"）。/ This run's image came from the TF card (the source reads "tf").
static bool s_tf_source;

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
    // 读超时像 mossread 那样 1 秒一轮、反复重试：空闲 90 秒才算死；每收到一块就续期。
    // / Read timeouts retry once a second as mossread's read_chunk does: 90 s idle is dead; each chunk renews it.
    esp_http_client_set_timeout_ms(c, 1000);
    int64_t idle = esp_timer_get_time() + 90000000;
    while (!s_cancel) {
        const int n = esp_http_client_read(c, (char*)buf, CHUNK);
        if (n < 0) {
            if (esp_timer_get_time() < idle) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            err = ESP_FAIL;
            break;
        }
        if (n == 0) break;
        idle = esp_timer_get_time() + 90000000;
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
    s_tf_source = false;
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
    s_tf_source = false;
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
const char* tos_ota_source(void) {
    if (s_tf_source) return "tf";
    return s_manifest_backup ? "backup" : (s_manifest_custom ? "custom" : "default");
}

void tos_ota_abort(void) {
    if (s_state == TOS_OTA_CHECKING || s_state == TOS_OTA_RUNNING) s_cancel = true;
}

/* ---- TF 卡升级 / Upgrade from the card ---- */

// 检查结论和这次要装的包，检查过才有效。/ The check's verdict and the package it accepted; only valid after a check.
static char s_tf_path[MAX_URL];
static char s_tf_version[32];
static size_t s_tf_size;
static char s_tf_msg[96];
static bool s_tf_ready;

static void tf_say(const char* why) { snprintf(s_tf_msg, sizeof(s_tf_msg), "%s", why); }

// 两个名字都认：发布名 treaderos-upgrade.bin 优先，兼容名 TreaderOS.bin 兜底。返回实际用的路径，都没有就返回主名。
// Two accepted names: the release name treaderos-upgrade.bin first, the compatible TreaderOS.bin after it. Returns the
// one in use, or the primary name when neither exists.
static const char* tf_resolve(void) {
    struct stat probe = {0};
    if (stat(TOS_OTA_TF_PATH, &probe) == 0) return TOS_OTA_TF_PATH;
    if (stat(TOS_OTA_TF_ALT_PATH, &probe) == 0) return TOS_OTA_TF_ALT_PATH;
    return TOS_OTA_TF_PATH;
}

// 读镜像头：magic、芯片、应用描述都在才算本固件的完整应用镜像。/ Read the image header: magic, chip and app
// descriptor all have to match before it counts as a complete application image for this firmware.
static esp_err_t tf_read_header(FILE* f, esp_image_header_t* header, esp_app_desc_t* desc) {
    esp_image_segment_header_t segment = {0};
    if (fseek(f, 0, SEEK_SET) != 0 || fread(header, 1, sizeof(*header), f) != sizeof(*header) ||
        fread(&segment, 1, sizeof(segment), f) != sizeof(segment) ||
        fread(desc, 1, sizeof(*desc), f) != sizeof(*desc)) return ESP_ERR_INVALID_SIZE;
    if (header->magic != ESP_IMAGE_HEADER_MAGIC || header->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID ||
        desc->magic_word != ESP_APP_DESC_MAGIC_WORD || segment.data_len < sizeof(*desc)) return ESP_ERR_INVALID_RESPONSE;
    return ESP_OK;
}

esp_err_t tos_ota_tf_check(void) {
    s_tf_ready = false;
    s_tf_version[0] = 0;
    s_tf_size = 0;
    if (s_state == TOS_OTA_CHECKING || s_state == TOS_OTA_RUNNING) {
        tf_say(T("正在更新，先等这次装完"));
        return ESP_ERR_INVALID_STATE;
    }
    if (!tos_board_card_ready()) {
        tf_say(T("没找到 TF 卡"));
        return ESP_ERR_NOT_FOUND;
    }
    const char* path = tf_resolve();
    snprintf(s_tf_path, sizeof(s_tf_path), "%s", path);
    struct stat file_stat = {0};
    if (stat(path, &file_stat) != 0) {
        tf_say(T("TF 卡根目录没有升级包"));
        return ESP_ERR_NOT_FOUND;
    }
    if (file_stat.st_size <= 0) {
        tf_say(T("升级包是空的"));
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_partition_t* target = esp_ota_get_next_update_partition(NULL);
    if (!target) {
        tf_say(T("没有可写的更新槽"));
        return ESP_ERR_NOT_SUPPORTED;
    }
    if ((size_t)file_stat.st_size > target->size) {
        tf_say(T("升级包比更新槽大"));
        return ESP_ERR_INVALID_SIZE;
    }
    FILE* f = fopen(path, "rb");
    if (!f) {
        tf_say(T("升级包打不开"));
        return ESP_FAIL;
    }
    esp_image_header_t header = {0};
    esp_app_desc_t desc = {0};
    const esp_err_t err = tf_read_header(f, &header, &desc);
    fclose(f);
    if (err != ESP_OK) {
        tf_say(T("这不是本固件的升级包"));
        return err;
    }
    // 应用描述里的固件名要一致：卡上放错板子的包不能装。/ The project name in the descriptor has to match: a package
    // built for another board must not install.
    const esp_app_desc_t* running = esp_app_get_description();
    char want[sizeof(desc.project_name) + 1] = {0}, got[sizeof(running->project_name) + 1] = {0};
    memcpy(want, desc.project_name, sizeof(desc.project_name));
    memcpy(got, running->project_name, sizeof(running->project_name));
    if (strcmp(want, got) != 0) {
        tf_say(T("升级包不是给这台设备的"));
        return ESP_ERR_INVALID_RESPONSE;
    }
    // 版本串按 s_tf_version 的长度截，超长只会被截断，不会溢出。/ Cap the version at s_tf_version's length.
    char version[sizeof(s_tf_version)] = {0};
    memcpy(version, desc.version, sizeof(version) - 1);
    if (!version[0]) {
        tf_say(T("升级包没写版本号"));
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!strcmp(version, running->version)) {
        tf_say(T("和现在这版一样"));
        return ESP_ERR_INVALID_STATE;
    }
    snprintf(s_tf_version, sizeof(s_tf_version), "%s", version);
    s_tf_size = (size_t)file_stat.st_size;
    s_tf_ready = true;
    tf_say(T("升级包检查通过"));
    return ESP_OK;
}

// 写非活动槽：先 esp_ota_begin，再流式写，长度对上才 end 并切槽。缓冲区放堆上，这个任务只有 12 KB 栈。
// Write the inactive slot: begin, stream, and only end and switch when the length matches. The buffer lives on the
// heap because this task's stack is 12 KB.
static esp_err_t tf_write(const char* path, size_t size) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        fail(T("升级包打不开"));
        return ESP_FAIL;
    }
    const esp_partition_t* part = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t ota = 0;
    esp_err_t err = part ? esp_ota_begin(part, size, &ota) : ESP_ERR_NOT_FOUND;
    if (err != ESP_OK) {
        fclose(f);
        fail(T("更新槽打不开"));
        return err;
    }
    uint8_t* buf = heap_caps_malloc(CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        esp_ota_abort(ota);
        fclose(f);
        fail(T("内存不足"));
        return ESP_ERR_NO_MEM;
    }
    size_t total = 0;
    while (!s_cancel) {
        const size_t n = fread(buf, 1, CHUNK, f);
        if (n) {
            err = esp_ota_write(ota, buf, n);
            if (err != ESP_OK) break;
            total += n;
            s_done = total;
        }
        if (n < CHUNK) break;
    }
    const bool bad = ferror(f) != 0;
    heap_caps_free(buf);
    fclose(f);
    if (s_cancel) {
        esp_ota_abort(ota);
        fail(T("已取消"));
        return ESP_ERR_INVALID_STATE;
    }
    if (bad || err != ESP_OK) {
        esp_ota_abort(ota);
        fail(T("读到一半断了"));
        return err != ESP_OK ? err : ESP_FAIL;
    }
    if (total != size) {
        esp_ota_abort(ota);
        fail(T("升级包大小对不上"));
        return ESP_ERR_INVALID_SIZE;
    }
    if (esp_ota_end(ota) != ESP_OK) {
        fail(T("镜像本身不对"));
        return ESP_FAIL;
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        fail(T("切不到新槽"));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "tf ready: %s, %u bytes", part->label, (unsigned)total);
    s_state = TOS_OTA_READY;
    return ESP_OK;
}

static void tf_task(void* arg) {
    (void)arg;
    tf_write(s_tf_path, s_tf_size);
    vTaskDelete(NULL);
}

esp_err_t tos_ota_tf_install(void) {
    if (!s_tf_ready) return ESP_ERR_INVALID_STATE;
    if (s_state == TOS_OTA_CHECKING || s_state == TOS_OTA_RUNNING) return ESP_ERR_INVALID_STATE;
    s_done = 0;
    s_total = s_tf_size;
    s_cancel = false;
    s_error[0] = 0;
    s_version[0] = 0;
    snprintf(s_version, sizeof(s_version), "%s", s_tf_version);
    s_tf_source = true;
    s_state = TOS_OTA_RUNNING;
    if (xTaskCreate(tf_task, "tos_ota_tf", 12288, NULL, 3, NULL) != pdPASS) {
        fail(T("内存不足"));
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

const char* tos_ota_tf_path(void) { return s_tf_path; }
const char* tos_ota_tf_version(void) { return s_tf_version; }
size_t tos_ota_tf_size(void) { return s_tf_size; }
const char* tos_ota_tf_message(void) { return s_tf_msg; }
