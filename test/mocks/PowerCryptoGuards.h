#pragma once

#include <cstddef>
#include <cstdint>

namespace MockRng {
inline uint64_t& state() {
    static uint64_t s = 0x123456789ABCDEF0ULL;
    return s;
}
inline bool& shouldFail() {
    static bool fail = false;
    return fail;
}
inline void reset(uint64_t seed = 0x123456789ABCDEF0ULL) {
    state() = seed ? seed : 0x9E3779B97F4A7C15ULL;
    shouldFail() = false;
}
inline void setFail(bool fail) {
    shouldFail() = fail;
}
inline uint64_t next64() {
    uint64_t x = state();
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    state() = x;
    return x * 0x2545F4914F6CDD1DULL;
}
} // namespace MockRng

class PowerCryptoGuards {
public:
    static bool fillHardwareRandom(uint8_t* buf, size_t len) {
        if (MockRng::shouldFail() || !buf || len == 0) return false;
        size_t i = 0;
        while (i < len) {
            uint64_t r = MockRng::next64();
            for (int b = 0; b < 8 && i < len; b++) {
                buf[i++] = static_cast<uint8_t>((r >> (b * 8)) & 0xFFU);
            }
        }
        return true;
    }
};

struct CryptoBoostGuard {
    CryptoBoostGuard() {}
    ~CryptoBoostGuard() {}
};

struct AudioClockGuard {
    AudioClockGuard() {}
    ~AudioClockGuard() {}
};
