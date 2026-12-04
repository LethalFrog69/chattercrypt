#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef PROGMEM
#define PROGMEM
#endif

#ifndef pgm_read_byte
#define pgm_read_byte(addr) (*reinterpret_cast<const uint8_t*>(addr))
#endif
#ifndef pgm_read_word
#define pgm_read_word(addr) (*reinterpret_cast<const uint16_t*>(addr))
#endif
#ifndef pgm_read_dword
#define pgm_read_dword(addr) (*reinterpret_cast<const uint32_t*>(addr))
#endif
#ifndef pgm_read_qword
inline uint64_t pgm_read_qword(const void* addr) {
    uint64_t v = 0;
    std::memcpy(&v, addr, sizeof(v));
    return v;
}
#endif

namespace MockClock {
inline uint32_t& _nowMs() {
    static uint32_t now = 1000;
    return now;
}
inline void setMs(uint32_t ms) { _nowMs() = ms; }
inline void advanceMs(uint32_t delta) { _nowMs() += delta; }
inline uint32_t nowMs() { return _nowMs(); }
} // namespace MockClock

inline uint32_t millis() { return MockClock::nowMs(); }
inline uint32_t micros() { return MockClock::nowMs() * 1000U; }
inline void delay(uint32_t ms) { MockClock::advanceMs(ms); }

using std::min;
using std::max;

class String {
public:
    String() = default;
    String(const char* s) : _s(s ? s : "") {}
    String(const std::string& s) : _s(s) {}

    const char* c_str() const { return _s.c_str(); }
    size_t length() const { return _s.size(); }
    bool isEmpty() const { return _s.empty(); }

    char operator[](size_t idx) const { return idx < _s.size() ? _s[idx] : '\0'; }
    char& operator[](size_t idx) { return _s[idx]; }

    String& operator+=(char c) {
        _s.push_back(c);
        return *this;
    }
    String& operator+=(const char* s) {
        if (s) _s.append(s);
        return *this;
    }
    String& operator+=(const String& o) {
        _s.append(o._s);
        return *this;
    }

    bool operator==(const String& o) const { return _s == o._s; }
    bool operator==(const char* o) const { return _s == (o ? o : ""); }
    bool equals(const String& o) const { return _s == o._s; }
    bool equals(const char* o) const { return _s == (o ? o : ""); }

    void trim() {
        size_t start = 0;
        while (start < _s.size() && std::isspace(static_cast<unsigned char>(_s[start]))) start++;
        size_t end = _s.size();
        while (end > start && std::isspace(static_cast<unsigned char>(_s[end - 1]))) end--;
        _s = _s.substr(start, end - start);
    }

    int indexOf(char ch, unsigned int fromIndex = 0) const {
        if (fromIndex >= _s.size()) return -1;
        size_t pos = _s.find(ch, fromIndex);
        return (pos == std::string::npos) ? -1 : static_cast<int>(pos);
    }

    int indexOf(const char* needle, unsigned int fromIndex = 0) const {
        if (!needle || fromIndex >= _s.size()) return -1;
        size_t pos = _s.find(needle, fromIndex);
        return (pos == std::string::npos) ? -1 : static_cast<int>(pos);
    }

    String substring(unsigned int beginIndex) const {
        if (beginIndex >= _s.size()) return String("");
        return String(_s.substr(beginIndex));
    }

    String substring(unsigned int beginIndex, unsigned int endIndex) const {
        if (beginIndex >= _s.size() || endIndex <= beginIndex) return String("");
        return String(_s.substr(beginIndex, endIndex - beginIndex));
    }

private:
    std::string _s;
};

struct MockSerial {
    template <typename... Args>
    void printf(const char*, Args...) {}
    void println(const char* = "") {}
    void print(const char*) {}
    void flush() {}
};
inline MockSerial Serial;
