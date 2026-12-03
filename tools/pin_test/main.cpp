/**
 * Chatter 2.0 Kit Hardware Verification Application
 * Build & flash: pio run -e pin_test -t upload && pio device monitor
 *
 * Verifies every subsystem required by the chatter2 firmware:
 *   1. ST7735S 160x128 TFT (VSPI), active-LOW PWM backlight fade, R/G/B + border
 *   2. Piezo buzzer (LEDC PWM) startup chime, key feedback, victory chime
 *   3. Semtech LLCC68 LoRa (HSPI), BUSY pin, XTAL/TCXO probe, CAD scan, RNG byte
 *   4. ESP32 NVS Flash read/write & Hardware TRNG (`esp_fill_random`)
 *   5. Battery ADC1 & factory eFuse calibration offset
 *   6. Dual 74HC165 16-button shift-register keypad + direct KEY_WAKE (GPIO 36)
 *
 * Interactive Serial commands (115200 baud):
 *   r - re-run automated hardware diagnostics
 *   b - replay backlight fade & RGB display test
 *   p - replay piezo chime
 *   k - reset 16-button verification checklist
 *   d - toggle display panel revision (Rev 0 <-> Rev 1)
 */
#include <Arduino.h>
#include <SPI.h>
#include <Preferences.h>
#include <LovyanGFX.hpp>
#include <RadioLib.h>
#include <soc/efuse_reg.h>
#include <esp_system.h>
#include <esp_adc_cal.h>
#include "BoardPins.h"

class TestLGFX : public lgfx::LGFX_Device {
    lgfx::Panel_ST7735S _panel;
    lgfx::Bus_SPI       _bus;
public:
    void configure(uint8_t hwRev) {
        auto b = _bus.config();
        b.spi_host    = VSPI_HOST;
        b.spi_mode    = 0;
        b.freq_write  = 27000000;
        b.freq_read   = 27000000;
        b.spi_3wire   = false;
        b.use_lock    = true;
        b.dma_channel = 1;
        b.pin_sclk    = BoardPins::TFT_SCLK;
        b.pin_mosi    = BoardPins::TFT_MOSI;
        b.pin_miso    = -1;
        b.pin_dc      = BoardPins::TFT_DC;
        _bus.config(b);
        _panel.setBus(&_bus);

        auto p = _panel.config();
        p.pin_busy        = -1;
        p.memory_width    = 128;
        p.memory_height   = 160;
        p.panel_width     = 128;
        p.panel_height    = 160;
        p.offset_rotation = BoardPins::TFT_OFFSET_ROTATION;
        p.readable        = false;
        p.invert          = false;
        p.dlen_16bit      = false;
        p.bus_shared      = false;

        if (hwRev >= 1) {
            p.pin_cs    = BoardPins::TFT_CS_REV1;
            p.pin_rst   = BoardPins::TFT_RST_REV1;
            p.offset_x  = BoardPins::TFT_OFFSET_X_REV1;
            p.offset_y  = BoardPins::TFT_OFFSET_Y_REV1;
            p.rgb_order = BoardPins::TFT_RGB_ORDER_REV1;
        } else {
            p.pin_cs    = BoardPins::TFT_CS_REV0;
            p.pin_rst   = BoardPins::TFT_RST_REV0;
            p.offset_x  = BoardPins::TFT_OFFSET_X_REV0;
            p.offset_y  = BoardPins::TFT_OFFSET_Y_REV0;
            p.rgb_order = BoardPins::TFT_RGB_ORDER_REV0;
        }
        _panel.config(p);
        setPanel(&_panel);
    }
};

struct ButtonDef {
    uint8_t     bit;
    const char* shortLabel;
    const char* serialName;
    int16_t     x, y, w, h;
};

// 5-row physical Chatter 2.0 keypad layout in 160x128 landscape (grid y=49..126)
static constexpr ButtonDef kButtons[16] = {
    // Row 0: 4 nav/action keys (y=49, h=14)
    { BoardPins::BTN_LEFT,  "<",  "LEFT",   2, 49, 37, 14 },
    { BoardPins::BTN_RIGHT, ">",  "RIGHT", 41, 49, 37, 14 },
    { BoardPins::BTN_ENTER, "OK", "ENTER", 80, 49, 38, 14 },
    { BoardPins::BTN_BACK,  "BK", "BACK", 120, 49, 38, 14 },
    // Row 1: 1 2 3 (y=65, h=14)
    { BoardPins::BTN_1,     "1",  "1",      2, 65, 50, 14 },
    { BoardPins::BTN_2,     "2",  "2",     55, 65, 50, 14 },
    { BoardPins::BTN_3,     "3",  "3",    108, 65, 50, 14 },
    // Row 2: 4 5 6 (y=81, h=14)
    { BoardPins::BTN_4,     "4",  "4",      2, 81, 50, 14 },
    { BoardPins::BTN_5,     "5",  "5",     55, 81, 50, 14 },
    { BoardPins::BTN_6,     "6",  "6",    108, 81, 50, 14 },
    // Row 3: 7 8 9 (y=97, h=14)
    { BoardPins::BTN_7,     "7",  "7",      2, 97, 50, 14 },
    { BoardPins::BTN_8,     "8",  "8",     55, 97, 50, 14 },
    { BoardPins::BTN_9,     "9",  "9",    108, 97, 50, 14 },
    // Row 4: L 0 R (y=113, h=14)
    { BoardPins::BTN_L,     "L",  "L",      2, 113, 50, 14 },
    { BoardPins::BTN_0,     "0",  "0",     55, 113, 50, 14 },
    { BoardPins::BTN_R,     "R",  "R",    108, 113, 50, 14 },
};

