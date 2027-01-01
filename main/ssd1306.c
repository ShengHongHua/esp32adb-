#include "ssd1306.h"
#include "font_chinese.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define I2C_SCL_IO    1
#define I2C_SDA_IO    2
#define SSD1306_ADDR  0x3C

static uint8_t s_addr = 0x3C;
static bool s_present = false;
static uint8_t buffer[1024];
/* 上一次真正写到屏幕的内容：静态画面每 50ms 重绘一次时不再重复走 I2C，
   避免旧 I2C 驱动在 WiFi 负载下 ISR 卡死触发中断看门狗（板子随机重启）。 */
static uint8_t sent_buffer[1024];

typedef struct { char c; uint8_t col[5]; } ascii_glyph_t;
static const ascii_glyph_t ascii_table[] = {
    {' ', {0,0,0,0,0}}, {'!', {0,0,0x5F,0,0}}, {'#', {0x14,0x7F,0x14,0x7F,0x14}},
    {'$', {0x24,0x2A,0x7F,0x2A,0x12}}, {'%', {0x23,0x13,0x08,0x64,0x62}}, {'&', {0x36,0x49,0x55,0x22,0x50}},
    {'(', {0,0x1C,0x22,0x41,0}}, {')', {0,0x41,0x22,0x1C,0}},
    {'*', {0x14,0x08,0x3E,0x08,0x14}}, {'+', {0x08,0x08,0x3E,0x08,0x08}}, {',', {0,0x50,0x30,0,0}},
    {'-', {0x08,0x08,0x08,0x08,0x08}}, {'.', {0,0x60,0x60,0,0}}, {'/', {0x20,0x10,0x08,0x04,0x02}},
    {'0', {0x3E,0x51,0x49,0x45,0x3E}}, {'1', {0,0x42,0x7F,0x40,0}}, {'2', {0x42,0x61,0x51,0x49,0x46}},
    {'3', {0x21,0x41,0x45,0x4B,0x31}}, {'4', {0x18,0x14,0x12,0x7F,0x10}}, {'5', {0x27,0x45,0x45,0x45,0x39}},
    {'6', {0x3C,0x4A,0x49,0x49,0x30}}, {'7', {0x01,0x71,0x09,0x05,0x03}}, {'8', {0x36,0x49,0x49,0x49,0x36}},
    {'9', {0x06,0x49,0x49,0x29,0x1E}}, {':', {0,0x36,0x36,0,0}}, {';', {0,0x56,0x36,0,0}},
    {'<', {0x08,0x14,0x22,0x41,0}}, {'=', {0x14,0x14,0x14,0x14,0x14}}, {'>', {0,0x41,0x22,0x14,0x08}},
    {'?', {0x02,0x01,0x51,0x09,0x06}}, {'@', {0x32,0x49,0x79,0x41,0x3E}},
    {'A', {0x7E,0x11,0x11,0x11,0x7E}}, {'B', {0x7F,0x49,0x49,0x49,0x36}}, {'C', {0x3E,0x41,0x41,0x41,0x22}},
    {'D', {0x7F,0x41,0x41,0x22,0x1C}}, {'E', {0x7F,0x49,0x49,0x49,0x41}}, {'F', {0x7F,0x09,0x09,0x09,0x01}},
    {'G', {0x3E,0x41,0x49,0x49,0x7A}}, {'H', {0x7F,0x08,0x08,0x08,0x7F}}, {'I', {0,0x41,0x7F,0x41,0}},
    {'J', {0x20,0x40,0x41,0x3F,0x01}}, {'K', {0x7F,0x08,0x14,0x22,0x41}}, {'L', {0x7F,0x40,0x40,0x40,0x40}},
    {'M', {0x7F,0x02,0x0C,0x02,0x7F}}, {'N', {0x7F,0x04,0x08,0x10,0x7F}}, {'O', {0x3E,0x41,0x41,0x41,0x3E}},
    {'P', {0x7F,0x09,0x09,0x09,0x06}}, {'Q', {0x3E,0x41,0x51,0x21,0x5E}}, {'R', {0x7F,0x09,0x19,0x29,0x46}},
    {'S', {0x46,0x49,0x49,0x49,0x31}}, {'T', {0x01,0x01,0x7F,0x01,0x01}}, {'U', {0x3F,0x40,0x40,0x40,0x3F}},
    {'V', {0x1F,0x20,0x40,0x20,0x1F}}, {'W', {0x7F,0x20,0x18,0x20,0x7F}}, {'X', {0x63,0x14,0x08,0x14,0x63}},
    {'Y', {0x03,0x04,0x78,0x04,0x03}}, {'Z', {0x61,0x51,0x49,0x45,0x43}},
    {'[', {0,0x7F,0x41,0x41,0}}, {']', {0,0x41,0x41,0x7F,0}},
    {'^', {0x04,0x02,0x01,0x02,0x04}}, {'_', {0x40,0x40,0x40,0x40,0x40}},
    {'a', {0x20,0x54,0x54,0x54,0x78}}, {'b', {0x7F,0x48,0x44,0x44,0x38}}, {'c', {0x38,0x44,0x44,0x44,0x20}},
    {'d', {0x38,0x44,0x44,0x48,0x7F}}, {'e', {0x38,0x54,0x54,0x54,0x18}}, {'f', {0x08,0x7E,0x09,0x01,0x02}},
    {'g', {0x0C,0x52,0x52,0x52,0x3E}}, {'h', {0x7F,0x08,0x04,0x04,0x78}}, {'i', {0,0x44,0x7D,0x40,0}},
    {'j', {0x20,0x40,0x44,0x3D,0}}, {'k', {0x7F,0x10,0x28,0x44,0}}, {'l', {0,0x41,0x7F,0x40,0}},
    {'m', {0x7C,0x04,0x18,0x04,0x78}}, {'n', {0x7C,0x08,0x04,0x04,0x78}}, {'o', {0x38,0x44,0x44,0x44,0x38}},
    {'p', {0x7C,0x14,0x14,0x14,0x08}}, {'q', {0x08,0x14,0x14,0x18,0x7C}}, {'r', {0x7C,0x08,0x04,0x04,0x08}},
    {'s', {0x48,0x54,0x54,0x54,0x20}}, {'t', {0x04,0x3F,0x44,0x40,0x20}}, {'u', {0x3C,0x40,0x40,0x20,0x7C}},
    {'v', {0x1C,0x20,0x40,0x20,0x1C}}, {'w', {0x3C,0x40,0x30,0x40,0x3C}}, {'x', {0x44,0x28,0x10,0x28,0x44}},
    {'y', {0x0C,0x50,0x50,0x50,0x3C}}, {'z', {0x44,0x64,0x54,0x4C,0x44}},
    {'{', {0,0x08,0x36,0x41,0}}, {'|', {0,0,0x7F,0,0}}, {'}', {0,0x41,0x36,0x08,0}}, {'~', {0x08,0x04,0x08,0x10,0x08}}
};

