#include "http_server.h"
#include "esp_http_server.h"
#include "nvs_store.h"
#include "log_buffer.h"
#include "syslog.h"
#include "wifi_ap.h"
#include "adb_host.h"
#include "adb_sync.h"
#include "adb_crypto.h"
#include "phone_helper.h"
#include "lan_scan.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fs_key.h"      /* 【v66】文件服务器密钥 */
#include "file_server.h" /* 【v66】文件服务器复活接口 */
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_system.h"
#include "web_pages.h"
#include "phone_srv.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

extern const char web_terminal_html_start[] asm("_binary_web_terminal_html_start");
extern const char web_terminal_html_end[]   asm("_binary_web_terminal_html_end");

static const char *TAG __attribute__((unused)) = "http";
extern int g_app_state;

static esp_err_t root_get_handler(httpd_req_t *req) {
    /* 【v61】PAGE_SHELL展开后8730字节+CSS注入>8192，旧buffer导致JS尾部被snprintf截断，
       所有自定义函数(wsSend/doInstallPick/interceptCmd等)全部丢失，只剩内联onclick可用 */
    static char page[16384]; static char cmd[2048];
    char ssid[64] = "未配置";
    if (g_app_state == APP_STATE_CONFIG_CMD) {
        nvs_cmd_load(cmd, sizeof(cmd));
        snprintf(page, sizeof(page), PAGE_CMD, CSS, cmd, cmd);
    } else if (g_app_state == APP_STATE_WLAN_AP_CONFIG) {
        nvs_handle_t nvs;
        if (nvs_open("wifi_cfg", NVS_READONLY, &nvs) == ESP_OK) {
            size_t l = sizeof(ssid); nvs_get_str(nvs, "ssid", ssid, &l); nvs_close(nvs);
        }
        snprintf(page, sizeof(page), PAGE_WIFI, CSS, ssid);
    } else if (g_app_state == APP_STATE_WLAN_CONNECTED) {
        size_t len = (size_t)(web_terminal_html_end - web_terminal_html_start);
        while (len > 0 && web_terminal_html_start[len - 1] == '\0') len--;
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, web_terminal_html_start, len);
        return ESP_OK;
    } else {
        snprintf(page, sizeof(page), PAGE_FALLBACK, CSS);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8"); httpd_resp_send(req, page, strlen(page)); return ESP_OK;
}

static void parse_url_encoded(char *src, char *dest, int max_len) {
    int j = 0;
    for (int i = 0; src[i] && j < max_len - 1; i++) {
        if (src[i] == '%' && src[i+1] && src[i+2]) {
            char hex[3] = {src[i+1], src[i+2], 0}; dest[j++] = (char)strtol(hex, NULL, 16); i += 2;
        } else if (src[i] == '+') dest[j++] = ' ';
        else if (src[i] == '&') break;
        else dest[j++] = src[i];
    }
    dest[j] = '\0';
}

static esp_err_t scan_get_handler(httpd_req_t *req) {
    wifi_ap_record_t *ap_info = NULL; int count = wifi_scan_networks(&ap_info);
    static char json[4096]; int off = snprintf(json, sizeof(json), "["); int added = 0;
    for (int i = 0; i < count && added < 15; i++) {
        if (strlen((char*)ap_info[i].ssid) == 0) continue;
        char safe_ssid[33] = {0}; int k = 0;
        for (int j = 0; ap_info[i].ssid[j] && k < 32; j++) {
            if (ap_info[i].ssid[j] != '"' && ap_info[i].ssid[j] != '\\') safe_ssid[k++] = ap_info[i].ssid[j];
        }
        char item[128]; snprintf(item, sizeof(item), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d}", (added>0)?",":"", safe_ssid, ap_info[i].rssi, ap_info[i].authmode);
        // 【漏洞修复】带边界的追加，防止 strcat 溢出
        if (off < 0 || off + (int)strlen(item) >= (int)sizeof(json) - 2) break;
        memcpy(json + off, item, strlen(item)); off += (int)strlen(item); added++;
    }
    snprintf(json + off, sizeof(json) - off, "]"); if (ap_info) free(ap_info);
    httpd_resp_set_type(req, "application/json"); httpd_resp_send(req, json, strlen(json)); return ESP_OK;
}

static esp_err_t save_wifi_handler(httpd_req_t *req) {
    static char buf[1024]; int r = req->content_len; if (r >= sizeof(buf)) return ESP_FAIL;
    httpd_req_recv(req, buf, r); buf[r] = '\0';
    char ssid[33] = {0}, pass[65] = {0};
    char *p = strstr(buf, "ssid="); if (p) parse_url_encoded(p+5, ssid, 32);
    p = strstr(buf, "pass="); if (p) parse_url_encoded(p+5, pass, 64);
    nvs_handle_t nvs;
    if (nvs_open("wifi_cfg", NVS_READWRITE, &nvs) == ESP_OK) { nvs_set_str(nvs, "ssid", ssid); nvs_set_str(nvs, "pass", pass); nvs_commit(nvs); nvs_close(nvs); }
    httpd_resp_set_status(req, "302 Found"); httpd_resp_set_hdr(req, "Location", "/"); httpd_resp_send(req, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(1000)); esp_restart(); return ESP_OK;
}

static esp_err_t save_cmd_handler(httpd_req_t *req) {
    static char buf[4096]; int r = req->content_len; if (r >= sizeof(buf)) return ESP_FAIL;
    httpd_req_recv(req, buf, r); buf[r] = '\0';
    char cmd[2048] = {0}; char *p = strstr(buf, "cmd="); if (p) parse_url_encoded(p+4, cmd, 2047);
    char *final_cmd = cmd; if (strncmp(final_cmd, "adb shell ", 10) == 0) final_cmd += 10;
    nvs_cmd_save(final_cmd);
    httpd_resp_set_status(req, "302 Found"); httpd_resp_set_hdr(req, "Location", "/"); httpd_resp_send(req, NULL, 0); return ESP_OK;
}

static esp_err_t exec_handler(httpd_req_t *req) {
    static char cmd[1024] = {0};
    int ret = httpd_req_recv(req, cmd, sizeof(cmd) - 1);
    // 【漏洞修复】接收失败/超时时直接拒绝，避免执行上一轮残留命令或未初始化内容
    if (ret <= 0) { httpd_resp_send(req, "ERR: recv failed", 16); return ESP_OK; }
    cmd[ret] = '\0';
    char *final_cmd = cmd; if (strncmp(final_cmd, "adb shell ", 10) == 0) final_cmd += 10;
    char out[4096] = {0};
    adb_host_lock(); /* 【v63】事务锁：防止与WS shell抢socket */
    if (strlen(final_cmd) > 0) adb_host_exec_cmd_capture(final_cmd, out, sizeof(out));
    adb_host_unlock();
    if (strlen(out) == 0) strcpy(out, "OK (无返回内容)");
    httpd_resp_set_type(req, "text/plain; charset=utf-8"); httpd_resp_send(req, out, strlen(out)); return ESP_OK;
}

static esp_err_t api_devices_handler(httpd_req_t *req) {
    lan_scan_start_async(); int timeout = 0;
    while (!lan_scan_is_done() && timeout < 50) { vTaskDelay(pdMS_TO_TICKS(100)); timeout++; }
    // 【漏洞修复】设备数量多时 strcat 会写穿 1KB 缓冲区，改为带边界的偏移写入并扩容
    static char json[2048]; int off = snprintf(json, sizeof(json), "[");
    int count = lan_scan_get_count();
    for (int i = 0; i < count; i++) {
        char ip[20]; lan_scan_get_ip(i, ip, sizeof(ip));
        if (off < 0 || off + 24 >= (int)sizeof(json)) break;
        off += snprintf(json + off, sizeof(json) - off, "%s\"%s\"", (off > 1) ? "," : "", ip);
    }
    snprintf(json + off, sizeof(json) - off, "]");
    httpd_resp_set_type(req, "application/json"); httpd_resp_send(req, json, strlen(json)); return ESP_OK;
}

static esp_err_t api_connect_handler(httpd_req_t *req) {
    static char buf[128] = {0}; int r = req->content_len; if (r >= sizeof(buf)) return ESP_FAIL;
    httpd_req_recv(req, buf, r); buf[r] = '\0';
    char ip[32] = {0}; char *p = strstr(buf, "ip="); if (p) parse_url_encoded(p+3, ip, 31);
    if (strlen(ip) > 0) {
        adb_tcp_stop(); vTaskDelay(pdMS_TO_TICKS(500));
        if (adb_tcp_start(ip, 5555) == ESP_OK) { httpd_resp_send(req, "OK", 2); return ESP_OK; }
    }
    httpd_resp_send(req, "FAIL", 4); return ESP_OK;
}