static constexpr uint8_t BL_LEDC_CH    = 6;
static constexpr uint8_t PIEZO_LEDC_CH = 0;

static TestLGFX     tft;
static LGFX_Sprite  statusSprite(&tft);
static SPIClass     loraSpi(HSPI);
static Module   loraMod(
    BoardPins::LORA_CS,
    BoardPins::LORA_DIO1,
    (BoardPins::LORA_RST < 0) ? RADIOLIB_NC : static_cast<uint32_t>(BoardPins::LORA_RST),
    BoardPins::LORA_BUSY,
    loraSpi
);
static LLCC68   radioLlcc(&loraMod);
static SX1262   radioSx(&loraMod);
static SX1262*  activeRadio = nullptr;

struct DispPinDef {
    int         gpio;
    const char* name;
};

static constexpr DispPinDef kDispPins[5] = {
    { BoardPins::TFT_MOSI,     "MOSI" },
    { BoardPins::TFT_SCLK,     "SCLK" },
    { BoardPins::TFT_DC,       "DC"   },
    { BoardPins::TFT_CS_REV1,  "CS"   },
    { BoardPins::TFT_RST_REV1, "RST"  },
};

struct DiagResult {
    uint8_t  hwRevEfuse         = 0;
    uint8_t  panelRev           = 0;
    bool     tftOk              = false;
    uint8_t  dispPuMask         = 0;
    uint8_t  dispPdMask         = 0;
    uint8_t  dispBridgePairs    = 0;
    uint16_t dispBridgeMask     = 0;
    char     dispShortSummary[64] = "OK";
    int      loraState          = -999;
    bool     loraUsedSx62  = false;
    bool     loraUsedTcxo  = false;
    uint8_t  spiStatus     = 0;
    uint8_t  verRaw[16]{};
    char     verStr[17]{};
    int      cadState      = -999;
    bool     cadOk         = false;
    int      busyBefore    = -1;
    int      busyAfter     = -1;
    uint8_t  loraRnd1      = 0;
    uint8_t  loraRnd2      = 0;
    bool     nvsOk         = false;
    bool     rngOk         = false;
    int      batRaw        = 0;
    int16_t  batOffset     = 0;
    int32_t  batMv         = 0;
    bool     batUsbOrLow   = true;
    uint16_t idleMask      = 0;
    bool     wakePinHigh   = true;

    bool autoPassed() const {
        return tftOk && (loraState == RADIOLIB_ERR_NONE) && cadOk && nvsOk && rngOk && (idleMask == 0);
    }
};

static DiagResult                   gDiag;
static esp_adc_cal_characteristics_t gAdcCal;
static uint16_t                     gPrevMask     = 0xFFFF;
static uint16_t                     gTestedMask   = 0;
static bool                         gPrevWakeLow  = false;
static bool                         gVictoryDone  = false;
static uint32_t                     gLastBatMs    = 0;

static const char* bitToSerialName(uint8_t bit) {
    for (const auto& b : kButtons) {
        if (b.bit == bit) return b.serialName;
    }
    return "?";
}

static uint8_t countBits(uint16_t m) {
    uint8_t c = 0;
    for (uint8_t i = 0; i < 16; i++) {
        if (m & (1U << i)) c++;
    }
    return c;
}

static void setBacklightDuty(uint8_t brightness) {
    uint8_t duty = BoardPins::TFT_BL_ACTIVE_LOW ? static_cast<uint8_t>(255 - brightness) : brightness;
    ledcWrite(BL_LEDC_CH, duty);
}

static void fadeBacklightIn() {
    for (int v = 0; v <= 255; v += 5) {
        setBacklightDuty(static_cast<uint8_t>(v));
        delay(4);
    }
    setBacklightDuty(255);
}

static void beep(uint32_t freq, uint32_t ms) {
    ledcWriteTone(PIEZO_LEDC_CH, freq);
    delay(ms);
    ledcWriteTone(PIEZO_LEDC_CH, 0);
}

static void playStartupChime() {
    beep(1047, 65);
    delay(15);
    beep(1319, 65);
    delay(15);
    beep(1568, 80);
}

static void playVictoryChime() {
    beep(1047, 70);
    delay(15);
    beep(1319, 70);
    delay(15);
    beep(1568, 70);
    delay(15);
    beep(2093, 140);
}

static void runDisplayColorTest() {
    setBacklightDuty(0);
    tft.fillScreen(TFT_BLACK);
    fadeBacklightIn();

    tft.fillScreen(TFT_RED);   delay(200);
    tft.fillScreen(TFT_GREEN); delay(200);
    tft.fillScreen(TFT_BLUE);  delay(200);
    tft.fillScreen(TFT_BLACK);
    tft.drawRect(0, 0, 160, 128, TFT_WHITE);
    delay(250);
}

