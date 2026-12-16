/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：远程监看的 HTTP 服务（esp_http_server，8123 端口）。GET / 给监看网页；GET /screen 出一张半分辨率
 * 灰度 BMP；GET /touch?t=&x=&y= 注入一次触摸。画面和触摸都要带 X-Pico-Key 头，值是这次开机才生成的密钥。
 * 网页壳本身不含隐私，密钥只经 URL fragment 传给页面脚本，浏览器不会把它发给服务器。
 *
 * English: The remote-monitor HTTP service (esp_http_server, port 8123). GET / serves the page; GET /screen returns a
 * half-resolution gray BMP; GET /touch?t=&x=&y= injects one touch. Frame and touch both require the X-Pico-Key header
 * holding the token minted for this session. The page shell holds no private data and the token reaches the script
 * only through the URL fragment, which browsers never send to the server.
 *
 * 冻结：密钥不落盘、不写日志；不改 Wi-Fi 省电（联网组件连上时已经是 PS_NONE）；不画屏、不碰 NVS。
 * Frozen: the token never reaches storage or the logs; Wi-Fi power save is left alone (the network component already
 * runs PS_NONE while up); nothing here draws or touches NVS.
 */
#include "tos_monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "tos_net.h"

static const char* TAG = "tos_monitor";

/* ---- 尺寸 / Geometry ---- */

// 逻辑（触摸）684x1216，物理 1216x684；画面按半分辨率出图 342x608。点按由网页按比例换算，与画面分辨率无关。
// Logical (touch) 684x1216 over a physical 1216x684; the frame serves at half size, 342x608. The page maps taps by
// ratio, so the frame resolution does not matter.
#define MON_LOGICAL_W 684
#define MON_LOGICAL_H 1216
#define MON_W (MON_LOGICAL_W / 2)
#define MON_H (MON_LOGICAL_H / 2)
#define MON_STRIDE ((MON_W + 3) & ~3)
#define MON_BMP_HEADER 1078
#define MON_BMP_SIZE (MON_BMP_HEADER + (size_t)MON_STRIDE * MON_H)

#define MON_IDLE_MS 600000ll   ///< 十分钟没有网页请求就自动关 / Ten idle minutes turn it off
#define MON_RETRY_MS 10000ll   ///< 没连上时多久再要一次常开 / How often to ask for a held link while offline
#define MON_SESSION_MS 1500ll  ///< 注入会话多久没有新请求就放弃 / An injection session ends this long after its last request
#define MON_TOKEN_BYTES 16
#define MON_TOKEN_HEX (MON_TOKEN_BYTES * 2)

/* ---- 状态 / State ---- */

static httpd_handle_t s_http;
static bool s_enabled;
static bool s_frame_ready;
static bool s_hold_ours;              ///< 常开是我们要的（关的时候也只还我们的）/ The held link is ours to give back
static uint8_t* s_bmp;                ///< BMP 头 + 按文件行序的 8 位影像 / header plus file-order 8-bit frame
static const uint8_t* s_fb;           ///< 主循环每轮记下的渲染帧缓冲 / render framebuffer recorded each round
static int s_fb_w, s_fb_h;
static bool s_fb_direct;              ///< 帧缓冲是本地竖屏直读布局 / The framebuffer is in the local inverted-portrait layout
static char s_base[48];               ///< "http://ip:8123" / service address
static char s_url[96];                ///< 服务地址 + 密钥 / service address plus token
static char s_token[MON_TOKEN_HEX + 1];
static portMUX_TYPE s_token_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_bmp_lock;
static int64_t s_next_check_ms;
static int64_t s_last_seen_ms;
static int64_t s_next_link_ms;
static portMUX_TYPE s_seen_mux = portMUX_INITIALIZER_UNLOCKED;

// 注入会话：按下 → 若干次移动 → 抬起。抬起消费一轮后会话结束。只有 httpd 写、主循环读，字段都是定长整数，
// 用临界区而不是互斥锁，主循环每轮都来问一次也不心疼。
// Injection session: down, some moves, then up; the up sample is consumed once and ends it. Only httpd writes and the
// main loop reads, and every field is a fixed-width integer, so a critical section beats a mutex for a call that
// happens every loop round.
static struct {
    bool active, up_pending;
    uint16_t x, y;
    int64_t last_ms;
} s_inject;
static portMUX_TYPE s_inject_mux = portMUX_INITIALIZER_UNLOCKED;

