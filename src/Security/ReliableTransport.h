#pragma once

#include <Arduino.h>
#include <functional>
#include <esp_system.h>
#include <mbedtls/platform_util.h>
#include "AppEvents.h"

class ReliableTransport {
public:
    static constexpr uint8_t  MAX_CHUNKS      = 4;
    static constexpr size_t   CHUNK_DATA_MAX  = 199; // 206 - 7-byte header
    static constexpr size_t   MAX_MSG_LEN     = MAX_APP_MSG_LEN; // 796 B
    static constexpr uint8_t  MAX_RETRIES     = 3;
    static constexpr uint32_t ACK_TIMEOUT_MS  = 1800;
    static constexpr uint32_t RX_EXPIRE_MS    = 15000;
    static constexpr size_t   RX_SLOTS        = 2;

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

    void begin(SendEncryptedFn sendFn, MessageReadyFn rxFn, DeliveryCbFn statusFn) {
        _send     = sendFn;
        _onRx     = rxFn;
        _onStatus = statusFn;
        reset();
    }

    void reset() {
        mbedtls_platform_zeroize(&_tx, sizeof(_tx));
        mbedtls_platform_zeroize(_rxSlots, sizeof(_rxSlots));
        mbedtls_platform_zeroize(_reasmBuf, sizeof(_reasmBuf));
        _tx = TxState{};
        for (auto& s : _rxSlots) s = RxSlot{};
    }

    bool isTxBusy() const { return _tx.active; }

    bool sendMessage(uint64_t peerUid, uint32_t msgId, const uint8_t* data, size_t len) {
        if (_tx.active || len == 0 || len > MAX_MSG_LEN) return false;

        _tx.active       = true;
        _tx.peerUid      = peerUid;
        _tx.msgId        = msgId;
        _tx.totalLen     = len;
        _tx.totalChunks  = static_cast<uint8_t>((len + CHUNK_DATA_MAX - 1) / CHUNK_DATA_MAX);
        _tx.currentChunk = 0;
        _tx.retries      = 0;
        memcpy(_tx.buf, data, len);

        return transmitCurrentChunk();
    }

    void onDecryptedPayload(uint64_t senderUid, const uint8_t* plain, size_t len) {
        if (len < sizeof(TransportHeader)) return;

        TransportHeader hdr{};
        memcpy(&hdr, plain, sizeof(TransportHeader));

        if (hdr.subType == SUB_CHUNK_ACK) {
            handleAck(senderUid, hdr);
        } else if (hdr.subType == SUB_DATA_CHUNK) {
            handleDataChunk(senderUid, hdr,
                            plain + sizeof(TransportHeader),
                            len - sizeof(TransportHeader));
        }
    }

    void update() {
        const uint32_t now = millis();

        if (_tx.active && (now - _tx.lastTxMs >= _tx.currentTimeoutMs)) {
            if (_tx.retries < MAX_RETRIES) {
                _tx.retries++;
                transmitCurrentChunk();
            } else {
                uint64_t peer = _tx.peerUid;
                uint32_t id   = _tx.msgId;
                clearTx();
                if (_onStatus) _onStatus(peer, id, false);
            }
        }

        for (auto& slot : _rxSlots) {
            if (slot.active && (now - slot.lastRxMs >= RX_EXPIRE_MS)) {
                slot = RxSlot{};
            }
        }
    }

    uint32_t nextTimeoutMs() const {
        const uint32_t now = millis();
        uint32_t soonest = 0;

        if (_tx.active) {
            uint32_t elapsed = now - _tx.lastTxMs;
            soonest = (elapsed >= _tx.currentTimeoutMs) ? 1 : (_tx.currentTimeoutMs - elapsed);
        }

        for (const auto& slot : _rxSlots) {
            if (!slot.active) continue;
            uint32_t elapsed = now - slot.lastRxMs;
            uint32_t rem = (elapsed >= RX_EXPIRE_MS) ? 1 : (RX_EXPIRE_MS - elapsed);
            if (soonest == 0 || rem < soonest) soonest = rem;
        }
        return soonest;
    }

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

    SendEncryptedFn _send;
    MessageReadyFn  _onRx;
    DeliveryCbFn    _onStatus;
    TxState         _tx;
    RxSlot          _rxSlots[RX_SLOTS];
    uint8_t         _reasmBuf[MAX_MSG_LEN]{};

    bool transmitCurrentChunk() {
        const size_t offset   = _tx.currentChunk * CHUNK_DATA_MAX;
        const size_t chunkLen = min<size_t>(CHUNK_DATA_MAX, _tx.totalLen - offset);

        uint8_t pkt[sizeof(TransportHeader) + CHUNK_DATA_MAX];
        TransportHeader hdr{};
        hdr.subType     = SUB_DATA_CHUNK;
        hdr.msgId       = _tx.msgId;
        hdr.chunkIdx    = _tx.currentChunk;
        hdr.totalChunks = _tx.totalChunks;

        memcpy(pkt, &hdr, sizeof(hdr));
        memcpy(pkt + sizeof(hdr), _tx.buf + offset, chunkLen);

        _tx.lastTxMs = millis();
        _tx.currentTimeoutMs = ACK_TIMEOUT_MS + (_tx.retries > 0 ? (esp_random() % 400) : 0);

        return _send(_tx.peerUid, pkt, sizeof(hdr) + chunkLen);
    }

