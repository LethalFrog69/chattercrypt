#include <unity.h>
#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <lvgl.h>
#include <cstdio>
#include <cstring>
#include "AppSettings.h"
#include "BoardPins.h"
#include "PowerCryptoGuards.h"
#include "Hardware/T9Keypad.h"
#include "Storage/EncryptedChatStore.h"

void setUp() {
    MockClock::setMs(1000);
    MockRng::reset(0x0102030405060708ULL);
    MockPrefs::reset();
    MockLittleFS::reset();
    T9Keypad::reset();
    EncryptedChatStore::lock();
}

void tearDown() {}

static void test_encrypted_chat_store_roundtrip_tamper_and_compaction() {
    uint8_t key[32]{};
    PowerCryptoGuards::fillHardwareRandom(key, 32);

    const uint64_t peer = 0x0000AABBCCDDEEFFULL;
    const uint8_t m1[] = "Hello";
    const uint8_t m2[] = "World";

    TEST_ASSERT_FALSE(EncryptedChatStore::appendMessage(peer, true, m1, 5));
    TEST_ASSERT_EQUAL_UINT32(0, EncryptedChatStore::loadRecent(peer).size());

    TEST_ASSERT_TRUE(EncryptedChatStore::beginWithKey(key));
    TEST_ASSERT_FALSE(EncryptedChatStore::appendMessage(0, true, m1, 5));
    TEST_ASSERT_FALSE(EncryptedChatStore::appendMessage(1ULL << 48, true, m1, 5));
    TEST_ASSERT_FALSE(EncryptedChatStore::appendMessage(peer, true, m1, 0));

    TEST_ASSERT_TRUE(EncryptedChatStore::appendMessage(peer, true, m1, 5));
    TEST_ASSERT_TRUE(EncryptedChatStore::appendMessage(peer, false, m2, 5));

    auto recs = EncryptedChatStore::loadRecent(peer, 10);
    TEST_ASSERT_EQUAL_UINT32(2, recs.size());
    TEST_ASSERT_TRUE(recs[0].outgoing);
    TEST_ASSERT_EQUAL_STRING("Hello", recs[0].text.c_str());
    TEST_ASSERT_FALSE(recs[1].outgoing);
    TEST_ASSERT_EQUAL_STRING("World", recs[1].text.c_str());

    auto* raw = MockLittleFS::rawFile("/chats/aabbccddeeff.bin");
    TEST_ASSERT_NOT_NULL(raw);
    (*raw)[15] ^= 0xFF;
    recs = EncryptedChatStore::loadRecent(peer, 10);
    TEST_ASSERT_EQUAL_UINT32(1, recs.size());
    TEST_ASSERT_EQUAL_STRING("World", recs[0].text.c_str());

    // Compaction test: 49 records x 511B = 25,039B (> 24 KB) triggers compaction, retaining latest 40 records
    MockLittleFS::reset();
    for (int i = 0; i < 49; i++) {
        char buf[500]{};
        std::snprintf(buf, sizeof(buf), "MSG-%03d-", i);
        size_t pfxLen = std::strlen(buf);
        std::memset(buf + pfxLen, 'X', 480 - pfxLen);
        TEST_ASSERT_TRUE(EncryptedChatStore::appendMessage(
            peer, (i % 2) == 0, reinterpret_cast<const uint8_t*>(buf), 480));
    }

    auto afterCompact = EncryptedChatStore::loadRecent(peer, 100);
    TEST_ASSERT_EQUAL_UINT32(EncryptedChatStore::KEEP_RECORDS_MAX, afterCompact.size());
    TEST_ASSERT_TRUE(afterCompact.front().text.rfind("MSG-009-", 0) == 0);
    TEST_ASSERT_TRUE(afterCompact.back().text.rfind("MSG-048-", 0) == 0);

    auto* compactedRaw = MockLittleFS::rawFile("/chats/aabbccddeeff.bin");
    TEST_ASSERT_NOT_NULL(compactedRaw);
    TEST_ASSERT_TRUE(compactedRaw->size() < EncryptedChatStore::MAX_FILE_BYTES);
}

