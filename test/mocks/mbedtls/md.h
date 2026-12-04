#pragma once

#include <SHA256.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

enum mbedtls_md_type_t {
    MBEDTLS_MD_NONE   = 0,
    MBEDTLS_MD_SHA256 = 6
};

struct mbedtls_md_info_t {
    mbedtls_md_type_t type;
};

struct mbedtls_md_context_t {
    const mbedtls_md_info_t* md_info = nullptr;
    int                      is_hmac = 0;
};

inline const mbedtls_md_info_t* mbedtls_md_info_from_type(mbedtls_md_type_t md_type) {
    static const mbedtls_md_info_t sha256_info{MBEDTLS_MD_SHA256};
    return (md_type == MBEDTLS_MD_SHA256) ? &sha256_info : nullptr;
}

inline void mbedtls_md_init(mbedtls_md_context_t* ctx) {
    if (ctx) *ctx = mbedtls_md_context_t{};
}

inline int mbedtls_md_setup(mbedtls_md_context_t* ctx,
                            const mbedtls_md_info_t* md_info,
                            int hmac) {
    if (!ctx || !md_info || md_info->type != MBEDTLS_MD_SHA256) return -1;
    ctx->md_info = md_info;
    ctx->is_hmac = hmac;
    return 0;
}

inline void mbedtls_md_free(mbedtls_md_context_t* ctx) {
    if (ctx) *ctx = mbedtls_md_context_t{};
}

inline int mbedtls_md_hmac(const mbedtls_md_info_t* md_info,
                           const unsigned char* key, size_t keylen,
                           const unsigned char* input, size_t ilen,
                           unsigned char* output) {
    if (!md_info || md_info->type != MBEDTLS_MD_SHA256 || !output) return -1;
    SHA256 sha;
    sha.resetHMAC(key, keylen);
    if (ilen > 0 && input) sha.update(input, ilen);
    sha.finalizeHMAC(key, keylen, output, 32);
    return 0;
}
