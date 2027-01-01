idf_component_register(
    SRCS "main.c" "health.c" "adb_host.c" "adb_crypto.c" "nvs_store.c"
         "log_buffer.c" "wifi_ap.c" "http_server.c"
         "ssd1306.c" "btn.c" "font_chinese.c" "lan_scan.c" 
         "adb_tcp.c" "auto_discover.c" "adb_sync.c" "badapple.c" "syslog.c" "file_server.c" "fs_key.c" "uart_console.c" "phone_helper.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi nvs_flash esp_http_server espressif__usb mbedtls esp_driver_gpio driver lwip espressif__mdns esp_timer console
)

# 【手机端文件服务器】嵌入 phone_server.sh 到固件 Flash
target_add_binary_data(${COMPONENT_LIB} "phone_helper_apk" BINARY)
target_add_binary_data(${COMPONENT_LIB} "phone_shell_daemon.sh" TEXT)
target_add_binary_data(${COMPONENT_LIB} "web_terminal.html" TEXT)
