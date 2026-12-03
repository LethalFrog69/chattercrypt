#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_pm.h>
#include <esp_sleep.h>
#include "AppEvents.h"
#include "BoardPins.h"
#include "PowerCryptoGuards.h"
#include "Hardware/DisplayAndKeypad.h"
#include "UI/ChatterAppUI.h"
#include "Tasks/RadioCryptoTask.h"
#include "Tasks/UiPowerTask.h"

QueueHandle_t gRadioQueue = nullptr;
QueueHandle_t gUiQueue    = nullptr;

static void initPowerManagement() {
    // Allow LLCC68 DIO1 interrupt pin to wake ESP32 from automatic light sleep
    gpio_wakeup_enable(static_cast<gpio_num_t>(BoardPins::LORA_DIO1), GPIO_INTR_HIGH_LEVEL);
    esp_sleep_enable_gpio_wakeup();

    esp_pm_config_esp32_t pm_cfg = {
        .max_freq_mhz       = 240,
        .min_freq_mhz       = 40,
        .light_sleep_enable = true
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm_cfg));
}

void setup() {
    Serial.begin(115200);

    PowerCryptoGuards::initEarlyBoot();
    initPowerManagement();

    DisplayAndKeypad::init();
    Serial.printf("\n[Chatter2] Boot UID:%04X HWRev:%u\n",
                  (unsigned int)(ESP.getEfuseMac() & 0xFFFF),
                  DisplayAndKeypad::hwRev);
    ChatterAppUI::init(ESP.getEfuseMac());

    // Queue depth 4 keeps both 796-byte queues under ~6.5 KB RAM total
    gRadioQueue = xQueueCreate(4, sizeof(RadioCmd));
    gUiQueue    = xQueueCreate(4, sizeof(UiEvent));

    xTaskCreatePinnedToCore(
        radioCryptoTask,
        "RadioCrypto",
        8192,
        nullptr,
        2,
        nullptr,
        0
    );

    xTaskCreatePinnedToCore(
        uiPowerTask,
        "UiPower",
        8192,
        nullptr,
        1,
        nullptr,
        1
    );

    // Reclaim Arduino's default loopTask stack (8 KB)
    vTaskDelete(nullptr);
}

void loop() {
    // Unused; deleted at end of setup()
}
