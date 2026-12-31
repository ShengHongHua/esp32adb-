/* 【Bad Apple 彩蛋】播放 media 分区中的 RLE 编码视频。
   文件格式（encode_badapple.py 生成）：
     18B 头 [magic'BA01', u16 fps, u16 width, u16 height, u32 frames, u32 data_offset]
     （struct '<4sHHHII' 打包，无 padding，共 18 字节）
     索引表 [u32 offset x frames]（offset 相对 data_offset）
     帧数据（I帧: 0xFF + RLE(整帧1024B)；P帧: 0x00 + RLE(与上帧的XOR差分)）
     RLE: [run_len(1-255), value] 重复对 */
#include "badapple.h"
#include "esp_log.h"
#include "ssd1306.h"
#include "btn.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>

#define BA_FRAME_BYTES 1024
#define BA_READ_BUF    4096
#define BA_HDR_SIZE    18

static const char *TAG = "badapple";

static void *ba_alloc(size_t n) {
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!p) p = malloc(n);
    return p;
}

/* RLE 解码：返回解出的字节数，溢出/异常返回 0 */
static size_t rle_decode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    size_t si = 0, di = 0;
    while (si + 2 <= src_len) {
        size_t run = src[si];
        uint8_t val = src[si + 1];
        si += 2;
        if (run == 0) continue;
        if (di + run > dst_cap) return 0;
        memset(dst + di, val, run);
        di += run;
    }
    return di;
}

/* 通用播放器：
   loop=false 单次播放；loop=true 循环播放直到 *stop 为真或播放出错。
   use_btn=true 时检测长按跳过（单次播放模式用）；双核模式由主任务处理按键。
   show_arrow 为真时在每帧右下角叠加返回箭头。 */
static bool badapple_run(bool loop, volatile bool *stop, volatile bool *show_arrow, bool use_btn) {
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "media");
    if (!part) { ESP_LOGW(TAG, "media partition not found"); return false; }

    uint8_t hdr[BA_HDR_SIZE];
    if (esp_partition_read(part, 0, hdr, BA_HDR_SIZE) != ESP_OK) { ESP_LOGW(TAG, "media header read failed"); return false; }
    if (memcmp(hdr, "BA01", 4) != 0) {
        ESP_LOGW(TAG, "media header invalid: %02X %02X %02X %02X (expect BA01)", hdr[0], hdr[1], hdr[2], hdr[3]);
        return false;
    }

    uint16_t fps      = hdr[4] | (hdr[5] << 8);
    uint32_t frames   = (uint32_t)hdr[10] | ((uint32_t)hdr[11] << 8) |
                        ((uint32_t)hdr[12] << 16) | ((uint32_t)hdr[13] << 24);
    uint32_t data_off = (uint32_t)hdr[14] | ((uint32_t)hdr[15] << 8) |
                        ((uint32_t)hdr[16] << 16) | ((uint32_t)hdr[17] << 24);
    if (fps == 0 || fps > 60 || frames == 0 || frames > 100000) {
        ESP_LOGW(TAG, "media bad header: fps=%u frames=%lu", (unsigned)fps, (unsigned long)frames);
        return false;
    }
    ESP_LOGI(TAG, "playing: fps=%u frames=%lu", (unsigned)fps, (unsigned long)frames);

    uint32_t *index = (uint32_t *)ba_alloc(frames * 4);
    uint8_t *rbuf = (uint8_t *)ba_alloc(BA_READ_BUF);
    uint8_t *fb = (uint8_t *)ba_alloc(BA_FRAME_BYTES);
    uint8_t *tmp = (uint8_t *)ba_alloc(BA_FRAME_BYTES);
    if (!index || !rbuf || !fb || !tmp) {
        ESP_LOGW(TAG, "media buffer alloc failed");
        free(index); free(rbuf); free(fb); free(tmp);
        return false;
    }

    bool stopped = false;
    if (esp_partition_read(part, BA_HDR_SIZE, index, frames * 4) != ESP_OK) { ESP_LOGW(TAG, "index read failed"); goto out; }

    ssd1306_clear();
    ssd1306_update();

    uint32_t frame_ms = 1000 / fps;
    do {
        memset(fb, 0, BA_FRAME_BYTES); /* 新一轮从头播放时清空参考帧 */
        for (uint32_t i = 0; i < frames; i++) {
            /* 单次播放：长按 = 跳过播放，立即返回让上层继续走重置密钥流程 */
            if (use_btn && btn_get_event() == BTN_EVT_LONG) { stopped = true; goto out; }
            if (stop && *stop) { stopped = true; goto out; }

            int64_t t0 = esp_timer_get_time();

            uint32_t fpos = data_off + index[i];
            /* 帧数据长度 = 下一帧索引 - 当前索引；最后一帧用读缓冲上限兜底 */
            uint32_t flen = (i + 1 < frames) ? (index[i + 1] - index[i]) : BA_READ_BUF;
            if (flen == 0 || flen > BA_READ_BUF) flen = BA_READ_BUF;
            if (esp_partition_read(part, fpos, rbuf, flen) != ESP_OK) { ESP_LOGW(TAG, "frame %lu read failed", (unsigned long)i); goto out; }

            bool iframe = (rbuf[0] == 0xFF);
            if (rle_decode(rbuf + 1, flen - 1, tmp, BA_FRAME_BYTES) != BA_FRAME_BYTES) { ESP_LOGW(TAG, "frame %lu rle bad", (unsigned long)i); goto out; }

            if (iframe) {
                memcpy(fb, tmp, BA_FRAME_BYTES);
            } else {
                for (int j = 0; j < BA_FRAME_BYTES; j++) fb[j] ^= tmp[j];
            }
            ssd1306_write_raw(fb, BA_FRAME_BYTES);
            /* 【双核彩蛋】密钥已算完时，在右下角叠加与返回键相同的小箭头 */
            if (show_arrow && *show_arrow) ssd1306_draw_back_arrow(0);
            ssd1306_update();

            /* 帧率控制：扣除解码+刷屏耗时后补齐延时；分小段以便 stop 能及时响应 */
            int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
            int64_t remain = (int64_t)frame_ms - elapsed_ms;
            while (remain > 0) {
                if (stop && *stop) { stopped = true; goto out; }
                if (use_btn && btn_get_event() == BTN_EVT_LONG) { stopped = true; goto out; }
                int chunk = remain > 20 ? 20 : (int)remain;
                vTaskDelay(pdMS_TO_TICKS(chunk));
                remain -= chunk;
            }
        }
        if (!loop) break;
    } while (!(stop && *stop));

out:
    free(index); free(rbuf); free(fb); free(tmp);
    ssd1306_clear();
    ssd1306_update();
    return stopped;
}

bool badapple_play(void) {
    return badapple_run(false, NULL, NULL, true);
}

bool badapple_play_loop(volatile bool *stop, volatile bool *show_arrow) {
    return badapple_run(true, stop, show_arrow, false);
}
