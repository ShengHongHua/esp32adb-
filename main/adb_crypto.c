// ESP-IDF v6.1 / Mbed TLS 4.x 适配：
// 密钥生成/保存/签名全部走 PSA Crypto；
// 公钥负载所需的 N/E 由 psa_export_public_key 的 DER 用公开 ASN.1 接口解析；
// RR = 2^4096 mod N 用纯 C u32 小端数组循环加倍取模实现，不依赖 mbedtls_mpi。
#include "adb_crypto.h"
#include "esp_log.h"
#include "syslog.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "mbedtls/pk.h"
#include "mbedtls/asn1.h"
#include "mbedtls/base64.h"
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>

static const char *TAG = "adb_crypto";

#define ADB_KEY_BITS    2048
#define ADB_N_BYTES     (ADB_KEY_BITS / 8)
#define ADB_N_WORDS     (ADB_N_BYTES / 4)
#define ADB_PUBKEY_LEN  (8 + 2 * ADB_N_BYTES + 4)
#define ADB_SIG_ALG     PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_1)
/* RSA-2048 私钥 DER（PKCS#1/PKCS#8）长度范围，用于拒绝缺失/截断/位数不对的 NVS 密钥 */
#define ADB_KEY_DER_MIN 1100
#define ADB_KEY_DER_MAX 1400

static mbedtls_svc_key_id_t s_key_id = MBEDTLS_SVC_KEY_ID_INIT;
static bool s_key_ready = false;

static uint32_t modinv32(uint32_t a)
{
    uint32_t x = 1;
    for (int i = 0; i < 5; i++) x *= 2 - a * x;
    return x;
}

// RR = 2^(2*2048) mod N，纯 C 实现：x=1 重复 4096 次 x=(2x) mod N
static void rr_mod_n(const uint8_t *n_le, uint8_t *rr_le)
{
    uint32_t Nw[ADB_N_WORDS], x[ADB_N_WORDS], t[ADB_N_WORDS];
    for (int i = 0; i < ADB_N_WORDS; i++) {
        Nw[i] = (uint32_t)n_le[i*4] | ((uint32_t)n_le[i*4+1]<<8) |
                ((uint32_t)n_le[i*4+2]<<16) | ((uint32_t)n_le[i*4+3]<<24);
    }
    memset(x, 0, sizeof(x));
    x[0] = 1;
    for (int bit = 0; bit < 2 * ADB_KEY_BITS; bit++) {
        uint32_t carry = 0;
        for (int j = 0; j < ADB_N_WORDS; j++) {
            uint32_t nc = x[j] >> 31;
            x[j] = (x[j] << 1) | carry;
            carry = nc;
        }
        if (carry) {
            uint32_t c = 1;
            for (int j = 0; j < ADB_N_WORDS; j++) {
                uint64_t s = (uint64_t)(~Nw[j]) + c;
                t[j] = (uint32_t)s; c = (uint32_t)(s >> 32);
            }
            c = 0;
            for (int j = 0; j < ADB_N_WORDS; j++) {
                uint64_t s = (uint64_t)x[j] + t[j] + c;
                x[j] = (uint32_t)s; c = (uint32_t)(s >> 32);
            }
        } else {
            int ge = 1;
            for (int j = ADB_N_WORDS - 1; j >= 0; j--) {
                if (x[j] > Nw[j]) { ge = 1; break; }
                if (x[j] < Nw[j]) { ge = 0; break; }
            }
            if (ge) {
                uint32_t borrow = 0;
                for (int j = 0; j < ADB_N_WORDS; j++) {
                    uint64_t s = (uint64_t)x[j] - Nw[j] - borrow;
                    x[j] = (uint32_t)s; borrow = (uint32_t)(s >> 63);
                }
            }
        }
    }
    for (int i = 0; i < ADB_N_WORDS; i++) {
        rr_le[i*4]   = (uint8_t)(x[i] & 0xFF);
        rr_le[i*4+1] = (uint8_t)((x[i]>>8) & 0xFF);
        rr_le[i*4+2] = (uint8_t)((x[i]>>16) & 0xFF);
        rr_le[i*4+3] = (uint8_t)((x[i]>>24) & 0xFF);
    }
}

