#include "PeerKeyStore.h"
#include <Preferences.h>
#include <ChaChaPoly.h>
#include <Ed25519.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "PowerCryptoGuards.h"

namespace {
constexpr uint8_t kDekAadPrefix[15] = {
    'C','h','a','t','t','e','r','2','-','D','E','K','-','v','1'
};
constexpr uint8_t kIdV2Aad[14] = {
    'C','h','a','t','t','e','r','2','-','I','D','-','v','2'
};

void buildDekAad(const uint8_t salt[16], uint8_t outAad[31]) {
    memcpy(outAad, kDekAadPrefix, sizeof(kDekAadPrefix));
    memcpy(outAad + sizeof(kDekAadPrefix), salt, 16);
}

bool sealPrivWithDek(const uint8_t dek[32], const uint8_t idPriv[32], uint8_t outBlob[60]) {
    if (!PowerCryptoGuards::fillHardwareRandom(outBlob, 12)) return false;
    ChaChaPoly aead;
    aead.setKey(dek, 32);
    aead.setIV(outBlob, 12);
    aead.addAuthData(kIdV2Aad, sizeof(kIdV2Aad));
    aead.encrypt(outBlob + 12, idPriv, 32);
    aead.computeTag(outBlob + 44, 16);
    aead.clear();
    return true;
}

bool openPrivWithAad(const uint8_t key[32], const uint8_t blob[60],
                     const uint8_t* aad, size_t aadLen, uint8_t outIdPriv[32]) {
    ChaChaPoly aead;
    aead.setKey(key, 32);
    aead.setIV(blob, 12);
    aead.addAuthData(aad, aadLen);
    aead.decrypt(outIdPriv, blob + 12, 32);
    bool valid = aead.checkTag(blob + 44, 16);
    aead.clear();
    if (!valid) {
        mbedtls_platform_zeroize(outIdPriv, 32);
    }
    return valid;
}
} // namespace

bool PeerKeyStore::isValidPin(const char* pin) {
    if (!pin) return false;
    const size_t pinLen = strlen(pin);
    if (pinLen < 6 || pinLen > 15) return false;
    for (size_t i = 0; i < pinLen; i++) {
        if (pin[i] < '0' || pin[i] > '9') return false;
    }
    return true;
}

bool PeerKeyStore::derivePinKek(const char* pin, const uint8_t salt[16], uint8_t outKek[32]) {
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, md, 1);
    int rc = mbedtls_pkcs5_pbkdf2_hmac(
        &ctx,
        reinterpret_cast<const unsigned char*>(pin), strlen(pin),
        salt, 16,
        PBKDF2_ITERS,
        32,
        outKek
    );
    mbedtls_md_free(&ctx);
    if (rc != 0) {
        mbedtls_platform_zeroize(outKek, 32);
        return false;
    }
    return true;
}

bool PeerKeyStore::wrapDek(const uint8_t kek[32], const uint8_t salt[16],
                           const uint8_t dek[32], WrappedDekBlob& outBlob) {
    memcpy(outBlob.salt, salt, 16);
    if (!PowerCryptoGuards::fillHardwareRandom(outBlob.nonce, sizeof(outBlob.nonce))) {
        return false;
    }
    uint8_t aad[31];
    buildDekAad(outBlob.salt, aad);

    ChaChaPoly aead;
    aead.setKey(kek, 32);
    aead.setIV(outBlob.nonce, sizeof(outBlob.nonce));
    aead.addAuthData(aad, sizeof(aad));
    aead.encrypt(outBlob.cipher, dek, 32);
    aead.computeTag(outBlob.tag, sizeof(outBlob.tag));
    aead.clear();
    return true;
}

bool PeerKeyStore::unwrapDek(const uint8_t kek[32], const WrappedDekBlob& blob, uint8_t outDek[32]) {
    uint8_t aad[31];
    buildDekAad(blob.salt, aad);

    ChaChaPoly aead;
    aead.setKey(kek, 32);
    aead.setIV(blob.nonce, sizeof(blob.nonce));
    aead.addAuthData(aad, sizeof(aad));
    aead.decrypt(outDek, blob.cipher, sizeof(blob.cipher));
    bool valid = aead.checkTag(blob.tag, sizeof(blob.tag));
    aead.clear();
    if (!valid) {
        mbedtls_platform_zeroize(outDek, 32);
    }
    return valid;
}

