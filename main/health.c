#include "health.h"
#include "adb_host.h"
#include "phone_helper.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include <string.h>
#include <stdio.h>
#include <unistd.h>

#define HEALTH_PORT 8082
static const char *TAG = "health";

static void health_task(void *arg) {
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (srv < 0) { ESP_LOGE(TAG, "socket fail"); vTaskDelete(NULL); return; }
    int one = 1; setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(HEALTH_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 4) != 0) {
        ESP_LOGE(TAG, "bind/listen %d fail", HEALTH_PORT);
        close(srv); vTaskDelete(NULL); return;
    }
    ESP_LOGI(TAG, "health server on :%d", HEALTH_PORT);
    char req[512];
    while (1) {
        fd_set rfds; FD_ZERO(&rfds); FD_SET(srv, &rfds);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        if (select(srv + 1, &rfds, NULL, NULL, &tv) <= 0) continue;
        struct sockaddr_in peer; socklen_t plen = sizeof(peer);
        int c = accept(srv, (struct sockaddr *)&peer, &plen);
        if (c < 0) continue;
        struct timeval rt = { .tv_sec = 1, .tv_usec = 0 };
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &rt, sizeof(rt));
        int n = recv(c, req, sizeof(req) - 1, 0);
        if (n > 0) {
            req[n] = 0;
            if (strstr(req, "GET /health") || strstr(req, "GET / ")) {
                char body[420];
                int adb = adb_tcp_is_ready() ? 1 : 0;
                const char *pip = adb ? adb_tcp_get_current_ip() : "";
                if (!pip) pip = "";
                char cip[20] = {0};
                inet_ntoa_r(peer.sin_addr, cip, sizeof(cip));
                snprintf(body, sizeof(body), "{\"ok\":true,\"board\":true,\"adb_ok\":%s,\"phone_ip\":\"%s\",\"client_ip\":\"%s\",\"key\":\"%s\",\"uptime\":%u}",
                         adb ? "true" : "false", pip, cip, phone_helper_current_key(), (unsigned)(esp_log_timestamp() / 1000));
                char hdr[256];
                int hl = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nAccess-Control-Allow-Origin: *\r\nCache-Control: no-store\r\nContent-Length: %d\r\nConnection: close\r\n\r\n",
                    (int)strlen(body));
                send(c, hdr, hl, 0); send(c, body, strlen(body), 0);
            } else {
                const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send(c, r, strlen(r), 0);
            }
        }
        close(c);
    }
}

void health_server_start(void) {
    /* 固定在 Web 核，健康服务只读 ADB 事件位，不拿 ADB 锁，不被主 httpd 长请求阻塞 */
    xTaskCreatePinnedToCore(health_task, "health", 4096, NULL, 5, NULL, 0);
}
