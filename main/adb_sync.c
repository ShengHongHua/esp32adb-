#include "adb_sync.h"
#include "adb_host.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <string.h>

static const char *TAG = "adb_sync";
static bool s_pull_active = false;
static bool s_push_active = false;
static uint32_t s_pull_remaining = 0;

// 极速优化：使用 PSRAM 分配 64KB 缓冲区
static uint8_t *s_sync_buf = NULL;

static void ensure_buf() {
    if (!s_sync_buf) {
        s_sync_buf = heap_caps_malloc(SYNC_DATA_MAX, MALLOC_CAP_SPIRAM);
        if (!s_sync_buf) {
            ESP_LOGW(TAG, "PSRAM 分配失败，回退到内部 RAM");
            s_sync_buf = malloc(SYNC_DATA_MAX);
        }
    }
}

/* 【批次3】通过 ADB sync 通道发送请求（替代裸 adb_tcp_send） */
static esp_err_t sync_send_req(const char *id, uint32_t length, const char *path) {
    uint8_t req[8];
    memcpy(req, id, 4);
    memcpy(req + 4, &length, 4);
    if (adb_host_sync_write(req, 8) != ESP_OK) return ESP_FAIL;
    if (path && length > 0) {
        if (adb_host_sync_write((const uint8_t*)path, length) != ESP_OK) return ESP_FAIL;
    }
    return ESP_OK;
}

/* 【批次3】通过 ADB sync 通道接收响应（替代裸 adb_tcp_recv） */
static esp_err_t sync_recv_resp(char *id, uint32_t *length) {
    uint8_t resp[8];
    int r = adb_host_sync_read(resp, 8, 10000);
    if (r != 8) return ESP_FAIL;
    memcpy(id, resp, 4);
    memcpy(length, resp + 4, 4);
    return ESP_OK;
}

esp_err_t adb_sync_pull_open(const char *remote_path) {
    ensure_buf();
    /* 【批次3】先通过 A_OPEN "sync:" 建立 ADB sync 子流 */
    if (adb_host_sync_open() != ESP_OK) {
        ESP_LOGE(TAG, "sync open failed");
        return ESP_FAIL;
    }
    size_t len = strlen(remote_path);
    if (sync_send_req("RECV", len, remote_path) != ESP_OK) return ESP_FAIL;
    
    char id[4]; uint32_t length;
    if (sync_recv_resp(id, &length) != ESP_OK) return ESP_FAIL;
    if (memcmp(id, "FAIL", 4) == 0) return ESP_FAIL;
    if (memcmp(id, "DATA", 4) == 0) {
        s_pull_active = true;
        s_pull_remaining = length;
        return ESP_OK;
    }
    return ESP_FAIL;
}

int adb_sync_pull_read(uint8_t *buf, size_t max_len) {
    if (!s_pull_active) return -1;
    
    // 如果当前包的数据读完了，读下一个包的包头
    while (s_pull_remaining == 0) {
        char id[4]; uint32_t length;
        if (sync_recv_resp(id, &length) != ESP_OK) return -1;
        if (memcmp(id, "DONE", 4) == 0) { s_pull_active = false; return 0; }
        if (memcmp(id, "DATA", 4) == 0) { s_pull_remaining = length; }
    }
    
    size_t to_read = (s_pull_remaining < max_len) ? s_pull_remaining : max_len;
    int r = adb_host_sync_read(buf, to_read, 10000);
    if (r > 0) { s_pull_remaining -= r; }
    return r;
}

void adb_sync_pull_close(void) {
    s_pull_active = false;
    adb_host_sync_close();
}

esp_err_t adb_sync_push_open(const char *remote_path) {
    ensure_buf();
    /* 【批次3】先通过 A_OPEN "sync:" 建立 ADB sync 子流 */
    if (adb_host_sync_open() != ESP_OK) {
        ESP_LOGE(TAG, "sync open failed");
        return ESP_FAIL;
    }
    char path_with_mode[512];
    snprintf(path_with_mode, sizeof(path_with_mode), "%s,33188", remote_path);
    size_t len = strlen(path_with_mode);
    if (sync_send_req("SEND", len, path_with_mode) != ESP_OK) return ESP_FAIL;
    s_push_active = true;
    return ESP_OK;
}

esp_err_t adb_sync_push_write(const uint8_t *data, size_t len) {
    if (!s_push_active) return ESP_FAIL;
    
    size_t offset = 0;
    while (offset < len) {
        // 每次发包上限 64KB，这是 adbd 的最大限制
        size_t chunk = (len - offset > SYNC_DATA_MAX) ? SYNC_DATA_MAX : (len - offset);
        uint8_t req[8];
        memcpy(req, "DATA", 4);
        memcpy(req + 4, &chunk, 4);
        
        if (adb_host_sync_write(req, 8) != ESP_OK) return ESP_FAIL;
        if (adb_host_sync_write(data + offset, chunk) != ESP_OK) return ESP_FAIL;
        
        offset += chunk;
    }
    return ESP_OK;
}

esp_err_t adb_sync_push_close(void) {
    if (!s_push_active) return ESP_FAIL;
    sync_send_req("DONE", 0, NULL);
    char id[4]; uint32_t length;
    if (sync_recv_resp(id, &length) != ESP_OK) return ESP_FAIL;
    s_push_active = false;
    adb_host_sync_close();
    return (memcmp(id, "OKAY", 4) == 0) ? ESP_OK : ESP_FAIL;
}