static void test_app_settings_sanitize_cycle_and_nvs_clamp() {
    const uint64_t uid = 0x0000BC6611223344ULL;
    char out[16]{};

    AppSettings::defaultName(uid, out);
    TEST_ASSERT_EQUAL_STRING("Chatter-BC66", out);

    AppSettings::sanitizeName("  \x01Hello\tWorld!\x7F  ", out, uid);
    TEST_ASSERT_EQUAL_STRING("HelloWorld!", out);

    AppSettings::sanitizeName("0123456789ABCDEFGH", out, uid);
    TEST_ASSERT_EQUAL_STRING("0123456789ABCDE", out);

    AppSettings::sanitizeName("  \x01\x02  ", out, uid);
    TEST_ASSERT_EQUAL_STRING("Chatter-BC66", out);

    TEST_ASSERT_EQUAL_UINT16(30,  AppSettings::nextScreenSleep(15));
    TEST_ASSERT_EQUAL_UINT16(0,   AppSettings::nextScreenSleep(120));
    TEST_ASSERT_EQUAL_UINT16(15,  AppSettings::nextScreenSleep(0));
    TEST_ASSERT_EQUAL_UINT16(120, AppSettings::nextPairWindow(60));
    TEST_ASSERT_EQUAL_UINT16(60,  AppSettings::nextPairWindow(180));
    TEST_ASSERT_EQUAL_UINT16(90,  AppSettings::nextSasTimeout(60));
    TEST_ASSERT_EQUAL_UINT16(600, AppSettings::nextAutoLock(300));
    TEST_ASSERT_EQUAL_UINT16(0,   AppSettings::nextAutoLock(1800));

    char lbl[16]{};
    AppSettings::formatSleepLabel(0, lbl, sizeof(lbl));
    TEST_ASSERT_EQUAL_STRING("Never", lbl);
    AppSettings::formatSleepLabel(120, lbl, sizeof(lbl));
    TEST_ASSERT_EQUAL_STRING("2m", lbl);
    AppSettings::formatSleepLabel(30, lbl, sizeof(lbl));
    TEST_ASSERT_EQUAL_STRING("30s", lbl);
    AppSettings::formatAutoLockLabel(900, lbl, sizeof(lbl));
    TEST_ASSERT_EQUAL_STRING("15m", lbl);

    AppSettings::load(uid);
    AppSettingsData d = AppSettings::get();
    TEST_ASSERT_EQUAL_STRING("Chatter-BC66", d.deviceName);
    TEST_ASSERT_EQUAL_UINT16(15, d.screenSleepSec);
    TEST_ASSERT_EQUAL_UINT16(300, d.autoLockSec);

    std::strncpy(d.deviceName, "Ben", sizeof(d.deviceName));
    d.screenSleepSec = 999;
    d.pairWindowSec  = 120;
    d.sasTimeoutSec  = 120;
    d.autoLockSec    = 600;
    d.msgBeep        = false;
    TEST_ASSERT_TRUE(AppSettings::save(d));

    AppSettings::load(uid);
    AppSettingsData reloaded = AppSettings::get();
    TEST_ASSERT_EQUAL_STRING("Ben", reloaded.deviceName);
    TEST_ASSERT_EQUAL_UINT16(15, reloaded.screenSleepSec);
    TEST_ASSERT_EQUAL_UINT16(120, reloaded.pairWindowSec);
    TEST_ASSERT_EQUAL_UINT16(120, reloaded.sasTimeoutSec);
    TEST_ASSERT_EQUAL_UINT16(600, reloaded.autoLockSec);
    TEST_ASSERT_FALSE(reloaded.msgBeep);
}

static void pressAndRelease(uint8_t bit, lv_obj_t* ta, bool numericOnly = false) {
    T9Keypad::handleKeyMask(static_cast<uint16_t>(1U << bit), ta, numericOnly);
    T9Keypad::handleKeyMask(0, ta, numericOnly);
}

static void test_t9_keypad_multitap_timeout_modes_and_numeric() {
    lv_obj_t ta{};
    TEST_ASSERT_EQUAL_STRING("abc", T9Keypad::modeLabel());

    pressAndRelease(BoardPins::BTN_2, &ta);
    TEST_ASSERT_EQUAL_STRING("a", ta.text.c_str());
    MockClock::advanceMs(200);
    pressAndRelease(BoardPins::BTN_2, &ta);
    TEST_ASSERT_EQUAL_STRING("b", ta.text.c_str());
    MockClock::advanceMs(200);
    pressAndRelease(BoardPins::BTN_2, &ta);
    TEST_ASSERT_EQUAL_STRING("c", ta.text.c_str());

    TEST_ASSERT_EQUAL_UINT32(T9Keypad::COMMIT_TIMEOUT_MS, T9Keypad::msUntilCommit());
    MockClock::advanceMs(T9Keypad::COMMIT_TIMEOUT_MS);
    T9Keypad::checkTimeout();
    TEST_ASSERT_EQUAL_UINT32(0, T9Keypad::msUntilCommit());
    pressAndRelease(BoardPins::BTN_2, &ta);
    TEST_ASSERT_EQUAL_STRING("ca", ta.text.c_str());

    pressAndRelease(BoardPins::BTN_R, &ta);
    TEST_ASSERT_EQUAL_STRING("ABC", T9Keypad::modeLabel());
    pressAndRelease(BoardPins::BTN_3, &ta);
    TEST_ASSERT_EQUAL_STRING("caD", ta.text.c_str());

    pressAndRelease(BoardPins::BTN_R, &ta);
    TEST_ASSERT_EQUAL_STRING("123", T9Keypad::modeLabel());
    pressAndRelease(BoardPins::BTN_9, &ta);
    TEST_ASSERT_EQUAL_STRING("caD9", ta.text.c_str());

    pressAndRelease(BoardPins::BTN_L, &ta);
    TEST_ASSERT_EQUAL_STRING("caD", ta.text.c_str());

    lv_obj_t pinTa{};
    T9Keypad::reset();
    pressAndRelease(BoardPins::BTN_R, &pinTa, true);
    TEST_ASSERT_EQUAL_STRING("abc", T9Keypad::modeLabel());
    pressAndRelease(BoardPins::BTN_1, &pinTa, true);
    pressAndRelease(BoardPins::BTN_2, &pinTa, true);
    pressAndRelease(BoardPins::BTN_0, &pinTa, true);
    TEST_ASSERT_EQUAL_STRING("120", pinTa.text.c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_encrypted_chat_store_roundtrip_tamper_and_compaction);
    RUN_TEST(test_app_settings_sanitize_cycle_and_nvs_clamp);
    RUN_TEST(test_t9_keypad_multitap_timeout_modes_and_numeric);
    return UNITY_END();
}
