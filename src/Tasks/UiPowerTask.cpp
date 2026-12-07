#include "UiPowerTask.h"

#include <Arduino.h>
#include <lvgl.h>
#include <esp_adc_cal.h>
#include <soc/efuse_reg.h>
#include <mbedtls/platform_util.h>
#include "AppEvents.h"
#include "AppSettings.h"
#include "BoardPins.h"
#include "PowerCryptoGuards.h"
#include "../Hardware/DisplayAndKeypad.h"
#include "../Hardware/T9Keypad.h"
#include "../UI/ChatterAppUI.h"
#include "../Elements/SasDialog.h"

static constexpr uint32_t SCREEN_SLEEP_MS      = 15000;
static constexpr uint32_t BATTERY_POLL_MS      = 30000;
static constexpr uint32_t IDLE_POLL_CAP_MS     = 250;
static constexpr uint32_t LOCK_HOLD_SHOW_MS    = 300;
static constexpr uint32_t LOCK_HOLD_TRIGGER_MS = 1500;

namespace {
struct BatteryMonitorState {
    esp_adc_cal_characteristics_t calChars{};
    int16_t                       offsetMv = 0;
    bool                          isRev1   = false;
};

static BatteryMonitorState initBatteryMonitor() {
    BatteryMonitorState st{};
    st.isRev1 = (DisplayAndKeypad::hwRev >= 1);

    if (st.isRev1) {
        pinMode(BoardPins::BATTERY_ADC_REV1, INPUT);
        pinMode(BoardPins::BATTERY_CALIB_EN, OUTPUT);
        digitalWrite(BoardPins::BATTERY_CALIB_EN, LOW);
        pinMode(BoardPins::BATTERY_CALIB_READ, INPUT);

        analogSetPinAttenuation(BoardPins::BATTERY_ADC_REV1, ADC_2_5db);
        analogSetPinAttenuation(BoardPins::BATTERY_CALIB_READ, ADC_2_5db);
        esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_2_5, ADC_WIDTH_BIT_12, 0, &st.calChars);

        digitalWrite(BoardPins::BATTERY_CALIB_EN, HIGH);
        vTaskDelay(pdMS_TO_TICKS(100));
        float sumMv = 0.0f;
        for (int i = 0; i < 10; i++) {
            sumMv += esp_adc_cal_raw_to_voltage(
                static_cast<uint32_t>(PowerCryptoGuards::readBatteryRaw(BoardPins::BATTERY_CALIB_READ)),
                &st.calChars
            ) * 4.0f;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        digitalWrite(BoardPins::BATTERY_CALIB_EN, LOW);

        int32_t off = 2500 - static_cast<int32_t>(roundf(sumMv / 10.0f));
        st.offsetMv = (abs(off) < 1000) ? static_cast<int16_t>(off) : 0;
    } else {
        pinMode(BoardPins::BATTERY_ADC_REV0, INPUT);
        uint32_t upper = REG_GET_FIELD(EFUSE_BLK3_RDATA3_REG, EFUSE_RD_ADC1_TP_HIGH);
        uint32_t lower = REG_GET_FIELD(EFUSE_BLK3_RDATA3_REG, EFUSE_RD_ADC1_TP_LOW);
        int16_t rawOff = static_cast<int16_t>((upper << 7) | lower);
        st.offsetMv = (abs(rawOff) < 1000) ? rawOff : 0;
    }
    return st;
}

static int readBatteryPercent(const BatteryMonitorState& st) {
    const uint8_t pin = st.isRev1 ? BoardPins::BATTERY_ADC_REV1 : BoardPins::BATTERY_ADC_REV0;
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) {
        int raw = PowerCryptoGuards::readBatteryRaw(pin);
        if (raw < 0) return -1;
        sum += static_cast<uint32_t>(raw);
    }
    const int avgRaw = static_cast<int>(sum / 16);

