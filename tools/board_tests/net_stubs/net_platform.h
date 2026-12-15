// SPDX-License-Identifier: Apache-2.0
// Minimal ESP-IDF boundary for compiling the entire production network service.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#undef xSemaphoreTake
#undef xSemaphoreGive
static inline int net_sem_take(SemaphoreHandle_t s, uint32_t wait) { return 1; }
static inline int net_sem_give(SemaphoreHandle_t s) { return 1; }
#define xSemaphoreTake(s, wait) net_sem_take(s, wait)
#define xSemaphoreGive(s) net_sem_give(s)

typedef void* QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned count, unsigned size);
BaseType_t xQueueSend(QueueHandle_t queue, const void* item, TickType_t wait);
BaseType_t xQueueReceive(QueueHandle_t queue, void* item, TickType_t wait);
void vQueueDelete(QueueHandle_t queue);
typedef void* EventGroupHandle_t;
typedef uint32_t EventBits_t;
#define BIT0 1
#define BIT1 2
static inline EventGroupHandle_t xEventGroupCreate(void) { return (void*)1; }
static inline void vEventGroupDelete(EventGroupHandle_t group) {}
static inline EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits) { return bits; }
static inline EventBits_t xEventGroupClearBits(EventGroupHandle_t group, EventBits_t bits) { return 0; }
EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits, int clear, int all, TickType_t wait);
static inline TaskHandle_t xTaskGetHandle(const char* name) { return NULL; }
static inline unsigned uxTaskGetStackHighWaterMark(TaskHandle_t task) { return 0; }

typedef const char* esp_event_base_t;
#define WIFI_EVENT ((esp_event_base_t)1)
#define IP_EVENT ((esp_event_base_t)2)
#define WIFI_EVENT_STA_DISCONNECTED 1
#define IP_EVENT_STA_GOT_IP 2
static inline esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
static inline esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int id,
    void (*callback)(void*, esp_event_base_t, int32_t, void*), void* ctx, void* instance) { return ESP_OK; }

typedef int esp_netif_t;
typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip, netmask, gw; } esp_netif_ip_info_t;
typedef struct { struct { int type; union { esp_ip4_addr_t ip4; } u_addr; } ip; } esp_netif_dns_info_t;
#define ESP_IPADDR_TYPE_V4 0
#define ESP_NETIF_DNS_MAIN 0
#define ESP_NETIF_DNS_BACKUP 1
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) 192u,168u,1u,7u
static inline esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_netif_t* esp_netif_create_default_wifi_sta(void);
static inline esp_netif_t* esp_netif_create_default_wifi_ap(void) { return (esp_netif_t*)2; }
static inline esp_netif_t* esp_netif_get_handle_from_ifkey(const char* key) { return (esp_netif_t*)1; }
esp_err_t esp_netif_get_ip_info(esp_netif_t* iface, esp_netif_ip_info_t* info);
esp_err_t esp_netif_str_to_ip4(const char* text, esp_ip4_addr_t* ip);
uint32_t esp_ip4addr_aton(const char* text);
static inline esp_err_t esp_netif_set_dns_info(esp_netif_t* iface, int kind, const esp_netif_dns_info_t* info) { return ESP_OK; }