static const ascii_glyph_t *lookup_ascii(char c) {
    for (int i = 0; i < sizeof(ascii_table)/sizeof(ascii_table[0]); i++) if (ascii_table[i].c == c) return &ascii_table[i];
    return NULL;
}

/* 软件 I2C（bit-bang）驱动 OLED。
   ESP-IDF 旧的硬件 I2C 驱动在 WiFi 负载下偶尔让 ISR 卡死，触发中断看门狗把板子重启，
   重启期间 helper 会被自动卸载。OLED 只是写数据，直接模拟时序最稳，不再依赖 I2C 外设/中断。 */
#define BB_DELAY_US 3

static void bb_scl(int v) { gpio_set_level(I2C_SCL_IO, v); }
static void bb_sda(int v) { gpio_set_level(I2C_SDA_IO, v); }

static void bb_start(void) {
    bb_sda(1); bb_scl(1); esp_rom_delay_us(BB_DELAY_US);
    bb_sda(0); esp_rom_delay_us(BB_DELAY_US);
    bb_scl(0); esp_rom_delay_us(BB_DELAY_US);
}
static void bb_stop(void) {
    bb_sda(0); esp_rom_delay_us(BB_DELAY_US);
    bb_scl(1); esp_rom_delay_us(BB_DELAY_US);
    bb_sda(1); esp_rom_delay_us(BB_DELAY_US);
}
static bool bb_write_byte(uint8_t b) {
    for (int i = 7; i >= 0; i--) {
        bb_sda((b >> i) & 1); esp_rom_delay_us(BB_DELAY_US);
        bb_scl(1); esp_rom_delay_us(BB_DELAY_US);
        bb_scl(0); esp_rom_delay_us(BB_DELAY_US);
    }
    bb_sda(1); esp_rom_delay_us(BB_DELAY_US);       /* release SDA, read ACK */
    bb_scl(1); esp_rom_delay_us(BB_DELAY_US);
    bool ack = gpio_get_level(I2C_SDA_IO) == 0;
    esp_rom_delay_us(BB_DELAY_US);
    bb_scl(0); esp_rom_delay_us(BB_DELAY_US);
    return ack;
}
static bool bb_probe(uint8_t addr) {
    bb_start();
    bool ack = bb_write_byte((addr << 1) | 0);
    bb_stop();
    return ack;
}
static void bb_write_cmd(uint8_t cmd) {
    bb_start();
    bb_write_byte((s_addr << 1) | 0);
    bb_write_byte(0x00);
    bb_write_byte(cmd);
    bb_stop();
}

