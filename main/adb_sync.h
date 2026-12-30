#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>

#define SYNC_DATA_MAX 65536

esp_err_t adb_sync_pull_open(const char *remote_path);
int adb_sync_pull_read(uint8_t *buf, size_t max_len);
void adb_sync_pull_close(void);

esp_err_t adb_sync_push_open(const char *remote_path);
esp_err_t adb_sync_push_write(const uint8_t *data, size_t len);
esp_err_t adb_sync_push_close(void);
