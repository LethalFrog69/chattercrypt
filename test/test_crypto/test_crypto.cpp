#include <unity.h>
#include <Arduino.h>
#include <Ed25519.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <cstddef>
#include <cstring>
#include "PowerCryptoGuards.h"
#include "Security/ChatterCrypto.h"
#include "Security/DiscoveryBeacon.h"

void setUp() {
    MockClock::setMs(5000);
    MockRng::reset(0xA5A5A5A512345678ULL);
}

void tearDown() {}

static void test_rfc4231_hmac_sha256_vectors() {
    // RFC 4231 Test Case 1
    uint8_t key1[20];
    std::memset(key1, 0x0b, sizeof(key1));
    const char* data1 = "Hi There";
    const uint8_t expected1[32] = {
        0xb0, 0x34, 0x4c, 0x61, 0xd8, 0xdb, 0x38, 0x53,
        0x5c, 0xa8, 0xaf, 0xce, 0xaf, 0x0b, 0xf1, 0x2b,
        0x88, 0x1d, 0xc2, 0x00, 0xc9, 0x83, 0x3d, 0xa7,
        0x26, 0xe9, 0x37, 0x6c, 0x2e, 0x32, 0xcf, 0xf7
    };
    uint8_t out[32]{};
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    TEST_ASSERT_EQUAL_INT(0, mbedtls_md_hmac(md, key1, sizeof(key1),
                                             reinterpret_cast<const uint8_t*>(data1),
                                             std::strlen(data1), out));
    TEST_ASSERT_EQUAL_MEMORY(expected1, out, 32);

    // RFC 4231 Test Case 2 ("Jefe")
    const char* key2  = "Jefe";
    const char* data2 = "what do ya want for nothing?";
    const uint8_t expected2[32] = {
        0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e,
        0x6a, 0x04, 0x24, 0x26, 0x08, 0x95, 0x75, 0xc7,
        0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27, 0x39, 0x83,
        0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43
    };
    TEST_ASSERT_EQUAL_INT(0, mbedtls_md_hmac(md,
                                             reinterpret_cast<const uint8_t*>(key2), std::strlen(key2),
                                             reinterpret_cast<const uint8_t*>(data2), std::strlen(data2),
                                             out));
    TEST_ASSERT_EQUAL_MEMORY(expected2, out, 32);
}

static void test_rfc6070_pbkdf2_hmac_sha256_vector() {
    // Known PBKDF2-HMAC-SHA256 vector: password="password", salt="salt", c=2, dkLen=32
    const char* pass = "password";
    const char* salt = "salt";
    const uint8_t expected[32] = {
        0xae, 0x4d, 0x0c, 0x95, 0xaf, 0x6b, 0x46, 0xd3,
        0x2d, 0x0a, 0xdf, 0xf9, 0x28, 0xf0, 0x6d, 0xd0,
        0x2a, 0x30, 0x3f, 0x8e, 0xf3, 0xc2, 0x51, 0xdf,
        0xd6, 0xe2, 0xd8, 0x5a, 0x95, 0x47, 0x4c, 0x43
    };
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    TEST_ASSERT_EQUAL_INT(0, mbedtls_md_setup(&ctx, md, 1));

    uint8_t dk[32]{};
    TEST_ASSERT_EQUAL_INT(0, mbedtls_pkcs5_pbkdf2_hmac(
        &ctx,
        reinterpret_cast<const unsigned char*>(pass), std::strlen(pass),
        reinterpret_cast<const unsigned char*>(salt), std::strlen(salt),
        2, sizeof(dk), dk));
    mbedtls_md_free(&ctx);
    TEST_ASSERT_EQUAL_MEMORY(expected, dk, 32);
}

