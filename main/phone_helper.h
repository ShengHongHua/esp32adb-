#pragma once
#include <stdbool.h>
/* 手机端 helper APK 的心跳保活与清理 */
void phone_helper_start(void);
bool phone_helper_uninstall(void);
const char *phone_helper_current_key(void);
bool phone_helper_ping_now(void);
