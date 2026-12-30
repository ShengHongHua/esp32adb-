#include "auto_discover.h"
#include "adb_host.h"
#include "nvs_store.h"
#include "esp_log.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "auto_disc";
static volatile bool s_running = false;

static void discover_task(void *arg) {
    s_running = true;
    ESP_LOGI(TAG, "Auto-discovery started.");

    char target_sn[64] = {0};
    if (nvs_load_target_sn(target_sn, sizeof(target_sn)) != ESP_OK || strlen(target_sn) == 0) {
        ESP_LOGW(TAG, "No target SN saved. Auto-discovery aborted.");
        s_running = false;
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "Target SN for auto-discovery: %s", target_sn);

    while (s_running) {
        if (adb_tcp_is_ready()) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }

        mdns_result_t *results = NULL;
        esp_err_t err = mdns_query_ptr("_adb", "_tcp", 3000, 10, &results);
        if (err == ESP_OK && results) {
            mdns_result_t *r = results;
            while (r) {
                if (r->addr) {
                    bool match = false;
                    char ip_str[32];
                    uint32_t ip_raw = r->addr->addr.u_addr.ip4.addr;
                    snprintf(ip_str, sizeof(ip_str), "%d.%d.%d.%d",
                             (int)((ip_raw >> 24) & 0xFF), (int)((ip_raw >> 16) & 0xFF),
                             (int)((ip_raw >> 8) & 0xFF), (int)(ip_raw & 0xFF));

                    if (r->instance_name && strstr(r->instance_name, target_sn)) {
                        match = true;
                    }

                    if (match) {
                        ESP_LOGI(TAG, "Found target ADB at %s (Instance: %s). Connecting...", ip_str, r->instance_name ? r->instance_name : "N/A");
                        if (adb_tcp_start(ip_str, r->port) == ESP_OK) {
                            ESP_LOGI(TAG, "Auto-connect successful!");
                            mdns_query_results_free(results);
                            goto next_cycle;
                        } else {
                            ESP_LOGW(TAG, "Auto-connect to %s failed.", ip_str);
                        }
                    }
                }
                r = r->next;
            }
            mdns_query_results_free(results);
        }
    next_cycle:
        vTaskDelay(pdMS_TO_TICKS(5000)); 
    }
    s_running = false;
    vTaskDelete(NULL);
}

void auto_discover_start(void) {
    if (s_running) return;
    xTaskCreatePinnedToCore(discover_task, "auto_disc", 4096, NULL, 4, NULL, 1); /* 【v64】钉Core 1 */
}

void auto_discover_stop(void) {
    s_running = false;
}

bool auto_discover_is_running(void) {
    return s_running;
}
