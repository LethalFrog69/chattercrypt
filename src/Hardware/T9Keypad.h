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

    static bool handleKeyMask(uint16_t rawMask, lv_obj_t* activeTextarea, bool numericOnly = false) {
        uint16_t newlyPressed = rawMask & ~_prevMask;
        _prevMask = rawMask;

        if (!activeTextarea || newlyPressed == 0) return false;

        if (newlyPressed & (1U << BIT_BACKSPACE)) {
            commitPending();
            lv_textarea_del_char(activeTextarea);
            return true;
        }

        if (newlyPressed & (1U << BIT_MODE)) {
            if (numericOnly) return true;
            commitPending();
            _mode = static_cast<Mode>((static_cast<uint8_t>(_mode) + 1) % 3);
            return true;
        }

        for (uint8_t k = 0; k < 10; k++) {
            if (newlyPressed & (1U << kDigitBits[k])) {
                if (numericOnly) {
                    commitPending();
                    lv_textarea_add_char(activeTextarea, static_cast<char>('0' + k));
                } else {
                    pressT9Key(k, activeTextarea);
                }
                return true;
            }
        }

        commitPending();
        return false;
    }

    static void checkTimeout() {
        if (_activeKey >= 0 && (millis() - _lastTapMs >= COMMIT_TIMEOUT_MS)) {
            commitPending();
        }
    }

    static uint32_t msUntilCommit() {
        if (_activeKey < 0) return 0;
        uint32_t elapsed = millis() - _lastTapMs;
        return (elapsed >= COMMIT_TIMEOUT_MS) ? 1 : (COMMIT_TIMEOUT_MS - elapsed);
    }

    static const char* modeLabel() {
        switch (_mode) {
            case Mode::LOWER: return "abc";
            case Mode::UPPER: return "ABC";
            case Mode::NUM:   return "123";
        }
        return "abc";
    }

private:
    static inline uint16_t _prevMask   = 0;
    static inline Mode     _mode       = Mode::LOWER;
    static inline int8_t   _activeKey  = -1;
    static inline uint8_t  _tapIndex   = 0;
    static inline uint32_t _lastTapMs  = 0;

    static constexpr const char* kLower[10] = {
        " 0", ".,?!@#-_:/1", "abc2", "def3", "ghi4",
        "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9"
    };
    static constexpr const char* kUpper[10] = {
        " 0", ".,?!@#-_:/1", "ABC2", "DEF3", "GHI4",
        "JKL5", "MNO6", "PQRS7", "TUV8", "WXYZ9"
    };
    static constexpr const char* kNum[10] = {
        "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"
    };

    static void commitPending() {
        _activeKey = -1;
        _tapIndex  = 0;
    }

    static void pressT9Key(uint8_t key, lv_obj_t* ta) {
        const char* table = (_mode == Mode::LOWER) ? kLower[key]
                          : (_mode == Mode::UPPER) ? kUpper[key]
                                                   : kNum[key];
        const size_t groupLen = strlen(table);
        const uint32_t now = millis();

        if (_activeKey == key && (now - _lastTapMs < COMMIT_TIMEOUT_MS) && groupLen > 1) {
            _tapIndex = (_tapIndex + 1) % groupLen;
            lv_textarea_del_char(ta);
            lv_textarea_add_char(ta, table[_tapIndex]);
        } else {
            _activeKey = key;
            _tapIndex  = 0;
            lv_textarea_add_char(ta, table[0]);
            if (groupLen == 1) commitPending();
        }
        _lastTapMs = now;
    }
};
