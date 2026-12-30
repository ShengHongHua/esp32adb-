/* 【临时】esp_console REPL 串口控制台：交付前远程验证各功能。
   基于 ESP-IDF 原生 REPL 框架，走 UART0 stdio（CH9102桥接→/dev/ttyACM0）。
   sdkconfig 用 CONFIG_ESP_CONSOLE_UART_DEFAULT=y，
   REPL 的输入输出与 printf/ESP_LOG 全部经由 stdio 走 UART0。
   只读类命令（status/fskey/key）在 REPL 任务直接执行；
   会改状态机的命令排队，由 main.c 的 uart_console_tick 在主循环上下文执行。 */
#include "uart_console.h"
#include "esp_console.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "adb_host.h"
#include "wifi_ap.h"
#include "fs_key.h"
#include "btn.h"

extern int g_app_state;
extern void console_exec(int cmd, const char *arg);

/* 【v67修复】REPL运行在独立任务，不能直接改s_state（它在main.c是static）。
   通过全局请求变量通知主循环，主循环在 g_app_state=s_state 之前消费它。 */
volatile int g_console_goto_req = -1;

static volatile int s_req_cmd = 0;
static char s_req_arg[128];
static volatile int s_req_ready = 0;

static const char *state_name(int st) {
    switch (st) {
        case 0: return "MENU";           case 1: return "USB_WAIT";
        case 2: return "USB_READY";       case 3: return "CONFIG_CMD";
        case 4: return "WLAN_DEBUG";      case 5: return "WLAN_AP_CONFIG";
        case 6: return "WLAN_SCAN";       case 7: return "WLAN_SELECT";
        case 8: return "WLAN_CONNECTED";  case 9: return "RESET_MENU";
        case 10: return "WLAN_AUTO_WAIT"; case 11: return "USB_MENU";
        case 12: return "PORT_MENU";      case 13: return "PORT_EXEC";
        case 14: return "WIRE_MENU";      case 15: return "WLAN_CHECK";
        case 16: return "PORT_PRE_CHECK"; case 17: return "PORT_CONFIRM";
        default: return "?";
    }
}

static int cmd_status(int argc, char **argv) {
    char ip[20] = {0};
    wifi_get_ip_str(ip, sizeof(ip));
    printf("state=%d(%s) usb=%d tcp=%d ip=%s key=%s heap=%u\r\n",
           g_app_state, state_name(g_app_state),
           adb_host_is_usb_plugged() ? 1 : 0,
           adb_tcp_is_ready() ? 1 : 0,
           ip[0] ? ip : "-",
           fs_key_current(),
           (unsigned)esp_get_free_heap_size());
    return 0;
}

static int cmd_fskey(int argc, char **argv) {
    fs_key_mark_fetched();
    printf("FSKEY=%s\r\n", fs_key_current());
    return 0;
}

static int cmd_key(int argc, char **argv) {
    if (argc < 2) { printf("usage: key <s|l>\r\n"); return 1; }
    if (argv[1][0] == 's') btn_inject(BTN_EVT_SHORT);
    else if (argv[1][0] == 'l') btn_inject(BTN_EVT_LONG);
    else { printf("usage: key <s|l>\r\n"); return 1; }
    printf("KEY_INJECTED\r\n");
    return 0;
}

/* 排队到主循环执行的命令。cmd 编号与 console_exec 对应：
   1=goto 2=menu 3=wlan 4=usb 5=run 6=tcp 7=egg 8=ap */
static int queue_cmd(int cmd, const char *arg) {
    if (s_req_ready) { printf("BUSY\r\n"); return 0; } /* 返回0避免REPL报ERROR */
    s_req_cmd = cmd;
    if (arg) { strncpy(s_req_arg, arg, sizeof(s_req_arg) - 1); s_req_arg[sizeof(s_req_arg) - 1] = 0; }
    else s_req_arg[0] = 0;
    s_req_ready = 1;
    printf("QUEUED\r\n");
    return 0;
}

static int cmd_goto(int argc, char **argv) {
    if (argc < 2) { printf("usage: goto <0-17>\r\n"); return 1; }
    int st = atoi(argv[1]);
    if (st >= 0 && st <= 17) {
        g_console_goto_req = st;
        g_app_state = st; /* 立即更新让status读到 */
        printf("GOTO state=%d\r\n", st);
    } else {
        printf("ERR bad state %d\r\n", st);
    }
    return 0;
}
static int cmd_menu(int argc, char **argv) {
    if (argc < 2) { printf("usage: menu <0-2>\r\n"); return 1; }
    /* menu 需要改 s_menu_sel（static），仍走队列 */
    return queue_cmd(2, argv[1]);
}
static int cmd_wlan(int argc, char **argv) {
    g_console_goto_req = 4; /* STATE_WLAN_DEBUG */
    g_app_state = 4;
    printf("WLAN_DEBUG entered\r\n");
    return 0;
}
static int cmd_usb(int argc, char **argv) {
    g_console_goto_req = 11; /* STATE_USB_MENU */
    g_app_state = 11;
    printf("USB_MENU entered\r\n");
    return 0;
}
static int cmd_run(int argc, char **argv) {
    if (argc < 2) { printf("usage: run <shellcmd>\r\n"); return 1; }
    return queue_cmd(5, argv[1]);
}
static int cmd_tcp(int argc, char **argv) {
    if (argc < 2) { printf("usage: tcp <ip>\r\n"); return 1; }
    return queue_cmd(6, argv[1]);
}
static int cmd_egg(int argc, char **argv) { return queue_cmd(7, NULL); }
static int cmd_ap(int argc, char **argv)  { return queue_cmd(8, NULL); }

void uart_console_tick(void) {
    if (!s_req_ready) return;
    int cmd = s_req_cmd;
    char arg[128];
    memcpy(arg, s_req_arg, sizeof(arg));
    s_req_ready = 0;
    console_exec(cmd, arg);
}

void uart_console_start(void) {
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.task_stack_size = 4096;
    esp_console_repl_t *repl = NULL;

#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
    esp_console_dev_usb_serial_jtag_config_t dev_cfg = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&dev_cfg, &repl_cfg, &repl));
#else
    ESP_ERROR_CHECK(esp_console_new_repl_stdio(&repl_cfg, &repl));
#endif

    const esp_console_cmd_t cmds[] = {
        { .command = "status", .help = "show state/usb/tcp/ip/key/heap", .func = &cmd_status },
        { .command = "fskey",  .help = "fetch file-server key (marks fetched)", .func = &cmd_fskey },
        { .command = "key",    .help = "inject button event: key <s|l>", .func = &cmd_key },
        { .command = "goto",   .help = "jump to state: goto <0-17>", .func = &cmd_goto },
        { .command = "menu",   .help = "set menu selection: menu <0-2>", .func = &cmd_menu },
        { .command = "wlan",   .help = "enter WLAN_DEBUG state", .func = &cmd_wlan },
        { .command = "usb",    .help = "enter USB_MENU state", .func = &cmd_usb },
        { .command = "run",    .help = "run shell command: run <cmd>", .func = &cmd_run },
        { .command = "tcp",    .help = "start adb tcp: tcp <ip>", .func = &cmd_tcp },
        { .command = "egg",    .help = "play Bad Apple easter egg", .func = &cmd_egg },
        { .command = "ap",     .help = "start wifi AP", .func = &cmd_ap },
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }

    printf("=== adb_remote_v2 REPL console ready, type 'help' ===\r\n");
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