    int32_t mv = 0;
    if (st.isRev1) {
        mv = static_cast<int32_t>(
            esp_adc_cal_raw_to_voltage(static_cast<uint32_t>(avgRaw), &st.calChars) * 4U
        ) + st.offsetMv;
    } else {
        mv = map(avgRaw, 720, 920, 3700, 4500) + st.offsetMv;
    }

    int32_t clamped = constrain(mv, 3700, 4500);
    return static_cast<int>(map(clamped, 3700, 4500, 0, 100));
}
} // namespace

#if CHATTER_DEBUG_CLI
static uint16_t shortUid16(uint64_t uid) {
    return static_cast<uint16_t>((uid >> 32) & 0xFFFF);
}

static void handleSerialLine(const char* rawLine, bool vaultUnlocked) {
    String line(rawLine);
    line.trim();
    if (line.length() == 0) return;

    if (line.equalsIgnoreCase("help")) {
        Serial.println("[CLI] Commands: help | pin <digits> | changepin <old> <new> | lock | beacon | peers | pair [4hex] | sas yes|no | send <text> | settings | name <text> | beep on|off");
        return;
    }

    if (line.startsWith("pin ")) {
        String p = line.substring(4);
        p.trim();
        if (p.length() < 6 || p.length() >= sizeof(RadioCmd::pin)) {
            Serial.println("[CLI] ERR: PIN must be 6-15 digits");
            return;
        }
        RadioCmd cmd{};
        cmd.type = RadioCmdType::UNLOCK_WITH_PIN;
        strncpy(cmd.pin, p.c_str(), sizeof(cmd.pin) - 1);
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        mbedtls_platform_zeroize(cmd.pin, sizeof(cmd.pin));
        Serial.println("[CLI] PIN unlock requested");
        return;
    }

    if (!vaultUnlocked) {
        Serial.println("[CLI] ERR: Vault locked");
        return;
    }

    if (line.equalsIgnoreCase("lock")) {
        RadioCmd cmd{};
        cmd.type = RadioCmdType::LOCK_VAULT;
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        Serial.println("[CLI] Vault lock requested");
        return;
    }

    if (line.startsWith("changepin ")) {
        String rest = line.substring(10);
        rest.trim();
        int sp = rest.indexOf(' ');
        if (sp <= 0) {
            Serial.println("[CLI] ERR: Usage: changepin <old> <new>");
            return;
        }
        String oldP = rest.substring(0, sp);
        String newP = rest.substring(sp + 1);
        oldP.trim();
        newP.trim();
        if (oldP.length() < 6 || oldP.length() >= sizeof(RadioCmd::pin) ||
            newP.length() < 6 || newP.length() >= sizeof(RadioCmd::newPin)) {
            Serial.println("[CLI] ERR: PINs must be 6-15 digits");
            return;
        }
        RadioCmd cmd{};
        cmd.type = RadioCmdType::CHANGE_PIN;
        strncpy(cmd.pin,    oldP.c_str(), sizeof(cmd.pin) - 1);
        strncpy(cmd.newPin, newP.c_str(), sizeof(cmd.newPin) - 1);
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        mbedtls_platform_zeroize(cmd.pin, sizeof(cmd.pin));
        mbedtls_platform_zeroize(cmd.newPin, sizeof(cmd.newPin));
        Serial.println("[CLI] PIN change requested");
        return;
    }

    if (line.equalsIgnoreCase("settings")) {
        AppSettingsData cfg = AppSettings::get();
        char lockBuf[12];
        AppSettings::formatAutoLockLabel(cfg.autoLockSec, lockBuf, sizeof(lockBuf));
        Serial.printf("[CLI] Settings: name=%s sleep=%us pair=%us sas=%us lock=%s beep=%s\n",
                      cfg.deviceName,
                      static_cast<unsigned int>(cfg.screenSleepSec),
                      static_cast<unsigned int>(cfg.pairWindowSec),
                      static_cast<unsigned int>(cfg.sasTimeoutSec),
                      lockBuf,
                      cfg.msgBeep ? "ON" : "OFF");
        return;
    }

    if (line.startsWith("name ")) {
        AppSettingsData cfg = AppSettings::get();
        String nm = line.substring(5);
        nm.trim();
        strncpy(cfg.deviceName, nm.c_str(), sizeof(cfg.deviceName) - 1);
        cfg.deviceName[sizeof(cfg.deviceName) - 1] = '\0';
        AppSettings::save(cfg);
        AppSettingsData saved = AppSettings::get();
        Serial.printf("[CLI] Name set to: %s\n", saved.deviceName);
        return;
    }

    if (line.equalsIgnoreCase("beep on") || line.equalsIgnoreCase("beep off")) {
        AppSettingsData cfg = AppSettings::get();
        cfg.msgBeep = line.equalsIgnoreCase("beep on");
        AppSettings::save(cfg);
        if (cfg.msgBeep) DisplayAndKeypad::playConfirmChirp();
        Serial.printf("[CLI] Msg beep %s\n", cfg.msgBeep ? "ON" : "OFF");
        return;
    }

    if (line.equalsIgnoreCase("beacon")) {
        RadioCmd cmd{};
        cmd.type = RadioCmdType::SEND_BEACON;
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        return;
    }

    if (line.equalsIgnoreCase("peers")) {
        ChatterAppUI::printPeersToSerial();
        return;
    }

    if (line.equalsIgnoreCase("pair") || line.startsWith("pair ")) {
        uint16_t sid = 0;
        if (line.length() > 5) {
            sid = static_cast<uint16_t>(strtoul(line.substring(5).c_str(), nullptr, 16));
        }
        uint64_t uid = ChatterAppUI::findPeerUid(sid);
        if (uid == 0) {
            Serial.println("[CLI] ERR: No peer found (run beacon first)");
            return;
        }
        RadioCmd cmd{};
        cmd.type    = RadioCmdType::START_PAIRING;
        cmd.peerUid = uid;
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        Serial.printf("[CLI] Pairing started with %04X\n", static_cast<unsigned int>(shortUid16(uid)));
        return;
    }

    if (line.equalsIgnoreCase("sas yes") || line.equalsIgnoreCase("sas no")) {
        bool accept = line.equalsIgnoreCase("sas yes");
        SasDialog::close();
        RadioCmd cmd{};
        cmd.type        = RadioCmdType::CONFIRM_SAS;
        cmd.sasAccepted = accept;
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        Serial.printf("[CLI] SAS %s\n", accept ? "ACCEPTED" : "REJECTED");
        return;
    }

    if (line.startsWith("send ")) {
        String text = line.substring(5);
        uint64_t uid = ChatterAppUI::findPeerUid(0);
        if (uid == 0) {
            Serial.println("[CLI] ERR: No paired peer selected");
            return;
        }
        if (text.length() == 0 || text.length() > MAX_APP_MSG_LEN) {
            Serial.println("[CLI] ERR: Message empty or too long");
            return;
        }
        uint32_t msgId = esp_random();
        if (msgId == 0) msgId = 1;
        RadioCmd cmd{};
        cmd.type    = RadioCmdType::SEND_MESSAGE;
        cmd.peerUid = uid;
        cmd.msgId   = msgId;
        cmd.len     = static_cast<uint16_t>(text.length());
        memcpy(cmd.payload, text.c_str(), cmd.len);
        if (xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) {
            Serial.printf("[CLI] TX queued to %04X id=%08lX\n",
                          static_cast<unsigned int>(shortUid16(uid)),
                          static_cast<unsigned long>(msgId));
        }
        return;
    }

    Serial.println("[CLI] Unknown command (try 'help')");
}