void PeerKeyStore::lock() {
    _unlocked = false;
    mbedtls_platform_zeroize(_ramDek, sizeof(_ramDek));
}

uint32_t PeerKeyStore::remainingLockoutSec() {
    ensureFailStateLoaded();
    if (_lockoutUntilMs == 0) return 0;
    const int32_t remMs = static_cast<int32_t>(_lockoutUntilMs - millis());
    if (remMs <= 0) {
        _lockoutUntilMs = 0;
        return 0;
    }
    return static_cast<uint32_t>((remMs + 999) / 1000);
}

bool PeerKeyStore::unlockWithPin(const char* pin, uint8_t outIdPriv[32], uint8_t outIdPub[32],
                                 uint32_t* outRetryWaitSec) {
    if (outRetryWaitSec) *outRetryWaitSec = 0;
    ensureFailStateLoaded();
    if (uint32_t rem = remainingLockoutSec(); rem > 0) {
        if (outRetryWaitSec) *outRetryWaitSec = rem;
        return false;
    }
    if (!isValidPin(pin)) return false;
    CryptoBoostGuard boost;

    Preferences prefs;
    if (!prefs.begin(NS_IDENTITY, false)) return false;

    const bool hasDekWrap = (prefs.getBytesLength("dek_wrap") == sizeof(WrappedDekBlob));
    const bool hasPriv    = (prefs.getBytesLength("priv_enc") == 60);
    const bool hasSalt    = (prefs.getBytesLength("salt") == 16);

    if (hasDekWrap && hasPriv) {
        WrappedDekBlob wrapBlob{};
        uint8_t privBlob[60]{};
        uint8_t legacySalt[16]{};
        prefs.getBytes("dek_wrap", &wrapBlob, sizeof(wrapBlob));
        prefs.getBytes("priv_enc", privBlob, sizeof(privBlob));
        if (hasSalt) prefs.getBytes("salt", legacySalt, sizeof(legacySalt));
        prefs.end();

        uint8_t candidateKek[32]{};
        if (!derivePinKek(pin, wrapBlob.salt, candidateKek)) {
            return false;
        }
        uint8_t candidateDek[32]{};
        bool dekOk = unwrapDek(candidateKek, wrapBlob, candidateDek);
        mbedtls_platform_zeroize(candidateKek, sizeof(candidateKek));
        if (!dekOk) {
            recordFailedPinAttempt(outRetryWaitSec);
            return false;
        }

        bool idOk = openPrivWithAad(candidateDek, privBlob, kIdV2Aad, sizeof(kIdV2Aad), outIdPriv);
        if (!idOk && hasSalt) {
            idOk = openPrivWithAad(candidateDek, privBlob, legacySalt, sizeof(legacySalt), outIdPriv);
        }
        if (!idOk) {
            mbedtls_platform_zeroize(candidateDek, sizeof(candidateDek));
            return false;
        }

        Ed25519::derivePublicKey(outIdPub, outIdPriv);
        memcpy(_ramDek, candidateDek, 32);
        mbedtls_platform_zeroize(candidateDek, sizeof(candidateDek));
        clearFailedPinAttempts();
        _unlocked = true;
        return true;
    }

    // Legacy v1.0.0 auto-migration: old KEK becomes vaultDek so priv_enc and all
    // existing SealedPeerBlobs remain valid with zero peer re-writes.
    if (!hasDekWrap && hasSalt && hasPriv) {
        uint8_t legacySalt[16]{};
        uint8_t privBlob[60]{};
        prefs.getBytes("salt", legacySalt, sizeof(legacySalt));
        prefs.getBytes("priv_enc", privBlob, sizeof(privBlob));

        uint8_t legacyKek[32]{};
        if (!derivePinKek(pin, legacySalt, legacyKek)) {
            prefs.end();
            return false;
        }
        if (!openPrivWithAad(legacyKek, privBlob, legacySalt, sizeof(legacySalt), outIdPriv)) {
            mbedtls_platform_zeroize(legacyKek, sizeof(legacyKek));
            prefs.end();
            recordFailedPinAttempt(outRetryWaitSec);
            return false;
        }

        uint8_t newSalt[16]{};
        uint8_t wrapKek[32]{};
        WrappedDekBlob newWrap{};
        bool migOk = PowerCryptoGuards::fillHardwareRandom(newSalt, sizeof(newSalt)) &&
                     derivePinKek(pin, newSalt, wrapKek) &&
                     wrapDek(wrapKek, newSalt, legacyKek, newWrap) &&
                     (prefs.putBytes("dek_wrap", &newWrap, sizeof(newWrap)) == sizeof(newWrap));
        mbedtls_platform_zeroize(wrapKek, sizeof(wrapKek));
        prefs.end();

        if (!migOk) {
            mbedtls_platform_zeroize(legacyKek, sizeof(legacyKek));
            mbedtls_platform_zeroize(outIdPriv, 32);
            return false;
        }

        Ed25519::derivePublicKey(outIdPub, outIdPriv);
        memcpy(_ramDek, legacyKek, 32);
        mbedtls_platform_zeroize(legacyKek, sizeof(legacyKek));
        clearFailedPinAttempts();
        _unlocked = true;
        return true;
    }

    // Fresh provisioning: random Master DEK + random Ed25519 identity
    uint8_t newDek[32]{};
    uint8_t wrapSalt[16]{};
    uint8_t privBlob[60]{};
    uint8_t wrapKek[32]{};
    WrappedDekBlob wrapBlob{};

    bool ok = PowerCryptoGuards::fillHardwareRandom(newDek, sizeof(newDek)) &&
              PowerCryptoGuards::fillHardwareRandom(outIdPriv, 32) &&
              PowerCryptoGuards::fillHardwareRandom(wrapSalt, sizeof(wrapSalt)) &&
              sealPrivWithDek(newDek, outIdPriv, privBlob) &&
              derivePinKek(pin, wrapSalt, wrapKek) &&
              wrapDek(wrapKek, wrapSalt, newDek, wrapBlob);

    mbedtls_platform_zeroize(wrapKek, sizeof(wrapKek));

    if (!ok) {
        mbedtls_platform_zeroize(newDek, sizeof(newDek));
        mbedtls_platform_zeroize(outIdPriv, 32);
        prefs.end();
        return false;
    }

    bool wrote = (prefs.putBytes("priv_enc", privBlob, sizeof(privBlob)) == sizeof(privBlob)) &&
                 (prefs.putBytes("dek_wrap", &wrapBlob, sizeof(wrapBlob)) == sizeof(wrapBlob));
    prefs.end();

    if (!wrote) {
        mbedtls_platform_zeroize(newDek, sizeof(newDek));
        mbedtls_platform_zeroize(outIdPriv, 32);
        return false;
    }

    Ed25519::derivePublicKey(outIdPub, outIdPriv);
    memcpy(_ramDek, newDek, 32);
    mbedtls_platform_zeroize(newDek, sizeof(newDek));
    clearFailedPinAttempts();
    _unlocked = true;
    return true;
}

