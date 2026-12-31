#include "lan_scan.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "syslog.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "mdns.h"
#include "esp_timer.h"
#include "nvs_store.h"
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>

#define TAG "lan_scan"
#define MAX_FOUND 16

static uint32_t s_found_ips[MAX_FOUND];
static int s_found_count = 0;
static SemaphoreHandle_t s_scan_mutex = NULL;
static volatile bool s_scanning = false;
static volatile bool s_done = false;

static void add_ip(uint32_t ip) {
    if (ip == 0) return;
    uint32_t a = (ip >> 24) & 0xFF;
    /* 过滤 0.x、回环、链路本地、组播/保留/广播；254.x 曾因 IPv6 fe80:: 被误当 IPv4 混入 */
    if (a == 0 || a == 127 || a >= 224) return;
    if (a == 169 && ((ip >> 16) & 0xFF) == 254) return;
    xSemaphoreTake(s_scan_mutex, portMAX_DELAY);
    for (int i = 0; i < s_found_count; i++) {
        if (s_found_ips[i] == ip) { xSemaphoreGive(s_scan_mutex); return; }
    }
    if (s_found_count < MAX_FOUND) {
        s_found_ips[s_found_count++] = ip;
        ESP_LOGI(TAG, "--> Found ADB Device at %d.%d.%d.%d", (int)((ip>>24)&0xff), (int)((ip>>16)&0xff), (int)((ip>>8)&0xff), (int)(ip&0xff));
    }
    xSemaphoreGive(s_scan_mutex);
}

static bool test_single_ip(uint32_t ip_addr) {
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) return false;
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    struct sockaddr_in dest_addr = { .sin_addr.s_addr = htonl(ip_addr), .sin_family = AF_INET, .sin_port = htons(5555) };
    int res = connect(sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
    bool ok = false;
    if (res == 0) {
        ok = true;
    } else if (errno == EINPROGRESS) {
        fd_set fdset; FD_ZERO(&fdset); FD_SET(sock, &fdset);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 300000 }; 
        res = select(sock + 1, NULL, &fdset, NULL, &tv);
        if (res > 0) {
            int so_error; socklen_t len = sizeof(so_error);
            getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_error, &len);
            if (so_error == 0) ok = true;
        }
    }
    close(sock);
    return ok;
}

static void scan_mdns(void) {
    ESP_LOGI(TAG, "[1/2] Starting mDNS query...");
    mdns_result_t * results = NULL;
    if (mdns_query_ptr("_adb", "_tcp", 1000, 20, &results) == ESP_OK && results) {
        mdns_result_t * r = results;
        while (r) {
            /* 【IPv6 过滤】mdns_ip_addr_t 可能只带 IPv6(fe80::...)，
               直接把 u_addr.ip4 当 IPv4 用会得到 254.128.0.0 这类假地址，
               还会让 s_found_count>0 而跳过 TCP 扫描。只接受 IPv4。 */
            for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
                if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                    uint32_t ip = ntohl(a->addr.u_addr.ip4.addr);
                    /* 只收 5555 端口真实可达的 ADB 设备，避免把仅广播 mDNS 的假候选列出来 */
                    if (test_single_ip(ip)) add_ip(ip);
                    else ESP_LOGI(TAG, "mDNS candidate %u.%u.%u.%u has no 5555 listener, skip",
                                  (unsigned)((ip>>24)&0xff), (unsigned)((ip>>16)&0xff),
                                  (unsigned)((ip>>8)&0xff), (unsigned)(ip&0xff));
                }
            }
            r = r->next;
        }
        mdns_query_results_free(results);
    }
}