/* ---- 小工具 / Small helpers ---- */

static void note_seen(void) {
    portENTER_CRITICAL(&s_seen_mux);
    s_last_seen_ms = esp_timer_get_time() / 1000;
    portEXIT_CRITICAL(&s_seen_mux);
}

static int64_t last_seen(void) {
    portENTER_CRITICAL(&s_seen_mux);
    const int64_t v = s_last_seen_ms;
    portEXIT_CRITICAL(&s_seen_mux);
    return v;
}

static void make_token(void) {
    static const char hex[] = "0123456789abcdef";
    uint8_t bytes[MON_TOKEN_BYTES];
    esp_fill_random(bytes, sizeof(bytes));
    portENTER_CRITICAL(&s_token_mux);
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        s_token[i * 2] = hex[bytes[i] >> 4];
        s_token[i * 2 + 1] = hex[bytes[i] & 0x0f];
    }
    s_token[MON_TOKEN_HEX] = 0;
    portEXIT_CRITICAL(&s_token_mux);
    memset(bytes, 0, sizeof(bytes));
}

static void clear_token(void) {
    portENTER_CRITICAL(&s_token_mux);
    memset(s_token, 0, sizeof(s_token));
    portEXIT_CRITICAL(&s_token_mux);
}

// 现在的服务地址：先看连着的 Wi-Fi，再看设备热点。两样都没有就是空串。
// The current service address: the joined network first, then the device hotspot; empty when neither is up.
static void current_ip(char* buf, size_t cap) {
    buf[0] = 0;
    static const char* const keys[] = {"WIFI_STA_DEF", "WIFI_AP_DEF"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        esp_netif_t* netif = esp_netif_get_handle_from_ifkey(keys[i]);
        if (!netif) continue;
        esp_netif_ip_info_t ip = {0};
        if (esp_netif_get_ip_info(netif, &ip) != ESP_OK || !ip.ip.addr) continue;
        esp_ip4addr_ntoa(&ip.ip, buf, (int)cap);
        return;
    }
}

static void update_urls(void) {
    char ip[24];
    current_ip(ip, sizeof(ip));
    char base[sizeof(s_base)] = "";
    char token[sizeof(s_token)];
    portENTER_CRITICAL(&s_token_mux);
    memcpy(token, s_token, sizeof(token));
    portEXIT_CRITICAL(&s_token_mux);
    if (ip[0] && token[0]) snprintf(base, sizeof(base), "http://%s:%d", ip, TOS_MONITOR_PORT);
    if (strcmp(base, s_base) != 0) {
        snprintf(s_base, sizeof(s_base), "%s", base);
        if (base[0]) snprintf(s_url, sizeof(s_url), "%s/#k=%s", base, token);
        else s_url[0] = 0;
    }
}

/* ---- 鉴权与响应头 / Auth and headers ---- */

static bool token_matches(const char* candidate) {
    if (!candidate || strlen(candidate) != MON_TOKEN_HEX) return false;
    char expected[MON_TOKEN_HEX + 1];
    portENTER_CRITICAL(&s_token_mux);
    memcpy(expected, s_token, sizeof(expected));
    portEXIT_CRITICAL(&s_token_mux);
    if (!expected[0]) return false;
    // 恒时比较：逐位异或后看整体，不因为先对上的前缀而早退。/ Constant time: XOR every digit, then look once.
    uint8_t diff = 0;
    for (size_t i = 0; i < MON_TOKEN_HEX; ++i) diff |= (uint8_t)candidate[i] ^ (uint8_t)expected[i];
    return diff == 0;
}

static bool request_authorized(httpd_req_t* req) {
    char key[40];
    if (httpd_req_get_hdr_value_str(req, "X-Pico-Key", key, sizeof(key)) != ESP_OK) return false;
    return token_matches(key);
}

static void private_headers(httpd_req_t* req, bool page) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    if (page)
        httpd_resp_set_hdr(req, "Content-Security-Policy",
                           "default-src 'none'; img-src 'self' blob:; connect-src 'self'; "
                           "style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
                           "base-uri 'none'; frame-ancestors 'none'");
}

static esp_err_t deny_request(httpd_req_t* req) {
    private_headers(req, false);
    httpd_resp_set_status(req, "403 Forbidden");
    return httpd_resp_sendstr(req, "forbidden");
}

