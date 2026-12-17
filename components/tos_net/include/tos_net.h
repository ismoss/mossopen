/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：TreaderOS 联网服务。只在后台任务里联网：有请求才起 Wi-Fi，空闲 30 秒就关；请求排队一个个做，结果由主循环取。
 * Wi-Fi 先用 TF 卡 TreaderOS/config.json 里写的，没有就只读 Treader 存在 NVS 的那一个（不改它）。
 * 宿主地址写在同一个 config.json；配对拿到的令牌存在 NVS 的 tos 命名空间。
 *
 * English: TreaderOS networking. Networking happens only on a background task: Wi-Fi comes up on demand and goes down
 * after 30 idle seconds; requests queue and run one at a time, and the main loop collects results. Wi-Fi comes from
 * TreaderOS/config.json on the TF card, else from the network Treader saved in NVS (read-only). The host address
 * lives in the same config.json; the pairing token is kept in NVS namespace tos.
 *
 * 冻结：不写 Treader 的 NVS 命名空间，只写 tos；不碰界面。
 * Frozen: never writes Treader's NVS namespaces, only tos; no UI.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 系统配置文件（TF 卡）。/ System config file on the TF card.
#define TOS_NET_CONFIG_PATH "/sdcard/TreaderOS/config.json"
/// 写回时原文件不是合规 JSON（手改坏了、带 BOM、超长）就先备份到这里，只留最近一份。/ Where an unclean original
/// (badly hand-edited, a BOM, too long) is backed up before a save; only the latest is kept.
#define TOS_NET_CONFIG_BACKUP TOS_NET_CONFIG_PATH ".bak"

/// 起联网服务（不连网）。activity 在 Wi-Fi 开关时回调（主程序用它调整刷屏）。/ Start the service without connecting;
/// activity is called when Wi-Fi goes up or down (the main program adjusts presenting).
esp_err_t tos_net_start(void (*activity)(bool online));

/// 第一次初始化 Wi-Fi 内部内存不够时：先调 yield 让别人（蓝牙）腾内存，返回真就再试一次，试完调 restore（不管成没
/// 成）。两个都在联网任务里调。不设就不让。/ When the first Wi-Fi init runs out of internal memory: call yield to have
/// others (Bluetooth) make room, retry once when it returns true, then call restore (either way). Both are called on
/// the network task. Unset means no yielding.
void tos_net_set_memory_yield(bool (*yield)(void), void (*restore)(void));

/// 重新读配置（宿主地址、保存的 Wi-Fi）。/ Re-read the config (host address, saved Wi-Fi).
void tos_net_reload(void);

