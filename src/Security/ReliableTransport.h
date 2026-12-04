#pragma once

#include <Arduino.h>
#include <functional>
#include "AppEvents.h"

class ReliableTransport {
public:
    static constexpr uint8_t  MAX_CHUNKS     = 4;
    static constexpr size_t   CHUNK_DATA_MAX = 199; // 206 - 7-byte header
    static constexpr size_t   MAX_MSG_LEN    = MAX_APP_MSG_LEN; // 796 B
    static constexpr uint8_t  MAX_RETRIES    = 3;
    static constexpr uint32_t ACK_TIMEOUT_MS = 1800;
    static constexpr uint32_t RX_EXPIRE_MS   = 15000;
    static constexpr size_t   RX_SLOTS       = 2;

    enum SubType : uint8_t {
        SUB_DATA_CHUNK = 0x01,
        SUB_CHUNK_ACK  = 0x02
    };

    struct __attribute__((packed)) TransportHeader {
        uint8_t  subType;
        uint32_t msgId;
        uint8_t  chunkIdx;
        uint8_t  totalChunks;
    }; // 7 bytes

    using SendEncryptedFn = std::function<bool(uint64_t peerUid, const uint8_t* plain, size_t len)>;
    using MessageReadyFn  = std::function<void(uint64_t senderUid, uint32_t msgId,
                                               const uint8_t* data, size_t len)>;
    using DeliveryCbFn    = std::function<void(uint64_t peerUid, uint32_t msgId, bool delivered)>;

    void begin(SendEncryptedFn sendFn, MessageReadyFn rxFn, DeliveryCbFn statusFn);
    void reset();

    bool isTxBusy() const { return _tx.active; }

    bool sendMessage(uint64_t peerUid, uint32_t msgId, const uint8_t* data, size_t len);
    void onDecryptedPayload(uint64_t senderUid, const uint8_t* plain, size_t len);
    void update();
    uint32_t nextTimeoutMs() const;

private:
    struct TxState {
        bool     active = false;
        uint64_t peerUid = 0;
        uint32_t msgId = 0;
        size_t   totalLen = 0;
        uint8_t  totalChunks = 0;
        uint8_t  currentChunk = 0;
        uint8_t  retries = 0;
        uint32_t lastTxMs = 0;
        uint32_t currentTimeoutMs = ACK_TIMEOUT_MS;
        uint8_t  buf[MAX_MSG_LEN]{};
    };

    struct RxSlot {
        bool     active = false;
        uint64_t peerUid = 0;
        uint32_t msgId = 0;
        uint8_t  totalChunks = 0;
        uint8_t  receivedMask = 0;
        uint32_t lastRxMs = 0;
        uint16_t chunkLens[MAX_CHUNKS]{};
        uint8_t  chunks[MAX_CHUNKS][CHUNK_DATA_MAX]{};
    };

    struct CompletedId {
        uint64_t peerUid;
        uint32_t msgId;
    };

    SendEncryptedFn _send;
    MessageReadyFn  _onRx;
    DeliveryCbFn    _onStatus;
    TxState         _tx;
    RxSlot          _rxSlots[RX_SLOTS];
    uint8_t         _reasmBuf[MAX_MSG_LEN]{};
    CompletedId     _recentDone[8]{};
    uint8_t         _recentHead = 0;

    bool transmitCurrentChunk();
    void handleAck(uint64_t senderUid, const TransportHeader& hdr);
    void handleDataChunk(uint64_t senderUid, const TransportHeader& hdr,
                         const uint8_t* data, size_t dataLen);
    void sendAck(uint64_t peerUid, uint32_t msgId, uint8_t chunkIdx, uint8_t totalChunks);
    RxSlot* findOrAllocSlot(uint64_t peerUid, uint32_t msgId, uint8_t totalChunks);
    void clearTx();
    bool isDuplicateCompleted(uint64_t peerUid, uint32_t msgId) const;
    void recordCompleted(uint64_t peerUid, uint32_t msgId);
};
