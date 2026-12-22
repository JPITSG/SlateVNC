// AES-GCM for TLS records from Windows CNG, which processes many blocks at a
// time. The library's own version handles them singly and is several times slower.
#include <windows.h>
#include <bcrypt.h>
#include <mbedtls/gcm.h>
#include <mbedtls/platform_util.h>

namespace {
BCRYPT_ALG_HANDLE algorithm() {
    static const BCRYPT_ALG_HANDLE handle = [] {
        BCRYPT_ALG_HANDLE h{};
        wchar_t mode[] = BCRYPT_CHAIN_MODE_GCM;
        if (BCryptOpenAlgorithmProvider(&h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) return h;
        if (BCryptSetProperty(h, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(mode), sizeof(mode), 0) < 0) {
            BCryptCloseAlgorithmProvider(h, 0);
            h = {};
        }
        return h;
    }();
    return handle;
}
struct Parameters : BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO {
    Parameters(const unsigned char* iv, size_t ivSize, const unsigned char* data, size_t dataSize,
               const unsigned char* tag, size_t tagSize)
        : BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO{} {
        BCRYPT_INIT_AUTH_MODE_INFO(*this);
        pbNonce = const_cast<PUCHAR>(iv);
        cbNonce = ULONG(ivSize);
        pbAuthData = const_cast<PUCHAR>(data);
        cbAuthData = ULONG(dataSize);
        pbTag = const_cast<PUCHAR>(tag);
        cbTag = ULONG(tagSize);
    }
};
} // namespace

extern "C" {
void mbedtls_gcm_init(mbedtls_gcm_context* ctx) {
    ctx->key = nullptr;
}
void mbedtls_gcm_free(mbedtls_gcm_context* ctx) {
    if (!ctx || !ctx->key) return;
    BCryptDestroyKey(ctx->key);
    ctx->key = nullptr;
}
int mbedtls_gcm_setkey(mbedtls_gcm_context* ctx, mbedtls_cipher_id_t cipher, const unsigned char* key,
                       unsigned int bits) {
    mbedtls_gcm_free(ctx);
    if (cipher != MBEDTLS_CIPHER_ID_AES || !algorithm()) return MBEDTLS_ERR_GCM_BAD_INPUT;
    BCRYPT_KEY_HANDLE handle{};
    if (BCryptGenerateSymmetricKey(algorithm(), &handle, nullptr, 0, const_cast<PUCHAR>(key), bits / 8, 0) <
        0)
        return MBEDTLS_ERR_GCM_BAD_INPUT;
    ctx->key = handle;
    return 0;
}
int mbedtls_gcm_crypt_and_tag(mbedtls_gcm_context* ctx, int mode, size_t length, const unsigned char* iv,
                              size_t ivSize, const unsigned char* add, size_t addSize,
                              const unsigned char* input, unsigned char* output, size_t tagSize,
                              unsigned char* tag) {
    if (mode != MBEDTLS_GCM_ENCRYPT) return MBEDTLS_ERR_GCM_BAD_INPUT;
    Parameters info(iv, ivSize, add, addSize, tag, tagSize);
    ULONG done = 0;
    return BCryptEncrypt(ctx->key, const_cast<PUCHAR>(input), ULONG(length), &info, nullptr, 0, output,
                         ULONG(length), &done, 0) >= 0 &&
                   done == length
               ? 0
               : MBEDTLS_ERR_GCM_BAD_INPUT;
}
int mbedtls_gcm_auth_decrypt(mbedtls_gcm_context* ctx, size_t length, const unsigned char* iv, size_t ivSize,
                             const unsigned char* add, size_t addSize, const unsigned char* tag,
                             size_t tagSize, const unsigned char* input, unsigned char* output) {
    Parameters info(iv, ivSize, add, addSize, tag, tagSize);
    ULONG done = 0;
    if (BCryptDecrypt(ctx->key, const_cast<PUCHAR>(input), ULONG(length), &info, nullptr, 0, output,
                      ULONG(length), &done, 0) >= 0 &&
        done == length)
        return 0;
    mbedtls_platform_zeroize(output, length);
    return MBEDTLS_ERR_GCM_AUTH_FAILED;
}
// TLS always processes whole records. The library only links these.
int mbedtls_gcm_starts(mbedtls_gcm_context*, int, const unsigned char*, size_t) {
    return MBEDTLS_ERR_GCM_BAD_INPUT;
}
int mbedtls_gcm_update_ad(mbedtls_gcm_context*, const unsigned char*, size_t) {
    return MBEDTLS_ERR_GCM_BAD_INPUT;
}
int mbedtls_gcm_update(mbedtls_gcm_context*, const unsigned char*, size_t, unsigned char*, size_t, size_t*) {
    return MBEDTLS_ERR_GCM_BAD_INPUT;
}
int mbedtls_gcm_finish(mbedtls_gcm_context*, unsigned char*, size_t, size_t*, unsigned char*, size_t) {
    return MBEDTLS_ERR_GCM_BAD_INPUT;
}
}