/* ---- 网页 / The page ---- */

static esp_err_t page_handler(httpd_req_t* req) {
    // 图片按比例缩进窗口：宽高都留 auto 加 max 约束，元素框正好等于渲染后的图，点按换算才准。密钥从
    // location.hash 里取，浏览器不会把它发给服务器，也不会进请求行日志。
    // The picture scales proportionally inside the window: width and height stay auto under max constraints so the
    // element box equals the rendered image and tap mapping stays exact. The token comes from location.hash, which
    // browsers never send to the server or to request logs.
    static const char page[] =
        "<!doctype html><html><head><meta charset=utf-8>"
        "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
        "<title>TreaderOS</title><style>body{margin:0;background:#1c1c1c;color:#ddd;"
        "font-family:sans-serif;text-align:center}#s{display:block;margin:0 auto;"
        "max-width:100vw;max-height:calc(100vh - 34px);width:auto;height:auto;"
        "touch-action:none;image-rendering:pixelated}#t{font-size:13px;padding:6px}"
        "</style></head><body>"
        "<div id=t>...</div><img id=s alt=\"\">"
        "<script>const i=document.getElementById('s'),t=document.getElementById('t');"
        "const k=new URLSearchParams(location.hash.slice(1)).get('k')||'';"
        "let d=false,busy=false,mv=0,wd=0,obu=0;"
        "function h(){return {'X-Pico-Key':k}}"
        "function g(){if(busy)return;if(!/^[0-9a-f]{32}$/.test(k))"
        "{t.textContent='key missing';return;}"
        "busy=true;const c=new AbortController();"
        "clearTimeout(wd);wd=setTimeout(()=>c.abort(),8000);"
        "fetch('/screen?n='+Date.now(),{cache:'no-store',headers:h(),signal:c.signal})"
        ".then(r=>{if(!r.ok)throw Error();return r.blob()})"
        ".then(b=>{clearTimeout(wd);if(obu)URL.revokeObjectURL(obu);"
        "obu=URL.createObjectURL(b);i.src=obu;})"
        ".catch(()=>{clearTimeout(wd);busy=false;t.textContent='waiting';"
        "setTimeout(g,1500);});"
        "}"
        // 看门狗：请求被浏览器丢弃时既不 onload 也不 onerror，busy 会一直卡着不再刷新（手机切后台回来就是这样）。
        // Watchdog: a discarded request fires neither onload nor onerror, leaving busy stuck and nothing refreshing
        // (what a phone does after being backgrounded). Give up after eight seconds and retry.
        "i.onload=()=>{clearTimeout(wd);busy=false;t.textContent='live';setTimeout(g,600);};"
        "i.onerror=()=>{clearTimeout(wd);busy=false;t.textContent='waiting';setTimeout(g,1500);};"
        "document.addEventListener('visibilitychange',()=>{if(!document.hidden&&!busy)g();});"
        "function p(e){const b=i.getBoundingClientRect();return{x:Math.max(0,Math.min(683,"
        "Math.round((e.clientX-b.left)/b.width*684))),y:Math.max(0,Math.min(1215,"
        "Math.round((e.clientY-b.top)/b.height*1216)))};}"
        "function s(a,x,y){fetch('/touch?t='+a+'&x='+x+'&y='+y,"
        "{cache:'no-store',headers:h()}).catch(()=>{});}"
        "i.addEventListener('pointerdown',e=>{d=true;i.setPointerCapture(e.pointerId);"
        "const q=p(e);s(1,q.x,q.y);e.preventDefault();});"
        "i.addEventListener('pointermove',e=>{if(!d)return;const n=Date.now();"
        "if(n-mv<80)return;mv=n;const q=p(e);s(2,q.x,q.y);e.preventDefault();});"
        "i.addEventListener('pointerup',e=>{if(!d)return;d=false;const q=p(e);"
        "s(0,q.x,q.y);e.preventDefault();});"
        "i.addEventListener('contextmenu',e=>e.preventDefault());"
        "g();"
        "</script></body></html>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    private_headers(req, true);
    return httpd_resp_send(req, page, sizeof(page) - 1);
}

/* ---- 出图 / The frame ---- */

