/* 【系统错误日志】持久化到独立 log 分区（0x1F0000，64KB），纯文本，掉电不丢。
   刷写模式下可直接读取：esptool.py read_flash 0x1F0000 0x10000 log.bin
   只记关键失败/报错，RAM 缓冲上限 4KB，低频擦写。 */
#include "syslog.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include <string.h>
#include <stdio.h>

#define SYSLOG_MAX 4096
#define LOG_PART_SIZE 0x10000

static char ring[SYSLOG_MAX + 1];
static size_t ring_len = 0;
static bool inited = false;

static const esp_partition_t *log_part(void) {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "log");
}

void syslog_init(void) {
    if (inited) return;
    inited = true;
    const esp_partition_t *p = log_part();
    if (!p) return;
    char tmp[SYSLOG_MAX + 1];
    if (esp_partition_read(p, 0, tmp, SYSLOG_MAX) != ESP_OK) return;
    tmp[SYSLOG_MAX] = '\0';
    ring_len = strlen(tmp);
    memcpy(ring, tmp, ring_len);
    ring[ring_len] = '\0';
}

static void syslog_flush(void) {
    const esp_partition_t *p = log_part();
    if (!p) return;
    esp_partition_erase_range(p, 0, 0x1000);
    esp_partition_write(p, 0, ring, ring_len + 1);
}

void syslog_err(const char *module, const char *msg) {
    if (!inited) syslog_init();
    uint32_t sec = (uint32_t)(esp_timer_get_time() / 1000000LL);
    char line[160];
    int n = snprintf(line, sizeof(line), "[%lu][%s] %s\n",
                     (unsigned long)sec, module ? module : "?", msg ? msg : "");
    if (n <= 0 || n >= (int)sizeof(line)) return;
    size_t len = (size_t)n;
    while (ring_len + len >= SYSLOG_MAX && ring_len > 0) {
        char *nl = memchr(ring, '\n', ring_len);
        if (!nl) { ring_len = 0; break; }
        size_t skip = (size_t)(nl - ring) + 1;
        memmove(ring, ring + skip, ring_len - skip);
        ring_len -= skip;
    }
    if (len >= SYSLOG_MAX) return;
    memcpy(ring + ring_len, line, len);
    ring_len += len;
    ring[ring_len] = '\0';
    syslog_flush();
}

size_t syslog_read(char *out, size_t max_len) {
    if (!inited) syslog_init();
    if (max_len == 0) return 0;
    size_t copy = ring_len < max_len - 1 ? ring_len : max_len - 1;
    memcpy(out, ring, copy);
    out[copy] = '\0';
    return copy;
}

void syslog_clear(void) {
    ring_len = 0;
    ring[0] = '\0';
    syslog_flush();
}
