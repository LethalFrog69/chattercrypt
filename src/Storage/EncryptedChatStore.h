#pragma once

#include <Arduino.h>
#include <LittleFS.h>
#include <ChaChaPoly.h>
#include <mbedtls/md.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <vector>
#include <string>
#include "AppEvents.h"
#include "PowerCryptoGuards.h"

struct ChatRecord {
    bool        outgoing;
    std::string text;
};

class EncryptedChatStore {
public:
    static constexpr size_t MAX_RECORD_PLAIN = MAX_APP_MSG_LEN + 1; // 797 B

    static bool beginWithKey(const uint8_t derivedStorageKey[32]) {
        if (!_mutex) _mutex = xSemaphoreCreateMutex();
        if (!_mutex || !derivedStorageKey) return false;

        if (!LittleFS.begin(true)) return false;
        if (!LittleFS.exists("/chats")) LittleFS.mkdir("/chats");

        memcpy(_storageKey, derivedStorageKey, 32);
        _ready = true;
        return true;
    }

    static bool appendMessage(uint64_t peerUid, bool outgoing,
                              const uint8_t* text, size_t len) {
        if (!_ready || !_mutex || len == 0 || len > MAX_APP_MSG_LEN) return false;
        if (xSemaphoreTake(_mutex, pdMS_TO_TICKS(500)) != pdTRUE) return false;

        char path[32];
        formatPath(peerUid, path);

        const uint16_t plainLen = static_cast<uint16_t>(len + 1);
        uint8_t plain[MAX_RECORD_PLAIN];
        plain[0] = outgoing ? 1 : 0;
        memcpy(plain + 1, text, len);

        uint8_t nonce[12];
        uint8_t cipher[MAX_RECORD_PLAIN];
        uint8_t tag[16];
        if (!PowerCryptoGuards::fillHardwareRandom(nonce, sizeof(nonce))) {
            memset(plain, 0, sizeof(plain));
            xSemaphoreGive(_mutex);
            return false;
        }

        uint8_t aad[22];
        memcpy(aad,      &peerUid,  8);
        memcpy(aad + 8,  nonce,     12);
        memcpy(aad + 20, &plainLen, 2);

        ChaChaPoly aead;
        aead.setKey(_storageKey, 32);
        aead.setIV(nonce, sizeof(nonce));
        aead.addAuthData(aad, sizeof(aad));
        aead.encrypt(cipher, plain, plainLen);
        aead.computeTag(tag, sizeof(tag));
        aead.clear();
        memset(plain, 0, sizeof(plain));

        bool ok = false;
        File f = LittleFS.open(path, FILE_APPEND);
        if (f) {
            size_t w = 0;
            w += f.write(nonce, sizeof(nonce));
            w += f.write(reinterpret_cast<const uint8_t*>(&plainLen), sizeof(plainLen));
            w += f.write(cipher, plainLen);
            w += f.write(tag, sizeof(tag));
            f.close();
            ok = (w == sizeof(nonce) + sizeof(plainLen) + plainLen + sizeof(tag));
        }

        xSemaphoreGive(_mutex);
        return ok;
    }

    static std::vector<ChatRecord> loadRecent(uint64_t peerUid, size_t maxCount = 20) {
        std::vector<ChatRecord> results;
        if (!_ready || !_mutex || xSemaphoreTake(_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
            return results;
        }

        char path[32];
        formatPath(peerUid, path);
        File f = LittleFS.open(path, FILE_READ);
        if (!f) {
            xSemaphoreGive(_mutex);
            return results;
        }

        while (f.available() >= 14) {
            uint8_t  nonce[12];
            uint16_t cipherLen = 0;
            if (f.read(nonce, 12) != 12) break;
            if (f.read(reinterpret_cast<uint8_t*>(&cipherLen), 2) != 2) break;
            if (cipherLen < 2 || cipherLen > MAX_RECORD_PLAIN) break;

            uint8_t cipher[MAX_RECORD_PLAIN];
            uint8_t plain[MAX_RECORD_PLAIN];
            uint8_t tag[16];
            if (f.read(cipher, cipherLen) != cipherLen) break;
            if (f.read(tag, 16) != 16) break;

            uint8_t aad[22];
            memcpy(aad,      &peerUid,   8);
            memcpy(aad + 8,  nonce,      12);
            memcpy(aad + 20, &cipherLen, 2);

            ChaChaPoly aead;
            aead.setKey(_storageKey, 32);
            aead.setIV(nonce, 12);
            aead.addAuthData(aad, sizeof(aad));
            aead.decrypt(plain, cipher, cipherLen);
            bool valid = aead.checkTag(tag, 16);
            aead.clear();

            if (valid) {
                ChatRecord rec;
                rec.outgoing = (plain[0] == 1);
                rec.text.assign(reinterpret_cast<const char*>(plain + 1), cipherLen - 1);
                results.push_back(std::move(rec));
                if (results.size() > maxCount) {
                    results.erase(results.begin());
                }
            }
            memset(plain, 0, sizeof(plain));
        }

        f.close();
        xSemaphoreGive(_mutex);
        return results;
    }

private:
    static inline SemaphoreHandle_t _mutex = nullptr;
    static inline bool    _ready = false;
    static inline uint8_t _storageKey[32]{};

    static void formatPath(uint64_t uid, char out[32]) {
        snprintf(out, 32, "/chats/%012llx.bin",
                 (unsigned long long)(uid & 0xFFFFFFFFFFFFULL));
    }
};