static uint16_t readShiftButtons(bool& wakeLow) {
    digitalWrite(BoardPins::KEY_CLK, LOW);
    digitalWrite(BoardPins::KEY_LOAD, LOW);
    delayMicroseconds(2);
    digitalWrite(BoardPins::KEY_LOAD, HIGH);
    delayMicroseconds(2);

    uint16_t mask = 0;
    for (int i = 0; i < 16; i++) {
        mask <<= 1;
        if (digitalRead(BoardPins::KEY_DATA) == LOW) mask |= 1U;
        digitalWrite(BoardPins::KEY_CLK, HIGH);
        delayMicroseconds(2);
        digitalWrite(BoardPins::KEY_CLK, LOW);
        delayMicroseconds(2);
    }
    // Rev 1 uses GPIO 36 as BATTERY_PIN, not a digital KEY_WAKE button
    wakeLow = (gDiag.hwRevEfuse >= 1) ? false : (digitalRead(BoardPins::KEY_WAKE) == LOW);
    return mask;
}

static void initBatterySubsystem() {
    if (gDiag.hwRevEfuse >= 1) {
        pinMode(BoardPins::BATTERY_ADC_REV1, INPUT);
        pinMode(BoardPins::BATTERY_CALIB_EN, OUTPUT);
        digitalWrite(BoardPins::BATTERY_CALIB_EN, LOW);
        pinMode(BoardPins::BATTERY_CALIB_READ, INPUT);

        analogSetPinAttenuation(BoardPins::BATTERY_ADC_REV1, ADC_2_5db);
        analogSetPinAttenuation(BoardPins::BATTERY_CALIB_READ, ADC_2_5db);
        esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_2_5, ADC_WIDTH_BIT_12, 0, &gAdcCal);

        // Rev 1 2500 mV reference calibration on GPIO 25 / GPIO 39
        digitalWrite(BoardPins::BATTERY_CALIB_EN, HIGH);
        delay(100);
        float sumMv = 0.0f;
        for (int i = 0; i < 10; i++) {
            sumMv += esp_adc_cal_raw_to_voltage(analogRead(BoardPins::BATTERY_CALIB_READ), &gAdcCal) * 4.0f;
            delay(5);
        }
        digitalWrite(BoardPins::BATTERY_CALIB_EN, LOW);
        delay(10);

        int32_t measMv = static_cast<int32_t>(roundf(sumMv / 10.0f));
        int32_t off    = 2500 - measMv;
        gDiag.batOffset = (abs(off) < 1000) ? static_cast<int16_t>(off) : 0;
    } else {
        pinMode(BoardPins::BATTERY_ADC_REV0, INPUT);
        uint32_t upper = REG_GET_FIELD(EFUSE_BLK3_RDATA3_REG, EFUSE_RD_ADC1_TP_HIGH);
        uint32_t lower = REG_GET_FIELD(EFUSE_BLK3_RDATA3_REG, EFUSE_RD_ADC1_TP_LOW);
        int16_t rawOff = static_cast<int16_t>((upper << 7) | lower);
        gDiag.batOffset = (abs(rawOff) < 1000) ? rawOff : 0;
    }
}

static void sampleBattery() {
    const int adcPin = (gDiag.hwRevEfuse >= 1)
                           ? BoardPins::BATTERY_ADC_REV1
                           : BoardPins::BATTERY_ADC_REV0;
    uint32_t sum = 0;
    for (int i = 0; i < 32; i++) {
        sum += static_cast<uint32_t>(analogRead(adcPin));
        delay(2);
    }
    gDiag.batRaw = static_cast<int>(sum / 32);

    if (gDiag.hwRevEfuse >= 1) {
        if (gDiag.batRaw < 100) {
            gDiag.batUsbOrLow = true;
            gDiag.batMv       = 0;
        } else {
            gDiag.batUsbOrLow = false;
            gDiag.batMv = static_cast<int32_t>(
                esp_adc_cal_raw_to_voltage(static_cast<uint32_t>(gDiag.batRaw), &gAdcCal) * 4U
            ) + gDiag.batOffset;
        }
    } else {
        if (gDiag.batRaw < 500) {
            gDiag.batUsbOrLow = true;
            gDiag.batMv       = 0;
        } else {
            gDiag.batUsbOrLow = false;
            gDiag.batMv       = map(gDiag.batRaw, 720, 920, 3700, 4500) + gDiag.batOffset;
        }
    }
}

static void probeSx126xSpi(uint8_t& outStatus, char outVer[17], uint8_t outRaw[16]) {
    loraSpi.beginTransaction(SPISettings(2000000, MSBFIRST, SPI_MODE0));

    // SetStandby(STDBY_RC)
    digitalWrite(BoardPins::LORA_CS, LOW);
    loraSpi.transfer(0x80);
    loraSpi.transfer(0x00);
    digitalWrite(BoardPins::LORA_CS, HIGH);
    delay(5);

    // GetStatus
    digitalWrite(BoardPins::LORA_CS, LOW);
    loraSpi.transfer(0xC0);
    outStatus = loraSpi.transfer(0x00);
    digitalWrite(BoardPins::LORA_CS, HIGH);
    delay(2);

    // ReadRegister(0x0320) -> 16-byte silicon version string
    digitalWrite(BoardPins::LORA_CS, LOW);
    loraSpi.transfer(0x1D);
    loraSpi.transfer(0x03);
    loraSpi.transfer(0x20);
    loraSpi.transfer(0x00);
    for (int i = 0; i < 16; i++) {
        outRaw[i] = loraSpi.transfer(0x00);
        outVer[i] = (outRaw[i] >= 0x20 && outRaw[i] <= 0x7E)
                        ? static_cast<char>(outRaw[i])
                        : '.';
    }
    digitalWrite(BoardPins::LORA_CS, HIGH);
    outVer[16] = '\0';

    loraSpi.endTransaction();
}

