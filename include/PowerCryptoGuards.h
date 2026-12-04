#pragma once

#include <Arduino.h>
#include <bootloader_random.h>
#include <esp_pm.h>
#include <esp_system.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

class PowerCryptoGuards {
public:
    // MUST be called once in setup() BEFORE analogRead() or display/radio SPI init.
    // Enables internal SAR ADC noise once to seed a hardware-backed CTR-DRBG with
    // 64 bytes of true entropy, then permanently disables bootloader_random so ADC1
    // battery polling never contends with the RNG peripheral.
    static bool initEarlyBoot() {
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

    static void acquireBoost() {
        if (_cpuBoostLock) esp_pm_lock_acquire(_cpuBoostLock);
    }

    static void releaseBoost() {
        if (_cpuBoostLock) esp_pm_lock_release(_cpuBoostLock);
    }

    static void acquireAudioLock() {
        if (!_audioNoSleepLock) {
            esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "audio_nosleep", &_audioNoSleepLock);
        }
        if (!_audioApbLock) {
            esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "audio_apb", &_audioApbLock);
        }
        if (_audioNoSleepLock) esp_pm_lock_acquire(_audioNoSleepLock);
        if (_audioApbLock)     esp_pm_lock_acquire(_audioApbLock);
    }

    static void releaseAudioLock() {
        if (_audioApbLock)     esp_pm_lock_release(_audioApbLock);
        if (_audioNoSleepLock) esp_pm_lock_release(_audioNoSleepLock);
    }

    static void holdCliNoSleep(uint32_t durationMs) {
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

    static bool isCliNoSleepHeld() { return _cliNoSleepHeld; }

    static void serviceCliNoSleep() {
        if (_cliNoSleepHeld &&
            static_cast<int32_t>(millis() - _cliNoSleepUntilMs) >= 0) {
            if (_cliApbLock)     esp_pm_lock_release(_cliApbLock);
            if (_cliNoSleepLock) esp_pm_lock_release(_cliNoSleepLock);
            _cliNoSleepHeld = false;
        }
    }

    static void setRadioNoSleep(bool active) {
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

    // Thread-safe cryptographic random bytes from the boot-seeded CTR-DRBG
    static bool fillHardwareRandom(uint8_t* buf, size_t len) {
        if (!_drbgReady || !_rngMutex || !buf || len == 0) return false;

        if (xSemaphoreTake(_rngMutex, pdMS_TO_TICKS(500)) != pdTRUE) {
            return false;
        }

        int rc = mbedtls_ctr_drbg_random(&_drbg, buf, len);
        xSemaphoreGive(_rngMutex);
        return (rc == 0);
    }

    // Safe battery divider read on ADC1 (bootloader_random is permanently off after boot)
    static int readBatteryRaw(uint8_t batteryAdcPin) {
        return analogRead(batteryAdcPin);
    }

private:
    static inline SemaphoreHandle_t        _rngMutex         = nullptr;
    static inline esp_pm_lock_handle_t     _cpuBoostLock     = nullptr;
    static inline esp_pm_lock_handle_t     _audioNoSleepLock = nullptr;
    static inline esp_pm_lock_handle_t     _audioApbLock     = nullptr;
    static inline esp_pm_lock_handle_t     _cliNoSleepLock   = nullptr;
    static inline esp_pm_lock_handle_t     _cliApbLock       = nullptr;
    static inline esp_pm_lock_handle_t     _radioNoSleepLock = nullptr;
    static inline bool                     _cliNoSleepHeld   = false;
    static inline bool                     _radioNoSleepHeld = false;
    static inline uint32_t                 _cliNoSleepUntilMs = 0;
    static inline mbedtls_entropy_context  _entropy{};
    static inline mbedtls_ctr_drbg_context _drbg{};
    static inline bool                     _drbgReady        = false;
};

// Scoped RAII helper: ramps to 240 MHz for asymmetric crypto (race-to-sleep),
// then releases the PM lock immediately on scope exit.
struct CryptoBoostGuard {
    CryptoBoostGuard()  { PowerCryptoGuards::acquireBoost(); }
    ~CryptoBoostGuard() { PowerCryptoGuards::releaseBoost(); }
};

struct AudioClockGuard {
    AudioClockGuard()  { PowerCryptoGuards::acquireAudioLock(); }
    ~AudioClockGuard() { PowerCryptoGuards::releaseAudioLock(); }
};
