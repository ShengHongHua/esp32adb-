#include "nvs_store.h"
#include "nvs_flash.h"
#include "nvs.h"

#define NVS_NAMESPACE "adb_cmd"
#define NVS_KEY       "command"
#define NVS_KEY_MODE  "mode"
#define NVS_NS_WIFI   "wifi_cfg"
#define NVS_KEY_IP    "last_ip"

static nvs_handle_t s_handle;

esp_err_t nvs_cmd_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;
    return nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_handle);
}

esp_err_t nvs_cmd_save(const char *cmd)
{
    esp_err_t err = nvs_set_str(s_handle, NVS_KEY, cmd);
    if (err == ESP_OK) nvs_commit(s_handle);
    return err;
}

esp_err_t nvs_cmd_load(char *out, size_t out_len)
{
    size_t required = out_len;
    return nvs_get_str(s_handle, NVS_KEY, out, &required);
}

esp_err_t nvs_mode_save(const char *mode)
{
    esp_err_t err = nvs_set_str(s_handle, NVS_KEY_MODE, mode);
    if (err == ESP_OK) nvs_commit(s_handle);
    return err;
}

esp_err_t nvs_mode_load(char *out, size_t out_len)
{
    size_t required = out_len;
    return nvs_get_str(s_handle, NVS_KEY_MODE, out, &required);
}

esp_err_t nvs_save_last_ip(const char *ip)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS_WIFI, NVS_READWRITE, &nvs) != ESP_OK) return ESP_FAIL;
    esp_err_t err = nvs_set_str(nvs, NVS_KEY_IP, ip);
    if (err == ESP_OK) nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t nvs_load_last_ip(char *out, size_t out_len)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS_WIFI, NVS_READONLY, &nvs) != ESP_OK) return ESP_FAIL;
    size_t required = out_len;
    esp_err_t err = nvs_get_str(nvs, NVS_KEY_IP, out, &required);
    nvs_close(nvs);
    return err;
}

esp_err_t nvs_save_target_sn(const char *sn) {
    nvs_handle_t nvs;
    if (nvs_open("wifi_cfg", NVS_READWRITE, &nvs) != ESP_OK) return ESP_FAIL;
    esp_err_t err = nvs_set_str(nvs, "target_sn", sn);
    if (err == ESP_OK) nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t nvs_load_target_sn(char *out, size_t out_len) {
    nvs_handle_t nvs;
    if (nvs_open("wifi_cfg", NVS_READONLY, &nvs) != ESP_OK) return ESP_FAIL;
    size_t required = out_len;
    esp_err_t err = nvs_get_str(nvs, "target_sn", out, &required);
    nvs_close(nvs);
    return err;
}
