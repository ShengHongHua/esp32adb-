#pragma once
/* 【临时】esp_console REPL串口控制台：交付前远程验证功能用。
   基于ESP-IDF原生REPL框架，走USB-Serial-JTAG（/dev/ttyACM0）。
   状态变更类命令通过队列排队到主循环执行，避免并发。 */
void uart_console_start(void);            /* app_main里调用一次，初始化REPL并启动 */
void uart_console_tick(void);             /* app_main主循环每圈调用，执行挂起的命令 */
