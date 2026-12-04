#pragma once

#include <SHA256.h>
#include <cstddef>
#include <cstdint>

struct mbedtls_sha256_context {
    SHA256 sha;
};

inline void mbedtls_sha256_init(mbedtls_sha256_context* ctx) {
    if (ctx) ctx->sha.reset();
}

inline void mbedtls_sha256_free(mbedtls_sha256_context* ctx) {
    if (ctx) ctx->sha.clear();
}

inline int mbedtls_sha256_starts_ret(mbedtls_sha256_context* ctx, int is224) {
    if (!ctx || is224 != 0) return -1;
    ctx->sha.reset();
    return 0;
}

inline int mbedtls_sha256_update_ret(mbedtls_sha256_context* ctx,
                                     const unsigned char* input,
                                     size_t ilen) {
    if (!ctx) return -1;
    if (ilen > 0 && input) ctx->sha.update(input, ilen);
    return 0;
}

inline int mbedtls_sha256_finish_ret(mbedtls_sha256_context* ctx,
                                     unsigned char output[32]) {
    if (!ctx || !output) return -1;
    ctx->sha.finalize(output, 32);
    return 0;
}
