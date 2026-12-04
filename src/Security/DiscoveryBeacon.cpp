#include "DiscoveryBeacon.h"
#include <Ed25519.h>
#include <cstddef>
#include <cstring>
#include "AppSettings.h"
#include "PowerCryptoGuards.h"

void DiscoveryBeacon::buildSigned(uint64_t myUid, const char* nickname,
                                  const uint8_t myIdPriv[32], const uint8_t myIdPub[32],
                                  BeaconPacket& outPkt) {
    CryptoBoostGuard boost;

    memset(&outPkt, 0, sizeof(outPkt));
    outPkt.type      = PKT_BEACON;
    outPkt.senderUid = myUid;
    strncpy(outPkt.nickname, nickname ? nickname : "", sizeof(outPkt.nickname) - 1);
    memcpy(outPkt.ed25519Pub, myIdPub, 32);
    outPkt.uptimeSec = millis() / 1000;

    constexpr size_t kSignedLen = offsetof(BeaconPacket, signature);
    Ed25519::sign(outPkt.signature, myIdPriv, myIdPub,
                  reinterpret_cast<const uint8_t*>(&outPkt), kSignedLen);
}

bool DiscoveryBeacon::verify(const uint8_t* data, size_t len, BeaconPacket& outPkt) {
    if (!data || len != sizeof(BeaconPacket) || data[0] != PKT_BEACON) return false;
    memcpy(&outPkt, data, sizeof(BeaconPacket));

    if (outPkt.senderUid == 0 || (outPkt.senderUid >> 48) != 0) return false;

    CryptoBoostGuard boost;
    constexpr size_t kSignedLen = offsetof(BeaconPacket, signature);
    if (!Ed25519::verify(outPkt.signature, outPkt.ed25519Pub,
                         reinterpret_cast<const uint8_t*>(&outPkt), kSignedLen)) {
        return false;
    }

    char rawName[sizeof(outPkt.nickname) + 1]{};
    memcpy(rawName, outPkt.nickname, sizeof(outPkt.nickname));
    rawName[sizeof(outPkt.nickname)] = '\0';
    AppSettings::sanitizeName(rawName, outPkt.nickname, outPkt.senderUid);
    return true;
}
