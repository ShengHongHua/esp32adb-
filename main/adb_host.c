#include "adb_host.h"
#include "adb_protocol.h"
#include "adb_crypto.h"
#include "adb_tcp.h"
#include "usb/usb_host.h"
#include "esp_log.h"
#include "syslog.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "esp_heap_caps.h"

static const char *TAG = "adb_host";
#define ADB_DEV_CONNECTED   BIT0
#define ADB_SESSION_READY   BIT1

static usb_host_client_handle_t s_client_hdl;
static usb_device_handle_t      s_dev_hdl;
static uint8_t                  s_adb_intf_num = 0;
static bool                     s_intf_claimed = false;
static EventGroupHandle_t       s_events;
static SemaphoreHandle_t        s_tx_mutex;
/* 【v63】全局事务锁：单socket多任务抢recv是根因，用mutex保证同一时刻只有一个任务做send+recv */
static SemaphoreHandle_t        s_adb_mutex = NULL;

static uint8_t s_ep_in  = 0x84;
static uint8_t s_ep_out = 0x03;
static uint32_t s_local_id = 0, s_remote_id = 0;
static bool s_authed = false;
static uint8_t  s_rx_stash[512];
static size_t   s_rx_stash_len = 0;
static bool s_tcp_mode = false;
static volatile bool s_suppress_reconnect = false; // 【体验修复】tcpip 切换期间抑制 USB 自动重连
static char s_current_ip[32] = {0};
static bool s_host_inited = false;
static volatile bool s_usb_dev_present = false;

typedef struct { SemaphoreHandle_t done; volatile int status; volatile size_t actual; } xfer_ctx_t;

static void bulk_transfer_cb(usb_transfer_t *transfer) {
    xfer_ctx_t *ctx = (xfer_ctx_t *)transfer->context;
    if (ctx) {
        ctx->status = transfer->status;
        ctx->actual = transfer->actual_num_bytes;
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(ctx->done, &woken);
        if (woken) portYIELD_FROM_ISR();
    }
}

static xfer_ctx_t *xfer_ctx_new(void) {
    xfer_ctx_t *ctx = calloc(1, sizeof(xfer_ctx_t));
    if (!ctx) return NULL;
    ctx->done = xSemaphoreCreateBinary();
    if (!ctx->done) { free(ctx); return NULL; }
    ctx->status = -1;
    return ctx;
}

static void xfer_ctx_free(xfer_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->done) vSemaphoreDelete(ctx->done);
    free(ctx);
}

static esp_err_t usb_bulk_send_zlp(void) {
    if (s_tcp_mode) return ESP_OK;
    usb_transfer_t *xfer;
    if (usb_host_transfer_alloc(64, 0, &xfer) != ESP_OK) return ESP_FAIL;
    xfer_ctx_t *ctx = xfer_ctx_new();
    if (!ctx) { usb_host_transfer_free(xfer); return ESP_ERR_NO_MEM; }
    xfer->num_bytes = 0; xfer->device_handle = s_dev_hdl; xfer->bEndpointAddress = s_ep_out;
    xfer->callback = bulk_transfer_cb; xfer->context = ctx; xfer->timeout_ms = 1000;
    esp_err_t err = usb_host_transfer_submit(xfer);
    if (err == ESP_OK) {
        /* 【有线修复】同 send/recv：超时不释放 transfer，避免 hcd_urb_dequeue assert */
        if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(1500)) != pdTRUE) { ESP_LOGW(TAG, "USB zlp xfer timeout, leak to avoid UAF"); return ESP_ERR_TIMEOUT; }
        if (ctx->status != USB_TRANSFER_STATUS_COMPLETED) err = ESP_FAIL;
    }
    xfer_ctx_free(ctx); usb_host_transfer_free(xfer);
    return err;
}

static esp_err_t usb_bulk_send(const uint8_t *data, size_t len) {
    if (s_tcp_mode) {
        int sent = adb_tcp_send(data, len);
        return (sent == len) ? ESP_OK : ESP_FAIL;
    }
    usb_transfer_t *xfer;
    if (usb_host_transfer_alloc(len ? len : 1, 0, &xfer) != ESP_OK) return ESP_FAIL;
    xfer_ctx_t *ctx = xfer_ctx_new();
    if (!ctx) { usb_host_transfer_free(xfer); return ESP_ERR_NO_MEM; }
    if (len > 0) memcpy(xfer->data_buffer, data, len);
    xfer->num_bytes = len; xfer->device_handle = s_dev_hdl; xfer->bEndpointAddress = s_ep_out;
    xfer->callback = bulk_transfer_cb; xfer->context = ctx; xfer->timeout_ms = 5000;
    esp_err_t err = usb_host_transfer_submit(xfer);
    if (err == ESP_OK) {
        // 【有线修复】超时不能 free transfer：URB 仍挂 HCD 管道，1.7.0 组件会 UAF assert 重启，整体泄漏
        if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(6000)) != pdTRUE) { ESP_LOGW(TAG, "USB send xfer timeout, leak transfer+ctx to avoid UAF assert"); return ESP_ERR_TIMEOUT; }
        if (ctx->status != USB_TRANSFER_STATUS_COMPLETED) err = ESP_FAIL;
    }
    xfer_ctx_free(ctx); usb_host_transfer_free(xfer);
    return err;
}

