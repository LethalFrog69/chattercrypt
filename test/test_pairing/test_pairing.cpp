#include <unity.h>
#include <Arduino.h>
#include <Preferences.h>
#include <Curve25519.h>
#include <Ed25519.h>
#include <cstring>
#include <queue>
#include <vector>
#include "PowerCryptoGuards.h"
#include "Security/ChatterCrypto.h"
#include "Security/PairingManager.h"
#include "Security/PeerKeyStore.h"

namespace {
struct MockNode {
    uint64_t       uid = 0;
    PeerKeyStore   store;
    PairingManager pm;
    uint8_t        idPriv[32]{};
    uint8_t        idPub[32]{};
    bool           sawSas = false;
    uint32_t       sasCode = 0;
    bool           sawDone = false;
    bool           doneOk  = false;
    uint64_t       doneUid = 0;
    std::queue<std::vector<uint8_t>> outbox;

    void init(uint64_t myUid, const char* pin) {
        uid = myUid;
        PowerCryptoGuards::fillHardwareRandom(idPriv, 32);
        Ed25519::derivePublicKey(idPub, idPriv);
        uint8_t dummyPriv[32]{}, dummyPub[32]{};
        TEST_ASSERT_TRUE(store.unlockWithPin(pin, dummyPriv, dummyPub));
        pm.begin(
            uid, &store, idPriv, idPub,
            [this](const uint8_t* data, size_t len) {
                outbox.emplace(data, data + len);
                return true;
            },
            [this](uint64_t /*peerUid*/, uint32_t code) {
                sawSas = true;
                sasCode = code;
            },
            [this](uint64_t peerUid, bool ok) {
                sawDone = true;
                doneOk  = ok;
                doneUid = peerUid;
            }
        );
    }
};

void pumpAir(MockNode& a, MockNode& b) {
    for (int rounds = 0; rounds < 20; rounds++) {
        bool moved = false;
        while (!a.outbox.empty()) {
            auto pkt = a.outbox.front();
            a.outbox.pop();
            b.pm.onPacketReceived(pkt.data(), pkt.size());
            moved = true;
        }
        while (!b.outbox.empty()) {
            auto pkt = b.outbox.front();
            b.outbox.pop();
            a.pm.onPacketReceived(pkt.data(), pkt.size());
            moved = true;
        }
        if (!moved) break;
    }
}
} // namespace

void setUp() {
    MockClock::setMs(20000);
    MockRng::reset(0xCAFEBABE11223344ULL);
    MockPrefs::reset();
}

void tearDown() {}

static void run_happy_handshake(bool aliceConfirmsFirst) {
    MockPrefs::reset();
    MockNode alice, bob;
    alice.init(0x0000100000000001ULL, "123456");
    bob.init(0x0000200000000002ULL,   "123456");

    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(PairingManager::State::INITIATOR_WAIT_ACK),
                          static_cast<int>(alice.pm.getState()));

    pumpAir(alice, bob);

    TEST_ASSERT_TRUE(alice.sawSas);
    TEST_ASSERT_TRUE(bob.sawSas);
    TEST_ASSERT_EQUAL_UINT32(alice.sasCode, bob.sasCode);
    TEST_ASSERT_TRUE(alice.sasCode < 1000000U);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(PairingManager::State::AWAITING_USER_SAS),
                          static_cast<int>(alice.pm.getState()));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(PairingManager::State::AWAITING_USER_SAS),
                          static_cast<int>(bob.pm.getState()));

    if (aliceConfirmsFirst) {
        alice.pm.confirmSas(true);
        pumpAir(alice, bob);
        bob.pm.confirmSas(true);
        pumpAir(alice, bob);
    } else {
        bob.pm.confirmSas(true);
        pumpAir(alice, bob);
        alice.pm.confirmSas(true);
        pumpAir(alice, bob);
    }

    TEST_ASSERT_TRUE(alice.sawDone);
    TEST_ASSERT_TRUE(alice.doneOk);
    TEST_ASSERT_EQUAL_UINT64(bob.uid, alice.doneUid);
    TEST_ASSERT_TRUE(bob.sawDone);
    TEST_ASSERT_TRUE(bob.doneOk);
    TEST_ASSERT_EQUAL_UINT64(alice.uid, bob.doneUid);

    PeerRecord recBobInAlice{}, recAliceInBob{};
    TEST_ASSERT_TRUE(alice.store.loadPeer(bob.uid, recBobInAlice));
    TEST_ASSERT_TRUE(bob.store.loadPeer(alice.uid, recAliceInBob));

    TEST_ASSERT_EQUAL_MEMORY(recBobInAlice.txChainKey, recAliceInBob.rxChainKey, 32);
    TEST_ASSERT_EQUAL_MEMORY(recBobInAlice.rxChainKey, recAliceInBob.txChainKey, 32);
    TEST_ASSERT_FALSE(std::memcmp(recBobInAlice.txChainKey, recBobInAlice.rxChainKey, 32) == 0);
    TEST_ASSERT_EQUAL_MEMORY(bob.idPub, recBobInAlice.ed25519Pub, 32);
    TEST_ASSERT_EQUAL_MEMORY(alice.idPub, recAliceInBob.ed25519Pub, 32);

    uint8_t msgKeyTx[32]{}, msgKeyRx[32]{};
    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(recBobInAlice.txChainKey, 0, 1, msgKeyTx));
    TEST_ASSERT_TRUE(ChatterCrypto::deriveMessageKeyForCounter(recAliceInBob.rxChainKey, 0, 1, msgKeyRx));
    TEST_ASSERT_EQUAL_MEMORY(msgKeyTx, msgKeyRx, 32);

    const char* text = "Post-pairing E2EE message!";
    uint8_t frame[ChatterCrypto::MAX_LORA]{};
    size_t frameLen = 0;
    TEST_ASSERT_TRUE(ChatterCrypto::sealPacket(
        msgKeyTx, alice.uid, bob.uid, 1,
        reinterpret_cast<const uint8_t*>(text), std::strlen(text), frame, &frameLen));

    ChatterCrypto::PacketHeader hdr{};
    uint8_t plain[64]{};
    size_t plainLen = 0;
    TEST_ASSERT_TRUE(ChatterCrypto::openPacket(msgKeyRx, 0, frame, frameLen, &hdr, plain, &plainLen));
    TEST_ASSERT_EQUAL_UINT32(std::strlen(text), plainLen);
    TEST_ASSERT_EQUAL_MEMORY(text, plain, plainLen);
}