void ssd1306_init(void) {
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << I2C_SCL_IO) | (1ULL << I2C_SDA_IO),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    bb_sda(1); bb_scl(1);
    if (bb_probe(0x3C)) { s_addr = 0x3C; s_present = true; }
    else if (bb_probe(0x3D)) { s_addr = 0x3D; s_present = true; }
    else { s_present = false; return; }
    uint8_t cmds[] = {0xAE,0x20,0x00,0xB0,0xC8,0x00,0x10,0x40,0x81,0xFF,0xA1,0xA6,0xA8,0x3F,0xA4,0xD3,0x00,0xD5,0x80,0xD9,0xF1,0xDA,0x12,0xDB,0x40,0x8D,0x14,0xAF};
    for (int i = 0; i < sizeof(cmds); i++) bb_write_cmd(cmds[i]);
    memset(buffer, 0, sizeof(buffer));
    memset(sent_buffer, 0, sizeof(sent_buffer));
}

void ssd1306_clear(void) { memset(buffer, 0, sizeof(buffer)); }

/* 【Bad Apple】直接写入原始帧数据到显存缓冲区（1024字节=128x64单色） */
void ssd1306_write_raw(const uint8_t *data, size_t len) {
    if (len > 1024) len = 1024;
    memcpy(buffer, data, len);
}

static void draw_big_char(uint8_t x, uint8_t y, uint16_t unicode) {
    int idx = cn_font_lookup(unicode);
    if (idx < 0) return;
    const uint8_t *data = cn_font_table[idx].data;
    uint8_t page = y / 8, bit = y % 8;
    for (int col = 0; col < 16; col++) {
        uint8_t top = data[col];
        uint8_t bot = data[col + 16];
        if (page < 8) buffer[page*128 + x + col] |= (top << bit);
        if (page+1 < 8) buffer[(page+1)*128 + x + col] |= (top >> (8-bit)) | (bot << bit);
        if (bit && page+2 < 8) buffer[(page+2)*128 + x + col] |= (bot >> (8-bit));
    }
}

static void draw_small_char(uint8_t x, uint8_t y, char c) {
    const ascii_glyph_t *g = lookup_ascii(c);
    if (!g) return;
    y += 4; 
    uint8_t page = y / 8, bit = y % 8;
    for (int col = 0; col < 5; col++) {
        uint8_t v = g->col[col];
        if (page < 8) buffer[page*128 + x + col] |= (v << bit);
        if (bit && page+1 < 8) buffer[(page+1)*128 + x + col] |= (v >> (8-bit));
    }
}

