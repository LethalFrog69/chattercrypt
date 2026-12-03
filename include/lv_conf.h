/**
 * Minimal LVGL v8.3 Configuration for Chatter 2.0 (160x128 ST7735)
 * Tuned for minimal SPI refresh, low RAM usage, and maximum battery life.
 */
#if 1

#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

#define LV_COLOR_DEPTH     16
#define LV_COLOR_16_SWAP   1

#define LV_MEM_CUSTOM      0
#define LV_MEM_SIZE        (72U * 1024U)

/* Event-driven refresh & keypad polling caps */
#define LV_DISP_DEF_REFR_PERIOD   50
#define LV_INDEV_DEF_READ_PERIOD  50

#define LV_TICK_CUSTOM     1
#if LV_TICK_CUSTOM
    #define LV_TICK_CUSTOM_INCLUDE "Arduino.h"
    #define LV_TICK_CUSTOM_SYS_TIME_EXPR (millis())
#endif

/* Disable animations so lv_timer_handler() returns LV_NO_TIMER_READY when idle */
#define LV_USE_ANIMATION   0
#define LV_USE_SHADOW      0
#define LV_USE_LOG         0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR  0

/* Fonts */
#define LV_FONT_MONTSERRAT_10 1
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_DEFAULT &lv_font_montserrat_12

/* Layouts & Widgets used by ChatterAppUI and SasDialog */
#define LV_USE_FLEX        1
#define LV_USE_GRID        0
#define LV_USE_BTN         1
#define LV_USE_LABEL       1
#define LV_USE_TEXTAREA    1
#define LV_USE_LIST        1

#define LV_USE_THEME_DEFAULT 1
#define LV_THEME_DEFAULT_DARK 1

#endif /* LV_CONF_H */
#endif
