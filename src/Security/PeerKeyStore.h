#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <ChaChaPoly.h>
#include <Ed25519.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include <vector>
#include "PowerCryptoGuards.h"
#include "ChatterCrypto.h"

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
    static constexpr const char* NS_IDENTITY   = "chatter_id";
    static constexpr const char* NS_PEERS      = "chatter_peers";
    static constexpr uint32_t    PBKDF2_ITERS  = 20000; // ~120 ms at 240 MHz race-to-sleep

    bool isUnlocked() const { return _unlocked; }

    void lock() {
        _unlocked = false;
        mbedtls_platform_zeroize(_ramKek, sizeof(_ramKek));
    }

    uint32_t remainingLockoutSec() {
        ensureFailStateLoaded();
        if (_lockoutUntilMs == 0) return 0;
        const int32_t remMs = static_cast<int32_t>(_lockoutUntilMs - millis());
        if (remMs <= 0) {
            _lockoutUntilMs = 0;
            return 0;
        }
        return static_cast<uint32_t>((remMs + 999) / 1000);
    }

    // Unlocks existing PIN-wrapped identity or provisions a new Ed25519 identity on first boot.
    // Returns false if locked out, or if an existing identity exists and the entered PIN is wrong.
    bool unlockWithPin(const char* pin, uint8_t outIdPriv[32], uint8_t outIdPub[32],
                       uint32_t* outRetryWaitSec = nullptr) {
        if (outRetryWaitSec) *outRetryWaitSec = 0;
        ensureFailStateLoaded();
        if (uint32_t rem = remainingLockoutSec(); rem > 0) {
            if (outRetryWaitSec) *outRetryWaitSec = rem;
            return false;
        }
        if (!pin) return false;
        const size_t pinLen = strlen(pin);
        if (pinLen < 6) return false;
        for (size_t i = 0; i < pinLen; i++) {
            if (pin[i] < '0' || pin[i] > '9') return false;
        }
        CryptoBoostGuard boost;

        Preferences prefs;
        if (!prefs.begin(NS_IDENTITY, false)) return false;

        uint8_t salt[16];
        const bool hasExisting = (prefs.getBytesLength("salt") == 16 &&
                                  prefs.getBytesLength("priv_enc") == 60);

        if (hasExisting) {
            prefs.getBytes("salt", salt, 16);
        } else {
            if (!PowerCryptoGuards::fillHardwareRandom(salt, sizeof(salt))) {
                prefs.end();
                return false;
            }
        }

        // Derive 256-bit RAM Key-Encryption Key (KEK) from PIN + NVS salt
        uint8_t candidateKek[32];
        const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        mbedtls_md_context_t ctx;
        mbedtls_md_init(&ctx);
        mbedtls_md_setup(&ctx, md, 1);
        int rc = mbedtls_pkcs5_pbkdf2_hmac(
            &ctx,
            reinterpret_cast<const unsigned char*>(pin), strlen(pin),
            salt, sizeof(salt),
            PBKDF2_ITERS,
            sizeof(candidateKek),
            candidateKek
        );
        mbedtls_md_free(&ctx);

        if (rc != 0) {
            mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
            prefs.end();
            return false;
        }

        if (hasExisting) {
            uint8_t blob[60]; // 12 nonce + 32 cipher + 16 tag
            prefs.getBytes("priv_enc", blob, sizeof(blob));
            prefs.end();

            ChaChaPoly aead;
            aead.setKey(candidateKek, 32);
            aead.setIV(blob, 12);
            aead.addAuthData(salt, 16);
            aead.decrypt(outIdPriv, blob + 12, 32);
            bool valid = aead.checkTag(blob + 44, 16);
            aead.clear();

            if (!valid) {
                mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
                mbedtls_platform_zeroize(outIdPriv, 32);
                _pinFails++;
                persistPinFails(_pinFails);
                const uint32_t waitSec = backoffSecForFails(_pinFails);
                _lockoutUntilMs = (waitSec > 0) ? (millis() + waitSec * 1000UL) : 0;
                if (outRetryWaitSec) *outRetryWaitSec = waitSec;
                return false; // Wrong PIN
            }

            // Always re-derive public key from private key in RAM (prevents pub/priv mismatch oracle)
            Ed25519::derivePublicKey(outIdPub, outIdPriv);
            memcpy(_ramKek, candidateKek, 32);
            mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
            if (_pinFails != 0) {
                _pinFails = 0;
                persistPinFails(0);
            }
            _lockoutUntilMs = 0;
            _unlocked = true;
            return true;
        }

        // First boot: generate Ed25519 identity via hardware-seeded DRBG & seal with RAM KEK
        if (!PowerCryptoGuards::fillHardwareRandom(outIdPriv, 32)) {
            mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
            prefs.end();
            return false;
        }
        Ed25519::derivePublicKey(outIdPub, outIdPriv);

        uint8_t blob[60];
        if (!PowerCryptoGuards::fillHardwareRandom(blob, 12)) {
            mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
            mbedtls_platform_zeroize(outIdPriv, 32);
            prefs.end();
            return false;
        }

        ChaChaPoly aead;
        aead.setKey(candidateKek, 32);
        aead.setIV(blob, 12);
        aead.addAuthData(salt, 16);
        aead.encrypt(blob + 12, outIdPriv, 32);
        aead.computeTag(blob + 44, 16);
        aead.clear();

        prefs.putBytes("salt", salt, 16);
        prefs.putBytes("priv_enc", blob, sizeof(blob));
        prefs.end();

        memcpy(_ramKek, candidateKek, 32);
        mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
        if (_pinFails != 0) {
            _pinFails = 0;
            persistPinFails(0);
        }
        _lockoutUntilMs = 0;
        _unlocked = true;
        return true;
    }

    // Derive LittleFS at-rest key inside PeerKeyStore so _ramKek never leaves this class
    bool deriveStorageKey(const uint8_t myIdPriv[32], uint8_t outStorageKey[32]) const {
        if (!_unlocked) return false;
        static constexpr const char* kLabel = "Chatter2-LittleFS-v2";
        const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        return mbedtls_md_hmac(md, myIdPriv, 32,
                               reinterpret_cast<const uint8_t*>(kLabel),
                               strlen(kLabel), outStorageKey) == 0;
    }

    static constexpr bool isValidUid(uint64_t uid) {
        return uid != 0 && (uid >> 48) == 0;
    }

    bool savePeer(uint64_t peerUid, const PeerRecord& rec) {
        if (!_unlocked || !isValidUid(peerUid)) return false;
        char key[15];
        formatPeerKey(peerUid, key);

        SealedPeerBlob blob{};
        if (!PowerCryptoGuards::fillHardwareRandom(blob.nonce, sizeof(blob.nonce))) {
            return false;
        }

        ChaChaPoly aead;
        aead.setKey(_ramKek, 32);
        aead.setIV(blob.nonce, sizeof(blob.nonce));
        aead.addAuthData(&peerUid, sizeof(peerUid));
        aead.encrypt(blob.cipher, reinterpret_cast<const uint8_t*>(&rec), sizeof(PeerRecord));
        aead.computeTag(blob.tag, sizeof(blob.tag));
        aead.clear();

        Preferences prefs;
        if (!prefs.begin(NS_PEERS, false)) return false;
        size_t written = prefs.putBytes(key, &blob, sizeof(blob));
        prefs.end();
        return written == sizeof(blob);
    }

    bool loadPeer(uint64_t peerUid, PeerRecord& outRec) {
        if (!_unlocked || !isValidUid(peerUid)) return false;
        char key[15];
        formatPeerKey(peerUid, key);

        Preferences prefs;
        if (!prefs.begin(NS_PEERS, true)) return false;
        if (prefs.getBytesLength(key) != sizeof(SealedPeerBlob)) {
            prefs.end();
            return false;
        }
        SealedPeerBlob blob{};
        prefs.getBytes(key, &blob, sizeof(blob));
        prefs.end();

        ChaChaPoly aead;
        aead.setKey(_ramKek, 32);
        aead.setIV(blob.nonce, sizeof(blob.nonce));
        aead.addAuthData(&peerUid, sizeof(peerUid));
        aead.decrypt(reinterpret_cast<uint8_t*>(&outRec), blob.cipher, sizeof(PeerRecord));
        bool valid = aead.checkTag(blob.tag, sizeof(blob.tag));
        aead.clear();

        if (!valid) {
            memset(&outRec, 0, sizeof(outRec));
            return false;
        }

        // On load after a reboot, jump txCounter ahead of txPersistedLimit so a
        // nonce/counter pair is never reused even if power dropped mid-session.
        if (outRec.txCounter < outRec.txPersistedLimit) {
            outRec.txCounter = outRec.txPersistedLimit;
        }
        return true;
    }

    std::vector<uint64_t> listSavedPeers() {
        std::vector<uint64_t> uids;
        if (!_unlocked) return uids;

        Preferences prefs;
        if (!prefs.begin(NS_PEERS, true)) return uids;
        String rawList = prefs.getString("index", "");
        prefs.end();

        int start = 0;
        while (start < (int)rawList.length()) {
            int comma = rawList.indexOf(',', start);
            String token = (comma < 0) ? rawList.substring(start) : rawList.substring(start, comma);
            if (token.length() == 12) {
                uint64_t uid = strtoull(token.c_str(), nullptr, 16);
                PeerRecord check{};
                if (uid != 0 && loadPeer(uid, check) && check.verified) {
                    uids.push_back(uid);
                }
            }
            if (comma < 0) break;
            start = comma + 1;
        }
        return uids;
    }

    void registerPeerInIndex(uint64_t peerUid) {
        if (!isValidUid(peerUid)) return;
        char hexUid[13];
        snprintf(hexUid, sizeof(hexUid), "%012llx",
                 (unsigned long long)(peerUid & 0xFFFFFFFFFFFFULL));

        Preferences prefs;
        if (!prefs.begin(NS_PEERS, false)) return;
        String rawList = prefs.getString("index", "");
        if (rawList.indexOf(hexUid) < 0) {
            if (rawList.length() > 0) rawList += ",";
            rawList += hexUid;
            prefs.putString("index", rawList);
        }
        prefs.end();
    }

    bool savePeerName(uint64_t peerUid, const char* name) {
        if (!_unlocked || !isValidUid(peerUid) || !name || !name[0]) return false;
        char key[15];
        snprintf(key, sizeof(key), "n%012llx",
                 static_cast<unsigned long long>(peerUid & 0xFFFFFFFFFFFFULL));

        Preferences prefs;
        if (!prefs.begin(NS_PEERS, false)) return false;
        prefs.putString(key, name);
        prefs.end();
        return true;
    }

    bool loadPeerName(uint64_t peerUid, char* outName, size_t maxLen) {
        if (!_unlocked || !outName || maxLen == 0) return false;
        outName[0] = '\0';
        if (!isValidUid(peerUid)) return false;
        char key[15];
        snprintf(key, sizeof(key), "n%012llx",
                 static_cast<unsigned long long>(peerUid & 0xFFFFFFFFFFFFULL));

        Preferences prefs;
        if (!prefs.begin(NS_PEERS, true)) return false;
        String val = prefs.getString(key, "");
        prefs.end();
        if (val.length() == 0) return false;
        strncpy(outName, val.c_str(), maxLen - 1);
        outName[maxLen - 1] = '\0';
        return true;
    }

