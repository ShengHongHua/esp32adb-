#include "phone_srv.h"
#include "health.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "nvs_store.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "wifi_ap.h"
#include "http_server.h"
#include "adb_host.h"
#include "auto_discover.h"
#include "adb_crypto.h"
#include "log_buffer.h"
#include "ssd1306.h"
#include "btn.h"
#include "badapple.h"
#include "syslog.h"
#include "lan_scan.h"
#include "file_server.h" /* 【v65】文件中转服务器 */
#include "fs_key.h"      /* 【v66】文件服务器密钥管理 */
#include "lwip/sockets.h"
#include "arpa/inet.h"
#include "unistd.h"
#include <fcntl.h>
#include "esp_netif.h"
#include "esp_event.h"
#include "lwip/ip4_addr.h"
#include "uart_console.h"
#include "phone_helper.h"
#include "driver/gpio.h"
#include <stdlib.h>

static const char *TAG = "MAIN";
static volatile bool s_web_usb_bind_req = false;
void main_trigger_usb_bind(void) { s_web_usb_bind_req = true; }

typedef enum {
    STATE_MENU = 0, 
    STATE_USB_WAIT, 
    STATE_USB_READY, 
    STATE_CONFIG_CMD, 
    STATE_WLAN_DEBUG,
    STATE_WLAN_AP_CONFIG,
    STATE_WLAN_SCAN,
    STATE_WLAN_SELECT,
    STATE_WLAN_CONNECTED,
    STATE_RESET_MENU,
    STATE_WLAN_AUTO_WAIT,
    STATE_USB_MENU,
    STATE_PORT_MENU,
    STATE_PORT_EXEC,
    STATE_WIRE_MENU,
    STATE_WLAN_CHECK,
    STATE_PORT_PRE_CHECK,
    STATE_PORT_CONFIRM
} sys_state_t;

int g_app_state = STATE_MENU;

static sys_state_t s_state = STATE_MENU;
static int s_menu_sel = 0;
static int s_usb_menu_sel = 0;
static int s_port_menu_sel = 0;
static int s_port_mode = -1; // 0=start5555, 1=close, -1=idle
static int s_wire_menu_sel = 0;
static int s_scan_sel = 0;
static bool s_scan_kicked = false;
static int s_reset_sel = 0;
static bool s_dirty = true;
static bool s_usb_started = false;
static bool s_ap_started = false;
static bool s_scan_started = false;
static bool s_bootstrap_mode = false;
static char s_tcp_last_ip[20] = {0};
static int s_tcp_retry = 0;
static bool s_phone_auto_kicked = false;
static uint32_t s_last_adb_probe = 0;
static int s_adb_probe_fail = 0;
static bool s_cmd_sent = false;
static int s_select_idx = 0;
static bool s_port_no_check = false;   // 不同网络经用户确认后：只执行一次，不做检查/验证
static int s_port_confirm_sel = 0;
static int s_port_retry_count = 0;
static bool s_port_verify_failed = false;
static int s_port_verify_state = 0;    // 0=等adbd重启 1=探测端口 2=完成 3=失败待重试

static void draw_menu(void) {
    ssd1306_clear();
    // 主菜单：有线调试 / 无线调试 / 设置
    ssd1306_draw_str_big(0, 0, s_menu_sel==0 ? ">" : " ");
    ssd1306_draw_str_big(10, 0, "1");
    ssd1306_draw_str_big(18, 0, ".");
    ssd1306_draw_cn(36, 0, 0x6709); ssd1306_draw_cn(52, 0, 0x7EBF); ssd1306_draw_cn(68, 0, 0x8C03); ssd1306_draw_cn(84, 0, 0x8BD5);

    ssd1306_draw_str_big(0, 24, s_menu_sel==1 ? ">" : " ");
    ssd1306_draw_str_big(10, 24, "2");
    ssd1306_draw_str_big(18, 24, ".");
    ssd1306_draw_cn(36, 24, 0x65E0); ssd1306_draw_cn(52, 24, 0x7EBF); ssd1306_draw_cn(68, 24, 0x8C03); ssd1306_draw_cn(84, 24, 0x8BD5);

    ssd1306_draw_str_big(0, 48, s_menu_sel==2 ? ">" : " ");
    ssd1306_draw_str_big(10, 48, "3");
    ssd1306_draw_str_big(18, 48, ".");
    ssd1306_draw_cn(36, 48, 0x8BBE); ssd1306_draw_cn(52, 48, 0x7F6E);
    ssd1306_update();
}

static void draw_usb_menu(void) {
    ssd1306_clear();
    // 标题：有线调试 (y=0)
    ssd1306_draw_cn(0, 0, 0x6709); ssd1306_draw_cn(16, 0, 0x7EBF); ssd1306_draw_cn(32, 0, 0x8C03); ssd1306_draw_cn(48, 0, 0x8BD5);
    // 1. 连接设备 (y=22)
    ssd1306_draw_str_big(0, 22, s_usb_menu_sel==0 ? ">" : " ");
    ssd1306_draw_str_big(10, 22, "1");
    ssd1306_draw_str_big(18, 22, ".");
    ssd1306_draw_cn(36, 22, 0x8FDE); ssd1306_draw_cn(52, 22, 0x63A5); ssd1306_draw_cn(68, 22, 0x8BBE); ssd1306_draw_cn(84, 22, 0x5907);
    // 2. 配置命令 (y=42)
    ssd1306_draw_str_big(0, 42, s_usb_menu_sel==1 ? ">" : " ");
    ssd1306_draw_str_big(10, 42, "2");
    ssd1306_draw_str_big(18, 42, ".");
    ssd1306_draw_cn(36, 42, 0x914D); ssd1306_draw_cn(52, 42, 0x7F6E); ssd1306_draw_cn(68, 42, 0x547D); ssd1306_draw_cn(84, 42, 0x4EE4);
    ssd1306_draw_back_arrow(s_usb_menu_sel == 2);
    ssd1306_update();
}

static void draw_wire_menu(void) {
    ssd1306_clear();
    // 标题：无线调试 (y=0)
    ssd1306_draw_cn(0, 0, 0x65E0); ssd1306_draw_cn(16, 0, 0x7EBF); ssd1306_draw_cn(32, 0, 0x8C03); ssd1306_draw_cn(48, 0, 0x8BD5);
    // 1. 连接设备 (y=22)
    ssd1306_draw_str_big(0, 22, s_wire_menu_sel==0 ? ">" : " ");
    ssd1306_draw_str_big(10, 22, "1");
    ssd1306_draw_str_big(18, 22, ".");
    ssd1306_draw_cn(36, 22, 0x8FDE); ssd1306_draw_cn(52, 22, 0x63A5); ssd1306_draw_cn(68, 22, 0x8BBE); ssd1306_draw_cn(84, 22, 0x5907);
    // 2. 端口启停 (y=42)
    ssd1306_draw_str_big(0, 42, s_wire_menu_sel==1 ? ">" : " ");
    ssd1306_draw_str_big(10, 42, "2");
    ssd1306_draw_str_big(18, 42, ".");
    ssd1306_draw_cn(36, 42, 0x7AEF); ssd1306_draw_cn(52, 42, 0x53E3); ssd1306_draw_cn(68, 42, 0x542F); ssd1306_draw_cn(84, 42, 0x505C);
    ssd1306_draw_back_arrow(s_wire_menu_sel == 2);
    ssd1306_update();
}


