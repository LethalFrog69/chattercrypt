#include <unity.h>
#include <Arduino.h>
#include <ChaChaPoly.h>
#include <Ed25519.h>
#include <Preferences.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <cstring>
#include "PowerCryptoGuards.h"
#include "Security/PeerKeyStore.h"

void setUp() {
    MockClock::setMs(10000);
    MockRng::reset(0x55AA112233445566ULL);
    MockPrefs::reset();
}

void tearDown() {}

static void test_uid_validation_and_pin_policy() {
    TEST_ASSERT_FALSE(PeerKeyStore::isValidUid(0));
    TEST_ASSERT_FALSE(PeerKeyStore::isValidUid(1ULL << 48));
    TEST_ASSERT_FALSE(PeerKeyStore::isValidUid(0xFFFF000000000001ULL));
    TEST_ASSERT_TRUE(PeerKeyStore::isValidUid(1));
    TEST_ASSERT_TRUE(PeerKeyStore::isValidUid(0x0000FFFFFFFFFFFFULL));

    PeerKeyStore ks;
    uint8_t priv[32]{}, pub[32]{};
    TEST_ASSERT_FALSE(ks.unlockWithPin(nullptr, priv, pub));
    TEST_ASSERT_FALSE(ks.unlockWithPin("12345", priv, pub));
    TEST_ASSERT_FALSE(ks.unlockWithPin("12345a", priv, pub));
    TEST_ASSERT_FALSE(ks.isUnlocked());
}

static void test_provision_unlock_lock_and_storage_key() {
    PeerKeyStore ks;
    uint8_t priv1[32]{}, pub1[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("654321", priv1, pub1));
    TEST_ASSERT_TRUE(ks.isUnlocked());

    uint8_t skey1[32]{};
    TEST_ASSERT_TRUE(ks.deriveStorageKey(priv1, skey1));

    ks.lock();
    TEST_ASSERT_FALSE(ks.isUnlocked());
    uint8_t skeyLocked[32]{};
    TEST_ASSERT_FALSE(ks.deriveStorageKey(priv1, skeyLocked));

    uint8_t priv2[32]{}, pub2[32]{}, skey2[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("654321", priv2, pub2));
    TEST_ASSERT_EQUAL_MEMORY(priv1, priv2, 32);
    TEST_ASSERT_EQUAL_MEMORY(pub1, pub2, 32);
    TEST_ASSERT_TRUE(ks.deriveStorageKey(priv2, skey2));
    TEST_ASSERT_EQUAL_MEMORY(skey1, skey2, 32);
}

static void test_pin_persistent_exponential_backoff_and_reboot() {
    PeerKeyStore ks;
    uint8_t priv[32]{}, pub[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("112233", priv, pub));
    ks.lock();

    const uint32_t expectedWaits[] = { 0, 0, 5, 15, 30, 60, 120, 300, 300 };
    for (size_t i = 0; i < sizeof(expectedWaits) / sizeof(expectedWaits[0]); i++) {
        uint32_t waitSec = 999;
        TEST_ASSERT_FALSE(ks.unlockWithPin("999999", priv, pub, &waitSec));
        TEST_ASSERT_EQUAL_UINT32(expectedWaits[i], waitSec);

        if (waitSec > 0) {
            uint32_t rem = 0;
            TEST_ASSERT_FALSE(ks.unlockWithPin("112233", priv, pub, &rem));
            TEST_ASSERT_TRUE(rem > 0 && rem <= waitSec);

            if (i == 2) {
                PeerKeyStore rebooted;
                TEST_ASSERT_EQUAL_UINT32(5, rebooted.remainingLockoutSec());
                TEST_ASSERT_FALSE(rebooted.unlockWithPin("112233", priv, pub, &rem));
                TEST_ASSERT_TRUE(rem > 0);
            }

            MockClock::advanceMs(waitSec * 1000UL + 10);
            TEST_ASSERT_EQUAL_UINT32(0, ks.remainingLockoutSec());
        }
    }

    uint32_t waitSec = 999;
    TEST_ASSERT_TRUE(ks.unlockWithPin("112233", priv, pub, &waitSec));
    TEST_ASSERT_EQUAL_UINT32(0, waitSec);

    PeerKeyStore afterReset;
    TEST_ASSERT_EQUAL_UINT32(0, afterReset.remainingLockoutSec());
}

