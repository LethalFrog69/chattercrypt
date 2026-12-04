#pragma once

#include "FreeRTOS.h"

using SemaphoreHandle_t = int*;

inline SemaphoreHandle_t xSemaphoreCreateMutex() {
    static int dummy = 1;
    return &dummy;
}

inline BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t) {
    return pdTRUE;
}

inline BaseType_t xSemaphoreGive(SemaphoreHandle_t) {
    return pdTRUE;
}
