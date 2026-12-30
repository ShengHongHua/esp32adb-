#pragma once
#include "esp_err.h"

// 供网页端判断当前处于什么状态
extern int g_app_state;

// 状态枚举映射
#define APP_STATE_CONFIG_CMD      3
#define APP_STATE_WLAN_AP_CONFIG  5
#define APP_STATE_WLAN_CONNECTED  8

esp_err_t http_server_start(void);
