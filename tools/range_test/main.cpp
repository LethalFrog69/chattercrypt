/**
 * Chatter 2.0 868 MHz LoRa Range, RSSI/SNR & Encrypted Ping-Pong Field Tester
 * Build & flash: pio run -e range_test -t upload && pio device monitor
 *
 * Flash onto two Chatter 2.0 devices:
 *   - Device A (TX Ping Initiator): hold ANY key during boot OR send 't' over Serial
 *   - Device B (RX Pong Responder): default on boot OR send 'r' over Serial
 *
 * Features:
 *   - Auto-detects HWRevision 0 (panel1) vs HWRevision 1 (panel2, 2025 v2.0)
 *   - Auto-probes LLCC68 / SX1262 on HSPI (XTAL 0.0V / TCXO 1.8V) + CAD LBT
 *   - Encrypts & authenticates every Ping/Pong with ChaCha20-Poly1305 (bench test key)
 *   - Flicker-free double-buffered 160x128 TFT display (RSSI, SNR, RTT, Loss %, SF)
 *   - Prints CSV telemetry over Serial for plotting range in metres
 *   - Serial commands: 't' TX mode, 'r' RX mode, '7'..'1' (SF7..SF11), '+'/'-' TX power
 */
#include <Arduino.h>
#include <SPI.h>
#include <LovyanGFX.hpp>
#include <RadioLib.h>
#include <ChaChaPoly.h>
#include <esp_system.h>
#include "BoardPins.h"

