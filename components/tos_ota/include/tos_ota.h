/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：固件更新，两个来源。联网：分两步，先只读清单（版本、更新说明、镜像地址、整包 SHA-256、大小）并停下，界面把新
 * 版本和说明摆出来；用户确认后才把镜像流式写进非活动槽，算整包哈希比对，成功后切槽。TF 卡：读卡根目录的升级包，验完镜像
 * 头再写，同样只写非活动槽。两个来源都不重启，交给界面决定什么时候重启或关机。
 *
 * English: Firmware updates from two sources. Online, in two steps: first only the manifest is read (version, notes,
 * image URL, whole-file SHA-256, size) and it stops there so the UI can show the new version and its notes; only after
 * the user confirms is the image streamed into the inactive slot, the whole-file hash compared, and the boot partition
 * switched. From the TF card: the package at the card root is read, its image header verified, then written — again
 * into the inactive slot only. Neither source restarts; the UI decides when to restart or power off.
 *
 * 冻结：只写非活动槽（活动槽永远不碰），校验不过不切槽，不给 http 降低 TLS 校验（只允许局域网私网地址用 http 测），
 * 不做静默安装 —— 检查到新版本绝不自己开始下载，必须有人点。TF 卡的包同样必须先检查、必须是人点的，卡上放个文件不等于
 * 授权升级。
 * Frozen: write the inactive slot only, never switch when verification fails, never lower TLS checking for http (plain
 * http is accepted only for private LAN addresses while testing), and never install silently: finding a newer version
 * never starts the download by itself, a person has to ask for it. A card package is no different: it has to be checked
 * first and installed by a person; a file on the card is not permission to upgrade.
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

/// TF 卡根目录的升级包：先找发布名，找不到再找兼容名。/ The TF upgrade package at the card root: the release name
/// first, the compatible one when that is absent.
#define TOS_OTA_TF_PATH     "/sdcard/treaderos-upgrade.bin"
#define TOS_OTA_TF_ALT_PATH "/sdcard/TreaderOS.bin"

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

/* ---- TF 卡升级 / Upgrade from the card ---- */

/// 检查 TF 卡根目录的升级包：只读镜像头，不写任何分区，也不联网。返回 ESP_OK 表示这个包能装，之后才能调
/// tos_ota_tf_install()；别的返回值一律附带一句说明（tos_ota_tf_message()）。
/// / Inspect the package at the card root: read the image header only, writing nothing and going online for nothing.
/// ESP_OK means the package can be installed, which is what tos_ota_tf_install() needs; anything else comes with a
/// sentence in tos_ota_tf_message().
esp_err_t tos_ota_tf_check(void);

/// 装检查过的那个 TF 卡升级包。和联网更新一样写非活动槽、校验通过才切槽、不重启；进度用 tos_ota_done() /
/// tos_ota_total()，状态用 tos_ota_state()，源是 "tf"。/ Install the package the check accepted. Like the online
/// update it writes the inactive slot, switches only after verification and never restarts; progress comes from
/// tos_ota_done() / tos_ota_total(), the state from tos_ota_state(), and the source reads "tf".
esp_err_t tos_ota_tf_install(void);

/// 检查用的那个包的实际路径，还没检查过时为空串。/ The path the check used, empty before a check.
const char* tos_ota_tf_path(void);

/// 包里的版本号，还没检查过时为空串。/ The version in the package, empty before a check.
const char* tos_ota_tf_version(void);

/// 包的大小，还没检查过时为 0。/ The package size, 0 before a check.
size_t tos_ota_tf_size(void);

/// 检查结论（已翻译），成功时也有一句。/ The check's verdict (translated), which is a sentence even on success.
const char* tos_ota_tf_message(void);