typedef struct {
    bool has_wifi;          ///< 有保存过的 Wi-Fi / Some Wi-Fi network is saved
    bool wifi_from_treader; ///< ssid 来自 Treader 保存的 / ssid comes from Treader's saved networks
    char ssid[33];          ///< 联网时是连着的网络，否则是会先试的那个 / The joined network while online, else the one tried first
    bool has_host;          ///< 填了宿主地址 / A host address is set
    char host[160];
    bool paired;            ///< 有令牌 / Holds a token
    bool online;            ///< Wi-Fi 现在连着 / Wi-Fi is up right now
    bool wifi_always;       ///< Wi-Fi 常开（默认开）/ Wi-Fi kept on (on by default)
    int wifi_rssi;          ///< 连着的信号 dBm，没连是 -127 / RSSI while online, -127 when offline
    char last_error[160];   ///< 最近一次联网失败的原因（给人看）/ Last network failure (for people)
    int scale;              ///< config.json 里的显示大小，0 没设 / Display size in config.json, 0 when unset
    char wallpaper[200];    ///< 锁屏壁纸，pictures/ 下的相对路径，空是不用 / Lock wallpaper under pictures/, empty for none
    char desktop[200];      ///< 桌面背景（0.0.37 起），pictures/ 下的相对路径，空是不用 / Desktop background (firmware 0.0.37+)
    int desktop_fade;       ///< 桌面背景淡化：0 不淡、1 淡一些、2 很淡（默认 1）/ Background fade: 0 none, 1 lighter, 2 much lighter
    char font[160];         ///< 设置里选的字体：空是没选过（用 fonts/ 里排第一的），"builtin" 内置，否则卡上路径 /
                            ///< The font picked in Settings: empty when never picked (the first in fonts/), "builtin",
                            ///< or a card path
    int lock_idle;          ///< 不碰几分钟自动锁屏，0 从不（没设是 2）/ Minutes idle before an automatic lock, 0 never (2 when unset)
    int lock_mode;          ///< 锁屏：0 浅睡、1 关机、2 深睡 / Locking: 0 light sleep, 1 power off, 2 deep sleep
    int lock_style;         ///< 锁屏样式：0 阅读票根、1 壁纸锁屏、2 书架拼贴、3 透明 PNG 书封、4 关闭锁屏、5 极简时钟（默认 1）
                            ///< Lock style: 0 ticket, 1 wallpaper, 2 shelf collage, 3 transparent PNG cover, 4 off, 5 minimal clock (1 by default)
    int shelf_style;        ///< 书架样式：1 深色书轨、2 亚克力书架、5 列表书架、6 液态玻璃（默认 2，3/4 已并入 2）
                            ///< Shelf style: 1 dark rails, 2 acrylic, 5 list, 6 glass (2 by default; 3/4 fold into 2)
    int main_refresh;       ///< 主页刷新模式：0 普通、1 快刷、2 水波纹（默认 0）/ Main refresh mode: 0 normal, 1 fast, 2 ripple (0 by default)
    int text_depth;         ///< 系统对比度：0 柔和、1 标准、2 清晰、3 鲜明、4 高对比（默认 1）/ System contrast: 0 soft … 4 high (1 by default)
    int text_size;          ///< 正文字号：0 小、1 标准、2 大、3 特大（默认 1）/ Body text size: 0 small, 1 standard,
                            ///< 2 large, 3 extra large (1 by default)
    bool pickup_wake;       ///< 浅睡锁屏时拿起就唤醒（默认关）/ Lift to wake from the light-sleep lock (off by default)
    int wake_presses;       ///< 双击解锁：1 单次、2 双击（默认 1）/ Unlock presses: 1 single, 2 double (1 by default)
    bool home_full;         ///< 首页强刷：每次回到首页整屏 GC16（默认关）/ Full GC16 refresh when entering the home page (off by default)
    bool staged_shutdown;   ///< 关机睡眠：先浅睡十分钟再深睡（默认开，照 mossread）/ Staged shutdown: light sleep ten
                            ///< minutes, then deep sleep (on by default, as in mossread)
    bool time_auto;         ///< 联网时自动校时（默认开）/ Sync the clock when online (on by default)
    int tz;                 ///< 时区序号，见 tos_time.h（默认 0）/ Zone index, see tos_time.h (0 by default)
    bool tarot;             ///< 锁屏显示今日塔罗（默认关）/ Show the daily tarot on the lock screen (off by default)
    bool smooth;            ///< 文字平滑（抗锯齿，默认开）/ Text smoothing (antialiasing, on by default)
    bool book_images;       ///< 书内图片（默认开，false 关闭书内图片）/ Book images (on by default; false hides images in books)
    bool bluetooth;         ///< 设置里打开了蓝牙（默认关）/ Bluetooth is on in Settings (off by default)
    bool sound;             ///< 应用可以发声（默认开）/ Apps may make sounds (on by default)
    bool touch_sound;       ///< 触摸音（默认关）/ Touch click sound (off by default)
    int volume;             ///< 音量：1 低、2 中、3 高（默认 2）/ Volume: 1 low, 2 medium, 3 high (2 by default)
    char signature[64];     ///< 状态栏签名，空是不显示 / Status-bar signature, empty for none
    char device_name[64];   ///< 设置页资料卡的设备名，空是用板子给的名字 / Device name on the settings profile card, empty for the board's
    char avatar[200];       ///< 资料卡头像，pictures/ 下的相对路径，空是画名字首字 / Profile avatar under pictures/, empty draws the initial
    char dns_main[16];      ///< 主 DNS，空是跟随路由器 / Main DNS, empty follows the router
    char dns_backup[16];    ///< 备 DNS，空是跟随路由器 / Backup DNS, empty follows the router
    bool frontlight_enabled;
    int frontlight_brightness, frontlight_warmth; ///< 0..100, default 50
    int reader_gesture[5];  ///< 阅读正文手势：左滑 / 右滑 / 上滑 / 下滑 / 长按；0 保持内置行为，1 上一页、2 下一页、
                            ///< 3 阅读工具栏、4 切换全屏、5 返回主页、6 手动全刷、7 不操作 / Body gestures for left,
                            ///< right, up, down and hold; 0 keeps the built-in behaviour, 1 previous page, 2 next page,
                            ///< 3 reading toolbar, 4 toggle full screen, 5 back home, 6 manual full refresh, 7 nothing
    int reader_key[3];      ///< 阅读正文三键：左 / 中 / 右；0 保持内置行为，1–7 同手势动作 / Reader keys: left,
                            ///< middle, right; 0 keeps the built-in behaviour, 1-7 as the gesture actions
    int system_key[3];      ///< 阅读正文以外三键：左 / 中 / 右；0 保持内置行为，1–7 同手势动作 / Keys outside the
                            ///< reader: left, middle, right; 0 keeps the built-in behaviour, 1-7 as the actions
    int reader_full_pages;  ///< 阅读自动全刷间隔：0 不强制、5/10/15/30 页（默认 15）/ Auto full refresh interval: 0 off,
                            ///< 5/10/15/30 pages (default 15)
    bool reader_power_turn; ///< 阅读正文时短按电源键翻下一页（默认关）/ Short power press turns the next page while
                            ///< reading (off by default)
} tos_net_status_t;
void tos_net_status(tos_net_status_t* out);

