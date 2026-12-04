#pragma once

#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <lvgl.h>

class ChatterLGFX : public lgfx::LGFX_Device {
    lgfx::Panel_ST7735S _panel;
    lgfx::Bus_SPI       _bus;

public:
    void configure(uint8_t hwRev);
};

class DisplayAndKeypad {
public:
    static ChatterLGFX tft;
    static lv_indev_t* keypadIndev;
    static uint8_t     hwRev;

    // Set to true while T9Keypad consumes the current keypress so LVGL doesn't double-fire
    static bool        suppressLvglNav;

    static void     init();
    static void     setDisplayPower(bool on);
    static void     playToneBurst(uint32_t freqHz, uint32_t durMs);
    static void     playMessageBeep();
    static void     playConfirmChirp();
    static uint16_t readRawButtons();
    static bool     pollActivity();
    static uint16_t currentMask();

private:
    static uint16_t _lastRawMask;
    static uint16_t _currentMask;

    static void lvglFlushCb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* color_p);
    static void lvglKeypadReadCb(lv_indev_drv_t* drv, lv_indev_data_t* data);
};