static esp_err_t usb_bulk_recv_exact(uint8_t *buf, size_t len, size_t *recv_total, int timeout_ms) {
    if (s_tcp_mode) {
        size_t got = 0;
        int64_t deadline = (int64_t)esp_log_timestamp() + timeout_ms;
        while (got < len) {
            int remain = (int)(deadline - esp_log_timestamp());
            if (remain <= 0) break;
            int r = adb_tcp_recv(buf + got, len - got, remain);
            if (r > 0) got += r; else break;
        }
        *recv_total = got;
        return (got == len) ? ESP_OK : ESP_FAIL;
    }
    size_t got = 0;
    if (s_rx_stash_len > 0) {
        size_t take = (s_rx_stash_len < len) ? s_rx_stash_len : len;
        memcpy(buf, s_rx_stash, take); memmove(s_rx_stash, s_rx_stash + take, s_rx_stash_len - take);
        s_rx_stash_len -= take; got = take;
    }
    int64_t deadline = (int64_t)esp_log_timestamp() + timeout_ms;
    while (got < len) {
        int remain = (int)(deadline - esp_log_timestamp());
        if (remain <= 0) break;
        size_t want = len - got; size_t aligned = ((want + 511) / 512) * 512; if (aligned > 4096) aligned = 4096;
        usb_transfer_t *xfer;
        if (usb_host_transfer_alloc(aligned, 0, &xfer) != ESP_OK) break;
        xfer_ctx_t *ctx = xfer_ctx_new();
        if (!ctx) { usb_host_transfer_free(xfer); break; }
        xfer->num_bytes = aligned; xfer->device_handle = s_dev_hdl; xfer->bEndpointAddress = s_ep_in;
        xfer->callback = bulk_transfer_cb; xfer->context = ctx; xfer->timeout_ms = remain;
        esp_err_t err = usb_host_transfer_submit(xfer);
        if (err == ESP_OK) {
            // 【有线修复】超时不能 free transfer（URB 仍挂 HCD 管道，1.7.0 组件会 UAF assert 重启），整体泄漏
            if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(remain + 500)) != pdTRUE) { ESP_LOGW(TAG, "USB recv xfer timeout, leak transfer+ctx to avoid UAF assert"); *recv_total = got; return ESP_ERR_TIMEOUT; }
            if (ctx->status != USB_TRANSFER_STATUS_COMPLETED) err = ESP_FAIL;
        }
        size_t n = ctx->actual;
        if (err == ESP_OK && n > 0) {
            size_t copy = (n < want) ? n : want;
            memcpy(buf + got, xfer->data_buffer, copy); got += copy;
            if (n > copy) {
                size_t extra = n - copy; if (extra > sizeof(s_rx_stash)) extra = sizeof(s_rx_stash);
                memcpy(s_rx_stash, xfer->data_buffer + copy, extra); s_rx_stash_len = extra;
            }
        }
        xfer_ctx_free(ctx); usb_host_transfer_free(xfer);
        if (err != ESP_OK || n == 0) break;
    }
    *recv_total = got; return (got == len) ? ESP_OK : ESP_FAIL;
}

static esp_err_t usb_bulk_discard(size_t len, int timeout_ms) {
    uint8_t tmp[256]; size_t rem = len;
    while (rem > 0) {
        size_t chunk = rem > sizeof(tmp) ? sizeof(tmp) : rem; size_t got = 0;
        if (usb_bulk_recv_exact(tmp, chunk, &got, timeout_ms) != ESP_OK) return ESP_FAIL;
        rem -= got; if (got == 0) break;
    }
    return ESP_OK;
}

static uint32_t calc_data_check(const uint8_t *data, size_t len) {
    uint32_t sum = 0; for (size_t i = 0; i < len; i++) sum += data[i]; return sum;
}

static esp_err_t adb_send_msg(uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, size_t data_len) {
    xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    uint32_t data_check = (data && data_len > 0) ? calc_data_check((const uint8_t *)data, data_len) : 0;
    adb_msg_header_t hdr;
    hdr.command = cmd; hdr.arg0 = arg0; hdr.arg1 = arg1;
    hdr.data_length = data_len; hdr.data_check = data_check; hdr.magic = cmd ^ 0xFFFFFFFF;

    esp_err_t err = usb_bulk_send((uint8_t *)&hdr, sizeof(hdr));
    if (err != ESP_OK) goto done;
    if (data && data_len > 0) {
        err = usb_bulk_send((const uint8_t *)data, data_len);
        if (err != ESP_OK) goto done;
        if (!s_tcp_mode && (data_len % 64) == 0) usb_bulk_send_zlp();
    }
done:
    xSemaphoreGive(s_tx_mutex); return err;
}

