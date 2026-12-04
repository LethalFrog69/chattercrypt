#pragma once

#include <Arduino.h>
#include <Preferences.h>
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

    static void defaultName(uint64_t uid, char out[16]) {
        snprintf(out, 16, "Chatter-%04X",
                 static_cast<unsigned int>((uid >> 32) & 0xFFFF));
    }

    static void sanitizeName(const char* raw, char out[16], uint64_t uid) {
        String s(raw ? raw : "");
        s.trim();
        String clean;
        for (size_t i = 0; i < s.length() && clean.length() < 15; i++) {
            char c = s[i];
            if (c >= 32 && c <= 126) clean += c;
        }
        clean.trim();
        if (clean.length() == 0) {
            defaultName(uid, out);
        } else {
            memset(out, 0, 16);
            strncpy(out, clean.c_str(), 15);
        }
    }

    static void load(uint64_t myUid) {
        _myUid = myUid;
        AppSettingsData cfg{};
        defaultName(myUid, cfg.deviceName);
        cfg.screenSleepSec = 15;
        cfg.pairWindowSec  = 60;
        cfg.sasTimeoutSec  = 90;
        cfg.autoLockSec    = 300;
        cfg.msgBeep        = true;

        Preferences prefs;
        if (prefs.begin(NS_CFG, true)) {
            String nm = prefs.getString("name", "");
            sanitizeName(nm.c_str(), cfg.deviceName, myUid);
            cfg.screenSleepSec = clampSleep(prefs.getUShort("sleep", 15));
            cfg.pairWindowSec  = clampPair(prefs.getUShort("pair", 60));
            cfg.sasTimeoutSec  = clampSas(prefs.getUShort("sas", 90));
            cfg.autoLockSec    = clampAutoLock(prefs.getUShort("lock", 300));
            cfg.msgBeep        = prefs.getBool("beep", true);
            prefs.end();
        }

        portENTER_CRITICAL(&_mux);
        _data = cfg;
        portEXIT_CRITICAL(&_mux);
    }

    static AppSettingsData get() {
        portENTER_CRITICAL(&_mux);
        AppSettingsData copy = _data;
        portEXIT_CRITICAL(&_mux);
        return copy;
    }

    static bool save(const AppSettingsData& next) {
        AppSettingsData clean = next;
        sanitizeName(next.deviceName, clean.deviceName, _myUid);
        clean.screenSleepSec = clampSleep(next.screenSleepSec);
        clean.pairWindowSec  = clampPair(next.pairWindowSec);
        clean.sasTimeoutSec  = clampSas(next.sasTimeoutSec);
        clean.autoLockSec    = clampAutoLock(next.autoLockSec);

        portENTER_CRITICAL(&_mux);
        _data = clean;
        portEXIT_CRITICAL(&_mux);

        Preferences prefs;
        if (!prefs.begin(NS_CFG, false)) return false;
        prefs.putString("name", clean.deviceName);
        prefs.putUShort("sleep", clean.screenSleepSec);
        prefs.putUShort("pair", clean.pairWindowSec);
        prefs.putUShort("sas", clean.sasTimeoutSec);
        prefs.putUShort("lock", clean.autoLockSec);
        prefs.putBool("beep", clean.msgBeep);
        prefs.end();
        return true;
    }

    static uint16_t nextScreenSleep(uint16_t cur) {
        static constexpr uint16_t kOpts[] = { 15, 30, 60, 120, 0 };
        for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
            if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
        }
        return kOpts[0];
    }

    static uint16_t nextPairWindow(uint16_t cur) {
        static constexpr uint16_t kOpts[] = { 60, 120, 180 };
        for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
            if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
        }
        return kOpts[0];
    }

    static uint16_t nextSasTimeout(uint16_t cur) {
        static constexpr uint16_t kOpts[] = { 60, 90, 120 };
        for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
            if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
        }
        return kOpts[1];
    }

    static void formatSleepLabel(uint16_t sec, char* out, size_t n) {
        if (sec == 0) {
            snprintf(out, n, "Never");
        } else if (sec >= 120 && (sec % 60) == 0) {
            snprintf(out, n, "%um", static_cast<unsigned int>(sec / 60));
        } else {
            snprintf(out, n, "%us", static_cast<unsigned int>(sec));
        }
    }

    static uint16_t nextAutoLock(uint16_t cur) {
        static constexpr uint16_t kOpts[] = { 300, 600, 900, 1800, 0 };
        for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
            if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
        }
        return kOpts[0];
    }

    static void formatAutoLockLabel(uint16_t sec, char* out, size_t n) {
        if (sec == 0) {
            snprintf(out, n, "Never");
        } else {
            snprintf(out, n, "%um", static_cast<unsigned int>(sec / 60));
        }
    }

private:
    static inline portMUX_TYPE    _mux  = portMUX_INITIALIZER_UNLOCKED;
    static inline uint64_t        _myUid = 0;
    static inline AppSettingsData _data{};

    static uint16_t clampSleep(uint16_t v) {
        return (v == 0 || v == 15 || v == 30 || v == 60 || v == 120) ? v : 15;
    }

    static uint16_t clampPair(uint16_t v) {
        return (v == 60 || v == 120 || v == 180) ? v : 60;
    }

    static uint16_t clampSas(uint16_t v) {
        return (v == 60 || v == 90 || v == 120) ? v : 90;
    }

    static uint16_t clampAutoLock(uint16_t v) {
        return (v == 0 || v == 300 || v == 600 || v == 900 || v == 1800) ? v : 300;
    }
};
