#include "adb_tcp.h"
#include "esp_log.h"
#include "syslog.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#define TAG "adb_tcp"
static int s_sock = -1;

bool adb_tcp_connect(const char *ip, int port) {
    if (s_sock >= 0) adb_tcp_disconnect();

    s_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (s_sock < 0) return false;

    struct sockaddr_in dest_addr;
    dest_addr.sin_addr.s_addr = inet_addr(ip);
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(port);

    if (connect(s_sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr)) != 0) {
        int e = errno;
        ESP_LOGE(TAG, "Connect to %s:%d failed, errno=%d", ip, port, e);
        char dbg[96];
        snprintf(dbg, sizeof(dbg), "connect %s:%d errno=%d", ip, port, e);
        syslog_err("adb_tcp", dbg);
        close(s_sock);
        s_sock = -1;
        /* 【重试】手机侧 adbd 可能刚切端口尚未就绪，等 1 秒再试一次 */
        vTaskDelay(pdMS_TO_TICKS(1000));
        s_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (s_sock < 0) return false;
        if (connect(s_sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr)) != 0) {
            e = errno;
            ESP_LOGE(TAG, "Retry connect to %s:%d failed, errno=%d", ip, port, e);
            snprintf(dbg, sizeof(dbg), "retry connect %s:%d errno=%d", ip, port, e);
            syslog_err("adb_tcp", dbg);
            close(s_sock);
            s_sock = -1;
            return false;
        }
    }
    
    ESP_LOGI(TAG, "Connected to %s:%d", ip, port);
    
    // 【极速优化】禁用 Nagle 算法，减少小包延迟
    int nodelay = 1;
    setsockopt(s_sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    /* 无线链路 keepalive：手机/路由器短暂掉线时尽快发现并触发自动重连 */
    int keepalive = 1;
    setsockopt(s_sock, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
#ifdef TCP_KEEPIDLE
    int idle = 5;
    setsockopt(s_sock, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
#endif
#ifdef TCP_KEEPINTVL
    int intvl = 2;
    setsockopt(s_sock, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
#endif
#ifdef TCP_KEEPCNT
    int cnt = 3;
    setsockopt(s_sock, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#endif
    
    // 保持阻塞模式，依靠 select 进行超时控制，避免 send 截断
    return true;
}

void adb_tcp_disconnect(void) {
    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
}

bool adb_tcp_is_connected(void) {
    return s_sock >= 0;
}

int adb_tcp_send(const void *data, int len) {
    if (s_sock < 0 || len <= 0) return -1;
    // 【漏洞修复】循环发送到写完为止：send 可能短写，直接返回会截断 ADB 大包，导致协议错位、假死机
    const uint8_t *p = (const uint8_t *)data;
    int sent = 0;
    while (sent < len) {
        int r = send(s_sock, p + sent, len - sent, 0);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) { vTaskDelay(pdMS_TO_TICKS(1)); continue; }
            ESP_LOGE(TAG, "send error: errno=%d", errno);
            syslog_err("adb_tcp", "send error");
            return -1;
        }
        if (r == 0) return -1;
        sent += r;
    }
    return sent;
}

int adb_tcp_recv(void *buf, int len, int timeout_ms) {
    if (s_sock < 0) return -1;
    
    fd_set fdset;
    FD_ZERO(&fdset);
    FD_SET(s_sock, &fdset);
    struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
    
    int res = select(s_sock + 1, &fdset, NULL, NULL, &tv);
    if (res > 0) {
        return recv(s_sock, buf, len, 0);
    }
    return -1; // Timeout or error
}
