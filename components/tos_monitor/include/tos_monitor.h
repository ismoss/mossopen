/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：远程监看。局域网上用浏览器看设备屏幕、点哪儿注哪儿。默认关，每次开机也回到关；打开时只在 RAM 里生成
 * 一个 128 位密钥，画面和触摸两条接口都校验它，静态网页壳本身不含隐私。服务跟着联网状态起停，空闲十分钟自动关。
 *
 * English: Remote monitor. A browser on the LAN mirrors the screen and injects touches. Off by default and after
 * every boot; enabling creates a RAM-only 128-bit token that both the frame and the touch endpoints check, while the
 * static page shell holds no private data. The service follows network readiness and turns itself off after ten
 * idle minutes.
 *
 * 冻结：密钥不写 NVS、不写日志；开关不持久化；不接管本机触摸以外的东西。
 * Frozen: the token never goes to NVS or the logs; the switch is never persisted; nothing but the local touch is
 * overridden.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tos_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 服务端口（传文件用 80，这里错开）。/ Service port (transfer uses 80; this one stays clear of it).
#define TOS_MONITOR_PORT 8123

/// 现在开着没有。/ Whether it is on.
bool tos_monitor_enabled(void);
/// 改开关；真的变了返回 true。打开时换一个新密钥，关闭时清掉密钥和地址。
/// / Change the switch; true when it actually changed. Turning on mints a new token, turning off clears the token
/// and the address.
bool tos_monitor_set_enabled(bool on);

/// 带密钥的完整地址（http://ip:8123/#k=...）；没起来时是空串。/ The full URL with the token; empty while not serving.
void tos_monitor_url(char* buf, size_t cap);
/// 不带密钥的服务地址（http://ip:8123）；没起来时是空串。/ The service URL without the token; empty while not serving.
void tos_monitor_base_url(char* buf, size_t cap);
/// 这次开着的密钥（32 位十六进制）；关着时是空串。/ This session's token (32 hex digits); empty while off.
void tos_monitor_token(char* buf, size_t cap);

/// 主循环每轮调一次：记下帧缓冲、按开关和联网状态起停服务、处理空闲自动关。direct 为假（屏幕不是本机的
/// 竖屏直读布局）时不出图，画面接口回 503。
/// / Called once per loop round: records the framebuffer, starts or stops the service from the switch and network
/// readiness, and applies the idle auto-off. With direct false (the panel is not in the local inverted-portrait
/// layout) no frame is produced and the frame endpoint answers 503.
void tos_monitor_tick(const uint8_t* framebuffer, int w, int h, bool direct);

/// 主循环取触摸时先问它：有远程注入就把这一帧盖过去，返回 true。会话靠后续请求推进，超过 1.5 秒没有请求就
/// 自己结束，免得网页关掉以后本机像被按住。
/// / Asked by the loop before it uses a touch sample: with a remote injection the sample is replaced and true is
/// returned. A session is advanced by further requests and ends by itself after 1.5 s without one, so closing the
/// page never leaves the device feeling held down.
bool tos_monitor_inject(tos_touch_t* touch);

#ifdef __cplusplus
}
#endif
