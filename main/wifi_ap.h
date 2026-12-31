#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include "esp_wifi_types.h"

esp_err_t wifi_init_netif(void);
bool wifi_sta_connect(void);
esp_err_t wifi_ap_start(void);
void wifi_ap_stop(void);
bool wifi_ap_is_started(void);
void wifi_get_ip_str(char *ip_out, size_t max_len);

// 新增：扫描周围的 WiFi
int wifi_scan_networks(wifi_ap_record_t **ap_info);

// 热重载 AP 配置，无需重启设备
void wifi_ap_reload(void);