static void test_committed_sas_handshake_both_orders() {
    run_happy_handshake(true);
    run_happy_handshake(false);
}

static void test_mitm_commitment_mismatch_in_reveal_rejected() {
    MockNode alice, bob;
    alice.init(0x0000100000000001ULL, "123456");
    bob.init(0x0000200000000002ULL,   "123456");

    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    auto hello = alice.outbox.front();
    alice.outbox.pop();
    bob.pm.onPacketReceived(hello.data(), hello.size());
    TEST_ASSERT_EQUAL_INT(static_cast<int>(PairingManager::State::RESPONDER_WAIT_REVEAL),
                          static_cast<int>(bob.pm.getState()));

    auto ack = bob.outbox.front();
    bob.outbox.pop();
    PairingManager::PairPacket ackPkt{};
    std::memcpy(&ackPkt, ack.data(), sizeof(ackPkt));
    alice.pm.onPacketReceived(ack.data(), ack.size());

    auto rev = alice.outbox.front();
    alice.outbox.pop();
    PairingManager::PairPacket forgedRev{};
    std::memcpy(&forgedRev, rev.data(), sizeof(forgedRev));
    TEST_ASSERT_EQUAL_UINT8(PairingManager::PAIR_REVEAL, forgedRev.type);

    uint8_t grindPriv[32]{}, grindPub[32]{};
    PowerCryptoGuards::fillHardwareRandom(grindPriv, 32);
    Curve25519::eval(grindPub, grindPriv, nullptr);
    std::memcpy(forgedRev.x25519Pub, grindPub, 32);

    uint8_t transcript[97 + 16]{};
    size_t off = 0;
    transcript[off++] = forgedRev.type;
    std::memcpy(transcript + off, &forgedRev.senderUid, 8);  off += 8;
    std::memcpy(transcript + off, &forgedRev.targetUid, 8);  off += 8;
    std::memcpy(transcript + off, forgedRev.ed25519Pub, 32); off += 32;
    std::memcpy(transcript + off, forgedRev.x25519Pub,  32); off += 32;
    std::memcpy(transcript + off, forgedRev.nonce,      16); off += 16;
    std::memcpy(transcript + off, ackPkt.nonce,         16); off += 16;
    Ed25519::sign(forgedRev.signature, alice.idPriv, alice.idPub, transcript, off);

    bob.pm.onPacketReceived(reinterpret_cast<const uint8_t*>(&forgedRev), sizeof(forgedRev));

    TEST_ASSERT_FALSE(bob.sawSas);
    TEST_ASSERT_TRUE(bob.sawDone);
    TEST_ASSERT_FALSE(bob.doneOk);
    TEST_ASSERT_FALSE(bob.outbox.empty());
    PairingManager::PairPacket abortPkt{};
    std::memcpy(&abortPkt, bob.outbox.front().data(), sizeof(abortPkt));
    TEST_ASSERT_EQUAL_UINT8(PairingManager::PAIR_ABORT, abortPkt.type);
}