static esp_err_t api_bind_self_handler(httpd_req_t *req) {
    int fd = httpd_req_to_sockfd(req); struct sockaddr_in addr; socklen_t addr_len = sizeof(addr);
    if (getpeername(fd, (struct sockaddr *)&addr, &addr_len) != 0) { httpd_resp_send(req, "FAIL", 4); return ESP_OK; }
    char ip_str[32];
    snprintf(ip_str, sizeof(ip_str), "%d.%d.%d.%d", (int)((addr.sin_addr.s_addr)&0xff), (int)((addr.sin_addr.s_addr>>8)&0xff), (int)((addr.sin_addr.s_addr>>16)&0xff), (int)((addr.sin_addr.s_addr>>24)&0xff));
    adb_tcp_stop(); vTaskDelay(pdMS_TO_TICKS(500));
    if (adb_tcp_start(ip_str, 5555) == ESP_OK) {
        char sn[64] = {0};
        adb_host_lock(); /* 【v63】事务锁 */
        esp_err_t serr = adb_host_get_serial(sn, sizeof(sn));
        adb_host_unlock();
        if (serr == ESP_OK) {
            nvs_save_target_sn(sn);
            httpd_resp_send(req, "OK", 2); return ESP_OK;
        }
    }
    httpd_resp_send(req, "FAIL", 4); return ESP_OK;
}

static esp_err_t api_trigger_usb_bind_handler(httpd_req_t *req) {
    extern void main_trigger_usb_bind(void);
    main_trigger_usb_bind();
    httpd_resp_send(req, "OK", 2); return ESP_OK;
}


static esp_err_t api_download_handler(httpd_req_t *req) {
    char query[512] = {0};
    char path[256] = {0};
    char key[64] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "path", path, sizeof(path));
        httpd_query_key_value(query, "key", key, sizeof(key)); /* 【v66】密钥 */
    }
    if (!fs_key_validate(key)) { httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "invalid key"); return ESP_FAIL; } /* 【v66】密钥门控 */

    adb_host_lock(); /* 【v63】事务锁：sync pull全程持锁 */
    if (strlen(path) == 0 || adb_sync_pull_open(path) != ESP_OK) {
        adb_host_unlock();
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    httpd_resp_set_type(req, "application/octet-stream");
    // 从路径中提取文件名作为下载名
    const char *filename = strrchr(path, '/');
    filename = filename ? filename + 1 : path;
    char cd_header[512];
    snprintf(cd_header, sizeof(cd_header), "attachment; filename=\"%.200s\"", filename);
    httpd_resp_set_hdr(req, "Content-Disposition", cd_header);
    
    // 从 PSRAM 分配 64KB 用于极速读取
    uint8_t *buf = heap_caps_malloc(65536, MALLOC_CAP_SPIRAM);
    if (!buf) buf = malloc(65536);
    // 【漏洞修复】两次分配都失败时必须返回错误，否则后面拿空指针读写直接崩溃
    if (!buf) { adb_sync_pull_close(); adb_host_unlock(); httpd_resp_send_500(req); return ESP_FAIL; }
    
    int len;
    while ((len = adb_sync_pull_read(buf, 65536)) > 0) {
        httpd_resp_send_chunk(req, (const char *)buf, len);
    }
    if (buf) free(buf);
    adb_sync_pull_close();
    adb_host_unlock(); /* 【v63】事务锁释放 */
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t api_upload_handler(httpd_req_t *req) {
    char query[512] = {0};
    char path[256] = {0};
    char key[64] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "path", path, sizeof(path));
        httpd_query_key_value(query, "key", key, sizeof(key)); /* 【v66】密钥 */
    }
    if (!fs_key_validate(key)) { httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "invalid key"); return ESP_FAIL; } /* 【v66】密钥门控 */

    adb_host_lock(); /* 【v63】事务锁：100MB上传全程持锁，与WS shell互斥 */
    if (strlen(path) == 0 || adb_sync_push_open(path) != ESP_OK) {
        adb_host_unlock();
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    // 使用 64KB 缓冲接收浏览器发来的块
    uint8_t *buf = heap_caps_malloc(65536, MALLOC_CAP_SPIRAM);
    if (!buf) buf = malloc(65536);
    // 【漏洞修复】两次分配都失败时必须返回错误，否则后面拿空指针接收数据直接崩溃
    if (!buf) { adb_sync_push_close(); adb_host_unlock(); httpd_resp_send_500(req); return ESP_FAIL; }
    
    int remaining = req->content_len;
    while (remaining > 0) {
        int ret = httpd_req_recv(req, (char*)buf, remaining > 65536 ? 65536 : remaining);
        if (ret <= 0) { if (ret == HTTPD_SOCK_ERR_TIMEOUT) continue; break; }
        adb_sync_push_write(buf, ret);
        remaining -= ret;
    }
    if (buf) free(buf);
    
    esp_err_t err = adb_sync_push_close();
    adb_host_unlock(); /* 【v63】事务锁释放 */
    if (err == ESP_OK) httpd_resp_send(req, "OK", 2);
    else httpd_resp_send_500(req);
    return ESP_OK;
}

/* 【录屏】支持任意分钟/秒；Android screenrecord 单段上限 180 秒：
   <=180 秒直接返回 MP4；>180 秒返回分段页面，每段在点击播放时按需录制。 */
static void screenrecord_discard_cb(const uint8_t *data, size_t len, void *ctx) {
    (void)data; (void)len; (void)ctx; /* screenrecord无stdout输出，丢弃即可 */
}

static void send_screenrec_error(httpd_req_t *req, const char *title, const char *detail, const char *hint) {
    static char page[4096];
    snprintf(page, sizeof(page),
        "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<meta name='theme-color' content='#0b0b0c'><title>%s</title><style>"
        "*{box-sizing:border-box}html,body{height:100%%}"
        "body{margin:0;background:radial-gradient(900px 500px at 50%% -10%%,rgba(248,113,113,.12),transparent 60%%),#0b0b0c;color:#e5e5e5;"
        "font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,'Liberation Mono',monospace;display:flex;align-items:center;justify-content:center;padding:22px}"
        ".card{width:100%%;max-width:560px;background:rgba(17,17,18,.92);border:1px solid #232325;border-radius:20px;padding:28px 24px;box-shadow:0 24px 70px rgba(0,0,0,.45)}"
        ".icon{width:46px;height:46px;border-radius:14px;display:flex;align-items:center;justify-content:center;background:rgba(248,113,113,.1);color:#f87171;margin-bottom:16px}"
        ".icon svg{width:25px;height:25px}"
        "h1{font-size:19px;margin:0 0 10px;letter-spacing:.01em}"
        "p{font-size:13px;line-height:1.8;color:#a1a1aa;margin:0 0 10px}"
        "code{background:#0a0a0b;border:1px solid #232325;border-radius:6px;padding:1px 6px;color:#fca5a5;font-size:12px}"
        ".hint{color:#71717a;font-size:12px;border-top:1px solid #1f1f21;margin-top:18px;padding-top:14px}"
        ".actions{display:flex;gap:9px;margin-top:20px;flex-wrap:wrap}"
        "button,a{font:inherit;font-size:12px;border-radius:10px;padding:9px 13px;cursor:pointer;text-decoration:none;display:inline-flex;align-items:center;gap:6px}"
        "button{border:1px solid #2a2a2d;background:#151517;color:#d4d4d8}"
        "a{background:linear-gradient(135deg,#7dd3fc,#818cf8);color:#07111f;border:0;font-weight:700}"
        "</style></head><body><div class='card'><div class='icon'><svg viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.8' stroke-linecap='round' stroke-linejoin='round'>"
        "<path d='M12 9v4m0 4h.01'/><path d='M10.3 3.9L2.1 18a2 2 0 0 0 1.7 3h16.4a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0z'/></svg></div>"
        "<h1>%s</h1><p>%s</p><p class='hint'>%s</p><div class='actions'><button onclick='window.close()'>关闭页面</button><a href='/'>返回终端</a></div></div></body></html>",
        title, title, detail, hint);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, page);
}

static void send_screenrecord_unsupported(httpd_req_t *req) {
    send_screenrec_error(req, "录屏不可用",
        "这台手机的系统里没有 <code>screenrecord</code> 命令，通常是定制 ROM 把它移除了。",
        "可以换一台带 screenrecord 的调试设备，或在手机上安装第三方录屏 App。");
}

