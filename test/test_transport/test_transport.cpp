#include <unity.h>
#include <Arduino.h>
#include <cstring>
#include <queue>
#include <string>
#include <vector>
#include "PowerCryptoGuards.h"
#include "Security/ReliableTransport.h"

namespace {
struct WirePkt {
    uint64_t from;
    uint64_t to;
    std::vector<uint8_t> payload;
};

struct Endpoint {
    uint64_t uid = 0;
    ReliableTransport tx;
    std::vector<std::string> rxMessages;
    std::vector<uint32_t>    rxIds;
    std::vector<std::pair<uint32_t, bool>> statuses;
    std::queue<WirePkt>* air = nullptr;

    void init(uint64_t myUid, std::queue<WirePkt>* wire) {
        uid = myUid;
        air = wire;
        tx.begin(
            [this](uint64_t peerUid, const uint8_t* plain, size_t len) {
                air->push({uid, peerUid, std::vector<uint8_t>(plain, plain + len)});
                return true;
            },
            [this](uint64_t /*senderUid*/, uint32_t msgId, const uint8_t* data, size_t len) {
                rxIds.push_back(msgId);
                rxMessages.emplace_back(reinterpret_cast<const char*>(data), len);
            },
            [this](uint64_t /*peerUid*/, uint32_t msgId, bool delivered) {
                statuses.emplace_back(msgId, delivered);
            }
        );
    }
};

void deliverAll(Endpoint& a, Endpoint& b, std::queue<WirePkt>& air, int dropIndex = -1) {
    int pktNum = 0;
    while (!air.empty()) {
        auto p = air.front();
        air.pop();
        if (pktNum++ == dropIndex) continue;
        if (p.to == a.uid) a.tx.onDecryptedPayload(p.from, p.payload.data(), p.payload.size());
        else if (p.to == b.uid) b.tx.onDecryptedPayload(p.from, p.payload.data(), p.payload.size());
    }
}
} // namespace

void setUp() {
    MockClock::setMs(1000);
    MockRng::reset(0x778899AABBCCDDEEULL);
}

void tearDown() {}

static void test_single_and_max_four_chunk_delivery() {
    std::queue<WirePkt> air;
    Endpoint a, b;
    a.init(0x0000000000000001ULL, &air);
    b.init(0x0000000000000002ULL, &air);

    uint8_t dummy[1] = {'x'};
    TEST_ASSERT_FALSE(a.tx.sendMessage(b.uid, 1, dummy, 0));
    uint8_t tooBig[ReliableTransport::MAX_MSG_LEN + 1]{};
    TEST_ASSERT_FALSE(a.tx.sendMessage(b.uid, 1, tooBig, sizeof(tooBig)));

    const char* shortMsg = "Hello ChatterCrypt!";
    TEST_ASSERT_TRUE(a.tx.sendMessage(b.uid, 101,
                                      reinterpret_cast<const uint8_t*>(shortMsg),
                                      std::strlen(shortMsg)));
    TEST_ASSERT_TRUE(a.tx.isTxBusy());
    TEST_ASSERT_FALSE(a.tx.sendMessage(b.uid, 102, dummy, 1));

    deliverAll(a, b, air);
    TEST_ASSERT_FALSE(a.tx.isTxBusy());
    TEST_ASSERT_EQUAL_UINT32(1, b.rxMessages.size());
    TEST_ASSERT_EQUAL_STRING(shortMsg, b.rxMessages[0].c_str());
    TEST_ASSERT_EQUAL_UINT32(1, a.statuses.size());
    TEST_ASSERT_TRUE(a.statuses[0].second);

    std::string bigMsg(ReliableTransport::MAX_MSG_LEN, 'A');
    for (size_t i = 0; i < bigMsg.size(); i++) bigMsg[i] = static_cast<char>('A' + (i % 26));
    TEST_ASSERT_TRUE(a.tx.sendMessage(b.uid, 102,
                                      reinterpret_cast<const uint8_t*>(bigMsg.data()),
                                      bigMsg.size()));
    deliverAll(a, b, air);
    TEST_ASSERT_EQUAL_UINT32(2, b.rxMessages.size());
    TEST_ASSERT_EQUAL_UINT32(ReliableTransport::MAX_MSG_LEN, b.rxMessages[1].size());
    TEST_ASSERT_EQUAL_MEMORY(bigMsg.data(), b.rxMessages[1].data(), bigMsg.size());
    TEST_ASSERT_EQUAL_UINT32(2, a.statuses.size());
    TEST_ASSERT_TRUE(a.statuses[1].second);
}

