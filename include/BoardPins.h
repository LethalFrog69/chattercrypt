#pragma once
#include <Arduino.h>
#include <soc/efuse_reg.h>

// =============================================================================
// CircuitMess Chatter 2.0 GPIO Pin Map & Keypad Bit Indices
// Verified against CircuitMess/Chatter-Library & Chatter2-Library
// Supports both HWRevision 0 (panel1) and HWRevision 1 (panel2, 2025 v2.0).
// =============================================================================
namespace BoardPins {
    // ST7735S 160x128 TFT Display (VSPI)
    static constexpr int  TFT_MOSI            = 26;
    static constexpr int  TFT_SCLK            = 27;
    static constexpr int  TFT_CS              = -1;   // Rev 0 default (hardwired grounded)
    static constexpr int  TFT_DC              = 33;
    static constexpr int  TFT_RST             = 15;   // Rev 0 default
    static constexpr int  TFT_BL              = 32;
    static constexpr bool TFT_BL_ACTIVE_LOW   = true; // LOW = backlight ON
    static constexpr int  TFT_OFFSET_X        = 0;
    static constexpr int  TFT_OFFSET_Y        = 0;
    static constexpr int  TFT_OFFSET_ROTATION = 2;

    // Hardware Revision 0 (panel1) vs Revision 1 (panel2) display overrides
    static constexpr int  TFT_CS_REV0         = -1;
    static constexpr int  TFT_RST_REV0        = 15;
    static constexpr int  TFT_OFFSET_X_REV0   = 0;
    static constexpr int  TFT_OFFSET_Y_REV0   = 0;
    static constexpr bool TFT_RGB_ORDER_REV0  = false;

    static constexpr int  TFT_CS_REV1         = 15;
    static constexpr int  TFT_RST_REV1        = 13;
    static constexpr int  TFT_OFFSET_X_REV1   = -2;
    static constexpr int  TFT_OFFSET_Y_REV1   = 1;
    static constexpr bool TFT_RGB_ORDER_REV1  = true;

    // Semtech LLCC68 LoRa Transceiver (HSPI)
    static constexpr int  LORA_MOSI           = 5;
    static constexpr int  LORA_MISO           = 17;
    static constexpr int  LORA_SCLK           = 16;
    static constexpr int  LORA_CS             = 14;
    static constexpr int  LORA_DIO1           = 18;
    static constexpr int  LORA_RST            = -1;   // Not connected (RADIOLIB_NC)
    static constexpr int  LORA_BUSY           = 4;

    // Dual 74HC165 PISO Shift-Register Keypad (16 buttons) + Direct Wake Button
    static constexpr int  KEY_LOAD            = 21; // PL (Parallel Load, active LOW)
    static constexpr int  KEY_CLK             = 22; // CP (Clock)
    static constexpr int  KEY_DATA            = 23; // Q7 (Serial Out)
    static constexpr int  KEY_WAKE            = 36; // Rev 0 wake; Rev 1 uses GPIO 36 for Battery ADC

    // 74HC165 button bit indices (MSB shifted first into bit 15, LSB into bit 0)
    static constexpr uint8_t BTN_R            = 0;
    static constexpr uint8_t BTN_9            = 1;
    static constexpr uint8_t BTN_6            = 2;
    static constexpr uint8_t BTN_3            = 3;
    static constexpr uint8_t BTN_LEFT         = 4;
    static constexpr uint8_t BTN_RIGHT        = 5;
    static constexpr uint8_t BTN_ENTER        = 6;
    static constexpr uint8_t BTN_BACK         = 7;
    static constexpr uint8_t BTN_L            = 8;
    static constexpr uint8_t BTN_7            = 9;
    static constexpr uint8_t BTN_4            = 10;
    static constexpr uint8_t BTN_1            = 11;
    static constexpr uint8_t BTN_2            = 12;
    static constexpr uint8_t BTN_5            = 13;
    static constexpr uint8_t BTN_8            = 14;
    static constexpr uint8_t BTN_0            = 15;

    // Battery Voltage Divider (ADC1) & Piezo Buzzer
    static constexpr int  BATTERY_ADC         = 34;   // Rev 0 default
    static constexpr int  BATTERY_ADC_REV0    = 34;
    static constexpr int  BATTERY_ADC_REV1    = 36;
    static constexpr int  BATTERY_CALIB_EN    = 25;
    static constexpr int  BATTERY_CALIB_READ  = 39;
    static constexpr int  PIEZO_PIN           = 19;

    // CircuitOS HWRevision eFuse check (0 = original/panel1, 1 = 2025 v2.0/panel2)
    inline uint8_t detectHwRevision() {
        return static_cast<uint8_t>(REG_GET_FIELD(EFUSE_BLK3_RDATA0_REG, EFUSE_ADC1_TP_LOW));
    }
}