static esp_err_t api_screenrecord_handler(httpd_req_t *req) {
    char q[64] = {0}, sv[24] = {0};
    int sec = 5;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "sec", sv, sizeof(sv)) == ESP_OK) sec = atoi(sv);
    }
    if (sec < 1) sec = 1;
    if (sec > 86400) sec = 86400;
    char chk[128] = {0};
    adb_host_lock();
    if (adb_host_exec_cmd_capture("ls /system/bin/screenrecord", chk, sizeof(chk)) != ESP_OK
        || strstr(chk, "screenrecord") == NULL) {
        adb_host_unlock();
        send_screenrecord_unsupported(req);
        return ESP_OK;
    }
    char out[32] = {0};
    adb_host_exec_cmd_capture("rm -f /sdcard/esp32_rec*.mp4", out, sizeof(out));
    if (sec > 180) {
        adb_host_unlock();
        int n = (sec + 179) / 180;
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        char head[768];
        snprintf(head, sizeof(head),
                 "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>录屏</title>"
                 "<style>body{background:#0b0b0c;color:#e5e5e5;font-family:-apple-system,sans-serif;margin:0;padding:18px}video{width:100%%;max-height:70vh;background:#000;border-radius:12px;margin:10px 0;display:block}p{color:#8b8b8b;font-size:13px;line-height:1.6}a{color:#7dd3fc}</style></head><body>"
                 "<h2>录屏 %d 秒</h2><p>Android 单段最长 3 分钟，已分成 %d 段。点击每一段的播放键，该段会开始录制并在完成后自动播放。</p>",
                 sec, n);
        httpd_resp_send_chunk(req, head, strlen(head));
        char part[256];
        for (int i = 1; i <= n; i++) {
            snprintf(part, sizeof(part), "<video controls playsinline preload=\"none\" src=\"/api/screenrecord/part?i=%d&total=%d\"></video>\n", i, sec);
            httpd_resp_send_chunk(req, part, strlen(part));
        }
        httpd_resp_send_chunk(req, "</body></html>", 14);
        httpd_resp_send_chunk(req, NULL, 0);
        return ESP_OK;
    }
    /* <=180 秒：录完直接流式返回 */
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "screenrecord --time-limit %d /sdcard/esp32_rec.mp4", sec);
    adb_host_exec_cmd_stream_to(cmd, screenrecord_discard_cb, NULL, (sec + 45) * 1000);
    if (adb_sync_pull_open("/sdcard/esp32_rec.mp4") != ESP_OK) {
        adb_host_unlock();
        send_screenrec_error(req, "录屏失败", "录像文件没有成功生成。", "可以回到终端重新开始，或换一台有 screenrecord 的设备。");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "video/mp4");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=\"screenrecord.mp4\"");
    uint8_t buf[4096];
    int r;
    while ((r = adb_sync_pull_read(buf, sizeof(buf))) > 0) {
        httpd_resp_send_chunk(req, (const char *)buf, r);
    }
    adb_sync_pull_close();
    httpd_resp_send_chunk(req, NULL, 0);
    adb_host_exec_cmd_capture("rm -f /sdcard/esp32_rec.mp4", out, sizeof(out));
    adb_host_unlock();
    return ESP_OK;
}

/* 分段录屏：点击某一段时按需录制该 180 秒片段并即时返回 MP4 */
static esp_err_t api_screenrecord_part_handler(httpd_req_t *req) {
    char q[96] = {0}, sv[16] = {0}, tv[16] = {0};
    int idx = 0, total = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "i", sv, sizeof(sv)) == ESP_OK) idx = atoi(sv);
        if (httpd_query_key_value(q, "total", tv, sizeof(tv)) == ESP_OK) total = atoi(tv);
    }
    int n = (total + 179) / 180;
    if (total < 1 || total > 86400 || idx < 1 || idx > n) {
        send_screenrec_error(req, "录屏请求无效", "这个录屏请求的参数不正确。", "请返回终端重新设置时长后再试。");
        return ESP_OK;
    }
    int chunk = total - (idx - 1) * 180;
    if (chunk > 180) chunk = 180;
    char path[64], cmd[160], out[32] = {0};
    snprintf(path, sizeof(path), "/sdcard/esp32_rec_%d.mp4", idx);
    snprintf(cmd, sizeof(cmd), "screenrecord --time-limit %d %s", chunk, path);
    adb_host_lock();
    adb_host_exec_cmd_stream_to(cmd, screenrecord_discard_cb, NULL, (chunk + 45) * 1000);
    if (adb_sync_pull_open(path) != ESP_OK) {
        adb_host_unlock();
        send_screenrec_error(req, "录屏失败", "这一段录像没有成功写入，可能是手机存储空间不足或系统中断了录制。", "可以回到终端重新开始，或换一台有 screenrecord 的设备。");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "video/mp4");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=\"screenrecord_part.mp4\"");
    uint8_t buf[4096];
    int r;
    while ((r = adb_sync_pull_read(buf, sizeof(buf))) > 0) {
        httpd_resp_send_chunk(req, (const char *)buf, r);
    }
    adb_sync_pull_close();
    httpd_resp_send_chunk(req, NULL, 0);
    char rmcmd[96];
    snprintf(rmcmd, sizeof(rmcmd), "rm -f %s", path);
    adb_host_exec_cmd_capture(rmcmd, out, sizeof(out));
    adb_host_unlock();
    return ESP_OK;
}

/* 【批次4-手机直传】获取手机IP并探测文件服务端口，返回JSON供前端拼接直传URL */
static esp_err_t api_phone_direct_handler(httpd_req_t *req) {
    char ip[32] = {0};
    adb_host_lock(); /* 【v63】事务锁 */
    esp_err_t iperr = adb_host_get_ip(ip, sizeof(ip));
    adb_host_unlock();
    if (iperr != ESP_OK || strlen(ip) < 7) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"get phone ip failed\"}");
        return ESP_OK;
    }
    /* 探测常见文件服务端口: 8080(FTP Server), 8000(python http), 2121(Solid Explorer FTP) */
    int ports[] = {8080, 8000, 2121, 8888, 9090};
    int found_port = 0;
    for (int i = 0; i < 5; i++) {
        int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock < 0) continue;
        struct sockaddr_in dest = { .sin_family = AF_INET, .sin_port = htons(ports[i]) };
        inet_pton(AF_INET, ip, &dest.sin_addr);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(sock, (struct sockaddr*)&dest, sizeof(dest)) == 0) {
            found_port = ports[i];
            close(sock);
            break;
        }
        close(sock);
    }
    char resp[256];
    httpd_resp_set_type(req, "application/json");
    if (found_port > 0) {
        snprintf(resp, sizeof(resp), "{\"ok\":true,\"ip\":\"%s\",\"port\":%d,\"url\":\"http://%s:%d\"}", ip, found_port, ip, found_port);
    } else {
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"ip\":\"%s\",\"msg\":\"no file service found. Install an FTP/HTTP server app on phone.\"}", ip);
    }
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

static esp_err_t save_cfg_handler(httpd_req_t *req) {
    static char buf[4096]; int r = req->content_len; if (r >= sizeof(buf)) return ESP_FAIL;
    httpd_req_recv(req, buf, r); buf[r] = '\0';
    if (strstr(buf, "ap_ssid=")) {
        char ap_ssid[33] = {0}, ap_pass[65] = {0};
        char *p = strstr(buf, "ap_ssid="); if (p) parse_url_encoded(p+8, ap_ssid, 32);
        p = strstr(buf, "ap_pass="); if (p) parse_url_encoded(p+8, ap_pass, 64);
        nvs_handle_t nvs;
        if (nvs_open("wifi_cfg", NVS_READWRITE, &nvs) == ESP_OK) { nvs_set_str(nvs, "ap_ssid", ap_ssid); nvs_set_str(nvs, "ap_pass", ap_pass); nvs_commit(nvs); nvs_close(nvs); }
        httpd_resp_send(req, "OK", 2); return ESP_OK; // 纯静默保存
        
    } else if (strstr(buf, "ssid=")) {
        char ssid[33] = {0}, pass[65] = {0};
        char *p = strstr(buf, "ssid="); if (p) parse_url_encoded(p+5, ssid, 32);
        p = strstr(buf, "pass="); if (p) parse_url_encoded(p+5, pass, 64);
        // 【漏洞修复】网页菜单“5. 重启开发板”会发 ssid=__REBOOT__，若不拦截会把已保存的 WiFi 配置覆盖成无效值，导致下次开机连不上网；这里识别后直接重启，不写 NVS
        if (strcmp(ssid, "__REBOOT__") == 0) { httpd_resp_send(req, "OK", 2); vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); return ESP_OK; }
        nvs_handle_t nvs;
        if (nvs_open("wifi_cfg", NVS_READWRITE, &nvs) == ESP_OK) { nvs_set_str(nvs, "ssid", ssid); nvs_set_str(nvs, "pass", pass); nvs_commit(nvs); nvs_close(nvs); }
        httpd_resp_send(req, "OK", 2); vTaskDelay(pdMS_TO_TICKS(1000)); esp_restart(); return ESP_OK;
    } else if (strstr(buf, "cmd=")) {
        char cmd[2048] = {0}; char *p = strstr(buf, "cmd="); if (p) parse_url_encoded(p+4, cmd, 2047);
        char *final_cmd = cmd; if (strncmp(final_cmd, "adb shell ", 10) == 0) final_cmd += 10;
        nvs_cmd_save(final_cmd);
    }
    httpd_resp_send(req, "OK", 2); return ESP_OK;
}

/* 【syslog】HTTP 读取持久化错误日志；URL 带 ?clear 则先清空 */
static esp_err_t api_syslog_handler(httpd_req_t *req) {
    static char buf[4200];
    char q[16] = {0};
    if (httpd_req_get_url_query_len(req) > 0 &&
        httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        strstr(q, "clear")) {
        syslog_clear();
    }
    size_t n = syslog_read(buf, sizeof(buf));
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_send(req, buf, (ssize_t)n);
    return ESP_OK;
}

