#include <unity.h>
#include <Arduino.h>
#include <Preferences.h>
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

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_uid_validation_and_pin_policy);
    RUN_TEST(test_provision_unlock_lock_and_storage_key);
    RUN_TEST(test_pin_persistent_exponential_backoff_and_reboot);
    RUN_TEST(test_sealed_peer_storage_aad_tamper_and_counter_stride);
    return UNITY_END();
}