static void test_aead_seal_open_roundtrip_and_limits() {
    uint8_t key[32]{};
    TEST_ASSERT_TRUE(PowerCryptoGuards::fillHardwareRandom(key, sizeof(key)));

    const uint64_t sender = 0x0000112233445566ULL;
    const uint64_t recip  = 0x0000AABBCCDDEEFFULL;
    const char* msg = "Hello encrypted LoRa world!";
    uint8_t frame[ChatterCrypto::MAX_LORA]{};
    size_t frameLen = 0;

    TEST_ASSERT_TRUE(ChatterCrypto::sealPacket(
        key, sender, recip, 1,
        reinterpret_cast<const uint8_t*>(msg), std::strlen(msg),
        frame, &frameLen));
    TEST_ASSERT_EQUAL_UINT32(ChatterCrypto::OVERHEAD + std::strlen(msg), frameLen);

    ChatterCrypto::PacketHeader outHdr{};
    uint8_t plain[ChatterCrypto::MAX_LORA]{};
    size_t plainLen = 0;
    TEST_ASSERT_TRUE(ChatterCrypto::openPacket(key, 0, frame, frameLen, &outHdr, plain, &plainLen));
    TEST_ASSERT_EQUAL_UINT64(sender, outHdr.senderUid);
    TEST_ASSERT_EQUAL_UINT64(recip, outHdr.recipientUid);
    TEST_ASSERT_EQUAL_UINT32(1, outHdr.msgCounter);
    TEST_ASSERT_EQUAL_UINT32(std::strlen(msg), plainLen);
    TEST_ASSERT_EQUAL_MEMORY(msg, plain, plainLen);

    // Max plaintext (255 - 48 = 207 bytes) succeeds; 208 bytes rejected
    uint8_t maxPlain[208]{};
    std::memset(maxPlain, 0x42, sizeof(maxPlain));
    TEST_ASSERT_TRUE(ChatterCrypto::sealPacket(key, sender, recip, 2, maxPlain, 207, frame, &frameLen));
    TEST_ASSERT_EQUAL_UINT32(ChatterCrypto::MAX_LORA, frameLen);
    TEST_ASSERT_FALSE(ChatterCrypto::sealPacket(key, sender, recip, 3, maxPlain, 208, frame, &frameLen));

    // Truncated frame rejected
    TEST_ASSERT_FALSE(ChatterCrypto::openPacket(key, 0, frame, ChatterCrypto::OVERHEAD - 1, &outHdr, plain, &plainLen));

    // RNG failure causes sealPacket to fail
    MockRng::setFail(true);
    TEST_ASSERT_FALSE(ChatterCrypto::sealPacket(key, sender, recip, 4, maxPlain, 16, frame, &frameLen));
    MockRng::setFail(false);
}

static void test_aead_tamper_aad_ciphertext_tag_and_replay() {
    uint8_t key[32]{};
    PowerCryptoGuards::fillHardwareRandom(key, sizeof(key));

    const uint8_t msg[] = "Secret payload for tamper tests";
    uint8_t frame[ChatterCrypto::MAX_LORA]{};
    size_t frameLen = 0;
    TEST_ASSERT_TRUE(ChatterCrypto::sealPacket(
        key, 0x0000010203040506ULL, 0x00000A0B0C0D0E0FULL, 10,
        msg, sizeof(msg), frame, &frameLen));

    ChatterCrypto::PacketHeader hdr{};
    uint8_t out[64]{};
    size_t outLen = 0;

    // Replay check: counter <= lastSeenCounter rejected
    TEST_ASSERT_FALSE(ChatterCrypto::openPacket(key, 10, frame, frameLen, &hdr, out, &outLen));
    TEST_ASSERT_FALSE(ChatterCrypto::openPacket(key, 11, frame, frameLen, &hdr, out, &outLen));

    // Tamper header fields (AAD): senderUid, recipientUid, msgCounter, nonce
    const size_t aadOffsets[] = {
        offsetof(ChatterCrypto::PacketHeader, senderUid),
        offsetof(ChatterCrypto::PacketHeader, recipientUid),
        offsetof(ChatterCrypto::PacketHeader, msgCounter),
        offsetof(ChatterCrypto::PacketHeader, nonce) + 5
    };
    for (size_t off : aadOffsets) {
        uint8_t bad[ChatterCrypto::MAX_LORA]{};
        std::memcpy(bad, frame, frameLen);
        bad[off] ^= 0x01;
        std::memset(out, 0xCC, sizeof(out));
        TEST_ASSERT_FALSE(ChatterCrypto::openPacket(key, 0, bad, frameLen, &hdr, out, &outLen));
        if (off != offsetof(ChatterCrypto::PacketHeader, msgCounter)) {
            uint8_t zeros[sizeof(msg)]{};
            TEST_ASSERT_EQUAL_MEMORY(zeros, out, sizeof(msg));
        }
    }

    // Tamper ciphertext
    uint8_t badCt[ChatterCrypto::MAX_LORA]{};
    std::memcpy(badCt, frame, frameLen);
    badCt[sizeof(ChatterCrypto::PacketHeader) + 3] ^= 0x80;
    std::memset(out, 0xAA, sizeof(out));
    TEST_ASSERT_FALSE(ChatterCrypto::openPacket(key, 0, badCt, frameLen, &hdr, out, &outLen));
    uint8_t zeros[sizeof(msg)]{};
    TEST_ASSERT_EQUAL_MEMORY(zeros, out, sizeof(msg));

    // Tamper Poly1305 tag
    uint8_t badTag[ChatterCrypto::MAX_LORA]{};
    std::memcpy(badTag, frame, frameLen);
    badTag[frameLen - 1] ^= 0x01;
    std::memset(out, 0xBB, sizeof(out));
    TEST_ASSERT_FALSE(ChatterCrypto::openPacket(key, 0, badTag, frameLen, &hdr, out, &outLen));
    TEST_ASSERT_EQUAL_MEMORY(zeros, out, sizeof(msg));
}