static void draw_port_menu(void) {
    ssd1306_clear();
    ssd1306_draw_cn(0, 0, 0x7AEF); ssd1306_draw_cn(16, 0, 0x53E3); ssd1306_draw_cn(32, 0, 0x542F); ssd1306_draw_cn(48, 0, 0x505C);
    ssd1306_draw_str_big(0, 22, s_port_menu_sel==0 ? ">" : " ");
    ssd1306_draw_str_big(10, 22, "1"); ssd1306_draw_str_big(18, 22, ".");
    ssd1306_draw_cn(36, 22, 0x542F); ssd1306_draw_cn(52, 22, 0x52A8); ssd1306_draw_cn(68, 22, 0x7AEF); ssd1306_draw_cn(84, 22, 0x53E3);
    ssd1306_draw_str_big(0, 42, s_port_menu_sel==1 ? ">" : " ");
    ssd1306_draw_str_big(10, 42, "2"); ssd1306_draw_str_big(18, 42, ".");
    ssd1306_draw_cn(36, 42, 0x5173); ssd1306_draw_cn(52, 42, 0x95ED); ssd1306_draw_cn(68, 42, 0x7AEF); ssd1306_draw_cn(84, 42, 0x53E3);
    ssd1306_draw_back_arrow(s_port_menu_sel == 2);
    ssd1306_update();
}

static void handle_port_menu(void) {
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) { s_port_menu_sel = (s_port_menu_sel + 1) % 3; s_dirty = true; }
    else if (ev == BTN_EVT_LONG) {
        if (s_port_menu_sel == 0) { s_port_mode = 0; s_state = STATE_PORT_PRE_CHECK; s_bootstrap_mode = false; s_cmd_sent = false; s_usb_started = false; s_port_no_check = false; s_port_verify_failed = false; s_port_retry_count = 0; s_port_verify_state = 0; }
        else if (s_port_menu_sel == 1) { s_port_mode = 1; s_state = STATE_PORT_PRE_CHECK; s_bootstrap_mode = false; s_cmd_sent = false; s_usb_started = false; s_port_no_check = false; s_port_verify_failed = false; s_port_retry_count = 0; s_port_verify_state = 0; }
        else { s_state = STATE_WIRE_MENU; s_wire_menu_sel = 1; } // 返回箭头：回到无线调试子菜单
        s_dirty = true;
    }
}

/* 判断目标IP是否与本板处于同一子网（纯IP计算，不发包，不受防火墙/端口状态影响） */
static bool ip_in_my_subnet(const char *ip_str) {
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!netif) return false;
    esp_netif_ip_info_t ipi;
    if (esp_netif_get_ip_info(netif, &ipi) != ESP_OK) return false;
    if (ipi.ip.addr == 0 || ipi.netmask.addr == 0) return false;
    ip4_addr_t target;
    if (!ip4addr_aton(ip_str, &target)) return false;
    return (ipi.ip.addr & ipi.netmask.addr) == (target.addr & ipi.netmask.addr);
}

/* TCP端口三态探测：0=超时/不可达(含被静默丢包) 1=主机在线但端口关闭(收到RST) 2=端口打开 */
static int tcp_port_probe3(const char *ip, int port, int timeout_ms) {
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return 0;
    int fl = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_aton(ip, &sa.sin_addr);
    int rc = connect(sock, (struct sockaddr *)&sa, sizeof(sa));
    if (rc == 0) { close(sock); return 2; }
    if (errno == EINPROGRESS) {
        fd_set wfd; FD_ZERO(&wfd); FD_SET(sock, &wfd);
        /* 【超时修复】原来误写成 /100，2000ms 变 20 秒，导致探测卡死 */
        struct timeval tv; tv.tv_sec = timeout_ms / 1000; tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sr = select(sock + 1, NULL, &wfd, NULL, &tv);
        if (sr > 0) {
            int err = 0; socklen_t el = sizeof(err);
            getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &el);
            close(sock);
            if (err == 0) return 2;
            if (err == ECONNREFUSED) return 1;
            return 0;
        }
        close(sock);
        return 0;
    }
    int e = errno; close(sock);
    return (e == ECONNREFUSED) ? 1 : 0;
}

/* 等待 ADB 会话重新就绪（端口校验失败重发命令前用） */
static bool wait_session_ready(int timeout_ms) {
    int waited = 0;
    while (waited < timeout_ms) {
        adb_host_clear_suppress();
        if (adb_host_is_connected()) return true;
        adb_host_request_retry();
        vTaskDelay(pdMS_TO_TICKS(200));
        waited += 200;
    }
    return adb_host_is_connected();
}

/* 【流程修正】端口启停不再用 NVS 缓存 IP 做前置探测（缓存可能过期）。
   直接进 USB 流程，等连上手机后通过 ADB 拿到实时 IP，再做子网判断+端口探测。 */
static void handle_port_pre_check(void) {
    s_port_no_check = false;
    s_state = STATE_PORT_EXEC; s_dirty = true;
}

static void draw_port_confirm(void) {
    ssd1306_clear();
    ssd1306_draw_str(0, 0, "Diff network!");
    ssd1306_draw_str(0, 22, s_port_confirm_sel == 0 ? ">Execute once" : " Execute once");
    ssd1306_draw_str(0, 40, s_port_confirm_sel == 1 ? ">Cancel" : " Cancel");
    ssd1306_update();
}

static void handle_port_confirm(void) {
    /* 不同网络确认菜单：短按切换选项，长按确认 */
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) { s_port_confirm_sel = (s_port_confirm_sel + 1) % 2; s_dirty = true; }
    else if (ev == BTN_EVT_LONG) {
        if (s_port_confirm_sel == 0) {
            s_port_no_check = true;   /* 照常执行一次，但不检查不验证 */
            s_state = STATE_PORT_EXEC;
        } else {
            s_state = STATE_PORT_MENU; /* 不执行，回端口启停菜单 */
        }
        s_dirty = true;
    }
}

static void handle_port_exec(void) {
    // 端口启停直接跳到标准USB等待流程，由handle_usb_wait完整处理初始化和显示。
    // 不设s_usb_started，让handle_usb_wait走完整的 Initializing→Plug USB phone 流程。
    s_bootstrap_mode = true;
    s_cmd_sent = false;
    s_state = STATE_USB_WAIT;
    s_dirty = true;
}

static void draw_reset_menu(void) {
    ssd1306_clear();
    ssd1306_draw_cn(0, 0, 0x8BBE); ssd1306_draw_cn(16, 0, 0x7F6E);
    
    // 重置密钥
    ssd1306_draw_str_big(0, 20, s_reset_sel==0 ? ">" : " ");
    ssd1306_draw_str_big(10, 20, "1");
    ssd1306_draw_str_big(18, 20, ".");
    ssd1306_draw_cn(36, 20, 0x91CD); ssd1306_draw_cn(52, 20, 0x7F6E); ssd1306_draw_cn(68, 20, 0x5BC6); ssd1306_draw_cn(84, 20, 0x94A5);

    // 重置 WiFi（手动紧凑排列字母，防止超出屏幕）
    ssd1306_draw_str_big(0, 40, s_reset_sel==1 ? ">" : " ");
    ssd1306_draw_str_big(10, 40, "2");
    ssd1306_draw_str_big(18, 40, ".");
    ssd1306_draw_cn(36, 40, 0x91CD); ssd1306_draw_cn(52, 40, 0x7F6E); 
    
    ssd1306_draw_str_big(66, 40, "W"); 
    ssd1306_draw_str_big(80, 40, "i"); 
    ssd1306_draw_str_big(88, 40, "F"); 
    ssd1306_draw_str_big(100, 40, "i"); 
    ssd1306_draw_back_arrow(s_reset_sel == 2);
    ssd1306_update();
}

static void handle_menu(void) {
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) { s_menu_sel = (s_menu_sel + 1) % 3; s_dirty = true; }
    else if (ev == BTN_EVT_LONG) {
        if (s_menu_sel == 0) { s_state = STATE_USB_MENU; s_usb_menu_sel = 0; } // 有线调试 → 子菜单
        else if (s_menu_sel == 1) { s_state = STATE_WLAN_CHECK; } // 无线调试 → WiFi检查
        else { s_state = STATE_RESET_MENU; s_reset_sel = 0; }
        s_dirty = true;
    }
}

