/* 【v66】ESP32 本地文件中转服务器 + 密钥门控
 * 浏览器 POST /upload?name=xxx.apk&key=xxx → 存 PSRAM
 * 手机 GET http://<ESP32_IP>:8081/file/xxx.apk?key=xxx → 拉取安装
 * GET /api/fskey → 领取当前密钥（刷新超时计时）
 * 独立 HTTP server（端口 8081），不占 ADB socket，不持事务锁
 * 30秒无人领密钥 → stop_and_purge 停服删文件不留痕迹 */
#include "file_server.h"
#include "fs_key.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "file_srv";
#define FILE_SRV_PORT 8081
#define MAX_FILES 4
#define MAX_NAME 128

typedef struct {
    char name[MAX_NAME];
    uint8_t *data;
    size_t len;
} stored_file_t;

static stored_file_t s_files[MAX_FILES];
static int s_file_count = 0;
static char s_url_buf[256];
static httpd_handle_t s_server = NULL; /* 【v66】全局句柄，支持超时停服/复活重启 */

static void get_my_ip(char *ip_out, size_t max_len) {
    ip_out[0] = '\0';
    struct netif *nif = NULL;
    for (struct netif *ni = netif_list; ni != NULL; ni = ni->next) {
        if (ni->name[0] == 's' && ni->name[1] == 't') { nif = ni; break; }
    }
    if (!nif) {
        for (struct netif *ni = netif_list; ni != NULL; ni = ni->next) {
            if (ni->name[0] == 'a' && ni->name[1] == 'p') { nif = ni; break; }
        }
    }
    if (nif && !ip4_addr_isany_val(*netif_ip4_addr(nif))) {
        snprintf(ip_out, max_len, "%s", ip4addr_ntoa(netif_ip4_addr(nif)));
    } else {
        snprintf(ip_out, max_len, "192.168.4.1");
    }
}

/* 【v66】GET /api/fskey — 前端和手机定时拉取密钥 */
static esp_err_t fskey_handler(httpd_req_t *req) {
    fs_key_mark_fetched(); /* 标记已领取，重置30秒超时 */
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    char resp[64];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"key\":\"%s\"}", fs_key_current());
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* POST /upload?name=filename&key=xxx */
static esp_err_t upload_handler(httpd_req_t *req) {
    char query[512] = {0};
    char name[MAX_NAME] = {0};
    char key[64] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "name", name, sizeof(name));
        httpd_query_key_value(query, "key", key, sizeof(key));
    }
    /* 【v66】密钥校验 */
    if (!fs_key_validate(key)) {
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "invalid or missing key");
        return ESP_FAIL;
    }
    if (strlen(name) == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ?name=");
        return ESP_FAIL;
    }

    int slot = -1;
    for (int i = 0; i < s_file_count; i++) {
        if (strcmp(s_files[i].name, name) == 0) { slot = i; break; }
    }
    if (slot == -1) {
        if (s_file_count >= MAX_FILES) {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "too many files");
            return ESP_FAIL;
        }
        slot = s_file_count++;
    } else {
        if (s_files[slot].data) { free(s_files[slot].data); s_files[slot].data = NULL; }
    }

    int content_len = req->content_len;
    if (content_len <= 0 || content_len > 8 * 1024 * 1024) {
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "file too large for ESP32 RAM");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "receiving %s (%d bytes)", name, content_len);

    uint8_t *buf = heap_caps_malloc(content_len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) buf = malloc(content_len + 1);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_FAIL;
    }

    int received = 0;
    while (received < content_len) {
        int ret = httpd_req_recv(req, (char *)(buf + received), content_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) continue;
            free(buf);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv failed");
            return ESP_FAIL;
        }
        received += ret;
    }

    strncpy(s_files[slot].name, name, MAX_NAME - 1);
    s_files[slot].data = buf;
    s_files[slot].len = received;
    ESP_LOGI(TAG, "stored %s (%d bytes) in slot %d", name, received, slot);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    char resp[256];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"name\":\"%s\",\"size\":%d}", name, received);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* GET /file/<name>?key=xxx */
