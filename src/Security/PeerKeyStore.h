#pragma once

#include <Arduino.h>
#include <vector>

struct __attribute__((packed)) PeerRecord {
    uint8_t  txChainKey[32];    // Forward-secret TX epoch key (wrapped at rest by Master DEK)
    uint8_t  rxChainKey[32];    // Forward-secret RX epoch key (wrapped at rest by Master DEK)
    uint8_t  ed25519Pub[32];    // Pinned peer Ed25519 identity key
    uint32_t txEpoch;           // Current TX ratchet epoch (txCounter / 32)
    uint32_t rxEpoch;           // Current RX ratchet epoch (rxCounter / 32)
    uint32_t txCounter;         // Next outgoing monotonic counter
    uint32_t txPersistedLimit;  // Highest counter reserved in NVS (never decreases!)
    uint32_t rxCounter;         // Highest verified incoming counter
    uint8_t  verified;          // 1 if user confirmed 6-digit SAS
};

// On-flash encrypted wrapper so a physical USB flash dump cannot read raw keys
struct __attribute__((packed)) SealedPeerBlob {
    uint8_t nonce[12];
    uint8_t cipher[sizeof(PeerRecord)];
    uint8_t tag[16];
};

// PIN-derived KEK wraps a random 256-bit Master DEK in a single atomic NVS entry
struct __attribute__((packed)) WrappedDekBlob {
    uint8_t salt[16];
    uint8_t nonce[12];
    uint8_t cipher[32];
    uint8_t tag[16];
}; // 76 bytes

class PeerKeyStore {
public:
    static constexpr const char* NS_IDENTITY  = "chatter_id";
    static constexpr const char* NS_PEERS     = "chatter_peers";
    static constexpr uint32_t    PBKDF2_ITERS = 20000; // ~120 ms at 240 MHz race-to-sleep

    bool isUnlocked() const { return _unlocked; }

    static constexpr bool isValidUid(uint64_t uid) {
        return uid != 0 && (uid >> 48) == 0;
    }

    void lock();
    uint32_t remainingLockoutSec();

    // Unlocks existing PIN-wrapped Master DEK (auto-migrating v1.0.0 devices) or
    // provisions a new Master DEK + Ed25519 identity on first boot.
    bool unlockWithPin(const char* pin, uint8_t outIdPriv[32], uint8_t outIdPub[32],
                       uint32_t* outRetryWaitSec = nullptr);

    // Verifies currentPin and atomically re-wraps the Master DEK under newPin.
    bool changePin(const char* currentPin, const char* newPin,
                   uint32_t* outRetryWaitSec = nullptr);

    // Derive LittleFS at-rest key inside PeerKeyStore so _ramDek never leaves this class
    bool deriveStorageKey(const uint8_t myIdPriv[32], uint8_t outStorageKey[32]) const;

    bool savePeer(uint64_t peerUid, const PeerRecord& rec);
    bool loadPeer(uint64_t peerUid, PeerRecord& outRec);
    std::vector<uint64_t> listSavedPeers();
    void registerPeerInIndex(uint64_t peerUid);
    bool savePeerName(uint64_t peerUid, const char* name);
    bool loadPeerName(uint64_t peerUid, char* outName, size_t maxLen);

private:
    bool     _unlocked        = false;
    bool     _failStateLoaded = false;
    uint32_t _pinFails        = 0;
    uint32_t _lockoutUntilMs  = 0;
    uint8_t  _ramDek[32]{};

    static bool isValidPin(const char* pin);
    static bool derivePinKek(const char* pin, const uint8_t salt[16], uint8_t outKek[32]);
    static bool wrapDek(const uint8_t kek[32], const uint8_t salt[16],
                        const uint8_t dek[32], WrappedDekBlob& outBlob);
    static bool unwrapDek(const uint8_t kek[32], const WrappedDekBlob& blob, uint8_t outDek[32]);

    static uint32_t backoffSecForFails(uint32_t fails);
    void ensureFailStateLoaded();
    void persistPinFails(uint32_t fails);
    void recordFailedPinAttempt(uint32_t* outRetryWaitSec);
    void clearFailedPinAttempts();
    static void formatPeerKey(uint64_t uid, char outKey[15]);
};