static void handle_usb_menu(void) {
    // 有线调试子菜单：连接设备 / 配置命令 / 返回
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) { s_usb_menu_sel = (s_usb_menu_sel + 1) % 3; s_dirty = true; }
    else if (ev == BTN_EVT_LONG) {
        if (s_usb_menu_sel == 0) { s_state = STATE_USB_WAIT; s_usb_started = false; s_bootstrap_mode = false; s_cmd_sent = false; s_port_mode = -1; }
        else if (s_usb_menu_sel == 1) s_state = STATE_CONFIG_CMD;
        else { s_state = STATE_MENU; s_menu_sel = 0; }
        s_dirty = true;
    }
}

static void handle_wire_menu(void) {
    // 无线调试子菜单：连接设备(走TCP) / 端口启停(走USB) / 返回
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) { s_wire_menu_sel = (s_wire_menu_sel + 1) % 3; s_dirty = true; }
    else if (ev == BTN_EVT_LONG) {
        if (s_wire_menu_sel == 0) {
            /* 连接设备：每次进入都完整扫描局域网内开放 5555 端口的设备供选择 */
            s_scan_sel = 0;
            s_scan_kicked = false;
            s_scan_started = false; /* 强制重新完整扫描 */
            s_state = STATE_WLAN_SCAN;
        }
        else if (s_wire_menu_sel == 1) { s_state = STATE_PORT_MENU; s_port_menu_sel = 0; }
        else { s_state = STATE_MENU; s_menu_sel = 1; }
        s_dirty = true;
    }
}

static void handle_wlan_check(void) {
    // 无线调试前置WiFi检查：连上WiFi进无线子菜单，没连上进AP配置
    if (!s_ap_started) {
        ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x8FDE); ssd1306_draw_cn(16, 0, 0x63A5);
        ssd1306_draw_str(0, 20, "WiFi Router..."); ssd1306_update();
        if (wifi_sta_connect()) {
            http_server_start();
            s_state = STATE_WIRE_MENU; s_wire_menu_sel = 0; s_ap_started = false;
        } else {
            s_state = STATE_WLAN_AP_CONFIG; s_ap_started = false;
        }
        s_dirty = true;
    }
}

static void draw_scan_list(void) {
    /* 【行为修正】扫描结果全部可选，一屏只显示 5 台，选中项超出窗口时自动滚动 */
    ssd1306_clear();
    int cnt = lan_scan_get_count();
    const int per_page = 5;
    int start = 0;
    if (s_scan_sel >= per_page) start = s_scan_sel - per_page + 1;
    if (start + per_page > cnt) start = cnt - per_page;
    if (start < 0) start = 0;
    int shown = cnt - start;
    if (shown > per_page) shown = per_page;
    for (int i = 0; i < shown; i++) {
        int idx = start + i;
        char ip[20];
        lan_scan_get_ip(idx, ip, sizeof(ip));
        ssd1306_draw_str(0, i * 12, s_scan_sel == idx ? ">" : " ");
        ssd1306_draw_str(10, i * 12, ip);
    }
    ssd1306_update();
}

static void handle_wlan_scan(void) {
    /* 无线连接设备：【行为修正】每次进入都完整扫描局域网内开放 555 端口的设备，列出供选择 */
    if (!s_scan_kicked) {
        s_scan_kicked = true;
        ssd1306_clear();
        ssd1306_draw_str(0, 8, "Scanning LAN...");
        ssd1306_draw_str(0, 24, "port 5555");
        ssd1306_update();
        lan_scan_start_async();
        vTaskDelay(pdMS_TO_TICKS(50));
        return;
    }
    if (!lan_scan_is_done()) {
        vTaskDelay(pdMS_TO_TICKS(100));
        return;
    }
    int cnt = lan_scan_get_count();
    if (cnt == 0) {
        ssd1306_clear();
        ssd1306_draw_str(0, 8, "No device found");
        ssd1306_draw_str(0, 24, "Hold: back");
        ssd1306_update();
        btn_event_t ev = btn_get_event();
        if (ev == BTN_EVT_LONG) { s_state = STATE_WIRE_MENU; s_dirty = true; }
        return;
    }
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) {
        s_scan_sel = (s_scan_sel + 1) % cnt;
        s_dirty = true;
    } else if (ev == BTN_EVT_LONG) {
        char ip[20];
        lan_scan_get_ip(s_scan_sel, ip, sizeof(ip));
        ssd1306_clear(); ssd1306_draw_str(0, 0, "Connecting..."); ssd1306_draw_str(0, 16, ip); ssd1306_update();
        if (adb_tcp_start(ip, 5555) == ESP_OK) {
            nvs_save_last_ip(ip);
            s_state = STATE_WLAN_CONNECTED; s_bootstrap_mode = true; s_dirty = true;
        } else {
            ssd1306_clear(); ssd1306_draw_str(0, 0, "Connect Failed"); ssd1306_update();
            vTaskDelay(pdMS_TO_TICKS(1500));
            s_state = STATE_WIRE_MENU; s_dirty = true;
        }
    }
}

/* 【双核彩蛋】core0 渲染 Bad Apple 动画，core1 并行计算新的 RSA 密钥 */
static volatile bool s_egg_stop = false;
static volatile bool s_egg_anim_done = false;
static volatile bool s_egg_key_done = false;
static volatile bool s_egg_key_ok = false;
static volatile bool s_egg_show_arrow = false;

static void reset_egg_anim_task(void *arg) {
    (void)arg;
    badapple_play_loop(&s_egg_stop, &s_egg_show_arrow);
    s_egg_anim_done = true;
    vTaskDelete(NULL);
}

/* 运行双核密钥生成彩蛋：
   - 动画任务固定在 Core1；
   - 当前主任务（Core0）在生成密钥，两者真正并行；
   - 避免再创建 8KB 的密钥任务：运行期+WiFi 占用高时 xTaskCreate 可能失败导致流程卡死。
   apply_now=true（启动阶段）生成后立即加载到运行期；false（重置密钥）重启后生效。 */
static bool run_keygen_easter_egg(bool apply_now) {
    s_egg_stop = false; s_egg_anim_done = false;
    s_egg_key_done = false; s_egg_key_ok = false; s_egg_show_arrow = false;
    ssd1306_clear();
    ssd1306_draw_cn(0, 16, 0x751F); ssd1306_draw_cn(16, 16, 0x6210);
    ssd1306_draw_cn(32, 16, 0x5BC6); ssd1306_draw_cn(48, 16, 0x94A5);
    ssd1306_draw_cn(64, 16, 0x4E2D); ssd1306_draw_str(80, 16, "...");
    ssd1306_update();
    BaseType_t tr = xTaskCreatePinnedToCore(reset_egg_anim_task, "egg_anim", 4096, NULL, 3, NULL, 1);
    if (tr != pdPASS) {
        ESP_LOGW(TAG, "egg_anim task create failed, falling back to static screen");
        s_egg_anim_done = true;
    }
    TickType_t t0 = xTaskGetTickCount();
    bool ok = (adb_crypto_regenerate() == ESP_OK);
    if (ok) {
        /* 【密钥正确性】生成后回读 NVS：可导入、RSA-2048 位数、签名/验签自检通过 */
        ok = adb_crypto_has_valid_key();
        ESP_LOGI(TAG, "key egg: stored-key verify %s", ok ? "OK" : "FAILED");
    }
    if (ok && apply_now) ok = (adb_crypto_init() == ESP_OK);
    ESP_LOGI(TAG, "key egg: generate+verify %s in %d ms", ok ? "ok" : "fail",
             (int)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS));
    s_egg_key_ok = ok;
    s_egg_key_done = true;
    if (!ok) s_egg_stop = true;

    bool fallback_drawn = false;
    while (ok) {
        s_egg_show_arrow = true; /* 动画每帧右下角叠加箭头 */
        if (s_egg_anim_done && !fallback_drawn) {
            /* 没有可用动画时（media 空/任务创建失败）：静态显示完成+箭头等待长按 */
            fallback_drawn = true;
            ssd1306_clear();
            ssd1306_draw_cn(0, 16, 0x5B8C); ssd1306_draw_cn(16, 16, 0x6210);
            ssd1306_draw_back_arrow(0);
            ssd1306_update();
        }
        if (btn_get_event() == BTN_EVT_LONG) { s_egg_stop = true; break; }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    /* 等动画任务退出（它退出时会清屏），再返回结果 */
    s_egg_stop = true;
    for (int i = 0; i < 500 && !s_egg_anim_done; i++) vTaskDelay(pdMS_TO_TICKS(20));
    return ok;
}