static void test_forged_abort_ignored_and_signed_abort_accepted() {
    MockNode alice, bob;
    alice.init(0x0000100000000001ULL, "123456");
    bob.init(0x0000200000000002ULL,   "123456");

    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    pumpAir(alice, bob);
    TEST_ASSERT_TRUE(alice.sawSas && bob.sawSas);

    PairingManager::PairPacket fakeAbort{};
    fakeAbort.type      = PairingManager::PAIR_ABORT;
    fakeAbort.senderUid = bob.uid;
    fakeAbort.targetUid = alice.uid;
    std::memcpy(fakeAbort.ed25519Pub, bob.idPub, 32);
    std::memset(fakeAbort.signature, 0x55, 64);

    alice.pm.onPacketReceived(reinterpret_cast<const uint8_t*>(&fakeAbort), sizeof(fakeAbort));
    TEST_ASSERT_FALSE(alice.sawDone);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(PairingManager::State::AWAITING_USER_SAS),
                          static_cast<int>(alice.pm.getState()));

    bob.pm.confirmSas(false);
    pumpAir(alice, bob);
    TEST_ASSERT_TRUE(bob.sawDone && !bob.doneOk);
    TEST_ASSERT_TRUE(alice.sawDone && !alice.doneOk);
}

static void test_pinned_identity_key_conflict_blocked() {
    MockNode alice, bob, eve;
    alice.init(0x0000100000000001ULL, "123456");
    bob.init(0x0000200000000002ULL,   "123456");

    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    pumpAir(alice, bob);
    alice.pm.confirmSas(true);
    bob.pm.confirmSas(true);
    pumpAir(alice, bob);
    TEST_ASSERT_TRUE(alice.doneOk && bob.doneOk);

    eve.init(bob.uid, "123456");
    alice.sawSas = alice.sawDone = false;

    TEST_ASSERT_TRUE(eve.pm.startPairing(alice.uid));
    auto eveHello = eve.outbox.front();
    eve.outbox.pop();
    alice.pm.onPacketReceived(eveHello.data(), eveHello.size());
    TEST_ASSERT_EQUAL_INT(static_cast<int>(PairingManager::State::IDLE),
                          static_cast<int>(alice.pm.getState()));
    TEST_ASSERT_TRUE(alice.outbox.empty());

    eve.pm.reset();
    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    auto aliceHello = alice.outbox.front();
    alice.outbox.pop();
    eve.pm.onPacketReceived(aliceHello.data(), aliceHello.size());
    TEST_ASSERT_FALSE(eve.outbox.empty());
    auto eveAck = eve.outbox.front();
    eve.outbox.pop();
    alice.pm.onPacketReceived(eveAck.data(), eveAck.size());
    TEST_ASSERT_TRUE(alice.sawDone && !alice.doneOk);
    TEST_ASSERT_FALSE(alice.sawSas);

    PeerRecord pinned{};
    TEST_ASSERT_TRUE(alice.store.loadPeer(bob.uid, pinned));
    TEST_ASSERT_EQUAL_MEMORY(bob.idPub, pinned.ed25519Pub, 32);
}

static void test_handshake_step_and_sas_timeouts() {
    MockNode alice, bob;
    alice.init(0x0000100000000001ULL, "123456");
    bob.init(0x0000200000000002ULL,   "123456");

    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    MockClock::advanceMs(12000);
    alice.pm.update();
    TEST_ASSERT_FALSE(alice.sawDone);
    MockClock::advanceMs(1);
    alice.pm.update();
    TEST_ASSERT_TRUE(alice.sawDone && !alice.doneOk);

    alice.sawSas = alice.sawDone = false;
    bob.sawSas   = bob.sawDone   = false;
    while (!alice.outbox.empty()) alice.outbox.pop();
    while (!bob.outbox.empty()) bob.outbox.pop();

    alice.pm.setTimeoutMs(5000);
    TEST_ASSERT_TRUE(alice.pm.startPairing(bob.uid));
    pumpAir(alice, bob);
    TEST_ASSERT_TRUE(alice.sawSas);

    MockClock::advanceMs(15000);
    alice.pm.update();
    TEST_ASSERT_FALSE(alice.sawDone);
    MockClock::advanceMs(1);
    alice.pm.update();
    TEST_ASSERT_TRUE(alice.sawDone && !alice.doneOk);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_committed_sas_handshake_both_orders);
    RUN_TEST(test_mitm_commitment_mismatch_in_reveal_rejected);
    RUN_TEST(test_forged_abort_ignored_and_signed_abort_accepted);
    RUN_TEST(test_pinned_identity_key_conflict_blocked);
    RUN_TEST(test_handshake_step_and_sas_timeouts);
    return UNITY_END();
}