static esp_err_t adb_recv_header(adb_msg_header_t *hdr, int timeout_ms) {
    size_t recv = 0;
    if (usb_bulk_recv_exact((uint8_t *)hdr, sizeof(*hdr), &recv, timeout_ms) != ESP_OK) return ESP_FAIL;
    if (hdr->magic != (hdr->command ^ 0xFFFFFFFF)) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t adb_recv_msg(adb_msg_header_t *hdr, uint8_t *data, size_t data_buf_len, size_t *actual_len, int timeout_ms) {
    if (adb_recv_header(hdr, timeout_ms) != ESP_OK) return ESP_FAIL;
    if (actual_len) *actual_len = 0;
    // 【修复】ADB 单条消息最大 ADB_MAXDATA (64KB，v49起)，
    //   之前硬编码 4096 导致 getprop 等正常大回复被误丢弃、会话崩溃。
    if (hdr->data_length > ADB_MAXDATA) {
        ESP_LOGE(TAG, "Packet too large: %u, dropping.", (unsigned)hdr->data_length);
        syslog_err("adb_host", "packet exceeds ADB_MAXDATA, dropped");
        usb_bulk_discard(hdr->data_length, timeout_ms);
        return ESP_FAIL;
    }
    
    if (hdr->data_length > 0) {
        if (data && data_buf_len >= hdr->data_length) {
            size_t recv = 0;
            if (usb_bulk_recv_exact(data, hdr->data_length, &recv, timeout_ms) != ESP_OK) return ESP_FAIL;
            if (actual_len) *actual_len = recv;
        } else {
            usb_bulk_discard(hdr->data_length, timeout_ms);
        }
    }
    return ESP_OK;
}

/* 等待指定本地流的 A_OKAY。期间遇到其他流的 WRTE/CLSE 按协议处理/丢弃，
   避免上一条超时命令残留的消息把当前命令的握手打乱。 */
static esp_err_t adb_wait_okay(uint32_t lid, adb_msg_header_t *out, int timeout_ms) {
    adb_msg_header_t r; size_t rl = 0;
    int64_t deadline = (int64_t)esp_log_timestamp() + timeout_ms;
    while (1) {
        int64_t remain = deadline - (int64_t)esp_log_timestamp();
        if (remain <= 0) return ESP_ERR_TIMEOUT;
        if (adb_recv_msg(&r, NULL, 0, &rl, (int)remain) != ESP_OK) return ESP_FAIL;
        if (r.command == A_OKAY && r.arg1 == lid) { if (out) *out = r; return ESP_OK; }
        if (r.command == A_WRTE) {
            ESP_LOGW(TAG, "stale WRTE while waiting OKAY (stream=%u my=%u len=%u)", (unsigned)r.arg1, (unsigned)lid, (unsigned)r.data_length);
            adb_send_msg(A_OKAY, r.arg1, r.arg0, NULL, 0);
            continue;
        }
        if (r.command == A_CLSE) {
            if (r.arg1 == lid) return ESP_FAIL;
            continue;
        }
        ESP_LOGW(TAG, "unexpected cmd=0x%08x while waiting OKAY lid=%u", (unsigned)r.command, (unsigned)lid);
    }
}

static esp_err_t adb_do_auth(const uint8_t *token, size_t token_len) {
    uint8_t signature[256]; size_t sig_len = 0;
    adb_msg_header_t resp; size_t resp_len = 0;
    /* 只需要 token(20B) 或 CNXN banner，握手阶段用 4KB，避免大内存分配失败 */
    uint8_t *resp_data = malloc(4096);
    if (!resp_data) { ESP_LOGE(TAG, "AUTH rx buffer alloc failed"); return ESP_ERR_NO_MEM; }

    const uint8_t *cur_token = token;
    size_t cur_len = token_len;
    /* 【签名兼容】AOSP 客户端用 RSA_sign(NID_sha1, token, 20)，设备用
       RSA_verify(NID_sha1, token, 20)：token 本身是摘要，先按官方语义直签。
       若设备仍回新的 AUTH TOKEN（说明它期待旧的双重哈希兼容写法），再重试一次；
       两次都被拒才发公钥弹授权窗，避免个别设备直接连不上。 */
    for (int attempt = 0; attempt < 2; attempt++) {
        esp_err_t serr;
        if (attempt == 0) serr = adb_crypto_sign_token(cur_token, cur_len, signature, &sig_len);
        else serr = adb_crypto_sign_token_legacy(cur_token, cur_len, signature, &sig_len);
        if (serr != ESP_OK) { free(resp_data); return ESP_FAIL; }
        if (adb_send_msg(A_AUTH, ADB_AUTH_SIGNATURE, 0, signature, sig_len) != ESP_OK) {
            ESP_LOGW(TAG, "send AUTH SIGNATURE failed");
            free(resp_data); return ESP_FAIL;
        }
        ESP_LOGI(TAG, "AUTH signature sent (scheme=%s, tok_len=%u)", attempt == 0 ? "direct" : "sha1-legacy", (unsigned)cur_len);
        resp_len = 0;
        if (adb_recv_msg(&resp, resp_data, 4096, &resp_len, 15000) != ESP_OK) {
            ESP_LOGW(TAG, "AUTH signature: no response within 15s");
            free(resp_data); return ESP_FAIL;
        }
        ESP_LOGI(TAG, "AUTH resp: cmd=0x%08x arg0=0x%08x len=%u", (unsigned)resp.command, (unsigned)resp.arg0, (unsigned)resp_len);
        if (resp.command == A_CNXN) { s_authed = true; free(resp_data); return ESP_OK; }
        if (resp.command == A_AUTH && resp.arg0 == ADB_AUTH_TOKEN) {
            cur_token = resp_data; cur_len = resp_len; /* 新 token 握在手里，下一轮签它 */
            continue;
        }
        free(resp_data); return ESP_FAIL;
    }

    /* 两种签名都被拒：发送公钥，手机弹授权窗等用户确认 */
    ESP_LOGI(TAG, "both signatures rejected, sending RSAPUBLICKEY (phone should prompt)");
    uint8_t *pubkey = malloc(1400); size_t pubkey_len = 0;
    adb_crypto_get_public_key_payload(pubkey, &pubkey_len);
    adb_send_msg(A_AUTH, ADB_AUTH_RSAPUBLICKEY, 0, pubkey, pubkey_len); free(pubkey);
    /* 【弹窗修复】按官方协议，手机收到 RSAPUBLICKEY 后弹授权窗等用户手动确认才回 A_CNXN，
       30秒可能不够，拉到60秒 */
    resp_len = 0;
    if (adb_recv_msg(&resp, resp_data, 4096, &resp_len, 60000) != ESP_OK) { ESP_LOGW(TAG, "after RSAPUBLICKEY: no CNXN within 60s"); free(resp_data); return ESP_FAIL; }
    ESP_LOGI(TAG, "after RSAPUBLICKEY resp: cmd=0x%08x arg0=0x%08x", (unsigned)resp.command, (unsigned)resp.arg0);
    free(resp_data);
    if (resp.command == A_CNXN) { s_authed = true; return ESP_OK; }
    return ESP_FAIL;
}

static esp_err_t adb_connect(void) {
    char banner[160];
    snprintf(banner, sizeof(banner), "host::features=shell_v2,cmd,stat_v2,ls_v2,fixed_push_mkdir,apex,abb,fixed_push_symlink_timestamp,abb_exec,remount_shell,track_app");
    if (adb_send_msg(A_CNXN, ADB_VERSION, ADB_MAXDATA, banner, strlen(banner) + 1) != ESP_OK) {
        ESP_LOGW(TAG, "send CNXN failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "CNXN sent, waiting CNXN/AUTH TOKEN");
    /* 握手阶段只需要收 CNXN banner / 20 字节 AUTH TOKEN；不要按 ADB_MAXDATA 分配大缓冲，
       无 PSRAM 时 1MB 分配失败会让 token 被丢弃（表现为 AUTH TOKEN len=0）。 */
    adb_msg_header_t hdr;
    const size_t hs_buf = 4096;
    uint8_t *data = malloc(hs_buf);
    if (!data) { ESP_LOGE(TAG, "CNXN rx buffer alloc failed"); return ESP_FAIL; }
    size_t data_len = 0;
    /* 【弹窗修复】按官方协议，CNXN→AUTH TOKEN→SIGNATURE→AUTH TOKEN→RSAPUBLICKEY→用户点弹窗→A_CNXN
       整个链路需要等用户手动操作，原版10秒超时太短，拉到60秒 */
    if (adb_recv_msg(&hdr, data, hs_buf, &data_len, 60000) != ESP_OK) { ESP_LOGW(TAG, "no CNXN/AUTH within 60s"); free(data); return ESP_FAIL; }
    ESP_LOGI(TAG, "ADB first resp: cmd=0x%08x arg0=0x%08x len=%u", (unsigned)hdr.command, (unsigned)hdr.arg0, (unsigned)data_len);
    if (hdr.command == A_CNXN) { s_authed = true; free(data); return ESP_OK; }
    if (hdr.command == A_AUTH && hdr.arg0 == ADB_AUTH_TOKEN) {
        esp_err_t err = adb_do_auth(data, data_len); free(data); return err;
    }
    free(data); return ESP_FAIL;
}

/* 【v60-隔离id】一次性命令用局部id，不污染WS shell的全局流 */
esp_err_t adb_host_send_command(const char *shell_cmd) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    uint32_t lid = ++s_local_id, rid = 0;
    char *service = malloc(2048); snprintf(service, 2048, "shell:%s", shell_cmd);
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1); free(service);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp; size_t resp_len = 0;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;
    rid = resp.arg0;

    uint8_t *output = heap_caps_malloc(ADB_MAXDATA + 1, MALLOC_CAP_SPIRAM);
    if (!output) output = malloc(ADB_MAXDATA + 1);
    if (!output) { ESP_LOGE(TAG, "capture buffer alloc failed (%u B)", (unsigned)(ADB_MAXDATA + 1)); return ESP_ERR_NO_MEM; }
    while (1) {
        size_t out_len = 0;
        if (adb_recv_msg(&resp, output, ADB_MAXDATA, &out_len, 60000) != ESP_OK) break;
        if (resp.command == A_WRTE) {
            if (resp.arg1 != lid) { adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0); continue; }
            if (out_len > 0) { output[out_len] = 0; ESP_LOGI(TAG, "OUT: %s", output); }
            adb_send_msg(A_OKAY, lid, resp.arg0, NULL, 0);
        } else if (resp.command == A_CLSE) {
            if (resp.arg1 != lid) continue;
            adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0); break;
        }
    }
    (void)rid;
    free(output); return ESP_OK;
}