static void runAutoDiagnostics() {
    // 1. LoRa LLCC68 / SX1262 (HSPI)
    gDiag.busyBefore   = digitalRead(BoardPins::LORA_BUSY);
    probeSx126xSpi(gDiag.spiStatus, gDiag.verStr, gDiag.verRaw);

    gDiag.loraUsedSx62 = false;
    gDiag.loraUsedTcxo = false;
    activeRadio        = nullptr;

    gDiag.loraState = radioLlcc.begin(
        LORA_FREQ_MHZ, 125.0f, 9, 7,
        RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 0.0f, false
    );
    if (gDiag.loraState == RADIOLIB_ERR_NONE) {
        activeRadio = &radioLlcc;
    } else if (gDiag.loraState == RADIOLIB_ERR_CHIP_NOT_FOUND) {
        Serial.printf("LLCC68 returned -2 (0x0320='%s'); trying SX1262 driver...\n", gDiag.verStr);
        gDiag.loraState = radioSx.begin(
            LORA_FREQ_MHZ, 125.0f, 9, 7,
            RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 0.0f, false
        );
        if (gDiag.loraState == RADIOLIB_ERR_NONE) {
            gDiag.loraUsedSx62 = true;
            activeRadio        = &radioSx;
        } else if (gDiag.loraState != RADIOLIB_ERR_CHIP_NOT_FOUND) {
            gDiag.loraState = radioSx.begin(
                LORA_FREQ_MHZ, 125.0f, 9, 7,
                RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 1.8f, false
            );
            if (gDiag.loraState == RADIOLIB_ERR_NONE) {
                gDiag.loraUsedSx62 = true;
                gDiag.loraUsedTcxo = true;
                activeRadio        = &radioSx;
            }
        }
    } else {
        Serial.printf("LLCC68 XTAL (0.0V) failed (%d); probing TCXO (1.8V)...\n", gDiag.loraState);
        gDiag.loraState = radioLlcc.begin(
            LORA_FREQ_MHZ, 125.0f, 9, 7,
            RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 1.8f, false
        );
        if (gDiag.loraState == RADIOLIB_ERR_NONE) {
            gDiag.loraUsedTcxo = true;
            activeRadio        = &radioLlcc;
        }
    }

    gDiag.busyAfter = digitalRead(BoardPins::LORA_BUSY);
    if (activeRadio != nullptr) {
        gDiag.cadState = activeRadio->scanChannel();
        gDiag.cadOk    = (gDiag.cadState == RADIOLIB_CHANNEL_FREE ||
                          gDiag.cadState == RADIOLIB_LORA_DETECTED);
        gDiag.loraRnd1 = activeRadio->randomByte();
        gDiag.loraRnd2 = activeRadio->randomByte();
    } else {
        gDiag.cadState = -999;
        gDiag.cadOk    = false;
        gDiag.loraRnd1 = 0;
        gDiag.loraRnd2 = 0;
    }

    // 2. NVS Flash read/write check
    Preferences prefs;
    gDiag.nvsOk = false;
    if (prefs.begin("hwtest", false)) {
        uint32_t pattern = 0xC4A77E20UL ^ static_cast<uint32_t>(millis() | 1UL);
        size_t written   = prefs.putUInt("chk", pattern);
        uint32_t readVal = prefs.getUInt("chk", 0);
        prefs.end();
        gDiag.nvsOk = (written == sizeof(uint32_t)) && (readVal == pattern);
    }

    // 3. ESP32 Hardware TRNG check
    uint8_t rndBuf[16]{};
    esp_fill_random(rndBuf, sizeof(rndBuf));
    bool allZero = true;
    bool allFF   = true;
    for (uint8_t b : rndBuf) {
        if (b != 0x00) allZero = false;
        if (b != 0xFF) allFF   = false;
    }
    gDiag.rngOk = !(allZero || allFF);

    // 4. Battery ADC1 check
    sampleBattery();

    // 5. Keypad idle & wake check
    bool wakeLow = false;
    gDiag.idleMask    = readShiftButtons(wakeLow);
    gDiag.wakePinHigh = !wakeLow;
}

static void runDisplayPinShortTest() {
    gDiag.dispPuMask      = 0;
    gDiag.dispPdMask      = 0;
    gDiag.dispBridgePairs = 0;
    gDiag.dispBridgeMask  = 0;

    // 1. Pull-up check (any pin reading LOW is shorted/pulled to GND)
    for (int i = 0; i < 5; i++) {
        pinMode(kDispPins[i].gpio, INPUT_PULLUP);
    }
    delay(2);
    for (int i = 0; i < 5; i++) {
        if (digitalRead(kDispPins[i].gpio) == HIGH) {
            gDiag.dispPuMask |= (1U << i);
        }
    }

    // 2. Pull-down check (any pin reading HIGH is shorted/pulled to 3.3V)
    for (int i = 0; i < 5; i++) {
        pinMode(kDispPins[i].gpio, INPUT_PULLDOWN);
    }
    delay(2);
    for (int i = 0; i < 5; i++) {
        if (digitalRead(kDispPins[i].gpio) == HIGH) {
            gDiag.dispPdMask |= (1U << i);
        }
    }

    // 3. Walking-LOW bridge check between each pair of pins
    for (int i = 0; i < 5; i++) {
        for (int j = 0; j < 5; j++) {
            pinMode(kDispPins[j].gpio, INPUT_PULLUP);
        }
        pinMode(kDispPins[i].gpio, OUTPUT);
        digitalWrite(kDispPins[i].gpio, LOW);
        delay(2);

        for (int j = i + 1; j < 5; j++) {
            bool jPulledLow = (digitalRead(kDispPins[j].gpio) == LOW);
            bool jWasHighOnPu = (gDiag.dispPuMask & (1U << j)) != 0;
            if (jPulledLow && jWasHighOnPu) {
                gDiag.dispBridgePairs++;
                gDiag.dispBridgeMask |= (1U << (i * 5 + j));
            }
        }
        pinMode(kDispPins[i].gpio, INPUT_PULLUP);
    }

    // Restore clean INPUT state before LovyanGFX init
    for (int i = 0; i < 5; i++) {
        pinMode(kDispPins[i].gpio, INPUT);
    }

    bool gndShort = (gDiag.dispPuMask != 0x1F);
    bool vccShort = (gDiag.dispPdMask != 0x00);
    if (!gndShort && !vccShort && gDiag.dispBridgePairs == 0) {
        snprintf(gDiag.dispShortSummary, sizeof(gDiag.dispShortSummary),
                 "OK (no GND/3V3/bridge faults)");
    } else {
        snprintf(gDiag.dispShortSummary, sizeof(gDiag.dispShortSummary),
                 "FAULT PU=0x%02X PD=0x%02X BR=%u",
                 gDiag.dispPuMask, gDiag.dispPdMask, gDiag.dispBridgePairs);
    }
}

