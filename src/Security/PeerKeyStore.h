#pragma once

#include <Arduino.h>
#include <vector>

struct __attribute__((packed)) PeerRecord {
    uint8_t  txChainKey[32];    // Forward-secret TX epoch key (wrapped at rest by RAM KEK)
    uint8_t  rxChainKey[32];    // Forward-secret RX epoch key (wrapped at rest by RAM KEK)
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

    // Unlocks existing PIN-wrapped identity or provisions a new Ed25519 identity on first boot.
    // Returns false if locked out, or if an existing identity exists and the entered PIN is wrong.
    bool unlockWithPin(const char* pin, uint8_t outIdPriv[32], uint8_t outIdPub[32],
                       uint32_t* outRetryWaitSec = nullptr);

    // Derive LittleFS at-rest key inside PeerKeyStore so _ramKek never leaves this class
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
    uint8_t  _ramKek[32]{};

    static uint32_t backoffSecForFails(uint32_t fails);
    void ensureFailStateLoaded();
    void persistPinFails(uint32_t fails);
    static void formatPeerKey(uint64_t uid, char outKey[15]);
};