/* 【行为修正】fire-and-forget 版本：A_OPEN 发出后只要收到 A_OKAY 就认为命令已送达，
   不等手机回输出或 A_CLSE。用于短按执行命令场景——有些命令本身不回信息。 */
/* 【v60-隔离id】fast版同样用局部id */
esp_err_t adb_host_send_command_fast(const char *shell_cmd) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    uint32_t lid = ++s_local_id;
    char *service = malloc(2048); snprintf(service, 2048, "shell:%s", shell_cmd);
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1); free(service);
    if (err != ESP_OK) return err;
    adb_msg_header_t resp; size_t resp_len = 0;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;
    /* 命令已被手机端接受，视为发送成功。后续输出/关闭由 adbd 自行处理，不再阻塞等待。 */
    return ESP_OK;
}

/* 【v60-隔离id】capture用局部lid，HTTP handler调用不覆盖其他流 */
esp_err_t adb_host_exec_cmd_capture(const char *cmd, char *out, size_t max_len) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    if (out && max_len) out[0] = '\0';
    uint32_t lid = ++s_local_id;
    char *service = malloc(2048); snprintf(service, 2048, "shell:%s", cmd);
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1); free(service);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp; size_t resp_len = 0;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;
    uint32_t rid = resp.arg0;

    /* 【修复】buffer 从 4096 扩到 ADB_MAXDATA，优先用 PSRAM */
    uint8_t *output = heap_caps_malloc(ADB_MAXDATA + 1, MALLOC_CAP_SPIRAM);
    if (!output) output = malloc(ADB_MAXDATA + 1);
    if (!output) { ESP_LOGE(TAG, "capture buffer alloc failed (%u B)", (unsigned)(ADB_MAXDATA + 1)); return ESP_ERR_NO_MEM; }
    while (1) {
        size_t out_len = 0;
        if (adb_recv_msg(&resp, output, ADB_MAXDATA, &out_len, 60000) != ESP_OK) {
            ESP_LOGW(TAG, "capture: timeout/error waiting for data/CLSE (lid=%u), closing stream", (unsigned)lid);
            adb_send_msg(A_CLSE, lid, rid, NULL, 0);
            break;
        }
        if (resp.command == A_WRTE) {
            if (resp.arg1 != lid) { adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0); continue; }
            if (out_len > 0) {
                output[out_len] = 0;
                if (out && max_len) {
                    size_t used = strlen(out);
                    if (used + 1 < max_len) {
                        strncat(out, (char*)output, max_len - used - 1);
                    }
                }
            }
            adb_send_msg(A_OKAY, lid, resp.arg0, NULL, 0);
        } else if (resp.command == A_CLSE) {
            if (resp.arg1 != lid) continue;
            adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0); break;
        }
    }
    free(output); return ESP_OK;
}

/* 【v60-隔离id】stream用局部lid/rid，WS shell并发调用不会互相覆盖 */
static esp_err_t adb_exec_cmd_stream_impl(const char *cmd, adb_shell_chunk_cb_t cb, void *ctx, int recv_timeout_ms) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    uint32_t lid = ++s_local_id;
    char *service = malloc(2048); if (!service) return ESP_ERR_NO_MEM;
    snprintf(service, 2048, "shell:%s", cmd);
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1); free(service);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp; size_t resp_len = 0;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;

    uint8_t *chunk = heap_caps_malloc(ADB_MAXDATA, MALLOC_CAP_SPIRAM);
    if (!chunk) chunk = malloc(ADB_MAXDATA);
    if (!chunk) { ESP_LOGE(TAG, "stream chunk alloc failed (%u B)", (unsigned)ADB_MAXDATA); return ESP_ERR_NO_MEM; }
    while (1) {
        size_t chunk_len = 0;
        if (adb_recv_msg(&resp, chunk, ADB_MAXDATA, &chunk_len, recv_timeout_ms) != ESP_OK) break;
        if (resp.command == A_WRTE) {
            if (resp.arg1 != lid) { adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0); continue; }
            if (chunk_len > 0 && cb) cb(chunk, chunk_len, ctx);
            adb_send_msg(A_OKAY, lid, resp.arg0, NULL, 0);
        } else if (resp.command == A_CLSE) {
            if (resp.arg1 != lid) continue;
            adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0); break;
        }
    }
    free(chunk); return ESP_OK;
}

