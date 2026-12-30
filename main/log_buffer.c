#include "log_buffer.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#define LOG_BUF_SIZE        2048
#define FLUSH_INTERVAL_MS   2000

static char s_ram_buf[LOG_BUF_SIZE];
static size_t s_ram_head;
static size_t s_ram_len;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static nvs_handle_t s_nvs;
static TimerHandle_t s_timer;
static vprintf_like_t s_orig_vprintf;
static bool s_nvs_ok = false;
static volatile bool s_log_dirty = false; // 【漏洞修复】脏标记：没有新日志就不写 NVS，避免每 2 秒一次的无效 Flash 磨损

static void flush_now(void);
static void flush_timer_cb(TimerHandle_t t) { (void)t; flush_now(); }

static int log_hook(const char *fmt, va_list args)
{
    va_list args_copy;
    va_copy(args_copy, args);
    int ret = s_orig_vprintf ? s_orig_vprintf(fmt, args_copy) : vprintf(fmt, args);
    va_end(args_copy);

    char tmp[256];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, args);
    if (n <= 0) return ret;
    size_t to_write = (n < (int)sizeof(tmp)) ? (size_t)n : sizeof(tmp) - 1;

    portENTER_CRITICAL(&s_mux);
    for (size_t i = 0; i < to_write; i++) {
        s_ram_buf[s_ram_head] = tmp[i];
        s_ram_head = (s_ram_head + 1) % LOG_BUF_SIZE;
        if (s_ram_len < LOG_BUF_SIZE) s_ram_len++;
    }
    s_log_dirty = true;
    portEXIT_CRITICAL(&s_mux);
    return ret;
}

static void flush_now(void)
{
    if (!s_nvs_ok) return;
    if (!s_log_dirty) return; // 无新日志，跳过本次 NVS 写入，保护 Flash 寿命
    static char tmp[LOG_BUF_SIZE];
    size_t len;
    portENTER_CRITICAL(&s_mux);
    s_log_dirty = false;
    len = s_ram_len;
    size_t start = (s_ram_head + LOG_BUF_SIZE - s_ram_len) % LOG_BUF_SIZE;
    for (size_t i = 0; i < len; i++) tmp[i] = s_ram_buf[(start + i) % LOG_BUF_SIZE];
    portEXIT_CRITICAL(&s_mux);

    if (len > 0) {
        nvs_set_blob(s_nvs, "log", tmp, len);
        nvs_commit(s_nvs);
    }
}

void log_buffer_init(void)
{
    esp_err_t err = nvs_open("log_ns", NVS_READWRITE, &s_nvs);
    if (err == ESP_OK) s_nvs_ok = true;
    s_orig_vprintf = esp_log_set_vprintf(log_hook);
    s_timer = xTimerCreate("log_flush", pdMS_TO_TICKS(FLUSH_INTERVAL_MS), pdTRUE, NULL, flush_timer_cb);
    if (s_timer) xTimerStart(s_timer, 0);
}

void log_buffer_clear(void)
{
    portENTER_CRITICAL(&s_mux);
    s_ram_head = 0;
    s_ram_len = 0;
    portEXIT_CRITICAL(&s_mux);
    if (s_nvs_ok) {
        nvs_erase_key(s_nvs, "log");
        nvs_commit(s_nvs);
    }
}

size_t log_buffer_read(char *out, size_t max_len)
{
    flush_now();
    if (!s_nvs_ok) return 0;
    size_t len = max_len;
    if (nvs_get_blob(s_nvs, "log", out, &len) != ESP_OK) return 0;
    return len;
}
