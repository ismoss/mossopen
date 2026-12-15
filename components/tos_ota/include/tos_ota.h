/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：在线更新。分两步：先只读清单（版本、更新说明、镜像地址、整包 SHA-256、大小）并停下，界面把新版本和说明摆出来；
 * 用户确认后才把镜像流式写进非活动槽，算整包哈希比对，成功后切槽。不重启，交给界面决定什么时候重启或关机。
 *
 * English: Online updates in two steps. First only the manifest is read (version, notes, image URL, whole-file SHA-256,
 * size) and it stops there so the UI can show the new version and its notes; only after the user confirms is the image
 * streamed into the inactive slot, the whole-file hash compared, and the boot partition switched. Never restarts, the UI
 * decides when to restart or power off.
 *
 * 冻结：只写非活动槽（活动槽永远不碰），校验不过不切槽，不给 http 降低 TLS 校验（只允许局域网私网地址用 http 测），
 * 不做静默安装 —— 检查到新版本绝不自己开始下载，必须有人点。
 * Frozen: write the inactive slot only, never switch when verification fails, never lower TLS checking for http (plain
 * http is accepted only for private LAN addresses while testing), and never install silently: finding a newer version
 * never starts the download by itself, a person has to ask for it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/// 默认清单地址。/ The default manifest.
#define TOS_OTA_MANIFEST_DEFAULT "https://ismoss.github.io/mossopen/ota/update.json"
/// 默认源读不出来时自动换的备用清单。/ The backup manifest tried when the default one cannot be read.
#define TOS_OTA_MANIFEST_BACKUP "https://cdn.jsdelivr.net/gh/ismoss/mossopen@main/site/ota/update.json"

typedef enum {
    TOS_OTA_IDLE = 0,   ///< 没在装 / Nothing running
    TOS_OTA_CHECKING,   ///< 在读清单 / Reading the manifest
    TOS_OTA_RUNNING,    ///< 正在下或写 / Downloading or writing
    TOS_OTA_AVAILABLE,  ///< 清单上有新版本，等用户确认 / The manifest has a newer version, waiting for a yes
    TOS_OTA_UP_TO_DATE, ///< 清单上的版本和现在一样 / The manifest's version is what runs now
    TOS_OTA_READY,      ///< 写好了、校验过、已切槽，等重启 / Written, verified, boot switched, waits for a restart
    TOS_OTA_FAILED,     ///< 失败，原因在 tos_ota_error() / Failed; see tos_ota_error()
} tos_ota_state_t;

/// 只检查：读清单、比版本，有新版本就停在 TOS_OTA_AVAILABLE，不动下载槽。manifest_url 为空用默认清单，否则读它
/// （http 只给局域网私网地址）。/ Check only: read the manifest and compare versions, stopping at TOS_OTA_AVAILABLE
/// when there is a newer one, without touching the update slot. An empty manifest_url reads the default manifest; plain
/// http is only for private LAN addresses.
esp_err_t tos_ota_check(const char* manifest_url);

/// 装刚检查到的那个版本。只有状态是 TOS_OTA_AVAILABLE 时才认，否则返回 ESP_ERR_INVALID_STATE。
/// / Install the version the last check found. Only valid in TOS_OTA_AVAILABLE; otherwise ESP_ERR_INVALID_STATE.
esp_err_t tos_ota_install(void);

/// 检查并直接装：检查到新版本就接着下，不等人。给调用 os.firmware.install() 的应用用，界面自己走上面两步。
/// / Check and install in one go: a newer version is downloaded at once. For apps calling os.firmware.install(); the UI
/// uses the two steps above.
esp_err_t tos_ota_start(const char* manifest_url);

/// 当前状态。/ The current state.
tos_ota_state_t tos_ota_state(void);

/// 清单上的版本号，还没读到时为空串。/ The manifest's version, empty until read.
const char* tos_ota_version(void);

/// 清单上的更新说明（换行分段），清单没写时为空串。/ The manifest's release notes (newline separated), empty when the
/// manifest has none.
const char* tos_ota_notes(void);

/// 已经收下的字节数（含写好的部分）。/ Bytes received so far.
size_t tos_ota_done(void);

/// 要下的总字节数，还不知道时为 0。/ Total bytes to fetch, 0 when unknown.
size_t tos_ota_total(void);

/// 失败原因（已翻译），没有失败时为空串。/ The failure reason (translated), empty when there is none.
const char* tos_ota_error(void);

/// 这次清单用的源：default（默认）/ backup（备用）/ custom（调用者指定）。/ The manifest source for this run.
const char* tos_ota_source(void);

/// 放弃正在进行的安装；写进非活动槽的数据作废，活动槽不变。/ Abandon the install in progress; the inactive slot's
/// data is discarded and the running slot is untouched.
void tos_ota_abort(void);