/* 轻量 ADB 会话活性探测：复用现有 TCP 连接，不发起新的 TCP 连接（iPhone 热点下新连接常被隔离） */
esp_err_t adb_host_probe(int timeout_ms) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    if (!s_tcp_mode) return ESP_OK;
    uint32_t lid = ++s_local_id;
    char *service = "shell:true";
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1);
    if (err != ESP_OK) return err;
    adb_msg_header_t resp;
    if (adb_wait_okay(lid, &resp, timeout_ms) != ESP_OK) return ESP_FAIL;
    adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0);
    return ESP_OK;
}

esp_err_t adb_host_exec_cmd_stream(const char *cmd, adb_shell_chunk_cb_t cb, void *ctx) {
    return adb_exec_cmd_stream_impl(cmd, cb, ctx, 60000);
}

esp_err_t adb_host_exec_cmd_stream_to(const char *cmd, adb_shell_chunk_cb_t cb, void *ctx, int recv_timeout_ms) {
    if (recv_timeout_ms < 1000) recv_timeout_ms = 1000;
    return adb_exec_cmd_stream_impl(cmd, cb, ctx, recv_timeout_ms);
}

/* 【v60-隔离id】tcpip一次性命令用局部lid */
esp_err_t adb_host_tcpip(int port) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    uint32_t lid = ++s_local_id;
    char service[64]; snprintf(service, sizeof(service), "tcpip:%d", port);
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp; size_t resp_len = 0;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;
    adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0); return ESP_OK;
}

/* 【关闭端口修复】adbd 的 tcpip: 服务只接受非零端口，发 tcpip:0 会被拒绝。
   关闭 TCP 端口必须用 "usb:" 服务（等价于 adb usb 命令），
   adbd 收到后会切回 USB 模式并关闭 TCP 监听。 */
/* 【v60-隔离id】usb_mode一次性命令用局部lid */
esp_err_t adb_host_usb_mode(void) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    uint32_t lid = ++s_local_id;
    const char *service = "usb:";
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp; size_t resp_len = 0;
    esp_err_t werr = adb_wait_okay(lid, &resp, 15000);
    if (werr == ESP_OK) adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0);
    /* adbd 收到 usb: 后可能直接断开/超时而不回复任何消息，仍视为切换已被接受 */
    return ESP_OK;
}

/* 【v60-隔离id】get_ip用局部lid，直传接口调用不污染全局流 */
esp_err_t adb_host_get_ip(char *ip_out, size_t max_len) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    uint32_t lid = ++s_local_id;
    char *service = malloc(256); snprintf(service, 256, "shell:ip -f inet addr show wlan0");
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1); free(service);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;

    uint8_t *output = malloc(4097); bool found = false;
    if (!output) return ESP_ERR_NO_MEM;
    while (1) {
        size_t out_len = 0;
        if (adb_recv_msg(&resp, output, 4096, &out_len, 15000) != ESP_OK) break;
        if (resp.command == A_WRTE) {
            if (resp.arg1 != lid) { adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0); continue; }
            if (out_len > 0) {
                output[out_len] = 0;
                char *src_ptr = strstr((char*)output, "inet ");
                if (src_ptr) {
                    src_ptr += 5; int i = 0;
                    while (src_ptr[i] && src_ptr[i] != '/' && src_ptr[i] != ' ' && src_ptr[i] != '\n' && src_ptr[i] != '\r' && i < max_len - 1) {
                        ip_out[i] = src_ptr[i]; i++;
                    }
                    ip_out[i] = '\0';
                    if (strlen(ip_out) > 6) found = true;
                }
            }
            adb_send_msg(A_OKAY, lid, resp.arg0, NULL, 0);
        } else if (resp.command == A_CLSE) {
            if (resp.arg1 != lid) continue;
            adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0); break;
        }
    }
    free(output); return found ? ESP_OK : ESP_FAIL;
}

static void usb_client_event_cb(const usb_host_client_event_msg_t *event, void *arg) {
    if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        ESP_LOGI(TAG, "USB device connected (addr=%d)", event->new_dev.address);
        s_usb_dev_present = true;
        if (usb_host_device_open(s_client_hdl, event->new_dev.address, &s_dev_hdl) != ESP_OK) { ESP_LOGW(TAG, "usb device open failed"); return; }
        const usb_config_desc_t *cfg_desc;
        if (usb_host_get_active_config_descriptor(s_dev_hdl, &cfg_desc) != ESP_OK) { ESP_LOGW(TAG, "get config desc failed"); usb_host_device_close(s_client_hdl, s_dev_hdl); return; }
        int offset = 0; const usb_standard_desc_t *desc = (const usb_standard_desc_t *)cfg_desc; bool found = false;
        while ((desc = usb_parse_next_descriptor(desc, cfg_desc->wTotalLength, &offset)) != NULL) {
            if (desc->bDescriptorType != USB_B_DESCRIPTOR_TYPE_INTERFACE) continue;
            const usb_intf_desc_t *intf = (const usb_intf_desc_t *)desc;
            if (intf->bInterfaceClass != 0xFF || intf->bInterfaceSubClass != 0x42 || intf->bInterfaceProtocol != 0x01) continue;
            s_adb_intf_num = intf->bInterfaceNumber;
            int ep_off = offset; const usb_standard_desc_t *ep_desc = (const usb_standard_desc_t *)desc;
            while ((ep_desc = usb_parse_next_descriptor(ep_desc, cfg_desc->wTotalLength, &ep_off)) != NULL) {
                if (ep_desc->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) break;
                if (ep_desc->bDescriptorType != USB_B_DESCRIPTOR_TYPE_ENDPOINT) continue;
                const usb_ep_desc_t *ep = (const usb_ep_desc_t *)ep_desc;
                if ((ep->bmAttributes & 0x03) == 0x02) {
                    if (ep->bEndpointAddress & 0x80) s_ep_in = ep->bEndpointAddress;
                    else s_ep_out = ep->bEndpointAddress;
                }
            }
            if (usb_host_interface_claim(s_client_hdl, s_dev_hdl, s_adb_intf_num, 0) == ESP_OK) { s_intf_claimed = true; found = true; }
            break;
        }
        if (!found) { ESP_LOGW(TAG, "ADB interface not found on USB device"); usb_host_device_close(s_client_hdl, s_dev_hdl); s_dev_hdl = NULL; return; }
        ESP_LOGI(TAG, "ADB interface %d claimed (ep_in=0x%02X ep_out=0x%02X)", s_adb_intf_num, s_ep_in, s_ep_out);
        s_tcp_mode = false;
        /* 【核心修复】抑制重连时只跳过唤醒 session task，不再关闭设备。
           之前直接 close+NULL 会导致后续重试时没有可用设备，握手必败。 */
        if (!s_suppress_reconnect) {
            xEventGroupSetBits(s_events, ADB_DEV_CONNECTED);
        }
    } else if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        ESP_LOGI(TAG, "USB ADB device disconnected");
        s_usb_dev_present = false;
        if (s_dev_hdl) {
            if (s_intf_claimed) usb_host_interface_release(s_client_hdl, s_dev_hdl, s_adb_intf_num);
            usb_host_device_close(s_client_hdl, s_dev_hdl); s_dev_hdl = NULL;
        }
        s_rx_stash_len = 0; s_authed = false; s_suppress_reconnect = false;
        xEventGroupClearBits(s_events, ADB_DEV_CONNECTED | ADB_SESSION_READY);
    }
}