/// 改卡上 config.json 里的设置；字段为 NULL 表示不改。换了 Wi-Fi 名又没给密码时密码清空；clear_wifi 删掉
/// config.json 里的 Wi-Fi（之后用 Treader 保存的）。写成功后重新读设置，换了 Wi-Fi 的话断开旧连接。
/// / Change the settings in config.json on the card; NULL fields stay as they are. A new Wi-Fi name without a
/// password clears the password; clear_wifi removes the Wi-Fi from config.json (Treader's saved one is used then).
/// After a successful write the settings are read again and a changed Wi-Fi drops the old connection.
typedef struct {
    const char* host;
    const char* ssid;
    const char* password;
    bool clear_wifi;
    int scale;   ///< 显示大小百分比，0 不改 / Display size percent, 0 to keep
    const char* wallpaper;   ///< 锁屏壁纸（pictures/ 下的相对路径），NULL 不改，"" 不用 / Lock wallpaper under pictures/; NULL keeps, "" clears
    const char* desktop;     ///< 桌面背景，NULL 不改，"" 不用 / Desktop background; NULL keeps, "" clears
    int desktop_fade;        ///< 桌面背景淡化：0 不改，n 存成 n-1（0～2）/ Background fade: 0 keeps, n stores n-1 (0-2)
    const char* font;        ///< 字体："builtin" 或卡上路径，NULL 不改，重启生效 / Font: "builtin" or a card path; NULL keeps; applies on restart
    int lock_idle;           ///< 自动锁屏分钟数：-1 不改，0 从不 / Auto-lock minutes: -1 keeps, 0 never
    int lock_mode;           ///< 锁屏：-1 不改，0 浅睡，1 关机，2 深睡 / Locking: -1 keeps, 0 light, 1 off, 2 deep
    int lock_style;          ///< 锁屏样式：0 不改，1–6 存成 0–5（照 mossread 的六档）/ Lock style: 0 keeps, 1-6 store 0-5 (mossread's six styles)
    int shelf_style;         ///< 书架样式：0 不改，1 / 2 / 5 / 6 照 mossread 的四档（3、4 存成 2）
                             ///< Shelf style: 0 keeps, 1/2/5/6 as mossread's four styles (3 and 4 store as 2)
    int main_refresh;        ///< 主页刷新模式：0 不改，1 普通，2 快刷，3 水波纹 / Main refresh mode: 0 keeps, 1 normal, 2 fast, 3 ripple
    int text_depth;          ///< 系统对比度：0 不改，1–5 对应 0–4（存成 0～4）/ System contrast: 0 keeps, 1-5 map to 0-4 (stored as 0-4)
    int text_size;           ///< 正文字号：0 不改，n 存成 n-1（0～3）/ Body text size: 0 keeps, n stores n-1 (0-3)
    int pickup;              ///< 抬起唤醒：0 不改，1 关，2 开 / Lift to wake: 0 keeps, 1 off, 2 on
    int wake_presses;        ///< 双击解锁：0 不改，1 单次，2 双击 / Unlock presses: 0 keeps, 1 single, 2 double
    int home_full;           ///< 首页强刷：0 不改，1 关，2 开 / Home full refresh: 0 keeps, 1 off, 2 on
    int staged_shutdown;     ///< 关机睡眠：0 不改，1 彻底断电，2 先浅后深 / Staged shutdown: 0 keeps, 1 off, 2 staged
    int time_auto;           ///< 自动校时：0 不改，1 关，2 开 / Auto time: 0 keeps, 1 off, 2 on
    int tz;                  ///< 时区：0 不改，n 是第 n-1 个 / Zone: 0 keeps, n is zone n-1
    int tarot;               ///< 今日塔罗：0 不改，1 关，2 开 / Daily tarot: 0 keeps, 1 off, 2 on
    int smooth;              ///< 文字平滑：0 不改，1 关，2 开 / Text smoothing: 0 keeps, 1 off, 2 on
    int book_images;         ///< 书内图片：0 不改，1 关，2 开 / Book images: 0 keeps, 1 off, 2 on
    int bluetooth;           ///< 蓝牙：0 不改，1 关，2 开 / Bluetooth: 0 keeps, 1 off, 2 on
    int sound;               ///< 声音：0 不改，1 关，2 开 / Sound: 0 keeps, 1 off, 2 on
    int touch_sound;         ///< 触摸音：0 不改，1 关，2 开 / Touch sound: 0 keeps, 1 off, 2 on
    int volume;              ///< 音量：0 不改，1 低、2 中、3 高 / Volume: 0 keeps, 1 low, 2 medium, 3 high
    const char* signature;   ///< 状态栏签名，NULL 不改，"" 清除 / Status-bar signature: NULL keeps, "" clears
    const char* device_name; ///< 设备名，NULL 不改，"" 回到板子的名字 / Device name: NULL keeps, "" back to the board's
    const char* avatar;      ///< 头像（pictures/ 下的相对路径），NULL 不改，"" 不用 / Avatar under pictures/: NULL keeps, "" none
    const char* dns_main;    ///< 主 DNS，NULL 不改，"" 跟随路由器 / Main DNS: NULL keeps, "" follows the router
    const char* dns_backup;  ///< 备 DNS，NULL 不改，"" 跟随路由器 / Backup DNS: NULL keeps, "" follows the router
    int wifi_always;         ///< Wi-Fi 常开：0 不改，1 关，2 开 / Wi-Fi always on: 0 keeps, 1 off, 2 on
    int frontlight_enabled;   ///< 0 keeps, 1 off, 2 on
    int frontlight_brightness, frontlight_warmth; ///< 0 keeps, n stores n-1 (1..101)
    const char* lang;        ///< 系统语言 "zh"、"en"、"ja"、"ko"，NULL 不改 / System language, NULL keeps
    int reader_gesture_slot;  ///< 要改的手势槽位 0–4，<0 不改 / Gesture slot to change, 0-4; <0 keeps all
    int reader_gesture_value; ///< 该槽位的新动作 0–7，0 是默认 / The slot's new action, 0-7; 0 is the default
    int reader_key_slot;      ///< 要改的按键槽位 0–2（左 / 中 / 右），<0 不改 / Key slot to change, 0-2 (left / middle /
                              ///< right); <0 keeps all
    int reader_key_value;     ///< 该按键的新动作 0–7，0 是默认 / The key's new action, 0-7; 0 is the default
    int system_key_slot;      ///< 要改的系统按键槽位 0–2（左 / 中 / 右），<0 不改 / System key slot to change, 0-2;
                              ///< <0 keeps all
    int system_key_value;     ///< 该按键的新动作 0–7，0 是默认 / The key's new action, 0-7; 0 is the default
    int reader_full_pages;    ///< 自动全刷间隔：0 不改，1–5 依次是 0 / 5 / 10 / 15 / 30 页 / Auto full refresh: 0 keeps,
                              ///< 1-5 map to 0/5/10/15/30 pages
    int reader_power_turn;    ///< 电源键翻页：0 不改，1 关，2 开 / Power-key page turn: 0 keeps, 1 off, 2 on
} tos_net_config_t;
esp_err_t tos_net_configure(const tos_net_config_t* c);