/* 【批次2-截屏】先让手机把 PNG 落盘，再用 sync pull 流式回传：
   shell: 通道走 PTY 会改写二进制换行，直接流 screencap -p 结果会损坏（白屏） */
static esp_err_t api_screenshot_handler(httpd_req_t *req) {
    char tmp[128] = {0};
    adb_host_lock(); /* 【v63】事务锁 */
    esp_err_t scrc = adb_host_exec_cmd_capture("screencap -p /data/local/tmp/esp32_shot.png", tmp, sizeof(tmp));
    ESP_LOGI(TAG, "screenshot: screencap rc=%d out='%s'", (int)scrc, tmp);
    esp_err_t perr = adb_sync_pull_open("/data/local/tmp/esp32_shot.png");
    if (perr != ESP_OK) {
        ESP_LOGW(TAG, "screenshot: pull_open failed rc=%d", (int)perr);
        adb_host_exec_cmd_capture("rm -f /data/local/tmp/esp32_shot.png", tmp, sizeof(tmp));
        adb_host_unlock();
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    uint8_t buf[4096];
    int r; size_t total = 0; int reads = 0;
    while ((r = adb_sync_pull_read(buf, sizeof(buf))) > 0) {
        if (httpd_resp_send_chunk(req, (const char *)buf, r) != ESP_OK) { ESP_LOGW(TAG, "screenshot: chunk send failed at %u", (unsigned)total); break; }
        total += (size_t)r; reads++;
    }
    ESP_LOGI(TAG, "screenshot: streamed %u bytes in %d reads", (unsigned)total, reads);
    adb_sync_pull_close();
    adb_host_exec_cmd_capture("rm -f /data/local/tmp/esp32_shot.png", tmp, sizeof(tmp));
    adb_host_unlock();
    httpd_resp_send_chunk(req, NULL, 0); /* 结束 chunked 响应 */
    return ESP_OK;
}

/* 【网页Shell】WebSocket流式ADB命令执行 */
typedef struct {
    httpd_handle_t hd;
    int fd;
    char cmd[1024];
} ws_shell_arg_t;

/* 【F8修复】字节填充：数据里每个 0x01 填成 0x01 0x01，控制标记 \001DONE\001/\001ERR\001
   由后端单独发送、不走这里。标记内不存在连续两个 0x01，前端按标记切分后再反转义，
   命令输出里自带的标记字节（cat 二进制）就只会原样显示，不会误截断命令。
   返回 malloc 缓冲，*out_len 为填充后长度。 */
static uint8_t *ws_stuff_ctrl(const uint8_t *data, size_t len, size_t *out_len) {
    size_t n1 = 0;
    for (size_t i = 0; i < len; i++) if (data[i] == 0x01) n1++;
    size_t total = len + n1;
    uint8_t *buf = malloc(total ? total : 1);
    if (!buf) { *out_len = 0; return NULL; }
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        buf[o++] = data[i];
        if (data[i] == 0x01) buf[o++] = 0x01;
    }
    *out_len = total;
    return buf;
}

static void ws_shell_send_chunk(const uint8_t *data, size_t len, void *ctx) {
    ws_shell_arg_t *arg = (ws_shell_arg_t *)ctx;
    if (!arg || !arg->hd || len == 0) return;
    size_t slen = 0;
    uint8_t *sbuf = ws_stuff_ctrl(data, len, &slen);
    if (!sbuf) return;
    httpd_ws_frame_t ws_pkt = { .type = HTTPD_WS_TYPE_TEXT, .payload = sbuf, .len = slen, .final = true };
    httpd_ws_send_frame_async(arg->hd, arg->fd, &ws_pkt);
    free(sbuf);
}

static void ws_shell_task(void *arg) {
    ws_shell_arg_t *a = (ws_shell_arg_t *)arg;
    if (!a) { vTaskDelete(NULL); return; }
    /* 去掉 adb shell 前缀 */
    char *cmd = a->cmd;
    if (strncmp(cmd, "adb shell ", 10) == 0) cmd += 10;
    /* 【syslog】本地拦截命令：读/清本板错误日志，不下发到手机 ADB */
    if (strcmp(cmd, "syslog") == 0 || strcmp(cmd, "syslog clear") == 0) {
        static char slbuf[4200];
        const char *txt;
        if (strcmp(cmd, "syslog clear") == 0) {
            syslog_clear();
            txt = "syslog cleared\r\n";
        } else {
            size_t n = syslog_read(slbuf, sizeof(slbuf));
            txt = (n > 0) ? slbuf : "(syslog empty)\r\n";
        }
        httpd_ws_frame_t sp = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)txt, .len = strlen(txt), .final = true };
        httpd_ws_send_frame_async(a->hd, a->fd, &sp);
        const char *done_s = "\001DONE\001";
        httpd_ws_frame_t dp = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)done_s, .len = 6, .final = true };
        httpd_ws_send_frame_async(a->hd, a->fd, &dp);
        free(a);
        vTaskDelete(NULL);
        return;
    }
    if (strlen(cmd) > 0) {
        adb_host_lock(); /* 【v63】事务锁：与HTTP handler互斥，杜绝消息串流 */
        esp_err_t err = adb_host_exec_cmd_stream(cmd, ws_shell_send_chunk, a);
        adb_host_unlock();
        if (err != ESP_OK) {
            const char *errmsg = "\001ERR\001";
            httpd_ws_frame_t ws_pkt = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)errmsg, .len = 5, .final = true };
            httpd_ws_send_frame_async(a->hd, a->fd, &ws_pkt);
        }
    }
    /* 发送完成标记 */
    const char *done = "\001DONE\001";
    httpd_ws_frame_t ws_pkt = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)done, .len = 6, .final = true };
    httpd_ws_send_frame_async(a->hd, a->fd, &ws_pkt);
    free(a);
    vTaskDelete(NULL);
}

static esp_err_t ws_shell_handler(httpd_req_t *req) {
    if (req->method == HTTP_GET) {
        /* WebSocket握手请求，直接返回让框架处理升级 */
        return ESP_OK;
    }
    /* 接收WebSocket帧 */
    httpd_ws_frame_t ws_pkt;
    memset(&ws_pkt, 0, sizeof(ws_pkt));
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;
    esp_err_t ret = httpd_ws_recv_frame(req, &ws_pkt, 0);
    if (ret != ESP_OK) return ret;
    if (ws_pkt.len == 0) return ESP_OK;
    uint8_t *buf = calloc(1, ws_pkt.len + 1);
    if (!buf) return ESP_ERR_NO_MEM;
    ws_pkt.payload = buf;
    ret = httpd_ws_recv_frame(req, &ws_pkt, ws_pkt.len);
    if (ret != ESP_OK) { free(buf); return ret; }
    /* 创建task执行命令并流式推送结果 */
    ws_shell_arg_t *arg = calloc(1, sizeof(ws_shell_arg_t));
    if (!arg) { free(buf); return ESP_ERR_NO_MEM; }
    arg->hd = req->handle;
    arg->fd = httpd_req_to_sockfd(req);
    size_t copy_len = ws_pkt.len < sizeof(arg->cmd) - 1 ? ws_pkt.len : sizeof(arg->cmd) - 1;
    memcpy(arg->cmd, buf, copy_len);
    arg->cmd[copy_len] = '\0';
    free(buf);
    /* 【v64】双核拆分：ws_shell钉Core 0，与Core 1的ADB底层分离 */
    xTaskCreatePinnedToCore(ws_shell_task, "ws_shell", 8192, arg, 5, NULL, 0);
    return ESP_OK;
}

/* 【v66】GET /api/fskey — 前端网页和被调试手机每30秒来此领取密钥。
   领取即刷新30秒超时计时，并复活可能被停掉的文件服务器 */
static esp_err_t api_fskey_handler(httpd_req_t *req) {
    fs_key_mark_fetched();
    file_server_restart();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    char resp[64];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"key\":\"%s\"}", fs_key_current());
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* 【手机端文件服务器】嵌入的脚本二进制 */
extern const unsigned char phone_helper_apk_start[] asm("_binary_phone_helper_apk_start");
extern const unsigned char phone_helper_apk_end[]   asm("_binary_phone_helper_apk_end");
extern const char phone_shell_daemon_sh_start[] asm("_binary_phone_shell_daemon_sh_start");
extern const char phone_shell_daemon_sh_end[]   asm("_binary_phone_shell_daemon_sh_end");
#define PHONE_HELPER_DIR "/storage/emulated/0/Android/data/com.esp32adb.filesrv/files/adb_srv"

static bool s_phone_srv_running = false;
static char s_phone_ip[64] = {0};
static int  s_phone_port = 8888;

/* 手机 helper 上报的安装进度（网页端轮询） */
static struct {
    char stage[16];
    int percent;
    long long done, total;
    int elapsed;
    bool ok;
    uint32_t age_ms;
} s_phone_prog = { .stage = "idle" };

