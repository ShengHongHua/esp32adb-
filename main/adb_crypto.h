#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

esp_err_t adb_crypto_init(void);
/* 【彩蛋】生成新的 RSA 密钥并写入 NVS；不替换当前运行期的 PSA 句柄，重启后生效 */
esp_err_t adb_crypto_regenerate(void);
/* 检查 NVS 密钥是否存在、DER 长度是否为 RSA-2048 范围且位数为 2048 */
bool adb_crypto_has_valid_key(void);
esp_err_t adb_crypto_sign_token(const uint8_t *token, size_t token_len, uint8_t *signature, size_t *sig_len);
/* 旧写法：先 SHA-1(token) 再签摘要，仅作为设备兼容重试 */
esp_err_t adb_crypto_sign_token_legacy(const uint8_t *token, size_t token_len, uint8_t *signature, size_t *sig_len);
esp_err_t adb_crypto_get_public_key(uint8_t *pubkey, size_t *pubkey_len);
esp_err_t adb_crypto_get_public_key_payload(uint8_t *out, size_t *out_len);
/* 导出 NVS 中保存的 ADB 私钥 DER（用于交给手机 helper APK 连接本机 adbd 执行 pm uninstall / shell） */
esp_err_t adb_crypto_get_private_key_der(uint8_t *out, size_t *out_len);
