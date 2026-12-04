#pragma once

#include <cstdint>
#include "PowerCryptoGuards.h"

inline uint32_t esp_random() {
    return static_cast<uint32_t>(MockRng::next64() & 0xFFFFFFFFU);
}