static void prog_store(httpd_req_t *req) {
    char q[384] = {0}, v[64] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) return;
    if (httpd_query_key_value(q, "stage", v, sizeof(v)) == ESP_OK && v[0]) { strncpy(s_phone_prog.stage, v, sizeof(s_phone_prog.stage)-1); s_phone_prog.stage[sizeof(s_phone_prog.stage)-1] = 0; }
    v[0] = 0; if (httpd_query_key_value(q, "percent", v, sizeof(v)) == ESP_OK) s_phone_prog.percent = atoi(v);
    v[0] = 0; if (httpd_query_key_value(q, "done", v, sizeof(v)) == ESP_OK) s_phone_prog.done = atoll(v);
    v[0] = 0; if (httpd_query_key_value(q, "total", v, sizeof(v)) == ESP_OK) s_phone_prog.total = atoll(v);
    v[0] = 0; if (httpd_query_key_value(q, "elapsed", v, sizeof(v)) == ESP_OK) s_phone_prog.elapsed = atoi(v);
    v[0] = 0; if (httpd_query_key_value(q, "ok", v, sizeof(v)) == ESP_OK) s_phone_prog.ok = atoi(v) != 0;
    s_phone_prog.age_ms = (uint32_t)esp_log_timestamp();
    if (strcmp(s_phone_prog.stage, "idle") == 0) { s_phone_prog.percent = 0; s_phone_prog.done = 0; s_phone_prog.total = 0; s_phone_prog.elapsed = 0; s_phone_prog.ok = false; }
}

static esp_err_t api_phone_prog_post_handler(httpd_req_t *req) {
    prog_store(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

static esp_err_t api_phone_prog_get_handler(httpd_req_t *req) {
    char resp[256];
    snprintf(resp, sizeof(resp), "{\"stage\":\"%s\",\"percent\":%d,\"done\":%lld,\"total\":%lld,\"elapsed\":%d,\"ok\":%s}",
             s_phone_prog.stage, s_phone_prog.percent, s_phone_prog.done, s_phone_prog.total, s_phone_prog.elapsed, s_phone_prog.ok ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

static bool phone_port_open(const char *ip, int port) {
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return false;
    struct sockaddr_in dest = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (inet_pton(AF_INET, ip, &dest.sin_addr) != 1) { close(sock); return false; }
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    bool ok = (connect(sock, (struct sockaddr*)&dest, sizeof(dest)) == 0);
    close(sock);
    return ok;
}

static esp_err_t push_file_sync(const char *remote, const uint8_t *data, size_t len) {
    esp_err_t e = adb_sync_push_open(remote);
    if (e != ESP_OK) return e;
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off > SYNC_DATA_MAX ? SYNC_DATA_MAX : len - off;
        e = adb_sync_push_write(data + off, chunk);
        if (e != ESP_OK) break;
        off += chunk;
    }
    if (e != ESP_OK) return e;
    return adb_sync_push_close();
}

/* 把板子的 ADB 私钥/公钥推给 helper APK（APK 用它连 127.0.0.1:5555 执行 shell / pm uninstall） */
static void push_helper_secrets(void) {
    char tmp[128] = {0};
    adb_host_exec_cmd_capture("mkdir -p " PHONE_HELPER_DIR, tmp, sizeof(tmp));
    uint8_t *buf = malloc(1600);
    if (!buf) return;
    size_t kl = 1600;
    if (adb_crypto_get_private_key_der(buf, &kl) == ESP_OK) {
        esp_err_t e = push_file_sync(PHONE_HELPER_DIR "/board_adb.key", buf, kl);
        ESP_LOGI(TAG, "phone_srv start: push key len=%u rc=%d", (unsigned)kl, (int)e);
    } else ESP_LOGW(TAG, "phone_srv start: export adb private key failed");
    size_t pl = 1600;
    if (adb_crypto_get_public_key_payload(buf, &pl) == ESP_OK) {
        if (pl + 1 <= 1600) {
            buf[pl++] = 0;
            esp_err_t e = push_file_sync(PHONE_HELPER_DIR "/board_adb.pub", buf, pl);
            ESP_LOGI(TAG, "phone_srv start: push pub len=%u rc=%d", (unsigned)pl, (int)e);
        }
    } else ESP_LOGW(TAG, "phone_srv start: export adb public key failed");
    free(buf);
}

/* 启动 shell 权限守护脚本：APK 通过 .req/.res 文件队列让它执行 shell 命令，无需 APK 再走 ADB 授权 */
static void start_shell_daemon_ex(bool force) {
    size_t n = (size_t)(phone_shell_daemon_sh_end - phone_shell_daemon_sh_start);
    while (n > 0 && phone_shell_daemon_sh_start[n - 1] == '\0') n--;
    char tmp[256] = {0};
    if (!force) {
        adb_host_exec_cmd_capture("ps -ef 2>/dev/null | grep 'adb_srv/shell_daemon[.]sh' | grep -v grep", tmp, sizeof(tmp));
        if (strstr(tmp, "shell_daemon.sh")) { ESP_LOGI(TAG, "shell daemon: already running"); return; }
    }
    adb_host_exec_cmd_capture("mkdir -p /data/local/tmp/adb_srv", tmp, sizeof(tmp));
    esp_err_t e = push_file_sync("/data/local/tmp/adb_srv/shell_daemon.sh", (const uint8_t *)phone_shell_daemon_sh_start, n);
    ESP_LOGI(TAG, "shell daemon: push script len=%u rc=%d", (unsigned)n, (int)e);
    if (e != ESP_OK) return;
    adb_host_exec_cmd_capture("chmod 755 /data/local/tmp/adb_srv/shell_daemon.sh", tmp, sizeof(tmp));
    adb_host_exec_cmd_capture("pkill -f 'adb_srv/shell_daemon[.]sh' 2>/dev/null; true", tmp, sizeof(tmp));
    adb_host_exec_cmd_capture("setsid sh /data/local/tmp/adb_srv/shell_daemon.sh </dev/null >/dev/null 2>&1 &", tmp, sizeof(tmp));
    ESP_LOGI(TAG, "shell daemon: started (force=%d)", (int)force);
}

static void start_shell_daemon(void) { start_shell_daemon_ex(false); }

static bool helper_key_ok(httpd_req_t *req) {
    char q[256] = {0}, k[64] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) httpd_query_key_value(q, "key", k, sizeof(k));
    return strlen(k) > 0 && strcmp(k, phone_helper_current_key()) == 0;
}

static bool parse_media_volume(const char *out, int *vol, int *lo, int *hi) {
    const char *p = strstr(out, "volume is ");
    if (!p) return false;
    return sscanf(p, "volume is %d in range [%d..%d]", vol, lo, hi) == 3;
}

/* /api/volume: 查询/设置媒体音量（cmd media_session volume --stream 3） */
static esp_err_t api_volume_handler(httpd_req_t *req) {
    char q[64] = {0}, sv[16] = {0};
    int setv = -1;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "set", sv, sizeof(sv)) == ESP_OK) setv = atoi(sv);
    }
    int vol = 0, lo = 0, hi = 15; bool ok = false;
    char out[512] = {0}, cmd[128];
    adb_host_lock();
    if (setv >= 0) {
        adb_host_exec_cmd_capture("cmd media_session volume --stream 3 --get", out, sizeof(out));
        int cv = 0, cl = 0, ch = 15;
        if (parse_media_volume(out, &cv, &cl, &ch)) {
            if (setv < cl) setv = cl;
            if (setv > ch) setv = ch;
            snprintf(cmd, sizeof(cmd), "cmd media_session volume --stream 3 --set %d", setv);
            memset(out, 0, sizeof(out));
            adb_host_exec_cmd_capture(cmd, out, sizeof(out));
        }
    }
    memset(out, 0, sizeof(out));
    adb_host_exec_cmd_capture("cmd media_session volume --stream 3 --get", out, sizeof(out));
    ok = parse_media_volume(out, &vol, &lo, &hi);
    adb_host_unlock();
    char resp[192];
    snprintf(resp, sizeof(resp), "{\"ok\":%s,\"volume\":%d,\"min\":%d,\"max\":%d}", ok ? "true" : "false", vol, lo, hi);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, resp);
    ESP_LOGI(TAG, "volume: ok=%d set=%d vol=%d range=[%d..%d]", (int)ok, setv, vol, lo, hi);
    return ESP_OK;
}

/* /api/helper/key: 网页端拿当前轮换密钥（手机 helper 由心跳 /ping?key= 同步同一把） */
static esp_err_t api_helper_key_handler(httpd_req_t *req) {
    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"key\":\"%s\"}", phone_helper_current_key());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

#define HELPER_VERSION "adbfs-26"

static void get_phone_lan_ip(char *out, size_t n) {
    adb_host_exec_cmd_capture("ip route get 1.1.1.1 2>/dev/null | awk '{for(i=1;i<=NF;i++)if($i==\"src\")print $(i+1)}' | head -1", out, n);
    for (size_t i = 0; i < n && out[i]; i++) if (out[i] == '\n' || out[i] == '\r') { out[i] = 0; break; }
}

