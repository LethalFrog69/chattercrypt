#pragma once

#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <lvgl.h>
#include "BoardPins.h"
#include "PowerCryptoGuards.h"

class ChatterLGFX : public lgfx::LGFX_Device {
    lgfx::Panel_ST7735S _panel;
    lgfx::Bus_SPI       _bus;

public:
    void configure(uint8_t hwRev) {
        auto b = _bus.config();
        b.spi_host    = VSPI_HOST;
        b.spi_mode    = 0;
        b.freq_write  = 27000000;
        b.freq_read   = 27000000;
        b.spi_3wire   = false;
        b.use_lock    = true;
        b.dma_channel = 1;
        b.pin_sclk    = BoardPins::TFT_SCLK;
        b.pin_mosi    = BoardPins::TFT_MOSI;
        b.pin_miso    = -1;
        b.pin_dc      = BoardPins::TFT_DC;
        _bus.config(b);
        _panel.setBus(&_bus);

        auto p = _panel.config();
        p.pin_busy        = -1;
        p.memory_width    = 128;
        p.memory_height   = 160;
        p.panel_width     = 128;
        p.panel_height    = 160;
        p.offset_rotation = BoardPins::TFT_OFFSET_ROTATION;
        p.readable        = false;
        p.invert          = false;
        p.dlen_16bit      = false;
        p.bus_shared      = false;

        if (hwRev >= 1) {
            p.pin_cs    = BoardPins::TFT_CS_REV1;
            p.pin_rst   = BoardPins::TFT_RST_REV1;
            p.offset_x  = BoardPins::TFT_OFFSET_X_REV1;
            p.offset_y  = BoardPins::TFT_OFFSET_Y_REV1;
            p.rgb_order = BoardPins::TFT_RGB_ORDER_REV1;
        } else {
            p.pin_cs    = BoardPins::TFT_CS_REV0;
            p.pin_rst   = BoardPins::TFT_RST_REV0;
            p.offset_x  = BoardPins::TFT_OFFSET_X_REV0;
            p.offset_y  = BoardPins::TFT_OFFSET_Y_REV0;
            p.rgb_order = BoardPins::TFT_RGB_ORDER_REV0;
        }
        _panel.config(p);
        setPanel(&_panel);
    }
};

class DisplayAndKeypad {
public:
    static inline ChatterLGFX tft;
    static inline lv_indev_t* keypadIndev = nullptr;
    static inline uint8_t     hwRev       = 0;

    static void init() {
        hwRev = BoardPins::detectHwRevision();

        pinMode(BoardPins::TFT_BL, OUTPUT);
        digitalWrite(BoardPins::TFT_BL, BoardPins::TFT_BL_ACTIVE_LOW ? HIGH : LOW);

        tft.configure(hwRev);
        tft.init();
        tft.setRotation(3); // Landscape 160x128 (with offset_rotation = 2)
        tft.fillScreen(TFT_BLACK);
        digitalWrite(BoardPins::TFT_BL, BoardPins::TFT_BL_ACTIVE_LOW ? LOW : HIGH);

        pinMode(BoardPins::KEY_LOAD, OUTPUT);
        pinMode(BoardPins::KEY_CLK,  OUTPUT);
        pinMode(BoardPins::KEY_DATA, INPUT);
        if (hwRev == 0) {
            pinMode(BoardPins::KEY_WAKE, INPUT);
        }
        digitalWrite(BoardPins::KEY_LOAD, HIGH);
        digitalWrite(BoardPins::KEY_CLK,  LOW);

        pinMode(BoardPins::PIEZO_PIN, OUTPUT);
        digitalWrite(BoardPins::PIEZO_PIN, LOW);

        lv_init();
        static lv_disp_draw_buf_t drawBuf;
        static lv_color_t buf1[160 * 20];
        lv_disp_draw_buf_init(&drawBuf, buf1, nullptr, 160 * 20);

        static lv_disp_drv_t dispDrv;
        lv_disp_drv_init(&dispDrv);
        dispDrv.hor_res      = 160;
        dispDrv.ver_res      = 128;
        dispDrv.full_refresh = false;
        dispDrv.flush_cb     = lvglFlushCb;
        dispDrv.draw_buf     = &drawBuf;
        lv_disp_drv_register(&dispDrv);

        static lv_indev_drv_t indevDrv;
        lv_indev_drv_init(&indevDrv);
        indevDrv.type    = LV_INDEV_TYPE_KEYPAD;
        indevDrv.read_cb = lvglKeypadReadCb;
        keypadIndev      = lv_indev_drv_register(&indevDrv);
    }