/// 保存的 Wi-Fi（不含密码），来源见 TOS_WIFI_*。/ A saved Wi-Fi network (no password); see TOS_WIFI_* for sources.
#define TOS_WIFI_OWN 0       ///< TreaderOS 自己保存的（卡上加密文件）/ Saved by TreaderOS (encrypted card file)
#define TOS_WIFI_CONFIG 1    ///< config.json 里手写的 / Written by hand in config.json
#define TOS_WIFI_TREADER 2   ///< Treader 保存的（只读）/ Saved by Treader (read only)
typedef struct {
    char ssid[33];
    uint8_t source;
    uint32_t last_ok;   ///< 上次连上的 Unix 时间，0 不知道 / Unix time of the last join, 0 when unknown
} tos_wifi_known_t;
/// 联网时会依次试的网络：自己保存的（最近连上的在前）、config.json、Treader 的。返回个数。/ The networks tried when
/// joining, in order: our own (most recent first), config.json, Treader's. Returns the count.
int tos_net_wifi_known(tos_wifi_known_t* out, int max);
/// 保存一个网络到卡上的加密列表，并排到最前。/ Save a network to the encrypted card list, first in line.
esp_err_t tos_net_wifi_save(const char* ssid, const char* pass);
/// 从卡上的列表删掉（只能删自己保存的）。/ Remove it from the card list (only our own can be removed).
esp_err_t tos_net_wifi_forget(const char* ssid);
/// 优先使用：把一个已知的网络排到最前（config.json 和 Treader 的会连密码一起存进自己的列表，原处不动）。密码只在
/// C 里传，不交给 JS。/ Prefer: move a known network to the front (one from config.json or Treader is saved with its
/// password into our own list, the original left alone). The password stays in C and never reaches JS.
esp_err_t tos_net_wifi_prefer(const char* ssid);
/// 长时间下载（在线更新）先连上保存的 Wi-Fi 并一直开着：提交 LINK 1，等连上（最多 30 秒）。那份回复没人取，主循环
/// 会丢掉。/ A long download (online update) first joins saved Wi-Fi and keeps it on: submit LINK 1 and wait for the join
/// (at most 30 s). Nobody takes that reply; the main loop drops it.
esp_err_t tos_net_wifi_ensure(void);
/// 放开：射频恢复空闲关。/ Let go: idle shutdown resumes.
void tos_net_wifi_release(void);
/// 排一个扫描：结果的 body 是 JSON 数组 [{"ssid","rssi","secure"}]（同名只留信号最强的，从强到弱）。返回编号。
/// / Queue a scan: the result body is a JSON array [{"ssid","rssi","secure"}] (strongest per name, strongest first).
/// Returns the job id.
int tos_net_submit_scan(void);
/// 传文件用的连接：mode 1 连保存的 Wi-Fi 并一直开着（不按空闲关），2 开设备热点，0 放开。结果的 body 是 JSON
/// {"mode","ip","ssid","password"}。开着热点时普通请求直接报错。/ A link for transfers: mode 1 joins saved Wi-Fi
/// and keeps it on (no idle shutdown), 2 opens the device hotspot, 0 lets go. The result body is JSON
/// {"mode","ip","ssid","password"}. While the hotspot is on, ordinary requests fail at once. New link setup is
/// rejected while an earlier teardown/result is outstanding; take that result before retrying.
int tos_net_submit_link(int mode);
/// 排一个“查最新固件”的请求：直接问 GitHub 上 TreaderOS 的“最新构建”发布（地址写死在固件里，不经宿主、不带令牌），
/// 结果的 body 是 GitHub 回的 JSON。只给设置页用。/ Queue a "latest firmware" request: asks GitHub directly for
/// TreaderOS's latest-build release (the address is fixed in the firmware; no host, no token); the result body is
/// GitHub's JSON. For the settings page only.
int tos_net_submit_release(void);
/// 下个请求前断开 Wi-Fi，重新挑网络（保存了新网络后用）。/ Drop Wi-Fi before the next request and pick a network
/// again (after saving a new one).
void tos_net_wifi_changed(void);

