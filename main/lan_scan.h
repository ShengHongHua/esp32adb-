#pragma once
#include <stdbool.h>
#include <stdint.h>

void lan_scan_start_async(void);
bool lan_scan_is_done(void);
int  lan_scan_get_count(void);
void lan_scan_get_ip(int index, char *ip_out, int max_len);
