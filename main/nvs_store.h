#pragma once
#include "esp_err.h"
#include <stddef.h>

esp_err_t nvs_cmd_init(void);
esp_err_t nvs_cmd_save(const char *cmd);
esp_err_t nvs_cmd_load(char *out, size_t out_len);
esp_err_t nvs_mode_save(const char *mode);
esp_err_t nvs_mode_load(char *out, size_t out_len);

// 新增：保存和读取上一次的 IP
esp_err_t nvs_save_last_ip(const char *ip);
esp_err_t nvs_load_last_ip(char *out, size_t out_len);

esp_err_t nvs_save_target_sn(const char *sn);
esp_err_t nvs_load_target_sn(char *out, size_t out_len);