static esp_err_t serve_file_handler(httpd_req_t *req) {
    const char *uri = req->uri;
    const char *fname = uri + 6; /* skip "/file/" */
    char name[MAX_NAME];
    size_t nlen = 0;
    while (fname[nlen] && fname[nlen] != '?' && nlen < MAX_NAME - 1) { name[nlen] = fname[nlen]; nlen++; }
    name[nlen] = '\0';
    if (nlen == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing filename");
        return ESP_FAIL;
    }
    /* 【v66】密钥校验 */
    char query[512] = {0};
    char key[64] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "key", key, sizeof(key));
    }
    if (!fs_key_validate(key)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "invalid or missing key");
        return ESP_FAIL;
    }

    for (int i = 0; i < s_file_count; i++) {
        if (strcmp(s_files[i].name, name) == 0 && s_files[i].data) {
            httpd_resp_set_type(req, "application/octet-stream");
            httpd_resp_set_hdr(req, "Content-Disposition", "attachment");
            httpd_resp_send(req, (const char *)s_files[i].data, s_files[i].len);
            return ESP_OK;
        }
    }
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "file not found");
    return ESP_FAIL;
}

esp_err_t file_server_start(void) {
    if (s_server) return ESP_OK;

    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = FILE_SRV_PORT;
    config.ctrl_port = 32769; /* 不能和 80 端口 httpd 的默认 ctrl_port=32768 冲突 */
    config.core_id = 0;
    config.recv_wait_timeout = 300;
    config.send_wait_timeout = 300;
    config.stack_size = 8192;
    config.max_uri_handlers = 6;
    config.lru_purge_enable = true;

    /* 【8081修复】WiFi/lwIP 栈未就绪时建 ctrl socket 报 112 (EHOSTDOWN)，
       带重试覆盖启动早期窗口，避免文件服务器永远起不来。 */
    esp_err_t fs_err = httpd_start(&server, &config);
    for (int retry = 0; retry < 3 && fs_err != ESP_OK; retry++) {
        ESP_LOGW(TAG, "httpd_start failed (%s), retry %d/3...", esp_err_to_name(fs_err), retry + 1);
        vTaskDelay(pdMS_TO_TICKS(1000));
        fs_err = httpd_start(&server, &config);
    }
    if (fs_err != ESP_OK) {
        ESP_LOGE(TAG, "failed to start file server on port %d after retries", FILE_SRV_PORT);
        return ESP_FAIL;
    }

    httpd_uri_t u_fskey = { .uri = "/api/fskey", .method = HTTP_GET, .handler = fskey_handler };
    httpd_uri_t u_upload = { .uri = "/upload", .method = HTTP_POST, .handler = upload_handler };
    httpd_uri_t u_file = { .uri = "/file/*", .method = HTTP_GET, .handler = serve_file_handler };
    httpd_register_uri_handler(server, &u_fskey);
    httpd_register_uri_handler(server, &u_upload);
    httpd_register_uri_handler(server, &u_file);

    s_server = server;
    ESP_LOGI(TAG, "file server started on port %d (Core 0)", FILE_SRV_PORT);
    return ESP_OK;
}

/* 【v66】停止文件服务器并删除全部中转文件，进程停了不留任何痕迹 */
void file_server_stop_and_purge(void) {
    for (int i = 0; i < s_file_count; i++) {
        if (s_files[i].data) { free(s_files[i].data); s_files[i].data = NULL; }
        s_files[i].name[0] = '\0';
        s_files[i].len = 0;
    }
    s_file_count = 0;
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
        ESP_LOGW(TAG, "file server stopped, all relay files purged");
    }
}

/* 【v66】密钥再次被领取后复活文件服务器 */
esp_err_t file_server_restart(void) {
    if (s_server) return ESP_OK;
    return file_server_start();
}

const char* file_server_get_url(const char *filename) {
    char ip[32];
    get_my_ip(ip, sizeof(ip));
    /* 【v66】URL自带当前密钥，手机拿到即可下载 */
    snprintf(s_url_buf, sizeof(s_url_buf), "http://%s:%d/file/%s?key=%s", ip, FILE_SRV_PORT, filename, fs_key_current());
    return s_url_buf;
}

bool file_server_has_file(const char *filename) {
    for (int i = 0; i < s_file_count; i++) {
        if (strcmp(s_files[i].name, filename) == 0 && s_files[i].data) return true;
    }
    return false;
}

void file_server_delete_file(const char *filename) {
    for (int i = 0; i < s_file_count; i++) {
        if (strcmp(s_files[i].name, filename) == 0) {
            if (s_files[i].data) { free(s_files[i].data); s_files[i].data = NULL; }
            s_files[i].name[0] = '\0';
            s_files[i].len = 0;
            break;
        }
    }
}