    void handleAck(uint64_t senderUid, const TransportHeader& hdr) {
        if (!_tx.active || senderUid != _tx.peerUid || hdr.msgId != _tx.msgId) return;
        if (hdr.chunkIdx != _tx.currentChunk) return;

        _tx.currentChunk++;
        _tx.retries = 0;

        if (_tx.currentChunk >= _tx.totalChunks) {
            uint64_t peer = _tx.peerUid;
            uint32_t id   = _tx.msgId;
            clearTx();
            if (_onStatus) _onStatus(peer, id, true);
        } else {
            transmitCurrentChunk();
        }
    }

    void handleDataChunk(uint64_t senderUid, const TransportHeader& hdr,
                         const uint8_t* data, size_t dataLen) {
        if (hdr.totalChunks == 0 || hdr.totalChunks > MAX_CHUNKS) return;
        if (hdr.chunkIdx >= hdr.totalChunks || dataLen > CHUNK_DATA_MAX) return;

        sendAck(senderUid, hdr.msgId, hdr.chunkIdx, hdr.totalChunks);

        if (hdr.totalChunks == 1) {
            if (isDuplicateCompleted(senderUid, hdr.msgId)) return;
            recordCompleted(senderUid, hdr.msgId);
            if (_onRx) _onRx(senderUid, hdr.msgId, data, dataLen);
            return;
        }

        if (isDuplicateCompleted(senderUid, hdr.msgId)) return;

        RxSlot* slot = findOrAllocSlot(senderUid, hdr.msgId, hdr.totalChunks);
        if (!slot) return;

        slot->lastRxMs = millis();
        if (!(slot->receivedMask & (1u << hdr.chunkIdx))) {
            memcpy(slot->chunks[hdr.chunkIdx], data, dataLen);
            slot->chunkLens[hdr.chunkIdx] = static_cast<uint16_t>(dataLen);
            slot->receivedMask |= (1u << hdr.chunkIdx);
        }

        const uint8_t fullMask = static_cast<uint8_t>((1u << slot->totalChunks) - 1u);
        if (slot->receivedMask == fullMask) {
            size_t total = 0;
            for (uint8_t i = 0; i < slot->totalChunks; i++) {
                memcpy(_reasmBuf + total, slot->chunks[i], slot->chunkLens[i]);
                total += slot->chunkLens[i];
            }
            recordCompleted(senderUid, hdr.msgId);
            *slot = RxSlot{};

            if (_onRx) _onRx(senderUid, hdr.msgId, _reasmBuf, total);
            memset(_reasmBuf, 0, sizeof(_reasmBuf));
        }
    }

    void sendAck(uint64_t peerUid, uint32_t msgId, uint8_t chunkIdx, uint8_t totalChunks) {
        vTaskDelay(pdMS_TO_TICKS(35));
        TransportHeader ack{};
        ack.subType     = SUB_CHUNK_ACK;
        ack.msgId       = msgId;
        ack.chunkIdx    = chunkIdx;
        ack.totalChunks = totalChunks;
        _send(peerUid, reinterpret_cast<const uint8_t*>(&ack), sizeof(ack));
    }

    RxSlot* findOrAllocSlot(uint64_t peerUid, uint32_t msgId, uint8_t totalChunks) {
        RxSlot* freeSlot   = nullptr;
        RxSlot* oldestSlot = &_rxSlots[0];

        for (auto& s : _rxSlots) {
            if (s.active && s.peerUid == peerUid && s.msgId == msgId) return &s;
            if (!s.active && !freeSlot) freeSlot = &s;
            if (s.lastRxMs < oldestSlot->lastRxMs) oldestSlot = &s;
        }

        RxSlot* target = freeSlot ? freeSlot : oldestSlot;
        *target = RxSlot{};
        target->active      = true;
        target->peerUid     = peerUid;
        target->msgId       = msgId;
        target->totalChunks = totalChunks;
        target->lastRxMs    = millis();
        return target;
    }

    void clearTx() {
        _tx = TxState{};
    }

    struct CompletedId { uint64_t peerUid; uint32_t msgId; };
    CompletedId _recentDone[8]{};
    uint8_t     _recentHead = 0;

    bool isDuplicateCompleted(uint64_t peerUid, uint32_t msgId) const {
        for (const auto& c : _recentDone) {
            if (c.peerUid == peerUid && c.msgId == msgId && msgId != 0) return true;
        }
        return false;
    }

    void recordCompleted(uint64_t peerUid, uint32_t msgId) {
        _recentDone[_recentHead] = {peerUid, msgId};
        _recentHead = (_recentHead + 1) % 8;
    }
};