static void handle_reset_menu(void) {
    btn_event_t ev = btn_get_event();
    if (ev == BTN_EVT_SHORT) {
        s_reset_sel = (s_reset_sel + 1) % 3;
        s_dirty = true;
    } else if (ev == BTN_EVT_LONG) {
        if (s_reset_sel == 2) { s_state = STATE_MENU; s_menu_sel = 2; s_dirty = true; return; }
        ESP_LOGW(TAG, "Executing Reset: %d", s_reset_sel);

        if (s_reset_sel == 0) {
            /* 【彩蛋】进入后即双核并行：动画与密钥计算同时开始 */
            if (!run_keygen_easter_egg(false)) {
                ssd1306_clear();
                ssd1306_draw_str(0, 0, "KEY GEN FAILED");
                ssd1306_update();
                vTaskDelay(pdMS_TO_TICKS(1500));
                esp_restart();
                return;
            }
        } else {
            nvs_handle_t nvs;
            if (nvs_open("wifi_cfg", NVS_READWRITE, &nvs) == ESP_OK) { nvs_erase_all(nvs); nvs_commit(nvs); nvs_close(nvs); }
            ssd1306_clear();
            ssd1306_draw_cn(0, 16, 0x8BF7); ssd1306_draw_cn(16, 16, 0x7A0D); ssd1306_draw_cn(32, 16, 0x5019); ssd1306_draw_str(48, 16, "...");
            ssd1306_update();
            vTaskDelay(pdMS_TO_TICKS(800));
        }

        /* 完成提示（wifi 重置与密钥重置共用）：长按确认后显示“完成”并重启退出 */
        ssd1306_clear(); ssd1306_draw_cn(0, 16, 0x5B8C); ssd1306_draw_cn(16, 16, 0x6210); ssd1306_update();
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    }
}

static void handle_usb_wait(void) {
    if (!s_usb_started) {
        ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x52A0); ssd1306_draw_cn(16, 0, 0x8F7D); ssd1306_draw_cn(32, 0, 0x4E2D);
        ssd1306_draw_str(0, 20, "Initializing..."); ssd1306_update();
        adb_host_clear_suppress();
        adb_host_start(); s_usb_started = true;
        ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x7B49); ssd1306_draw_cn(16, 0, 0x5F85); ssd1306_draw_cn(32, 0, 0x8FDE); ssd1306_draw_cn(48, 0, 0x63A5);
        ssd1306_draw_str(0, 20, "Plug USB phone"); ssd1306_update();
        return;
    }
    /* 【核心修复】每次轮询都清抑制标志并主动踢醒 session task：
       手机已插着进入等待页时不会再有 NEW_DEV 事件，必须主动补设事件位。 */
    adb_host_clear_suppress();
    if (adb_host_is_connected()) { s_state = STATE_USB_READY; s_dirty = true; return; }
    adb_host_request_retry();
    if (btn_get_event() == BTN_EVT_LONG) { s_state = STATE_MENU; s_dirty = true; return; }
    vTaskDelay(pdMS_TO_TICKS(200));
}

static char s_cmd_buf[2048];
static volatile bool s_cmd_running = false;
static volatile bool s_cmd_ok_pending = false;
static bool s_running_drawn = false;

static void cmd_exec_task(void *arg) {
    /* 【行为修正】用 fast 版发送：命令送达手机端（收到 A_OKAY）即算成功，
       不等手机回输出/关闭流——有些命令本身不回任何信息。 */
    esp_err_t rc = adb_host_send_command_fast(s_cmd_buf);
    s_cmd_running = false;
    /* 【OK修复】只有命令真正送达才显示 OK；会话未就绪或发送失败时不误导用户 */
    if (rc == ESP_OK) {
        s_cmd_ok_pending = true;
    }
    vTaskDelete(NULL);
}