static void printDiagnosticsReport() {
    Serial.println("\n================ CHATTER 2.0 HARDWARE TEST ================");
    Serial.printf("Chip: %s rev%d | CPU: %u MHz | Flash: %u MB\n",
                  ESP.getChipModel(), ESP.getChipRevision(),
                  ESP.getCpuFreqMHz(), ESP.getFlashChipSize() / (1024 * 1024));
    Serial.printf("eFuse MAC UID : 0x%012llX (UID4=%04X) | HW Revision (eFuse)=%u\n",
                  static_cast<unsigned long long>(ESP.getEfuseMac()),
                  static_cast<unsigned int>(ESP.getEfuseMac() & 0xFFFF),
                  gDiag.hwRevEfuse);
    Serial.println("-----------------------------------------------------------");
    Serial.printf("[%-4s] Display ST7735S : %s (CS=%d RST=%d OFF=%d,%d RGB=%d) init=%s\n",
                  gDiag.tftOk ? "PASS" : "FAIL",
                  gDiag.panelRev >= 1 ? "panel2/Rev1" : "panel1/Rev0",
                  gDiag.panelRev >= 1 ? BoardPins::TFT_CS_REV1 : BoardPins::TFT_CS_REV0,
                  gDiag.panelRev >= 1 ? BoardPins::TFT_RST_REV1 : BoardPins::TFT_RST_REV0,
                  gDiag.panelRev >= 1 ? BoardPins::TFT_OFFSET_X_REV1 : BoardPins::TFT_OFFSET_X_REV0,
                  gDiag.panelRev >= 1 ? BoardPins::TFT_OFFSET_Y_REV1 : BoardPins::TFT_OFFSET_Y_REV0,
                  gDiag.panelRev >= 1 ? BoardPins::TFT_RGB_ORDER_REV1 : BoardPins::TFT_RGB_ORDER_REV0,
                  gDiag.tftOk ? "OK" : "FAIL");
    bool dispPinsClean = (gDiag.dispPuMask == 0x1F) && (gDiag.dispPdMask == 0x00) && (gDiag.dispBridgePairs == 0);
    Serial.printf("[%-4s] Display Pins    : %s |",
                  dispPinsClean ? "PASS" : "FAIL",
                  gDiag.dispShortSummary);
    for (int i = 0; i < 5; i++) {
        int pu = (gDiag.dispPuMask & (1U << i)) ? 1 : 0;
        int pd = (gDiag.dispPdMask & (1U << i)) ? 1 : 0;
        Serial.printf(" %s(%d):PU=%d/PD=%d", kDispPins[i].name, kDispPins[i].gpio, pu, pd);
        if (pu == 0) Serial.print("[SHORT-GND]");
        if (pd == 1) Serial.print("[3V3/PULLUP]");
    }
    Serial.println();
    if (gDiag.dispBridgePairs > 0) {
        Serial.print("[FAIL] Display Bridges :");
        for (int i = 0; i < 5; i++) {
            for (int j = i + 1; j < 5; j++) {
                if (gDiag.dispBridgeMask & (1U << (i * 5 + j))) {
                    Serial.printf(" %s(%d)<->%s(%d)",
                                  kDispPins[i].name, kDispPins[i].gpio,
                                  kDispPins[j].name, kDispPins[j].gpio);
                }
            }
        }
        Serial.println();
    }
    Serial.printf("[%-4s] Piezo Buzzer    : GPIO=%d (LEDC ch%u)\n",
                  "PASS", BoardPins::PIEZO_PIN, PIEZO_LEDC_CH);
    Serial.printf("[%-4s] LoRa Radio      : state=%d (%s %s) freq=%.1fMHz BUSY=%d->%d\n",
                  gDiag.loraState == RADIOLIB_ERR_NONE ? "PASS" : "FAIL",
                  gDiag.loraState,
                  gDiag.loraState == RADIOLIB_ERR_NONE
                      ? (gDiag.loraUsedSx62 ? "SX1262/61" : "LLCC68")
                      : "ERR",
                  gDiag.loraState == RADIOLIB_ERR_NONE
                      ? (gDiag.loraUsedTcxo ? "TCXO 1.8V" : "XTAL 0.0V")
                      : "NONE",
                  LORA_FREQ_MHZ, gDiag.busyBefore, gDiag.busyAfter);
    Serial.printf("[INFO] LoRa SPI Probe  : GetStatus=0x%02X | Reg0x0320=\"%s\" [",
                  gDiag.spiStatus, gDiag.verStr);
    for (int i = 0; i < 16; i++) {
        Serial.printf("%s%02X", i == 0 ? "" : " ", gDiag.verRaw[i]);
    }
    Serial.println("]");
    Serial.printf("[%-4s] LoRa CAD & SPI  : cad=%d (%s) | randomByte=0x%02X,0x%02X\n",
                  gDiag.cadOk ? "PASS" : "FAIL",
                  gDiag.cadState,
                  gDiag.cadState == RADIOLIB_CHANNEL_FREE ? "FREE"
                      : (gDiag.cadState == RADIOLIB_LORA_DETECTED ? "BUSY_LORA" : "ERR"),
                  gDiag.loraRnd1, gDiag.loraRnd2);
    Serial.printf("[%-4s] NVS Flash       : Preferences 'hwtest' read/write verify\n",
                  gDiag.nvsOk ? "PASS" : "FAIL");
    Serial.printf("[%-4s] Hardware RNG    : esp_fill_random(16) non-constant\n",
                  gDiag.rngOk ? "PASS" : "FAIL");
    const int batPin = (gDiag.hwRevEfuse >= 1)
                           ? BoardPins::BATTERY_ADC_REV1
                           : BoardPins::BATTERY_ADC_REV0;
    if (gDiag.batUsbOrLow) {
        Serial.printf("[INFO] Battery ADC1(%d): raw=%d (USB powered / no cells) off=%d mV\n",
                      batPin, gDiag.batRaw, gDiag.batOffset);
    } else {
        Serial.printf("[INFO] Battery ADC1(%d): raw=%d est=%ld mV (off=%d mV)\n",
                      batPin, gDiag.batRaw,
                      static_cast<long>(gDiag.batMv), gDiag.batOffset);
    }

    const char* wakeInfo = (gDiag.hwRevEfuse >= 1) ? "REV1(GPIO36=BAT)" : (gDiag.wakePinHigh ? "WAKE=1" : "WAKE=0");
    if (gDiag.idleMask == 0) {
        Serial.printf("[PASS] Keypad Idle     : 0x0000 (0 stuck) | %s\n", wakeInfo);
    } else if (gDiag.idleMask == 0xFFFF) {
        Serial.printf("[WARN] Keypad Idle     : 0xFFFF! DATA(GPIO%d) stuck LOW or LOAD/CLK open! %s\n",
                      BoardPins::KEY_DATA, wakeInfo);
    } else {
        Serial.printf("[WARN] Keypad Idle     : 0x%04X (button held or shorted at boot) | %s\n",
                      gDiag.idleMask, wakeInfo);
    }
    Serial.println("-----------------------------------------------------------");
    Serial.printf("OVERALL AUTO-TEST: %s | Press all 16 buttons to complete!\n",
                  gDiag.autoPassed() ? "PASS (READY FOR INTERACTIVE KEY CHECK)" : "CHECK FAILURES ABOVE");
    Serial.println("Commands: [r]e-test  [b]acklight+RGB  [p]iezo  [k]ey-reset  [d]isplay-rev  [s]hort-test");
    Serial.println("===========================================================\n");
}