static void fill_key_attrs(psa_key_attributes_t *attr, bool with_bits)
{
    psa_set_key_usage_flags(attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(attr, ADB_SIG_ALG);
    psa_set_key_type(attr, PSA_KEY_TYPE_RSA_KEY_PAIR);
    if (with_bits) psa_set_key_bits(attr, ADB_KEY_BITS);
}

static bool key_id_is_rsa2048(mbedtls_svc_key_id_t id)
{
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    if (psa_get_key_attributes(id, &a) != PSA_SUCCESS) return false;
    bool ok = (psa_get_key_bits(&a) == ADB_KEY_BITS);
    psa_reset_key_attributes(&a);
    return ok;
}

/* 对导入的密钥做一次真实的签名/验签自检，确认私钥与其公钥匹配且可用 */
static bool key_id_self_test(mbedtls_svc_key_id_t id)
{
    static const uint8_t digest[20] = {
        0x5a,0x1f,0x3c,0x77,0x91,0x02,0xbe,0x44,0x0d,0x68,
        0xa9,0x33,0xce,0x10,0x85,0x6b,0x21,0xf4,0x9c,0x07
    };
    uint8_t sig[ADB_N_BYTES];
    size_t sig_len = 0;
    if (psa_sign_hash(id, ADB_SIG_ALG, digest, sizeof(digest), sig, sizeof(sig), &sig_len) != PSA_SUCCESS) return false;
    if (psa_verify_hash(id, ADB_SIG_ALG, digest, sizeof(digest), sig, sig_len) != PSA_SUCCESS) return false;
    return true;
}

esp_err_t adb_crypto_init(void)
{
    if (s_key_ready) return ESP_OK;
    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) { ESP_LOGE(TAG, "psa_crypto_init: %d", (int)st); syslog_err("crypto", "psa_crypto_init failed"); return ESP_FAIL; }

    nvs_handle_t nvs;
    size_t der_len = 0;
    uint8_t *der = NULL;
    bool loaded = false;

    if (nvs_open("adb_key", NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_blob(nvs, "rsa_key", NULL, &der_len) == ESP_OK &&
            der_len >= ADB_KEY_DER_MIN && der_len <= ADB_KEY_DER_MAX) {
            der = malloc(der_len);
            if (der && nvs_get_blob(nvs, "rsa_key", der, &der_len) == ESP_OK) {
                psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
                fill_key_attrs(&attr, false);
                mbedtls_svc_key_id_t tmp = MBEDTLS_SVC_KEY_ID_INIT;
                st = psa_import_key(&attr, der, der_len, &tmp);
                if (st == PSA_SUCCESS) {
                    if (key_id_is_rsa2048(tmp) && key_id_self_test(tmp)) { s_key_id = tmp; loaded = true; }
                    else psa_destroy_key(tmp);
                }
                if (!loaded) {
                    mbedtls_pk_context pk; mbedtls_pk_init(&pk);
                    if (mbedtls_pk_parse_key(&pk, der, der_len, NULL, 0) == 0) {
                        psa_key_attributes_t a2 = PSA_KEY_ATTRIBUTES_INIT;
                        fill_key_attrs(&a2, false);
                        mbedtls_svc_key_id_t tmp2 = MBEDTLS_SVC_KEY_ID_INIT;
                        if (mbedtls_pk_import_into_psa(&pk, &a2, &tmp2) == 0) {
                            if (key_id_is_rsa2048(tmp2) && key_id_self_test(tmp2)) { s_key_id = tmp2; loaded = true; }
                            else psa_destroy_key(tmp2);
                        }
                    }
                    mbedtls_pk_free(&pk);
                }
                if (loaded) ESP_LOGI(TAG, "RSA key loaded from NVS (%u B)", (unsigned)der_len);
                else ESP_LOGW(TAG, "NVS key invalid (len=%u B, not RSA-2048), regenerating", (unsigned)der_len);
            }
        }
        nvs_close(nvs);
    }
    free(der);

    if (!loaded) {
        ESP_LOGI(TAG, "Generating RSA-2048 key pair...");
        psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
        fill_key_attrs(&attr, true);
        st = psa_generate_key(&attr, &s_key_id);
        if (st != PSA_SUCCESS) { ESP_LOGE(TAG, "gen_key: %d", (int)st); syslog_err("crypto", "gen_key failed"); return ESP_FAIL; }
        size_t cap = PSA_EXPORT_KEY_OUTPUT_SIZE(PSA_KEY_TYPE_RSA_KEY_PAIR, ADB_KEY_BITS);
        uint8_t *exp = malloc(cap);
        if (!exp) return ESP_ERR_NO_MEM;
        size_t exp_len = 0;
        st = psa_export_key(s_key_id, exp, cap, &exp_len);
        if (st != PSA_SUCCESS) { free(exp); return ESP_FAIL; }
        if (nvs_open("adb_key", NVS_READWRITE, &nvs) == ESP_OK) {
            nvs_set_blob(nvs, "rsa_key", exp, exp_len);
            nvs_commit(nvs); nvs_close(nvs);
            ESP_LOGI(TAG, "RSA key saved (%u B)", (unsigned)exp_len);
        }
        free(exp);
    }
    if (!key_id_self_test(s_key_id)) {
        ESP_LOGE(TAG, "generated key failed sign/verify self-test");
        return ESP_FAIL;
    }
    s_key_ready = true;
    return ESP_OK;
}