/* 调用方需持有 adb_host_lock。确保 helper 为当前版本、运行在 8888，并启动 shell 守护脚本。 */
static void push_session_key(void) {
    char kcmd[320], ktmp[64];
    snprintf(kcmd, sizeof(kcmd), "mkdir -p %s; echo -n '%s' > %s/session.key; chmod 644 %s/session.key",
             PHONE_HELPER_DIR, phone_helper_current_key(), PHONE_HELPER_DIR, PHONE_HELPER_DIR);
    adb_host_exec_cmd_capture(kcmd, ktmp, sizeof(ktmp));
}

static bool phone_srv_ensure_locked(bool force_daemon) {
    char ip_out[64] = {0}, tmp[256] = {0}, inst[512] = {0}, ver[64] = {0};
    push_helper_secrets();
    push_session_key();
    get_phone_lan_ip(ip_out, sizeof(ip_out));
    bool port_open = (strlen(ip_out) >= 7 && phone_port_open(ip_out, s_phone_port));
    if (port_open) {
        adb_host_exec_cmd_capture("cat " PHONE_HELPER_DIR "/helper.version 2>/dev/null", ver, sizeof(ver));
        for (size_t i = 0; i < sizeof(ver) && ver[i]; i++) if (ver[i] == '\n' || ver[i] == '\r') { ver[i] = 0; break; }
        if (strcmp(ver, HELPER_VERSION) == 0) {
            strncpy(s_phone_ip, ip_out, sizeof(s_phone_ip) - 1);
            s_phone_srv_running = true;
            start_shell_daemon_ex(force_daemon);
            push_session_key();
            ESP_LOGI(TAG, "phone_srv: helper already running version=%s ip=%s force_daemon=%d", ver, s_phone_ip, (int)force_daemon);
            return true;
        }
        ESP_LOGI(TAG, "phone_srv: helper version '%s' != '%s', updating", ver, HELPER_VERSION);
    }
    s_phone_srv_running = false;
    adb_host_exec_cmd_capture("mkdir -p /data/local/tmp/adb_srv", tmp, sizeof(tmp));
    size_t apk_len = (size_t)(phone_helper_apk_end - phone_helper_apk_start);
    esp_err_t po = adb_sync_push_open("/data/local/tmp/adb_srv/helper.apk");
    ESP_LOGI(TAG, "phone_srv: push_open rc=%d apk_len=%u", (int)po, (unsigned)apk_len);
    if (po != ESP_OK) return false;
    bool wfail = false; size_t off = 0;
    while (off < apk_len) {
        size_t chunk = apk_len - off > SYNC_DATA_MAX ? SYNC_DATA_MAX : apk_len - off;
        esp_err_t we = adb_sync_push_write(phone_helper_apk_start + off, chunk);
        if (we != ESP_OK) { ESP_LOGE(TAG, "phone_srv: push_write failed at %u rc=%d", (unsigned)off, (int)we); wfail = true; break; }
        off += chunk;
    }
    esp_err_t pc = wfail ? ESP_FAIL : adb_sync_push_close();
    ESP_LOGI(TAG, "phone_srv: push_close rc=%d wrote=%u", (int)pc, (unsigned)off);
    if (pc != ESP_OK) return false;
    esp_err_t rin = adb_host_exec_cmd_capture("pm install -r -i com.esp32adb.filesrv /data/local/tmp/adb_srv/helper.apk", inst, sizeof(inst));
    ESP_LOGI(TAG, "phone_srv: install rc=%d out='%s'", (int)rin, inst);
    esp_err_t rsta = adb_host_exec_cmd_capture("am start -n com.esp32adb.filesrv/.Starter", tmp, sizeof(tmp));
    ESP_LOGI(TAG, "phone_srv: am start rc=%d out='%s'", (int)rsta, tmp);
    if (strlen(ip_out) < 7) get_phone_lan_ip(ip_out, sizeof(ip_out));
    bool pto = false;
    for (int i = 0; i < 15 && strlen(ip_out) >= 7; i++) {
        if (phone_port_open(ip_out, s_phone_port)) { pto = true; break; }
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    if (strlen(ip_out) >= 7 && pto) {
        char vcmd[320];
        snprintf(vcmd, sizeof(vcmd), "mkdir -p " PHONE_HELPER_DIR "; echo '%s' > " PHONE_HELPER_DIR "/helper.version; chmod 644 " PHONE_HELPER_DIR "/helper.version", HELPER_VERSION);
        adb_host_exec_cmd_capture(vcmd, tmp, sizeof(tmp));
        strncpy(s_phone_ip, ip_out, sizeof(s_phone_ip) - 1);
        s_phone_srv_running = true;
        start_shell_daemon_ex(true);
        push_session_key(); /* 首次安装后也写固定 key，helper 的 hbLoop 会读取 */
        return true;
    }
    return false;
}

static esp_err_t api_phone_install_handler(httpd_req_t *req) {
    char q[160] = {0}, name[128] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing name"); return ESP_FAIL; }
    if (httpd_query_key_value(q, "name", name, sizeof(name)) != ESP_OK) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing name"); return ESP_FAIL; }
    for (char *p = name; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-')) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad name"); return ESP_FAIL;
    }
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_type(req, "application/json");
    char cmd[1024], out[2048] = {0};
    snprintf(cmd, sizeof(cmd),
             "mkdir -p /data/local/tmp/adb_srv; cp -f '%s/%s' /data/local/tmp/adb_srv/install.apk; "
             "pm install -r -i com.esp32adb.filesrv /data/local/tmp/adb_srv/install.apk 2>&1; rc=$?; "
             "rm -f /data/local/tmp/adb_srv/install.apk; if [ $rc -eq 0 ]; then rm -f '%s/%s'; fi; "
             "echo; echo __RC=$rc",
             PHONE_HELPER_DIR, name, PHONE_HELPER_DIR, name);
    adb_host_lock();
    esp_err_t rc = adb_host_exec_cmd_capture(cmd, out, sizeof(out));
    adb_host_unlock();
    bool ok = (rc == ESP_OK && strstr(out, "Success") != NULL && strstr(out, "__RC=0") != NULL);
    char resp[512];
    if (ok) snprintf(resp, sizeof(resp), "{\"ok\":true,\"msg\":\"installed\"}");
    else snprintf(resp, sizeof(resp), "{\"ok\":false,\"msg\":\"pm install failed\"}");
    ESP_LOGI(TAG, "board install %s rc=%d ok=%d out='%s'", name, (int)rc, (int)ok, out);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

static esp_err_t api_phone_proxy_upload_handler(httpd_req_t *req) {
    char q[160] = {0}, name[128] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing name"); return ESP_FAIL; }
    if (httpd_query_key_value(q, "name", name, sizeof(name)) != ESP_OK) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing name"); return ESP_FAIL; }
    for (char *p = name; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-')) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad name"); return ESP_FAIL;
    }
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_type(req, "application/json");
    char ip[64] = {0};
    if (s_phone_ip[0]) snprintf(ip, sizeof(ip), "%s", s_phone_ip);
    else { const char *p = adb_tcp_get_current_ip(); if (p) snprintf(ip, sizeof(ip), "%s", p); }
    if (!ip[0] || req->content_len <= 0) { httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"phone not ready\"}"); return ESP_OK; }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    bool ok = false;
    if (fd >= 0) {
        struct timeval tv = { .tv_sec = 20, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        struct sockaddr_in sa; memset(&sa, 0, sizeof(sa)); sa.sin_family = AF_INET; sa.sin_port = htons(8888);
        if (inet_aton(ip, &sa.sin_addr) != 0 && connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
            char hdr[384];
            int hl = snprintf(hdr, sizeof(hdr),
                "POST /upload?name=%s&k=%s HTTP/1.1\r\nHost: %s:8888\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nConnection: close\r\n\r\n",
                name, phone_helper_current_key(), ip, req->content_len);
            if (send(fd, hdr, hl, 0) == hl) {
                char buf[4096]; int remain = req->content_len;
                while (remain > 0) {
                    int want = remain > (int)sizeof(buf) ? (int)sizeof(buf) : remain;
                    int r = httpd_req_recv(req, buf, want);
                    if (r <= 0) { if (r == HTTPD_SOCK_ERR_TIMEOUT) continue; break; }
                    int off = 0;
                    while (off < r) { int w = send(fd, buf + off, r - off, 0); if (w <= 0) break; off += w; }
                    if (off < r) break;
                    remain -= r;
                }
                if (remain == 0) {
                    char rb[512] = {0}; int rn = recv(fd, rb, sizeof(rb) - 1, 0);
                    if (rn > 0) rb[rn] = 0;
                    ok = (strstr(rb, "200 OK") != NULL && strstr(rb, "\"ok\":true") != NULL);
                    ESP_LOGI(TAG, "proxy upload %s resp='%s'", name, rb);
                }
            }
        } else {
            ESP_LOGW(TAG, "proxy upload connect %s:8888 failed", ip);
        }
        close(fd);
    }
    httpd_resp_sendstr(req, ok ? "{\"ok\":true}" : "{\"ok\":false,\"msg\":\"proxy upload failed\"}");
    return ESP_OK;
}

static volatile bool s_phone_auto_busy = false;

static void phone_srv_auto_task(void *arg) {
    (void)arg;
    for (int i = 0; i < 40 && !adb_tcp_is_ready(); i++) vTaskDelay(pdMS_TO_TICKS(250));
    bool ok = false;
    if (adb_tcp_is_ready()) {
        for (int attempt = 0; attempt < 3 && !ok; attempt++) {
            adb_host_lock();
            ok = phone_srv_ensure_locked(true);
            adb_host_unlock();
            if (!ok) vTaskDelay(pdMS_TO_TICKS(1500));
        }
        if (ok) phone_helper_ping_now();
        ESP_LOGI(TAG, "phone_srv auto deploy: %s", ok ? "ok" : "failed");
    }
    s_phone_auto_busy = false;
    vTaskDelete(NULL);
}

/* 无线 ADB 一连上就调用：后台准备 helper 与 shell 守护进程，不阻塞终端。 */
void phone_srv_auto_deploy(void) {
    if (s_phone_auto_busy) return;
    s_phone_auto_busy = true;
    if (xTaskCreatePinnedToCore(phone_srv_auto_task, "phone_auto", 16384, NULL, 3, NULL, 0) != pdPASS) s_phone_auto_busy = false;
}

/* /api/phone_srv/start: 按需确保 helper 就绪（文件管理器/安装 APK 入口）；force=1 时强制重启守护进程 */
static esp_err_t api_phone_srv_start_handler(httpd_req_t *req) {
    char q[64] = {0}, fv[8] = {0};
    bool force = false; /* 默认只在 daemon 缺失时启动；helper 会自动带着 force=1 请求修复 */
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "force", fv, sizeof(fv)) == ESP_OK) force = atoi(fv) != 0;
    }
    adb_host_lock();
    bool ok = phone_srv_ensure_locked(force);
    adb_host_unlock();
    if (ok) phone_helper_ping_now();
    ESP_LOGI(TAG, "phone_srv start: ok=%d ip='%s' port_open=%d", (int)ok, ok ? s_phone_ip : "", (int)ok);
    char resp[192];
    snprintf(resp, sizeof(resp), "{\"ok\":%s,\"phone_ip\":\"%s\",\"port\":%d}",
             ok ? "true" : "false", ok ? s_phone_ip : "", s_phone_port);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* /api/phone_srv/install?name=xxx.apk: 从 App 外部目录或代理目录取包，复制到 /data/local/tmp 后 pm install */
