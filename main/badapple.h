#pragma once
#include <stdbool.h>

/* 【Bad Apple 彩蛋】播放 media 分区里编码好的 Bad Apple 视频（单次，长按可跳过）。
   返回值：true=用户长按跳过；false=完整播完或无资源（立即返回）。 */
bool badapple_play(void);

/* 【双核彩蛋】循环播放动画，直到 *stop 为真或出错；*stop 为真时退出。
   当 *show_arrow 为真时，每帧右下角叠加返回箭头。不读取按键，由调用方处理。
   返回值：true=被 stop 停止；false=初始化失败或播放出错。 */
bool badapple_play_loop(volatile bool *stop, volatile bool *show_arrow);
