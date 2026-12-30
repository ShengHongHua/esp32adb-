#include "btn.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BOOT_GPIO 0
static volatile btn_event_t s_event = BTN_EVT_NONE;

static void btn_task(void *arg) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOOT_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);

    bool pressed = false;
    uint32_t start = 0;
    bool long_fired = false;

    while (1) {
        bool now = (gpio_get_level(BOOT_GPIO) == 0);
        if (now && !pressed) {
            start = xTaskGetTickCount();
            long_fired = false;
            pressed = true;
        } else if (now && pressed && !long_fired) {
            if ((xTaskGetTickCount() - start) * portTICK_PERIOD_MS >= 1500) {
                s_event = BTN_EVT_LONG;
                long_fired = true;
            }
        } else if (!now && pressed) {
            if (!long_fired) s_event = BTN_EVT_SHORT;
            pressed = false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void btn_init(void) { xTaskCreatePinnedToCore(btn_task, "btn", 4096, NULL, 5, NULL, 1); } /* 【v64】钉Core 1 */

btn_event_t btn_get_event(void) {
    btn_event_t ev = s_event;
    s_event = BTN_EVT_NONE;
    return ev;
}

void btn_inject(btn_event_t ev) { s_event = ev; } /* 【临时】串口控制台注入按键 */