// 8 位灰度 BMP 头（含 256 项灰阶调色板，共 1078 字节）：分配时写一次，之后每张复用。
// The 8-bit gray BMP header (256-entry gray palette, 1078 bytes total): written once at allocation and reused.
static void write_bmp_header(void) {
    uint8_t* h = s_bmp;
    const uint32_t body = (uint32_t)MON_STRIDE * MON_H, file = MON_BMP_HEADER + body;
    // 整块清零再填：biPlanes / biBitCount 是 16 位字段、下面只写低字节，脏数据会让解码器判定非法（表现为破图）。
    // Zero the block first: biPlanes and biBitCount are 16-bit fields written low byte only, so leftover garbage makes
    // every decoder reject the file, which looks like a broken image.
    memset(h, 0, 54);
    h[0] = 'B';
    h[1] = 'M';
    for (int i = 0; i < 4; ++i) h[2 + i] = (uint8_t)(file >> (8 * i));
    for (int i = 0; i < 4; ++i) h[10 + i] = (uint8_t)(MON_BMP_HEADER >> (8 * i));
    for (int i = 0; i < 4; ++i) h[14 + i] = (uint8_t)(40 >> (8 * i));
    for (int i = 0; i < 4; ++i) h[18 + i] = (uint8_t)(MON_W >> (8 * i));
    for (int i = 0; i < 4; ++i) h[22 + i] = (uint8_t)(MON_H >> (8 * i));
    h[26] = 1;
    h[28] = 8;
    for (int i = 0; i < 256; ++i) {
        uint8_t* p = h + 54 + i * 4;
        p[0] = p[1] = p[2] = (uint8_t)i;
        p[3] = 0;
    }
}

// 帧缓冲的排布和 tos_ui 的 fb_nibble 一致：px = 逻辑 y，py = 684-1-逻辑 x，索引 py*(1216/2)+px/2，高位是 px 奇。
// 影像行自底向上，半分辨率最近邻取样（影像 (ix,iy) 取逻辑 (2ix,2iy)）。
// The framebuffer matches tos_ui's fb_nibble: px = logical y, py = 684-1-logical x, index py*(1216/2)+px/2, high
// nibble for odd px. Image rows go bottom-up with 2x nearest-neighbour sampling (image (ix,iy) reads logical (2ix,2iy)).
static void build_frame(void) {
    const int pw = s_fb_h, ph = s_fb_w, stride = pw / 2;
    uint8_t* body = s_bmp + MON_BMP_HEADER;
    for (int r = 0; r < MON_H; ++r) {
        const int ly = (MON_H - 1 - r) * 2;
        uint8_t* out = body + (size_t)r * MON_STRIDE;
        for (int ix = 0; ix < MON_W; ++ix) {
            const int py = ph - 1 - ix * 2, px = ly;
            const uint8_t byte = s_fb[(size_t)py * (size_t)stride + (size_t)(px >> 1)];
            const uint8_t nib = (px & 1) ? (uint8_t)(byte >> 4) : (uint8_t)(byte & 0x0F);
            out[ix] = (uint8_t)(nib * 17);
        }
    }
}

static esp_err_t screen_handler(httpd_req_t* req) {
    if (!request_authorized(req)) return deny_request(req);
    // 空闲计时放在最前面：取帧失败也算有人在看，否则一直失败十分钟会被自己的空闲自动关撤掉开关。
    // Refresh the idle timer before any early return: a failing frame is still a viewer, or the ten-minute idle
    // auto-off would clear the switch on a client that is actively polling.
    note_seen();
    if (!s_bmp || !s_fb || !s_frame_ready || !s_fb_direct || !s_bmp_lock || s_fb_w != MON_LOGICAL_W ||
        s_fb_h != MON_LOGICAL_H) {
        private_headers(req, false);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "frame not ready");
    }
    xSemaphoreTake(s_bmp_lock, portMAX_DELAY);
    build_frame();
    httpd_resp_set_type(req, "image/bmp");
    private_headers(req, false);
    const esp_err_t err = httpd_resp_send(req, (const char*)s_bmp, (size_t)MON_BMP_SIZE);
    xSemaphoreGive(s_bmp_lock);
    return err;
}

/* ---- 触摸 / Touch ---- */

