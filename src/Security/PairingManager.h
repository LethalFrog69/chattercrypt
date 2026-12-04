#pragma once

#include <Arduino.h>
#include <functional>
#include <Curve25519.h>
#include <Ed25519.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include "AppEvents.h"
#include "PowerCryptoGuards.h"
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
               SendFn sendCb, ShowSasFn sasCb, CompleteFn doneCb) {
        _myUid  = myUid;
        _store  = store;
        memcpy(_myIdPriv, myIdPriv, 32);
        memcpy(_myIdPub,  myIdPub,  32);
        _send   = sendCb;
        _onSas  = sasCb;
        _onDone = doneCb;
        reset();
    }

    bool startPairing(uint64_t targetUid) {
        if (!PeerKeyStore::isValidUid(targetUid)) return false;
        CryptoBoostGuard boost;
        reset();
        _isInitiator = true;
        _peerUid     = targetUid;

        if (!generateEphemeral(_myEphPriv, _myEphPub) ||
            !PowerCryptoGuards::fillHardwareRandom(_nonceA, sizeof(_nonceA))) {
            fail();
            return false;
        }

        PairPacket pkt{};
        pkt.type      = PAIR_HELLO;
        pkt.senderUid = _myUid;
        pkt.targetUid = targetUid;
        memcpy(pkt.ed25519Pub, _myIdPub, 32);
        computeCommitment(_myUid, targetUid, _myIdPub, _myEphPub, _nonceA, pkt.x25519Pub);
        memcpy(pkt.nonce, _nonceA, 16);

        signPacket(pkt, nullptr);

        if (!_send(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt))) {
            fail();
            return false;
        }

        _state       = State::INITIATOR_WAIT_ACK;
        _lastEventMs = millis();
        return true;
    }

    void onPacketReceived(const uint8_t* data, size_t len) {
        if (len != sizeof(PairPacket)) return;

        PairPacket pkt{};
        memcpy(&pkt, data, sizeof(PairPacket));

        if (!PeerKeyStore::isValidUid(pkt.senderUid) || !PeerKeyStore::isValidUid(pkt.targetUid)) {
            return;
        }

        if (pkt.targetUid != _myUid) return;

        if (pkt.type == PAIR_ABORT) {
            if (_state == State::IDLE || _state == State::PAIRED || _state == State::FAILED) {
                return;
            }
            if (pkt.senderUid != _peerUid) return;
            CryptoBoostGuard boost;
            if (_state == State::INITIATOR_WAIT_ACK) {
                if (isIdentityKeyConflict(_peerUid, pkt.ed25519Pub)) return;
                if (!verifyPacket(pkt, _nonceA)) {
#if CHATTER_DEBUG_CLI
                    Serial.println("[Pair] Ignored forged PAIR_ABORT");
#endif
                    return;
                }
            } else {
                if (memcmp(pkt.ed25519Pub, _peerIdPub, 32) != 0) return;
                const uint8_t* expectedBind = _isInitiator ? _nonceA : _nonceB;
                if (!verifyPacket(pkt, expectedBind)) {
#if CHATTER_DEBUG_CLI
                    Serial.println("[Pair] Ignored forged PAIR_ABORT");
#endif
                    return;
                }
            }
            fail();
            return;
        }

        switch (_state) {
            case State::IDLE:
                if (pkt.type == PAIR_HELLO) handleHello(pkt);
                break;

            case State::INITIATOR_WAIT_ACK:
                if (pkt.type == PAIR_ACK && pkt.senderUid == _peerUid) handleAck(pkt);
                break;

            case State::RESPONDER_WAIT_REVEAL:
                if (pkt.type == PAIR_REVEAL && pkt.senderUid == _peerUid) handleReveal(pkt);
                break;

            case State::AWAITING_USER_SAS:
            case State::WAIT_PEER_CONFIRM:
                if (pkt.type == PAIR_CONFIRM && pkt.senderUid == _peerUid) handleConfirm(pkt);
                break;

            default:
                break;
        }
    }

    void confirmSas(bool accepted) {
        if (_state != State::AWAITING_USER_SAS) return;

        if (!accepted) {
            sendAbort();
            fail();
            return;
        }

        _localConfirmed = true;
        sendConfirm();

        if (_peerConfirmed) {
            commitAndFinish();
        } else {
            _state       = State::WAIT_PEER_CONFIRM;
            _lastEventMs = millis();
        }
    }

    void setTimeoutMs(uint32_t ms) {
        if (ms < 15000) ms = 15000;
        if (ms > 300000) ms = 300000;
        _timeoutMs = ms;
    }

    void update() {
        if (_state == State::IDLE || _state == State::PAIRED || _state == State::FAILED) return;
        const uint32_t limitMs =
            (_state == State::INITIATOR_WAIT_ACK || _state == State::RESPONDER_WAIT_REVEAL)
                ? HANDSHAKE_STEP_TIMEOUT_MS
                : _timeoutMs;
        if (millis() - _lastEventMs > limitMs) {
            sendAbort();
            fail();
        }
    }

    State getState() const { return _state; }

    void lock() {
        reset();
        mbedtls_platform_zeroize(_myIdPriv, sizeof(_myIdPriv));
        mbedtls_platform_zeroize(_myIdPub,  sizeof(_myIdPub));
    }

    void reset() {
        _state          = State::IDLE;
        _isInitiator    = false;
        _localConfirmed = false;
        _peerConfirmed  = false;
        _peerUid        = 0;
        mbedtls_platform_zeroize(_myEphPriv,    sizeof(_myEphPriv));
        mbedtls_platform_zeroize(_myEphPub,     sizeof(_myEphPub));
        mbedtls_platform_zeroize(_peerIdPub,    sizeof(_peerIdPub));
        mbedtls_platform_zeroize(_peerCommit,   sizeof(_peerCommit));
        mbedtls_platform_zeroize(_pendingTxKey, sizeof(_pendingTxKey));
        mbedtls_platform_zeroize(_pendingRxKey, sizeof(_pendingRxKey));
        mbedtls_platform_zeroize(_nonceA,       sizeof(_nonceA));
        mbedtls_platform_zeroize(_nonceB,       sizeof(_nonceB));
    }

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
                                  uint8_t outCommit[32]) {
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts_ret(&sha, 0);
        mbedtls_sha256_update_ret(&sha, reinterpret_cast<const uint8_t*>("Chatter2-Commit"), 15);
        mbedtls_sha256_update_ret(&sha, reinterpret_cast<const uint8_t*>(&initiatorUid), 8);
        mbedtls_sha256_update_ret(&sha, reinterpret_cast<const uint8_t*>(&responderUid), 8);
        mbedtls_sha256_update_ret(&sha, initiatorIdPub, 32);
        mbedtls_sha256_update_ret(&sha, ephPub, 32);
        mbedtls_sha256_update_ret(&sha, nonceA, 16);
        mbedtls_sha256_finish_ret(&sha, outCommit);
        mbedtls_sha256_free(&sha);
    }

    static bool generateEphemeral(uint8_t priv[32], uint8_t pub[32]) {
        if (!PowerCryptoGuards::fillHardwareRandom(priv, 32)) return false;
        Curve25519::eval(pub, priv, nullptr);
        return true;
    }

    bool isIdentityKeyConflict(uint64_t peerUid, const uint8_t candidatePub[32]) {
        if (!_store) return false;
        PeerRecord existing{};
        if (!_store->loadPeer(peerUid, existing) || !existing.verified) {
            return false;
        }
        return memcmp(existing.ed25519Pub, candidatePub, 32) != 0;
    }

    void handleHello(const PairPacket& pkt) {
        CryptoBoostGuard boost;
        if (!verifyPacket(pkt, nullptr)) return;
        if (isIdentityKeyConflict(pkt.senderUid, pkt.ed25519Pub)) {
#if CHATTER_DEBUG_CLI
            Serial.printf("[Pair] Rejected HELLO: pinned key mismatch for %04X\n",
                          static_cast<unsigned int>((pkt.senderUid >> 32) & 0xFFFF));
#endif
            return;
        }

        reset();
        _isInitiator = false;
        _peerUid     = pkt.senderUid;
        memcpy(_peerIdPub,  pkt.ed25519Pub, 32);
        memcpy(_peerCommit, pkt.x25519Pub,  32);
        memcpy(_nonceA,     pkt.nonce,      16);

        if (!generateEphemeral(_myEphPriv, _myEphPub) ||
            !PowerCryptoGuards::fillHardwareRandom(_nonceB, sizeof(_nonceB))) {
            sendAbort();
            fail();
            return;
        }

        PairPacket ack{};
        ack.type      = PAIR_ACK;
        ack.senderUid = _myUid;
        ack.targetUid = _peerUid;
        memcpy(ack.ed25519Pub, _myIdPub, 32);
        memcpy(ack.x25519Pub, _myEphPub, 32);
        memcpy(ack.nonce, _nonceB, 16);
        signPacket(ack, _nonceA);

        if (!_send(reinterpret_cast<const uint8_t*>(&ack), sizeof(ack))) {
            fail();
            return;
        }

        _state       = State::RESPONDER_WAIT_REVEAL;
        _lastEventMs = millis();
    }

    void handleAck(const PairPacket& pkt) {
        CryptoBoostGuard boost;
        if (!verifyPacket(pkt, _nonceA)) return;
        if (isIdentityKeyConflict(_peerUid, pkt.ed25519Pub)) {
#if CHATTER_DEBUG_CLI
            Serial.printf("[Pair] Rejected ACK: pinned key mismatch for %04X\n",
                          static_cast<unsigned int>((_peerUid >> 32) & 0xFFFF));
#endif
            sendAbort();
            fail();
            return;
        }

        memcpy(_peerIdPub, pkt.ed25519Pub, 32);
        memcpy(_nonceB, pkt.nonce, 16);

        uint32_t sasCode = 0;
        if (!deriveSessionAndSas(pkt.x25519Pub, sasCode)) {
            sendAbort();
            fail();
            return;
        }

        PairPacket rev{};
        rev.type      = PAIR_REVEAL;
        rev.senderUid = _myUid;
        rev.targetUid = _peerUid;
        memcpy(rev.ed25519Pub, _myIdPub, 32);
        memcpy(rev.x25519Pub, _myEphPub, 32);
        memcpy(rev.nonce, _nonceA, 16);
        signPacket(rev, _nonceB);
        if (!_send(reinterpret_cast<const uint8_t*>(&rev), sizeof(rev))) {
            fail();
            return;
        }

        _state       = State::AWAITING_USER_SAS;
        _lastEventMs = millis();
        if (_onSas) _onSas(_peerUid, sasCode);
    }

    void handleReveal(const PairPacket& pkt) {
        CryptoBoostGuard boost;
        if (memcmp(pkt.ed25519Pub, _peerIdPub, 32) != 0) return;
        if (memcmp(pkt.nonce, _nonceA, 16) != 0) return;
        if (!verifyPacket(pkt, _nonceB)) return;

        uint8_t expectedCommit[32]{};
        computeCommitment(_peerUid, _myUid, _peerIdPub, pkt.x25519Pub, _nonceA, expectedCommit);
        uint8_t cdiff = 0;
        for (size_t i = 0; i < 32; i++) {
            cdiff |= static_cast<uint8_t>(expectedCommit[i] ^ _peerCommit[i]);
        }
        if (cdiff != 0) {
#if CHATTER_DEBUG_CLI
            Serial.printf("[Pair] Rejected REVEAL: commitment mismatch for %04X\n",
                          static_cast<unsigned int>((_peerUid >> 32) & 0xFFFF));
#endif
            sendAbort();
            fail();
            return;
        }

        uint32_t sasCode = 0;
        if (!deriveSessionAndSas(pkt.x25519Pub, sasCode)) {
            sendAbort();
            fail();
            return;
        }

        _state       = State::AWAITING_USER_SAS;
        _lastEventMs = millis();
        if (_onSas) _onSas(_peerUid, sasCode);
    }

    void handleConfirm(const PairPacket& pkt) {
        CryptoBoostGuard boost;
        const uint8_t* expectedBind = _isInitiator ? _nonceA : _nonceB;
        if (memcmp(pkt.ed25519Pub, _peerIdPub, 32) != 0) return;
        if (!verifyPacket(pkt, expectedBind)) return;

        _peerConfirmed = true;
        if (_localConfirmed) {
            commitAndFinish();
        }
    }

    bool deriveSessionAndSas(const uint8_t peerX25519Pub[32], uint32_t& outSas) {
        uint8_t shared[32];
        bool ok = Curve25519::eval(shared, _myEphPriv, peerX25519Pub);
        mbedtls_platform_zeroize(_myEphPriv, sizeof(_myEphPriv));

        uint8_t diff = 0;
        for (size_t i = 0; i < 32; i++) diff |= shared[i];
        if (!ok || diff == 0) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            return false;
        }

        const bool     iAmLow  = (_myUid < _peerUid);
        const uint64_t lowUid  = iAmLow ? _myUid    : _peerUid;
        const uint64_t highUid = iAmLow ? _peerUid  : _myUid;
        const uint8_t* lowId   = iAmLow ? _myIdPub  : _peerIdPub;
        const uint8_t* highId  = iAmLow ? _peerIdPub : _myIdPub;

        // Derive two directional chain keys: Low->High and High->Low
        uint8_t kdfInfo[64];
        memcpy(kdfInfo,      "Chatter2-L2H", 12);
        memcpy(kdfInfo + 12, &lowUid,  8);
        memcpy(kdfInfo + 20, &highUid, 8);
        memcpy(kdfInfo + 28, _nonceA,  16);
        memcpy(kdfInfo + 44, _nonceB,  16);

        uint8_t keyL2H[32];
        uint8_t keyH2L[32];
        const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        int rc1 = mbedtls_md_hmac(md, shared, 32, kdfInfo, 60, keyL2H);
        memcpy(kdfInfo, "Chatter2-H2L", 12);
        int rc2 = mbedtls_md_hmac(md, shared, 32, kdfInfo, 60, keyH2L);
        int rc  = (rc1 == 0 && rc2 == 0) ? 0 : -1;

        if (rc == 0) {
            memcpy(_pendingTxKey, iAmLow ? keyL2H : keyH2L, 32);
            memcpy(_pendingRxKey, iAmLow ? keyH2L : keyL2H, 32);
        }
        mbedtls_platform_zeroize(keyL2H, sizeof(keyL2H));
        mbedtls_platform_zeroize(keyH2L, sizeof(keyH2L));

        uint8_t sasDigest[32];
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts_ret(&sha, 0);
        mbedtls_sha256_update_ret(&sha, reinterpret_cast<const uint8_t*>("Chatter2-SAS-v2"), 15);
        mbedtls_sha256_update_ret(&sha, reinterpret_cast<const uint8_t*>(&lowUid),  8);
        mbedtls_sha256_update_ret(&sha, reinterpret_cast<const uint8_t*>(&highUid), 8);
        mbedtls_sha256_update_ret(&sha, lowId,   32);
        mbedtls_sha256_update_ret(&sha, highId,  32);
        mbedtls_sha256_update_ret(&sha, _nonceA, 16);
        mbedtls_sha256_update_ret(&sha, _nonceB, 16);
        mbedtls_sha256_update_ret(&sha, shared,  32);
        mbedtls_sha256_finish_ret(&sha, sasDigest);
        mbedtls_sha256_free(&sha);

        mbedtls_platform_zeroize(shared, sizeof(shared));
        if (rc != 0) return false;

        uint32_t raw = ((uint32_t)sasDigest[0] << 24) | ((uint32_t)sasDigest[1] << 16) |
                       ((uint32_t)sasDigest[2] << 8)  | ((uint32_t)sasDigest[3]);
        outSas = raw % 1000000U;
        return true;
    }

    void signPacket(PairPacket& pkt, const uint8_t* peerNonce16) {
        uint8_t transcript[97 + 16];
        size_t len = buildTranscript(pkt, peerNonce16, transcript);
        Ed25519::sign(pkt.signature, _myIdPriv, _myIdPub, transcript, len);
    }

    bool verifyPacket(const PairPacket& pkt, const uint8_t* expectedPeerNonce16) {
        uint8_t transcript[97 + 16];
        size_t len = buildTranscript(pkt, expectedPeerNonce16, transcript);
        return Ed25519::verify(pkt.signature, pkt.ed25519Pub, transcript, len);
    }

    static size_t buildTranscript(const PairPacket& pkt, const uint8_t* boundNonce16, uint8_t* out) {
        size_t offset = 0;
        out[offset++] = pkt.type;
        memcpy(out + offset, &pkt.senderUid, 8);  offset += 8;
        memcpy(out + offset, &pkt.targetUid, 8);  offset += 8;
        memcpy(out + offset, pkt.ed25519Pub, 32); offset += 32;
        memcpy(out + offset, pkt.x25519Pub,  32); offset += 32;
        memcpy(out + offset, pkt.nonce,      16); offset += 16;
        if (boundNonce16) {
            memcpy(out + offset, boundNonce16, 16);
            offset += 16;
        }
        return offset;
    }

    void sendConfirm() {
        CryptoBoostGuard boost;
        PairPacket pkt{};
        pkt.type      = PAIR_CONFIRM;
        pkt.senderUid = _myUid;
        pkt.targetUid = _peerUid;
        memcpy(pkt.ed25519Pub, _myIdPub, 32);
        memcpy(pkt.nonce, _isInitiator ? _nonceA : _nonceB, 16);
        signPacket(pkt, _isInitiator ? _nonceB : _nonceA);
        _send(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    }

    void sendAbort() {
        if (_peerUid == 0) return;
        CryptoBoostGuard boost;
        PairPacket pkt{};
        pkt.type      = PAIR_ABORT;
        pkt.senderUid = _myUid;
        pkt.targetUid = _peerUid;
        memcpy(pkt.ed25519Pub, _myIdPub, 32);
        memcpy(pkt.nonce, _isInitiator ? _nonceA : _nonceB, 16);
        const uint8_t* peerNonce = _isInitiator ? _nonceB : _nonceA;
        bool hasPeerNonce = false;
        for (size_t i = 0; i < 16; i++) {
            if (peerNonce[i] != 0) { hasPeerNonce = true; break; }
        }
        signPacket(pkt, hasPeerNonce ? peerNonce : nullptr);
        _send(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    }

    void commitAndFinish() {
        PeerRecord rec{};
        memcpy(rec.txChainKey, _pendingTxKey, 32);
        memcpy(rec.rxChainKey, _pendingRxKey, 32);
        memcpy(rec.ed25519Pub, _peerIdPub,    32);
        rec.txEpoch          = 0;
        rec.rxEpoch          = 0;
        rec.txCounter        = 1;
        rec.txPersistedLimit = 32;
        rec.rxCounter        = 0;
        rec.verified         = 1;

        uint64_t savedUid = _peerUid;
        if (isIdentityKeyConflict(savedUid, _peerIdPub)) {
#if CHATTER_DEBUG_CLI
            Serial.printf("[Pair] Blocked commit: pinned key mismatch for %04X\n",
                          static_cast<unsigned int>((savedUid >> 32) & 0xFFFF));
#endif
            fail();
            return;
        }
        bool saved = _store->savePeer(savedUid, rec);
        if (saved) _store->registerPeerInIndex(savedUid);
        reset();
        if (_onDone) _onDone(savedUid, saved);
    }

    void fail() {
        uint64_t failedUid = _peerUid;
        reset();
        if (_onDone) _onDone(failedUid, false);
    }
};