/* 【密钥检查】NVS 中是否存在可导入、长度为 RSA-2048 且位数为 2048 的密钥。
   启动时用它判断是否需要先走彩蛋流程重新生成密钥。 */
bool adb_crypto_has_valid_key(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    nvs_handle_t nvs;
    size_t der_len = 0;
    uint8_t *der = NULL;
    bool ok = false;
    if (nvs_open("adb_key", NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_blob(nvs, "rsa_key", NULL, &der_len) == ESP_OK &&
            der_len >= ADB_KEY_DER_MIN && der_len <= ADB_KEY_DER_MAX) {
            der = malloc(der_len);
            if (der && nvs_get_blob(nvs, "rsa_key", der, &der_len) == ESP_OK) {
                psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
                fill_key_attrs(&attr, false);
                mbedtls_svc_key_id_t tmp = MBEDTLS_SVC_KEY_ID_INIT;
                if (psa_import_key(&attr, der, der_len, &tmp) == PSA_SUCCESS) {
                    ok = key_id_is_rsa2048(tmp) && key_id_self_test(tmp);
                    psa_destroy_key(tmp);
                }
                if (!ok) {
                    mbedtls_pk_context pk; mbedtls_pk_init(&pk);
                    if (mbedtls_pk_parse_key(&pk, der, der_len, NULL, 0) == 0) {
                        psa_key_attributes_t a2 = PSA_KEY_ATTRIBUTES_INIT;
                        fill_key_attrs(&a2, false);
                        mbedtls_svc_key_id_t tmp2 = MBEDTLS_SVC_KEY_ID_INIT;
                        if (mbedtls_pk_import_into_psa(&pk, &a2, &tmp2) == 0) {
                            ok = key_id_is_rsa2048(tmp2) && key_id_self_test(tmp2);
                            psa_destroy_key(tmp2);
                        }
                    }
                    mbedtls_pk_free(&pk);
                }
            }
        }
        nvs_close(nvs);
    }
    if (!ok) ESP_LOGW(TAG, "NVS key validation failed (len=%u, import/bits/sign-verify)", (unsigned)der_len);
    else ESP_LOGI(TAG, "NVS key validation OK (RSA-2048, sign/verify self-test passed)");
    free(der);
    return ok;
}

/* 【彩蛋】生成全新的 RSA 密钥并写入 NVS。
   使用独立的临时 PSA key id，不碰运行期 s_key_id，避免和正在进行的 ADB 签名冲突；
   新密钥在重启后由 adb_crypto_init() 从 NVS 加载生效。 */