static void pollSerialConsole(bool vaultUnlocked, uint32_t& lastUserInputMs) {
    static char   buf[256];
    static size_t pos = 0;

    if (Serial.available() > 0) {
        PowerCryptoGuards::holdCliNoSleep(180000);
    }

    while (Serial.available() > 0) {
        int c = Serial.read();
        if (c < 0) break;
        if (c == '\r') continue;
        if (c == '\n') {
            buf[pos] = '\0';
            pos = 0;
            lastUserInputMs = millis();
            handleSerialLine(buf, vaultUnlocked);
            mbedtls_platform_zeroize(buf, sizeof(buf));
            Serial.flush();
        } else if (pos + 1 < sizeof(buf)) {
            buf[pos++] = static_cast<char>(c);
        }
    }

    PowerCryptoGuards::serviceCliNoSleep();
}
#endif

void uiPowerTask(void* /*param*/) {
    bool     displayAwake      = true;
    bool     vaultUnlocked     = false;
    bool     rHoldOverlayShown = false;
    uint32_t lastActivityMs    = millis();
    uint32_t lastUserInputMs   = lastActivityMs;
    uint32_t lastBatteryMs     = 0;
    uint32_t rHoldStartMs      = 0;
    const BatteryMonitorState batState = initBatteryMonitor();

#if CHATTER_DEBUG_CLI
    Serial.setRxFIFOFull(1);
    Serial.println("[CLI] Ready (type 'help')");
    Serial.flush();
#endif

    static UiEvent evt{};
    for (;;) {
        bool uiDirty = false;
#if CHATTER_DEBUG_CLI
        pollSerialConsole(vaultUnlocked, lastUserInputMs);
#endif

        // 1. Drain all pending Core 0 events
        while (xQueueReceive(gUiQueue, &evt, 0) == pdTRUE) {
            uiDirty = true;
            if (evt.type != UiEventType::VAULT_LOCKED &&
                evt.type != UiEventType::LINK_QUALITY) {
                lastActivityMs = millis();
                if (!displayAwake) {
                    DisplayAndKeypad::setDisplayPower(true);
                    displayAwake = true;
                }
            }

            switch (evt.type) {
                case UiEventType::SHOW_SAS:
#if CHATTER_DEBUG_CLI
                    Serial.printf("[CLI] SAS %04X CODE=%03lu %03lu\n",
                                  static_cast<unsigned int>(shortUid16(evt.peerUid)),
                                  static_cast<unsigned long>(evt.sasCode / 1000),
                                  static_cast<unsigned long>(evt.sasCode % 1000));
#endif
                    ChatterAppUI::showSasPrompt(evt.peerUid, evt.sasCode);
                    break;

                case UiEventType::MSG_RECEIVED:
#if CHATTER_DEBUG_CLI
                    Serial.printf("[CLI] RX from %04X: %.*s\n",
                                  static_cast<unsigned int>(shortUid16(evt.peerUid)),
                                  static_cast<int>(evt.len),
                                  reinterpret_cast<const char*>(evt.payload));
#endif
                    if (AppSettings::get().msgBeep) {
                        DisplayAndKeypad::playMessageBeep();
                    }
                    ChatterAppUI::onIncomingMessage(evt.peerUid, evt.payload, evt.len);
                    break;

                case UiEventType::MSG_DELIVERY_STATUS:
#if CHATTER_DEBUG_CLI
                    Serial.printf("[CLI] TX id=%08lX %s\n",
                                  static_cast<unsigned long>(evt.msgId),
                                  evt.success ? "DELIVERED" : "FAILED");
#endif
                    ChatterAppUI::onDeliveryStatus(evt.msgId, evt.success);
                    break;

                case UiEventType::PAIR_RESULT:
#if CHATTER_DEBUG_CLI
                    Serial.printf("[CLI] PAIR %04X %s\n",
                                  static_cast<unsigned int>(shortUid16(evt.peerUid)),
                                  evt.success ? "SUCCESS" : "FAILED");
#endif
                    ChatterAppUI::onPairResult(evt.peerUid, evt.success);
                    break;

                case UiEventType::PIN_STATUS:
                    vaultUnlocked = evt.success;
                    if (evt.success) lastUserInputMs = millis();
#if CHATTER_DEBUG_CLI
                    if (evt.success) {
                        Serial.println("[CLI] PIN UNLOCKED");
                    } else if (evt.retryWaitSec > 0) {
                        Serial.printf("[CLI] PIN FAILED (wait %lus)\n",
                                      static_cast<unsigned long>(evt.retryWaitSec));
                    } else {
                        Serial.println("[CLI] PIN FAILED");
                    }
#endif
                    ChatterAppUI::onPinResult(evt.success, evt.retryWaitSec);
                    break;

                case UiEventType::PIN_CHANGE_RESULT:
#if CHATTER_DEBUG_CLI
                    if (evt.success) {
                        Serial.println("[CLI] PIN CHANGED");
                    } else if (evt.retryWaitSec > 0) {
                        Serial.printf("[CLI] PIN CHANGE FAILED (wait %lus)\n",
                                      static_cast<unsigned long>(evt.retryWaitSec));
                    } else {
                        Serial.println("[CLI] PIN CHANGE FAILED");
                    }
#endif
                    ChatterAppUI::onPinChangeResult(evt.success, evt.retryWaitSec);
                    break;

                case UiEventType::VAULT_LOCKED:
                    vaultUnlocked = false;
#if CHATTER_DEBUG_CLI
                    Serial.println("[CLI] VAULT LOCKED");
#endif
                    ChatterAppUI::onVaultLocked();
                    break;

                case UiEventType::DISCOVERY_STATE:
#if CHATTER_DEBUG_CLI
                    if (evt.success) {
                        Serial.printf("[CLI] DISCOVERY OPEN (%us)\n",
                                      static_cast<unsigned int>(AppSettings::get().pairWindowSec));
                    } else {
                        Serial.println("[CLI] DISCOVERY CLOSED");
                    }
#endif
                    ChatterAppUI::onDiscoveryState(evt.success);
                    break;

                case UiEventType::PEER_DISCOVERED:
#if CHATTER_DEBUG_CLI
                    Serial.printf("[CLI] PEER %04X %s %s\n",
                                  static_cast<unsigned int>(shortUid16(evt.peerUid)),
                                  evt.nickname,
                                  evt.success ? "(PAIRED)" : "(NEW)");
#endif
                    ChatterAppUI::addOrUpdatePeer(evt.peerUid, evt.nickname, evt.success);
                    break;

                case UiEventType::LINK_QUALITY:
                    ChatterAppUI::onLinkQuality(evt.peerUid, evt.rssi10, evt.snr10);
                    break;

                case UiEventType::KEYPAD_ACTIVITY:
                    break;
            }
#if CHATTER_DEBUG_CLI
            Serial.flush();
#endif
        }

        // 2. Poll 74HC165 keypad & route to T9 if composer is focused
        if (DisplayAndKeypad::pollActivity()) {
            uiDirty         = true;
            lastActivityMs  = millis();
            lastUserInputMs = lastActivityMs;
            if (!displayAwake) {
                DisplayAndKeypad::setDisplayPower(true);
                displayAwake = true;
            }
            lv_obj_t* composer = ChatterAppUI::activeComposer();
            bool consumed = T9Keypad::handleKeyMask(
                DisplayAndKeypad::currentMask(),
                composer,
                ChatterAppUI::isPinComposer(composer)
            );
            DisplayAndKeypad::suppressLvglNav = consumed;
            if (consumed) ChatterAppUI::updateT9Indicator();
        }
        T9Keypad::checkTimeout();

        // 3. Periodic mutex-safe battery polling (Rev 0 / Rev 1 ADC1)
        const uint32_t now = millis();
        const bool rHeld = vaultUnlocked &&
                           ((DisplayAndKeypad::currentMask() & (1U << BoardPins::BTN_R)) != 0);
        if (rHeld) {
            if (rHoldStartMs == 0) {
                rHoldStartMs = now;
            } else {
                const uint32_t heldMs = now - rHoldStartMs;
                if (heldMs >= LOCK_HOLD_TRIGGER_MS) {
                    rHoldStartMs      = 0;
                    rHoldOverlayShown = false;
                    vaultUnlocked     = false;
                    ChatterAppUI::setLockHoldProgress(-1);
                    RadioCmd lcmd{};
                    lcmd.type = RadioCmdType::LOCK_VAULT;
                    xQueueSend(gRadioQueue, &lcmd, pdMS_TO_TICKS(50));
                    uiDirty = true;
                } else if (heldMs >= LOCK_HOLD_SHOW_MS) {
                    int pct = static_cast<int>(
                        ((heldMs - LOCK_HOLD_SHOW_MS) * 100UL) /
                        (LOCK_HOLD_TRIGGER_MS - LOCK_HOLD_SHOW_MS)
                    );
                    ChatterAppUI::setLockHoldProgress(pct);
                    rHoldOverlayShown = true;
                    uiDirty = true;
                }
            }
        } else if (rHoldStartMs != 0 || rHoldOverlayShown) {
            rHoldStartMs = 0;
            if (rHoldOverlayShown) {
                ChatterAppUI::setLockHoldProgress(-1);
                rHoldOverlayShown = false;
                uiDirty = true;
            }
        }

        if (displayAwake && (now - lastBatteryMs >= BATTERY_POLL_MS || lastBatteryMs == 0)) {
            int pct = readBatteryPercent(batState);
            if (pct >= 0) {
                ChatterAppUI::updateBattery(pct);
                uiDirty = true;
            }
            lastBatteryMs = now;
        }

        // 4. Auto-sleep backlight & ST7735 panel after configured idle timeout
        const uint32_t sleepMs = static_cast<uint32_t>(AppSettings::get().screenSleepSec) * 1000UL;
        if (displayAwake && sleepMs > 0 && (now - lastActivityMs >= sleepMs)) {
            DisplayAndKeypad::setDisplayPower(false);
            displayAwake = false;
        }

        // 5. Auto-lock vault & zeroise RAM keys after configured inactivity timeout
        const uint32_t lockMs = static_cast<uint32_t>(AppSettings::get().autoLockSec) * 1000UL;
        if (vaultUnlocked && lockMs > 0 && (now - lastUserInputMs >= lockMs)) {
            vaultUnlocked = false;
            RadioCmd lcmd{};
            lcmd.type = RadioCmdType::LOCK_VAULT;
            xQueueSend(gRadioQueue, &lcmd, pdMS_TO_TICKS(50));
        }

        // 5. Event-driven LVGL refresh & optimal FreeRTOS sleep timeout
        TickType_t sleepTicks = pdMS_TO_TICKS(PowerCryptoGuards::isCliNoSleepHeld() ? 50 : 150);
        if (displayAwake) {
            uint32_t nextMs = lv_timer_handler();
            if (nextMs == LV_NO_TIMER_READY || nextMs > IDLE_POLL_CAP_MS) {
                nextMs = IDLE_POLL_CAP_MS;
            }
            uint32_t t9Ms = T9Keypad::msUntilCommit();
            if (t9Ms > 0 && t9Ms < nextMs) nextMs = t9Ms;
            uint32_t awakeMs = uiDirty ? 10 : nextMs;
            if (rHoldStartMs != 0 && awakeMs > 30) awakeMs = 30;
            if (PowerCryptoGuards::isCliNoSleepHeld() && awakeMs > 50) awakeMs = 50;
            sleepTicks = pdMS_TO_TICKS(awakeMs);
        }

        if (xQueuePeek(gUiQueue, &evt, sleepTicks) == pdTRUE) {
            continue;
        }
    }
}
