#pragma once

#include <Arduino.h>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace MockPrefs {
struct Store {
    std::map<std::string, std::map<std::string, std::vector<uint8_t>>> blobs;
    std::map<std::string, std::map<std::string, std::string>> strings;
    std::map<std::string, std::map<std::string, uint16_t>> ushorts;
    std::map<std::string, std::map<std::string, uint32_t>> uints;
    std::map<std::string, std::map<std::string, bool>> bools;
};

inline Store& instance() {
    static Store s;
    return s;
}

inline void reset() {
    instance() = Store{};
}

inline std::vector<uint8_t>* rawBlob(const char* ns, const char* key) {
    auto& nsMap = instance().blobs[ns ? ns : ""];
    auto it = nsMap.find(key ? key : "");
    return (it == nsMap.end()) ? nullptr : &it->second;
}
} // namespace MockPrefs

class Preferences {
public:
    bool begin(const char* name, bool readOnly = false) {
        _ns = name ? name : "";
        _readOnly = readOnly;
        _open = true;
        return true;
    }

    void end() {
        _open = false;
    }

    size_t getBytesLength(const char* key) {
        if (!_open || !key) return 0;
        const auto& nsMap = MockPrefs::instance().blobs[_ns];
        auto it = nsMap.find(key);
        return (it == nsMap.end()) ? 0 : it->second.size();
    }

    size_t getBytes(const char* key, void* buf, size_t maxLen) {
        if (!_open || !key || !buf) return 0;
        const auto& nsMap = MockPrefs::instance().blobs[_ns];
        auto it = nsMap.find(key);
        if (it == nsMap.end()) return 0;
        size_t n = std::min(maxLen, it->second.size());
        std::memcpy(buf, it->second.data(), n);
        return n;
    }

    size_t putBytes(const char* key, const void* value, size_t len) {
        if (!_open || _readOnly || !key || (!value && len > 0)) return 0;
        const auto* p = reinterpret_cast<const uint8_t*>(value);
        MockPrefs::instance().blobs[_ns][key] = std::vector<uint8_t>(p, p + len);
        return len;
    }

    String getString(const char* key, const String& defaultVal = String("")) {
        if (!_open || !key) return defaultVal;
        const auto& nsMap = MockPrefs::instance().strings[_ns];
        auto it = nsMap.find(key);
        return (it == nsMap.end()) ? defaultVal : String(it->second);
    }

    size_t putString(const char* key, const char* value) {
        if (!_open || _readOnly || !key || !value) return 0;
        MockPrefs::instance().strings[_ns][key] = value;
        return std::strlen(value);
    }

    size_t putString(const char* key, const String& value) {
        return putString(key, value.c_str());
    }

    uint16_t getUShort(const char* key, uint16_t defaultVal = 0) {
        if (!_open || !key) return defaultVal;
        const auto& nsMap = MockPrefs::instance().ushorts[_ns];
        auto it = nsMap.find(key);
        return (it == nsMap.end()) ? defaultVal : it->second;
    }

    size_t putUShort(const char* key, uint16_t value) {
        if (!_open || _readOnly || !key) return 0;
        MockPrefs::instance().ushorts[_ns][key] = value;
        return sizeof(value);
    }

    uint32_t getUInt(const char* key, uint32_t defaultVal = 0) {
        if (!_open || !key) return defaultVal;
        const auto& nsMap = MockPrefs::instance().uints[_ns];
        auto it = nsMap.find(key);
        return (it == nsMap.end()) ? defaultVal : it->second;
    }

    size_t putUInt(const char* key, uint32_t value) {
        if (!_open || _readOnly || !key) return 0;
        MockPrefs::instance().uints[_ns][key] = value;
        return sizeof(value);
    }

    bool getBool(const char* key, bool defaultVal = false) {
        if (!_open || !key) return defaultVal;
        const auto& nsMap = MockPrefs::instance().bools[_ns];
        auto it = nsMap.find(key);
        return (it == nsMap.end()) ? defaultVal : it->second;
    }

    size_t putBool(const char* key, bool value) {
        if (!_open || _readOnly || !key) return 0;
        MockPrefs::instance().bools[_ns][key] = value;
        return 1;
    }

private:
    std::string _ns;
    bool _readOnly = false;
    bool _open     = false;
};