static esp_err_t touch_handler(httpd_req_t* req) {
    if (!request_authorized(req)) return deny_request(req);
    char query[128] = "", value[16] = "";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) goto bad;
    int type = -1, x = -1, y = -1;
    if (httpd_query_key_value(query, "t", value, sizeof(value)) == ESP_OK) type = atoi(value);
    if (httpd_query_key_value(query, "x", value, sizeof(value)) == ESP_OK) x = atoi(value);
    if (httpd_query_key_value(query, "y", value, sizeof(value)) == ESP_OK) y = atoi(value);
    // 注入坐标是触摸芯片的原始竖屏逻辑系 684x1216，与画面分辨率无关；主循环照常再做一次横竖换算。
    // Injected coordinates are the touch chip's raw portrait logical space, 684x1216, independent of the frame
    // resolution; the main loop still applies its own rotation mapping afterwards.
    if (x < 0 || x >= MON_LOGICAL_W || y < 0 || y >= MON_LOGICAL_H || type < 0 || type > 2) goto bad;
    note_seen();
    portENTER_CRITICAL(&s_inject_mux);
    s_inject.last_ms = esp_timer_get_time() / 1000;
    if (type == 1) {
        s_inject.active = true;
        s_inject.up_pending = false;
        s_inject.x = (uint16_t)x;
        s_inject.y = (uint16_t)y;
    } else if (s_inject.active) {
        if (type == 2) {
            s_inject.x = (uint16_t)x;
            s_inject.y = (uint16_t)y;
        } else {
            s_inject.up_pending = true;
        }
    }
    portEXIT_CRITICAL(&s_inject_mux);
    private_headers(req, false);
    return httpd_resp_sendstr(req, "ok");
bad:
    private_headers(req, false);
    httpd_resp_set_status(req, "400 Bad Request");
    return httpd_resp_sendstr(req, "bad request");
}

/* ---- 起停 / Start and stop ---- */

// release_link 为假时保留常开连接（只是暂时没有地址，或调用方马上会重新要）。
// With release_link false the held link stays (the address is only missing for now, or the caller asks again at once).
static void stop_server(bool release_link) {
    if (s_http) {
        httpd_stop(s_http);
        s_http = NULL;
    }
    if (s_bmp) {
        heap_caps_free(s_bmp);
        s_bmp = NULL;
    }
    s_frame_ready = false;
    s_base[0] = 0;
    s_url[0] = 0;
    portENTER_CRITICAL(&s_inject_mux);
    s_inject.active = s_inject.up_pending = false;
    portEXIT_CRITICAL(&s_inject_mux);
    // 常开是我们自己要的才还回去；别的功能（传文件、升级）要的留给它。
    // Give the held link back only when it was ours; transfers and updates keep theirs.
    if (release_link && s_hold_ours) {
        s_hold_ours = false;
        tos_net_submit_link(0);
    }
    ESP_LOGI(TAG, "stopped");
}

static bool start_server(void) {
    if (s_http) return true;
    if (!s_bmp_lock) s_bmp_lock = xSemaphoreCreateMutex();
    if (!s_bmp_lock) {
        ESP_LOGW(TAG, "lock alloc failed");
        return false;
    }
    s_bmp = heap_caps_malloc(MON_BMP_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_bmp) {
        ESP_LOGW(TAG, "frame buffer alloc failed");
        return false;
    }
    write_bmp_header();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = TOS_MONITOR_PORT;
    cfg.max_uri_handlers = 4;
    // 浏览器对一个 host 最多开六条连接：两条时页面、图片、触摸三路会互相把在途响应挤掉（LRU 关闭），表现为
    // 半张图。四条留余量，仍远低于 LWIP_MAX_SOCKETS(10) - 3。
    // A browser opens up to six connections per host: with two, the page, the image and the touch calls evict each
    // other's in-flight responses (LRU close) as half-sent frames. Four leaves headroom and stays well under
    // LWIP_MAX_SOCKETS(10) - 3.
    cfg.max_open_sockets = 4;
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = 10;
    cfg.send_wait_timeout = 20;
    cfg.lru_purge_enable = true;
    if (httpd_start(&s_http, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "httpd start failed");
        s_http = NULL;
        heap_caps_free(s_bmp);
        s_bmp = NULL;
        return false;
    }
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = page_handler},
        {.uri = "/screen", .method = HTTP_GET, .handler = screen_handler},
        {.uri = "/touch", .method = HTTP_GET, .handler = touch_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(*routes); ++i) {
        if (httpd_register_uri_handler(s_http, &routes[i]) != ESP_OK) {
            stop_server(false);
            return false;
        }
    }
    s_frame_ready = true;
    note_seen();
    ESP_LOGI(TAG, "serving on port %d", TOS_MONITOR_PORT);
    return true;
}