static void scan_tcp(void) {
    esp_netif_ip_info_t ip_info;
    /* 【修复】先试 STA 接口，拿不到就 fallback 到 AP 接口（设备可能处于 AP 模式） */
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!netif || esp_netif_get_ip_info(netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
        netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
        if (!netif || esp_netif_get_ip_info(netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
            syslog_err("lan_scan", "no valid netif for TCP scan");
            return;
        }
        ESP_LOGI(TAG, "Using AP interface for TCP scan");
    }

    uint32_t my_ip = ntohl(ip_info.ip.addr);
    uint32_t mask = ntohl(ip_info.netmask.addr);
    uint32_t network = my_ip & mask;
    uint32_t broadcast = network | ~mask;
    uint32_t total_ips = broadcast - network - 1;
    // 【容错修复】防止 B 类网络导致扫描 6 万多个 IP 卡死：超过 /24 时只扫本机所在 /24
    if (total_ips > 254) {
        uint32_t base = my_ip & 0xFFFFFF00u;
        network = base; broadcast = base | 0xFFu; total_ips = 254;
    }

    ESP_LOGI(TAG, "[2/2] Starting fast TCP sweep. Total IPs to scan: %u", (unsigned)total_ips);
    {
        char dbg[128];
        snprintf(dbg, sizeof(dbg), "sweep my_ip=%u.%u.%u.%u mask=%u.%u.%u.%u total=%u",
                 (unsigned)((my_ip>>24)&0xff), (unsigned)((my_ip>>16)&0xff),
                 (unsigned)((my_ip>>8)&0xff),  (unsigned)(my_ip&0xff),
                 (unsigned)((mask>>24)&0xff),  (unsigned)((mask>>16)&0xff),
                 (unsigned)((mask>>8)&0xff),   (unsigned)(mask&0xff),
                 (unsigned)total_ips);
        syslog_err("lan_scan", dbg);
    }
    
    #define BATCH_SIZE 8
    int socks[BATCH_SIZE];
    uint32_t ips[BATCH_SIZE];
    uint32_t scanned = 0;

    for (uint32_t start = network + 1; start < broadcast; start += BATCH_SIZE) {
        int count = 0;
        for (int i = 0; i < BATCH_SIZE && (start + i) < broadcast; i++) {
            uint32_t target = start + i;
            if (target == my_ip) continue;

            socks[count] = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
            if (socks[count] < 0) continue;
            int flags = fcntl(socks[count], F_GETFL, 0);
            fcntl(socks[count], F_SETFL, flags | O_NONBLOCK);

            struct sockaddr_in dest_addr = { .sin_addr.s_addr = htonl(target), .sin_family = AF_INET, .sin_port = htons(5555) };
            connect(socks[count], (struct sockaddr *)&dest_addr, sizeof(dest_addr));
            ips[count] = target;
            count++;
        }

        if (count == 0) break;

        fd_set fdset; FD_ZERO(&fdset);
        int max_sock = -1;
        for (int i = 0; i < count; i++) {
            FD_SET(socks[i], &fdset);
            if (socks[i] > max_sock) max_sock = socks[i];
        }

        struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 }; // 200ms 超时
        select(max_sock + 1, NULL, &fdset, NULL, &tv);

        for (int i = 0; i < count; i++) {
            if (FD_ISSET(socks[i], &fdset)) {
                int so_error; socklen_t len = sizeof(so_error);
                if (getsockopt(socks[i], SOL_SOCKET, SO_ERROR, &so_error, &len) == 0 && so_error == 0) {
                    add_ip(ips[i]);
                }
            }
            close(socks[i]);
        }
        scanned += count;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

static void scan_task(void *arg) {
    s_done = false;
    xSemaphoreTake(s_scan_mutex, portMAX_DELAY);
    s_found_count = 0;
    xSemaphoreGive(s_scan_mutex);

    /* 【恢复 v0 原始逻辑】优先直连测试上次连接过的设备 IP：
       手机 IP 一般由路由器固定分配，直连探测比全网段并发扫描更快更可靠；
       缓存 IP 失效时才走完整 mDNS + TCP 扫描。 */
    char last_ip[32] = {0};
    if (nvs_load_last_ip(last_ip, sizeof(last_ip)) == ESP_OK && strlen(last_ip) > 6) {
        ESP_LOGI(TAG, "Testing cached IP: %s ...", last_ip);
        struct in_addr addr;
        if (inet_aton(last_ip, &addr)) {
            uint32_t host_ip = ntohl(addr.s_addr);
            if (test_single_ip(host_ip)) {
                add_ip(host_ip);
                ESP_LOGI(TAG, "Cached IP is ALIVE (will still full-scan the subnet)");
            } else {
                syslog_err("lan_scan", "cached IP dead, doing full scan");
            }
        }
    }

    /* 【多设备扫描】mDNS 与 TCP 全网段扫描都要完整执行，不能因为已找到设备就停下；
       结果按 IP 去重合并，用户可在列表里选择任意一台连接。 */
    scan_mdns();
    scan_tcp();

    ESP_LOGI(TAG, "========== Scan Finished ==========");
    ESP_LOGI(TAG, "Total devices found: %d", s_found_count);
    s_done = true; s_scanning = false; vTaskDelete(NULL);
}

void lan_scan_start_async(void) {
    if (s_scanning) return;
    if (!s_scan_mutex) s_scan_mutex = xSemaphoreCreateMutex();
    s_scanning = true;
    xTaskCreatePinnedToCore(scan_task, "lan_scan", 4096, NULL, 5, NULL, 1); /* 【v64】钉Core 1 */
}
bool lan_scan_is_done(void) { return s_done; }
int  lan_scan_get_count(void) { return s_found_count; }
void lan_scan_get_ip(int index, char *ip_out, int max_len) {
    if (index < 0 || index >= s_found_count) { snprintf(ip_out, max_len, "0.0.0.0"); return; }
    uint32_t ip = s_found_ips[index];
    snprintf(ip_out, max_len, "%d.%d.%d.%d", (int)((ip>>24)&0xff), (int)((ip>>16)&0xff), (int)((ip>>8)&0xff), (int)(ip&0xff));
}
