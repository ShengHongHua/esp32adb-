#pragma once
#include <stdbool.h>
#include <stddef.h>

bool adb_tcp_connect(const char *ip, int port);
void adb_tcp_disconnect(void);
bool adb_tcp_is_connected(void);
int  adb_tcp_send(const void *data, int len);
int  adb_tcp_recv(void *buf, int len, int timeout_ms);