    static void setDisplayPower(bool on) {
        if (on) {
            tft.wakeup();
            digitalWrite(BoardPins::TFT_BL, BoardPins::TFT_BL_ACTIVE_LOW ? LOW : HIGH);
        } else {
            digitalWrite(BoardPins::TFT_BL, BoardPins::TFT_BL_ACTIVE_LOW ? HIGH : LOW);
            tft.sleep();
        }
    }

    static void playToneBurst(uint32_t freqHz, uint32_t durMs) {
        ledcSetup(0, 2000, 8);
        ledcAttachPin(BoardPins::PIEZO_PIN, 0);
        ledcWriteTone(0, freqHz);
        vTaskDelay(pdMS_TO_TICKS(durMs));
        ledcWriteTone(0, 0);
        ledcDetachPin(BoardPins::PIEZO_PIN);
        pinMode(BoardPins::PIEZO_PIN, OUTPUT);
        digitalWrite(BoardPins::PIEZO_PIN, LOW);
    }

    static void playMessageBeep() {
        AudioClockGuard guard;
        playToneBurst(1760, 55);
        vTaskDelay(pdMS_TO_TICKS(20));
        playToneBurst(2349, 75);
    }

    static void playConfirmChirp() {
        AudioClockGuard guard;
        playToneBurst(2093, 45);
    }

    static uint16_t readRawButtons() {
        digitalWrite(BoardPins::KEY_CLK, LOW);
        digitalWrite(BoardPins::KEY_LOAD, LOW);
        delayMicroseconds(2);
        digitalWrite(BoardPins::KEY_LOAD, HIGH);
        delayMicroseconds(2);

        uint16_t mask = 0;
        for (int i = 0; i < 16; i++) {
            mask <<= 1;
            if (digitalRead(BoardPins::KEY_DATA) == LOW) mask |= 1U;
            digitalWrite(BoardPins::KEY_CLK, HIGH);
            delayMicroseconds(2);
            digitalWrite(BoardPins::KEY_CLK, LOW);
            delayMicroseconds(2);
        }
        return mask;
    }

    static bool pollActivity() {
        uint16_t cur = readRawButtons();
        bool changed = (cur != _lastRawMask);
        _currentMask = cur;
        _lastRawMask = cur;
        return changed;
    }

    static uint16_t currentMask() { return _currentMask; }

    // Set to true while T9Keypad consumes the current keypress so LVGL doesn't double-fire
    static inline bool suppressLvglNav = false;

private:
    static inline uint16_t _lastRawMask = 0;
    static inline uint16_t _currentMask = 0;

    static void lvglFlushCb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* color_p) {
        uint32_t w = area->x2 - area->x1 + 1;
        uint32_t h = area->y2 - area->y1 + 1;
        tft.startWrite();
        tft.setAddrWindow(area->x1, area->y1, w, h);
#if LV_COLOR_16_SWAP
        tft.writePixels(reinterpret_cast<const lgfx::swap565_t*>(&color_p->full), w * h);
#else
        tft.writePixels(reinterpret_cast<const lgfx::rgb565_t*>(&color_p->full), w * h);
#endif
        tft.endWrite();
        lv_disp_flush_ready(drv);
    }

    static void lvglKeypadReadCb(lv_indev_drv_t* /*drv*/, lv_indev_data_t* data) {
        data->state = LV_INDEV_STATE_REL;
        data->key   = 0;

        if (suppressLvglNav) return;

        uint16_t m = _currentMask;
        if      (m & (1U << BoardPins::BTN_LEFT))  { data->state = LV_INDEV_STATE_PR; data->key = LV_KEY_PREV;  }
        else if (m & (1U << BoardPins::BTN_RIGHT)) { data->state = LV_INDEV_STATE_PR; data->key = LV_KEY_NEXT;  }
        else if (m & (1U << BoardPins::BTN_ENTER)) { data->state = LV_INDEV_STATE_PR; data->key = LV_KEY_ENTER; }
        else if (m & (1U << BoardPins::BTN_BACK))  { data->state = LV_INDEV_STATE_PR; data->key = LV_KEY_ESC;   }
    }
};