class RangeLGFX : public lgfx::LGFX_Device {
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

// Fixed bench-only key for verifying ChaCha20-Poly1305 integrity during range tests
static constexpr uint8_t kBenchKey[32] = {
    0x43, 0x68, 0x61, 0x74, 0x74, 0x65, 0x72, 0x32,
    0x52, 0x61, 0x6E, 0x67, 0x65, 0x54, 0x65, 0x73,
    0x74, 0x4B, 0x65, 0x79, 0x38, 0x36, 0x38, 0x4D,
    0x48, 0x7A, 0x4C, 0x4C, 0x43, 0x43, 0x36, 0x38
};

struct __attribute__((packed)) PingPayload {
    uint8_t  kind;     // 0x50 = PING, 0x51 = PONG
    uint32_t seq;
    int16_t  peerRssi; // Last RSSI seen by peer (dBm * 10)
    int16_t  peerSnr;  // Last SNR seen by peer (dB * 10)
}; // 9 bytes

struct __attribute__((packed)) SealedFrame {
    uint8_t nonce[12];
    uint8_t cipher[sizeof(PingPayload)];
    uint8_t tag[16];
}; // 37 bytes on air

static RangeLGFX   tft;
static LGFX_Sprite screenSprite(&tft);
static SPIClass    loraSpi(HSPI);
static Module      loraMod(
    BoardPins::LORA_CS,
    BoardPins::LORA_DIO1,
    (BoardPins::LORA_RST < 0) ? RADIOLIB_NC : static_cast<uint32_t>(BoardPins::LORA_RST),
    BoardPins::LORA_BUSY,
    loraSpi
);
static LLCC68      radioLlcc(&loraMod);
static SX1262      radioSx(&loraMod);
static SX1262*     activeRadio = nullptr;

static volatile bool gRxFlag  = false;
static uint8_t  gHwRev        = 0;
static bool     gUseSx62      = false;
static float    gTcxoVolts    = 0.0f;
static int      gRadioState   = -999;
static bool     gIsTxMode     = false;
static uint8_t  gSf           = 9;     // LLCC68 supports SF5..SF11
static int8_t   gTxPowerDbm   = 14;    // UK/EU 868 MHz 25 mW ERP limit
static uint32_t gSeq          = 0;
static uint32_t gTxCount      = 0;
static uint32_t gRxCount      = 0;
static float    gLastRssi     = 0.0f;
static float    gLastSnr      = 0.0f;
static float    gPeerRssi     = 0.0f;
static float    gPeerSnr      = 0.0f;
static uint32_t gLastRttMs    = 0;

static void IRAM_ATTR onDio1() { gRxFlag = true; }

static uint16_t readBootButtons() {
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
    return mask;
}

static void applyRadioConfig() {
    if (activeRadio != nullptr) {
        activeRadio->clearDio1Action();
        gRadioState = activeRadio->begin(
            LORA_FREQ_MHZ, 125.0f, gSf, 7,
            RADIOLIB_SX126X_SYNC_WORD_PRIVATE, gTxPowerDbm, 8, gTcxoVolts, false
        );
    } else {
        gUseSx62   = false;
        gTcxoVolts = 0.0f;
        gRadioState = radioLlcc.begin(
            LORA_FREQ_MHZ, 125.0f, gSf, 7,
            RADIOLIB_SX126X_SYNC_WORD_PRIVATE, gTxPowerDbm, 8, 0.0f, false
        );
        if (gRadioState == RADIOLIB_ERR_NONE) {
            activeRadio = &radioLlcc;
        } else if (gRadioState == RADIOLIB_ERR_CHIP_NOT_FOUND) {
            gUseSx62    = true;
            gRadioState = radioSx.begin(
                LORA_FREQ_MHZ, 125.0f, gSf, 7,
                RADIOLIB_SX126X_SYNC_WORD_PRIVATE, gTxPowerDbm, 8, 0.0f, false
            );
            if (gRadioState == RADIOLIB_ERR_NONE) {
                activeRadio = &radioSx;
            } else if (gRadioState != RADIOLIB_ERR_CHIP_NOT_FOUND) {
                gTcxoVolts  = 1.8f;
                gRadioState = radioSx.begin(
                    LORA_FREQ_MHZ, 125.0f, gSf, 7,
                    RADIOLIB_SX126X_SYNC_WORD_PRIVATE, gTxPowerDbm, 8, 1.8f, false
                );
                if (gRadioState == RADIOLIB_ERR_NONE) activeRadio = &radioSx;
            }
        } else {
            gTcxoVolts  = 1.8f;
            gRadioState = radioLlcc.begin(
                LORA_FREQ_MHZ, 125.0f, gSf, 7,
                RADIOLIB_SX126X_SYNC_WORD_PRIVATE, gTxPowerDbm, 8, 1.8f, false
            );
            if (gRadioState == RADIOLIB_ERR_NONE) activeRadio = &radioLlcc;
        }
    }

    if (activeRadio != nullptr && gRadioState == RADIOLIB_ERR_NONE) {
        activeRadio->setCurrentLimit(140.0f);
        activeRadio->forceLDRO(true);
        activeRadio->setRxBoostedGainMode(true);
        activeRadio->setDio1Action(onDio1);
        activeRadio->startReceive();
    }
}

static bool sendSealed(const PingPayload& plain) {
    if (activeRadio == nullptr) return false;

    SealedFrame frame{};
    esp_fill_random(frame.nonce, sizeof(frame.nonce));

    ChaChaPoly aead;
    aead.setKey(kBenchKey, sizeof(kBenchKey));
    aead.setIV(frame.nonce, sizeof(frame.nonce));
    aead.encrypt(frame.cipher, reinterpret_cast<const uint8_t*>(&plain), sizeof(plain));
    aead.computeTag(frame.tag, sizeof(frame.tag));
    aead.clear();

    activeRadio->clearDio1Action();
    activeRadio->standby();

    // Quick CAD Listen-Before-Talk
    for (int i = 0; i < 4; i++) {
        if (activeRadio->scanChannel() == RADIOLIB_CHANNEL_FREE) break;
        delay(50 + (esp_random() % 120));
    }

    int st = activeRadio->transmit(reinterpret_cast<uint8_t*>(&frame), sizeof(frame));
    activeRadio->setDio1Action(onDio1);
    activeRadio->startReceive();
    return (st == RADIOLIB_ERR_NONE);
}

static bool openSealed(const uint8_t* buf, size_t len, PingPayload& outPlain) {
    if (len != sizeof(SealedFrame)) return false;
    SealedFrame frame{};
    memcpy(&frame, buf, sizeof(frame));

    ChaChaPoly aead;
    aead.setKey(kBenchKey, sizeof(kBenchKey));
    aead.setIV(frame.nonce, sizeof(frame.nonce));
    aead.decrypt(reinterpret_cast<uint8_t*>(&outPlain), frame.cipher, sizeof(outPlain));
    bool ok = aead.checkTag(frame.tag, sizeof(frame.tag));
    aead.clear();
    return ok;
}

static void drawScreen() {
    if (!screenSprite.getBuffer()) return;

    screenSprite.fillScreen(TFT_BLACK);
    screenSprite.setTextSize(1);
    screenSprite.setTextColor(gIsTxMode ? TFT_CYAN : TFT_GREEN, TFT_BLACK);
    screenSprite.setCursor(4, 4);
    screenSprite.printf("RANGE %s SF%u %ddBm", gIsTxMode ? "TX-PING" : "RX-PONG", gSf, gTxPowerDbm);

    screenSprite.setTextColor(activeRadio ? TFT_WHITE : TFT_RED, TFT_BLACK);
    screenSprite.setCursor(4, 20);
    if (activeRadio) {
        screenSprite.printf("%.1fMHz %s/%s R%u",
                            LORA_FREQ_MHZ,
                            gUseSx62 ? "62" : "68",
                            gTcxoVolts > 0.0f ? "TC" : "XT",
                            gHwRev);
    } else {
        screenSprite.printf("RADIO ERR: %d", gRadioState);
    }

    screenSprite.setTextColor(TFT_WHITE, TFT_BLACK);
    screenSprite.setCursor(4, 36);
    screenSprite.printf("Local RSSI: %.1f dBm", gLastRssi);
    screenSprite.setCursor(4, 50);
    screenSprite.printf("Local SNR : %.1f dB", gLastSnr);

    screenSprite.setTextColor(TFT_YELLOW, TFT_BLACK);
    screenSprite.setCursor(4, 68);
    screenSprite.printf("Peer  RSSI: %.1f dBm", gPeerRssi);
    screenSprite.setCursor(4, 82);
    screenSprite.printf("Peer  SNR : %.1f dB", gPeerSnr);

    float loss = (gTxCount > 0) ? (100.0f * (gTxCount - gRxCount) / gTxCount) : 0.0f;
    screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    screenSprite.setCursor(4, 100);
    if (gIsTxMode) {
        screenSprite.printf("OK:%lu/%lu Loss:%.0f%%", (unsigned long)gRxCount,
                            (unsigned long)gTxCount, loss);
        screenSprite.setCursor(4, 114);
        screenSprite.printf("RTT: %lu ms", (unsigned long)gLastRttMs);
    } else {
        screenSprite.printf("Pongs sent: %lu", (unsigned long)gRxCount);
    }

    screenSprite.pushSprite(0, 0);
}

void setup() {
    Serial.begin(115200);
    delay(200);

    gHwRev = BoardPins::detectHwRevision();

    // Backlight off until display is initialized
    pinMode(BoardPins::TFT_BL, OUTPUT);
    digitalWrite(BoardPins::TFT_BL, BoardPins::TFT_BL_ACTIVE_LOW ? HIGH : LOW);

    // 74HC165 keypad pins (hold ANY physical key during boot for TX Ping mode)
    pinMode(BoardPins::KEY_LOAD, OUTPUT);
    pinMode(BoardPins::KEY_CLK,  OUTPUT);
    pinMode(BoardPins::KEY_DATA, INPUT);
    digitalWrite(BoardPins::KEY_LOAD, HIGH);
    digitalWrite(BoardPins::KEY_CLK,  LOW);
    gIsTxMode = (readBootButtons() != 0);

    tft.configure(gHwRev);
    tft.init();
    tft.setRotation(3);
    tft.fillScreen(TFT_BLACK);
    screenSprite.setColorDepth(16);
    screenSprite.createSprite(160, 128);
    digitalWrite(BoardPins::TFT_BL, BoardPins::TFT_BL_ACTIVE_LOW ? LOW : HIGH);

    // LoRa HSPI setup
    pinMode(BoardPins::LORA_CS, OUTPUT);
    digitalWrite(BoardPins::LORA_CS, HIGH);
    pinMode(BoardPins::LORA_BUSY, INPUT);
    loraSpi.begin(BoardPins::LORA_SCLK, BoardPins::LORA_MISO,
                  BoardPins::LORA_MOSI, -1);

    applyRadioConfig();
    Serial.printf("Chatter2 Range Test | HWRev=%u | Radio=%s (%s) state=%d\n",
                  gHwRev,
                  activeRadio ? (gUseSx62 ? "SX1262/61" : "LLCC68") : "NONE",
                  gTcxoVolts > 0.0f ? "TCXO 1.8V" : "XTAL 0.0V",
                  gRadioState);
    Serial.println("mode,seq,sf,tx_dbm,local_rssi,local_snr,peer_rssi,peer_snr,rtt_ms");
    drawScreen();
}

void loop() {
    // Handle live Serial tuning commands
    while (Serial.available()) {
        char c = Serial.read();
        if (c == 't') { gIsTxMode = true;  gTxCount = gRxCount = 0; drawScreen(); }
        if (c == 'r') { gIsTxMode = false; gTxCount = gRxCount = 0; drawScreen(); }
        if (c >= '7' && c <= '9') { gSf = c - '0'; applyRadioConfig(); drawScreen(); }
        if (c == '0') { gSf = 10; applyRadioConfig(); drawScreen(); }
        if (c == '1') { gSf = 11; applyRadioConfig(); drawScreen(); }
        if (c == '+' && gTxPowerDbm < 14) { gTxPowerDbm += 2; applyRadioConfig(); drawScreen(); }
        if (c == '-' && gTxPowerDbm > 2)  { gTxPowerDbm -= 2; applyRadioConfig(); drawScreen(); }
    }

    if (!activeRadio) {
        delay(200);
        return;
    }

    if (gIsTxMode) {
        gSeq++;
        gTxCount++;
        PingPayload ping{0x50, gSeq, 0, 0};
        uint32_t t0 = millis();
        gRxFlag = false;
        sendSealed(ping);

        // Wait up to 2.5 s for authenticated PONG
        bool gotPong = false;
        while (millis() - t0 < 2500) {
            if (gRxFlag) {
                gRxFlag = false;
                uint8_t buf[64];
                size_t len = activeRadio->getPacketLength();
                if (len == sizeof(SealedFrame) && activeRadio->readData(buf, len) == RADIOLIB_ERR_NONE) {
                    PingPayload pong{};
                    if (openSealed(buf, len, pong) && pong.kind == 0x51 && pong.seq == gSeq) {
                        gLastRttMs = millis() - t0;
                        gLastRssi  = activeRadio->getRSSI();
                        gLastSnr   = activeRadio->getSNR();
                        gPeerRssi  = pong.peerRssi / 10.0f;
                        gPeerSnr   = pong.peerSnr  / 10.0f;
                        gRxCount++;
                        gotPong = true;
                        break;
                    }
                }
                activeRadio->startReceive();
            }
            delay(5);
        }

        Serial.printf("TX,%lu,%u,%d,%.1f,%.1f,%.1f,%.1f,%lu\n",
                      (unsigned long)gSeq, gSf, gTxPowerDbm,
                      gotPong ? gLastRssi : -999.0f,
                      gotPong ? gLastSnr  : -99.0f,
                      gotPong ? gPeerRssi : -999.0f,
                      gotPong ? gPeerSnr  : -99.0f,
                      (unsigned long)(gotPong ? gLastRttMs : 0));
        drawScreen();
        delay(1000);
    } else {
        if (gRxFlag) {
            gRxFlag = false;
            uint8_t buf[64];
            size_t len = activeRadio->getPacketLength();
            if (len == sizeof(SealedFrame) && activeRadio->readData(buf, len) == RADIOLIB_ERR_NONE) {
                PingPayload ping{};
                if (openSealed(buf, len, ping) && ping.kind == 0x50) {
                    gLastRssi = activeRadio->getRSSI();
                    gLastSnr  = activeRadio->getSNR();
                    gRxCount++;

                    PingPayload pong{};
                    pong.kind     = 0x51;
                    pong.seq      = ping.seq;
                    pong.peerRssi = static_cast<int16_t>(gLastRssi * 10.0f);
                    pong.peerSnr  = static_cast<int16_t>(gLastSnr  * 10.0f);
                    delay(40);
                    sendSealed(pong);

                    Serial.printf("RX,%lu,%u,%d,%.1f,%.1f,0,0,0\n",
                                  (unsigned long)ping.seq, gSf, gTxPowerDbm,
                                  gLastRssi, gLastSnr);
                    drawScreen();
                }
            }
            activeRadio->startReceive();
        }
        delay(5);
    }
}
