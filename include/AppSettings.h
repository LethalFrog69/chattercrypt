#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

struct AppSettingsData {
    char     deviceName[16];
    uint16_t screenSleepSec; // 15, 30, 60, 120, or 0 (Never)
    uint16_t pairWindowSec;  // 60, 120, or 180
    uint16_t sasTimeoutSec;  // 60, 90, or 120
    uint16_t autoLockSec;    // 300, 600, 900, 1800, or 0 (Never)
    bool     msgBeep;
};

class AppSettings {
public:
    static constexpr const char* NS_CFG = "chatter_cfg";

    static void defaultName(uint64_t uid, char out[16]);
    static void sanitizeName(const char* raw, char out[16], uint64_t uid);

    static void load(uint64_t myUid);
    static AppSettingsData get();
    static bool save(const AppSettingsData& next);

    static uint16_t nextScreenSleep(uint16_t cur);
    static uint16_t nextPairWindow(uint16_t cur);
    static uint16_t nextSasTimeout(uint16_t cur);
    static void formatSleepLabel(uint16_t sec, char* out, size_t n);
    static uint16_t nextAutoLock(uint16_t cur);
    static void formatAutoLockLabel(uint16_t sec, char* out, size_t n);

private:
    static portMUX_TYPE    _mux;
    static uint64_t        _myUid;
    static AppSettingsData _data;

    static uint16_t clampSleep(uint16_t v);
    static uint16_t clampPair(uint16_t v);
    static uint16_t clampSas(uint16_t v);
    static uint16_t clampAutoLock(uint16_t v);
};
