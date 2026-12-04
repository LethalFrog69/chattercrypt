#pragma once

#include <Arduino.h>
#include <esp_pm.h>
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
    static bool initEarlyBoot();

    static void acquireBoost();
    static void releaseBoost();

    static void acquireAudioLock();
    static void releaseAudioLock();

    static void holdCliNoSleep(uint32_t durationMs);
    static bool isCliNoSleepHeld();
    static void serviceCliNoSleep();

    static void setRadioNoSleep(bool active);

    // Thread-safe cryptographic random bytes from the boot-seeded CTR-DRBG
    static bool fillHardwareRandom(uint8_t* buf, size_t len);

    // Safe battery divider read on ADC1 (bootloader_random is permanently off after boot)
    static int readBatteryRaw(uint8_t batteryAdcPin);

private:
    static SemaphoreHandle_t        _rngMutex;
    static esp_pm_lock_handle_t     _cpuBoostLock;
    static esp_pm_lock_handle_t     _audioNoSleepLock;
    static esp_pm_lock_handle_t     _audioApbLock;
    static esp_pm_lock_handle_t     _cliNoSleepLock;
    static esp_pm_lock_handle_t     _cliApbLock;
    static esp_pm_lock_handle_t     _radioNoSleepLock;
    static bool                     _cliNoSleepHeld;
    static bool                     _radioNoSleepHeld;
    static uint32_t                 _cliNoSleepUntilMs;
    static mbedtls_entropy_context  _entropy;
    static mbedtls_ctr_drbg_context _drbg;
    static bool                     _drbgReady;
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