static void test_sealed_peer_storage_aad_tamper_and_counter_stride() {
    PeerKeyStore ks;
    uint8_t priv[32]{}, pub[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("246810", priv, pub));

    const uint64_t peerA = 0x0000112233445566ULL;
    const uint64_t peerB = 0x0000665544332211ULL;

    PeerRecord rec{};
    std::memset(rec.txChainKey, 0x11, 32);
    std::memset(rec.rxChainKey, 0x22, 32);
    std::memset(rec.ed25519Pub, 0x33, 32);
    rec.txEpoch          = 1;
    rec.rxEpoch          = 2;
    rec.txCounter        = 35;
    rec.txPersistedLimit = 64;
    rec.rxCounter        = 70;
    rec.verified         = 1;

    TEST_ASSERT_FALSE(ks.savePeer(0, rec));
    TEST_ASSERT_FALSE(ks.savePeer(1ULL << 48, rec));

    TEST_ASSERT_TRUE(ks.savePeer(peerA, rec));
    PeerRecord loaded{};
    TEST_ASSERT_TRUE(ks.loadPeer(peerA, loaded));
    TEST_ASSERT_EQUAL_MEMORY(rec.txChainKey, loaded.txChainKey, 32);
    TEST_ASSERT_EQUAL_MEMORY(rec.rxChainKey, loaded.rxChainKey, 32);
    TEST_ASSERT_EQUAL_MEMORY(rec.ed25519Pub, loaded.ed25519Pub, 32);
    TEST_ASSERT_EQUAL_UINT32(64, loaded.txCounter);
    TEST_ASSERT_EQUAL_UINT32(70, loaded.rxCounter);
    TEST_ASSERT_EQUAL_UINT8(1, loaded.verified);

    ks.registerPeerInIndex(peerA);
    ks.registerPeerInIndex(peerA);
    auto list = ks.listSavedPeers();
    TEST_ASSERT_EQUAL_UINT32(1, list.size());
    TEST_ASSERT_EQUAL_UINT64(peerA, list[0]);

    TEST_ASSERT_TRUE(ks.savePeerName(peerA, "Alice"));
    char nameBuf[16]{};
    TEST_ASSERT_TRUE(ks.loadPeerName(peerA, nameBuf, sizeof(nameBuf)));
    TEST_ASSERT_EQUAL_STRING("Alice", nameBuf);

    auto* blobA = MockPrefs::rawBlob(PeerKeyStore::NS_PEERS, "p_112233445566");
    TEST_ASSERT_NOT_NULL(blobA);
    MockPrefs::instance().blobs[PeerKeyStore::NS_PEERS]["p_665544332211"] = *blobA;
    PeerRecord swapped{};
    TEST_ASSERT_FALSE(ks.loadPeer(peerB, swapped));

    (*blobA)[blobA->size() - 1] ^= 0x01;
    std::memset(&loaded, 0xAA, sizeof(loaded));
    TEST_ASSERT_FALSE(ks.loadPeer(peerA, loaded));
    PeerRecord zeros{};
    TEST_ASSERT_EQUAL_MEMORY(&zeros, &loaded, sizeof(PeerRecord));

    ks.lock();
    TEST_ASSERT_FALSE(ks.savePeer(peerA, rec));
    TEST_ASSERT_FALSE(ks.loadPeer(peerA, loaded));
    TEST_ASSERT_EQUAL_UINT32(0, ks.listSavedPeers().size());
}

