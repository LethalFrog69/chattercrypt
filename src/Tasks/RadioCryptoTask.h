#pragma once

#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <ChaChaPoly.h>
#include <mbedtls/platform_util.h>
#include <unordered_map>
#include <string>
#include "AppEvents.h"
#include "AppSettings.h"
#include "BoardPins.h"
#include "../Security/ChatterCrypto.h"
#include "../Security/PeerKeyStore.h"
#include "../Security/PairingManager.h"
#include "../Security/DiscoveryBeacon.h"
#include "../Security/ReliableTransport.h"
#include "../Storage/EncryptedChatStore.h"

static constexpr uint8_t  PKT_ENCRYPTED_CHAT      = 0xB1;
static constexpr uint32_t COUNTER_STRIDE          = 32;
static constexpr uint32_t DEFAULT_PAIR_WINDOW_MS  = 60000; // 60 s user-enabled discovery/pair window
static constexpr uint32_t SIG_VERIFY_MIN_INTERVAL = 1000;  // Max 1 Ed25519 verify/sec against DoS

static constexpr uint8_t  LBT_MAX_RETRIES         = 5;
static constexpr uint32_t LBT_BACKOFF_MIN_MS      = 60;
static constexpr uint32_t LBT_BACKOFF_MAX_MS      = 320;

static SPIClass gLoraSpi(HSPI);
static Module   gLoraMod(
    BoardPins::LORA_CS,
    BoardPins::LORA_DIO1,
    (BoardPins::LORA_RST < 0) ? RADIOLIB_NC : static_cast<uint32_t>(BoardPins::LORA_RST),
    BoardPins::LORA_BUSY,
    gLoraSpi
);
static LLCC68            gRadioLlcc(&gLoraMod);
static SX1262            gRadioSx(&gLoraMod);
static SX1262*           gRadio = nullptr;
static PeerKeyStore      gKeyStore;
static PairingManager    gPairing;
static ReliableTransport gTransport;
static uint8_t           gMyIdPriv[32]{};
static uint8_t           gMyIdPub[32]{};

// RAM cache of active peers so we only write to NVS at epoch/stride boundaries
static std::unordered_map<uint64_t, PeerRecord>  gPeerCache;
static std::unordered_map<uint64_t, std::string> gDiscoveredNames;
static uint32_t gDiscoveryWindowUntilMs = 0;
static uint32_t gLastBeaconVerifyMs     = 0;
static uint32_t gLastPairVerifyMs       = 0;
static constexpr uint32_t BEACON_INTERVAL_MIN_MS    = 4500;
static constexpr uint32_t BEACON_INTERVAL_JITTER_MS = 1500;
static uint32_t           gNextBeaconMs             = 0;

// Integrated Range Test state (wire-compatible with tools/range_test)
static constexpr uint8_t kRangeBenchKey[32] = {
    0x43, 0x68, 0x61, 0x74, 0x74, 0x65, 0x72, 0x32,
    0x52, 0x61, 0x6E, 0x67, 0x65, 0x54, 0x65, 0x73,
    0x74, 0x4B, 0x65, 0x79, 0x38, 0x36, 0x38, 0x4D,
    0x48, 0x7A, 0x4C, 0x4C, 0x43, 0x43, 0x36, 0x38
};

struct __attribute__((packed)) RangePingPayload {
    uint8_t  kind;     // 0x50 = PING, 0x51 = PONG
    uint32_t seq;
    int16_t  peerRssi; // dBm * 10
    int16_t  peerSnr;  // dB * 10
}; // 9 bytes

struct __attribute__((packed)) RangeSealedFrame {
    uint8_t nonce[12];
    uint8_t cipher[sizeof(RangePingPayload)];
    uint8_t tag[16];
}; // 37 bytes on air

static constexpr uint32_t RANGE_PONG_TIMEOUT_MS = 2500;
static RangeTestMode gRangeMode         = RangeTestMode::OFF;
static uint8_t       gRangeSf           = 9;
static int8_t        gRangeTxPowerDbm   = 14;
static bool          gRangeAwaitingPong = false;
static uint32_t      gRangePingSentMs   = 0;
static uint32_t      gRangeNextPingMs   = 0;
static RangeStats    gRangeStats{};

static bool isDiscoveryWindowOpen() {
    if (gDiscoveryWindowUntilMs == 0) return false;
    return static_cast<int32_t>(gDiscoveryWindowUntilMs - millis()) > 0;
}

static bool getCachedPeer(uint64_t peerUid, PeerRecord& outPeer) {
    auto it = gPeerCache.find(peerUid);
    if (it != gPeerCache.end()) {
        outPeer = it->second;
        return true;
    }
    if (gKeyStore.loadPeer(peerUid, outPeer) && outPeer.verified) {
        gPeerCache[peerUid] = outPeer;
        return true;
    }
    return false;
}

static void IRAM_ATTR onLoraDio1() {
    BaseType_t woken = pdFALSE;
    RadioCmd cmd{};
    cmd.type = RadioCmdType::DIO1_RX_IRQ;
    xQueueSendFromISR(gRadioQueue, &cmd, &woken);
    if (woken) portYIELD_FROM_ISR();
}