static void handle_usb_ready(void) {
    btn_event_t ev = btn_get_event();
    
    if (s_bootstrap_mode) {
        if (!s_cmd_sent) {
            ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x5F00); ssd1306_draw_cn(16, 0, 0x542F);
            ssd1306_draw_str(0, 20, "Getting IP..."); ssd1306_update();
            char ip_buf[32] = {0};
            if (adb_host_get_ip(ip_buf, sizeof(ip_buf)) == ESP_OK) nvs_save_last_ip(ip_buf); else strcpy(ip_buf, "Unknown");
            
            // 【新增】获取并保存手机唯一序列号，用于未来网络中的唯一标识
            char sn_buf[64] = {0};
            if (adb_host_get_serial(sn_buf, sizeof(sn_buf)) == ESP_OK) {
                ESP_LOGI(TAG, "Saved target SN: %s", sn_buf);
                nvs_save_target_sn(sn_buf);
            }

            /* 【流程修正】网络/端口判定移到 USB 连上之后：
               用刚通过 ADB 拿到的实时 IP 判子网，再探端口状态。
               不再依赖可能过期的 NVS 缓存 IP。 */
            if (!s_port_no_check && (s_port_mode == 0 || s_port_mode == 1)) {
                bool same_net = (strlen(ip_buf) > 6 && strcmp(ip_buf, "Unknown") != 0) && ip_in_my_subnet(ip_buf);
                if (!same_net) {
                    /* 手机与开发板不同子网（或取不到 IP）：进确认菜单 */
                    s_port_confirm_sel = 0;
                    s_state = STATE_PORT_CONFIRM; s_dirty = true;
                    return;
                }
                int pr0 = tcp_port_probe3(ip_buf, 5555, 2000);
                bool port_open = (pr0 == 2);
                if (s_port_mode == 0 && port_open) {
                    ssd1306_clear(); ssd1306_draw_str(0, 8, "Port already ON"); ssd1306_update();
                    vTaskDelay(pdMS_TO_TICKS(1500));
                    s_state = STATE_PORT_MENU; s_dirty = true; return;
                }
                if (s_port_mode == 1 && !port_open) {
                    ssd1306_clear(); ssd1306_draw_str(0, 8, "Port already OFF"); ssd1306_update();
                    vTaskDelay(pdMS_TO_TICKS(1500));
                    s_state = STATE_PORT_MENU; s_dirty = true; return;
                }
            }
            
            /* 【关闭端口修复】关闭端口不再发 tcpip:0（adbd 会拒绝），改用 usb: 服务切回 USB 模式 */
            /* 【端口验证】同网络正常流程（s_port_no_check=false）：
               发命令后 TCP 探测已保存的手机 IP:5555，确认状态符合预期才提示拔线；
               不符合则重新建立会话重发命令，最多 3 次，仍失败报错长按退出。
               不同网络经用户确认（s_port_no_check=true）：只执行一次，不做任何检查。 */
            bool port_ok = false;
            if (s_port_no_check) {
                if (s_port_mode == 1) adb_host_usb_mode(); else adb_host_tcpip(5555);
                /* 【关闭端口修复】只有启动端口才 reset session（防止 adbd 重启期间自动重连触发二次 RSA 弹窗）；
                   关闭端口走 usb: 服务，adbd 自行切回 USB 模式，主动 reset 反而破坏会话 */
                if (s_port_mode != 1) adb_host_reset_session();
                vTaskDelay(pdMS_TO_TICKS(2000)); // adbd 重启稳定期，期间不检测拔线
                port_ok = true;
            } else {
                for (int attempt = 0; attempt < 3 && !port_ok; attempt++) {
                    if (s_port_mode == 1) adb_host_usb_mode(); else adb_host_tcpip(5555);
                    /* 启动端口：tcpip 发出后主动断开 USB 侧会话，防止 adbd 重启期间自动重连触发二次 RSA 弹窗
                       关闭端口：不 reset，usb: 切换由 adbd 自行完成，保持 USB 会话用于验证后退出 */
                    if (s_port_mode != 1) adb_host_reset_session();
                    vTaskDelay(pdMS_TO_TICKS(2000)); // adbd 重启稳定期
                    ssd1306_clear();
                    ssd1306_draw_str(0, 0, "Verifying...");
                    ssd1306_draw_str(0, 16, ip_buf);
                    char abuf[12]; snprintf(abuf, sizeof(abuf), "Try %d/3", attempt + 1);
                    ssd1306_draw_str(0, 32, abuf);
                    ssd1306_update();
                    if (strlen(ip_buf) > 6) {
                        int pr = tcp_port_probe3(ip_buf, 5555, 2000);
                        /* 【探测修复】启动端口：探到 2(端口开) 算成功；
                           关闭端口：安卓关端口后静默丢包返回 0，不回 RST(1)，
                           所以只要不是 2(端口还开着) 就算关闭成功。 */
                        if (s_port_mode == 1) { port_ok = (pr != 2); }
                        else { port_ok = (pr == 2); }
                    }
                    if (!port_ok && attempt < 2) {
                        // 验证失败：等 USB 会话重新就绪后重发命令（手机仍插着）
                        ssd1306_clear(); ssd1306_draw_str(0, 0, "Retry command..."); ssd1306_update();
                        if (!wait_session_ready(10000)) break; // 会话回不来（如已拔线）直接放弃
                    }
                }
            }
            if (!port_ok) {
                // 3 次失败（或会话丢失）：提示错误，长按退出回端口启停菜单
                ssd1306_clear();
                ssd1306_draw_str(0, 8, "Failed 3 tries");
                ssd1306_draw_str(0, 32, "Hold: back");
                ssd1306_update();
                while (btn_get_event() != BTN_EVT_LONG) { vTaskDelay(pdMS_TO_TICKS(50)); }
                s_bootstrap_mode = false; s_cmd_sent = false; s_port_mode = -1;
                s_state = STATE_PORT_MENU; s_dirty = true; return;
            }
            s_cmd_sent = true;
            
            ssd1306_clear();
            if (s_port_mode != 1) {
                ssd1306_draw_cn(0, 0, 0x542F); ssd1306_draw_cn(16, 0, 0x52A8); ssd1306_draw_cn(32, 0, 0x7AEF); ssd1306_draw_cn(48, 0, 0x53E3);
            } else {
                ssd1306_draw_cn(0, 0, 0x5173); ssd1306_draw_cn(16, 0, 0x95ED); ssd1306_draw_cn(32, 0, 0x7AEF); ssd1306_draw_cn(48, 0, 0x53E3);
            }
            ssd1306_draw_str(0, 20, ip_buf); ssd1306_draw_str(0, 32, "Remove USB!"); ssd1306_update();
        } else {
            if (!adb_host_is_usb_plugged()) {
                // 发现可能掉线，进行 0.5 秒（500ms）的防抖确认
                vTaskDelay(pdMS_TO_TICKS(500));
                if (!adb_host_is_usb_plugged()) {
                    ESP_LOGI(TAG, "USB physically removed. Resetting...");
                    adb_tcp_stop();
                    adb_host_reset_session();
                    s_bootstrap_mode = false; s_cmd_sent = false;
                    /* 端口启停拔线后回无线调试子菜单（端口启停项）；
                       有线连接设备拔线已由全局拦截处理，此处兜底回无线子菜单 */
                    s_state = STATE_WIRE_MENU;
                    if (s_port_mode >= 0) s_wire_menu_sel = 1;
                    s_ap_started = false; s_usb_started = false; s_scan_started = false; s_dirty = true; return;
                }
            }
        }

        if (ev == BTN_EVT_LONG) { s_bootstrap_mode = false; s_cmd_sent = false; s_state = STATE_MENU; s_dirty = true; return; }
        return;
    }

    if (ev == BTN_EVT_LONG) { s_state = STATE_MENU; s_dirty = true; return; }
    if (ev == BTN_EVT_SHORT) {
        static char cmd[2048];
        if (nvs_cmd_load(cmd, sizeof(cmd)) == ESP_OK && !s_cmd_running) {
            // 【性能修复】命令扔进独立任务异步执行，UI 立刻显示 OK，不再卡 Running。
            // 命令内容拷到静态缓冲区里，异步任务使用；任务结束前禁止再次触发。
            memcpy(s_cmd_buf, cmd, sizeof(s_cmd_buf));
            s_cmd_running = true;
            xTaskCreatePinnedToCore(cmd_exec_task, "cmd_exec", 4096, NULL, 5, NULL, 1); /* 【v64】钉Core 1 */
        } else if (nvs_cmd_load(cmd, sizeof(cmd)) != ESP_OK) {
            /* 【v68】命令未配置时给用户明确反馈，不再静默无响应 */
            ssd1306_clear();
            ssd1306_draw_cn(0, 0, 0x672A); ssd1306_draw_cn(16, 0, 0x914D);  /* 未配 */
            ssd1306_draw_cn(32, 0, 0x7F6E); ssd1306_draw_cn(48, 0, 0x547D); /* 置命 */
            ssd1306_draw_cn(64, 0, 0x4EE4);                                  /* 令 */
            ssd1306_draw_str(0, 24, "Please config via");
            ssd1306_draw_str(0, 40, "wireless first");
            ssd1306_update();
            vTaskDelay(pdMS_TO_TICKS(2000));
            s_dirty = true;
        }
    }
    /* 【行为修正】命令执行期间：显示 Running 并立即返回，不阻塞状态机、不重复重绘 */
    if (s_cmd_running) {
        if (!s_running_drawn) {
            ssd1306_clear(); ssd1306_draw_str(0, 0, "Running..."); ssd1306_update();
            s_running_drawn = true;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        return;
    }
    /* 【行为修正】只有命令真正执行完成（开发板已把命令发到手机端并收到回应）后，才显示大字 OK */
    if (s_cmd_ok_pending) {
        s_cmd_ok_pending = false;
        s_running_drawn = false;
        ssd1306_clear();
        ssd1306_draw_str_big_ascii(42, 16, "OK", 4);
        ssd1306_update();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x5DF2); ssd1306_draw_cn(16, 0, 0x8FDE); ssd1306_draw_cn(32, 0, 0x63A5);
    ssd1306_draw_str(0, 16, "IP: USB"); ssd1306_draw_str(0, 32, "BOOT: Run"); ssd1306_update();
}