esp_err_t adb_crypto_regenerate(void)
{
    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) { ESP_LOGE(TAG, "psa_crypto_init: %d", (int)st); return ESP_FAIL; }

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    fill_key_attrs(&attr, true);
    mbedtls_svc_key_id_t new_id = MBEDTLS_SVC_KEY_ID_INIT;
    st = psa_generate_key(&attr, &new_id);
    if (st != PSA_SUCCESS) { ESP_LOGE(TAG, "regen: psa_generate_key failed: %d", (int)st); return ESP_FAIL; }

    size_t cap = PSA_EXPORT_KEY_OUTPUT_SIZE(PSA_KEY_TYPE_RSA_KEY_PAIR, ADB_KEY_BITS);
    uint8_t *exp = malloc(cap);
    if (!exp) { psa_destroy_key(new_id); return ESP_ERR_NO_MEM; }
    size_t exp_len = 0;
    st = psa_export_key(new_id, exp, cap, &exp_len);
    if (st != PSA_SUCCESS) { free(exp); psa_destroy_key(new_id); return ESP_FAIL; }

    esp_err_t ret = ESP_FAIL;
    nvs_handle_t nvs;
    if (nvs_open("adb_key", NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_erase_all(nvs);
        if (nvs_set_blob(nvs, "rsa_key", exp, exp_len) == ESP_OK && nvs_commit(nvs) == ESP_OK) {
            ret = ESP_OK;
        }
        nvs_close(nvs);
    }
    free(exp);
    psa_destroy_key(new_id);
    if (ret == ESP_OK) ESP_LOGI(TAG, "new RSA key generated and saved (%u B)", (unsigned)exp_len);
    return ret;
}

esp_err_t adb_crypto_sign_token(const uint8_t *token, size_t token_len,
                                uint8_t *signature, size_t *sig_len)
{
    if (!s_key_ready) return ESP_ERR_INVALID_STATE;
    /* 【官方语义】AOSP client/auth.cpp 用 RSA_sign(NID_sha1, token, 20)：
       20 字节 token 本身被当作 SHA-1 摘要，不再哈希。
       psa_sign_hash(PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_1)) 同样接收预计算摘要
       （ESP-IDF 内部 mbedtls_rsa_pkcs1_sign 只做 DigestInfo 包装，不再哈希），
       因此这里直接把 token 作为 20 字节摘要传入。 */
    if (token_len != 20) return ESP_ERR_INVALID_ARG;
    size_t out_len = 0;
    psa_status_t st = psa_sign_hash(s_key_id, ADB_SIG_ALG, token, token_len, signature, ADB_N_BYTES, &out_len);
    if (st != PSA_SUCCESS) return ESP_FAIL;
    *sig_len = out_len;
    return ESP_OK;
}

/* 旧写法（先 SHA-1(token) 再签摘要）。仅作为部分设备的兼容重试。 */
esp_err_t adb_crypto_sign_token_legacy(const uint8_t *token, size_t token_len,
                                       uint8_t *signature, size_t *sig_len)
{
    if (!s_key_ready) return ESP_ERR_INVALID_STATE;
    uint8_t hash[20]; size_t hash_len = 0;
    psa_status_t st = psa_hash_compute(PSA_ALG_SHA_1, token, token_len, hash, sizeof(hash), &hash_len);
    if (st != PSA_SUCCESS || hash_len != 20) return ESP_FAIL;
    size_t out_len = 0;
    st = psa_sign_hash(s_key_id, ADB_SIG_ALG, hash, hash_len, signature, ADB_N_BYTES, &out_len);
    if (st != PSA_SUCCESS) return ESP_FAIL;
    *sig_len = out_len;
    return ESP_OK;
}

