#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace UnityStandalone {
inline int& testsRun()    { static int n = 0; return n; }
inline int& testsFailed() { static int n = 0; return n; }
inline bool& curFailed()  { static bool f = false; return f; }
inline const char*& curTest() { static const char* t = ""; return t; }

inline void fail(int line, const char* msg) {
    if (!curFailed()) {
        curFailed() = true;
        testsFailed()++;
    }
    std::fprintf(stderr, "  FAIL [%s:%d]: %s\n", curTest(), line, msg);
}
} // namespace UnityStandalone

#define UNITY_BEGIN() \
    do { UnityStandalone::testsRun() = 0; UnityStandalone::testsFailed() = 0; } while (0)

#define UNITY_END() \
    (std::printf("--------------------------------------------------\n" \
                 "%d Tests %d Failures 0 Ignored\n", \
                 UnityStandalone::testsRun(), UnityStandalone::testsFailed()), \
     UnityStandalone::testsFailed())

#define RUN_TEST(func) \
    do { \
        UnityStandalone::testsRun()++; \
        UnityStandalone::curFailed() = false; \
        UnityStandalone::curTest() = #func; \
        setUp(); \
        func(); \
        tearDown(); \
        if (!UnityStandalone::curFailed()) { \
            std::printf("  PASS %s\n", #func); \
        } \
    } while (0)

#define TEST_ASSERT_TRUE(cond) \
    do { if (!(cond)) { UnityStandalone::fail(__LINE__, "Expected TRUE: " #cond); return; } } while (0)
#define TEST_ASSERT_FALSE(cond) \
    do { if (cond) { UnityStandalone::fail(__LINE__, "Expected FALSE: " #cond); return; } } while (0)
#define TEST_ASSERT_NULL(ptr) \
    do { if ((ptr) != nullptr) { UnityStandalone::fail(__LINE__, "Expected NULL: " #ptr); return; } } while (0)
#define TEST_ASSERT_NOT_NULL(ptr) \
    do { if ((ptr) == nullptr) { UnityStandalone::fail(__LINE__, "Expected NOT NULL: " #ptr); return; } } while (0)
#define TEST_ASSERT_EQUAL(exp, act) \
    do { if (!((exp) == (act))) { UnityStandalone::fail(__LINE__, "Expected equal: " #exp " == " #act); return; } } while (0)
#define TEST_ASSERT_EQUAL_INT(exp, act) \
    do { if (static_cast<long long>(exp) != static_cast<long long>(act)) { \
        std::fprintf(stderr, "    expected %lld, got %lld\n", static_cast<long long>(exp), static_cast<long long>(act)); \
        UnityStandalone::fail(__LINE__, "TEST_ASSERT_EQUAL_INT"); return; } } while (0)
#define TEST_ASSERT_EQUAL_UINT8(exp, act)   TEST_ASSERT_EQUAL_INT(static_cast<uint8_t>(exp), static_cast<uint8_t>(act))
#define TEST_ASSERT_EQUAL_UINT16(exp, act)  TEST_ASSERT_EQUAL_INT(static_cast<uint16_t>(exp), static_cast<uint16_t>(act))
#define TEST_ASSERT_EQUAL_UINT32(exp, act)  TEST_ASSERT_EQUAL_INT(static_cast<uint32_t>(exp), static_cast<uint32_t>(act))
#define TEST_ASSERT_EQUAL_UINT64(exp, act) \
    do { if (static_cast<unsigned long long>(exp) != static_cast<unsigned long long>(act)) { \
        std::fprintf(stderr, "    expected %llu, got %llu\n", static_cast<unsigned long long>(exp), static_cast<unsigned long long>(act)); \
        UnityStandalone::fail(__LINE__, "TEST_ASSERT_EQUAL_UINT64"); return; } } while (0)
#define TEST_ASSERT_EQUAL_STRING(exp, act) \
    do { if (std::strcmp((exp), (act)) != 0) { \
        std::fprintf(stderr, "    expected \"%s\", got \"%s\"\n", (exp), (act)); \
        UnityStandalone::fail(__LINE__, "TEST_ASSERT_EQUAL_STRING"); return; } } while (0)
#define TEST_ASSERT_EQUAL_MEMORY(exp, act, len) \
    do { if (std::memcmp((exp), (act), (len)) != 0) { \
        UnityStandalone::fail(__LINE__, "Memory mismatch: " #exp " vs " #act); return; } } while (0)
#define TEST_FAIL_MESSAGE(msg) \
    do { UnityStandalone::fail(__LINE__, (msg)); return; } while (0)
