#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#ifndef CHATTER_DEBUG_CLI
#define CHATTER_DEBUG_CLI 0
#endif

static constexpr size_t MAX_APP_MSG_LEN = 796; // 4 chunks x 199 bytes

enum class RadioCmdType : uint8_t {
    DIO1_RX_IRQ,
    UNLOCK_WITH_PIN,     // Derives RAM KEK via PBKDF2-HMAC-SHA256 & unwraps Master DEK
    CHANGE_PIN,          // Verifies current PIN & atomically re-wraps Master DEK
    SEND_MESSAGE,
    START_PAIRING,
    CONFIRM_SAS,
    SEND_BEACON,
    SET_DISCOVERY_WINDOW, // Enables/extends 60-second window for 0xA0 beacons & 0xA1 pairing
    LOCK_VAULT
};

struct RadioCmd {
    RadioCmdType  type;
    uint64_t      peerUid;
    uint32_t      msgId;
    uint32_t      durationMs;
    bool          sasAccepted;
    char          pin[16];
    char          newPin[16];
    uint16_t      len;
    uint8_t       payload[MAX_APP_MSG_LEN];
};

enum class UiEventType : uint8_t {
    KEYPAD_ACTIVITY,
    PIN_STATUS,          // Reports whether PIN setup/unlock succeeded (success = true)
    PIN_CHANGE_RESULT,   // Reports whether Change PIN succeeded (success = true)
    DISCOVERY_STATE,     // Reports whether 60s discovery/pairing window is active
    MSG_RECEIVED,
    MSG_DELIVERY_STATUS,
    SHOW_SAS,
    PAIR_RESULT,
    PEER_DISCOVERED,
    LINK_QUALITY,
    VAULT_LOCKED
};

struct UiEvent {
    UiEventType type;
    uint64_t    peerUid;
    uint32_t    msgId;
    uint32_t    sasCode;
    uint32_t    retryWaitSec;
    bool        success;
    int16_t     rssi10;
    int16_t     snr10;
    char        nickname[16];
    uint16_t    len;
    uint8_t     payload[MAX_APP_MSG_LEN];
};

extern QueueHandle_t gRadioQueue;
extern QueueHandle_t gUiQueue;
