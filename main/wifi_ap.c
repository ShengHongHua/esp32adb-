#include "wifi_ap.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "syslog.h"
#include "esp_netif.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define AP_SSID     "ESP32-ADB"
#define AP_PASSWORD "12345678"
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static const char *TAG = "wifi";
static EventGroupHandle_t s_wifi_event_group;
static int s_retry_num = 0;
static bool s_sta_was_connected = false;
static bool s_netif_inited = false;
static esp_netif_t *s_netif_sta = NULL;
static esp_netif_t *s_netif_ap = NULL;
static TaskHandle_t s_dns_task_handle = NULL;
static bool s_ap_running = false;

/* 【v68】简易DNS服务器：所有A记录查询都返回192.168.4.1，触发手机captive portal弹窗 */
static void dns_server_task(void *arg) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) { ESP_LOGE(TAG, "DNS socket failed"); vTaskDelete(NULL); return; }

    struct sockaddr_in server_addr = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "DNS bind failed");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ESP_LOGI(TAG, "DNS server started on port 53");

    uint8_t buf[512];
    while (1) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr*)&client_addr, &addr_len);
        if (len < 12) continue; /* DNS header至少12字节 */

        /* 构造响应：复制请求，设置QR=1，回答数=1 */
        uint8_t resp[512];
        memcpy(resp, buf, len);
        resp[2] = 0x81; resp[3] = 0x80; /* QR=1, RD=1, RA=1 */
        resp[6] = 0x00; resp[7] = 0x01; /* ANCOUNT=1 */

        /* 找到问题段末尾：跳过header(12) + QNAME + QTYPE(2) + QCLASS(2) */
        int off = 12;
        while (off < len && buf[off] != 0) {
            if (buf[off] == 0xC0) { off += 2; break; } /* 压缩指针 */
            off += buf[off] + 1;
        }
        off += 5; /* 跳过结尾0 + QTYPE(2) + QCLASS(2) */

        /* 追加答案：指向问题名的指针 + TYPE_A + CLASS_IN + TTL + RDLENGTH + 192.168.4.1 */
        int rlen = off;
        if (rlen + 16 <= 512) {
            resp[rlen++] = 0xC0; resp[rlen++] = 0x0C; /* 名字指针指向偏移12 */
            resp[rlen++] = 0x00; resp[rlen++] = 0x01; /* TYPE A */
            resp[rlen++] = 0x00; resp[rlen++] = 0x01; /* CLASS IN */
            resp[rlen++] = 0x00; resp[rlen++] = 0x00; resp[rlen++] = 0x00; resp[rlen++] = 0x3C; /* TTL 60s */
            resp[rlen++] = 0x00; resp[rlen++] = 0x04; /* RDLENGTH 4 */
            resp[rlen++] = 192; resp[rlen++] = 168; resp[rlen++] = 4; resp[rlen++] = 1;
            sendto(sock, resp, rlen, 0, (struct sockaddr*)&client_addr, addr_len);
        }
    }
}

static void wifi_event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        /* 初次配网失败只重试 3 次；一旦成功连上过，之后掉线就持续自动重连，避免板子直接失联 */
        if (s_sta_was_connected || s_retry_num < 3) {
            s_retry_num++;
            if (s_retry_num <= 5 || (s_retry_num % 20) == 0) ESP_LOGI(TAG, "retry to connect to the AP (#%d)", s_retry_num);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
            ESP_LOGI(TAG, "connect to the AP fail");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "got ip:%d.%d.%d.%d", (int)(event->ip_info.ip.addr&0xff), (int)((event->ip_info.ip.addr>>8)&0xff), (int)((event->ip_info.ip.addr>>16)&0xff), (int)((event->ip_info.ip.addr>>24)&0xff));
        s_retry_num = 0;
        s_sta_was_connected = true;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "Station connected to AP");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        ESP_LOGI(TAG, "Station disconnected from AP");
    }
}

