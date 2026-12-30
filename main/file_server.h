#pragma once
#include "esp_err.h"

/* 【v66】ESP32 本地文件服务器 + 密钥门控 */
esp_err_t file_server_start(void);
const char* file_server_get_url(const char *filename);
bool file_server_has_file(const char *filename);
void file_server_delete_file(const char *filename);
void file_server_stop_and_purge(void);   /* 停服+删全部文件，不留痕迹 */
esp_err_t file_server_restart(void);     /* 密钥重新领取后复活 */