/* ---- 对外 / Public ---- */

bool tos_monitor_enabled(void) { return s_enabled; }

bool tos_monitor_set_enabled(bool on) {
    if (s_enabled == on) return false;
    s_enabled = on;
    if (on) {
        make_token();
        // 打开时就要一条常开连接，否则 Wi-Fi 空闲三十秒会自己关掉，页面从此一直等。
        // Ask for a held link at once, or the 30-idle-second shutdown cuts Wi-Fi and the page waits forever.
        s_hold_ours = true;
        tos_net_submit_link(1);
        s_next_link_ms = esp_timer_get_time() / 1000 + MON_RETRY_MS;
    } else {
        clear_token();
        s_hold_ours = false;
        tos_net_submit_link(0);
    }
    s_base[0] = 0;
    s_url[0] = 0;
    s_next_check_ms = 0;   // 下一轮立刻按开关起停 / the next tick applies it at once
    note_seen();
    return true;
}

void tos_monitor_url(char* buf, size_t cap) {
    if (!cap) return;
    snprintf(buf, cap, "%s", (s_enabled && s_url[0]) ? s_url : "");
}

void tos_monitor_base_url(char* buf, size_t cap) {
    if (!cap) return;
    snprintf(buf, cap, "%s", (s_enabled && s_base[0]) ? s_base : "");
}

void tos_monitor_token(char* buf, size_t cap) {
    if (!cap) return;
    char token[sizeof(s_token)];
    portENTER_CRITICAL(&s_token_mux);
    memcpy(token, s_token, sizeof(token));
    portEXIT_CRITICAL(&s_token_mux);
    snprintf(buf, cap, "%s", (s_enabled && token[0]) ? token : "");
}

void tos_monitor_tick(const uint8_t* framebuffer, int w, int h, bool direct) {
    s_fb = framebuffer;
    s_fb_w = w;
    s_fb_h = h;
    s_fb_direct = direct;
    const int64_t now = esp_timer_get_time() / 1000;
    if (now < s_next_check_ms) return;
    s_next_check_ms = now + 1000;
    // 空闲自动关：十分钟没有任何网页请求就停服并撤销开关（用户要求“不用就关掉”）。
    // Idle auto-off: ten minutes without a web request stops serving and clears the switch.
    if (s_enabled && s_http && now - last_seen() >= MON_IDLE_MS) {
        ESP_LOGI(TAG, "idle timeout, auto disable");
        tos_monitor_set_enabled(false);
    }
    if (!s_enabled) {
        if (s_http) stop_server(true);
        return;
    }
    // 没连上就隔一会儿再要一次常开：打开时那一次可能正赶上没有保存的网络。
    // Ask for the held link again now and then while offline: the first ask may land before any network is saved.
    if (!s_http && now >= s_next_link_ms) {
        s_next_link_ms = now + MON_RETRY_MS;
        s_hold_ours = true;
        tos_net_submit_link(1);
    }
    update_urls();
    if (s_base[0]) {
        if (!s_http) start_server();
    } else if (s_http) {
        stop_server(false);
    }
}

bool tos_monitor_inject(tos_touch_t* touch) {
    if (!s_enabled) return false;
    const int64_t now = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_inject_mux);
    // 会话必须有后续请求推进：网页中途关掉时不能一直盖住本机报点，否则设备像被按住。
    // A session must be advanced by further requests; a closed page must not keep overriding the local report, which
    // is what made the device feel held down.
    if (s_inject.active && now - s_inject.last_ms > MON_SESSION_MS) s_inject.active = false;
    if (!s_inject.active) {
        portEXIT_CRITICAL(&s_inject_mux);
        return false;
    }
    const bool up = s_inject.up_pending;
    const uint16_t x = s_inject.x, y = s_inject.y;
    if (up) s_inject.active = false;
    portEXIT_CRITICAL(&s_inject_mux);
    memset(touch, 0, sizeof(*touch));
    touch->touched = !up;
    touch->count = 1;
    touch->x = x;
    touch->y = y;
    return true;
}
