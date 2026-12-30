#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>

esp_err_t adb_crypto_init(void);
esp_err_t adb_crypto_sign_token(const uint8_t *token, size_t token_len, uint8_t *signature, size_t *sig_len);
esp_err_t adb_crypto_get_public_key(uint8_t *pubkey, size_t *pubkey_len);
esp_err_t adb_crypto_get_public_key_payload(uint8_t *out, size_t *out_len);