static void test_envelope_dek_provision_and_change_pin() {
    PeerKeyStore ks;
    uint8_t priv1[32]{}, pub1[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("123456", priv1, pub1));

    auto* wrapBefore = MockPrefs::rawBlob(PeerKeyStore::NS_IDENTITY, "dek_wrap");
    TEST_ASSERT_NOT_NULL(wrapBefore);
    TEST_ASSERT_EQUAL_UINT32(sizeof(WrappedDekBlob), wrapBefore->size());
    std::vector<uint8_t> wrapSnapshot = *wrapBefore;

    uint8_t skey1[32]{};
    TEST_ASSERT_TRUE(ks.deriveStorageKey(priv1, skey1));

    const uint64_t peerA = 0x0000112233445566ULL;
    PeerRecord rec{};
    std::memset(rec.txChainKey, 0xAA, 32);
    std::memset(rec.rxChainKey, 0xBB, 32);
    std::memset(rec.ed25519Pub, 0xCC, 32);
    rec.txCounter        = 5;
    rec.txPersistedLimit = 32;
    rec.verified         = 1;
    TEST_ASSERT_TRUE(ks.savePeer(peerA, rec));

    // Change PIN atomically re-wraps Master DEK under new salt/KEK
    uint32_t waitSec = 999;
    TEST_ASSERT_TRUE(ks.changePin("123456", "654321", &waitSec));
    TEST_ASSERT_EQUAL_UINT32(0, waitSec);

    auto* wrapAfter = MockPrefs::rawBlob(PeerKeyStore::NS_IDENTITY, "dek_wrap");
    TEST_ASSERT_NOT_NULL(wrapAfter);
    TEST_ASSERT_EQUAL_UINT32(sizeof(WrappedDekBlob), wrapAfter->size());
    TEST_ASSERT_FALSE(*wrapAfter == wrapSnapshot);

    // Old PIN must fail after lock; new PIN unlocks identical identity, storage key, and peer
    ks.lock();
    uint8_t privBad[32]{}, pubBad[32]{};
    TEST_ASSERT_FALSE(ks.unlockWithPin("123456", privBad, pubBad));

    uint8_t priv2[32]{}, pub2[32]{}, skey2[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("654321", priv2, pub2));
    TEST_ASSERT_EQUAL_MEMORY(priv1, priv2, 32);
    TEST_ASSERT_EQUAL_MEMORY(pub1, pub2, 32);
    TEST_ASSERT_TRUE(ks.deriveStorageKey(priv2, skey2));
    TEST_ASSERT_EQUAL_MEMORY(skey1, skey2, 32);

    PeerRecord loaded{};
    TEST_ASSERT_TRUE(ks.loadPeer(peerA, loaded));
    TEST_ASSERT_EQUAL_MEMORY(rec.txChainKey, loaded.txChainKey, 32);
    TEST_ASSERT_EQUAL_MEMORY(rec.rxChainKey, loaded.rxChainKey, 32);
    TEST_ASSERT_EQUAL_MEMORY(rec.ed25519Pub, loaded.ed25519Pub, 32);
    TEST_ASSERT_EQUAL_UINT32(32, loaded.txCounter);
}

static void test_change_pin_validation_locked_and_wrong_current_backoff() {
    PeerKeyStore ks;
    TEST_ASSERT_FALSE(ks.changePin("123456", "654321"));

    uint8_t priv[32]{}, pub[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin("123456", priv, pub));

    TEST_ASSERT_FALSE(ks.changePin("123456", "12345"));
    TEST_ASSERT_FALSE(ks.changePin("123456", "12345a"));
    TEST_ASSERT_FALSE(ks.changePin("12345",  "654321"));

    // 3 wrong current PIN attempts trigger 5s backoff and block valid changePin until expired
    uint32_t waitSec = 999;
    TEST_ASSERT_FALSE(ks.changePin("999999", "654321", &waitSec));
    TEST_ASSERT_EQUAL_UINT32(0, waitSec);
    TEST_ASSERT_FALSE(ks.changePin("999999", "654321", &waitSec));
    TEST_ASSERT_EQUAL_UINT32(0, waitSec);
    TEST_ASSERT_FALSE(ks.changePin("999999", "654321", &waitSec));
    TEST_ASSERT_EQUAL_UINT32(5, waitSec);

    uint32_t rem = 0;
    TEST_ASSERT_FALSE(ks.changePin("123456", "654321", &rem));
    TEST_ASSERT_TRUE(rem > 0 && rem <= 5);

    MockClock::advanceMs(5010);
    TEST_ASSERT_TRUE(ks.changePin("123456", "654321", &waitSec));
    TEST_ASSERT_EQUAL_UINT32(0, waitSec);

    PeerKeyStore rebooted;
    TEST_ASSERT_EQUAL_UINT32(0, rebooted.remainingLockoutSec());
}

