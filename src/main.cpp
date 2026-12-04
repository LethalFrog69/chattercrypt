#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_pm.h>
#include <esp_sleep.h>
#include "AppEvents.h"
#include "AppSettings.h"
#include "BoardPins.h"
#include "PowerCryptoGuards.h"
#include "Hardware/DisplayAndKeypad.h"
#include "UI/ChatterAppUI.h"
#include "Tasks/RadioCryptoTask.h"
#include "Tasks/UiPowerTask.h"

QueueHandle_t gRadioQueue = nullptr;
QueueHandle_t gUiQueue    = nullptr;

static void initPowerManagement() {
    // Allow LLCC68 DIO1 interrupt to wake ESP32 from automatic light sleep
    gpio_wakeup_enable(static_cast<gpio_num_t>(BoardPins::LORA_DIO1), GPIO_INTR_HIGH_LEVEL);
    esp_sleep_enable_gpio_wakeup();

#if CHATTER_DEBUG_CLI
    // Keep UART0 glitch-free for 8 s on boot (auto-releases for portable battery sleep)
    PowerCryptoGuards::holdCliNoSleep(8000);
#endif

    esp_pm_config_esp32_t pm_cfg = {
        .max_freq_mhz       = 240,
        .min_freq_mhz       = 80,
        .light_sleep_enable = true
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm_cfg));
}

void setup() {
    PowerCryptoGuards::initEarlyBoot();
    initPowerManagement();

#if CHATTER_DEBUG_CLI
    Serial.begin(115200, SERIAL_8N1, 3, 1);
    {
        uart_config_t ucfg{};
        ucfg.baud_rate           = 115200;
        ucfg.data_bits           = UART_DATA_8_BITS;
        ucfg.parity              = UART_PARITY_DISABLE;
        ucfg.stop_bits           = UART_STOP_BITS_1;
        ucfg.flow_ctrl           = UART_HW_FLOWCTRL_DISABLE;
        ucfg.rx_flow_ctrl_thresh = 122;
        ucfg.source_clk          = UART_SCLK_REF_TICK;
        uart_param_config(UART_NUM_0, &ucfg);
    }
    Serial.setRxFIFOFull(1);
    uart_set_wakeup_threshold(UART_NUM_0, 3);
    esp_sleep_enable_uart_wakeup(UART_NUM_0);
#endif

    DisplayAndKeypad::init();
#if CHATTER_DEBUG_CLI
    Serial.printf("\n[Chatter2] Boot UID:%04X HWRev:%u\n",
                  static_cast<unsigned int>((ESP.getEfuseMac() >> 32) & 0xFFFF),
                  DisplayAndKeypad::hwRev);
    Serial.flush();
#endif
    AppSettings::load(ESP.getEfuseMac());
    ChatterAppUI::init(ESP.getEfuseMac());

    // Queue depth 4 keeps both 796-byte queues under ~6.5 KB RAM total
    gRadioQueue = xQueueCreate(4, sizeof(RadioCmd));
    gUiQueue    = xQueueCreate(4, sizeof(UiEvent));

    xTaskCreatePinnedToCore(
        radioCryptoTask,
        "RadioCrypto",
        12288,
        nullptr,
        2,
        nullptr,
        0
    );

    xTaskCreatePinnedToCore(
        uiPowerTask,
        "UiPower",
        12288,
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