static void handle_config_cmd(void) {
    if (!s_ap_started) { wifi_ap_start(); http_server_start(); s_ap_started = true; }
    ssd1306_clear(); ssd1306_draw_str(0, 0, "AP: 192.168.4.1"); ssd1306_draw_str(0, 16, "PASS: 12345678");
    ssd1306_draw_str(0, 32, "Open web to edit"); ssd1306_draw_cn(0, 48, 0x8FD4); ssd1306_draw_cn(16, 48, 0x56DE); ssd1306_update();
    while (1) {
        if (btn_get_event() == BTN_EVT_LONG) {
            /* 【热点修复】退出配置命令页自动关掉热点，不留残留 */
            if (wifi_ap_is_started()) { wifi_ap_stop(); }
            s_ap_started = false;
            s_state = STATE_MENU; s_dirty = true; return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* 【v66】密钥看门狗：每3秒检查一次，30秒无人领密钥就停服清文件不留痕迹；再次领取自动复活 */
static void fs_key_guard_task(void *arg) {
    bool stopped = false;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(3000));
        if (fs_key_server_should_run()) {
            if (stopped) { file_server_restart(); stopped = false; }
        } else {
            if (!stopped) {
                file_server_stop_and_purge();
                fs_key_notify_timeout();
                stopped = true;
            }
        }
    }
}

/* 板载 WS2812 RGB 灯：YD-ESP32-S3 v1.4 数据脚 GPIO48（部分 v1.1 兼容板是 GPIO38）。
 * 上电时数据脚悬空会让 WS2812 随机亮；这里在 app_main 一开始就把它拉低并保持，
 * WS2812 收到 >50us 低电平后复位，显示黑色。UART0 在 GPIO43/44，和 RGB 数据脚不是同一根线。 */
static void board_rgb_led_off(void) {
    const int pins[] = {48, 38};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        gpio_reset_pin((gpio_num_t)pins[i]);
        gpio_set_direction((gpio_num_t)pins[i], GPIO_MODE_OUTPUT);
        gpio_set_level((gpio_num_t)pins[i], 0);
    }
}

/* COM（USB-UART）口是否有 5V：需要外部 22k/33k 分压接到 GPIO18。
 * GPIO18 打开内部上拉：没有接分压时读到高，不会误报；接了之后 COM 没电读到低。 */
static void board_com_vbus_sense_init(void) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << 18),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

static bool board_com_vbus_present(void) {
    return gpio_get_level(GPIO_NUM_18) != 0;
}

/* COM 口没电（供电来自原生 USB 或 5V 脚）时提示换到串口。
 * 一直提示到 COM 口插上，最长 8 秒；没有接分压时不会触发。 */