// Listen-Before-Talk using LLCC68 hardware Channel Activity Detection (CAD)
static bool transmitRaw(const uint8_t* data, size_t len) {
    if (!gRadio) return false;
    gRadio->clearDio1Action();
    gRadio->standby();

    bool channelClear = false;
    int  lastCad      = RADIOLIB_ERR_UNKNOWN;
    for (uint8_t attempt = 0; attempt < LBT_MAX_RETRIES; attempt++) {
        int cadState = gRadio->scanChannel();
        lastCad = cadState;

        if (cadState == RADIOLIB_CHANNEL_FREE) {
            channelClear = true;
            break;
        }

        if (cadState == RADIOLIB_LORA_DETECTED) {
            uint32_t span = (LBT_BACKOFF_MAX_MS - LBT_BACKOFF_MIN_MS) + (attempt * 40U);
            uint32_t backoffMs = LBT_BACKOFF_MIN_MS + (esp_random() % span);
            gRadio->standby();
            vTaskDelay(pdMS_TO_TICKS(backoffMs));
            continue;
        }

        // Unexpected CAD driver error: do not silently drop outgoing packets
        channelClear = true;
        break;
    }

    if (!channelClear) {
        gRadio->standby();
    }
    int txState = gRadio->transmit(const_cast<uint8_t*>(data), len);

    gRadio->setDio1Action(onLoraDio1);
    int rxSt = gRadio->startReceive();
#if CHATTER_DEBUG_CLI
    Serial.printf("[Radio] TX type=0x%02X len=%u cad=%d tx=%d rx=%d dio1=%d\n",
                  (len > 0) ? data[0] : 0,
                  static_cast<unsigned int>(len),
                  lastCad,
                  txState,
                  rxSt,
                  digitalRead(BoardPins::LORA_DIO1));
#else
    (void)lastCad;
    (void)rxSt;
#endif
    return (txState == RADIOLIB_ERR_NONE);
}