static void usb_lib_task(void *arg) { while (1) { uint32_t f; usb_host_lib_handle_events(portMAX_DELAY, &f); if (f & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all(); } }
static void usb_client_task(void *arg) { while (1) usb_host_client_handle_events(s_client_hdl, portMAX_DELAY); }

static void adb_session_task(void *arg) {
    int fail_streak = 0;
    while (1) {
        xEventGroupWaitBits(s_events, ADB_DEV_CONNECTED, pdTRUE, pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(500));
        if (fail_streak == 0 || (fail_streak % 10) == 0) ESP_LOGI(TAG, "handshake starting (fail_streak=%d)", fail_streak);
        if (adb_connect() == ESP_OK) {
            fail_streak = 0;
            /* 【双弹窗修复】先置会话就绪，再清掉握手期间 handle_usb_wait 反复置位的
               DEV_CONNECTED，避免成功后立刻再握手一次导致手机弹第二次授权窗 */
            xEventGroupSetBits(s_events, ADB_SESSION_READY);
            xEventGroupClearBits(s_events, ADB_DEV_CONNECTED);
        } else {
            fail_streak++;
            if (fail_streak <= 3 || (fail_streak % 10) == 0) ESP_LOGW(TAG, "handshake failed (fail_streak=%d)", fail_streak);
            xEventGroupClearBits(s_events, ADB_SESSION_READY);
            /* 【核心修复】握手失败但设备仍插着时，延时后重新置位让下一轮循环自动重试。
               否则手机一直插着不会再产生 NEW_DEV 事件，session task 将永久挂起。 */
            vTaskDelay(pdMS_TO_TICKS(200));
            if (s_usb_dev_present && !s_suppress_reconnect) {
                xEventGroupSetBits(s_events, ADB_DEV_CONNECTED);
            }
        }
    }
}

void adb_host_clear_suppress(void) { s_suppress_reconnect = false; }

void adb_host_request_retry(void) {
    /* 【核心修复】设备在位且接口已声明、但会话未就绪时，主动重设事件位唤醒 session task。
       覆盖两种死等：进等待页时手机已插着（不会再有 NEW_DEV 事件）；
       或首次握手被抑制标志吞掉后手机一直插着。 */
    if (s_events && s_usb_dev_present && s_dev_hdl && s_intf_claimed &&
        !s_suppress_reconnect && !(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) {
        xEventGroupSetBits(s_events, ADB_DEV_CONNECTED);
    }
}

esp_err_t adb_host_start(void) {
    if (s_host_inited) return ESP_OK;
    s_events = xEventGroupCreate(); s_tx_mutex = xSemaphoreCreateMutex();
    s_adb_mutex = xSemaphoreCreateMutex(); /* 【v63】全局事务锁 */
    ESP_ERROR_CHECK(adb_crypto_init());
    usb_host_config_t host_cfg = { .skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL3 };
    ESP_ERROR_CHECK(usb_host_install(&host_cfg));
    usb_host_client_config_t client_cfg = { .is_synchronous = false, .max_num_event_msg = 5, .async = { .client_event_callback = usb_client_event_cb, .callback_arg = NULL } };
    ESP_ERROR_CHECK(usb_host_client_register(&client_cfg, &s_client_hdl));
    /* 【v64】双核拆分：ADB/USB底层全部钉到Core 1，Core 0留给HTTP/WS交互层 */
    xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(usb_client_task, "usb_cli", 4096, NULL, 4, NULL, 1);
    xTaskCreatePinnedToCore(adb_session_task, "adb_sess", 16384, NULL, 3, NULL, 1);
    s_host_inited = true; return ESP_OK;
}

/* 【v63】全局事务锁实现：HTTP handler/WS shell/sync通道共用单socket，必须互斥 */
void adb_host_lock(void) { if (s_adb_mutex) xSemaphoreTake(s_adb_mutex, portMAX_DELAY); }
void adb_host_unlock(void) { if (s_adb_mutex) xSemaphoreGive(s_adb_mutex); }

bool adb_host_is_connected(void) { return s_events && (xEventGroupGetBits(s_events) & ADB_SESSION_READY); }

esp_err_t adb_tcp_start(const char *ip, int port) {
    if (!s_tcp_mode) {
        if (!s_events) s_events = xEventGroupCreate();
        if (!s_tx_mutex) s_tx_mutex = xSemaphoreCreateMutex();
        ESP_ERROR_CHECK(adb_crypto_init());
    }
    if (!adb_tcp_connect(ip, port)) return ESP_FAIL;
    s_tcp_mode = true;
    strncpy(s_current_ip, ip, sizeof(s_current_ip)-1);
    xEventGroupClearBits(s_events, ADB_SESSION_READY);
    if (adb_connect() == ESP_OK) {
        xEventGroupSetBits(s_events, ADB_SESSION_READY); return ESP_OK;
    } else {
        adb_tcp_disconnect(); s_tcp_mode = false; return ESP_FAIL;
    }
}

void adb_tcp_stop(void) {
    if (s_tcp_mode) {
        adb_tcp_disconnect(); s_tcp_mode = false;
        if (s_events) xEventGroupClearBits(s_events, ADB_SESSION_READY);
    }
}

bool adb_tcp_is_ready(void) { return s_tcp_mode && s_events && (xEventGroupGetBits(s_events) & ADB_SESSION_READY); }

void adb_host_reset_session(void) {
    s_local_id = 0; s_remote_id = 0; s_rx_stash_len = 0; s_authed = false;
    s_suppress_reconnect = true;
    if (s_events) xEventGroupClearBits(s_events, ADB_DEV_CONNECTED | ADB_SESSION_READY);
    ESP_LOGI(TAG, "ADB session state forcefully reset (reconnect suppressed).");
}

bool adb_host_is_usb_plugged(void) { return s_usb_dev_present; }

const char* adb_tcp_get_current_ip(void) {
    return s_current_ip;
}

/* 【v60-隔离id】get_serial用局部lid，不污染全局流 */
esp_err_t adb_host_get_serial(char *sn_out, size_t max_len) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    sn_out[0] = '\0';
    uint32_t lid = ++s_local_id;
    char *service = malloc(256); snprintf(service, 256, "shell:getprop ro.serialno");
    esp_err_t err = adb_send_msg(A_OPEN, lid, 0, service, strlen(service) + 1);
    free(service);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp;
    if (adb_wait_okay(lid, &resp, 15000) != ESP_OK) return ESP_FAIL;

    uint8_t *output = malloc(4097); bool found = false;
    if (!output) return ESP_ERR_NO_MEM;
    while (1) {
        size_t out_len = 0;
        if (adb_recv_msg(&resp, output, 4096, &out_len, 15000) != ESP_OK) break;
        if (resp.command == A_WRTE) {
            if (resp.arg1 != lid) { adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0); continue; }
            if (out_len > 0) {
                output[out_len] = 0;
                // 过滤掉回车换行
                int i = 0, j = 0;
                while(output[i] && j < max_len - 1) {
                    if(output[i] != '\n' && output[i] != '\r') sn_out[j++] = output[i];
                    i++;
                }
                sn_out[j] = '\0';
                if (j > 0) found = true;
            }
            adb_send_msg(A_OKAY, lid, resp.arg0, NULL, 0);
        } else if (resp.command == A_CLSE) {
            if (resp.arg1 != lid) continue;
            adb_send_msg(A_CLSE, lid, resp.arg0, NULL, 0); break;
        }
    }
    free(output);
    return found ? ESP_OK : ESP_FAIL;
}

