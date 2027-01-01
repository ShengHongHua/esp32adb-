#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include "adb_tcp.h"

esp_err_t adb_host_start(void);
void adb_host_clear_suppress(void);
void adb_host_request_retry(void);
bool adb_host_is_connected(void);
esp_err_t adb_host_send_command(const char *shell_cmd);
esp_err_t adb_host_send_command_fast(const char *shell_cmd);
esp_err_t adb_host_tcpip(int port);
esp_err_t adb_host_usb_mode(void);
esp_err_t adb_host_get_ip(char *ip_out, size_t max_len);
esp_err_t adb_host_exec_cmd_capture(const char *cmd, char *out, size_t max_len);

/* 【网页Shell】流式执行ADB命令：每收到一块输出就调用回调，用于WebSocket实时推送 */
typedef void (*adb_shell_chunk_cb_t)(const uint8_t *data, size_t len, void *ctx);
esp_err_t adb_host_exec_cmd_stream(const char *cmd, adb_shell_chunk_cb_t cb, void *ctx);
esp_err_t adb_host_exec_cmd_stream_to(const char *cmd, adb_shell_chunk_cb_t cb, void *ctx, int recv_timeout_ms);
esp_err_t adb_host_probe(int timeout_ms);
esp_err_t adb_host_get_serial(char *sn_out, size_t max_len);
const char* adb_tcp_get_current_ip(void);

esp_err_t adb_tcp_start(const char *ip, int port);
void adb_tcp_stop(void);
bool adb_tcp_is_ready(void);

void adb_host_reset_session(void);
bool adb_host_is_usb_plugged(void);

/* 【v63】全局事务锁：单socket多任务并发时互斥，保证send+recv不被其他任务插入 */
void adb_host_lock(void);
void adb_host_unlock(void);

/* 【批次3-sync通道】通过 A_OPEN "sync:" 建立 ADB sync 子流，供 adb_sync.c 调用 */
esp_err_t adb_host_sync_open(void);
esp_err_t adb_host_sync_close(void);
esp_err_t adb_host_sync_write(const uint8_t *data, size_t len);
int adb_host_sync_read(uint8_t *buf, size_t max_len, int timeout_ms);

/* 【批次4-adb forward】专用转发流（独立 id 段） */
esp_err_t adb_host_forward_open(const char *service);
esp_err_t adb_host_forward_write(const uint8_t *data, size_t len);
int adb_host_forward_read(uint8_t *buf, size_t max_len, int timeout_ms);
void adb_host_forward_close(void);