/// 存 / 清配对令牌（NVS tos 命名空间）。/ Store or clear the pairing token (NVS namespace tos).
esp_err_t tos_net_set_token(const char* token);

/// 一个请求。path 是宿主上的路径（/v1/...）；body 为 NULL 时用 GET。save_to 非空时把响应体写进这个文件。
/// / One request. path is a host path (/v1/...); a NULL body means GET. With save_to, the body goes to that file.
typedef struct {
    const char* method;
    const char* path;
    const char* body;
    const char* app_hash;   ///< X-App-Hash
    const char* if_none_match;
    const char* save_to;
    size_t max_body;        ///< 内存里最多收多少字节（0 用 256 KB）/ Most bytes kept in memory (0 for 256 KB)
} tos_net_req_t;

typedef struct {
    int job;
    esp_err_t err;          ///< ESP_OK 表示拿到了 HTTP 响应 / ESP_OK means an HTTP response arrived
    int status;             ///< HTTP 状态码 / HTTP status
    char* body;             ///< 响应体（PSRAM，以 0 结尾，调用方 tos_net_free）/ Body (PSRAM, NUL-terminated; caller frees)
    size_t len;
    char hash[72];          ///< X-Tos-Hash
    char error[160];        ///< 失败原因（给人看）/ Why it failed (for people)
} tos_net_result_t;