bool PeerKeyStore::changePin(const char* currentPin, const char* newPin, uint32_t* outRetryWaitSec) {
    if (outRetryWaitSec) *outRetryWaitSec = 0;
    if (!_unlocked) return false;
    ensureFailStateLoaded();
    if (uint32_t rem = remainingLockoutSec(); rem > 0) {
        if (outRetryWaitSec) *outRetryWaitSec = rem;
        return false;
    }
    if (!isValidPin(currentPin) || !isValidPin(newPin)) return false;

    CryptoBoostGuard boost;

    Preferences prefs;
    if (!prefs.begin(NS_IDENTITY, false)) return false;
    if (prefs.getBytesLength("dek_wrap") != sizeof(WrappedDekBlob)) {
        prefs.end();
        return false;
    }

    WrappedDekBlob curWrap{};
    prefs.getBytes("dek_wrap", &curWrap, sizeof(curWrap));

    uint8_t oldKek[32]{};
    if (!derivePinKek(currentPin, curWrap.salt, oldKek)) {
        prefs.end();
        return false;
    }

    uint8_t verifyDek[32]{};
    bool unwrapped = unwrapDek(oldKek, curWrap, verifyDek);
    mbedtls_platform_zeroize(oldKek, sizeof(oldKek));

    uint8_t diff = 0;
    if (unwrapped) {
        for (size_t i = 0; i < 32; i++) {
            diff |= static_cast<uint8_t>(verifyDek[i] ^ _ramDek[i]);
        }
    }
    mbedtls_platform_zeroize(verifyDek, sizeof(verifyDek));

    if (!unwrapped || diff != 0) {
        prefs.end();
        recordFailedPinAttempt(outRetryWaitSec);
        return false;
    }

    clearFailedPinAttempts();

    uint8_t newSalt[16]{};
    uint8_t newKek[32]{};
    WrappedDekBlob newWrap{};
    bool ok = PowerCryptoGuards::fillHardwareRandom(newSalt, sizeof(newSalt)) &&
              derivePinKek(newPin, newSalt, newKek) &&
              wrapDek(newKek, newSalt, _ramDek, newWrap);
    mbedtls_platform_zeroize(newKek, sizeof(newKek));

    size_t written = 0;
    if (ok) {
        written = prefs.putBytes("dek_wrap", &newWrap, sizeof(newWrap));
    }
    prefs.end();
    return ok && (written == sizeof(newWrap));
}

