#include "PowerCryptoGuards.h"
#include <bootloader_random.h>
#include <esp_system.h>
#include <cstring>

SemaphoreHandle_t        PowerCryptoGuards::_rngMutex         = nullptr;
esp_pm_lock_handle_t     PowerCryptoGuards::_cpuBoostLock     = nullptr;
esp_pm_lock_handle_t     PowerCryptoGuards::_audioNoSleepLock = nullptr;
esp_pm_lock_handle_t     PowerCryptoGuards::_audioApbLock     = nullptr;
esp_pm_lock_handle_t     PowerCryptoGuards::_cliNoSleepLock   = nullptr;
esp_pm_lock_handle_t     PowerCryptoGuards::_cliApbLock       = nullptr;
esp_pm_lock_handle_t     PowerCryptoGuards::_radioNoSleepLock = nullptr;
bool                     PowerCryptoGuards::_cliNoSleepHeld   = false;
bool                     PowerCryptoGuards::_radioNoSleepHeld = false;
uint32_t                 PowerCryptoGuards::_cliNoSleepUntilMs = 0;
mbedtls_entropy_context  PowerCryptoGuards::_entropy{};
mbedtls_ctr_drbg_context PowerCryptoGuards::_drbg{};
bool                     PowerCryptoGuards::_drbgReady        = false;

bool PowerCryptoGuards::initEarlyBoot() {
    if (!_rngMutex) {
        _rngMutex = xSemaphoreCreateMutex();
    }
    if (!_cpuBoostLock) {
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "crypto_boost", &_cpuBoostLock);
    }
    if (!_rngMutex || !_cpuBoostLock) return false;

    bootloader_random_enable();
    uint8_t hwSeed[64];
    esp_fill_random(hwSeed, sizeof(hwSeed));
    bootloader_random_disable();

    mbedtls_entropy_init(&_entropy);
    mbedtls_ctr_drbg_init(&_drbg);

    static constexpr const char* kPers = "Chatter2-Boot-DRBG-v1";
    int rc = mbedtls_ctr_drbg_seed(
        &_drbg,
        mbedtls_entropy_func,
        &_entropy,
        reinterpret_cast<const unsigned char*>(kPers),
        strlen(kPers)
    );

    if (rc == 0) {
        // Mix the 64-byte SAR ADC hardware seed directly into the DRBG state
        rc = mbedtls_ctr_drbg_update_ret(&_drbg, hwSeed, sizeof(hwSeed));
    }

    memset(hwSeed, 0, sizeof(hwSeed));
    _drbgReady = (rc == 0);
    return _drbgReady;
}

void PowerCryptoGuards::acquireBoost() {
    if (_cpuBoostLock) esp_pm_lock_acquire(_cpuBoostLock);
}

void PowerCryptoGuards::releaseBoost() {
    if (_cpuBoostLock) esp_pm_lock_release(_cpuBoostLock);
}

void PowerCryptoGuards::acquireAudioLock() {
    if (!_audioNoSleepLock) {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "audio_nosleep", &_audioNoSleepLock);
    }
    if (!_audioApbLock) {
        esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "audio_apb", &_audioApbLock);
    }
    if (_audioNoSleepLock) esp_pm_lock_acquire(_audioNoSleepLock);
    if (_audioApbLock)     esp_pm_lock_acquire(_audioApbLock);
}

void PowerCryptoGuards::releaseAudioLock() {
    if (_audioApbLock)     esp_pm_lock_release(_audioApbLock);
    if (_audioNoSleepLock) esp_pm_lock_release(_audioNoSleepLock);
}

void PowerCryptoGuards::holdCliNoSleep(uint32_t durationMs) {
    if (!_cliNoSleepLock) {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "cli_nosleep", &_cliNoSleepLock);
    }
    if (!_cliApbLock) {
        esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "cli_apb", &_cliApbLock);
    }
    uint32_t newUntil = millis() + durationMs;
    if (!_cliNoSleepHeld) {
        if (_cliNoSleepLock) esp_pm_lock_acquire(_cliNoSleepLock);
        if (_cliApbLock)     esp_pm_lock_acquire(_cliApbLock);
        _cliNoSleepHeld    = true;
        _cliNoSleepUntilMs = newUntil;
    } else if (static_cast<int32_t>(newUntil - _cliNoSleepUntilMs) > 0) {
        _cliNoSleepUntilMs = newUntil;
    }
}

bool PowerCryptoGuards::isCliNoSleepHeld() {
    return _cliNoSleepHeld;
}

void PowerCryptoGuards::serviceCliNoSleep() {
    if (_cliNoSleepHeld &&
        static_cast<int32_t>(millis() - _cliNoSleepUntilMs) >= 0) {
        if (_cliApbLock)     esp_pm_lock_release(_cliApbLock);
        if (_cliNoSleepLock) esp_pm_lock_release(_cliNoSleepLock);
        _cliNoSleepHeld = false;
    }
}

void PowerCryptoGuards::setRadioNoSleep(bool active) {
    if (!_radioNoSleepLock) {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "radio_active", &_radioNoSleepLock);
    }
    if (active && !_radioNoSleepHeld) {
        if (_radioNoSleepLock) esp_pm_lock_acquire(_radioNoSleepLock);
        _radioNoSleepHeld = true;
    } else if (!active && _radioNoSleepHeld) {
        if (_radioNoSleepLock) esp_pm_lock_release(_radioNoSleepLock);
        _radioNoSleepHeld = false;
    }
}

bool PowerCryptoGuards::fillHardwareRandom(uint8_t* buf, size_t len) {
    if (!_drbgReady || !_rngMutex || !buf || len == 0) return false;

    if (xSemaphoreTake(_rngMutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return false;
    }

    int rc = mbedtls_ctr_drbg_random(&_drbg, buf, len);
    xSemaphoreGive(_rngMutex);
    return (rc == 0);
}

int PowerCryptoGuards::readBatteryRaw(uint8_t batteryAdcPin) {
    return analogRead(batteryAdcPin);
}
