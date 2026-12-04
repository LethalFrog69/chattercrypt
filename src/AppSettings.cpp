#include "AppSettings.h"
#include <Preferences.h>
#include <cstdio>
#include <cstring>

portMUX_TYPE    AppSettings::_mux   = portMUX_INITIALIZER_UNLOCKED;
uint64_t        AppSettings::_myUid = 0;
AppSettingsData AppSettings::_data{};

void AppSettings::defaultName(uint64_t uid, char out[16]) {
    snprintf(out, 16, "Chatter-%04X",
             static_cast<unsigned int>((uid >> 32) & 0xFFFF));
}

void AppSettings::sanitizeName(const char* raw, char out[16], uint64_t uid) {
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

void AppSettings::load(uint64_t myUid) {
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

AppSettingsData AppSettings::get() {
    portENTER_CRITICAL(&_mux);
    AppSettingsData copy = _data;
    portEXIT_CRITICAL(&_mux);
    return copy;
}

bool AppSettings::save(const AppSettingsData& next) {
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

uint16_t AppSettings::nextScreenSleep(uint16_t cur) {
    static constexpr uint16_t kOpts[] = { 15, 30, 60, 120, 0 };
    for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
        if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
    }
    return kOpts[0];
}

uint16_t AppSettings::nextPairWindow(uint16_t cur) {
    static constexpr uint16_t kOpts[] = { 60, 120, 180 };
    for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
        if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
    }
    return kOpts[0];
}

uint16_t AppSettings::nextSasTimeout(uint16_t cur) {
    static constexpr uint16_t kOpts[] = { 60, 90, 120 };
    for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
        if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
    }
    return kOpts[1];
}

void AppSettings::formatSleepLabel(uint16_t sec, char* out, size_t n) {
    if (sec == 0) {
        snprintf(out, n, "Never");
    } else if (sec >= 120 && (sec % 60) == 0) {
        snprintf(out, n, "%um", static_cast<unsigned int>(sec / 60));
    } else {
        snprintf(out, n, "%us", static_cast<unsigned int>(sec));
    }
}

uint16_t AppSettings::nextAutoLock(uint16_t cur) {
    static constexpr uint16_t kOpts[] = { 300, 600, 900, 1800, 0 };
    for (size_t i = 0; i < sizeof(kOpts) / sizeof(kOpts[0]); i++) {
        if (kOpts[i] == cur) return kOpts[(i + 1) % (sizeof(kOpts) / sizeof(kOpts[0]))];
    }
    return kOpts[0];
}

void AppSettings::formatAutoLockLabel(uint16_t sec, char* out, size_t n) {
    if (sec == 0) {
        snprintf(out, n, "Never");
    } else {
        snprintf(out, n, "%um", static_cast<unsigned int>(sec / 60));
    }
}

uint16_t AppSettings::clampSleep(uint16_t v) {
    return (v == 0 || v == 15 || v == 30 || v == 60 || v == 120) ? v : 15;
}

uint16_t AppSettings::clampPair(uint16_t v) {
    return (v == 60 || v == 120 || v == 180) ? v : 60;
}

uint16_t AppSettings::clampSas(uint16_t v) {
    return (v == 60 || v == 90 || v == 120) ? v : 90;
}

uint16_t AppSettings::clampAutoLock(uint16_t v) {
    return (v == 0 || v == 300 || v == 600 || v == 900 || v == 1800) ? v : 300;
}
