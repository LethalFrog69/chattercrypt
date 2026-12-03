#pragma once

#include <Arduino.h>
#include <lvgl.h>
#include <esp_adc_cal.h>
#include <soc/efuse_reg.h>
#include "AppEvents.h"
#include "BoardPins.h"
#include "PowerCryptoGuards.h"
#include "../Hardware/DisplayAndKeypad.h"
#include "../Hardware/T9Keypad.h"
#include "../UI/ChatterAppUI.h"

static constexpr uint32_t SCREEN_SLEEP_MS  = 15000;
static constexpr uint32_t BATTERY_POLL_MS  = 30000;
static constexpr uint32_t IDLE_POLL_CAP_MS = 250;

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

static void uiPowerTask(void* /*param*/) {
    bool     displayAwake    = true;
    uint32_t lastActivityMs  = millis();
    uint32_t lastBatteryMs   = 0;
    const BatteryMonitorState batState = initBatteryMonitor();

    UiEvent evt{};
    for (;;) {
        bool uiDirty = false;

        // 1. Drain all pending Core 0 events
        while (xQueueReceive(gUiQueue, &evt, 0) == pdTRUE) {
            uiDirty        = true;
            lastActivityMs = millis();
            if (!displayAwake) {
                DisplayAndKeypad::setDisplayPower(true);
                displayAwake = true;
            }

            switch (evt.type) {
                case UiEventType::SHOW_SAS:
                    ChatterAppUI::showSasPrompt(evt.peerUid, evt.sasCode);
                    break;

                case UiEventType::MSG_RECEIVED:
                    ChatterAppUI::onIncomingMessage(evt.peerUid, evt.payload, evt.len);
                    break;

                case UiEventType::MSG_DELIVERY_STATUS:
                    ChatterAppUI::onDeliveryStatus(evt.msgId, evt.success);
                    break;

                case UiEventType::PAIR_RESULT:
                    ChatterAppUI::onPairResult(evt.peerUid, evt.success);
                    break;

                case UiEventType::PIN_STATUS:
                    ChatterAppUI::onPinResult(evt.success);
                    break;

                case UiEventType::DISCOVERY_STATE:
                    ChatterAppUI::onDiscoveryState(evt.success);
                    break;

                case UiEventType::PEER_DISCOVERED:
                    ChatterAppUI::addOrUpdatePeer(evt.peerUid, evt.nickname, evt.success);
                    break;

                case UiEventType::RANGE_UPDATE:
                    ChatterAppUI::onRangeUpdate(evt.range);
                    break;

                case UiEventType::KEYPAD_ACTIVITY:
                    break;
            }
        }

        // 2. Poll 74HC165 keypad & route to T9 if composer is focused
        if (DisplayAndKeypad::pollActivity()) {
            uiDirty        = true;
            lastActivityMs = millis();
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
        if (displayAwake && (now - lastBatteryMs >= BATTERY_POLL_MS || lastBatteryMs == 0)) {
            int pct = readBatteryPercent(batState);
            if (pct >= 0) {
                ChatterAppUI::updateBattery(pct);
                uiDirty = true;
            }
            lastBatteryMs = now;
        }

        // 4. Auto-sleep backlight & ST7735 panel after 15 s idle
        if (displayAwake && (now - lastActivityMs >= SCREEN_SLEEP_MS)) {
            DisplayAndKeypad::setDisplayPower(false);
            displayAwake = false;
        }

        // 5. Event-driven LVGL refresh & optimal FreeRTOS sleep timeout
        TickType_t sleepTicks = pdMS_TO_TICKS(150);
        if (displayAwake) {
            uint32_t nextMs = lv_timer_handler();
            if (nextMs == LV_NO_TIMER_READY || nextMs > IDLE_POLL_CAP_MS) {
                nextMs = IDLE_POLL_CAP_MS;
            }
            uint32_t t9Ms = T9Keypad::msUntilCommit();
            if (t9Ms > 0 && t9Ms < nextMs) nextMs = t9Ms;
            sleepTicks = pdMS_TO_TICKS(uiDirty ? 10 : nextMs);
        }

        if (xQueuePeek(gUiQueue, &evt, sleepTicks) == pdTRUE) {
            continue;
        }
    }
}
