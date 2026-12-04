#pragma once

#include <Arduino.h>

class ChatterCrypto {
public:
    static constexpr size_t   KEY_SIZE       = 32; // 256-bit ChaCha20 key
    static constexpr size_t   NONCE_SIZE     = 12; // 96-bit RFC 8439 nonce
    static constexpr size_t   TAG_SIZE       = 16; // 128-bit Poly1305 tag
    static constexpr size_t   MAX_LORA       = 255;
    static constexpr uint32_t RATCHET_EPOCH  = 32; // Advance symmetric chain every 32 packets
    static constexpr uint32_t MAX_EPOCH_SKIP = 64; // Allow up to 2,048 skipped packets (~500+ lost msgs)

    struct __attribute__((packed)) PacketHeader {
        uint64_t senderUid;
        uint64_t recipientUid;
        uint32_t msgCounter;        // Monotonic counter to block replay attacks
        uint8_t  nonce[NONCE_SIZE]; // 4-byte counter + 8-byte DRBG random
    };

    static constexpr size_t OVERHEAD = sizeof(PacketHeader) + TAG_SIZE; // 48 bytes total

    // Advance a 256-bit symmetric chain key one epoch forward via hardware HMAC-SHA256.
    // Once overwritten in NVS, past captured traffic from earlier epochs cannot be decrypted.
    static bool ratchetChainKey(uint8_t chainKey[KEY_SIZE], uint32_t nextEpoch);

    // Derive the active message key for a given monotonic counter from the epoch base key.
    // Supports fast-forwarding up to MAX_EPOCH_SKIP epochs in case packets were lost over RF.
    static bool deriveMessageKeyForCounter(const uint8_t epochBaseKey[KEY_SIZE],
                                           uint32_t storedEpoch,
                                           uint32_t msgCounter,
                                           uint8_t outMsgKey[KEY_SIZE],
                                           uint8_t* outNewEpochKey = nullptr,
                                           uint32_t* outNewEpoch   = nullptr);

    // Encrypt & authenticate a LoRa frame (max plaintext: 207 bytes, 206 with 1-byte type prefix)
    static bool sealPacket(const uint8_t msgKey[KEY_SIZE],
                           uint64_t senderUid, uint64_t recipientUid,
                           uint32_t msgCounter,
                           const uint8_t* plaintext, size_t len,
                           uint8_t* outFrame, size_t* outFrameLen);

    // Verify Poly1305 tag & decrypt incoming LoRa frame
    static bool openPacket(const uint8_t msgKey[KEY_SIZE],
                           uint32_t lastSeenCounter,
                           const uint8_t* inFrame, size_t frameLen,
                           PacketHeader* outHdr,
                           uint8_t* outPlaintext, size_t* outPlainLen);
};
