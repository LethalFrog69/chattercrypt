#pragma once

#include <Arduino.h>
#include <lvgl.h>
#include "BoardPins.h"

class T9Keypad {
public:
    enum class Mode : uint8_t { LOWER, UPPER, NUM };

    static constexpr uint32_t COMMIT_TIMEOUT_MS = 750;

    // Verified Chatter 2.0 74HC165 bit indices (BTN_LEFT/RIGHT/ENTER/BACK handled by LVGL)
    static constexpr uint8_t BIT_BACKSPACE = BoardPins::BTN_L; // Bottom-left silkscreen: Backspace
    static constexpr uint8_t BIT_MODE      = BoardPins::BTN_R; // Bottom-right silkscreen: Mode
    static constexpr uint8_t kDigitBits[10] = {
        BoardPins::BTN_0, BoardPins::BTN_1, BoardPins::BTN_2, BoardPins::BTN_3,
        BoardPins::BTN_4, BoardPins::BTN_5, BoardPins::BTN_6, BoardPins::BTN_7,
        BoardPins::BTN_8, BoardPins::BTN_9
    };

    static void reset();
    static bool handleKeyMask(uint16_t rawMask, lv_obj_t* activeTextarea, bool numericOnly = false);
    static void checkTimeout();
    static uint32_t msUntilCommit();
    static const char* modeLabel();

private:
    static uint16_t _prevMask;
    static Mode     _mode;
    static int8_t   _activeKey;
    static uint8_t  _tapIndex;
    static uint32_t _lastTapMs;

    static const char* const kLower[10];
    static const char* const kUpper[10];
    static const char* const kNum[10];

    static void commitPending();
    static void pressT9Key(uint8_t key, lv_obj_t* ta);
};