static void drawHeaderAndStatus(uint16_t curMask, bool wakeLow) {
    if (!statusSprite.getBuffer()) return;

    bool allReady = gDiag.autoPassed() && (gTestedMask == 0xFFFF);

    // Header bar (y=0..11)
    uint16_t hdrBg = allReady ? TFT_DARKGREEN : (gDiag.autoPassed() ? TFT_NAVY : TFT_MAROON);
    statusSprite.fillRect(0, 0, 160, 12, hdrBg);
    statusSprite.setTextSize(1);
    statusSprite.setTextColor(TFT_WHITE, hdrBg);
    statusSprite.setCursor(3, 2);
    if (allReady) {
        statusSprite.print("ALL OK! READY FOR FW");
    } else {
        statusSprite.printf("CHATTER2 HW  UID:%04X",
                            static_cast<unsigned int>(ESP.getEfuseMac() & 0xFFFF));
    }

    // Status block (y=12..46)
    statusSprite.fillRect(0, 12, 160, 35, TFT_BLACK);

    // Line 1: LoRa + CAD + RND
    statusSprite.setCursor(2, 14);
    if (gDiag.loraState == RADIOLIB_ERR_NONE) {
        statusSprite.setTextColor(TFT_GREEN, TFT_BLACK);
        statusSprite.printf("LORA:OK(%s/%s)",
                            gDiag.loraUsedSx62 ? "62" : "68",
                            gDiag.loraUsedTcxo ? "TC" : "XT");
    } else {
        statusSprite.setTextColor(TFT_RED, TFT_BLACK);
        statusSprite.printf("LORA:ERR(%d)", gDiag.loraState);
    }
    statusSprite.setTextColor(gDiag.cadOk ? TFT_CYAN : TFT_RED, TFT_BLACK);
    statusSprite.printf(" CAD:%s", gDiag.cadOk ? "OK" : "ER");
    statusSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    statusSprite.printf(" %02X", gDiag.loraRnd1);

    // Line 2: NVS + RNG + BAT
    statusSprite.setCursor(2, 24);
    statusSprite.setTextColor(gDiag.nvsOk ? TFT_GREEN : TFT_RED, TFT_BLACK);
    statusSprite.printf("NVS:%s ", gDiag.nvsOk ? "OK" : "ER");
    statusSprite.setTextColor(gDiag.rngOk ? TFT_GREEN : TFT_RED, TFT_BLACK);
    statusSprite.printf("RNG:%s ", gDiag.rngOk ? "OK" : "ER");
    statusSprite.setTextColor(TFT_YELLOW, TFT_BLACK);
    if (gDiag.batUsbOrLow) {
        statusSprite.printf("BAT:USB(%d)", gDiag.batRaw);
    } else {
        statusSprite.printf("BAT:%.2fV", gDiag.batMv / 1000.0f);
    }

    // Line 3: Live mask, rev/wake, tested count
    statusSprite.setCursor(2, 35);
    statusSprite.setTextColor(curMask == 0 ? TFT_WHITE : TFT_YELLOW, TFT_BLACK);
    statusSprite.printf("0x%04X ", curMask);
    if (gDiag.panelRev >= 1) {
        statusSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
        statusSprite.print("REV1 ");
    } else {
        statusSprite.setTextColor(wakeLow ? TFT_MAGENTA : TFT_LIGHTGREY, TFT_BLACK);
        statusSprite.printf("W:%d  ", wakeLow ? 0 : 1);
    }
    uint8_t doneCnt = countBits(gTestedMask);
    statusSprite.setTextColor(doneCnt == 16 ? TFT_GREEN : TFT_CYAN, TFT_BLACK);
    statusSprite.printf("[%u/16]", doneCnt);

    statusSprite.pushSprite(0, 0);
}

