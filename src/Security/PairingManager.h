#pragma once

#include <Arduino.h>
#include <functional>
#include "PeerKeyStore.h"

class PairingManager {
public:
    enum class State : uint8_t {
        IDLE,
        INITIATOR_WAIT_ACK,
        RESPONDER_WAIT_REVEAL,
        AWAITING_USER_SAS,
        WAIT_PEER_CONFIRM,
        PAIRED,
        FAILED
    };

    enum PacketType : uint8_t {
        PAIR_HELLO   = 0xA1,
        PAIR_ACK     = 0xA2,
        PAIR_CONFIRM = 0xA3,
        PAIR_ABORT   = 0xA4,
        PAIR_REVEAL  = 0xA5
    };

    static constexpr bool isPairPacket(uint8_t t) {
        return t == PAIR_HELLO || t == PAIR_ACK || t == PAIR_REVEAL ||
               t == PAIR_CONFIRM || t == PAIR_ABORT;
    }

    struct __attribute__((packed)) PairPacket {
        uint8_t  type;
        uint64_t senderUid;
        uint64_t targetUid;
        uint8_t  ed25519Pub[32];
        uint8_t  x25519Pub[32];
        uint8_t  nonce[16];
        uint8_t  signature[64];
    }; // 161 bytes total

    using SendFn     = std::function<bool(const uint8_t* data, size_t len)>;
    using ShowSasFn  = std::function<void(uint64_t peerUid, uint32_t sasCode)>;
    using CompleteFn = std::function<void(uint64_t peerUid, bool success)>;

    void begin(uint64_t myUid, PeerKeyStore* store,
               const uint8_t myIdPriv[32], const uint8_t myIdPub[32],
               SendFn sendCb, ShowSasFn sasCb, CompleteFn doneCb);

    bool startPairing(uint64_t targetUid);
    void onPacketReceived(const uint8_t* data, size_t len);
    void confirmSas(bool accepted);
    void setTimeoutMs(uint32_t ms);
    void update();

    State getState() const { return _state; }

    void lock();
    void reset();

private:
    static constexpr uint32_t TIMEOUT_MS                = 90000;
    static constexpr uint32_t HANDSHAKE_STEP_TIMEOUT_MS = 12000;

    uint64_t      _myUid = 0;
    PeerKeyStore* _store = nullptr;
    SendFn        _send;
    ShowSasFn     _onSas;
    CompleteFn    _onDone;

    State    _state          = State::IDLE;
    bool     _isInitiator    = false;
    bool     _localConfirmed = false;
    bool     _peerConfirmed  = false;
    uint32_t _lastEventMs    = 0;
    uint32_t _timeoutMs      = TIMEOUT_MS;

    uint8_t  _myIdPriv[32]{};
    uint8_t  _myIdPub[32]{};
    uint8_t  _myEphPriv[32]{};
    uint8_t  _myEphPub[32]{};

    uint64_t _peerUid = 0;
    uint8_t  _peerIdPub[32]{};
    uint8_t  _peerCommit[32]{};
    uint8_t  _pendingTxKey[32]{};
    uint8_t  _pendingRxKey[32]{};
    uint8_t  _nonceA[16]{};
    uint8_t  _nonceB[16]{};

    static void computeCommitment(uint64_t initiatorUid, uint64_t responderUid,
                                  const uint8_t initiatorIdPub[32],
                                  const uint8_t ephPub[32],
                                  const uint8_t nonceA[16],
                                  uint8_t outCommit[32]);

    static bool generateEphemeral(uint8_t priv[32], uint8_t pub[32]);
    bool isIdentityKeyConflict(uint64_t peerUid, const uint8_t candidatePub[32]);

    void handleHello(const PairPacket& pkt);
    void handleAck(const PairPacket& pkt);
    void handleReveal(const PairPacket& pkt);
    void handleConfirm(const PairPacket& pkt);

    bool deriveSessionAndSas(const uint8_t peerX25519Pub[32], uint32_t& outSas);

    void signPacket(PairPacket& pkt, const uint8_t* peerNonce16);
    bool verifyPacket(const PairPacket& pkt, const uint8_t* expectedPeerNonce16);
    static size_t buildTranscript(const PairPacket& pkt, const uint8_t* boundNonce16, uint8_t* out);

    void sendConfirm();
    void sendAbort();
    void commitAndFinish();
    void fail();
};