/* 【批次3-sync通道】通过 A_OPEN "sync:" 建立 ADB sync 子流，供 adb_sync.c 调用 */
static uint32_t s_sync_local_id = 0;
static uint32_t s_sync_remote_id = 0;
/* 【批次3】sync 接收累积缓冲：WRTE 可能比请求大或跨边界拆分，攒起来按字节精确取用，防丢包 */
static uint8_t *s_sync_rx_buf = NULL;
static size_t s_sync_rx_len = 0;

esp_err_t adb_host_sync_open(void) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    /* 【批次3】分配累积缓冲区（优先 PSRAM），容量取 ADB_MAXDATA，可完整吞下一条最大 WRTE */
    if (!s_sync_rx_buf) {
        s_sync_rx_buf = heap_caps_malloc(ADB_MAXDATA, MALLOC_CAP_SPIRAM);
        if (!s_sync_rx_buf) {
            ESP_LOGW(TAG, "sync rx buf PSRAM 分配失败，回退内部 RAM");
            s_sync_rx_buf = malloc(ADB_MAXDATA);
        }
        if (!s_sync_rx_buf) return ESP_ERR_NO_MEM;
    }
    s_sync_rx_len = 0;
    s_sync_local_id = ++s_local_id; /* 与 shell 流共用全局 ID，避免与残留 shell 流撞号 */
    const char *svc = "sync:";
    esp_err_t err = adb_send_msg(A_OPEN, s_sync_local_id, 0, svc, strlen(svc) + 1);
    if (err != ESP_OK) return err;

    adb_msg_header_t resp;
    size_t resp_len = 0;
    if (adb_wait_okay(s_sync_local_id, &resp, 15000) != ESP_OK) return ESP_FAIL;
    s_sync_remote_id = resp.arg0;
    return ESP_OK;
}

esp_err_t adb_host_sync_close(void) {
    if (s_sync_local_id == 0) return ESP_OK;
    esp_err_t err = adb_send_msg(A_CLSE, s_sync_local_id, s_sync_remote_id, NULL, 0);
    s_sync_local_id = 0;
    s_sync_remote_id = 0;
    /* 【批次3】释放累积缓冲，防止反复 pull/push 造成内存堆积 */
    if (s_sync_rx_buf) { free(s_sync_rx_buf); s_sync_rx_buf = NULL; }
    s_sync_rx_len = 0;
    return err;
}

esp_err_t adb_host_sync_write(const uint8_t *data, size_t len) {
    if (s_sync_local_id == 0) return ESP_ERR_INVALID_STATE;
    /* ADB WRTE 单条最大 ADB_MAXDATA，超过需要分片 */
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = (len - offset > ADB_MAXDATA) ? ADB_MAXDATA : (len - offset);
        esp_err_t err = adb_send_msg(A_WRTE, s_sync_local_id, s_sync_remote_id, data + offset, chunk);
        if (err != ESP_OK) return err;
        /* 【v65】等OKAY但容忍杂讯：旧流残余的WRTE/CLSE直接跳过不再一刀切失败，
           对其他流的WRTE回ACK防adbd卡死——102MB大文件1600次往返里踩中一条杂讯就崩的根因 */
        adb_msg_header_t resp;
        size_t resp_len = 0;
        int64_t ack_deadline = (int64_t)esp_log_timestamp() + 60000;
        bool got_okay = false;
        while (!got_okay) {
            int remain = (int)(ack_deadline - (int64_t)esp_log_timestamp());
            if (remain <= 0) { ESP_LOGW(TAG, "sync write: ACK timeout (lid=%u remain=%u)", (unsigned)s_sync_local_id, (unsigned)(len - offset)); return ESP_FAIL; }
            if (adb_recv_msg(&resp, NULL, 0, &resp_len, remain) != ESP_OK) { ESP_LOGW(TAG, "sync write: recv failed (lid=%u)", (unsigned)s_sync_local_id); return ESP_FAIL; }
            if (resp.command == A_OKAY && resp.arg1 == s_sync_local_id) {
                got_okay = true;
            } else if (resp.command == A_WRTE) {
                adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0); /* 别的流的数据，回ACK跳过 */
            } else if (resp.command == A_CLSE && resp.arg1 == s_sync_local_id) {
                ESP_LOGW(TAG, "sync write: stream closed by device (lid=%u)", (unsigned)s_sync_local_id);
                return ESP_FAIL;
            }
            /* 其他流的 ACK/CLSE 忽略，继续等本chunk的OKAY */
        }
        offset += chunk;
    }
    return ESP_OK;
}