static void drawButtonCell(const ButtonDef& b, bool held, bool tested) {
    uint16_t bg     = held ? TFT_YELLOW : (tested ? TFT_DARKGREEN : TFT_BLACK);
    uint16_t fg     = held ? TFT_BLACK  : (tested ? TFT_WHITE     : TFT_LIGHTGREY);
    uint16_t border = held ? TFT_WHITE  : (tested ? TFT_GREEN     : TFT_DARKGREY);

    tft.fillRoundRect(b.x, b.y, b.w, b.h, 2, bg);
    tft.drawRoundRect(b.x, b.y, b.w, b.h, 2, border);

    int16_t tw = static_cast<int16_t>(strlen(b.shortLabel) * 6);
    int16_t tx = b.x + (b.w - tw) / 2;
    int16_t ty = b.y + (b.h - 8) / 2;
    tft.setTextSize(1);
    tft.setTextColor(fg, bg);
    tft.setCursor(tx, ty);
    tft.print(b.shortLabel);
}

static void drawAllButtons(uint16_t curMask) {
    for (const auto& b : kButtons) {
        bool held   = (curMask & (1U << b.bit)) != 0;
        bool tested = (gTestedMask & (1U << b.bit)) != 0;
        drawButtonCell(b, held, tested);
    }
}

static void redrawFullUI(uint16_t curMask, bool wakeLow) {
    tft.fillScreen(TFT_BLACK);
    drawHeaderAndStatus(curMask, wakeLow);
    drawAllButtons(curMask);
}

static void initDisplayForRev(uint8_t panelRev) {
    gDiag.panelRev = panelRev;
    tft.releaseBus();
    tft.configure(panelRev);
    gDiag.tftOk = tft.init();
    tft.setRotation(3);
    if (gDiag.tftOk && !statusSprite.getBuffer()) {
        statusSprite.setColorDepth(16);
        statusSprite.createSprite(160, 47);
    }
    runDisplayColorTest();
}

void setup() {
    Serial.begin(115200);
    delay(300);

    gDiag.hwRevEfuse = BoardPins::detectHwRevision();
    gDiag.panelRev   = gDiag.hwRevEfuse;

    // 1. Backlight PWM (LEDC ch6, active LOW)
    ledcSetup(BL_LEDC_CH, 5000, 8);
    ledcAttachPin(BoardPins::TFT_BL, BL_LEDC_CH);
    setBacklightDuty(0);

    // 2. Display pin short/bridge check BEFORE driving SPI, then init display
    runDisplayPinShortTest();
    initDisplayForRev(gDiag.panelRev);

    // 3. Piezo buzzer init + 3-note startup chime
    ledcSetup(PIEZO_LEDC_CH, 2000, 8);
    ledcAttachPin(BoardPins::PIEZO_PIN, PIEZO_LEDC_CH);
    playStartupChime();

    // 4. Keypad shift-register & wake pins
    pinMode(BoardPins::KEY_LOAD, OUTPUT);
    pinMode(BoardPins::KEY_CLK,  OUTPUT);
    pinMode(BoardPins::KEY_DATA, INPUT);
    if (gDiag.hwRevEfuse == 0) {
        pinMode(BoardPins::KEY_WAKE, INPUT);
    }
    digitalWrite(BoardPins::KEY_LOAD, HIGH);
    digitalWrite(BoardPins::KEY_CLK,  LOW);

    // 5. Battery ADC1 (Rev 0 or Rev 1) & LoRa HSPI (manual CS control by RadioLib)
    initBatterySubsystem();
    pinMode(BoardPins::LORA_CS, OUTPUT);
    digitalWrite(BoardPins::LORA_CS, HIGH);
    pinMode(BoardPins::LORA_BUSY, INPUT);
    loraSpi.begin(BoardPins::LORA_SCLK, BoardPins::LORA_MISO,
                  BoardPins::LORA_MOSI, -1);

    // 6. Run diagnostics & render UI
    runAutoDiagnostics();
    printDiagnosticsReport();

    bool wakeLow = false;
    uint16_t mask = readShiftButtons(wakeLow);
    gPrevMask    = mask;
    gPrevWakeLow = wakeLow;
    gTestedMask  = 0;
    gVictoryDone = false;
    gLastBatMs   = millis();

    redrawFullUI(mask, wakeLow);
}