/* 原生小字接口（只画 5x7 和中文，绝不画大字） */
void ssd1306_draw_str(uint8_t x, uint8_t y, const char *str) {
    while (*str) {
        unsigned char c = (unsigned char)*str;
        if (c < 0x80) {
            if (x + 6 > 128) break;
            draw_small_char(x, y, c);
            x += 6;
            str++;
        } else {
            uint16_t unicode = 0; int bytes = 0;
            if ((c & 0xE0) == 0xC0) { unicode = ((c & 0x1F) << 6); bytes = 2; }
            else if ((c & 0xF0) == 0xE0) { unicode = ((c & 0x0F) << 12); bytes = 3; }
            else { str++; continue; }
            for (int i = 1; i < bytes; i++) if ((str[i] & 0xC0) == 0x80) unicode |= ((str[i] & 0x3F) << (6 * (bytes - 1 - i)));
            if (x + 16 > 128) break;
            draw_big_char(x, y, unicode);
            x += 16; str += bytes;
        }
    }
}

/* 专门用于菜单的大字接口（只画 16x16 大字） */
void ssd1306_draw_str_big(uint8_t x, uint8_t y, const char *str) {
    while (*str) {
        unsigned char c = (unsigned char)*str;
        if (c < 0x80) {
            if (x + 16 > 128) break;
            draw_big_char(x, y, c);
            x += 16; str++;
        } else {
            uint16_t unicode = 0; int bytes = 0;
            if ((c & 0xE0) == 0xC0) { unicode = ((c & 0x1F) << 6); bytes = 2; }
            else if ((c & 0xF0) == 0xE0) { unicode = ((c & 0x0F) << 12); bytes = 3; }
            else { str++; continue; }
            for (int i = 1; i < bytes; i++) if ((str[i] & 0xC0) == 0x80) unicode |= ((str[i] & 0x3F) << (6 * (bytes - 1 - i)));
            if (x + 16 > 128) break;
            draw_big_char(x, y, unicode);
            x += 16; str += bytes;
        }
    }
}

void ssd1306_draw_cn(uint8_t x, uint8_t y, uint16_t unicode) { draw_big_char(x, y, unicode); }

static void set_pixel(int x, int y) {
    if (x < 0 || x >= 128 || y < 0 || y >= 64) return;
    buffer[(y >> 3) * 128 + x] |= (uint8_t)(1 << (y & 7));
}

/* 放大加粗 ASCII：每个字模像素画成 (scale x scale) 方块，再整体右移 1px 复描一次实现加粗 */
void ssd1306_draw_str_big_ascii(uint8_t x, uint8_t y, const char *str, uint8_t scale) {
    if (scale == 0) scale = 1;
    while (*str) {
        unsigned char c = (unsigned char)*str;
        if (c >= 0x80) { str++; continue; }   /* 此接口只负责 ASCII */
        const ascii_glyph_t *g = lookup_ascii((char)c);
        if (g) {
            for (int pass = 0; pass < 2; pass++) {           /* pass=1 右移 1px => 加粗 */
                int bx = x + pass;
                for (int col = 0; col < 5; col++) {
                    uint8_t v = g->col[col];
                    if (!v) continue;
                    for (int row = 0; row < 8; row++) {
                        if (!(v & (1 << row))) continue;
                        for (int dy = 0; dy < scale; dy++)
                            for (int dx = 0; dx < scale; dx++)
                                set_pixel(bx + col * scale + dx, y + row * scale + dy);
                    }
                }
            }
        }
        x += (uint8_t)(5 * scale + scale);   /* 字宽 + 1 倍间距 */
        str++;
    }
}

void ssd1306_update(void) {
    if (!s_present) return;
    if (memcmp(buffer, sent_buffer, sizeof(buffer)) == 0) return;
    for (int i = 0; i < 8; i++) {
        bb_start();
        bb_write_byte((s_addr << 1) | 0);
        bb_write_byte(0x00);
        bb_write_byte(0xB0 + i);
        bb_write_byte(0x00);
        bb_write_byte(0x10);
        bb_stop();
        bb_start();
        bb_write_byte((s_addr << 1) | 0);
        bb_write_byte(0x40);
        for (int j = 0; j < 128; j++) bb_write_byte(buffer[i * 128 + j]);
        bb_stop();
    }
    memcpy(sent_buffer, buffer, sizeof(buffer));
}

