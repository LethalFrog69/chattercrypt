#pragma once

#include <Arduino.h>
#include <LittleFS.h>
#include <ChaChaPoly.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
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
    static constexpr size_t MAX_FILE_BYTES   = 24 * 1024;           // Compact peer log once >24 KB
    static constexpr size_t KEEP_RECORDS_MAX = 40;                  // Retain latest 40 records on compaction

    static bool beginWithKey(const uint8_t derivedStorageKey[32]) {
        if (!_mutex) _mutex = xSemaphoreCreateMutex();
        if (!_mutex || !derivedStorageKey) return false;

        if (!_fsMounted) {
            if (!LittleFS.begin(true)) return false;
            if (!LittleFS.exists("/chats")) LittleFS.mkdir("/chats");
            _fsMounted = true;
        }

        memcpy(_storageKey, derivedStorageKey, 32);
        _ready = true;
        return true;
    }

    static void lock() {
        _ready = false;
        if (_mutex && xSemaphoreTake(_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            mbedtls_platform_zeroize(_storageKey, sizeof(_storageKey));
            mbedtls_platform_zeroize(_plainBuf, sizeof(_plainBuf));
            mbedtls_platform_zeroize(_cipherBuf, sizeof(_cipherBuf));
            xSemaphoreGive(_mutex);
        } else {
            mbedtls_platform_zeroize(_storageKey, sizeof(_storageKey));
            mbedtls_platform_zeroize(_plainBuf, sizeof(_plainBuf));
            mbedtls_platform_zeroize(_cipherBuf, sizeof(_cipherBuf));
        }
    }

    static bool appendMessage(uint64_t peerUid, bool outgoing,
                              const uint8_t* text, size_t len) {
        if (!_ready || !_mutex || len == 0 || len > MAX_APP_MSG_LEN ||
            peerUid == 0 || (peerUid >> 48) != 0) return false;
        if (xSemaphoreTake(_mutex, pdMS_TO_TICKS(500)) != pdTRUE) return false;

        char path[32];
        formatPath(peerUid, path);

        const uint16_t plainLen = static_cast<uint16_t>(len + 1);
        _plainBuf[0] = outgoing ? 1 : 0;
        memcpy(_plainBuf + 1, text, len);

        uint8_t nonce[12];
        uint8_t tag[16];
        if (!PowerCryptoGuards::fillHardwareRandom(nonce, sizeof(nonce))) {
            mbedtls_platform_zeroize(_plainBuf, sizeof(_plainBuf));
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
        aead.encrypt(_cipherBuf, _plainBuf, plainLen);
        aead.computeTag(tag, sizeof(tag));
        aead.clear();
        mbedtls_platform_zeroize(_plainBuf, sizeof(_plainBuf));

        bool ok = false;
        size_t finalSize = 0;
        File f = LittleFS.open(path, FILE_APPEND);
        if (f) {
            size_t w = 0;
            w += f.write(nonce, sizeof(nonce));
            w += f.write(reinterpret_cast<const uint8_t*>(&plainLen), sizeof(plainLen));
            w += f.write(_cipherBuf, plainLen);
            w += f.write(tag, sizeof(tag));
            finalSize = f.size();
            f.close();
            ok = (w == sizeof(nonce) + sizeof(plainLen) + plainLen + sizeof(tag));
        }

        if (ok && finalSize > MAX_FILE_BYTES) {
            compactLocked(path);
        }

        xSemaphoreGive(_mutex);
        return ok;
    }

    static std::vector<ChatRecord> loadRecent(uint64_t peerUid, size_t maxCount = 20) {
        std::vector<ChatRecord> results;
        if (!_ready || !_mutex || peerUid == 0 || (peerUid >> 48) != 0 ||
            xSemaphoreTake(_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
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

            uint8_t tag[16];
            if (f.read(_cipherBuf, cipherLen) != cipherLen) break;
            if (f.read(tag, 16) != 16) break;

            uint8_t aad[22];
            memcpy(aad,      &peerUid,   8);
            memcpy(aad + 8,  nonce,      12);
            memcpy(aad + 20, &cipherLen, 2);

            ChaChaPoly aead;
            aead.setKey(_storageKey, 32);
            aead.setIV(nonce, 12);
            aead.addAuthData(aad, sizeof(aad));
            aead.decrypt(_plainBuf, _cipherBuf, cipherLen);
            bool valid = aead.checkTag(tag, 16);
            aead.clear();

            if (valid) {
                ChatRecord rec;
                rec.outgoing = (_plainBuf[0] == 1);
                rec.text.assign(reinterpret_cast<const char*>(_plainBuf + 1), cipherLen - 1);
                results.push_back(std::move(rec));
                if (results.size() > maxCount) {
                    results.erase(results.begin());
                }
            }
            mbedtls_platform_zeroize(_plainBuf, sizeof(_plainBuf));
        }

        f.close();
        xSemaphoreGive(_mutex);
        return results;
    }

private:
    static inline SemaphoreHandle_t _mutex = nullptr;
    static inline bool    _fsMounted = false;
    static inline bool    _ready = false;
    static inline uint8_t _storageKey[32]{};
    static inline uint8_t _plainBuf[MAX_RECORD_PLAIN]{};
    static inline uint8_t _cipherBuf[MAX_RECORD_PLAIN]{};

    static void formatPath(uint64_t uid, char out[32]) {
        snprintf(out, 32, "/chats/%012llx.bin",
                 (unsigned long long)(uid & 0xFFFFFFFFFFFFULL));
    }

    static void compactLocked(const char* path) {
        struct RecordSpan {
            size_t   offset;
            uint16_t cipherLen;
        };

        File src = LittleFS.open(path, FILE_READ);
        if (!src) return;

        std::vector<RecordSpan> spans;
        const size_t totalSize = src.size();
        while (src.position() + 14 <= totalSize) {
            const size_t recOffset = src.position();
            uint8_t  nonce[12];
            uint16_t cipherLen = 0;
            if (src.read(nonce, 12) != 12) break;
            if (src.read(reinterpret_cast<uint8_t*>(&cipherLen), 2) != 2) break;
            if (cipherLen < 2 || cipherLen > MAX_RECORD_PLAIN) break;
            if (recOffset + 14 + cipherLen + 16 > totalSize) break;
            if (!src.seek(recOffset + 14 + cipherLen + 16)) break;
            spans.push_back({recOffset, cipherLen});
        }

        if (spans.size() <= KEEP_RECORDS_MAX) {
            src.close();
            return;
        }

        static constexpr const char* kTmpPath = "/chats/compact.tmp";
        LittleFS.remove(kTmpPath);
        File dst = LittleFS.open(kTmpPath, FILE_WRITE);
        if (!dst) {
            src.close();
            return;
        }

        bool copyOk = true;
        const size_t startIdx = spans.size() - KEEP_RECORDS_MAX;
        for (size_t i = startIdx; i < spans.size(); i++) {
            const RecordSpan& sp = spans[i];
            uint8_t  nonce[12];
            uint16_t lenField = sp.cipherLen;
            uint8_t  tag[16];
            if (!src.seek(sp.offset) ||
                src.read(nonce, 12) != 12 ||
                src.read(reinterpret_cast<uint8_t*>(&lenField), 2) != 2 ||
                src.read(_cipherBuf, sp.cipherLen) != sp.cipherLen ||
                src.read(tag, 16) != 16) {
                copyOk = false;
                break;
            }
            size_t w = 0;
            w += dst.write(nonce, 12);
            w += dst.write(reinterpret_cast<const uint8_t*>(&lenField), 2);
            w += dst.write(_cipherBuf, sp.cipherLen);
            w += dst.write(tag, 16);
            if (w != 14 + sp.cipherLen + 16) {
                copyOk = false;
                break;
            }
        }

        src.close();
        dst.close();

        if (copyOk) {
            LittleFS.remove(path);
            LittleFS.rename(kTmpPath, path);
        } else {
            LittleFS.remove(kTmpPath);
        }
    }
};