static void test_ratchet_epochs_and_skip_limits() {
    uint8_t baseKey[32]{};
    PowerCryptoGuards::fillHardwareRandom(baseKey, sizeof(baseKey));

    uint8_t k1[32]{}, k2[32]{}, k32[32]{};
    uint8_t newEpochKey[32]{};
    uint32_t newEpoch = 0;

    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(baseKey, 0, 1, k1, newEpochKey, &newEpoch));
    TEST_ASSERT_EQUAL_UINT32(0, newEpoch);
    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(baseKey, 0, 2, k2));
    TEST_ASSERT_FALSE(std::memcmp(k1, k2, 32) == 0);

    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(baseKey, 0, 32, k32, newEpochKey, &newEpoch));
    TEST_ASSERT_EQUAL_UINT32(1, newEpoch);
    TEST_ASSERT_FALSE(std::memcmp(baseKey, newEpochKey, 32) == 0);

    uint8_t k32FromEp1[32]{};
    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(newEpochKey, 1, 32, k32FromEp1));
    TEST_ASSERT_EQUAL_MEMORY(k32, k32FromEp1, 32);

    TEST_ASSERT_FALSE(ChatterCrypto::deriveMessageKeyForCounter(newEpochKey, 1, 31, k1));

    uint8_t kMax[32]{};
    uint32_t maxEp = 0;
    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(
        baseKey, 0, ChatterCrypto::MAX_EPOCH_SKIP * ChatterCrypto::RATCHET_EPOCH,
        kMax, newEpochKey, &maxEp));
    TEST_ASSERT_EQUAL_UINT32(ChatterCrypto::MAX_EPOCH_SKIP, maxEp);

    TEST_ASSERT_FALSE(ChatterCrypto::deriveMessageKeyForCounter(
        baseKey, 0, (ChatterCrypto::MAX_EPOCH_SKIP + 1) * ChatterCrypto::RATCHET_EPOCH, kMax));
}

static void test_discovery_beacon_sign_verify_and_sanitize() {
    uint8_t priv[32]{}, pub[32]{};
    PowerCryptoGuards::fillHardwareRandom(priv, 32);
    Ed25519::derivePublicKey(pub, priv);

    const uint64_t validUid = 0x0000BC6647B20401ULL;
    DiscoveryBeacon::BeaconPacket pkt{};
    DiscoveryBeacon::buildSigned(validUid, "Ben", priv, pub, pkt);

    DiscoveryBeacon::BeaconPacket verified{};
    TEST_ASSERT_TRUE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt), verified));
    TEST_ASSERT_EQUAL_UINT64(validUid, verified.senderUid);
    TEST_ASSERT_EQUAL_STRING("Ben", verified.nickname);
    TEST_ASSERT_EQUAL_UINT32(5, verified.uptimeSec);

    TEST_ASSERT_FALSE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt) - 1, verified));
    DiscoveryBeacon::BeaconPacket badType = pkt;
    badType.type = 0xA1;
    TEST_ASSERT_FALSE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&badType), sizeof(badType), verified));

    DiscoveryBeacon::BeaconPacket badUid{};
    DiscoveryBeacon::buildSigned(0, "Zero", priv, pub, badUid);
    TEST_ASSERT_FALSE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&badUid), sizeof(badUid), verified));
    DiscoveryBeacon::buildSigned(0x0001BC6647B20401ULL, "HighBits", priv, pub, badUid);
    TEST_ASSERT_FALSE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&badUid), sizeof(badUid), verified));

    DiscoveryBeacon::BeaconPacket dirty{};
    dirty.type      = DiscoveryBeacon::PKT_BEACON;
    dirty.senderUid = validUid;
    std::memcpy(dirty.nickname, "\x01\x02" "Alice\x7F\t  XYZ12", 16);
    std::memcpy(dirty.ed25519Pub, pub, 32);
    dirty.uptimeSec = 42;
    Ed25519::sign(dirty.signature, priv, pub,
                  reinterpret_cast<const uint8_t*>(&dirty),
                  offsetof(DiscoveryBeacon::BeaconPacket, signature));

    TEST_ASSERT_TRUE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&dirty), sizeof(dirty), verified));
    TEST_ASSERT_EQUAL_STRING("Alice  XYZ12", verified.nickname);

    dirty.nickname[0] ^= 0x04;
    TEST_ASSERT_FALSE(DiscoveryBeacon::verify(reinterpret_cast<const uint8_t*>(&dirty), sizeof(dirty), verified));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_rfc4231_hmac_sha256_vectors);
    RUN_TEST(test_rfc6070_pbkdf2_hmac_sha256_vector);
    RUN_TEST(test_aead_seal_open_roundtrip_and_limits);
    RUN_TEST(test_aead_tamper_aad_ciphertext_tag_and_replay);
    RUN_TEST(test_ratchet_epochs_and_skip_limits);
    RUN_TEST(test_discovery_beacon_sign_verify_and_sanitize);
    return UNITY_END();
}
