#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "md.h"

inline int mbedtls_pkcs5_pbkdf2_hmac(mbedtls_md_context_t* ctx,
                                     const unsigned char* password, size_t plen,
                                     const unsigned char* salt, size_t slen,
                                     unsigned int iteration_count,
                                     uint32_t key_length,
                                     unsigned char* output) {
    if (!ctx || !ctx->md_info || iteration_count == 0 || key_length == 0 || !output) {
        return -1;
    }

    const size_t hlen = 32; // SHA-256
    std::vector<unsigned char> saltBlock(slen + 4);
    if (slen > 0 && salt) std::memcpy(saltBlock.data(), salt, slen);

    uint32_t blockIdx = 1;
    size_t   offset   = 0;
    unsigned char U[32]{};
    unsigned char T[32]{};

    while (offset < key_length) {
        saltBlock[slen + 0] = static_cast<unsigned char>((blockIdx >> 24) & 0xFF);
        saltBlock[slen + 1] = static_cast<unsigned char>((blockIdx >> 16) & 0xFF);
        saltBlock[slen + 2] = static_cast<unsigned char>((blockIdx >> 8) & 0xFF);
        saltBlock[slen + 3] = static_cast<unsigned char>(blockIdx & 0xFF);

        if (mbedtls_md_hmac(ctx->md_info, password, plen,
                            saltBlock.data(), saltBlock.size(), U) != 0) {
            return -1;
        }
        std::memcpy(T, U, hlen);

        for (unsigned int i = 1; i < iteration_count; i++) {
            if (mbedtls_md_hmac(ctx->md_info, password, plen, U, hlen, U) != 0) {
                return -1;
            }
            for (size_t j = 0; j < hlen; j++) {
                T[j] ^= U[j];
            }
        }

        const size_t take = std::min(hlen, static_cast<size_t>(key_length) - offset);
        std::memcpy(output + offset, T, take);
        offset += take;
        blockIdx++;
    }

    return 0;
}