static void test_dropped_chunk_and_dropped_ack_retry_and_dedup() {
    std::queue<WirePkt> air;
    Endpoint a, b;
    a.init(0x0000000000000001ULL, &air);
    b.init(0x0000000000000002ULL, &air);

    const char* msg = "Retry me safely";
    TEST_ASSERT_TRUE(a.tx.sendMessage(b.uid, 200,
                                      reinterpret_cast<const uint8_t*>(msg), std::strlen(msg)));

    deliverAll(a, b, air, 1);
    TEST_ASSERT_EQUAL_UINT32(1, b.rxMessages.size());
    TEST_ASSERT_TRUE(a.tx.isTxBusy());
    TEST_ASSERT_EQUAL_UINT32(0, a.statuses.size());

    TEST_ASSERT_EQUAL_UINT32(ReliableTransport::ACK_TIMEOUT_MS, a.tx.nextTimeoutMs());
    MockClock::advanceMs(ReliableTransport::ACK_TIMEOUT_MS);
    a.tx.update();
    deliverAll(a, b, air);

    TEST_ASSERT_FALSE(a.tx.isTxBusy());
    TEST_ASSERT_EQUAL_UINT32(1, b.rxMessages.size());
    TEST_ASSERT_EQUAL_UINT32(1, a.statuses.size());
    TEST_ASSERT_TRUE(a.statuses[0].second);
}

static void test_max_retries_failure_and_rx_slot_expiry() {
    std::queue<WirePkt> air;
    Endpoint a, b;
    a.init(0x0000000000000001ULL, &air);
    b.init(0x0000000000000002ULL, &air);

    const char* msg = "Into the void";
    TEST_ASSERT_TRUE(a.tx.sendMessage(b.uid, 300,
                                      reinterpret_cast<const uint8_t*>(msg), std::strlen(msg)));
    for (uint8_t r = 0; r <= ReliableTransport::MAX_RETRIES; r++) {
        while (!air.empty()) air.pop();
        MockClock::advanceMs(ReliableTransport::ACK_TIMEOUT_MS + 500);
        a.tx.update();
    }
    TEST_ASSERT_FALSE(a.tx.isTxBusy());
    TEST_ASSERT_EQUAL_UINT32(1, a.statuses.size());
    TEST_ASSERT_EQUAL_UINT32(300, a.statuses[0].first);
    TEST_ASSERT_FALSE(a.statuses[0].second);

    std::string twoChunk(ReliableTransport::CHUNK_DATA_MAX + 10, 'Z');
    TEST_ASSERT_TRUE(a.tx.sendMessage(b.uid, 301,
                                      reinterpret_cast<const uint8_t*>(twoChunk.data()),
                                      twoChunk.size()));
    auto chunk0 = air.front();
    air.pop();
    b.tx.onDecryptedPayload(chunk0.from, chunk0.payload.data(), chunk0.payload.size());
    while (!air.empty()) air.pop();
    TEST_ASSERT_EQUAL_UINT32(ReliableTransport::RX_EXPIRE_MS, b.tx.nextTimeoutMs());

    MockClock::advanceMs(ReliableTransport::RX_EXPIRE_MS);
    b.tx.update();
    TEST_ASSERT_EQUAL_UINT32(0, b.tx.nextTimeoutMs());

    a.tx.reset();
    TEST_ASSERT_FALSE(a.tx.isTxBusy());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_single_and_max_four_chunk_delivery);
    RUN_TEST(test_dropped_chunk_and_dropped_ack_retry_and_dedup);
    RUN_TEST(test_max_retries_failure_and_rx_slot_expiry);
    return UNITY_END();
}
