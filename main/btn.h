#pragma once
typedef enum { BTN_EVT_NONE, BTN_EVT_SHORT, BTN_EVT_LONG } btn_event_t;
void btn_init(void);
btn_event_t btn_get_event(void);
void btn_inject(btn_event_t ev); /* 【临时】串口控制台注入按键事件 */
void btn_inject(btn_event_t ev); /* 【临时】串口控制台注入按键事件 */