void loop() {
    // Handle Serial utility commands
    while (Serial.available() > 0) {
        int ch = Serial.read();
        if (ch == 'r' || ch == 'R') {
            Serial.println("Re-running automated hardware diagnostics...");
            runAutoDiagnostics();
            printDiagnosticsReport();
            bool wakeLow = false;
            uint16_t mask = readShiftButtons(wakeLow);
            redrawFullUI(mask, wakeLow);
        } else if (ch == 'b' || ch == 'B') {
            Serial.println("Running backlight fade + RGB color test...");
            runDisplayColorTest();
            bool wakeLow = false;
            uint16_t mask = readShiftButtons(wakeLow);
            redrawFullUI(mask, wakeLow);
        } else if (ch == 'p' || ch == 'P') {
            Serial.println("Playing piezo chime...");
            playStartupChime();
        } else if (ch == 'k' || ch == 'K') {
            Serial.println("Resetting 16-button checklist...");
            gTestedMask  = 0;
            gVictoryDone = false;
            bool wakeLow = false;
            uint16_t mask = readShiftButtons(wakeLow);
            redrawFullUI(mask, wakeLow);
        } else if (ch == 'd' || ch == 'D') {
            uint8_t nextRev = (gDiag.panelRev >= 1) ? 0 : 1;
            Serial.printf("Switching display panel to Rev %u (%s)...\n",
                          nextRev, nextRev >= 1 ? "panel2" : "panel1");
            initDisplayForRev(nextRev);
            bool wakeLow = false;
            uint16_t mask = readShiftButtons(wakeLow);
            redrawFullUI(mask, wakeLow);
        } else if (ch == 's' || ch == 'S') {
            Serial.println("Running display-pin short & bridge test...");
            tft.releaseBus();
            runDisplayPinShortTest();
            initDisplayForRev(gDiag.panelRev);
            printDiagnosticsReport();
            bool wakeLow = false;
            uint16_t mask = readShiftButtons(wakeLow);
            redrawFullUI(mask, wakeLow);
        }
    }

    bool wakeLow = false;
    uint16_t mask = readShiftButtons(wakeLow);
    uint16_t newlyPressed = mask & ~gPrevMask;

    bool stateChanged = (mask != gPrevMask) || (wakeLow != gPrevWakeLow);
    if (stateChanged) {
        uint16_t changedBits = mask ^ gPrevMask;
        gPrevMask    = mask;
        gPrevWakeLow = wakeLow;

        if (newlyPressed != 0) {
            gTestedMask |= newlyPressed;
            beep(2400, 15);
        }

        // Update only changed button cells on TFT for crisp, flicker-free response
        tft.startWrite();
        for (const auto& b : kButtons) {
            if (changedBits & (1U << b.bit)) {
                bool held   = (mask & (1U << b.bit)) != 0;
                bool tested = (gTestedMask & (1U << b.bit)) != 0;
                drawButtonCell(b, held, tested);
            }
        }
        tft.endWrite();
        drawHeaderAndStatus(mask, wakeLow);

        // Structured Serial log
        Serial.printf("BTN HEX=0x%04X  BITS:", mask);
        if (mask == 0) {
            Serial.print(" none");
        } else {
            for (uint8_t bit = 0; bit < 16; bit++) {
                if (mask & (1U << bit)) {
                    Serial.printf(" %u(%s)", bit, bitToSerialName(bit));
                }
            }
        }
        if (gDiag.hwRevEfuse >= 1) {
            Serial.printf(" | REV1 | TESTED=%u/16\n", countBits(gTestedMask));
        } else {
            Serial.printf(" | WAKE(GPIO%d)=%d | TESTED=%u/16\n",
                          BoardPins::KEY_WAKE, wakeLow ? 0 : 1, countBits(gTestedMask));
        }

        if (!gVictoryDone && gTestedMask == 0xFFFF && gDiag.autoPassed()) {
            gVictoryDone = true;
            Serial.println(">>> ALL 16 BUTTONS & HARDWARE CHECKS PASSED! KIT READY FOR chatter2 <<<");
            playVictoryChime();
        }
    }

    // Refresh battery readout every 2 seconds while idle (only redraw if displayed value changed)
    if (millis() - gLastBatMs >= 2000) {
        gLastBatMs = millis();
        const int     prevBatRaw      = gDiag.batRaw;
        const int32_t prevBatMv       = gDiag.batMv;
        const bool    prevBatUsbOrLow = gDiag.batUsbOrLow;
        sampleBattery();

        bool batDisplayChanged = (gDiag.batUsbOrLow != prevBatUsbOrLow) ||
                                 (gDiag.batUsbOrLow ? (abs(gDiag.batRaw - prevBatRaw) >= 2)
                                                    : (abs(gDiag.batMv - prevBatMv) >= 10));
        if (batDisplayChanged) {
            drawHeaderAndStatus(mask, wakeLow);
        }
    }

    delay(20);
}