private:
    bool     _unlocked        = false;
    bool     _failStateLoaded = false;
    uint32_t _pinFails        = 0;
    uint32_t _lockoutUntilMs  = 0;
    uint8_t  _ramKek[32]{};

    static uint32_t backoffSecForFails(uint32_t fails) {
        if (fails < 3)  return 0;
        if (fails == 3) return 5;
        if (fails == 4) return 15;
        if (fails == 5) return 30;
        if (fails == 6) return 60;
        if (fails == 7) return 120;
        return 300;
    }

    void ensureFailStateLoaded() {
        if (_failStateLoaded) return;
        _failStateLoaded = true;
        Preferences prefs;
        if (prefs.begin(NS_IDENTITY, true)) {
            _pinFails = prefs.getUInt("pin_fails", 0);
            prefs.end();
        }
        const uint32_t waitSec = backoffSecForFails(_pinFails);
        if (waitSec > 0) {
            _lockoutUntilMs = millis() + waitSec * 1000UL;
        }
    }

    void persistPinFails(uint32_t fails) {
        Preferences prefs;
        if (prefs.begin(NS_IDENTITY, false)) {
            prefs.putUInt("pin_fails", fails);
            prefs.end();
        }
    }

    static void formatPeerKey(uint64_t uid, char outKey[15]) {
        snprintf(outKey, 15, "p_%012llx", (unsigned long long)(uid & 0xFFFFFFFFFFFFULL));
    }
};