/// 排一个请求，返回编号（失败返回 0）。字符串都会复制。/ Queue a request and return its id (0 on failure). Strings
/// are copied. At most thirteen ordinary jobs/results remain outstanding until taken;
/// transfer teardown has one reserved slot. Incomplete string copies are rejected.
int tos_net_submit(const tos_net_req_t* req);
/// 取一个完成的结果；没有返回 false。/ Take one finished result; false when none.
bool tos_net_take(tos_net_result_t* out);
/// 取消此前排的所有宿主请求（应用被结束时调）：还在排队的不再发，正在下的停下、删掉临时文件，结果的 error 是“已取消”。
/// 传文件的连接和 Wi-Fi 扫描不受影响。/ Cancel every host request queued so far (called when an app ends): queued
/// ones are never sent and the one under way stops, its temporary file removed; their results say "已取消". Transfer
/// links and Wi-Fi scans are unaffected.
void tos_net_cancel_all(void);
/// Gate all new jobs and cancel/drain previously admitted work (including mandatory
/// queued transfer teardown) before removing SD
/// power or entering sleep. True means every worker stream is closed; false means
/// timeout and callers MUST keep SD mounted/powered. Admission stays closed on
/// either result until resume. This timeout bounds the polling wait, not the
/// underlying operation: Wi-Fi joins wait up to 15 s each (at most three), HTTP
/// operations use 20 s (LAN probes 2 s), and scan/NTP/SD-close work also runs to
/// completion. Active release reads have no whole-request deadline. Call from
/// the UI/lifecycle owner, never the worker.
bool tos_net_suspend(unsigned timeout_ms);
void tos_net_resume(void);
/// 关掉 Wi-Fi 射频（不在传文件时）；先 tos_net_suspend 再调。下一个请求会照常重新连。等到网络任务关好了返回 true。
/// / Turn the Wi-Fi radio off (unless a transfer holds it); call after tos_net_suspend. The next request reconnects as
/// usual. True once the network task has done it.
bool tos_net_radio_off(unsigned timeout_ms);
/// 正在写文件的请求的进度：已收 done 字节，共 total 字节（宿主没给长度时为 0）。不是这个请求在下返回 false。
/// / Progress of a request writing to a file: done bytes received of total (0 when the host gave no length). False when
/// that request is not the one downloading.
bool tos_net_progress(int job, size_t* done, size_t* total);
void tos_net_free(tos_net_result_t* r);

