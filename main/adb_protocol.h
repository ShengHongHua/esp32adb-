#pragma once
#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint32_t command;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t data_length;
    uint32_t data_check;
    uint32_t magic;
} adb_msg_header_t;

#define A_CNXN  0x4e584e43
#define A_AUTH  0x48545541
#define A_OPEN  0x4e45504f
#define A_OKAY  0x59414b4f
#define A_CLSE  0x45534c43
#define A_WRTE  0x45545257

#define ADB_VERSION       0x01000001
/* 【v52】单条WRTE分块上限恢复到1MB。v52起sdkconfig已启用板载8MB Octal PSRAM，
   heap_caps_malloc(1MB, MALLOC_CAP_SPIRAM) 可正常分配，不再爆内部堆。
   部分Android adbd不遵守CNXN协商的maxdata，仍按自身上限发包，64KB会频繁丢包。 */
#define ADB_MAXDATA       0x00008000 /* 32KB：无 PSRAM 配置下不能分配 1MB */

#define ADB_AUTH_TOKEN          1
#define ADB_AUTH_SIGNATURE      2
#define ADB_AUTH_RSAPUBLICKEY   3
