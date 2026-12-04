#pragma once

#include <cstdint>

using TickType_t = uint32_t;
using BaseType_t = int;

#define pdTRUE           1
#define pdFALSE          0
#define pdMS_TO_TICKS(x) (static_cast<TickType_t>(x))