static void board_show_power_warning(void) {
    if (board_com_vbus_present()) return;
    ssd1306_clear();
    ssd1306_draw_cn(40, 8, 0x8BF7);   /* 请 */
    ssd1306_draw_cn(56, 8, 0x63D2);   /* 插 */
    ssd1306_draw_cn(72, 8, 0x7EBF);   /* 线 */
    ssd1306_draw_str(28, 38, "USE COM PORT");
    ssd1306_update();
    for (int i = 0; i < 80; i++) {
        if (board_com_vbus_present()) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void) {
    board_rgb_led_off();
    board_com_vbus_sense_init();
    /* 【PSRAM 探测】启动即记录内部 SRAM 与 PSRAM 的可用情况，供日志分析 */
    ESP_LOGI(TAG, "MEM_PROBE internal_total=%u internal_free=%u internal_largest=%u",
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#if CONFIG_SPIRAM
    extern size_t esp_psram_get_size(void);
    ESP_LOGI(TAG, "MEM_PROBE psram_size=%u psram_total=%u psram_free=%u psram_largest=%u",
             (unsigned)esp_psram_get_size(),
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#else
    ESP_LOGI(TAG, "MEM_PROBE psram: SPIRAM disabled in sdkconfig");
#endif
    /* 尽早初始化 OLED 并显示开机画面：此后的 NVS/crypto/网络初始化期间屏幕都保持启动图，
       不再让未初始化的花屏持续到主菜单。 */
    esp_task_wdt_deinit();
    ssd1306_init();
    ssd1306_boot_splash();
    nvs_cmd_init(); log_buffer_init(); syslog_init(); btn_init();
    /* 【彩蛋】没有密钥或密钥长度/位数不对：先双核生成密钥并播放动画，再继续启动 */
    if (!adb_crypto_has_valid_key()) {
        ESP_LOGW(TAG, "ADB key missing or invalid, generating key with easter egg before boot");
        bool key_ok = run_keygen_easter_egg(true);
        ssd1306_clear();
        if (key_ok) { ssd1306_draw_cn(0, 16, 0x5B8C); ssd1306_draw_cn(16, 16, 0x6210); }
        else ssd1306_draw_str(0, 0, "KEY GEN FAILED");
        ssd1306_update();
        vTaskDelay(pdMS_TO_TICKS(1200));
    }
    /* 【v74】lwIP/网络栈必须先初始化：否则file_server_start调socket时
       tcpip线程的mbox未创建，直接assert崩溃（Invalid mbox）→反复重启→屏幕花屏。
       注意：这里不能调esp_event_loop_create_default()——wifi_init_netif()里
       还有一次ESP_ERROR_CHECK(esp_event_loop_create_default())，重复创建返回
       ESP_ERR_INVALID_STATE会直接abort，表现为进无线调试闪一下就回菜单 */
    ESP_ERROR_CHECK(esp_netif_init());
    fs_key_init();              /* 【v66】密钥系统初始化，生成首个密钥 */
    fs_key_start_rotate_task(); /* 【v66】每30秒轮换密钥（Core 1） */
    file_server_start();        /* 【v65】启动8081端口文件中转服务器（Core 0） */
    xTaskCreatePinnedToCore(fs_key_guard_task, "fs_key_guard", 4096, NULL, 3, NULL, 1); /* 【v66】看门狗 */
    ESP_LOGI(TAG, "=== adb_remote_v2 boot ===");
    uart_console_start(); /* 【临时】串口控制台，交付前验证用 */
    phone_helper_start(); /* helper APK 心跳保活/清理 */
    health_server_start(); /* 独立 8082 健康服务（Web 核，不占 ADB 锁） */

    /* 初始化完成：机器人从左侧走进来吞掉屏幕中央的文字，然后进入主菜单。
       动画故意放在所有初始化之后、主循环之前，启动期间用户先看到中间那行字。 */
    ssd1306_boot_animation();
    board_show_power_warning();

    /* 【v67】REPL命令（运行在独立任务）通过此变量请求主循环改状态。
       必须在 g_app_state=s_state 之前处理，否则会被旧 s_state 覆盖。 */
    extern volatile int g_console_goto_req;

    while (1) {
        if (g_console_goto_req >= 0) {
            int req = g_console_goto_req;
            g_console_goto_req = -1;
            s_state = (sys_state_t)req;
            s_dirty = true;
        }
        g_app_state = s_state;

        // 【核心修复】全局拦截：如果在已连接状态下发现 USB 拔出，强制退回等待连接页面。
        // 不重新初始化 USB host（保持 s_usb_started=true），直接绘制等待连接画面。
        if (s_state == STATE_USB_READY && !s_bootstrap_mode && !adb_host_is_usb_plugged()) {
            ESP_LOGI(TAG, "USB Cable removed! Returning to USB Wait.");
            adb_host_reset_session();
            s_usb_started = true; // 保持已初始化，跳过 Initializing 画面
            s_state = STATE_USB_WAIT;
            s_dirty = false;
            ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x7B49); ssd1306_draw_cn(16, 0, 0x5F85); ssd1306_draw_cn(32, 0, 0x8FDE); ssd1306_draw_cn(48, 0, 0x63A5);
            ssd1306_draw_str(0, 20, "Plug USB phone"); ssd1306_update();
        }

        // 检测网页端是否要求 USB 绑定
        if (s_web_usb_bind_req) {
            s_web_usb_bind_req = false;
            s_state = STATE_USB_WAIT;
            s_usb_started = false;
            s_bootstrap_mode = true;
            s_cmd_sent = false;
            s_dirty = true;
        }

        // 检测网页端是否已经悄悄连上了新设备，同步屏幕状态
        if (adb_tcp_is_ready() && s_state != STATE_WLAN_CONNECTED && s_state != STATE_USB_WAIT && s_state != STATE_USB_READY) {
            s_state = STATE_WLAN_CONNECTED;
            s_bootstrap_mode = true;
            s_dirty = true;
        }

        /* 无线 ADB 连上后立即后台准备手机端 helper（安装包/守护进程），文件管理器成为标配 */
        if (adb_tcp_is_ready() && s_state == STATE_WLAN_CONNECTED) {
            if (!s_phone_auto_kicked) { s_phone_auto_kicked = true; phone_srv_auto_deploy(); }
        } else if (!adb_tcp_is_ready()) {
            s_phone_auto_kicked = false;
        }

        if (s_dirty) { 
            s_dirty = false; 
            if (s_state == STATE_MENU) draw_menu();
            else if (s_state == STATE_USB_MENU) draw_usb_menu();
            else if (s_state == STATE_WIRE_MENU) draw_wire_menu();
            else if (s_state == STATE_PORT_MENU) draw_port_menu();
            else if (s_state == STATE_PORT_CONFIRM) draw_port_confirm();
            else if (s_state == STATE_WLAN_SCAN) draw_scan_list();
            else if (s_state == STATE_RESET_MENU) draw_reset_menu();
        }
        
        switch (s_state) {
            case STATE_MENU:      handle_menu(); break;
            case STATE_USB_MENU:   handle_usb_menu(); break;
            case STATE_WIRE_MENU:  handle_wire_menu(); break;
            case STATE_WLAN_CHECK: handle_wlan_check(); break;
            case STATE_PORT_MENU:  handle_port_menu(); break;
            case STATE_PORT_PRE_CHECK: handle_port_pre_check(); break;
            case STATE_PORT_CONFIRM: handle_port_confirm(); break;
            case STATE_PORT_EXEC:  handle_port_exec(); break;
            case STATE_RESET_MENU: handle_reset_menu(); break;
            case STATE_USB_WAIT:  handle_usb_wait(); break;
            case STATE_USB_READY: handle_usb_ready(); break;
            case STATE_CONFIG_CMD: handle_config_cmd(); break;
            
            case STATE_WLAN_DEBUG:
                if (!s_ap_started) {
                    ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x8FDE); ssd1306_draw_cn(16, 0, 0x63A5);
                    ssd1306_draw_str(0, 20, "WiFi Router..."); ssd1306_update();
                    if (wifi_sta_connect()) { 
                        http_server_start(); 
                        char sn[64] = {0};
                        if (nvs_load_target_sn(sn, sizeof(sn)) == ESP_OK && strlen(sn) > 0) {
                            // 有记忆，启动后台监听，进入静默等待状态
                            auto_discover_start();
                            s_state = STATE_WLAN_AUTO_WAIT;
                        } else {
                            // 没记忆，走传统扫描
                            s_state = STATE_WLAN_SCAN;
                        }
                    } else {
                        s_state = STATE_WLAN_AP_CONFIG;
                    }
                    s_dirty = true;
                }
                break;

            case STATE_WLAN_AP_CONFIG:
                if (!s_ap_started) { wifi_ap_start(); http_server_start(); s_ap_started = true; }
                ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x914D); ssd1306_draw_cn(16, 0, 0x7F6E);
                ssd1306_draw_str(0, 20, "AP: ESP32-ADB"); ssd1306_draw_str(0, 32, "192.168.4.1");
                ssd1306_draw_cn(0, 48, 0x8FD4); ssd1306_draw_cn(16, 48, 0x56DE); ssd1306_update();
                if (btn_get_event() == BTN_EVT_LONG) {
                    /* 【热点修复】退出配置页关掉热点，并始终复位本页启动标志 */
                    if (wifi_ap_is_started()) { wifi_ap_stop(); }
                    s_ap_started = false;
                    s_state = STATE_MENU; s_dirty = true;
                }
                break;

            case STATE_WLAN_AUTO_WAIT:
            {
                ssd1306_clear(); 
                ssd1306_draw_str(0, 0, "Auto Search"); 
                ssd1306_draw_str(0, 16, "Waiting for SN...");
                // 既然要显示设备 IP，如果已经连上了，就切到 CONNECTED 去显示
                if (adb_tcp_is_ready()) {
                    s_state = STATE_WLAN_CONNECTED; 
                    s_bootstrap_mode = true; // 欺骗一下状态机，让它直接显示双 IP
                    s_dirty = true;
                }
                if (btn_get_event() == BTN_EVT_LONG) {
                    // 长按强制打断自动寻找，转人工扫描
                    auto_discover_stop(); 
                    s_state = STATE_WLAN_SCAN; 
                    s_scan_started = false; 
                    s_dirty = true;
                }
                ssd1306_update();
                break;
            }
            case STATE_WLAN_SCAN:
                if (!s_scan_started) {
                    lan_scan_start_async(); s_scan_started = true;
                    ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x626B); ssd1306_draw_cn(16, 0, 0x63CF);
                    ssd1306_draw_str(0, 20, "Scanning..."); ssd1306_update();
                }
                if (lan_scan_is_done()) {
                    if (lan_scan_get_count() > 0) { s_state = STATE_WLAN_SELECT; s_select_idx = 0; s_dirty = true; }
                    else {
                        ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x672A); ssd1306_draw_cn(16, 0, 0x53D1); ssd1306_draw_cn(32, 0, 0x73B0);
                        ssd1306_draw_str(0, 20, "BOOT: Rescan"); ssd1306_draw_str(0, 32, "Hold: USB Act.");
                        ssd1306_draw_cn(0, 48, 0x8FD4); ssd1306_draw_cn(16, 48, 0x56DE); ssd1306_update();
                        static btn_event_t ev = BTN_EVT_NONE; ev = btn_get_event();
                        if (ev == BTN_EVT_SHORT) s_scan_started = false; 
                        else if (ev == BTN_EVT_LONG) { s_state = STATE_USB_WAIT; s_usb_started = false; s_bootstrap_mode = true; s_cmd_sent = false; s_dirty = true; }
                    }
                }
                break;

            case STATE_WLAN_SELECT:
            {
                ssd1306_clear(); int count = lan_scan_get_count();
                if (count <= 0) { s_state = STATE_WLAN_SCAN; s_scan_started = false; s_dirty = true; break; }
                if (s_select_idx >= count) s_select_idx = 0;
                ssd1306_draw_cn(0, 0, 0x8BBE); ssd1306_draw_cn(16, 0, 0x5907);
                char pg[32]; snprintf(pg, sizeof(pg), "%d/%d", s_select_idx + 1, count);
                ssd1306_draw_str(98, 0, pg);
                /* 多设备时滚动窗口，一屏 3 台，箭头跟随选中项 */
                int start = 0;
                if (s_select_idx >= 3) start = s_select_idx - 2;
                if (start + 3 > count) start = count - 3;
                if (start < 0) start = 0;
                for (int i = 0; i < 3 && start + i < count; i++) {
                    int idx = start + i;
                    char ip[20]; lan_scan_get_ip(idx, ip, sizeof(ip));
                    char line[32]; snprintf(line, sizeof(line), "%s%s", (idx == s_select_idx) ? ">" : " ", ip);
                    ssd1306_draw_str(0, 20 + i * 16, line);
                }
                ssd1306_update();
                btn_event_t ev = btn_get_event();
                if (ev == BTN_EVT_SHORT) s_select_idx = (s_select_idx + 1) % count;
                else if (ev == BTN_EVT_LONG) { s_state = STATE_WLAN_CONNECTED; s_dirty = true; }
                break;
            }

            case STATE_WLAN_CONNECTED:
            {
                char target_ip[20] = {0};
                if (adb_tcp_is_ready()) {
                    strncpy(target_ip, adb_tcp_get_current_ip(), sizeof(target_ip)-1);
                } else {
                    // 如果是本地按键选中进入的，还没连上，就从扫描列表里取 IP
                    lan_scan_get_ip(s_select_idx, target_ip, sizeof(target_ip));
                }
                
                if (!s_bootstrap_mode) { 
                    ssd1306_clear(); ssd1306_draw_cn(0, 0, 0x8FDE); ssd1306_draw_cn(16, 0, 0x63A5);
                    ssd1306_draw_str(0, 20, "Connecting..."); ssd1306_update();
                    if (adb_tcp_start(target_ip, 5555) == ESP_OK) s_bootstrap_mode = true;
                    else {
                        ssd1306_clear(); ssd1306_draw_str(0, 0, "Connect Failed"); ssd1306_update();
                        vTaskDelay(pdMS_TO_TICKS(2000)); s_state = STATE_MENU; s_dirty = true; break;
                    }
                }
                if (adb_tcp_is_ready()) {
                    strncpy(s_tcp_last_ip, adb_tcp_get_current_ip(), sizeof(s_tcp_last_ip) - 1);
                    s_tcp_retry = 0;
                    /* 掉网时 event bit 可能还保持“已连接”；用独立 TCP 5555 探测手机是否可达。
                       不能用 shell 探测抢同一个 ADB 会话，否则会和 push/sync 交错把连接打坏。 */
                    uint32_t probe_now = (uint32_t)esp_log_timestamp();
                    if ((uint32_t)(probe_now - s_last_adb_probe) >= 1500) {
                        s_last_adb_probe = probe_now;
                        int pr2 = tcp_port_probe3(adb_tcp_get_current_ip(), 5555, 800);
                        if (pr2 != 2) {
                            s_adb_probe_fail++;
                            ESP_LOGW(TAG, "TCP 5555 probe failed %d/2", s_adb_probe_fail);
                            if (s_adb_probe_fail >= 2) {
                                ESP_LOGW(TAG, "ADB link lost, return to scan");
                                s_adb_probe_fail = 0;
                                adb_tcp_stop();
                                s_bootstrap_mode = false;
                                s_tcp_retry = 0;
                                s_state = STATE_WLAN_SCAN;
                                s_scan_started = false;
                                s_dirty = true;
                                break;
                            }
                        } else {
                            s_adb_probe_fail = 0;
                        }
                    }
                    char local_ip[20] = {0};
                    wifi_get_ip_str(local_ip, sizeof(local_ip));
                    ssd1306_clear(); 
                    ssd1306_draw_cn(0, 0, 0x5DF2); ssd1306_draw_cn(16, 0, 0x8FDE); ssd1306_draw_cn(32, 0, 0x63A5);
                    ssd1306_draw_str(0, 16, "P:"); ssd1306_draw_str(18, 16, adb_tcp_get_current_ip());
                    ssd1306_draw_str(0, 32, "E:"); ssd1306_draw_str(18, 32, local_ip);
                    ssd1306_draw_cn(0, 48, 0x8FD4); ssd1306_draw_cn(16, 48, 0x56DE); ssd1306_update();
                } else {
                    /* 无线断线：优先自动重连上次的 IP，连续失败才退回扫描，避免一抖就掉线 */
                    if (strlen(s_tcp_last_ip) >= 7 && s_tcp_retry < 8) {
                        s_tcp_retry++;
                        ESP_LOGW(TAG, "TCP lost, reconnect %d/8 -> %s", s_tcp_retry, s_tcp_last_ip);
                        ssd1306_clear();
                        ssd1306_draw_str(0, 0, "Reconnecting...");
                        ssd1306_draw_str(0, 16, s_tcp_last_ip);
                        ssd1306_update();
                        adb_tcp_stop();
                        vTaskDelay(pdMS_TO_TICKS(800));
                        if (adb_tcp_start(s_tcp_last_ip, 5555) == ESP_OK) {
                            s_bootstrap_mode = true;
                            s_tcp_retry = 0;
                            s_dirty = true;
                        }
                        break;
                    }
                    ESP_LOGW(TAG, "TCP Connection lost after retries, returning to scan");
                    s_tcp_retry = 0;
                    adb_tcp_stop(); s_bootstrap_mode = false; s_state = STATE_WLAN_SCAN; s_scan_started = false; s_dirty = true; break;
                }
                    
                    static btn_event_t ev = BTN_EVT_NONE; ev = btn_get_event();
                    if (ev == BTN_EVT_SHORT) {
                        static char cmd[2048];
                        if (nvs_cmd_load(cmd, sizeof(cmd)) == ESP_OK && !s_cmd_running) {
                            memcpy(s_cmd_buf, cmd, sizeof(s_cmd_buf));
                            s_cmd_running = true;
                            xTaskCreatePinnedToCore(cmd_exec_task, "cmd_exec", 4096, NULL, 5, NULL, 1); /* 【v64】钉Core 1 */
                        }
                    } else if (ev == BTN_EVT_LONG) {
                        phone_helper_uninstall(); /* 退出无线调试时静默删除手机 helper APK */
                        adb_tcp_stop(); 
                        auto_discover_stop();
                        s_bootstrap_mode = false; 
                        s_state = STATE_MENU; 
                        s_dirty = true;
                    }
                }
                break;
            }
        /* 【修复】while(1) 的右括号原来错放在这里，导致 uart_console_tick/vTaskDelay 在循环外不可达：
           主循环满速自旋、串口队列永远不处理。这里只关闭 switch，循环继续到 vTaskDelay 之后再结束。 */
        uart_console_tick(); /* 【临时】执行串口控制台挂起的命令 */
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* 【临时】串口控制台命令执行：由 uart_console_tick() 在主循环上下文调用，避免并发改状态机 */
void console_exec(int cmd, const char *arg) {
    switch (cmd) {
        case 1: { /* goto <state> */
            int st = atoi(arg);
            if (st >= 0 && st <= 17) { s_state = (sys_state_t)st; s_dirty = true; printf("GOTO state=%d\r\n", st); }
            else printf("ERR bad state %d\r\n", st);
            break;
        }
        case 2: { /* menu <sel> */
            int sel = atoi(arg);
            if (sel >= 0 && sel <= 2) { s_menu_sel = sel; s_state = STATE_MENU; s_dirty = true; printf("MENU sel=%d\r\n", sel); }
            else printf("ERR bad menu %d\r\n", sel);
            break;
        }
        case 3: /* wlan */
            s_state = STATE_WLAN_DEBUG; s_dirty = true;
            printf("WLAN_DEBUG entered\r\n");
            break;
        case 4: /* usb */
            s_state = STATE_USB_MENU; s_usb_menu_sel = 0; s_dirty = true;
            printf("USB_MENU entered\r\n");
            break;
        case 5: { /* run <shellcmd> */
            int rc = system(arg);
            printf("RUN rc=%d\r\n", rc);
            break;
        }
        case 6: { /* tcp <ip> */
            esp_err_t r = adb_tcp_start(arg, 5555);
            printf("TCP_START ip=%s rc=%d\r\n", arg, (int)r);
            break;
        }
        case 7: /* egg */
            printf("EGG playing...\r\n");
            badapple_play();
            printf("EGG done\r\n");
            break;
        case 8: /* ap */
            wifi_ap_start();
            printf("AP started\r\n");
            break;
        default:
            printf("ERR unknown\r\n");
    }
}
