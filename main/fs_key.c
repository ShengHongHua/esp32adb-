/* 【v66】文件服务器密钥管理实现
 * 每30秒轮换一次密钥，保留当前+上一轮（±5秒窗口）。
 * 30秒内无人领取则通知文件服务器停机清文件。 */
#include "fs_key.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "fs_key";
#define KEY_LEN 16
#define ROTATE_INTERVAL_US (30ULL * 1000000ULL) /* 30秒 = 30,000,000 微秒 */

typedef struct {
    char cur[KEY_LEN + 1];
    char prev[KEY_LEN + 1];
    int64_t last_fetch_us;   /* 上次被领取的时间戳(微秒) */
    bool active;             /* 是否有人在用 */
} key_state_t;

static key_state_t s_ks = { .active = false };

static void gen_key(char *out) {
    for (int i = 0; i < KEY_LEN; i += 4) {
        uint32_t r = esp_random();
        snprintf(out + i, 5, "%04x", (unsigned)(r & 0xFFFF));
    }
    out[KEY_LEN] = '\0';
}

void fs_key_init(void) {
    gen_key(s_ks.cur);
    memset(s_ks.prev, '0', KEY_LEN);
    s_ks.prev[KEY_LEN] = '\0';
    s_ks.last_fetch_us = esp_timer_get_time();
    s_ks.active = true;
    ESP_LOGI(TAG, "key system started, first key: %s", s_ks.cur);
}

bool fs_key_validate(const char *key) {
    if (!key || !s_ks.active) return false;
    if (strcmp(key, s_ks.cur) == 0) return true;
    if (strcmp(key, s_ks.prev) == 0) return true;
    return false;
}

const char* fs_key_current(void) {
    return s_ks.cur;
}

void fs_key_mark_fetched(void) {
    s_ks.last_fetch_us = esp_timer_get_time();
    /* 【v67】停机后再次领取密钥：立即重新激活并生成新密钥，
       消除"复活后最长30秒密钥为空、文件服务器不可用"的空窗期 */
    if (!s_ks.active || s_ks.cur[0] == '\0') {
        s_ks.active = true;
        gen_key(s_ks.cur);
    }
}

bool fs_key_server_should_run(void) {
    if (!s_ks.active) return false;
    int64_t now = esp_timer_get_time();
    int64_t elapsed = now - s_ks.last_fetch_us;
    /* 超过30秒没人领密钥，停止服务 */
    if (elapsed > ROTATE_INTERVAL_US) {
        return false;
    }
    return true;
}

void fs_key_notify_timeout(void) {
    s_ks.active = false;
    memset(s_ks.cur, 0, sizeof(s_ks.cur));
    memset(s_ks.prev, 0, sizeof(s_ks.prev));
    ESP_LOGW(TAG, "key timeout, file server should stop");
}

/* 密钥轮换任务：每30秒生成新密钥，旧密钥降为prev */
static void key_rotate_task(void *arg) {
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(30000));
        if (!s_ks.active) {
            /* 超时未领取，尝试重新激活（给下次机会） */
            s_ks.active = true;
            s_ks.last_fetch_us = esp_timer_get_time();
        }
        memcpy(s_ks.prev, s_ks.cur, KEY_LEN + 1);
        gen_key(s_ks.cur);
        ESP_LOGI(TAG, "key rotated: new=%s prev=%s", s_ks.cur, s_ks.prev);
    }
}

void fs_key_start_rotate_task(void) {
    xTaskCreatePinnedToCore(key_rotate_task, "fs_key_rot", 4096, NULL, 2, NULL, 1); /* Core 1 */
}