static esp_err_t api_phone_srv_install_handler(httpd_req_t *req) {
    char query[256] = {0}, name[128] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "name", name, sizeof(name));
    }
    if (!helper_key_ok(req)) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"bad or missing key\"}");
        return ESP_OK;
    }
    if (strlen(name) == 0) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"missing name\"}");
        return ESP_OK;
    }
    for (int i = 0; name[i]; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) name[i] = '_';
    }
    char cmd[640], out[512] = {0}, tmp[160] = {0};
    /* 直传时文件在 helper App 的 Android/data 目录；代理时在 /data/local/tmp。统一复制到 /data/local/tmp 再装 */
    snprintf(cmd, sizeof(cmd), "mkdir -p /data/local/tmp/adb_srv; if [ -f %s/%s ]; then cp %s/%s /data/local/tmp/adb_srv/%s; fi",
             PHONE_HELPER_DIR, name, PHONE_HELPER_DIR, name, name);
    adb_host_lock();
    adb_host_exec_cmd_capture(cmd, tmp, sizeof(tmp));
    snprintf(cmd, sizeof(cmd), "pm install -r /data/local/tmp/adb_srv/%s", name);
    esp_err_t rc = adb_host_exec_cmd_capture(cmd, out, sizeof(out));
    ESP_LOGI(TAG, "install: name=%s rc=%d out='%s'", name, (int)rc, out);
    /* 安装完成后删除两处安装包 */
    snprintf(cmd, sizeof(cmd), "rm -f /data/local/tmp/adb_srv/%s %s/%s", name, PHONE_HELPER_DIR, name);
    adb_host_exec_cmd_capture(cmd, tmp, sizeof(tmp));
    adb_host_unlock();
    ESP_LOGI(TAG, "install: cleanup out='%s'", tmp);
    bool success = (rc == ESP_OK) && (strstr(out, "Success") != NULL);
    for (int i = 0; out[i]; i++) {
        unsigned char c = (unsigned char)out[i];
        if (c == '"' || c == '\\') out[i] = '\'';
        else if (c == '\n' || c == '\r' || c == '\t' || c < 0x20) out[i] = ' ';
    }
    char resp[640];
    if (success) snprintf(resp, sizeof(resp), "{\"ok\":true,\"result\":\"%.500s\"}", out);
    else snprintf(resp, sizeof(resp), "{\"ok\":false,\"msg\":\"install failed: %.420s\"}", out);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, resp);
    ESP_LOGI(TAG, "install: result success=%d", (int)success);
    return ESP_OK;
}

/* /api/phone_srv/screenshot: 按主人的设计——截图保存在手机端文件服务器，
   返回手机局域网 URL，网页端直接打开该 URL 下载 PNG */
static esp_err_t api_phone_srv_screenshot_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "application/json");
    bool pto = (strlen(s_phone_ip) > 0) && phone_port_open(s_phone_ip, s_phone_port);
    ESP_LOGI(TAG, "phone_srv screenshot: running=%d ip='%s' port_open=%d", (int)s_phone_srv_running, s_phone_ip, (int)pto);
    if (!s_phone_srv_running || strlen(s_phone_ip) == 0 || !pto) {
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"phone server not started\"}");
        return ESP_OK;
    }
    char resp[224];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"url\":\"http://%s:%d/screen\"}", s_phone_ip, s_phone_port);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* /api/phone_srv/upload?name=x: ESP32 代理上传兜底（浏览器→ESP32→adb sync→手机 adb_srv 目录），
   浏览器与手机不在同一局域网、直连失败时使用 */
static esp_err_t api_phone_srv_upload_handler(httpd_req_t *req) {
    char query[256] = {0}, name[128] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "name", name, sizeof(name));
    }
    httpd_resp_set_type(req, "application/json");
    if (!helper_key_ok(req)) {
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"bad or missing key\"}");
        return ESP_OK;
    }
    for (int i = 0; name[i]; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            name[i] = '_';
        }
    }
    if (strlen(name) == 0) {
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"missing name\"}");
        return ESP_OK;
    }
    char remote[192];
    snprintf(remote, sizeof(remote), "/data/local/tmp/adb_srv/%s", name);
    const int up_chunk = 32768;
    uint8_t *rbuf = heap_caps_malloc(up_chunk, MALLOC_CAP_SPIRAM);
    if (!rbuf) rbuf = malloc(up_chunk);
    if (!rbuf) {
        httpd_resp_sendstr(req, "{\"ok\":false,\"msg\":\"oom\"}");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "proxy upload: name=%s len=%d", name, (int)req->content_len);
    adb_host_lock();
    bool failed = false;
    esp_err_t upo = adb_sync_push_open(remote);
    ESP_LOGI(TAG, "proxy upload: sync push_open rc=%d", (int)upo);
    if (upo != ESP_OK) {
        failed = true;
    } else {
        int remain = (int)req->content_len;
        int total_sent = 0;
        while (!failed && remain > 0) {
            int want = remain > up_chunk ? up_chunk : remain;
            int r = httpd_req_recv(req, (char *)rbuf, want);
            if (r <= 0) { ESP_LOGW(TAG, "proxy upload: httpd_req_recv failed r=%d remain=%d sent=%d", r, remain, total_sent); failed = true; break; }
            if (adb_sync_push_write(rbuf, (size_t)r) != ESP_OK) { ESP_LOGW(TAG, "proxy upload: sync_push_write failed at sent=%d remain=%d", total_sent, remain); failed = true; break; }
            total_sent += r; remain -= r;
        }
        esp_err_t upc = adb_sync_push_close();
        ESP_LOGI(TAG, "proxy upload: done failed=%d push_close rc=%d", (int)failed, (int)upc);
        if (upc != ESP_OK) failed = true;
    }
    adb_host_unlock();
    free(rbuf);
    char resp[160];
    if (failed) {
        snprintf(resp, sizeof(resp), "{\"ok\":false,\"msg\":\"proxy upload failed\"}");
    } else {
        snprintf(resp, sizeof(resp), "{\"ok\":true,\"file\":\"%s\"}", name);
    }
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