typedef struct { int unused; } wifi_init_config_t;
#define WIFI_INIT_CONFIG_DEFAULT() ((wifi_init_config_t){0})
typedef struct { bool show_hidden; } wifi_scan_config_t;
typedef struct { uint8_t ssid[33]; int rssi, authmode; } wifi_ap_record_t;
typedef struct {
    struct { uint8_t ssid[32], password[64]; struct { int authmode; } threshold;
        struct { bool capable; } pmf_cfg; int sae_pwe_h2e; } sta;
    struct { uint8_t ssid[32], password[64], ssid_len; int authmode, max_connection, channel; } ap;
} wifi_config_t;
#define WIFI_AUTH_OPEN 0
#define WIFI_AUTH_WPA2_PSK 1
#define WPA3_SAE_PWE_BOTH 0
#define WIFI_IF_STA 0
#define WIFI_IF_AP 1
#define WIFI_MODE_STA 0
#define WIFI_MODE_AP 1
#define WIFI_STORAGE_RAM 0
#define WIFI_PS_NONE 0
static inline esp_err_t esp_wifi_init(const wifi_init_config_t* config) { return ESP_OK; }
static inline esp_err_t esp_wifi_set_storage(int storage) { return ESP_OK; }
static inline esp_err_t esp_wifi_set_country_code(const char* country, bool ie) { return ESP_OK; }
static inline esp_err_t esp_wifi_set_mode(int mode) { return ESP_OK; }
static inline esp_err_t esp_wifi_start(void) { return ESP_OK; }
static inline esp_err_t esp_wifi_stop(void) { return ESP_OK; }
static inline esp_err_t esp_wifi_disconnect(void) { return ESP_OK; }
static inline esp_err_t esp_wifi_connect(void) { return ESP_OK; }
static inline esp_err_t esp_wifi_set_config(int iface, const wifi_config_t* config) { return ESP_OK; }
static inline esp_err_t esp_wifi_set_ps(int mode) { return ESP_OK; }
static inline esp_err_t esp_wifi_get_mac(int iface, uint8_t* mac) { memset(mac, 0, 6); return ESP_OK; }
static inline esp_err_t esp_wifi_scan_start(const wifi_scan_config_t* config, bool blocking) { return ESP_OK; }
static inline esp_err_t esp_wifi_scan_get_ap_num(uint16_t* count) { *count=0; return ESP_OK; }
static inline esp_err_t esp_wifi_scan_get_ap_records(uint16_t* count, wifi_ap_record_t* records) { *count=0; return ESP_OK; }
static inline esp_err_t esp_wifi_clear_ap_list(void) { return ESP_OK; }
// 连上之后读信号强度：桩里给一个固定的中等信号，测试只看“有数”不看具体值。/ Signal strength once joined: the stub
// returns a fixed mid-range value; the tests only need a number, not a particular one.
static inline esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* ap) {
    if (!ap) return ESP_ERR_INVALID_ARG;
    memset(ap, 0, sizeof(*ap));
    ap->rssi = -60;
    return ESP_OK;
}

typedef unsigned nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
static inline esp_err_t nvs_flash_init(void) { return ESP_OK; }
static inline esp_err_t nvs_open(const char* ns, int mode, nvs_handle_t* handle) { *handle=1; return ESP_OK; }
static inline esp_err_t nvs_get_str(nvs_handle_t handle, const char* key, char* value, size_t* size) { return ESP_ERR_NOT_FOUND; }
static inline esp_err_t nvs_set_str(nvs_handle_t handle, const char* key, const char* value) { return ESP_OK; }
static inline esp_err_t nvs_erase_key(nvs_handle_t handle, const char* key) { return ESP_OK; }
static inline esp_err_t nvs_commit(nvs_handle_t handle) { return ESP_OK; }
static inline void nvs_close(nvs_handle_t handle) {}
static inline bool esp_ptr_internal(const void* ptr) { return true; }
#define esp_crt_bundle_attach ((void*)1)
#define ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME 0x801
#define ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED 0x802
#define ESP_ERR_MBEDTLS_X509_CRT_PARSE_FAILED 0x803
#define ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT 0x804

typedef enum { HTTP_METHOD_GET, HTTP_METHOD_POST } esp_http_client_method_t;
typedef struct net_http* esp_http_client_handle_t;
typedef struct {
    const char* url;
    esp_http_client_method_t method;
    int timeout_ms;
    void* crt_bundle_attach;
    const char* cert_pem;
    bool skip_cert_common_name_check;
    int buffer_size, buffer_size_tx;
    const char* user_agent;
    bool disable_auto_redirect, save_client_session;
} esp_http_client_config_t;
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* config);
esp_err_t esp_http_client_set_url(esp_http_client_handle_t client, const char* url);
esp_err_t esp_http_client_set_method(esp_http_client_handle_t client, esp_http_client_method_t method);
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char* name, const char* value);
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t client, const char* name);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int body_len);
esp_err_t esp_http_client_get_and_clear_last_tls_error(esp_http_client_handle_t client, int* code, int* flags);
int esp_http_client_write(esp_http_client_handle_t client, const char* body, int len);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client);
int esp_http_client_get_status_code(esp_http_client_handle_t client);
esp_err_t esp_http_client_get_header(esp_http_client_handle_t client, const char* name, char** value);
int64_t esp_http_client_get_content_length(esp_http_client_handle_t client);
int esp_http_client_read(esp_http_client_handle_t client, char* out, int cap);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client);
bool esp_http_client_is_persistent_connection(esp_http_client_handle_t client);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);