esp_err_t wifi_init_netif(void) {
    if (s_netif_inited) return ESP_OK;
    
    ESP_ERROR_CHECK(esp_netif_init());
    /* 【v68容错】事件循环可能已被其他组件创建（如esp_http_server），
       重复创建返回ESP_ERR_INVALID_STATE，不再abort */
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
    s_netif_sta = esp_netif_create_default_wifi_sta();
    s_netif_ap = esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    s_wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    /* 【修复】初始化 mDNS，否则 lan_scan 的 scan_mdns() 查不到任何设备 */
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("esp32-adb");
    } else {
        syslog_err("wifi", "mdns_init failed");
    }

    s_netif_inited = true;
    return ESP_OK;
}

bool wifi_sta_connect(void) {
    wifi_init_netif();

    nvs_handle_t nvs;
    char ssid[33] = {0};
    char pass[65] = {0};
    size_t len = sizeof(ssid);
    
    if (nvs_open("wifi_cfg", NVS_READONLY, &nvs) != ESP_OK) return false;
    if (nvs_get_str(nvs, "ssid", ssid, &len) != ESP_OK) { nvs_close(nvs); return false; }
    len = sizeof(pass);
    nvs_get_str(nvs, "pass", pass, &len);
    nvs_close(nvs);

    if (strlen(ssid) == 0) return false;

    ESP_LOGI(TAG, "Connecting to WiFi SSID:%s", ssid);
    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    strncpy((char*)wifi_config.sta.password, pass, sizeof(wifi_config.sta.password));

    s_sta_was_connected = false;
    s_retry_num = 0;
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE); /* 关闭 modem sleep，降低无线 ADB 抖动/掉线 */

    /* 【修复】必须等到 GOT_IP（DHCP 拿到地址）才算连接成功，
       仅 WIFI_CONNECTED_BIT（L2 关联）时 ip_info.ip.addr 还是 0，TCP 扫描会跳过 */
    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "Connected to WiFi, waiting for IP...");
        /* 再等一下确保 DHCP 完成（GOT_IP handler 会重新设 CONNECTED_BIT，这里用短暂延时兜底） */
        esp_netif_ip_info_t ip_info;
        for (int i = 0; i < 30; i++) {
            if (esp_netif_get_ip_info(s_netif_sta, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
                ESP_LOGI(TAG, "Got IP, ready to scan");
                return true;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        syslog_err("wifi", "connected but no IP after 6s");
        return true; /* IP 可能慢一点，但还是让上层继续走扫描流程 */
    } else {
        ESP_LOGW(TAG, "Failed to connect to WiFi");
        esp_wifi_stop();
        return false;
    }
}

esp_err_t wifi_ap_start(void) {
    wifi_init_netif();
    
    char custom_ssid[33] = AP_SSID;
    char custom_pass[65] = AP_PASSWORD;
    
    // 尝试从 NVS 读取自定义的 AP 名称和密码
    nvs_handle_t nvs;
    if (nvs_open("wifi_cfg", NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(custom_ssid);
        nvs_get_str(nvs, "ap_ssid", custom_ssid, &len);
        len = sizeof(custom_pass);
        nvs_get_str(nvs, "ap_pass", custom_pass, &len);
        nvs_close(nvs);
    }

    // 【防崩溃容错】如果读取到的密码少于 8 位，强制回退到默认密码
    if (strlen(custom_pass) > 0 && strlen(custom_pass) < 8) {
        ESP_LOGW(TAG, "NVS 中的 AP 密码少于 8 位，已强制回退到默认密码!");
        strcpy(custom_pass, AP_PASSWORD);
    }

    wifi_config_t wifi_config = {
        .ap = {
            .channel = 1,
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    strncpy((char*)wifi_config.ap.ssid, custom_ssid, sizeof(wifi_config.ap.ssid));
    strncpy((char*)wifi_config.ap.password, custom_pass, sizeof(wifi_config.ap.password));
    wifi_config.ap.ssid_len = strlen(custom_ssid);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);

    /* 【v68】配置DHCP DNS选项，让连接的手机把192.168.4.1设为DNS服务器 */
    esp_netif_ip_info_t ip_info;
    IP4_ADDR(&ip_info.ip, 192, 168, 4, 1);
    IP4_ADDR(&ip_info.gw, 192, 168, 4, 1);
    IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
    esp_netif_dhcps_stop(s_netif_ap);
    esp_netif_set_ip_info(s_netif_ap, &ip_info);
    uint32_t dns_val = ip_info.ip.addr;
    esp_netif_dhcps_option(s_netif_ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &dns_val, sizeof(dns_val));
    esp_netif_dhcps_start(s_netif_ap);

    /* 【v68】启动DNS服务器任务 */
    if (!s_dns_task_handle) {
        xTaskCreatePinnedToCore(dns_server_task, "dns_srv", 4096, NULL, 5, &s_dns_task_handle, 0);
    }

    s_ap_running = true;
    ESP_LOGI(TAG, "AP ready: SSID=%s IP=192.168.4.1", custom_ssid);
    return ESP_OK;
}

/* 【热点修复】退出配置页面时彻底关停 AP，避免热点残留；
   之后切无线调试重新 esp_wifi_set_mode/start 才不会因旧状态冲突崩溃 */
void wifi_ap_stop(void) {
    if (!s_ap_running) return;
    esp_wifi_stop();
    s_ap_running = false;
    /* 保留 DNS 任务句柄：任务仍在 recvfrom，重启 AP 后继续使用，避免重复创建任务 */
    ESP_LOGI(TAG, "AP stopped");
}

bool wifi_ap_is_started(void) {
    return s_ap_running;
}

void wifi_get_ip_str(char *ip_out, size_t max_len) {
    esp_netif_ip_info_t ip_info;
    esp_netif_t *netif = NULL;
    wifi_mode_t mode;
    esp_wifi_get_mode(&mode);
    
    if (mode == WIFI_MODE_STA) netif = s_netif_sta;
    else if (mode == WIFI_MODE_AP) netif = s_netif_ap;

    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
        snprintf(ip_out, max_len, "%d.%d.%d.%d", (int)(ip_info.ip.addr&0xff), (int)((ip_info.ip.addr>>8)&0xff), (int)((ip_info.ip.addr>>16)&0xff), (int)((ip_info.ip.addr>>24)&0xff));
    } else {
        snprintf(ip_out, max_len, "0.0.0.0");
    }
}

int wifi_scan_networks(wifi_ap_record_t **ap_info) {
    wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false
    };
    
    esp_err_t err = esp_wifi_scan_start(&scan_config, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Scan start failed: %s", esp_err_to_name(err));
        syslog_err("wifi_ap", "scan start failed");
        return 0;
    }
    
    uint16_t ap_count = 0;
    esp_wifi_scan_get_ap_num(&ap_count);
    if (ap_count == 0) return 0;
    
    *ap_info = malloc(sizeof(wifi_ap_record_t) * ap_count);
    if (*ap_info == NULL) return 0;
    
    esp_wifi_scan_get_ap_records(&ap_count, *ap_info);
    return ap_count;
}

void wifi_ap_reload(void) {
    ESP_LOGI(TAG, "Reloading AP config...");
    esp_wifi_stop();
    vTaskDelay(pdMS_TO_TICKS(500));

    char custom_ssid[33] = AP_SSID;
    char custom_pass[65] = AP_PASSWORD;
    
    nvs_handle_t nvs;
    if (nvs_open("wifi_cfg", NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(custom_ssid);
        nvs_get_str(nvs, "ap_ssid", custom_ssid, &len);
        len = sizeof(custom_pass);
        nvs_get_str(nvs, "ap_pass", custom_pass, &len);
        nvs_close(nvs);
    }
    
    if (strlen(custom_pass) > 0 && strlen(custom_pass) < 8) {
        strcpy(custom_pass, AP_PASSWORD);
    }

    wifi_config_t wifi_config = {
        .ap = { .channel = 1, .max_connection = 4, .authmode = WIFI_AUTH_WPA2_PSK },
    };
    strncpy((char*)wifi_config.ap.ssid, custom_ssid, sizeof(wifi_config.ap.ssid));
    strncpy((char*)wifi_config.ap.password, custom_pass, sizeof(wifi_config.ap.password));
    wifi_config.ap.ssid_len = strlen(custom_ssid);

    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &wifi_config);
    esp_wifi_start();
    
    ESP_LOGI(TAG, "AP reloaded: SSID=%s", custom_ssid);
}