static void sendDiscoveryBeacon() {
    AppSettingsData cfg = AppSettings::get();
    DiscoveryBeacon::BeaconPacket pkt{};
    DiscoveryBeacon::buildSigned(ESP.getEfuseMac(), cfg.deviceName,
                                 gMyIdPriv, gMyIdPub, pkt);
    transmitRaw(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    gNextBeaconMs = millis() + BEACON_INTERVAL_MIN_MS + (esp_random() % BEACON_INTERVAL_JITTER_MS);
}

static bool sendRangeSealed(const RangePingPayload& plain) {
    RangeSealedFrame frame{};
    esp_fill_random(frame.nonce, sizeof(frame.nonce));

    ChaChaPoly aead;
    aead.setKey(kRangeBenchKey, sizeof(kRangeBenchKey));
    aead.setIV(frame.nonce, sizeof(frame.nonce));
    aead.encrypt(frame.cipher, reinterpret_cast<const uint8_t*>(&plain), sizeof(plain));
    aead.computeTag(frame.tag, sizeof(frame.tag));
    aead.clear();

    return transmitRaw(reinterpret_cast<const uint8_t*>(&frame), sizeof(frame));
}

static bool openRangeSealed(const uint8_t* buf, size_t len, RangePingPayload& outPlain) {
    if (len != sizeof(RangeSealedFrame)) return false;
    RangeSealedFrame frame{};
    memcpy(&frame, buf, sizeof(frame));

    ChaChaPoly aead;
    aead.setKey(kRangeBenchKey, sizeof(kRangeBenchKey));
    aead.setIV(frame.nonce, sizeof(frame.nonce));
    aead.decrypt(reinterpret_cast<uint8_t*>(&outPlain), frame.cipher, sizeof(outPlain));
    bool ok = aead.checkTag(frame.tag, sizeof(frame.tag));
    aead.clear();
    return ok;
}

static void applyLoraModulation(uint8_t sf, int8_t txPowerDbm) {
    sf = constrain(sf, static_cast<uint8_t>(7), static_cast<uint8_t>(9));
    txPowerDbm = constrain(txPowerDbm, static_cast<int8_t>(2), static_cast<int8_t>(14));
    gRangeSf = sf;
    gRangeTxPowerDbm = txPowerDbm;
    if (!gRadio) return;

    gRadio->clearDio1Action();
    gRadio->standby();
    gRadio->setSpreadingFactor(sf);
    gRadio->setOutputPower(txPowerDbm);
    gRadio->setCurrentLimit(140.0f);
    gRadio->forceLDRO(true);
    gRadio->setDio1Action(onLoraDio1);
    gRadio->startReceive();
}

static void resetRangeStats() {
    gRangeStats = RangeStats{};
    gRangeStats.mode       = gRangeMode;
    gRangeStats.sf         = gRangeSf;
    gRangeStats.txPowerDbm = gRangeTxPowerDbm;
}

static void emitRangeUpdate() {
    gRangeStats.mode       = gRangeMode;
    gRangeStats.sf         = gRangeSf;
    gRangeStats.txPowerDbm = gRangeTxPowerDbm;
    UiEvent evt{};
    evt.type  = UiEventType::RANGE_UPDATE;
    evt.range = gRangeStats;
    xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
}

static void emitLinkQuality(uint64_t peerUid, float rssi, float snr) {
    static UiEvent evt{};
    evt = UiEvent{};
    evt.type    = UiEventType::LINK_QUALITY;
    evt.peerUid = peerUid;
    evt.rssi10  = static_cast<int16_t>(roundf(rssi * 10.0f));
    evt.snr10   = static_cast<int16_t>(roundf(snr  * 10.0f));
    xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
}

static uint32_t nextRangeTimeoutMs() {
    if (gRangeMode != RangeTestMode::TX_PING) return 0;
    const uint32_t now = millis();
    const uint32_t target = gRangeAwaitingPong
        ? (gRangePingSentMs + RANGE_PONG_TIMEOUT_MS)
        : gRangeNextPingMs;
    int32_t rem = static_cast<int32_t>(target - now);
    return (rem <= 0) ? 1 : static_cast<uint32_t>(rem);
}

static void updateRangeTest() {
    if (gRangeMode != RangeTestMode::TX_PING || !gRadio || !gKeyStore.isUnlocked()) return;
    const uint32_t now = millis();

    if (gRangeAwaitingPong) {
        if (static_cast<int32_t>(now - (gRangePingSentMs + RANGE_PONG_TIMEOUT_MS)) >= 0) {
            gRangeAwaitingPong   = false;
            gRangeStats.gotReply = false;
            gRangeStats.rttMs    = 0;
            gRangeNextPingMs     = now + 800;
            Serial.printf("RANGE,TX,%lu,%u,%d,TIMEOUT\n",
                          static_cast<unsigned long>(gRangeStats.seq),
                          gRangeSf, gRangeTxPowerDbm);
            emitRangeUpdate();
        }
        return;
    }

    if (static_cast<int32_t>(now - gRangeNextPingMs) >= 0) {
        gRangeStats.seq++;
        gRangeStats.txCount++;
        RangePingPayload ping{ 0x50, gRangeStats.seq, 0, 0 };
        gRangePingSentMs   = millis();
        gRangeAwaitingPong = true;
        sendRangeSealed(ping);
    }
}

static bool sendEncryptedFrame(uint64_t peerUid, const uint8_t* plain, size_t len) {
    PeerRecord peer{};
    if (!getCachedPeer(peerUid, peer)) return false;

    const uint32_t ctr = peer.txCounter;
    peer.txCounter = ctr + 1;

    uint8_t msgKey[ChatterCrypto::KEY_SIZE];
    uint8_t newChainKey[ChatterCrypto::KEY_SIZE];
    uint32_t newEpoch = peer.txEpoch;

    if (!ChatterCrypto::deriveMessageKeyForCounter(
            peer.txChainKey, peer.txEpoch, ctr,
            msgKey, newChainKey, &newEpoch)) {
        return false;
    }

    bool nvsDirty = false;
    if (newEpoch > peer.txEpoch) {
        memcpy(peer.txChainKey, newChainKey, ChatterCrypto::KEY_SIZE);
        peer.txEpoch = newEpoch;
        nvsDirty = true;
    }
    memset(newChainKey, 0, sizeof(newChainKey));

    // Monotonic stride persistence: txPersistedLimit ONLY ever moves forward
    if (peer.txCounter >= peer.txPersistedLimit) {
        peer.txPersistedLimit = peer.txCounter + COUNTER_STRIDE;
        nvsDirty = true;
    }

    gPeerCache[peerUid] = peer;
    if (nvsDirty) {
        gKeyStore.savePeer(peerUid, peer);
    }

    uint8_t frame[ChatterCrypto::MAX_LORA];
    frame[0] = PKT_ENCRYPTED_CHAT;
    size_t sealedLen = 0;

    bool ok = ChatterCrypto::sealPacket(msgKey, ESP.getEfuseMac(), peerUid,
                                        ctr, plain, len, frame + 1, &sealedLen);
    mbedtls_platform_zeroize(msgKey, sizeof(msgKey));
    if (!ok) return false;

    return transmitRaw(frame, sealedLen + 1);
}

static void handleIncomingLora() {
    if (!gRadio) return;
    uint16_t irq = gRadio->getIrqStatus();
    if ((irq & (RADIOLIB_SX126X_IRQ_RX_DONE | RADIOLIB_SX126X_IRQ_CRC_ERR | RADIOLIB_SX126X_IRQ_HEADER_ERR)) == 0) {
        if (irq != 0) {
#if CHATTER_DEBUG_CLI
            Serial.printf("[Radio] IRQ=0x%04X (non-RX)\n", static_cast<unsigned int>(irq));
#endif
            gRadio->startReceive();
        }
        return;
    }

    uint8_t buf[ChatterCrypto::MAX_LORA];
    size_t len = gRadio->getPacketLength();
    if (len < 2 || len > sizeof(buf)) {
#if CHATTER_DEBUG_CLI
        Serial.printf("[Radio] RX badlen=%u irq=0x%04X\n",
                      static_cast<unsigned int>(len),
                      static_cast<unsigned int>(irq));
#endif
        gRadio->startReceive();
        return;
    }

    int state = gRadio->readData(buf, len);
    float rxRssi = gRadio->getRSSI();
    float rxSnr  = gRadio->getSNR();
    gRadio->startReceive();
    if (state != RADIOLIB_ERR_NONE) {
#if CHATTER_DEBUG_CLI
        Serial.printf("[Radio] RX err=%d len=%u irq=0x%04X rssi=%.1f snr=%.1f\n",
                      state,
                      static_cast<unsigned int>(len),
                      static_cast<unsigned int>(irq),
                      rxRssi,
                      rxSnr);
#endif
        return;
    }

#if CHATTER_DEBUG_CLI
    Serial.printf("[Radio] RX type=0x%02X len=%u rssi=%.1f snr=%.1f\n",
                  buf[0], static_cast<unsigned int>(len), rxRssi, rxSnr);
#endif

    // Ignore all RF traffic until user unlocks device with PIN
    if (!gKeyStore.isUnlocked()) {
#if CHATTER_DEBUG_CLI
        Serial.println("[Radio] RX drop: locked");
#endif
        return;
    }

    // 0. Integrated ChaCha20-Poly1305 Range Test Ping/Pong frames
    if (gRangeMode != RangeTestMode::OFF && len == sizeof(RangeSealedFrame)) {
        RangePingPayload rpkt{};
        if (openRangeSealed(buf, len, rpkt)) {
            if (gRangeMode == RangeTestMode::TX_PING &&
                gRangeAwaitingPong &&
                rpkt.kind == 0x51 &&
                rpkt.seq == gRangeStats.seq) {
                gRangeAwaitingPong     = false;
                gRangeNextPingMs       = millis() + 1000;
                gRangeStats.gotReply   = true;
                gRangeStats.rxCount++;
                gRangeStats.rttMs      = millis() - gRangePingSentMs;
                gRangeStats.localRssi10 = static_cast<int16_t>(roundf(rxRssi * 10.0f));
                gRangeStats.localSnr10  = static_cast<int16_t>(roundf(rxSnr  * 10.0f));
                gRangeStats.peerRssi10  = rpkt.peerRssi;
                gRangeStats.peerSnr10   = rpkt.peerSnr;
                Serial.printf("RANGE,TX,%lu,%u,%d,%.1f,%.1f,%.1f,%.1f,%lu\n",
                              static_cast<unsigned long>(rpkt.seq),
                              gRangeSf, gRangeTxPowerDbm,
                              rxRssi, rxSnr,
                              rpkt.peerRssi / 10.0f, rpkt.peerSnr / 10.0f,
                              static_cast<unsigned long>(gRangeStats.rttMs));
                emitRangeUpdate();
            } else if (gRangeMode == RangeTestMode::RX_PONG && rpkt.kind == 0x50) {
                gRangeStats.seq         = rpkt.seq;
                gRangeStats.rxCount++;
                gRangeStats.gotReply    = true;
                gRangeStats.localRssi10 = static_cast<int16_t>(roundf(rxRssi * 10.0f));
                gRangeStats.localSnr10  = static_cast<int16_t>(roundf(rxSnr  * 10.0f));
                vTaskDelay(pdMS_TO_TICKS(40));
                RangePingPayload pong{
                    0x51, rpkt.seq, gRangeStats.localRssi10, gRangeStats.localSnr10
                };
                sendRangeSealed(pong);
                Serial.printf("RANGE,RX,%lu,%u,%d,%.1f,%.1f\n",
                              static_cast<unsigned long>(rpkt.seq),
                              gRangeSf, gRangeTxPowerDbm,
                              rxRssi, rxSnr);
                emitRangeUpdate();
            }
            return;
        }
    }

    const uint8_t type = buf[0];

    // 1. Signed Discovery Beacons (0xA0) — gated by 60s user discovery window + rate limit
    if (type == DiscoveryBeacon::PKT_BEACON) {
        if (!isDiscoveryWindowOpen()) {
#if CHATTER_DEBUG_CLI
            Serial.println("[Radio] Beacon ignored (discovery closed)");
#endif
            return;
        }
        uint32_t now = millis();
        if (gLastBeaconVerifyMs != 0 && (now - gLastBeaconVerifyMs) < SIG_VERIFY_MIN_INTERVAL) {
#if CHATTER_DEBUG_CLI
            Serial.println("[Radio] Beacon ignored (rate limit)");
#endif
            return;
        }
        gLastBeaconVerifyMs = now;

        DiscoveryBeacon::BeaconPacket pkt{};
        if (!DiscoveryBeacon::verify(buf, len, pkt)) {
#if CHATTER_DEBUG_CLI
            Serial.println("[Radio] Beacon verify failed");
#endif
            return;
        }
        if (pkt.senderUid != ESP.getEfuseMac()) {
            PeerRecord pairedRec{};
            if (getCachedPeer(pkt.senderUid, pairedRec)) {
                if (memcmp(pkt.ed25519Pub, pairedRec.ed25519Pub, 32) != 0) {
#if CHATTER_DEBUG_CLI
                    Serial.printf("[Radio] Beacon rejected: key mismatch for paired peer %04X\n",
                                  static_cast<unsigned int>((pkt.senderUid >> 32) & 0xFFFF));
#endif
                    return;
                }
                gKeyStore.savePeerName(pkt.senderUid, pkt.nickname);
            }
            gDiscoveredNames[pkt.senderUid] = pkt.nickname;
            UiEvent evt{};
            evt.type    = UiEventType::PEER_DISCOVERED;
            evt.peerUid = pkt.senderUid;
            strncpy(evt.nickname, pkt.nickname, sizeof(evt.nickname) - 1);
            evt.nickname[sizeof(evt.nickname) - 1] = '\0';
            xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
            emitLinkQuality(pkt.senderUid, rxRssi, rxSnr);
        }
        return;
    }

    // 2. Pairing Handshake Frames (0xA1..0xA5)
    if (PairingManager::isPairPacket(type)) {
        if (type == PairingManager::PAIR_HELLO &&
            gPairing.getState() == PairingManager::State::IDLE) {
            if (!isDiscoveryWindowOpen()) {
#if CHATTER_DEBUG_CLI
                Serial.println("[Radio] PAIR_HELLO ignored (discovery closed)");
#endif
                return;
            }
            uint32_t now = millis();
            if (gLastPairVerifyMs != 0 && (now - gLastPairVerifyMs) < SIG_VERIFY_MIN_INTERVAL) {
#if CHATTER_DEBUG_CLI
                Serial.println("[Radio] PAIR_HELLO ignored (rate limit)");
#endif
                return;
            }
            gLastPairVerifyMs = now;
        }

        gPairing.setTimeoutMs(static_cast<uint32_t>(AppSettings::get().sasTimeoutSec) * 1000UL);
        gPairing.onPacketReceived(buf, len);
        return;
    }

    // 3. Encrypted Chat Chunks & ACKs (0xB1)
    if (type == PKT_ENCRYPTED_CHAT && len >= 1 + ChatterCrypto::OVERHEAD) {
        uint64_t senderUid = 0;
        memcpy(&senderUid,
               buf + 1 + offsetof(ChatterCrypto::PacketHeader, senderUid),
               sizeof(senderUid));
        if (!PeerKeyStore::isValidUid(senderUid)) return;

        PeerRecord peer{};
        if (!getCachedPeer(senderUid, peer)) return;

        // Peek incoming counter before deriving epoch key
        uint32_t incomingCtr = 0;
        memcpy(&incomingCtr,
               buf + 1 + offsetof(ChatterCrypto::PacketHeader, msgCounter),
               sizeof(incomingCtr));
        if (incomingCtr <= peer.rxCounter) return;

        uint8_t msgKey[ChatterCrypto::KEY_SIZE];
        uint8_t newRxChainKey[ChatterCrypto::KEY_SIZE];
        uint32_t newRxEpoch = peer.rxEpoch;

        if (!ChatterCrypto::deriveMessageKeyForCounter(
                peer.rxChainKey, peer.rxEpoch, incomingCtr,
                msgKey, newRxChainKey, &newRxEpoch)) {
#if CHATTER_DEBUG_CLI
            Serial.printf("[Radio] RX drop: epoch gap (ctr=%lu rxEp=%lu)\n",
                          static_cast<unsigned long>(incomingCtr),
                          static_cast<unsigned long>(peer.rxEpoch));
#endif
            return;
        }

        ChatterCrypto::PacketHeader hdr{};
        uint8_t plainBuf[ChatterCrypto::MAX_LORA];
        size_t  plainLen = 0;

        bool valid = ChatterCrypto::openPacket(msgKey, peer.rxCounter,
                                               buf + 1, len - 1,
                                               &hdr, plainBuf, &plainLen);
        mbedtls_platform_zeroize(msgKey, sizeof(msgKey));
        if (!valid || hdr.recipientUid != ESP.getEfuseMac()) {
            mbedtls_platform_zeroize(newRxChainKey, sizeof(newRxChainKey));
            return;
        }

        bool nvsDirty = false;
        if (newRxEpoch > peer.rxEpoch) {
            memcpy(peer.rxChainKey, newRxChainKey, ChatterCrypto::KEY_SIZE);
            peer.rxEpoch = newRxEpoch;
            nvsDirty = true;
        }
        mbedtls_platform_zeroize(newRxChainKey, sizeof(newRxChainKey));

        // Persist rxCounter every COUNTER_STRIDE packets or on epoch advance
        if ((hdr.msgCounter - peer.rxCounter) >= COUNTER_STRIDE ||
            (hdr.msgCounter % COUNTER_STRIDE) == 0) {
            nvsDirty = true;
        }
        peer.rxCounter = hdr.msgCounter;
        gPeerCache[senderUid] = peer;

        if (nvsDirty) {
            gKeyStore.savePeer(senderUid, peer);
        }

        gTransport.onDecryptedPayload(senderUid, plainBuf, plainLen);
        mbedtls_platform_zeroize(plainBuf, sizeof(plainBuf));
        emitLinkQuality(senderUid, rxRssi, rxSnr);
    }
}

static void initLoraRadio() {
    pinMode(BoardPins::LORA_CS, OUTPUT);
    digitalWrite(BoardPins::LORA_CS, HIGH);
    pinMode(BoardPins::LORA_BUSY, INPUT);
    gLoraSpi.begin(BoardPins::LORA_SCLK, BoardPins::LORA_MISO,
                   BoardPins::LORA_MOSI, -1);

    const char* driverName = "LLCC68";
    const char* clkName    = "XTAL 0.0V";
    gRadio = nullptr;

    int state = gRadioLlcc.begin(
        LORA_FREQ_MHZ, 125.0f, 9, 7,
        RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 0.0f, false
    );
    if (state == RADIOLIB_ERR_NONE) {
        gRadio = &gRadioLlcc;
    } else if (state == RADIOLIB_ERR_CHIP_NOT_FOUND) {
        driverName = "SX1262/61";
        state = gRadioSx.begin(
            LORA_FREQ_MHZ, 125.0f, 9, 7,
            RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 0.0f, false
        );
        if (state == RADIOLIB_ERR_NONE) {
            gRadio = &gRadioSx;
        } else if (state != RADIOLIB_ERR_CHIP_NOT_FOUND) {
            clkName = "TCXO 1.8V";
            state = gRadioSx.begin(
                LORA_FREQ_MHZ, 125.0f, 9, 7,
                RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 1.8f, false
            );
            if (state == RADIOLIB_ERR_NONE) gRadio = &gRadioSx;
        }
    } else {
        clkName = "TCXO 1.8V";
        state = gRadioLlcc.begin(
            LORA_FREQ_MHZ, 125.0f, 9, 7,
            RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 14, 8, 1.8f, false
        );
        if (state == RADIOLIB_ERR_NONE) gRadio = &gRadioLlcc;
    }

    if (gRadio) {
        Serial.printf("[Radio] Init OK (%s %s, %.1f MHz)\n",
                      driverName, clkName, LORA_FREQ_MHZ);
        Serial.flush();
        gRadio->setCurrentLimit(140.0f);
        gRadio->forceLDRO(true);
        gRadio->setRxBoostedGainMode(true);
        gRadio->setDio1Action(onLoraDio1);
        gRadio->startReceive();
    } else {
        Serial.printf("[Radio] Init FAIL (state=%d)\n", state);
        Serial.flush();
    }
}

static void radioCryptoTask(void* /*param*/) {
    // Initialize LLCC68 / SX1262 on HSPI (868 MHz, BW 125 kHz, SF9, CR 4/7, +14 dBm)
    initLoraRadio();

    gTransport.begin(
        sendEncryptedFrame,
        [](uint64_t senderUid, uint32_t msgId, const uint8_t* data, size_t len) {
            EncryptedChatStore::appendMessage(senderUid, false, data, len);
            static UiEvent evt{};
            evt = UiEvent{};
            evt.type    = UiEventType::MSG_RECEIVED;
            evt.peerUid = senderUid;
            evt.msgId   = msgId;
            evt.len     = static_cast<uint16_t>(len);
            memcpy(evt.payload, data, len);
            xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
        },
        [](uint64_t peerUid, uint32_t msgId, bool delivered) {
            UiEvent evt{};
            evt.type    = UiEventType::MSG_DELIVERY_STATUS;
            evt.peerUid = peerUid;
            evt.msgId   = msgId;
            evt.success = delivered;
            xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
        }
    );

    bool wasDiscoveryOpen = false;
    static RadioCmd cmd{};

    for (;;) {
        if (gRadio && digitalRead(BoardPins::LORA_DIO1) == HIGH) {
            handleIncomingLora();
        }

        if (isDiscoveryWindowOpen() &&
            gNextBeaconMs != 0 &&
            gPairing.getState() == PairingManager::State::IDLE &&
            gRangeMode == RangeTestMode::OFF &&
            static_cast<int32_t>(millis() - gNextBeaconMs) >= 0) {
            sendDiscoveryBeacon();
        }

        uint32_t transportMs = gTransport.nextTimeoutMs();
        uint32_t pairMs      = (gPairing.getState() == PairingManager::State::IDLE) ? 0 : 1000;
        uint32_t rangeMs     = nextRangeTimeoutMs();
        uint32_t discMs      = 0;
        uint32_t beaconMs    = 0;

        bool discOpen = isDiscoveryWindowOpen();
        if (discOpen) {
            uint32_t rem = gDiscoveryWindowUntilMs - millis();
            discMs = (rem == 0) ? 1 : rem;
            if (gNextBeaconMs != 0 &&
                gPairing.getState() == PairingManager::State::IDLE &&
                gRangeMode == RangeTestMode::OFF) {
                int32_t bRem = static_cast<int32_t>(gNextBeaconMs - millis());
                beaconMs = (bRem <= 0) ? 1 : static_cast<uint32_t>(bRem);
            }
        } else if (wasDiscoveryOpen) {
            wasDiscoveryOpen        = false;
            gDiscoveryWindowUntilMs = 0;
            gNextBeaconMs           = 0;
            UiEvent evt{};
            evt.type    = UiEventType::DISCOVERY_STATE;
            evt.success = false;
            xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
        }

        bool radioActive = discOpen ||
                           (gPairing.getState() != PairingManager::State::IDLE) ||
                           (transportMs > 0) ||
                           (gRangeMode != RangeTestMode::OFF);
        PowerCryptoGuards::setRadioNoSleep(radioActive);

        uint32_t waitMs = transportMs;
        if (pairMs   > 0 && (waitMs == 0 || pairMs   < waitMs)) waitMs = pairMs;
        if (rangeMs  > 0 && (waitMs == 0 || rangeMs  < waitMs)) waitMs = rangeMs;
        if (discMs   > 0 && (waitMs == 0 || discMs   < waitMs)) waitMs = discMs;
        if (beaconMs > 0 && (waitMs == 0 || beaconMs < waitMs)) waitMs = beaconMs;
        if (gKeyStore.isUnlocked() && (waitMs == 0 || waitMs > 250)) waitMs = 250;

        TickType_t waitTicks = (waitMs == 0) ? portMAX_DELAY : pdMS_TO_TICKS(waitMs);

        if (xQueueReceive(gRadioQueue, &cmd, waitTicks) == pdTRUE) {
            switch (cmd.type) {
                case RadioCmdType::DIO1_RX_IRQ:
                    handleIncomingLora();
                    break;

                case RadioCmdType::UNLOCK_WITH_PIN: {
                    uint32_t retryWaitSec = 0;
                    bool ok = gKeyStore.unlockWithPin(cmd.pin, gMyIdPriv, gMyIdPub, &retryWaitSec);
                    mbedtls_platform_zeroize(cmd.pin, sizeof(cmd.pin));

                    if (ok) {
                        uint8_t storageKey[32];
                        gKeyStore.deriveStorageKey(gMyIdPriv, storageKey);
                        EncryptedChatStore::beginWithKey(storageKey);
                        mbedtls_platform_zeroize(storageKey, sizeof(storageKey));

                        gPairing.begin(
                            ESP.getEfuseMac(),
                            &gKeyStore,
                            gMyIdPriv,
                            gMyIdPub,
                            transmitRaw,
                            [](uint64_t peerUid, uint32_t sasCode) {
                                UiEvent evt{};
                                evt.type    = UiEventType::SHOW_SAS;
                                evt.peerUid = peerUid;
                                evt.sasCode = sasCode;
                                xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
                            },
                            [](uint64_t peerUid, bool success) {
                                if (success) {
                                    // Refresh RAM cache with newly paired peer record
                                    PeerRecord fresh{};
                                    if (gKeyStore.loadPeer(peerUid, fresh)) {
                                        gPeerCache[peerUid] = fresh;
                                    }
                                    auto nmIt = gDiscoveredNames.find(peerUid);
                                    if (nmIt != gDiscoveredNames.end() && !nmIt->second.empty()) {
                                        gKeyStore.savePeerName(peerUid, nmIt->second.c_str());
                                    }
                                    gDiscoveryWindowUntilMs = 0;
                                }
                                UiEvent evt{};
                                evt.type    = UiEventType::PAIR_RESULT;
                                evt.peerUid = peerUid;
                                evt.success = success;
                                xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
                            }
                        );

                        // Preload saved peers into UI list
                        for (uint64_t uid : gKeyStore.listSavedPeers()) {
                            UiEvent pEvt{};
                            pEvt.type    = UiEventType::PEER_DISCOVERED;
                            pEvt.peerUid = uid;
                            gKeyStore.loadPeerName(uid, pEvt.nickname, sizeof(pEvt.nickname));
                            pEvt.success = true; // Already paired & verified
                            xQueueSend(gUiQueue, &pEvt, pdMS_TO_TICKS(50));
                        }
                    }

                    UiEvent evt{};
                    evt.type         = UiEventType::PIN_STATUS;
                    evt.retryWaitSec = retryWaitSec;
                    evt.success      = ok;
                    xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
                    break;
                }

                case RadioCmdType::LOCK_VAULT: {
                    if (gRangeMode != RangeTestMode::OFF) {
                        gRangeMode = RangeTestMode::OFF;
                        gRangeAwaitingPong = false;
                        if (gRangeSf != 9 || gRangeTxPowerDbm != 14) {
                            applyLoraModulation(9, 14);
                        }
                    }
                    for (auto& kv : gPeerCache) {
                        mbedtls_platform_zeroize(&kv.second, sizeof(PeerRecord));
                    }
                    gPeerCache.clear();
                    gDiscoveredNames.clear();
                    gDiscoveryWindowUntilMs = 0;
                    gNextBeaconMs           = 0;
                    wasDiscoveryOpen        = false;

                    gPairing.lock();
                    gTransport.reset();
                    EncryptedChatStore::lock();
                    gKeyStore.lock();
                    mbedtls_platform_zeroize(gMyIdPriv, sizeof(gMyIdPriv));
                    mbedtls_platform_zeroize(gMyIdPub,  sizeof(gMyIdPub));

                    UiEvent evt{};
                    evt.type    = UiEventType::VAULT_LOCKED;
                    evt.success = true;
                    xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
                    break;
                }

                case RadioCmdType::SET_DISCOVERY_WINDOW: {
                    if (!gKeyStore.isUnlocked()) break;
                    const uint32_t defaultMs = static_cast<uint32_t>(AppSettings::get().pairWindowSec) * 1000UL;
                    uint32_t dur = (cmd.durationMs > 0) ? cmd.durationMs : defaultMs;
                    gDiscoveryWindowUntilMs = millis() + dur;
                    gNextBeaconMs           = 0;
                    wasDiscoveryOpen        = true;

                    UiEvent evt{};
                    evt.type    = UiEventType::DISCOVERY_STATE;
                    evt.success = true;
                    xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
                    break;
                }

                case RadioCmdType::SEND_BEACON: {
                    if (!gKeyStore.isUnlocked()) break;
                    // Automatically open configured discovery/pairing window when broadcasting
                    const uint32_t winMs = static_cast<uint32_t>(AppSettings::get().pairWindowSec) * 1000UL;
                    gDiscoveryWindowUntilMs = millis() + winMs;
                    wasDiscoveryOpen = true;

                    UiEvent dEvt{};
                    dEvt.type    = UiEventType::DISCOVERY_STATE;
                    dEvt.success = true;
                    xQueueSend(gUiQueue, &dEvt, pdMS_TO_TICKS(50));

                    sendDiscoveryBeacon();
                    break;
                }

                case RadioCmdType::START_PAIRING:
                    if (!gKeyStore.isUnlocked()) break;
                    gDiscoveryWindowUntilMs = millis() +
                        static_cast<uint32_t>(AppSettings::get().pairWindowSec) * 1000UL;
                    wasDiscoveryOpen = true;
                    gPairing.setTimeoutMs(static_cast<uint32_t>(AppSettings::get().sasTimeoutSec) * 1000UL);
                    gPairing.startPairing(cmd.peerUid);
                    break;

                case RadioCmdType::CONFIRM_SAS:
                    if (!gKeyStore.isUnlocked()) break;
                    gPairing.confirmSas(cmd.sasAccepted);
                    break;

                case RadioCmdType::SEND_MESSAGE:
                    if (!gKeyStore.isUnlocked()) break;
                    EncryptedChatStore::appendMessage(cmd.peerUid, true, cmd.payload, cmd.len);
                    if (!gTransport.sendMessage(cmd.peerUid, cmd.msgId, cmd.payload, cmd.len)) {
                        UiEvent evt{};
                        evt.type    = UiEventType::MSG_DELIVERY_STATUS;
                        evt.peerUid = cmd.peerUid;
                        evt.msgId   = cmd.msgId;
                        evt.success = false;
                        xQueueSend(gUiQueue, &evt, pdMS_TO_TICKS(50));
                    }
                    break;

                case RadioCmdType::RANGE_CONFIG: {
                    if (!gKeyStore.isUnlocked()) break;
                    const bool modeChanged = (cmd.rangeMode != gRangeMode);
                    gRangeMode = cmd.rangeMode;
                    gRangeAwaitingPong = false;

                    if (gRangeMode == RangeTestMode::OFF) {
                        if (gRangeSf != 9 || gRangeTxPowerDbm != 14) {
                            applyLoraModulation(9, 14);
                        }
                        break;
                    }

                    uint8_t newSf  = (cmd.rangeSf >= 7 && cmd.rangeSf <= 9) ? cmd.rangeSf : gRangeSf;
                    int8_t  newPwr = (cmd.rangeTxPowerDbm >= 2 && cmd.rangeTxPowerDbm <= 14)
                                         ? cmd.rangeTxPowerDbm : gRangeTxPowerDbm;
                    if (newSf != gRangeSf || newPwr != gRangeTxPowerDbm) {
                        applyLoraModulation(newSf, newPwr);
                    }
                    if (cmd.rangeReset || modeChanged) {
                        resetRangeStats();
                    }
                    if (gRangeMode == RangeTestMode::TX_PING) {
                        gRangeNextPingMs = millis() + 150;
                    }
                    emitRangeUpdate();
                    break;
                }
            }
        }

        gTransport.update();
        gPairing.update();
        updateRangeTest();
    }
}