static void long_http_task(void *arg) {
    (void)arg;
    for (int attempt = 0; attempt < 120; attempt++) {
        httpd_config_t lcfg = HTTPD_DEFAULT_CONFIG();
        lcfg.server_port = 8083; lcfg.stack_size = 8192; lcfg.core_id = 1;
        lcfg.ctrl_port = 32769;
        lcfg.lru_purge_enable = true; lcfg.max_uri_handlers = 8;
        lcfg.recv_wait_timeout = 120; lcfg.send_wait_timeout = 120;
        httpd_handle_t long_srv = NULL;
        esp_err_t lerr = httpd_start(&long_srv, &lcfg);
        if (lerr == ESP_OK) {
            httpd_uri_t l_shot = { .uri="/api/screenshot", .method=HTTP_GET, .handler=api_screenshot_handler };
            httpd_uri_t l_rec = { .uri="/api/screenrecord", .method=HTTP_GET, .handler=api_screenrecord_handler };
            httpd_uri_t l_part = { .uri="/api/screenrecord/part", .method=HTTP_GET, .handler=api_screenrecord_part_handler };
            httpd_uri_t l_psrv = { .uri="/api/phone_srv/start", .method=HTTP_GET, .handler=api_phone_srv_start_handler };
            httpd_uri_t l_inst = { .uri="/api/phone_srv/install", .method=HTTP_GET, .handler=api_phone_install_handler };
            httpd_uri_t l_up = { .uri="/api/phone_srv/upload", .method=HTTP_POST, .handler=api_phone_proxy_upload_handler };
            httpd_register_uri_handler(long_srv, &l_shot);
            httpd_register_uri_handler(long_srv, &l_rec);
            httpd_register_uri_handler(long_srv, &l_part);
            httpd_register_uri_handler(long_srv, &l_psrv);
            httpd_register_uri_handler(long_srv, &l_inst);
            httpd_register_uri_handler(long_srv, &l_up);
            ESP_LOGI("http_srv", "long httpd on :8083 (core1) attempt=%d", attempt + 1);
            vTaskDelete(NULL);
            return;
        }
        if (attempt == 0 || attempt % 10 == 0) ESP_LOGW("http_srv", "long httpd waiting network: %s (attempt %d)", esp_err_to_name(lerr), attempt + 1);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    ESP_LOGE("http_srv", "long httpd never started on :8083");
    vTaskDelete(NULL);
}

esp_err_t http_server_start(void) {
    static bool started = false; if (started) return ESP_OK; 
    httpd_handle_t server = NULL; httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true; config.stack_size = 8192; config.max_uri_handlers = 32;
    /* 【v64】双核拆分：HTTP server主任务钉Core 0，不与Core 1的ADB握手/保活抢CPU */
    config.core_id = 0;
    /* 【v62】上传100MB APK需要较长recv超时，默认5秒不够 */
    config.recv_wait_timeout = 120;
    config.send_wait_timeout = 120;
    /* 【配置页修复】httpd 建 ctrl socket 在启动早期可能报 112 (EHOSTDOWN)：
       WiFi/lwIP 栈还没完全就绪。带重试（最多3次，每次间隔1秒），
       覆盖启动早期窗口，避免配置页永远拒绝连接。 */
    esp_err_t start_err = httpd_start(&server, &config);
    for (int retry = 0; retry < 3 && start_err != ESP_OK; retry++) {
        ESP_LOGW("http_srv", "httpd_start failed (%s), retry %d/3...", esp_err_to_name(start_err), retry + 1);
        vTaskDelay(pdMS_TO_TICKS(1000));
        start_err = httpd_start(&server, &config);
    }
    if (start_err != ESP_OK) { ESP_LOGE("http_srv", "httpd_start failed after retries: %s", esp_err_to_name(start_err)); return ESP_FAIL; }
    
    httpd_uri_t u_root = { .uri="/", .method=HTTP_GET, .handler=root_get_handler };
    httpd_uri_t u_scan = { .uri="/scan", .method=HTTP_GET, .handler=scan_get_handler };
    httpd_uri_t u_s_wifi = { .uri="/save_wifi", .method=HTTP_POST, .handler=save_wifi_handler };
    httpd_uri_t u_s_cmd = { .uri="/save_cmd", .method=HTTP_POST, .handler=save_cmd_handler };
    httpd_uri_t u_exec = { .uri="/exec", .method=HTTP_POST, .handler=exec_handler };
    httpd_uri_t u_api_devices = { .uri="/api/devices", .method=HTTP_GET, .handler=api_devices_handler };
    httpd_uri_t u_api_connect = { .uri="/api/connect", .method=HTTP_POST, .handler=api_connect_handler };
    httpd_uri_t u_api_bind_self = { .uri="/api/bind_self", .method=HTTP_GET, .handler=api_bind_self_handler };
    httpd_uri_t u_api_trigger_usb = { .uri="/api/trigger_usb_bind", .method=HTTP_GET, .handler=api_trigger_usb_bind_handler };
    httpd_uri_t u_save_cfg = { .uri="/api/save_cfg", .method=HTTP_POST, .handler=save_cfg_handler };
    httpd_uri_t u_api_download = { .uri="/api/download", .method=HTTP_GET, .handler=api_download_handler };
    httpd_uri_t u_api_upload = { .uri="/api/upload", .method=HTTP_POST, .handler=api_upload_handler };
    /* 【批次2-截屏】PNG流式输出 */
    httpd_uri_t u_api_screenshot = { .uri="/api/screenshot", .method=HTTP_GET, .handler=api_screenshot_handler };
    /* 【批次4-手机直传】获取手机IP+探测文件服务端口 */
    httpd_uri_t u_api_phone_direct = { .uri="/api/phone_direct", .method=HTTP_GET, .handler=api_phone_direct_handler };
    /* 【批次5-录屏】录制5秒并流式下载 mp4 */
    httpd_uri_t u_api_screenrecord = { .uri="/api/screenrecord", .method=HTTP_GET, .handler=api_screenrecord_handler };
    httpd_uri_t u_api_screenrecord_part = { .uri="/api/screenrecord/part", .method=HTTP_GET, .handler=api_screenrecord_part_handler };
    /* 【syslog】错误日志读取接口 */
    httpd_uri_t u_api_syslog = { .uri="/api/syslog", .method=HTTP_GET, .handler=api_syslog_handler };
    /* 【v66】密钥发放：前端和手机每30秒来此领取，刷新超时计时并复活文件服务器 */
    httpd_uri_t u_api_fskey = { .uri="/api/fskey", .method=HTTP_GET, .handler=api_fskey_handler };
    httpd_uri_t u_api_helper_key = { .uri="/api/helper/key", .method=HTTP_GET, .handler=api_helper_key_handler };
    httpd_uri_t u_api_volume = { .uri="/api/volume", .method=HTTP_GET, .handler=api_volume_handler };
    /* 【网页Shell】WebSocket流式终端 */
    httpd_uri_t u_ws_shell = { .uri="/ws/shell", .method=HTTP_GET, .handler=ws_shell_handler, .is_websocket=true };
    /* 【手机端文件服务器】启动脚本+安装 */
    httpd_uri_t u_api_psrv_start = { .uri="/api/phone_srv/start", .method=HTTP_GET, .handler=api_phone_srv_start_handler };
    httpd_uri_t u_api_psrv_shot = { .uri="/api/phone_srv/screenshot", .method=HTTP_GET, .handler=api_phone_srv_screenshot_handler };
    httpd_uri_t u_api_prog_get = { .uri="/api/phone_srv/progress", .method=HTTP_GET, .handler=api_phone_prog_get_handler };
    httpd_uri_t u_api_prog_post = { .uri="/api/phone_srv/progress", .method=HTTP_POST, .handler=api_phone_prog_post_handler };

    httpd_register_uri_handler(server, &u_root); httpd_register_uri_handler(server, &u_scan);
    httpd_register_uri_handler(server, &u_ws_shell);
    httpd_register_uri_handler(server, &u_s_wifi); httpd_register_uri_handler(server, &u_s_cmd);
    httpd_register_uri_handler(server, &u_exec);
    httpd_register_uri_handler(server, &u_api_devices); httpd_register_uri_handler(server, &u_api_connect);
    httpd_register_uri_handler(server, &u_api_bind_self); httpd_register_uri_handler(server, &u_api_trigger_usb);
    httpd_register_uri_handler(server, &u_save_cfg);
    httpd_register_uri_handler(server, &u_api_download); httpd_register_uri_handler(server, &u_api_upload);
    httpd_register_uri_handler(server, &u_api_syslog);
    httpd_register_uri_handler(server, &u_api_screenshot);
    httpd_register_uri_handler(server, &u_api_phone_direct);
    httpd_register_uri_handler(server, &u_api_screenrecord);
    httpd_register_uri_handler(server, &u_api_screenrecord_part);
    httpd_register_uri_handler(server, &u_api_fskey);
    httpd_register_uri_handler(server, &u_api_helper_key);
    httpd_register_uri_handler(server, &u_api_volume); /* 【v66】密钥发放 */
    httpd_register_uri_handler(server, &u_api_psrv_start);
    httpd_register_uri_handler(server, &u_api_psrv_shot);
    httpd_register_uri_handler(server, &u_api_prog_get);
    httpd_register_uri_handler(server, &u_api_prog_post);
    xTaskCreatePinnedToCore(long_http_task, "long_http", 4096, NULL, 4, NULL, 0);
    started = true; return ESP_OK;
}
