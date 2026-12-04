#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <vector>
#include <string>
#include "AppEvents.h"

struct ChatRecord {
    bool        outgoing;
    std::string text;
};

class EncryptedChatStore {
public:
    static constexpr size_t MAX_RECORD_PLAIN = MAX_APP_MSG_LEN + 1; // 797 B
    static constexpr size_t MAX_FILE_BYTES   = 24 * 1024;           // Compact peer log once >24 KB
    static constexpr size_t KEEP_RECORDS_MAX = 40;                  // Retain latest 40 records on compaction

    static bool beginWithKey(const uint8_t derivedStorageKey[32]);
    static void lock();
    static bool appendMessage(uint64_t peerUid, bool outgoing,
                              const uint8_t* text, size_t len);
    static std::vector<ChatRecord> loadRecent(uint64_t peerUid, size_t maxCount = 20);

private:
    static SemaphoreHandle_t _mutex;
    static bool              _fsMounted;
    static bool              _ready;
    static uint8_t           _storageKey[32];
    static uint8_t           _plainBuf[MAX_RECORD_PLAIN];
    static uint8_t           _cipherBuf[MAX_RECORD_PLAIN];

    static void formatPath(uint64_t uid, char out[32]);
    static void compactLocked(const char* path);
};