/* 【批次3】按字节精确读取 sync 子流：
 * WRTE 边界与 sync 协议边界不对齐（例如 8 字节 DATA 头可能被拆进两个 WRTE，
 * 或一个 64KB WRTE 里装着多段 sync 报文），先把整条 WRTE 收进累积缓冲，
 * 再按需取走，剩余留到下次，杜绝跨包丢字节。 */
int adb_host_sync_read(uint8_t *buf, size_t max_len, int timeout_ms) {
    if (s_sync_local_id == 0 || !s_sync_rx_buf) return -1;
    int64_t deadline = (int64_t)esp_log_timestamp() + timeout_ms;

    /* 缓冲空了就继续收 WRTE 填满它 */
    while (s_sync_rx_len == 0) {
        int remain = (int)(deadline - (int64_t)esp_log_timestamp());
        if (remain <= 0) return -1;
        adb_msg_header_t resp;
        size_t actual = 0;
        esp_err_t err = adb_recv_msg(&resp, s_sync_rx_buf, ADB_MAXDATA, &actual, remain);
        if (err != ESP_OK) return -1;
        if (resp.command == A_WRTE) {
            if (resp.arg1 != s_sync_local_id) {
                adb_send_msg(A_OKAY, resp.arg1, resp.arg0, NULL, 0);
                continue;
            }
            /* 回 ACK */
            adb_send_msg(A_OKAY, s_sync_local_id, resp.arg0, NULL, 0);
            s_sync_rx_len = actual;
        } else if (resp.command == A_CLSE) {
            if (resp.arg1 != s_sync_local_id) continue;
            adb_send_msg(A_CLSE, s_sync_local_id, resp.arg0, NULL, 0);
            return 0; /* EOF */
        }
        /* 其余消息忽略，继续等本流的数据 */
    }

    size_t take = (s_sync_rx_len < max_len) ? s_sync_rx_len : max_len;
    memcpy(buf, s_sync_rx_buf, take);
    memmove(s_sync_rx_buf, s_sync_rx_buf + take, s_sync_rx_len - take);
    s_sync_rx_len -= take;
    return (int)take;
}

/* 【批次4-adb forward】专用 forward 流：独立 id 段，与 shell/sync 隔离，避免并发撞流 */
static uint32_t s_fwd_local_id = 0;
static uint32_t s_fwd_remote_id = 0;
static uint32_t s_fwd_seed = 0x2000;

esp_err_t adb_host_forward_open(const char *service) {
    if (!(xEventGroupGetBits(s_events) & ADB_SESSION_READY)) return ESP_ERR_INVALID_STATE;
    if (s_fwd_local_id != 0) return ESP_ERR_INVALID_STATE; /* 上一条 forward 未关闭 */
    s_fwd_seed++;
    s_fwd_local_id = s_fwd_seed;
    esp_err_t err = adb_send_msg(A_OPEN, s_fwd_local_id, 0, service, strlen(service) + 1);
    if (err != ESP_OK) { s_fwd_local_id = 0; return err; }
    adb_msg_header_t resp; size_t resp_len = 0;
    if (adb_recv_msg(&resp, NULL, 0, &resp_len, 5000) != ESP_OK) { s_fwd_local_id = 0; return ESP_FAIL; }
    if (resp.command == A_OKAY) { s_fwd_remote_id = resp.arg0; return ESP_OK; }
    s_fwd_local_id = 0; s_fwd_remote_id = 0;
    return ESP_FAIL;
}

esp_err_t adb_host_forward_write(const uint8_t *data, size_t len) {
    if (s_fwd_local_id == 0) return ESP_ERR_INVALID_STATE;
    size_t off = 0;
    while (off < len) {
        size_t chunk = (len - off > ADB_MAXDATA) ? ADB_MAXDATA : (len - off);
        if (adb_send_msg(A_WRTE, s_fwd_local_id, s_fwd_remote_id, data + off, chunk) != ESP_OK) return ESP_FAIL;
        adb_msg_header_t resp; size_t rl = 0;
        if (adb_recv_msg(&resp, NULL, 0, &rl, 10000) != ESP_OK) return ESP_FAIL;
        if (resp.command != A_OKAY) return ESP_FAIL;
        off += chunk;
    }
    return ESP_OK;
}

/* 读 forward 流：>0 数据量并回 ACK；0=对端 CLSE(EOF)；-1=超时/错误 */
int adb_host_forward_read(uint8_t *buf, size_t max_len, int timeout_ms) {
    if (s_fwd_local_id == 0) return -1;
    adb_msg_header_t resp; size_t actual = 0;
    if (adb_recv_msg(&resp, buf, max_len, &actual, timeout_ms) != ESP_OK) return -1;
    if (resp.command == A_WRTE) {
        adb_send_msg(A_OKAY, s_fwd_local_id, resp.arg0, NULL, 0);
        return (int)actual;
    }
    if (resp.command == A_CLSE) {
        adb_send_msg(A_CLSE, s_fwd_local_id, resp.arg0, NULL, 0);
        s_fwd_local_id = 0; s_fwd_remote_id = 0;
        return 0;
    }
    return -1;
}

void adb_host_forward_close(void) {
    if (s_fwd_local_id == 0) return;
    adb_send_msg(A_CLSE, s_fwd_local_id, s_fwd_remote_id, NULL, 0);
    s_fwd_local_id = 0; s_fwd_remote_id = 0;
}
