#pragma once
#include <stddef.h>

/* 【系统错误日志】持久化到独立 log 分区（0x1F000，64KB），掉电不丢。
   刷写模式下可用 esptool read_flash 0x1F0000 0x100 直接读出明文。
   只记关键失败/报错，上限 4KB。 */
void syslog_init(void);
void syslog_err(const char *module, const char *msg);
size_t syslog_read(char *out, size_t max_len);
void syslog_clear(void);