/* 只刷新指定页（每页 8 行），用于开机动画只更新中间 5 页，少占启动时间。 */
void ssd1306_update_pages(int first, int last) {
    if (!s_present) return;
    if (first < 0) first = 0;
    if (last > 7) last = 7;
    if (first > last) return;
    for (int i = first; i <= last; i++) {
        bb_start();
        bb_write_byte((s_addr << 1) | 0);
        bb_write_byte(0x00);
        bb_write_byte(0xB0 + i);
        bb_write_byte(0x00);
        bb_write_byte(0x10);
        bb_stop();
        bb_start();
        bb_write_byte((s_addr << 1) | 0);
        bb_write_byte(0x40);
        for (int j = 0; j < 128; j++) bb_write_byte(buffer[i * 128 + j]);
        bb_stop();
    }
    memcpy(sent_buffer + first * 128, buffer + first * 128, (size_t)(last - first + 1) * 128);
}

static void clear_pixel(int x, int y) {
    if (x < 0 || x >= 128 || y < 0 || y >= 64) return;
    buffer[(y >> 3) * 128 + x] &= (uint8_t)~(1 << (y & 7));
}

/* 右下角返回箭头(14x9，形如 →：左横杆+右实心三角，指向右)：selected=0 白色实心；selected=1 黑身白框(选中态) */
void ssd1306_draw_back_arrow(uint8_t selected) {
    static const uint16_t rows[9] = {
        0x0200, 0x0600, 0x0E00, 0x1FFF, 0x3FFF, 0x1FFF, 0x0E00, 0x0600, 0x0200
    };
    const int x0 = 113, y0 = 53;
    if (!selected) {
        for (int r = 0; r < 9; r++)
            for (int c = 0; c < 14; c++)
                if (rows[r] & (1 << c)) set_pixel(x0 + c, y0 + r);
    } else {
        for (int r = 0; r < 9; r++)
            for (int c = 0; c < 14; c++)
                if (rows[r] & (1 << c)) {
                    set_pixel(x0 + c + 1, y0 + r);
                    set_pixel(x0 + c - 1, y0 + r);
                    set_pixel(x0 + c, y0 + r + 1);
                    set_pixel(x0 + c, y0 + r - 1);
                }
        for (int r = 0; r < 9; r++)
            for (int c = 0; c < 14; c++)
                if (rows[r] & (1 << c)) clear_pixel(x0 + c, y0 + r);
    }
}

/* 开机画面：
 * - 启动阶段屏幕中央只有一行 ADB DEBUGGER（7x9 大字，比原来的 5x7 大一档）；
 * - 初始化完成、进入主菜单前，侧身机器人从左侧走进来，嘴在右边，文字从嘴里被吞掉；
 * - 机器人 28x39，自绘 1-bit 图形，不引入第三方图片的授权问题。
 */
typedef struct { char c; uint8_t rows[9]; } boot_glyph_t;
static const boot_glyph_t boot_font[] = {
    {'A', {0x1c, 0x36, 0x63, 0x63, 0x63, 0x7f, 0x63, 0x63, 0x63}},
    {'B', {0x7e, 0x63, 0x63, 0x63, 0x7e, 0x63, 0x63, 0x63, 0x7e}},
    {'D', {0x7c, 0x66, 0x63, 0x63, 0x63, 0x63, 0x63, 0x66, 0x7c}},
    {'E', {0x7f, 0x60, 0x60, 0x60, 0x7c, 0x60, 0x60, 0x60, 0x7f}},
    {'G', {0x3e, 0x63, 0x60, 0x60, 0x67, 0x63, 0x63, 0x63, 0x3e}},
    {'R', {0x7e, 0x63, 0x63, 0x63, 0x7e, 0x6c, 0x66, 0x63, 0x63}},
    {'U', {0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x3e}},
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
};

static void boot_fill_rect(int x0, int y0, int x1, int y1, int rad) {
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            if (rad > 0) {
                int cx = (x < x0 + rad) ? x0 + rad : ((x > x1 - rad) ? x1 - rad : x);
                int cy = (y < y0 + rad) ? y0 + rad : ((y > y1 - rad) ? y1 - rad : y);
                int dx = x - cx, dy = y - cy;
                if (dx * dx + dy * dy > rad * rad) continue;
            }
            set_pixel(x, y);
        }
    }
}

