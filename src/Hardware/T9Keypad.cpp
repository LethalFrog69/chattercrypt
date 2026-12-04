#include "T9Keypad.h"
#include <cstring>

uint16_t T9Keypad::_prevMask  = 0;
T9Keypad::Mode T9Keypad::_mode = T9Keypad::Mode::LOWER;
int8_t   T9Keypad::_activeKey = -1;
uint8_t  T9Keypad::_tapIndex  = 0;
uint32_t T9Keypad::_lastTapMs = 0;

const char* const T9Keypad::kLower[10] = {
    " 0", ".,?!@#-_:/1", "abc2", "def3", "ghi4",
    "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9"
};
const char* const T9Keypad::kUpper[10] = {
    " 0", ".,?!@#-_:/1", "ABC2", "DEF3", "GHI4",
    "JKL5", "MNO6", "PQRS7", "TUV8", "WXYZ9"
};
const char* const T9Keypad::kNum[10] = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"
};

void T9Keypad::reset() {
    _prevMask  = 0;
    _mode      = Mode::LOWER;
    _activeKey = -1;
    _tapIndex  = 0;
    _lastTapMs = 0;
}

bool T9Keypad::handleKeyMask(uint16_t rawMask, lv_obj_t* activeTextarea, bool numericOnly) {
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

void T9Keypad::checkTimeout() {
    if (_activeKey >= 0 && (millis() - _lastTapMs >= COMMIT_TIMEOUT_MS)) {
        commitPending();
    }
}

uint32_t T9Keypad::msUntilCommit() {
    if (_activeKey < 0) return 0;
    uint32_t elapsed = millis() - _lastTapMs;
    return (elapsed >= COMMIT_TIMEOUT_MS) ? 1 : (COMMIT_TIMEOUT_MS - elapsed);
}

const char* T9Keypad::modeLabel() {
    switch (_mode) {
        case Mode::LOWER: return "abc";
        case Mode::UPPER: return "ABC";
        case Mode::NUM:   return "123";
    }
    return "abc";
}

void T9Keypad::commitPending() {
    _activeKey = -1;
    _tapIndex  = 0;
}

void T9Keypad::pressT9Key(uint8_t key, lv_obj_t* ta) {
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
