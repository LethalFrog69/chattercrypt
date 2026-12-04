#pragma once

#include <Arduino.h>
#include <ChaChaPoly.h>
#include <Curve25519.h>
#include <Ed25519.h>
#include <mbedtls/md.h>
#include "PowerCryptoGuards.h"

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
    static bool ratchetChainKey(uint8_t chainKey[KEY_SIZE], uint32_t nextEpoch) {
        uint8_t info[20];
        memcpy(info,      "Chatter2-Ratchet", 16);
        memcpy(info + 16, &nextEpoch, 4);

        uint8_t nextKey[KEY_SIZE];
        const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        int rc = mbedtls_md_hmac(md, chainKey, KEY_SIZE, info, sizeof(info), nextKey);
        if (rc == 0) {
            memcpy(chainKey, nextKey, KEY_SIZE);
        }
        memset(nextKey, 0, sizeof(nextKey));
        return rc == 0;
    }

    // Derive the active message key for a given monotonic counter from the epoch base key.
    // Supports fast-forwarding up to MAX_EPOCH_SKIP epochs in case packets were lost over RF.
    static bool deriveMessageKeyForCounter(const uint8_t epochBaseKey[KEY_SIZE],
                                           uint32_t storedEpoch,
                                           uint32_t msgCounter,
                                           uint8_t outMsgKey[KEY_SIZE],
                                           uint8_t* outNewEpochKey = nullptr,
                                           uint32_t* outNewEpoch   = nullptr) {
        const uint32_t targetEpoch = msgCounter / RATCHET_EPOCH;
        if (targetEpoch < storedEpoch || (targetEpoch - storedEpoch) > MAX_EPOCH_SKIP) {
            return false; // Reject stale epoch or excessive jump DoS
        }

        uint8_t workingChain[KEY_SIZE];
        memcpy(workingChain, epochBaseKey, KEY_SIZE);

        for (uint32_t ep = storedEpoch + 1; ep <= targetEpoch; ep++) {
            if (!ratchetChainKey(workingChain, ep)) {
                memset(workingChain, 0, sizeof(workingChain));
                return false;
            }
        }

        if (outNewEpochKey && outNewEpoch && targetEpoch > storedEpoch) {
            memcpy(outNewEpochKey, workingChain, KEY_SIZE);
            *outNewEpoch = targetEpoch;
        }

        // Derive per-packet key from the epoch chain key without mutating the epoch base
        uint8_t msgInfo[16];
        memcpy(msgInfo,      "Chatter2-Msg", 12);
        memcpy(msgInfo + 12, &msgCounter, 4);

        const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        int rc = mbedtls_md_hmac(md, workingChain, KEY_SIZE, msgInfo, sizeof(msgInfo), outMsgKey);
        memset(workingChain, 0, sizeof(workingChain));
        return rc == 0;
    }

    // Encrypt & authenticate a LoRa frame (max plaintext: 206 bytes with 1-byte type prefix)
    static bool sealPacket(const uint8_t msgKey[KEY_SIZE],
                           uint64_t senderUid, uint64_t recipientUid,
                           uint32_t msgCounter,
                           const uint8_t* plaintext, size_t len,
                           uint8_t* outFrame, size_t* outFrameLen) {
        if (len + OVERHEAD > MAX_LORA) return false;

        PacketHeader hdr{};
        hdr.senderUid    = senderUid;
        hdr.recipientUid = recipientUid;
        hdr.msgCounter   = msgCounter;

        memcpy(hdr.nonce, &msgCounter, 4);
        if (!PowerCryptoGuards::fillHardwareRandom(hdr.nonce + 4, 8)) {
            return false;
        }

        memcpy(outFrame, &hdr, sizeof(PacketHeader));
        uint8_t* ciphertext = outFrame + sizeof(PacketHeader);
        uint8_t* tag        = ciphertext + len;

        ChaChaPoly aead;
        aead.setKey(msgKey, KEY_SIZE);
        aead.setIV(hdr.nonce, NONCE_SIZE);
        aead.addAuthData(&hdr, sizeof(PacketHeader));
        aead.encrypt(ciphertext, plaintext, len);
        aead.computeTag(tag, TAG_SIZE);
        aead.clear();

        *outFrameLen = sizeof(PacketHeader) + len + TAG_SIZE;
        return true;
    }

    // Verify Poly1305 tag & decrypt incoming LoRa frame
    static bool openPacket(const uint8_t msgKey[KEY_SIZE],
                           uint32_t lastSeenCounter,
                           const uint8_t* inFrame, size_t frameLen,
                           PacketHeader* outHdr,
                           uint8_t* outPlaintext, size_t* outPlainLen) {
        if (frameLen < OVERHEAD) return false;

        PacketHeader hdr{};
        memcpy(&hdr, inFrame, sizeof(PacketHeader));

        if (hdr.msgCounter <= lastSeenCounter) return false;

        const size_t   cipherLen   = frameLen - OVERHEAD;
        const uint8_t* ciphertext  = inFrame + sizeof(PacketHeader);
        const uint8_t* receivedTag = ciphertext + cipherLen;

        ChaChaPoly aead;
        aead.setKey(msgKey, KEY_SIZE);
        aead.setIV(hdr.nonce, NONCE_SIZE);
        aead.addAuthData(&hdr, sizeof(PacketHeader));
        aead.decrypt(outPlaintext, ciphertext, cipherLen);

        bool authentic = aead.checkTag(receivedTag, TAG_SIZE);
        aead.clear();

        if (!authentic) {
            memset(outPlaintext, 0, cipherLen);
            return false;
        }

        if (outHdr) *outHdr = hdr;
        *outPlainLen = cipherLen;
        return true;
    }
};
