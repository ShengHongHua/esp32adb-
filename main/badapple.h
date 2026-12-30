#pragma once
#include <stdbool.h>

/* 【Bad Apple 彩蛋】播放 media 分区里编码好的 Bad Apple 视频。
   返回值：true=用户长按跳过；false=完整播完或无资源（立即返回）。 */
bool badapple_play(void);
