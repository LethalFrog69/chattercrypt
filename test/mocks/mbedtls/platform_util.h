#pragma once

#include <cstddef>
#include <cstdint>

inline void mbedtls_platform_zeroize(void* buf, size_t len) {
    if (!buf || len == 0) return;
    volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(buf);
    while (len--) {
        *p++ = 0;
    }
}
