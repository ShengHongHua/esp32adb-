/* 手机端 helper APK 保活与清理：
 * - 无线 ADB 会话就绪时每 5 秒 GET http://手机IP:8888/ping，helper 30 秒收不到就停服；
 * - 退出无线调试时（main.c 调用）或之后切到有线连接时，执行 pm uninstall 真正删除 helper；
 *   （普通 APK 无权静默自删，只有 adb shell 能静默卸载）
 */
#include "phone_helper.h"
#include "adb_host.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include "esp_random.h"

static const char *TAG = "phone_helper";
static const char *PKG = "com.esp32adb.filesrv";
static char s_key[33];
static uint32_t s_last_rot;

static void new_key(void) {
    uint8_t r[16];
    esp_fill_random(r, sizeof(r));
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) { s_key[i*2] = hex[r[i] >> 4]; s_key[i*2+1] = hex[r[i] & 15]; }
    s_key[32] = 0;
    s_last_rot = (uint32_t)(esp_log_timestamp() / 1000);
    ESP_LOGI(TAG, "rotating helper key");
}

const char *phone_helper_current_key(void) { return s_key; }

static bool ping_phone(const char *ip, int port, const char *key) {
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) return false;
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
    struct sockaddr_in d = {0};
    d.sin_family = AF_INET;
    d.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &d.sin_addr) != 1) { close(s); return false; }
    int r = connect(s, (struct sockaddr *)&d, sizeof(d));
    if (r < 0 && errno != EINPROGRESS) { close(s); return false; }
    if (r < 0) {
        fd_set wf; FD_ZERO(&wf); FD_SET(s, &wf);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        r = select(s + 1, NULL, &wf, NULL, &tv);
        if (r <= 0) { close(s); return false; }
        int soerr = 0; socklen_t sl = sizeof(soerr);
        getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl);
        if (soerr != 0) { close(s); return false; }
    }
    char req[160];
    snprintf(req, sizeof(req), "GET /ping?key=%s HTTP/1.0\r\nHost: phone\r\nConnection: close\r\n\r\n", key ? key : "");
    send(s, req, strlen(req), 0);
    fd_set rf; FD_ZERO(&rf); FD_SET(s, &rf);
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    bool ok = false;
    if (select(s + 1, &rf, NULL, NULL, &tv) > 0) {
        char buf[64];
        ok = recv(s, buf, sizeof(buf), 0) > 0;
    }
    close(s);
    return ok;
}

bool phone_helper_uninstall(void) {
    if (!adb_host_is_usb_plugged() && !adb_tcp_is_ready()) return false;
    char p[128] = {0}, u[128] = {0};
    adb_host_lock();
    esp_err_t rc = adb_host_exec_cmd_capture("pm path com.esp32adb.filesrv 2>/dev/null", p, sizeof(p));
    bool ready = (rc == ESP_OK);
    if (ready && strstr(p, "package:")) {
        adb_host_exec_cmd_capture("pm uninstall com.esp32adb.filesrv", u, sizeof(u));
        ESP_LOGI(TAG, "helper uninstalled: %s", u);
    } else if (ready) {
        ESP_LOGI(TAG, "helper not installed");
    }
    adb_host_unlock();
    return ready;
}

bool phone_helper_ping_now(void) {
    if (!adb_tcp_is_ready()) return false;
    const char *ip = adb_tcp_get_current_ip();
    if (!ip || !ip[0]) return false;
    return ping_phone(ip, 8888, s_key);
}

static void helper_task(void *arg) {
    bool cleaned = false;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        uint32_t now = (uint32_t)(esp_log_timestamp() / 1000);
        if (!s_key[0] || (uint32_t)(now - s_last_rot) >= 20) new_key();
        bool tcp = adb_tcp_is_ready();
        if (tcp) {
            cleaned = false;
            const char *ip = adb_tcp_get_current_ip();
            if (ip && ip[0]) {
                bool ok = ping_phone(ip, 8888, s_key);
                ESP_LOGD(TAG, "ping %s -> %d", ip, (int)ok);
            }
        } else if (adb_host_is_usb_plugged()) {
            /* 切到有线连接时清掉残留 helper；失败（ADB 未就绪）就下次重试 */
            if (!cleaned && phone_helper_uninstall()) cleaned = true;
        } else {
            cleaned = false;
        }
    }
}

void phone_helper_start(void) {
    new_key();
    xTaskCreatePinnedToCore(helper_task, "phone_helper", 4096, NULL, 3, NULL, 0);
}