/// 在栈放内部内存的小任务里跑 fn(arg) 并等它跑完；本来就在内部内存栈上就直接调。读写 NVS、进浅睡这类会暂停 flash 缓存的
/// 事，以及硬件 AES-GCM 所需的 DMA 栈缓冲，栈在 PSRAM 里的任务（桌面和应用的主循环）要经过这里。
/// 开机先调 tos_internal_start()。
/// Run fn(arg) on a small task whose stack is in internal memory and wait for it; called directly when already on an
/// internal stack. Things that suspend the flash cache, such as NVS reads and writes or light sleep, cannot be done by
/// a task whose stack is in PSRAM (the launcher and app loop). Hardware AES-GCM also requires DMA-capable stack
/// buffers. These operations go through here. Call tos_internal_start() at boot first.
void tos_internal_call(void (*fn)(void* arg), void* arg);

/// 写 TF 卡上的加密文件：和保存的 Wi-Fi 用同一个设备钥匙，按 purpose 派生另一把文件钥匙（AES-256-GCM，先写 .tmp
/// 再换下）。最多 8 KB。/ Write an encrypted file on the TF card: the same device key as the saved Wi-Fi, with another
/// file key derived from purpose (AES-256-GCM, written to .tmp and swapped in). At most 8 KB.
esp_err_t tos_secret_save(const char* path, const char* purpose, const void* data, size_t len);

/// 读 tos_secret_save 写的文件。没有文件、钥匙不对或坏了都返回 ESP_ERR_NOT_FOUND（当没有），读卡失败返回
/// ESP_FAIL（这时不能覆盖）。/ Read a file written by tos_secret_save. A missing, wrong-key or corrupt file returns
/// ESP_ERR_NOT_FOUND (treat as none); a card read failure returns ESP_FAIL (do not overwrite then).
esp_err_t tos_secret_load(const char* path, const char* purpose, void* buf, size_t cap, size_t* len);
/// 本机生成、存在 TF 卡上的东西（应用字节码缓存）用的校验钥匙：同一个设备钥匙按 purpose 和这份固件的 ELF 哈希派生，
/// 换固件就换钥匙，旧缓存自然校验不过。没有设备钥匙时新建。/ The key that authenticates things this device makes and
/// keeps on the TF card (the app bytecode cache): derived from the same device key with purpose and this firmware's ELF
/// hash, so a new firmware means a new key and old caches stop verifying. Creates the device key when missing.
bool tos_secret_build_key(const char* purpose, uint8_t key[32]);
/// 起帮手任务（开机调一次）。/ Start the helper task (once at boot).
esp_err_t tos_internal_start(void);

#ifdef __cplusplus
}
#endif