static esp_err_t rsa_pub_from_der(const uint8_t *der, size_t der_len,
                                  const uint8_t **n_raw, size_t *n_len,
                                  const uint8_t **e_raw, size_t *e_len)
{
    unsigned char *p = (unsigned char *)der;
    const unsigned char *end = der + der_len;
    size_t l = 0;
    if (mbedtls_asn1_get_tag(&p, end, &l, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
        return ESP_FAIL;
    end = p + l;
    if (mbedtls_asn1_get_tag(&p, end, &l, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) == 0) {
        p += l;
        if (mbedtls_asn1_get_tag(&p, end, &l, MBEDTLS_ASN1_BIT_STRING) != 0) return ESP_FAIL;
        if (l < 2) return ESP_FAIL;
        p += 1; l -= 1;
        const unsigned char *bs_end = p + l;
        if (mbedtls_asn1_get_tag(&p, bs_end, &l, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
            return ESP_FAIL;
        end = p + l;
    }
    if (mbedtls_asn1_get_tag(&p, end, n_len, MBEDTLS_ASN1_INTEGER) != 0) return ESP_FAIL;
    *n_raw = p; p += *n_len;
    if (mbedtls_asn1_get_tag(&p, end, e_len, MBEDTLS_ASN1_INTEGER) != 0) return ESP_FAIL;
    *e_raw = p;
    return ESP_OK;
}

esp_err_t adb_crypto_get_public_key_payload(uint8_t *out, size_t *out_len)
{
    if (!s_key_ready) return ESP_ERR_INVALID_STATE;
    uint8_t pub_der[512]; size_t pub_der_len = 0;
    psa_status_t st = psa_export_public_key(s_key_id, pub_der, sizeof(pub_der), &pub_der_len);
    if (st != PSA_SUCCESS) return ESP_FAIL;

    const uint8_t *n_raw = NULL, *e_raw = NULL;
    size_t n_raw_len = 0, e_raw_len = 0;
    if (rsa_pub_from_der(pub_der, pub_der_len, &n_raw, &n_raw_len, &e_raw, &e_raw_len) != ESP_OK)
        return ESP_FAIL;
    while (n_raw_len > 0 && *n_raw == 0x00) { n_raw++; n_raw_len--; }
    if (n_raw_len != ADB_N_BYTES || e_raw_len == 0 || e_raw_len > 4) return ESP_FAIL;

    uint8_t *raw = malloc(ADB_PUBKEY_LEN);
    if (!raw) return ESP_ERR_NO_MEM;
    memset(raw, 0, ADB_PUBKEY_LEN);

    uint32_t len_words = ADB_N_BYTES / 4;
    memcpy(raw, &len_words, 4);

    uint8_t *n_le = raw + 8;
    for (size_t i = 0; i < ADB_N_BYTES; i++) n_le[i] = n_raw[ADB_N_BYTES - 1 - i];

    uint32_t n0 = (uint32_t)n_le[0] | ((uint32_t)n_le[1]<<8) |
                  ((uint32_t)n_le[2]<<16) | ((uint32_t)n_le[3]<<24);
    uint32_t n0inv = (uint32_t)(0u - modinv32(n0));
    memcpy(raw + 4, &n0inv, 4);

    rr_mod_n(n_le, raw + 8 + ADB_N_BYTES);

    uint32_t e_val = 0;
    for (size_t i = 0; i < e_raw_len; i++) e_val = (e_val << 8) | e_raw[i];
    memcpy(raw + 8 + 2 * ADB_N_BYTES, &e_val, 4);

    char b64[1024]; size_t b64_len = 0;
    esp_err_t err = ESP_FAIL;
    if (mbedtls_base64_encode((unsigned char*)b64, sizeof(b64), &b64_len, raw, ADB_PUBKEY_LEN) != 0)
        goto done;
    const char *host = " esp32@adb";
    size_t host_len = strlen(host);
    if (b64_len + host_len + 1 > 1400) goto done;
    memcpy(out, b64, b64_len);
    memcpy(out + b64_len, host, host_len);
    out[b64_len + host_len] = '\0';
    *out_len = b64_len + host_len;
    err = ESP_OK;
done:
    free(raw);
    return err;
}

esp_err_t adb_crypto_get_public_key(uint8_t *pubkey, size_t *pubkey_len)
{
    return adb_crypto_get_public_key_payload(pubkey, pubkey_len);
}

esp_err_t adb_crypto_get_private_key_der(uint8_t *out, size_t *out_len)
{
    if (!out || !out_len) return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    if (nvs_open("adb_key", NVS_READONLY, &nvs) != ESP_OK) return ESP_ERR_NOT_FOUND;
    size_t len = 0;
    esp_err_t err = nvs_get_blob(nvs, "rsa_key", NULL, &len);
    if (err != ESP_OK || len > *out_len) { nvs_close(nvs); return ESP_ERR_INVALID_SIZE; }
    err = nvs_get_blob(nvs, "rsa_key", out, &len);
    nvs_close(nvs);
    if (err != ESP_OK) return err;
    *out_len = len;
    return ESP_OK;
}
