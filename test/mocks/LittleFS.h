#pragma once

#include <Arduino.h>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#define FILE_READ   "r"
#define FILE_WRITE  "w"
#define FILE_APPEND "a"

namespace MockLittleFS {
struct State {
    std::map<std::string, std::vector<uint8_t>> files;
    std::set<std::string> dirs;
};

inline State& instance() {
    static State s;
    return s;
}

inline void reset() {
    instance() = State{};
}

inline std::vector<uint8_t>* rawFile(const char* path) {
    auto it = instance().files.find(path ? path : "");
    return (it == instance().files.end()) ? nullptr : &it->second;
}
} // namespace MockLittleFS

class File {
public:
    File() = default;
    File(std::string path, std::string mode, bool valid)
        : _path(std::move(path)), _mode(std::move(mode)), _valid(valid) {
        if (_valid) {
            auto& f = MockLittleFS::instance().files[_path];
            _pos = (_mode == FILE_APPEND) ? f.size() : 0;
        }
    }

    operator bool() const { return _valid; }

    size_t write(const uint8_t* buf, size_t len) {
        if (!_valid || _mode == FILE_READ || !buf) return 0;
        auto& f = MockLittleFS::instance().files[_path];
        if (_pos + len > f.size()) f.resize(_pos + len);
        std::memcpy(f.data() + _pos, buf, len);
        _pos += len;
        return len;
    }

    size_t read(uint8_t* buf, size_t len) {
        if (!_valid || !buf) return 0;
        const auto& f = MockLittleFS::instance().files[_path];
        if (_pos >= f.size()) return 0;
        size_t avail = f.size() - _pos;
        size_t n = std::min(len, avail);
        std::memcpy(buf, f.data() + _pos, n);
        _pos += n;
        return n;
    }

    bool seek(size_t pos) {
        if (!_valid) return false;
        const auto& f = MockLittleFS::instance().files[_path];
        if (pos > f.size()) return false;
        _pos = pos;
        return true;
    }

    size_t position() const { return _pos; }

    size_t size() const {
        if (!_valid) return 0;
        return MockLittleFS::instance().files[_path].size();
    }

    int available() const {
        if (!_valid) return 0;
        const auto& f = MockLittleFS::instance().files[_path];
        return (_pos < f.size()) ? static_cast<int>(f.size() - _pos) : 0;
    }

    void close() { _valid = false; }

private:
    std::string _path;
    std::string _mode;
    size_t      _pos   = 0;
    bool        _valid = false;
};

class LittleFSClass {
public:
    bool begin(bool = false) { return true; }

    bool exists(const char* path) {
        if (!path) return false;
        return MockLittleFS::instance().files.count(path) > 0 ||
               MockLittleFS::instance().dirs.count(path) > 0;
    }

    bool mkdir(const char* path) {
        if (!path) return false;
        MockLittleFS::instance().dirs.insert(path);
        return true;
    }

    File open(const char* path, const char* mode = FILE_READ) {
        if (!path || !mode) return File();
        std::string p(path);
        std::string m(mode);
        if (m == FILE_READ) {
            if (MockLittleFS::instance().files.count(p) == 0) return File();
            return File(p, m, true);
        }
        if (m == FILE_WRITE) {
            MockLittleFS::instance().files[p].clear();
            return File(p, m, true);
        }
        if (m == FILE_APPEND) {
            MockLittleFS::instance().files[p]; // create if missing
            return File(p, m, true);
        }
        return File();
    }

    bool remove(const char* path) {
        if (!path) return false;
        return MockLittleFS::instance().files.erase(path) > 0;
    }

    bool rename(const char* from, const char* to) {
        if (!from || !to) return false;
        auto& files = MockLittleFS::instance().files;
        auto it = files.find(from);
        if (it == files.end()) return false;
        files[to] = std::move(it->second);
        files.erase(it);
        return true;
    }
};

inline LittleFSClass LittleFS;
