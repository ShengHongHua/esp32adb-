#pragma once
#include <stdint.h>
#include <stddef.h>
void ssd1306_init(void);
void ssd1306_clear(void);
void ssd1306_draw_str(uint8_t x, uint8_t y, const char *str);       // 原生 5x7 小字 + 中文
void ssd1306_draw_str_big(uint8_t x, uint8_t y, const char *str);   // 16x16 大字（用于菜单）
void ssd1306_draw_str_big_ascii(uint8_t x, uint8_t y, const char *str, uint8_t scale); // 放大加粗 ASCII
void ssd1306_draw_back_arrow(uint8_t selected); // 右下角返回箭头
void ssd1306_draw_cn(uint8_t x, uint8_t y, uint16_t unicode);
void ssd1306_update(void);
void ssd1306_write_raw(const uint8_t *data, size_t len); // 【Bad Apple】直接写入原始帧数据
void ssd1306_boot_splash(void); // 开机启动画面（屏幕中央 ADB DEBUGGER）
void ssd1306_boot_animation(void); // 初始化完成后：机器人走进来吞掉文字
void ssd1306_update_pages(int first, int last); // 只刷新指定页（开机动画用）
