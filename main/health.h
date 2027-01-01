#pragma once
/* 独立健康服务：固定端口 8082，不依赖 ADB 锁，也不走主 httpd 单任务 */
void health_server_start(void);
