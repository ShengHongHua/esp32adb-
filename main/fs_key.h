#pragma once
#include <stdbool.h>

/* 【v66】文件服务器密钥管理
 * 开发板每30秒主动轮换密钥，前端和手机定时拉取。
 * 只有携带合法密钥的请求才能访问文件上传/下载。
 * 若30秒内无任何客户端拉取密钥，自动停止文件服务器并清除文件。 */

void fs_key_init(void);
bool fs_key_validate(const char *key);          /* 校验密钥是否在当前或上一轮有效 */
const char* fs_key_current(void);               /* 获取当前密钥（供 /api/fskey 返回） */
void fs_key_mark_fetched(void);                 /* 标记密钥已被领取，重置超时计时 */
bool fs_key_server_should_run(void);            /* 文件服务器是否应该保持运行 */
void fs_key_notify_timeout(void);               /* 通知密钥超时，触发清理 */
void fs_key_start_rotate_task(void);            /* 启动密钥轮换任务（Core 1） */