static void test_legacy_v1_0_0_auto_migration_and_change_pin() {
    // Hand-craft a legacy v1.0.0 NVS layout (salt + priv_enc + SealedPeerBlob, no dek_wrap)
    const char* legacyPin = "778899";
    uint8_t salt[16]{};
    uint8_t legacyIdPriv[32]{}, legacyIdPub[32]{};
    PowerCryptoGuards::fillHardwareRandom(salt, sizeof(salt));
    PowerCryptoGuards::fillHardwareRandom(legacyIdPriv, sizeof(legacyIdPriv));
    Ed25519::derivePublicKey(legacyIdPub, legacyIdPriv);

    uint8_t legacyKek[32]{};
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, md, 1);
    TEST_ASSERT_EQUAL_INT(0, mbedtls_pkcs5_pbkdf2_hmac(
        &ctx, reinterpret_cast<const unsigned char*>(legacyPin), std::strlen(legacyPin),
        salt, sizeof(salt), PeerKeyStore::PBKDF2_ITERS, sizeof(legacyKek), legacyKek));
    mbedtls_md_free(&ctx);

    uint8_t privBlob[60]{};
    PowerCryptoGuards::fillHardwareRandom(privBlob, 12);
    {
        ChaChaPoly aead;
        aead.setKey(legacyKek, 32);
        aead.setIV(privBlob, 12);
        aead.addAuthData(salt, sizeof(salt));
        aead.encrypt(privBlob + 12, legacyIdPriv, 32);
        aead.computeTag(privBlob + 44, 16);
        aead.clear();
    }

    const uint64_t peerA = 0x0000123456789ABCULL;
    PeerRecord rec{};
    std::memset(rec.txChainKey, 0x5A, 32);
    std::memset(rec.rxChainKey, 0xA5, 32);
    std::memset(rec.ed25519Pub, 0x3C, 32);
    rec.txCounter        = 12;
    rec.txPersistedLimit = 32;
    rec.verified         = 1;

    SealedPeerBlob peerBlob{};
    PowerCryptoGuards::fillHardwareRandom(peerBlob.nonce, sizeof(peerBlob.nonce));
    {
        ChaChaPoly aead;
        aead.setKey(legacyKek, 32);
        aead.setIV(peerBlob.nonce, sizeof(peerBlob.nonce));
        aead.addAuthData(&peerA, sizeof(peerA));
        aead.encrypt(peerBlob.cipher, reinterpret_cast<const uint8_t*>(&rec), sizeof(PeerRecord));
        aead.computeTag(peerBlob.tag, sizeof(peerBlob.tag));
        aead.clear();
    }

    Preferences prefs;
    TEST_ASSERT_TRUE(prefs.begin(PeerKeyStore::NS_IDENTITY, false));
    prefs.putBytes("salt", salt, sizeof(salt));
    prefs.putBytes("priv_enc", privBlob, sizeof(privBlob));
    prefs.end();

    TEST_ASSERT_TRUE(prefs.begin(PeerKeyStore::NS_PEERS, false));
    prefs.putBytes("p_123456789abc", &peerBlob, sizeof(peerBlob));
    prefs.end();

    // First unlock auto-migrates to dek_wrap while keeping identity and peers intact
    PeerKeyStore ks;
    uint8_t outPriv[32]{}, outPub[32]{};
    TEST_ASSERT_TRUE(ks.unlockWithPin(legacyPin, outPriv, outPub));
    TEST_ASSERT_EQUAL_MEMORY(legacyIdPriv, outPriv, 32);
    TEST_ASSERT_EQUAL_MEMORY(legacyIdPub, outPub, 32);
    TEST_ASSERT_NOT_NULL(MockPrefs::rawBlob(PeerKeyStore::NS_IDENTITY, "dek_wrap"));

    PeerRecord loaded{};
    TEST_ASSERT_TRUE(ks.loadPeer(peerA, loaded));
    TEST_ASSERT_EQUAL_MEMORY(rec.txChainKey, loaded.txChainKey, 32);

    // Changing PIN after auto-migration works seamlessly
    TEST_ASSERT_TRUE(ks.changePin(legacyPin, "112233"));
    ks.lock();

    uint8_t outPriv2[32]{}, outPub2[32]{};
    TEST_ASSERT_FALSE(ks.unlockWithPin(legacyPin, outPriv2, outPub2));
    TEST_ASSERT_TRUE(ks.unlockWithPin("112233", outPriv2, outPub2));
    TEST_ASSERT_EQUAL_MEMORY(legacyIdPriv, outPriv2, 32);
    TEST_ASSERT_EQUAL_MEMORY(legacyIdPub, outPub2, 32);

    PeerRecord loaded2{};
    TEST_ASSERT_TRUE(ks.loadPeer(peerA, loaded2));
    TEST_ASSERT_EQUAL_MEMORY(rec.rxChainKey, loaded2.rxChainKey, 32);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_uid_validation_and_pin_policy);
    RUN_TEST(test_provision_unlock_lock_and_storage_key);
    RUN_TEST(test_pin_persistent_exponential_backoff_and_reboot);
    RUN_TEST(test_sealed_peer_storage_aad_tamper_and_counter_stride);
    RUN_TEST(test_envelope_dek_provision_and_change_pin);
    RUN_TEST(test_change_pin_validation_locked_and_wrong_current_backoff);
    RUN_TEST(test_legacy_v1_0_0_auto_migration_and_change_pin);
    return UNITY_END();
}