bool PeerKeyStore::deriveStorageKey(const uint8_t myIdPriv[32], uint8_t outStorageKey[32]) const {
    if (!_unlocked) return false;
    static constexpr const char* kLabel = "Chatter2-LittleFS-v2";
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return mbedtls_md_hmac(md, myIdPriv, 32,
                           reinterpret_cast<const uint8_t*>(kLabel),
                           strlen(kLabel), outStorageKey) == 0;
}

bool PeerKeyStore::savePeer(uint64_t peerUid, const PeerRecord& rec) {
    if (!_unlocked || !isValidUid(peerUid)) return false;
    char key[15];
    formatPeerKey(peerUid, key);

    SealedPeerBlob blob{};
    if (!PowerCryptoGuards::fillHardwareRandom(blob.nonce, sizeof(blob.nonce))) {
        return false;
    }

    ChaChaPoly aead;
    aead.setKey(_ramDek, 32);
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

bool PeerKeyStore::loadPeer(uint64_t peerUid, PeerRecord& outRec) {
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
    aead.setKey(_ramDek, 32);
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

std::vector<uint64_t> PeerKeyStore::listSavedPeers() {
    std::vector<uint64_t> uids;
    if (!_unlocked) return uids;

    Preferences prefs;
    if (!prefs.begin(NS_PEERS, true)) return uids;
    String rawList = prefs.getString("index", "");
    prefs.end();

    int start = 0;
    while (start < static_cast<int>(rawList.length())) {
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

void PeerKeyStore::registerPeerInIndex(uint64_t peerUid) {
    if (!isValidUid(peerUid)) return;
    char hexUid[13];
    snprintf(hexUid, sizeof(hexUid), "%012llx",
             static_cast<unsigned long long>(peerUid & 0xFFFFFFFFFFFFULL));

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

bool PeerKeyStore::savePeerName(uint64_t peerUid, const char* name) {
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

bool PeerKeyStore::loadPeerName(uint64_t peerUid, char* outName, size_t maxLen) {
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

uint32_t PeerKeyStore::backoffSecForFails(uint32_t fails) {
    if (fails < 3)  return 0;
    if (fails == 3) return 5;
    if (fails == 4) return 15;
    if (fails == 5) return 30;
    if (fails == 6) return 60;
    if (fails == 7) return 120;
    return 300;
}

void PeerKeyStore::ensureFailStateLoaded() {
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

void PeerKeyStore::persistPinFails(uint32_t fails) {
    Preferences prefs;
    if (prefs.begin(NS_IDENTITY, false)) {
        prefs.putUInt("pin_fails", fails);
        prefs.end();
    }
}

void PeerKeyStore::recordFailedPinAttempt(uint32_t* outRetryWaitSec) {
    _pinFails++;
    persistPinFails(_pinFails);
    const uint32_t waitSec = backoffSecForFails(_pinFails);
    _lockoutUntilMs = (waitSec > 0) ? (millis() + waitSec * 1000UL) : 0;
    if (outRetryWaitSec) *outRetryWaitSec = waitSec;
}

void PeerKeyStore::clearFailedPinAttempts() {
    if (_pinFails != 0) {
        _pinFails = 0;
        persistPinFails(0);
    }
    _lockoutUntilMs = 0;
}

void PeerKeyStore::formatPeerKey(uint64_t uid, char outKey[15]) {
    snprintf(outKey, 15, "p_%012llx", static_cast<unsigned long long>(uid & 0xFFFFFFFFFFFFULL));
}
