#pragma once
#include <stddef.h>
#define LOG_BUF_SIZE_MAX 2048
void   log_buffer_init(void);
void   log_buffer_clear(void);
size_t log_buffer_read(char *out, size_t max_len);