static void boot_line(int x0, int y0, int x1, int y1, int thick) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (1) {
        for (int ox = 0; ox < thick; ox++)
            for (int oy = 0; oy < thick; oy++)
                set_pixel(x0 + ox, y0 + oy);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void boot_draw_glyph(int x, int y, char c) {
    for (size_t i = 0; i < sizeof(boot_font) / sizeof(boot_font[0]); i++) {
        if (boot_font[i].c != c) continue;
        for (int row = 0; row < 9; row++) {
            uint8_t v = boot_font[i].rows[row];
            for (int col = 0; col < 7; col++) {
                if (!(v & (0x40 >> col))) continue;
                set_pixel(x + col, y + row);
                set_pixel(x + col + 1, y + row);   /* 加粗 1px */
            }
        }
        return;
    }
}

/* 只画嘴右侧还没被吃掉的字符；嘴前面（左侧）的整字消失。 */
static void boot_draw_text(int clip_x) {
    const char *txt = "ADB DEBUGGER";
    for (int i = 0; txt[i]; i++) {
        int cx = 16 + i * 8;
        if (cx + 6 < clip_x) continue;
        boot_draw_glyph(cx, 27, txt[i]);
    }
}

/* 侧身机器人：面朝右；嘴在头部右侧，文字从嘴里消失；行走时腿前后交替。 */
static void boot_draw_robot(int rx, int ry, int pose, int mouth, int blink) {
    boot_line(rx + 13, ry + 7, rx + 8, ry + 1, 2);
    boot_line(rx + 19, ry + 7, rx + 24, ry + 1, 2);
    boot_fill_rect(rx + 6, ry + 4, rx + 27, ry + 18, 6);
    if (mouth) {
        for (int y = 10; y <= 18; y++)
            for (int x = 22; x <= 27; x++) clear_pixel(rx + x, ry + y);
    } else {
        for (int x = 22; x <= 27; x++) clear_pixel(rx + x, ry + 15);
    }
    if (blink) {
        for (int x = 19; x <= 20; x++) clear_pixel(rx + x, ry + 8);
    } else {
        for (int y = 7; y <= 8; y++)
            for (int x = 19; x <= 20; x++) clear_pixel(rx + x, ry + y);
    }
    boot_fill_rect(rx + 8, ry + 21, rx + 24, ry + 32, 4);
    int armdy = pose ? -1 : 0;
    boot_fill_rect(rx + 17, ry + 22 + armdy, rx + 22, ry + 31 + armdy, 2);
    boot_fill_rect(rx + 9, ry + 22 - armdy, rx + 12, ry + 29 - armdy, 1);
    if (pose == 0) {
        boot_fill_rect(rx + 8, ry + 32, rx + 12, ry + 38, 1);
        boot_fill_rect(rx + 18, ry + 32, rx + 22, ry + 38, 1);
    } else {
        boot_fill_rect(rx + 10, ry + 32, rx + 14, ry + 38, 1);
        boot_fill_rect(rx + 16, ry + 32, rx + 20, ry + 38, 1);
    }
}

void ssd1306_boot_splash(void) {
    if (!s_present) return;
    ssd1306_clear();
    boot_draw_text(0);
    ssd1306_update();
}

void ssd1306_boot_animation(void) {
    if (!s_present) return;
    for (int x = -32; x <= 84; x += 6) {
        ssd1306_clear();
        int mouth = (x + 27 >= 16 && x <= 84);
        boot_draw_text(x + 27);
        boot_draw_robot(x, 17, ((x + 32) / 6) & 1, mouth, 0);
        ssd1306_update_pages(2, 6);
        vTaskDelay(pdMS_TO_TICKS(28));
    }
    for (int i = 0; i < 3; i++) {
        ssd1306_clear();
        boot_draw_robot(90, 17, 0, 0, i == 1);
        ssd1306_update_pages(2, 6);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
}
