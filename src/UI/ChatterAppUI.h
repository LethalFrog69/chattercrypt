#pragma once

#include <Arduino.h>
#include <lvgl.h>
#include <esp_system.h>
#include <mbedtls/platform_util.h>
#include <vector>
#include <string>
#include "AppEvents.h"
#include "AppSettings.h"
#include "../Hardware/DisplayAndKeypad.h"
#include "../Hardware/T9Keypad.h"
#include "../Storage/EncryptedChatStore.h"
#include "../Elements/SasDialog.h"

class ChatterAppUI {
public:
    struct PeerEntry {
        uint64_t    uid;
        std::string label;
        bool        paired;
        bool        hasLink    = false;
        int16_t     lastRssi10 = 0;
        int16_t     lastSnr10  = 0;
        lv_obj_t*   subLbl     = nullptr;
    };

    static void init(uint64_t myUid) {
        _myUid = myUid;

        _scrPin      = lv_obj_create(nullptr);
        _scrHome     = lv_obj_create(nullptr);
        _scrPeers    = lv_obj_create(nullptr);
        _scrChat     = lv_obj_create(nullptr);
        _scrRange    = lv_obj_create(nullptr);
        _scrSettings = lv_obj_create(nullptr);
        styleScreen(_scrPin);
        styleScreen(_scrHome);
        styleScreen(_scrPeers);
        styleScreen(_scrChat);
        styleScreen(_scrRange);
        styleScreen(_scrSettings);

        _grpPin      = lv_group_create();
        _grpHome     = lv_group_create();
        _grpPeers    = lv_group_create();
        _grpChat     = lv_group_create();
        _grpRange    = lv_group_create();
        _grpSettings = lv_group_create();

        buildPinScreen();
        buildHomeScreen();
        buildPeersScreen();
        buildChatScreen();
        buildRangeScreen();
        buildSettingsScreen();
        showPinScreen();
    }

    static lv_obj_t* activeComposer() {
        if (lv_scr_act() == _scrPin && lv_group_get_focused(_grpPin) == _taPin) {
            return _taPin;
        }
        if (lv_scr_act() == _scrChat && lv_group_get_focused(_grpChat) == _taComposer) {
            return _taComposer;
        }
        if (lv_scr_act() == _scrSettings && lv_group_get_focused(_grpSettings) == _taDevName) {
            return _taDevName;
        }
        return nullptr;
    }

    static bool isPinComposer(lv_obj_t* ta) {
        return (ta != nullptr && ta == _taPin);
    }

    static void onPinResult(bool unlocked, uint32_t retryWaitSec = 0) {
        clearPinField();
        if (unlocked) {
            showHome();
            setStatusToast("Vault Unlocked (E2EE)", COL_EMERALD);
        } else {
            if (_lblPinStatus) {
                lv_obj_set_style_text_color(_lblPinStatus, COL_CORAL, 0);
                if (retryWaitSec > 0) {
                    lv_label_set_text_fmt(_lblPinStatus, "Locked: wait %lus",
                                          static_cast<unsigned long>(retryWaitSec));
                } else {
                    lv_label_set_text(_lblPinStatus, "Wrong PIN - Retry");
                }
            }
        }
    }

    static void onVaultLocked() {
        SasDialog::close();
        _activePeerUid   = 0;
        _discoveryActive = false;
        _hasGlobalLink   = false;
        _pendingBubbles.clear();
        if (_chatHistory) {
            lv_obj_clean(_chatHistory);
        }
        if (_taComposer) {
            const char* txt = lv_textarea_get_text(_taComposer);
            if (txt && txt[0] != '\0') {
                mbedtls_platform_zeroize(const_cast<char*>(txt), strlen(txt));
            }
            lv_textarea_set_text(_taComposer, "");
        }
        _peers.clear();
        rebuildPeerList();
        refreshRfPills();
        clearPinField();
        if (_lblPinStatus) {
            lv_obj_set_style_text_color(_lblPinStatus, COL_AMBER, 0);
            lv_label_set_text(_lblPinStatus, "Vault Locked");
        }
        showPinScreen();
    }

    static void onDiscoveryState(bool active) {
        _discoveryActive = active;
        refreshRfPills();
        if (active) {
            char msg[32];
            snprintf(msg, sizeof(msg), "Pair Window: %us",
                     static_cast<unsigned int>(AppSettings::get().pairWindowSec));
            setStatusToast(msg, COL_AMBER);
        } else {
            setStatusToast("Pair Window Closed", COL_MUTED);
        }
    }

    static void onLinkQuality(uint64_t peerUid, int16_t rssi10, int16_t snr10) {
        _hasGlobalLink     = true;
        _lastGlobalRssi10  = rssi10;
        _lastGlobalSnr10   = snr10;
        refreshRfPills();

        for (auto& p : _peers) {
            if (p.uid == peerUid) {
                p.hasLink    = true;
                p.lastRssi10 = rssi10;
                p.lastSnr10  = snr10;
                if (p.subLbl) {
                    char buf[28];
                    formatPeerSub(p, buf, sizeof(buf));
                    lv_label_set_text(p.subLbl, buf);
                    lv_obj_set_style_text_color(
                        p.subLbl,
                        p.paired ? linkColor(p.lastRssi10) : COL_AMBER,
                        0
                    );
                }
                break;
            }
        }

        if (peerUid == _activePeerUid) {
            updateChatLinkMeter(true, rssi10);
        }
    }

    static void updateT9Indicator() {
        const char* lbl = T9Keypad::modeLabel();
        if (_lblT9Mode)    lv_label_set_text(_lblT9Mode, lbl);
        if (_lblSetT9Mode) lv_label_set_text(_lblSetT9Mode, lbl);
    }

    static void updateBattery(int percent) {
        int p = constrain(percent, 0, 100);
        if (_lblBattery) {
            lv_label_set_text_fmt(_lblBattery, "%d%%", p);
        }
        if (_batFill) {
            int w = (p * 16 + 50) / 100;
            if (p > 0 && w < 2) w = 2;
            lv_obj_set_width(_batFill, w);
            lv_color_t fillCol = (p > 40) ? COL_EMERALD
                               : (p >= 20) ? COL_AMBER
                                           : COL_CORAL;
            lv_obj_set_style_bg_color(_batFill, fillCol, 0);
        }
    }

    static void addOrUpdatePeer(uint64_t uid, const char* nickname, bool paired) {
        for (auto& p : _peers) {
            if (p.uid == uid) {
                if (nickname && nickname[0]) p.label = nickname;
                if (paired) p.paired = true;
                rebuildPeerList();
                return;
            }
        }
        char fallback[24];
        snprintf(fallback, sizeof(fallback), "Peer %04X",
                 static_cast<unsigned int>(shortUid(uid)));
        std::string name = (nickname && nickname[0]) ? nickname : fallback;
        _peers.push_back({uid, name, paired});
        rebuildPeerList();
    }

    static void onIncomingMessage(uint64_t senderUid, const uint8_t* data, size_t len) {
        addOrUpdatePeer(senderUid, nullptr, true);
        std::string text(reinterpret_cast<const char*>(data), len);

        if (_activePeerUid == senderUid && lv_scr_act() == _scrChat) {
            appendChatBubble(text.c_str(), false, 0);
        } else {
            setStatusToast("New E2EE msg!", COL_CYAN);
        }
    }

    static void onDeliveryStatus(uint32_t msgId, bool delivered) {
        for (auto& p : _pendingBubbles) {
            if (p.msgId == msgId && p.dot) {
                lv_obj_set_style_bg_opa(p.dot, LV_OPA_COVER, 0);
                lv_obj_set_style_bg_color(p.dot, delivered ? COL_EMERALD : COL_CORAL, 0);
                lv_obj_set_style_border_width(p.dot, 0, 0);
                p.msgId = 0;
                break;
            }
        }
    }

    static void onPairResult(uint64_t peerUid, bool success) {
        if (success) {
            addOrUpdatePeer(peerUid, nullptr, true);
            setStatusToast("Paired & Verified", COL_EMERALD);
        } else {
            setStatusToast("Pairing Failed", COL_CORAL);
        }
    }

    static void showSasPrompt(uint64_t peerUid, uint32_t sasCode) {
        SasDialog::show(peerUid, sasCode, [](bool accepted) {
            RadioCmd cmd{};
            cmd.type        = RadioCmdType::CONFIRM_SAS;
            cmd.sasAccepted = accepted;
            xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        });
    }

    static void onRangeUpdate(const RangeStats& st) {
        if (!_scrRange) return;
        _rngMode = (st.mode == RangeTestMode::OFF) ? _rngMode : st.mode;
        _rngSf   = st.sf;
        _rngPwr  = st.txPowerDbm;
        refreshRangeControls();

        const bool isTx = (_rngMode == RangeTestMode::TX_PING);
        const bool hasLocal = (st.rxCount > 0 && (st.gotReply || !isTx));
        const bool hasPeer  = (isTx && st.rxCount > 0 && st.gotReply);

        auto setRssiLabel = [](lv_obj_t* lbl, bool valid, int16_t val10) {
            if (!lbl) return;
            if (!valid) {
                lv_obj_set_style_text_color(lbl, COL_MUTED, 0);
                lv_label_set_text(lbl, "--.-");
                return;
            }
            char buf[16];
            formatTenths(buf, sizeof(buf), val10, false);
            lv_label_set_text(lbl, buf);
            lv_color_t col = (val10 >= -850) ? COL_EMERALD
                           : (val10 >= -1050) ? COL_AMBER
                                              : COL_CORAL;
            lv_obj_set_style_text_color(lbl, col, 0);
        };

        auto setSnrLabel = [](lv_obj_t* lbl, bool valid, int16_t val10) {
            if (!lbl) return;
            if (!valid) {
                lv_label_set_text(lbl, "SNR --.-");
                return;
            }
            char num[12];
            formatTenths(num, sizeof(num), val10, true);
            char buf[20];
            snprintf(buf, sizeof(buf), "SNR %s", num);
            lv_label_set_text(lbl, buf);
        };

        setRssiLabel(_lblRngLocalRssi, hasLocal, st.localRssi10);
        setSnrLabel(_lblRngLocalSnr, hasLocal, st.localSnr10);
        setRssiLabel(_lblRngPeerRssi, hasPeer, st.peerRssi10);
        setSnrLabel(_lblRngPeerSnr, hasPeer, st.peerSnr10);

        if (_rngSigFill) {
            int w = 0;
            lv_color_t barCol = COL_CYAN;
            if (hasLocal) {
                int32_t clamped = constrain(static_cast<int32_t>(st.localRssi10), -1250, -350);
                w = static_cast<int>(((clamped + 1250) * 80) / 900);
                if (w < 4) w = 4;
                barCol = (st.localRssi10 >= -850) ? COL_EMERALD
                       : (st.localRssi10 >= -1050) ? COL_AMBER
                                                   : COL_CORAL;
            }
            lv_obj_set_width(_rngSigFill, w);
            lv_obj_set_style_bg_color(_rngSigFill, barCol, 0);
        }

        if (_lblRngRtt) {
            char buf[24];
            if (isTx) {
                if (st.txCount == 0) {
                    snprintf(buf, sizeof(buf), "Ready");
                    lv_obj_set_style_text_color(_lblRngRtt, COL_MUTED, 0);
                } else if (st.gotReply) {
                    snprintf(buf, sizeof(buf), "RTT %lums", static_cast<unsigned long>(st.rttMs));
                    lv_obj_set_style_text_color(_lblRngRtt, COL_TEXT, 0);
                } else {
                    snprintf(buf, sizeof(buf), "TIMEOUT");
                    lv_obj_set_style_text_color(_lblRngRtt, COL_CORAL, 0);
                }
            } else {
                if (st.rxCount > 0) {
                    snprintf(buf, sizeof(buf), "SEQ #%lu", static_cast<unsigned long>(st.seq));
                    lv_obj_set_style_text_color(_lblRngRtt, COL_EMERALD, 0);
                } else {
                    snprintf(buf, sizeof(buf), "Listening");
                    lv_obj_set_style_text_color(_lblRngRtt, COL_MUTED, 0);
                }
            }
            lv_label_set_text(_lblRngRtt, buf);
        }

        if (_lblRngStats) {
            char buf[32];
            if (isTx) {
                uint32_t lossPct = (st.txCount > 0 && st.txCount >= st.rxCount)
                    ? ((st.txCount - st.rxCount) * 100U) / st.txCount : 0U;
                snprintf(buf, sizeof(buf), "OK %lu/%lu L:%lu%%",
                         static_cast<unsigned long>(st.rxCount),
                         static_cast<unsigned long>(st.txCount),
                         static_cast<unsigned long>(lossPct));
                lv_obj_set_style_text_color(_lblRngStats,
                                            (lossPct == 0) ? COL_EMERALD : COL_AMBER, 0);
            } else {
                snprintf(buf, sizeof(buf), "Pongs: %lu", static_cast<unsigned long>(st.rxCount));
                lv_obj_set_style_text_color(_lblRngStats, COL_EMERALD, 0);
            }
            lv_label_set_text(_lblRngStats, buf);
        }
    }

    static uint64_t findPeerUid(uint16_t shortId = 0) {
        if (shortId != 0) {
            for (const auto& p : _peers) {
                if (shortUid(p.uid) == shortId) return p.uid;
            }
            return 0;
        }
        if (_activePeerUid != 0) return _activePeerUid;
        for (auto it = _peers.rbegin(); it != _peers.rend(); ++it) {
            if (it->paired) return it->uid;
        }
        return _peers.empty() ? 0 : _peers.back().uid;
    }

    static void printPeersToSerial() {
        Serial.printf("[CLI] Peers (%u):\n", static_cast<unsigned int>(_peers.size()));
        for (const auto& p : _peers) {
            Serial.printf("  %04X | %s | %s\n",
                          static_cast<unsigned int>(shortUid(p.uid)),
                          p.label.c_str(),
                          p.paired ? "PAIRED" : "DISCOVERED");
        }
    }

private:
    // Modern Dark Vault Palette
    static inline const lv_color_t COL_BG         = lv_color_hex(0x090D16);
    static inline const lv_color_t COL_SURFACE    = lv_color_hex(0x111827);
    static inline const lv_color_t COL_FOOTER     = lv_color_hex(0x0D1320);
    static inline const lv_color_t COL_CARD       = lv_color_hex(0x131C2E);
    static inline const lv_color_t COL_CARD_FOCUS = lv_color_hex(0x1A2742);
    static inline const lv_color_t COL_BORDER     = lv_color_hex(0x1F2D45);
    static inline const lv_color_t COL_CYAN       = lv_color_hex(0x38BDF8);
    static inline const lv_color_t COL_EMERALD    = lv_color_hex(0x34D399);
    static inline const lv_color_t COL_AMBER      = lv_color_hex(0xFBBF24);
    static inline const lv_color_t COL_CORAL      = lv_color_hex(0xF87171);
    static inline const lv_color_t COL_TEXT       = lv_color_hex(0xF1F5F9);
    static inline const lv_color_t COL_MUTED      = lv_color_hex(0x94A3B8);

    struct PendingBubble {
        uint32_t  msgId;
        lv_obj_t* dot;
    };

    static inline uint64_t    _myUid           = 0;
    static inline uint64_t    _activePeerUid   = 0;
    static inline lv_obj_t*   _scrPin          = nullptr;
    static inline lv_group_t* _grpPin          = nullptr;
    static inline lv_obj_t*   _taPin           = nullptr;
    static inline lv_obj_t*   _lblPinStatus    = nullptr;
    static inline lv_obj_t*   _pinDots[6]{};
    static inline lv_obj_t*   _lblPinOverflow  = nullptr;

    static inline lv_obj_t*   _scrHome         = nullptr;
    static inline lv_obj_t*   _scrPeers        = nullptr;
    static inline lv_obj_t*   _scrChat         = nullptr;
    static inline lv_obj_t*   _scrRange        = nullptr;
    static inline lv_obj_t*   _scrSettings     = nullptr;
    static inline lv_group_t* _grpHome         = nullptr;
    static inline lv_group_t* _grpPeers        = nullptr;
    static inline lv_group_t* _grpChat         = nullptr;
    static inline lv_group_t* _grpRange        = nullptr;
    static inline lv_group_t* _grpSettings     = nullptr;

    static inline lv_obj_t*   _rfPill          = nullptr;
    static inline lv_obj_t*   _lblRfPill       = nullptr;
    static inline lv_obj_t*   _batFill         = nullptr;
    static inline lv_obj_t*   _lblBattery      = nullptr;
    static inline lv_obj_t*   _lblStatus       = nullptr;
    static inline lv_obj_t*   _btnMenuMsgs     = nullptr;
    static inline lv_obj_t*   _btnMenuRange    = nullptr;
    static inline lv_obj_t*   _btnMenuSettings = nullptr;
    static inline lv_obj_t*   _lblMenuMsgsSub  = nullptr;

    static inline lv_obj_t*   _settingsList    = nullptr;
    static inline lv_obj_t*   _taDevName       = nullptr;
    static inline lv_obj_t*   _lblSetT9Mode    = nullptr;
    static inline lv_obj_t*   _lblSetSleepVal  = nullptr;
    static inline lv_obj_t*   _lblSetPairVal   = nullptr;
    static inline lv_obj_t*   _lblSetSasVal    = nullptr;
    static inline lv_obj_t*   _lblSetLockVal   = nullptr;
    static inline lv_obj_t*   _lblSetBeepVal   = nullptr;
    static inline lv_obj_t*   _lblSetStatus    = nullptr;

    static inline lv_obj_t*   _peersRfPill     = nullptr;
    static inline lv_obj_t*   _lblPeersRfPill  = nullptr;
    static inline lv_obj_t*   _lblPeersStatus  = nullptr;
    static inline lv_obj_t*   _peersBtnBack    = nullptr;
    static inline lv_obj_t*   _peerList        = nullptr;

    static inline lv_obj_t*   _peerDot         = nullptr;
    static inline lv_obj_t*   _lblChatTitle    = nullptr;
    static inline lv_obj_t*   _chatBars[4]{};
    static inline lv_obj_t*   _lblT9Mode       = nullptr;
    static inline lv_obj_t*   _chatHistory     = nullptr;
    static inline lv_obj_t*   _taComposer      = nullptr;

    static inline bool        _discoveryActive   = false;
    static inline bool        _hasGlobalLink     = false;
    static inline int16_t     _lastGlobalRssi10  = 0;
    static inline int16_t     _lastGlobalSnr10   = 0;

    static inline RangeTestMode _rngMode       = RangeTestMode::TX_PING;
    static inline uint8_t       _rngSf         = 9;
    static inline int8_t        _rngPwr        = 14;
    static inline lv_obj_t*     _rngModePill   = nullptr;
    static inline lv_obj_t*     _lblRngBadge   = nullptr;
    static inline lv_obj_t*     _btnRngMode    = nullptr;
    static inline lv_obj_t*     _lblRngModeBtn = nullptr;
    static inline lv_obj_t*     _lblRngSfBtn   = nullptr;
    static inline lv_obj_t*     _lblRngPwrBtn  = nullptr;
    static inline lv_obj_t*     _lblRngLocalRssi = nullptr;
    static inline lv_obj_t*     _lblRngLocalSnr  = nullptr;
    static inline lv_obj_t*     _lblRngPeerRssi  = nullptr;
    static inline lv_obj_t*     _lblRngPeerSnr   = nullptr;
    static inline lv_obj_t*     _rngSigFill      = nullptr;
    static inline lv_obj_t*     _lblRngRtt       = nullptr;
    static inline lv_obj_t*     _lblRngStats     = nullptr;

    static inline std::vector<PeerEntry>     _peers;
    static inline std::vector<PendingBubble> _pendingBubbles;

    static void formatTenths(char* out, size_t n, int16_t val10, bool showPlus) {
        const char* sign = (val10 < 0) ? "-" : (showPlus && val10 > 0 ? "+" : "");
        int absVal = (val10 < 0) ? -static_cast<int>(val10) : static_cast<int>(val10);
        snprintf(out, n, "%s%d.%d", sign, absVal / 10, absVal % 10);
    }

    static lv_color_t linkColor(int16_t rssi10) {
        if (rssi10 >= -850) return COL_EMERALD;
        if (rssi10 >= -1050) return COL_AMBER;
        return COL_CORAL;
    }

    static int linkBars(int16_t rssi10) {
        if (rssi10 >= -750) return 4;
        if (rssi10 >= -900) return 3;
        if (rssi10 >= -1050) return 2;
        return 1;
    }

    static void formatPeerSub(const PeerEntry& peer, char* out, size_t n) {
        if (peer.paired && peer.hasLink) {
            char snrBuf[12];
            formatTenths(snrBuf, sizeof(snrBuf), peer.lastSnr10, true);
            snprintf(out, n, "%ddB SNR %s",
                     static_cast<int>(peer.lastRssi10 / 10), snrBuf);
        } else {
            snprintf(out, n, "%s", peer.paired ? "E2EE Verified" : "Tap OK to Pair");
        }
    }

    static void refreshRfPills() {
        auto updatePill = [](lv_obj_t* pill, lv_obj_t* lbl) {
            if (!pill || !lbl) return;
            if (_discoveryActive) {
                lv_obj_set_style_bg_color(pill, lv_color_hex(0x78350F), 0);
                lv_obj_set_style_border_color(pill, COL_AMBER, 0);
                lv_obj_set_style_text_color(lbl, COL_AMBER, 0);
                lv_label_set_text(lbl, "PAIR");
            } else if (_hasGlobalLink) {
                lv_color_t col = linkColor(_lastGlobalRssi10);
                lv_obj_set_style_bg_color(pill, lv_color_hex(0x1E293B), 0);
                lv_obj_set_style_border_color(pill, col, 0);
                lv_obj_set_style_text_color(lbl, col, 0);
                lv_label_set_text_fmt(lbl, "%ddB",
                                      static_cast<int>(_lastGlobalRssi10 / 10));
            } else {
                lv_obj_set_style_bg_color(pill, lv_color_hex(0x1E293B), 0);
                lv_obj_set_style_border_color(pill, lv_color_hex(0x334155), 0);
                lv_obj_set_style_text_color(lbl, COL_CYAN, 0);
                lv_label_set_text(lbl, "868");
            }
        };
        updatePill(_rfPill, _lblRfPill);
        updatePill(_peersRfPill, _lblPeersRfPill);
    }

    static void updateChatLinkMeter(bool hasLink, int16_t rssi10) {
        int lit = hasLink ? linkBars(rssi10) : 0;
        lv_color_t col = linkColor(rssi10);
        for (int b = 0; b < 4; b++) {
            if (!_chatBars[b]) continue;
            lv_obj_set_style_bg_color(
                _chatBars[b],
                (b < lit) ? col : lv_color_hex(0x1E293B),
                0
            );
        }
    }

    static uint16_t shortUid(uint64_t uid) {
        return static_cast<uint16_t>((uid >> 32) & 0xFFFF);
    }

    static lv_color_t peerAccentColor(uint64_t uid) {
        uint16_t hue = static_cast<uint16_t>((shortUid(uid) * 37U) % 360U);
        return lv_color_hsv_to_rgb(hue, 65, 85);
    }

    static lv_obj_t* makeBox(lv_obj_t* parent) {
        lv_obj_t* obj = lv_obj_create(parent);
        lv_obj_remove_style_all(obj);
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
        return obj;
    }

    static void clearFocusHalo(lv_obj_t* obj) {
        static const lv_style_selector_t kStates[] = {0, LV_STATE_FOCUSED, LV_STATE_FOCUS_KEY};
        for (lv_style_selector_t st : kStates) {
            lv_obj_set_style_outline_width(obj, 0, st);
            lv_obj_set_style_outline_pad(obj, 0, st);
            lv_obj_set_style_outline_opa(obj, LV_OPA_TRANSP, st);
            lv_obj_set_style_shadow_width(obj, 0, st);
        }
    }

    static void styleScreen(lv_obj_t* scr) {
        lv_obj_set_style_bg_color(scr, COL_BG, 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(scr, COL_TEXT, 0);
        lv_obj_set_style_pad_all(scr, 0, 0);
        lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    }

    static void styleThinScrollbar(lv_obj_t* obj) {
        lv_obj_set_style_width(obj, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(obj, lv_color_hex(0x334155), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(obj, LV_OPA_80, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_right(obj, 1, LV_PART_SCROLLBAR);
    }

    static void updatePinDots() {
        if (!_taPin) return;
        const char* p = lv_textarea_get_text(_taPin);
        size_t len = p ? strlen(p) : 0;
        bool ready = (len >= 6);

        for (size_t i = 0; i < 6; i++) {
            if (!_pinDots[i]) continue;
            if (i < len) {
                lv_obj_set_style_bg_color(_pinDots[i], ready ? COL_EMERALD : COL_CYAN, 0);
                lv_obj_set_style_border_width(_pinDots[i], 0, 0);
            } else {
                lv_obj_set_style_bg_color(_pinDots[i], lv_color_hex(0x1E293B), 0);
                lv_obj_set_style_border_color(_pinDots[i], lv_color_hex(0x475569), 0);
                lv_obj_set_style_border_width(_pinDots[i], 1, 0);
            }
        }

        if (_lblPinOverflow) {
            if (len > 6) {
                lv_label_set_text_fmt(_lblPinOverflow, "+%u", static_cast<unsigned>(len - 6));
                lv_obj_clear_flag(_lblPinOverflow, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(_lblPinOverflow, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    static void clearPinField() {
        if (!_taPin) return;
        const char* txt = lv_textarea_get_text(_taPin);
        if (txt && txt[0] != '\0') {
            mbedtls_platform_zeroize(const_cast<char*>(txt), strlen(txt));
        }
        lv_textarea_set_text(_taPin, "");
        updatePinDots();
    }

    static void submitPin() {
        const char* p = lv_textarea_get_text(_taPin);
        if (!p || strlen(p) < 6) {
            lv_obj_set_style_text_color(_lblPinStatus, COL_CORAL, 0);
            lv_label_set_text(_lblPinStatus, "Min 6 digits!");
            return;
        }
        lv_obj_set_style_text_color(_lblPinStatus, COL_CYAN, 0);
        lv_label_set_text(_lblPinStatus, "Deriving KEK...");
        RadioCmd cmd{};
        cmd.type = RadioCmdType::UNLOCK_WITH_PIN;
        strncpy(cmd.pin, p, sizeof(cmd.pin) - 1);
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        mbedtls_platform_zeroize(cmd.pin, sizeof(cmd.pin));
        clearPinField();
    }

    static void buildPinScreen() {
        // Top header bar (160x24)
        lv_obj_t* bar = makeBox(_scrPin);
        lv_obj_set_size(bar, 160, 24);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
        lv_obj_set_style_border_color(bar, COL_BORDER, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);

        // Drawn mini padlock emblem (shackle + body)
        lv_obj_t* shackle = makeBox(bar);
        lv_obj_set_size(shackle, 8, 7);
        lv_obj_set_pos(shackle, 7, 4);
        lv_obj_set_style_bg_opa(shackle, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(shackle, COL_EMERALD, 0);
        lv_obj_set_style_border_width(shackle, 1, 0);
        lv_obj_set_style_radius(shackle, 4, 0);

        lv_obj_t* lockBody = makeBox(bar);
        lv_obj_set_size(lockBody, 10, 7);
        lv_obj_set_pos(lockBody, 6, 10);
        lv_obj_set_style_bg_color(lockBody, COL_EMERALD, 0);
        lv_obj_set_style_radius(lockBody, 2, 0);

        lv_obj_t* title = lv_label_create(bar);
        lv_label_set_text(title, "CHATTER");
        lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(title, COL_TEXT, 0);
        lv_obj_set_pos(title, 21, 5);

        lv_obj_t* idPill = makeBox(bar);
        lv_obj_set_size(idPill, 42, 16);
        lv_obj_align(idPill, LV_ALIGN_RIGHT_MID, -4, 0);
        lv_obj_set_style_bg_color(idPill, COL_CARD, 0);
        lv_obj_set_style_border_color(idPill, COL_BORDER, 0);
        lv_obj_set_style_border_width(idPill, 1, 0);
        lv_obj_set_style_radius(idPill, 4, 0);

        lv_obj_t* lblUid = lv_label_create(idPill);
        lv_label_set_text_fmt(lblUid, "%04X", static_cast<unsigned int>(shortUid(_myUid)));
        lv_obj_set_style_text_font(lblUid, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblUid, COL_CYAN, 0);
        lv_obj_center(lblUid);

        // Status prompt
        _lblPinStatus = lv_label_create(_scrPin);
        lv_label_set_text(_lblPinStatus, "Enter 6+ digit PIN");
        lv_obj_set_style_text_font(_lblPinStatus, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblPinStatus, COL_AMBER, 0);
        lv_obj_align(_lblPinStatus, LV_ALIGN_TOP_MID, 0, 29);

        // Visual 6-slot PIN dot card (one_line must precede set_size in LVGL v8)
        _taPin = lv_textarea_create(_scrPin);
        lv_textarea_set_one_line(_taPin, true);
        lv_obj_set_size(_taPin, 144, 28);
        lv_obj_align(_taPin, LV_ALIGN_TOP_MID, 0, 44);
        lv_obj_clear_flag(_taPin, LV_OBJ_FLAG_SCROLLABLE);
        lv_textarea_set_password_mode(_taPin, true);
        lv_textarea_set_accepted_chars(_taPin, "0123456789");
        lv_textarea_set_max_length(_taPin, 15);
        lv_textarea_set_placeholder_text(_taPin, "");

        clearFocusHalo(_taPin);
        lv_obj_set_style_pad_all(_taPin, 0, 0);
        lv_obj_set_style_radius(_taPin, 6, 0);
        lv_obj_set_style_bg_color(_taPin, COL_CARD, 0);
        lv_obj_set_style_bg_color(_taPin, COL_CARD_FOCUS, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(_taPin, COL_CARD_FOCUS, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(_taPin, lv_color_hex(0x2A3A54), 0);
        lv_obj_set_style_border_width(_taPin, 1, 0);
        lv_obj_set_style_border_color(_taPin, COL_CYAN, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(_taPin, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(_taPin, COL_CYAN, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(_taPin, 1, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_text_opa(_taPin, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(_taPin, LV_OPA_TRANSP, LV_PART_CURSOR);
        lv_obj_set_style_border_width(_taPin, 0, LV_PART_CURSOR);

        lv_obj_t* pinDotRow = makeBox(_taPin);
        lv_obj_clear_flag(pinDotRow, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(pinDotRow, LV_OPA_TRANSP, 0);
        lv_obj_set_size(pinDotRow, 140, 24);
        lv_obj_center(pinDotRow);
        lv_obj_set_flex_flow(pinDotRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(pinDotRow, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(pinDotRow, 8, 0);

        for (int i = 0; i < 6; i++) {
            lv_obj_t* d = makeBox(pinDotRow);
            lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(d, 8, 8);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(d, lv_color_hex(0x1E293B), 0);
            lv_obj_set_style_border_color(d, lv_color_hex(0x475569), 0);
            lv_obj_set_style_border_width(d, 1, 0);
            _pinDots[i] = d;
        }

        _lblPinOverflow = lv_label_create(pinDotRow);
        lv_obj_set_style_text_font(_lblPinOverflow, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblPinOverflow, COL_EMERALD, 0);
        lv_obj_add_flag(_lblPinOverflow, LV_OBJ_FLAG_HIDDEN);

        lv_obj_add_event_cb(_taPin, [](lv_event_t*) { updatePinDots(); },
                            LV_EVENT_VALUE_CHANGED, nullptr);
        lv_obj_add_event_cb(_taPin, [](lv_event_t*) { submitPin(); },
                            LV_EVENT_READY, nullptr);

        // Unlock button
        lv_obj_t* btnUnlock = lv_btn_create(_scrPin);
        lv_obj_set_size(btnUnlock, 114, 24);
        lv_obj_align(btnUnlock, LV_ALIGN_TOP_MID, 0, 80);
        clearFocusHalo(btnUnlock);
        lv_obj_set_style_pad_all(btnUnlock, 0, 0);
        lv_obj_set_style_radius(btnUnlock, 6, 0);
        lv_obj_set_style_bg_color(btnUnlock, lv_color_hex(0x14532D), 0);
        lv_obj_set_style_bg_color(btnUnlock, lv_color_hex(0x15803D), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btnUnlock, lv_color_hex(0x15803D), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btnUnlock, lv_color_hex(0x22C55E), 0);
        lv_obj_set_style_border_width(btnUnlock, 1, 0);
        lv_obj_set_style_border_color(btnUnlock, lv_color_white(), LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btnUnlock, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btnUnlock, lv_color_white(), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btnUnlock, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btnUnlock, [](lv_event_t*) { submitPin(); },
                            LV_EVENT_CLICKED, nullptr);

        lv_obj_t* lblBtn = lv_label_create(btnUnlock);
        lv_label_set_text(lblBtn, "UNLOCK VAULT");
        lv_obj_set_style_text_font(lblBtn, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblBtn, COL_TEXT, 0);
        lv_obj_center(lblBtn);

        // Footer key hints
        lv_obj_t* foot = makeBox(_scrPin);
        lv_obj_set_size(foot, 160, 16);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(foot, COL_FOOTER, 0);
        lv_obj_set_style_border_color(foot, COL_BORDER, 0);
        lv_obj_set_style_border_width(foot, 1, 0);
        lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);

        lv_obj_t* lblHint = lv_label_create(foot);
        lv_label_set_text(lblHint, "0-9 PIN | L Del | OK Go");
        lv_obj_set_style_text_font(lblHint, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblHint, COL_MUTED, 0);
        lv_obj_center(lblHint);

        lv_group_add_obj(_grpPin, _taPin);
        lv_group_add_obj(_grpPin, btnUnlock);
    }

    static void showPinScreen() {
        lv_scr_load(_scrPin);
        if (DisplayAndKeypad::keypadIndev) {
            lv_indev_set_group(DisplayAndKeypad::keypadIndev, _grpPin);
        }
        lv_group_focus_obj(_taPin);
    }

    static lv_obj_t* makeMenuItem(lv_obj_t* parent, const char* symbol,
                                  const char* title, const char* subtitle,
                                  lv_color_t focusBg, lv_color_t accent,
                                  lv_color_t icoBgCol, lv_obj_t** outSubLbl) {
        lv_obj_t* btn = lv_btn_create(parent);
        lv_obj_set_size(btn, 148, 28);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        clearFocusHalo(btn);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_radius(btn, 6, 0);
        lv_obj_set_style_bg_color(btn, COL_CARD, 0);
        lv_obj_set_style_bg_color(btn, focusBg, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btn, focusBg, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btn, COL_BORDER, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, accent, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, accent, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUS_KEY);

        lv_obj_t* icoBg = makeBox(btn);
        lv_obj_set_size(icoBg, 20, 20);
        lv_obj_align(icoBg, LV_ALIGN_LEFT_MID, 5, 0);
        lv_obj_clear_flag(icoBg, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(icoBg, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(icoBg, icoBgCol, 0);

        lv_obj_t* ico = lv_label_create(icoBg);
        lv_label_set_text(ico, symbol);
        lv_obj_set_style_text_font(ico, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(ico, accent, 0);
        lv_obj_center(ico);

        lv_obj_t* lblTitle = lv_label_create(btn);
        lv_label_set_text(lblTitle, title);
        lv_obj_set_style_text_font(lblTitle, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lblTitle, COL_TEXT, 0);
        lv_obj_set_pos(lblTitle, 31, 2);

        lv_obj_t* lblSub = lv_label_create(btn);
        lv_label_set_text(lblSub, subtitle);
        lv_obj_set_style_text_font(lblSub, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblSub, COL_MUTED, 0);
        lv_obj_set_pos(lblSub, 31, 15);
        if (outSubLbl) *outSubLbl = lblSub;

        lv_obj_t* chev = lv_label_create(btn);
        lv_label_set_text(chev, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(chev, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(chev, accent, 0);
        lv_obj_align(chev, LV_ALIGN_RIGHT_MID, -7, 0);

        return btn;
    }

    static void updateMenuPeerCount() {
        if (!_lblMenuMsgsSub) return;
        if (_peers.empty()) {
            lv_label_set_text(_lblMenuMsgsSub, "E2EE chat & pair");
        } else {
            lv_label_set_text_fmt(_lblMenuMsgsSub, "%u %s saved",
                                  static_cast<unsigned int>(_peers.size()),
                                  (_peers.size() == 1) ? "peer" : "peers");
        }
    }

    static void buildHomeScreen() {
        // Top status bar (160x20)
        lv_obj_t* bar = makeBox(_scrHome);
        lv_obj_set_size(bar, 160, 20);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
        lv_obj_set_style_border_color(bar, COL_BORDER, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);

        // Online emerald dot + shortUid
        lv_obj_t* dot = makeBox(bar);
        lv_obj_set_size(dot, 6, 6);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 5, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, COL_EMERALD, 0);

        lv_obj_t* lblId = lv_label_create(bar);
        lv_label_set_text_fmt(lblId, "%04X", static_cast<unsigned int>(shortUid(_myUid)));
        lv_obj_set_style_text_font(lblId, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lblId, COL_TEXT, 0);
        lv_obj_align(lblId, LV_ALIGN_LEFT_MID, 14, 0);

        // Center RF pill (868 / PAIR / live RSSI)
        _rfPill = makeBox(bar);
        lv_obj_set_size(_rfPill, 42, 14);
        lv_obj_align(_rfPill, LV_ALIGN_CENTER, -2, 0);
        lv_obj_set_style_bg_color(_rfPill, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_color(_rfPill, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(_rfPill, 1, 0);
        lv_obj_set_style_radius(_rfPill, 4, 0);

        _lblRfPill = lv_label_create(_rfPill);
        lv_label_set_text(_lblRfPill, "868");
        lv_obj_set_style_text_font(_lblRfPill, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblRfPill, COL_CYAN, 0);
        lv_obj_center(_lblRfPill);

        // Right battery widget: % label + drawn shell + nub + dynamic fill bar
        _lblBattery = lv_label_create(bar);
        lv_label_set_text(_lblBattery, "--%");
        lv_obj_set_style_text_font(_lblBattery, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblBattery, COL_MUTED, 0);
        lv_obj_align(_lblBattery, LV_ALIGN_RIGHT_MID, -27, 0);

        lv_obj_t* batShell = makeBox(bar);
        lv_obj_set_size(batShell, 20, 9);
        lv_obj_align(batShell, LV_ALIGN_RIGHT_MID, -5, 0);
        lv_obj_set_style_bg_opa(batShell, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(batShell, COL_MUTED, 0);
        lv_obj_set_style_border_width(batShell, 1, 0);
        lv_obj_set_style_radius(batShell, 2, 0);

        _batFill = makeBox(batShell);
        lv_obj_set_size(_batFill, 0, 5);
        lv_obj_set_pos(_batFill, 1, 1);
        lv_obj_set_style_bg_color(_batFill, COL_EMERALD, 0);
        lv_obj_set_style_radius(_batFill, 1, 0);

        lv_obj_t* batNub = makeBox(bar);
        lv_obj_set_size(batNub, 2, 5);
        lv_obj_align(batNub, LV_ALIGN_RIGHT_MID, -3, 0);
        lv_obj_set_style_bg_color(batNub, COL_MUTED, 0);
        lv_obj_set_style_radius(batNub, 1, 0);

        // Main Menu container (160x92, y=20..112)
        lv_obj_t* menu = makeBox(_scrHome);
        lv_obj_add_flag(menu, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(menu, 160, 92);
        lv_obj_align(menu, LV_ALIGN_TOP_MID, 0, 20);
        lv_obj_set_flex_flow(menu, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_color(menu, COL_BG, 0);
        lv_obj_set_style_pad_ver(menu, 2, 0);
        lv_obj_set_style_pad_hor(menu, 6, 0);
        lv_obj_set_style_pad_row(menu, 2, 0);
        styleThinScrollbar(menu);

        _btnMenuMsgs = makeMenuItem(
            menu, LV_SYMBOL_ENVELOPE, "Messages", "E2EE chat & pair",
            lv_color_hex(0x16334D), COL_CYAN, lv_color_hex(0x164E63), &_lblMenuMsgsSub);
        lv_obj_add_event_cb(_btnMenuMsgs, [](lv_event_t*) { showPeers(); },
                            LV_EVENT_CLICKED, nullptr);

        _btnMenuRange = makeMenuItem(
            menu, LV_SYMBOL_GPS, "Range Test", "868 MHz RSSI / SNR",
            lv_color_hex(0x113B38), COL_EMERALD, lv_color_hex(0x115E59), nullptr);
        lv_obj_add_event_cb(_btnMenuRange, [](lv_event_t*) { openRangeTest(); },
                            LV_EVENT_CLICKED, nullptr);

        _btnMenuSettings = makeMenuItem(
            menu, LV_SYMBOL_SETTINGS, "Settings", "General",
            lv_color_hex(0x2D2212), COL_AMBER, lv_color_hex(0x451A03), nullptr);
        lv_obj_add_event_cb(_btnMenuSettings, [](lv_event_t*) { showSettings(); },
                            LV_EVENT_CLICKED, nullptr);

        lv_group_add_obj(_grpHome, _btnMenuMsgs);
        lv_group_add_obj(_grpHome, _btnMenuRange);
        lv_group_add_obj(_grpHome, _btnMenuSettings);

        // Bottom toast/nav bar (160x16)
        lv_obj_t* foot = makeBox(_scrHome);
        lv_obj_set_size(foot, 160, 16);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(foot, COL_FOOTER, 0);
        lv_obj_set_style_border_color(foot, COL_BORDER, 0);
        lv_obj_set_style_border_width(foot, 1, 0);
        lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);

        _lblStatus = lv_label_create(foot);
        lv_obj_set_width(_lblStatus, 152);
        lv_label_set_long_mode(_lblStatus, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(_lblStatus, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblStatus, COL_MUTED, 0);
        lv_label_set_text(_lblStatus, LV_SYMBOL_UP LV_SYMBOL_DOWN " Nav | " LV_SYMBOL_OK " Open");
        lv_obj_align(_lblStatus, LV_ALIGN_LEFT_MID, 5, 0);
    }

    static void handlePeersEscKey(lv_event_t* e) {
        if (lv_event_get_key(e) == LV_KEY_ESC) {
            showHome();
        }
    }

    static void buildPeersScreen() {
        // Top header bar (160x20)
        lv_obj_t* bar = makeBox(_scrPeers);
        lv_obj_set_size(bar, 160, 20);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
        lv_obj_set_style_border_color(bar, COL_BORDER, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);

        _peersBtnBack = lv_btn_create(bar);
        lv_obj_set_size(_peersBtnBack, 22, 16);
        lv_obj_align(_peersBtnBack, LV_ALIGN_LEFT_MID, 3, 0);
        clearFocusHalo(_peersBtnBack);
        lv_obj_set_style_pad_all(_peersBtnBack, 0, 0);
        lv_obj_set_style_radius(_peersBtnBack, 4, 0);
        lv_obj_set_style_bg_color(_peersBtnBack, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_bg_color(_peersBtnBack, lv_color_hex(0x243B55), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(_peersBtnBack, lv_color_hex(0x243B55), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(_peersBtnBack, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(_peersBtnBack, 1, 0);
        lv_obj_set_style_border_color(_peersBtnBack, COL_CYAN, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(_peersBtnBack, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(_peersBtnBack, COL_CYAN, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(_peersBtnBack, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(_peersBtnBack, [](lv_event_t*) { showHome(); }, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(_peersBtnBack, handlePeersEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lblBack = lv_label_create(_peersBtnBack);
        lv_label_set_text(lblBack, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_font(lblBack, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblBack, COL_TEXT, 0);
        lv_obj_center(lblBack);

        lv_obj_t* title = lv_label_create(bar);
        lv_label_set_text(title, "MESSAGES");
        lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(title, COL_TEXT, 0);
        lv_obj_align(title, LV_ALIGN_LEFT_MID, 29, 0);

        _peersRfPill = makeBox(bar);
        lv_obj_set_size(_peersRfPill, 42, 14);
        lv_obj_align(_peersRfPill, LV_ALIGN_RIGHT_MID, -3, 0);
        lv_obj_set_style_bg_color(_peersRfPill, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_color(_peersRfPill, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(_peersRfPill, 1, 0);
        lv_obj_set_style_radius(_peersRfPill, 4, 0);

        _lblPeersRfPill = lv_label_create(_peersRfPill);
        lv_label_set_text(_lblPeersRfPill, "868");
        lv_obj_set_style_text_font(_lblPeersRfPill, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblPeersRfPill, COL_CYAN, 0);
        lv_obj_center(_lblPeersRfPill);

        // Card feed container (160x92, y=20..112)
        _peerList = makeBox(_scrPeers);
        lv_obj_add_flag(_peerList, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(_peerList, 160, 92);
        lv_obj_align(_peerList, LV_ALIGN_TOP_MID, 0, 20);
        lv_obj_set_flex_flow(_peerList, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_color(_peerList, COL_BG, 0);
        lv_obj_set_style_pad_all(_peerList, 4, 0);
        lv_obj_set_style_pad_row(_peerList, 4, 0);
        styleThinScrollbar(_peerList);

        // Bottom toast/status bar (160x16)
        lv_obj_t* foot = makeBox(_scrPeers);
        lv_obj_set_size(foot, 160, 16);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(foot, COL_FOOTER, 0);
        lv_obj_set_style_border_color(foot, COL_BORDER, 0);
        lv_obj_set_style_border_width(foot, 1, 0);
        lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);

        _lblPeersStatus = lv_label_create(foot);
        lv_obj_set_width(_lblPeersStatus, 152);
        lv_label_set_long_mode(_lblPeersStatus, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(_lblPeersStatus, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblPeersStatus, COL_EMERALD, 0);
        lv_label_set_text(_lblPeersStatus, "E2EE Ready");
        lv_obj_align(_lblPeersStatus, LV_ALIGN_LEFT_MID, 5, 0);

        rebuildPeerList();
    }

    static void rebuildPeerList() {
        updateMenuPeerCount();
        for (auto& p : _peers) {
            p.subLbl = nullptr;
        }
        lv_obj_clean(_peerList);
        lv_group_remove_all_objs(_grpPeers);

        // Action Card: Scan & Pair
        lv_obj_t* scanCard = lv_btn_create(_peerList);
        lv_obj_set_size(scanCard, 152, 26);
        lv_obj_clear_flag(scanCard, LV_OBJ_FLAG_SCROLLABLE);
        clearFocusHalo(scanCard);
        lv_obj_set_style_pad_all(scanCard, 0, 0);
        lv_obj_set_style_radius(scanCard, 6, 0);
        lv_obj_set_style_bg_color(scanCard, lv_color_hex(0x0F2937), 0);
        lv_obj_set_style_bg_color(scanCard, lv_color_hex(0x163B50), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(scanCard, lv_color_hex(0x163B50), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(scanCard, lv_color_hex(0x1E4960), 0);
        lv_obj_set_style_border_width(scanCard, 1, 0);
        lv_obj_set_style_border_color(scanCard, COL_CYAN, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(scanCard, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(scanCard, COL_CYAN, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(scanCard, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(scanCard, [](lv_event_t*) {
            char msg[32];
            snprintf(msg, sizeof(msg), "Beacon sent (%us)",
                     static_cast<unsigned int>(AppSettings::get().pairWindowSec));
            setStatusToast(msg, COL_AMBER);
            RadioCmd cmd{};
            cmd.type = RadioCmdType::SEND_BEACON;
            xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        }, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(scanCard, handlePeersEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* icoBg = makeBox(scanCard);
        lv_obj_set_size(icoBg, 18, 18);
        lv_obj_align(icoBg, LV_ALIGN_LEFT_MID, 5, 0);
        lv_obj_clear_flag(icoBg, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(icoBg, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(icoBg, lv_color_hex(0x164E63), 0);

        lv_obj_t* ico = lv_label_create(icoBg);
        lv_label_set_text(ico, LV_SYMBOL_WIFI);
        lv_obj_set_style_text_font(ico, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(ico, COL_CYAN, 0);
        lv_obj_center(ico);

        lv_obj_t* lblScan = lv_label_create(scanCard);
        lv_label_set_text(lblScan, "Scan & Pair");
        lv_obj_set_style_text_font(lblScan, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lblScan, COL_TEXT, 0);
        lv_obj_align(lblScan, LV_ALIGN_LEFT_MID, 28, 0);

        lv_obj_t* chev = lv_label_create(scanCard);
        lv_label_set_text(chev, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(chev, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(chev, COL_CYAN, 0);
        lv_obj_align(chev, LV_ALIGN_RIGHT_MID, -6, 0);

        lv_group_add_obj(_grpPeers, scanCard);

        if (_peers.empty()) {
            lv_obj_t* emptyCard = makeBox(_peerList);
            lv_obj_set_size(emptyCard, 152, 46);
            lv_obj_set_style_bg_color(emptyCard, lv_color_hex(0x0E1525), 0);
            lv_obj_set_style_border_color(emptyCard, lv_color_hex(0x1E293B), 0);
            lv_obj_set_style_border_width(emptyCard, 1, 0);
            lv_obj_set_style_radius(emptyCard, 6, 0);

            lv_obj_t* lblEmpty = lv_label_create(emptyCard);
            lv_label_set_text(lblEmpty, "No peers yet.\nPress " LV_SYMBOL_OK " on Scan & Pair.");
            lv_obj_set_style_text_font(lblEmpty, &lv_font_montserrat_10, 0);
            lv_obj_set_style_text_color(lblEmpty, lv_color_hex(0x64748B), 0);
            lv_obj_set_style_text_align(lblEmpty, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(lblEmpty);

            if (_peersBtnBack) lv_group_add_obj(_grpPeers, _peersBtnBack);
            return;
        }

        for (size_t i = 0; i < _peers.size(); i++) {
            const PeerEntry& peer = _peers[i];
            lv_color_t accent = peerAccentColor(peer.uid);

            lv_obj_t* card = lv_btn_create(_peerList);
            lv_obj_set_size(card, 152, 30);
            lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
            clearFocusHalo(card);
            lv_obj_set_style_pad_all(card, 0, 0);
            lv_obj_set_style_radius(card, 6, 0);
            lv_obj_set_style_bg_color(card, COL_CARD, 0);
            lv_obj_set_style_bg_color(card, COL_CARD_FOCUS, LV_STATE_FOCUSED);
            lv_obj_set_style_bg_color(card, COL_CARD_FOCUS, LV_STATE_FOCUS_KEY);
            lv_obj_set_style_border_color(card, COL_BORDER, 0);
            lv_obj_set_style_border_width(card, 1, 0);
            lv_obj_set_style_border_color(card, COL_CYAN, LV_STATE_FOCUSED);
            lv_obj_set_style_border_width(card, 1, LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(card, COL_CYAN, LV_STATE_FOCUS_KEY);
            lv_obj_set_style_border_width(card, 1, LV_STATE_FOCUS_KEY);

            lv_obj_add_event_cb(card, [](lv_event_t* e) {
                size_t idx = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
                if (idx >= _peers.size()) return;
                if (_peers[idx].paired) {
                    openChat(_peers[idx].uid);
                } else {
                    setStatusToast("Pairing...", COL_AMBER);
                    RadioCmd cmd{};
                    cmd.type    = RadioCmdType::START_PAIRING;
                    cmd.peerUid = _peers[idx].uid;
                    xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
                }
            }, LV_EVENT_CLICKED, reinterpret_cast<void*>(i));
            lv_obj_add_event_cb(card, handlePeersEscKey, LV_EVENT_KEY, nullptr);

            // Circular HSV avatar + initials
            lv_obj_t* avatar = makeBox(card);
            lv_obj_set_size(avatar, 20, 20);
            lv_obj_align(avatar, LV_ALIGN_LEFT_MID, 5, 0);
            lv_obj_clear_flag(avatar, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_radius(avatar, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(avatar, accent, 0);

            lv_obj_t* lblInit = lv_label_create(avatar);
            lv_label_set_text_fmt(lblInit, "%02X",
                                  static_cast<unsigned int>((shortUid(peer.uid) >> 8) & 0xFF));
            lv_obj_set_style_text_font(lblInit, &lv_font_montserrat_10, 0);
            lv_obj_set_style_text_color(lblInit, lv_color_white(), 0);
            lv_obj_center(lblInit);

            if (peer.paired) {
                lv_obj_t* badge = makeBox(card);
                lv_obj_set_size(badge, 6, 6);
                lv_obj_set_pos(badge, 20, 19);
                lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
                lv_obj_set_style_bg_color(badge, COL_EMERALD, 0);
                lv_obj_set_style_border_color(badge, COL_CARD, 0);
                lv_obj_set_style_border_width(badge, 1, 0);
            }

            // Peer name + E2EE subtitle
            lv_obj_t* lblName = lv_label_create(card);
            lv_label_set_text(lblName, peer.label.c_str());
            lv_obj_set_width(lblName, 102);
            lv_label_set_long_mode(lblName, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_font(lblName, &lv_font_montserrat_12, 0);
            lv_obj_set_style_text_color(lblName, COL_TEXT, 0);
            lv_obj_set_pos(lblName, 30, 3);

            lv_obj_t* lblSub = lv_label_create(card);
            char subBuf[28];
            formatPeerSub(peer, subBuf, sizeof(subBuf));
            lv_label_set_text(lblSub, subBuf);
            lv_obj_set_style_text_font(lblSub, &lv_font_montserrat_10, 0);
            lv_obj_set_style_text_color(
                lblSub,
                (peer.paired && peer.hasLink) ? linkColor(peer.lastRssi10)
                                              : (peer.paired ? COL_EMERALD : COL_AMBER),
                0
            );
            lv_obj_set_pos(lblSub, 30, 16);
            _peers[i].subLbl = lblSub;

            lv_obj_t* pChev = lv_label_create(card);
            lv_label_set_text(pChev, LV_SYMBOL_RIGHT);
            lv_obj_set_style_text_font(pChev, &lv_font_montserrat_10, 0);
            lv_obj_set_style_text_color(pChev, COL_MUTED, 0);
            lv_obj_align(pChev, LV_ALIGN_RIGHT_MID, -6, 0);

            lv_group_add_obj(_grpPeers, card);
        }

        if (_peersBtnBack) lv_group_add_obj(_grpPeers, _peersBtnBack);
    }

    static void handleChatEscKey(lv_event_t* e) {
        if (lv_event_get_key(e) == LV_KEY_ESC) {
            showPeers();
        }
    }

    static void buildChatScreen() {
        // Top chat bar (160x20)
        lv_obj_t* bar = makeBox(_scrChat);
        lv_obj_set_size(bar, 160, 20);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
        lv_obj_set_style_border_color(bar, COL_BORDER, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);

        lv_obj_t* btnBack = lv_btn_create(bar);
        lv_obj_set_size(btnBack, 22, 16);
        lv_obj_align(btnBack, LV_ALIGN_LEFT_MID, 3, 0);
        clearFocusHalo(btnBack);
        lv_obj_set_style_pad_all(btnBack, 0, 0);
        lv_obj_set_style_radius(btnBack, 4, 0);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x243B55), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x243B55), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btnBack, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(btnBack, 1, 0);
        lv_obj_set_style_border_color(btnBack, COL_CYAN, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btnBack, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btnBack, COL_CYAN, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btnBack, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btnBack, [](lv_event_t*) { showPeers(); }, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(btnBack, handleChatEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lblBack = lv_label_create(btnBack);
        lv_label_set_text(lblBack, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_font(lblBack, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblBack, COL_TEXT, 0);
        lv_obj_center(lblBack);

        _peerDot = makeBox(bar);
        lv_obj_set_size(_peerDot, 8, 8);
        lv_obj_align(_peerDot, LV_ALIGN_LEFT_MID, 29, 0);
        lv_obj_set_style_radius(_peerDot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(_peerDot, COL_EMERALD, 0);

        _lblChatTitle = lv_label_create(bar);
        lv_obj_set_width(_lblChatTitle, 64);
        lv_label_set_long_mode(_lblChatTitle, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(_lblChatTitle, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblChatTitle, COL_TEXT, 0);
        lv_obj_align(_lblChatTitle, LV_ALIGN_LEFT_MID, 38, 0);

        // 4-bar RF link quality meter
        lv_obj_t* sigWrap = makeBox(bar);
        lv_obj_set_size(sigWrap, 18, 12);
        lv_obj_align(sigWrap, LV_ALIGN_RIGHT_MID, -34, 0);
        lv_obj_set_style_bg_opa(sigWrap, LV_OPA_TRANSP, 0);
        for (int b = 0; b < 4; b++) {
            _chatBars[b] = makeBox(sigWrap);
            lv_obj_set_size(_chatBars[b], 3, (b + 1) * 3);
            lv_obj_align(_chatBars[b], LV_ALIGN_BOTTOM_LEFT, b * 5, 0);
            lv_obj_set_style_radius(_chatBars[b], 1, 0);
            lv_obj_set_style_bg_color(_chatBars[b], lv_color_hex(0x1E293B), 0);
        }

        // T9 mode pill
        lv_obj_t* t9Pill = makeBox(bar);
        lv_obj_set_size(t9Pill, 28, 14);
        lv_obj_align(t9Pill, LV_ALIGN_RIGHT_MID, -3, 0);
        lv_obj_set_style_bg_color(t9Pill, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_color(t9Pill, COL_AMBER, 0);
        lv_obj_set_style_border_width(t9Pill, 1, 0);
        lv_obj_set_style_radius(t9Pill, 4, 0);

        _lblT9Mode = lv_label_create(t9Pill);
        lv_label_set_text(_lblT9Mode, T9Keypad::modeLabel());
        lv_obj_set_style_text_font(_lblT9Mode, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblT9Mode, COL_AMBER, 0);
        lv_obj_center(_lblT9Mode);

        // Bubble feed (160x78, y=20..98)
        _chatHistory = makeBox(_scrChat);
        lv_obj_add_flag(_chatHistory, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(_chatHistory, 160, 78);
        lv_obj_align(_chatHistory, LV_ALIGN_TOP_MID, 0, 20);
        lv_obj_set_flex_flow(_chatHistory, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_color(_chatHistory, COL_BG, 0);
        lv_obj_set_style_pad_all(_chatHistory, 3, 0);
        lv_obj_set_style_pad_row(_chatHistory, 4, 0);
        styleThinScrollbar(_chatHistory);

        // Bottom composer dock (160x30, y=98..128)
        lv_obj_t* dock = makeBox(_scrChat);
        lv_obj_set_size(dock, 160, 30);
        lv_obj_align(dock, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(dock, COL_FOOTER, 0);
        lv_obj_set_style_border_color(dock, COL_BORDER, 0);
        lv_obj_set_style_border_width(dock, 1, 0);
        lv_obj_set_style_border_side(dock, LV_BORDER_SIDE_TOP, 0);

        _taComposer = lv_textarea_create(dock);
        lv_textarea_set_one_line(_taComposer, true);
        lv_obj_set_size(_taComposer, 116, 24);
        lv_obj_align(_taComposer, LV_ALIGN_LEFT_MID, 3, 0);
        lv_textarea_set_max_length(_taComposer, MAX_APP_MSG_LEN);
        lv_textarea_set_placeholder_text(_taComposer, "Message...");
        clearFocusHalo(_taComposer);
        lv_obj_set_style_pad_top(_taComposer, 4, 0);
        lv_obj_set_style_pad_bottom(_taComposer, 2, 0);
        lv_obj_set_style_pad_left(_taComposer, 5, 0);
        lv_obj_set_style_pad_right(_taComposer, 5, 0);
        lv_obj_set_style_bg_color(_taComposer, COL_CARD, 0);
        lv_obj_set_style_bg_color(_taComposer, COL_CARD_FOCUS, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(_taComposer, COL_CARD_FOCUS, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_text_color(_taComposer, COL_TEXT, 0);
        lv_obj_set_style_text_font(_taComposer, &lv_font_montserrat_12, 0);
        lv_obj_set_style_border_color(_taComposer, lv_color_hex(0x2A3A54), 0);
        lv_obj_set_style_border_width(_taComposer, 1, 0);
        lv_obj_set_style_border_color(_taComposer, COL_CYAN, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(_taComposer, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(_taComposer, COL_CYAN, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(_taComposer, 1, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_radius(_taComposer, 5, 0);
        lv_obj_add_event_cb(_taComposer, [](lv_event_t*) { sendCurrentMessage(); },
                            LV_EVENT_READY, nullptr);
        lv_obj_add_event_cb(_taComposer, handleChatEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* btnSend = lv_btn_create(dock);
        lv_obj_set_size(btnSend, 34, 24);
        lv_obj_align(btnSend, LV_ALIGN_RIGHT_MID, -3, 0);
        clearFocusHalo(btnSend);
        lv_obj_set_style_pad_all(btnSend, 0, 0);
        lv_obj_set_style_radius(btnSend, 5, 0);
        lv_obj_set_style_bg_color(btnSend, lv_color_hex(0x0369A1), 0);
        lv_obj_set_style_bg_color(btnSend, lv_color_hex(0x0284C7), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btnSend, lv_color_hex(0x0284C7), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btnSend, COL_CYAN, 0);
        lv_obj_set_style_border_width(btnSend, 1, 0);
        lv_obj_set_style_border_color(btnSend, lv_color_white(), LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btnSend, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btnSend, lv_color_white(), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btnSend, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btnSend, [](lv_event_t*) { sendCurrentMessage(); },
                            LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(btnSend, handleChatEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lblSend = lv_label_create(btnSend);
        lv_label_set_text(lblSend, "TX");
        lv_obj_set_style_text_font(lblSend, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblSend, COL_TEXT, 0);
        lv_obj_center(lblSend);

        lv_group_add_obj(_grpChat, _taComposer);
        lv_group_add_obj(_grpChat, btnSend);
        lv_group_add_obj(_grpChat, btnBack);
    }

    static void showHome() {
        _pendingBubbles.clear();
        lv_scr_load(_scrHome);
        if (DisplayAndKeypad::keypadIndev) {
            lv_indev_set_group(DisplayAndKeypad::keypadIndev, _grpHome);
        }
        if (_btnMenuMsgs) {
            lv_group_focus_obj(_btnMenuMsgs);
        }
    }

    static void showPeers() {
        _pendingBubbles.clear();
        lv_scr_load(_scrPeers);
        if (DisplayAndKeypad::keypadIndev) {
            lv_indev_set_group(DisplayAndKeypad::keypadIndev, _grpPeers);
        }
        if (_peerList && lv_obj_get_child_cnt(_peerList) > 0) {
            lv_group_focus_obj(lv_obj_get_child(_peerList, 0));
        }
    }

    static void openChat(uint64_t peerUid) {
        _activePeerUid = peerUid;
        _pendingBubbles.clear();

        if (_peerDot) {
            lv_obj_set_style_bg_color(_peerDot, peerAccentColor(peerUid), 0);
        }

        const char* titleText = nullptr;
        bool    peerHasLink = false;
        int16_t peerRssi10  = 0;
        for (const auto& p : _peers) {
            if (p.uid == peerUid) {
                titleText   = p.label.c_str();
                peerHasLink = p.hasLink;
                peerRssi10  = p.lastRssi10;
                break;
            }
        }
        updateChatLinkMeter(peerHasLink, peerRssi10);
        if (titleText && titleText[0]) {
            lv_label_set_text(_lblChatTitle, titleText);
        } else {
            lv_label_set_text_fmt(_lblChatTitle, "Peer %04X",
                                  static_cast<unsigned int>(shortUid(peerUid)));
        }

        lv_obj_clean(_chatHistory);

        // Load encrypted chat history from LittleFS
        for (const auto& rec : EncryptedChatStore::loadRecent(peerUid, 20)) {
            appendChatBubble(rec.text.c_str(), rec.outgoing, 0);
        }

        lv_scr_load(_scrChat);
        if (DisplayAndKeypad::keypadIndev) {
            lv_indev_set_group(DisplayAndKeypad::keypadIndev, _grpChat);
        }
        lv_group_focus_obj(_taComposer);
    }

    static void sendCurrentMessage() {
        const char* txt = lv_textarea_get_text(_taComposer);
        size_t len = strlen(txt);
        if (len == 0 || _activePeerUid == 0) return;

        uint32_t msgId = esp_random();
        if (msgId == 0) msgId = 1;

        RadioCmd cmd{};
        cmd.type    = RadioCmdType::SEND_MESSAGE;
        cmd.peerUid = _activePeerUid;
        cmd.msgId   = msgId;
        cmd.len     = static_cast<uint16_t>(min<size_t>(len, sizeof(cmd.payload)));
        memcpy(cmd.payload, txt, cmd.len);

        if (xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) {
            appendChatBubble(txt, true, msgId);
            lv_textarea_set_text(_taComposer, "");
        }
    }

    static void appendChatBubble(const char* text, bool outgoing, uint32_t pendingMsgId) {
        lv_obj_t* row = makeBox(_chatHistory);
        lv_obj_set_size(row, 150, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row,
                              outgoing ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_END,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_pad_column(row, 3, 0);

        lv_obj_t* bubble = makeBox(row);
        lv_obj_set_size(bubble, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(bubble, outgoing ? 116 : 124, 0);
        lv_obj_set_style_bg_color(bubble,
                                  outgoing ? lv_color_hex(0x0C3B5E) : lv_color_hex(0x162238),
                                  0);
        lv_obj_set_style_border_color(bubble,
                                      outgoing ? COL_CYAN : peerAccentColor(_activePeerUid),
                                      0);
        lv_obj_set_style_border_width(bubble, 1, 0);
        lv_obj_set_style_radius(bubble, 6, 0);
        lv_obj_set_style_pad_ver(bubble, 3, 0);
        lv_obj_set_style_pad_hor(bubble, 6, 0);

        lv_obj_t* lbl = lv_label_create(bubble);
        lv_label_set_text(lbl, text);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(lbl, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(lbl, outgoing ? 102 : 110, 0);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lbl, COL_TEXT, 0);

        if (outgoing) {
            lv_obj_t* dot = makeBox(row);
            lv_obj_set_size(dot, 7, 7);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            if (pendingMsgId != 0) {
                lv_obj_set_style_bg_opa(dot, LV_OPA_TRANSP, 0);
                lv_obj_set_style_border_color(dot, COL_CYAN, 0);
                lv_obj_set_style_border_width(dot, 1, 0);
                _pendingBubbles.push_back({pendingMsgId, dot});
            } else {
                lv_obj_set_style_bg_color(dot, COL_EMERALD, 0);
            }
        }

        lv_obj_scroll_to_view(row, LV_ANIM_OFF);
    }

    static void setStatusToast(const char* msg, lv_color_t col) {
        if (_lblStatus) {
            lv_obj_set_style_text_color(_lblStatus, col, 0);
            lv_label_set_text(_lblStatus, msg);
        }
        if (_lblPeersStatus) {
            lv_obj_set_style_text_color(_lblPeersStatus, col, 0);
            lv_label_set_text(_lblPeersStatus, msg);
        }
    }

    static void handleRangeEscKey(lv_event_t* e) {
        if (lv_event_get_key(e) == LV_KEY_ESC) {
            closeRangeTest();
        }
    }

    static void sendRangeConfig(bool reset) {
        RadioCmd cmd{};
        cmd.type           = RadioCmdType::RANGE_CONFIG;
        cmd.rangeMode      = _rngMode;
        cmd.rangeSf        = _rngSf;
        cmd.rangeTxPowerDbm = _rngPwr;
        cmd.rangeReset     = reset;
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
    }

    static void refreshRangeControls() {
        const bool isTx = (_rngMode == RangeTestMode::TX_PING);
        if (_rngModePill && _lblRngBadge) {
            lv_obj_set_style_bg_color(_rngModePill,
                                      lv_color_hex(isTx ? 0x0C3B5E : 0x14532D), 0);
            lv_obj_set_style_border_color(_rngModePill, isTx ? COL_CYAN : COL_EMERALD, 0);
            lv_obj_set_style_text_color(_lblRngBadge, isTx ? COL_CYAN : COL_EMERALD, 0);
            lv_label_set_text(_lblRngBadge, isTx ? "TX PING" : "RX PONG");
        }
        if (_btnRngMode && _lblRngModeBtn) {
            lv_obj_set_style_border_color(_btnRngMode, isTx ? COL_CYAN : COL_EMERALD, 0);
            lv_label_set_text(_lblRngModeBtn, isTx ? "TX" : "RX");
        }
        if (_lblRngSfBtn) {
            lv_label_set_text_fmt(_lblRngSfBtn, "SF%u", static_cast<unsigned int>(_rngSf));
        }
        if (_lblRngPwrBtn) {
            lv_label_set_text_fmt(_lblRngPwrBtn, "%ddB", static_cast<int>(_rngPwr));
        }
    }

    static lv_obj_t* makeRangePillBtn(lv_obj_t* parent, lv_coord_t w,
                                      lv_color_t bg, lv_color_t borderCol,
                                      lv_obj_t** outLbl, const char* initText) {
        lv_obj_t* btn = lv_btn_create(parent);
        lv_obj_set_size(btn, w, 20);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        clearFocusHalo(btn);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_radius(btn, 4, 0);
        lv_obj_set_style_bg_color(btn, bg, 0);
        lv_obj_set_style_bg_color(btn, COL_CARD_FOCUS, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btn, COL_CARD_FOCUS, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btn, borderCol, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, lv_color_white(), LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, lv_color_white(), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btn, handleRangeEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, initText);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
        lv_obj_center(lbl);
        if (outLbl) *outLbl = lbl;
        return btn;
    }

    static lv_obj_t* makeRangeCard(lv_obj_t* parent, const char* title, lv_color_t accent,
                                   lv_obj_t** outRssi, lv_obj_t** outSnr) {
        lv_obj_t* card = makeBox(parent);
        lv_obj_set_size(card, 74, 44);
        lv_obj_set_style_bg_color(card, COL_CARD, 0);
        lv_obj_set_style_border_color(card, COL_BORDER, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_radius(card, 6, 0);

        lv_obj_t* hdr = lv_label_create(card);
        lv_label_set_text(hdr, title);
        lv_obj_set_style_text_font(hdr, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(hdr, accent, 0);
        lv_obj_set_pos(hdr, 5, 3);

        lv_obj_t* lblRssi = lv_label_create(card);
        lv_label_set_text(lblRssi, "--.-");
        lv_obj_set_style_text_font(lblRssi, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lblRssi, COL_MUTED, 0);
        lv_obj_set_pos(lblRssi, 5, 15);
        *outRssi = lblRssi;

        lv_obj_t* lblSnr = lv_label_create(card);
        lv_label_set_text(lblSnr, "SNR --.-");
        lv_obj_set_style_text_font(lblSnr, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblSnr, COL_MUTED, 0);
        lv_obj_set_pos(lblSnr, 5, 30);
        *outSnr = lblSnr;

        return card;
    }

    static void buildRangeScreen() {
        // Top header bar (160x20)
        lv_obj_t* bar = makeBox(_scrRange);
        lv_obj_set_size(bar, 160, 20);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
        lv_obj_set_style_border_color(bar, COL_BORDER, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);

        lv_obj_t* btnBack = lv_btn_create(bar);
        lv_obj_set_size(btnBack, 22, 16);
        lv_obj_align(btnBack, LV_ALIGN_LEFT_MID, 3, 0);
        clearFocusHalo(btnBack);
        lv_obj_set_style_pad_all(btnBack, 0, 0);
        lv_obj_set_style_radius(btnBack, 4, 0);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x243B55), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x243B55), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btnBack, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(btnBack, 1, 0);
        lv_obj_set_style_border_color(btnBack, COL_CYAN, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btnBack, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btnBack, COL_CYAN, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btnBack, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btnBack, [](lv_event_t*) { closeRangeTest(); }, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(btnBack, handleRangeEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lblBack = lv_label_create(btnBack);
        lv_label_set_text(lblBack, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_font(lblBack, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblBack, COL_TEXT, 0);
        lv_obj_center(lblBack);

        lv_obj_t* title = lv_label_create(bar);
        lv_label_set_text(title, "RANGE");
        lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(title, COL_TEXT, 0);
        lv_obj_align(title, LV_ALIGN_LEFT_MID, 29, 0);

        _rngModePill = makeBox(bar);
        lv_obj_set_size(_rngModePill, 54, 14);
        lv_obj_align(_rngModePill, LV_ALIGN_RIGHT_MID, -3, 0);
        lv_obj_set_style_bg_color(_rngModePill, lv_color_hex(0x0C3B5E), 0);
        lv_obj_set_style_border_color(_rngModePill, COL_CYAN, 0);
        lv_obj_set_style_border_width(_rngModePill, 1, 0);
        lv_obj_set_style_radius(_rngModePill, 4, 0);

        _lblRngBadge = lv_label_create(_rngModePill);
        lv_label_set_text(_lblRngBadge, "TX PING");
        lv_obj_set_style_text_font(_lblRngBadge, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblRngBadge, COL_CYAN, 0);
        lv_obj_center(_lblRngBadge);

        // Control pill row (152x20, y=23..43)
        lv_obj_t* ctrlRow = makeBox(_scrRange);
        lv_obj_set_size(ctrlRow, 152, 20);
        lv_obj_align(ctrlRow, LV_ALIGN_TOP_MID, 0, 23);
        lv_obj_set_style_bg_opa(ctrlRow, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(ctrlRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(ctrlRow, 3, 0);

        _btnRngMode = makeRangePillBtn(ctrlRow, 44, COL_CARD, COL_CYAN, &_lblRngModeBtn, "TX");
        lv_obj_add_event_cb(_btnRngMode, [](lv_event_t*) {
            _rngMode = (_rngMode == RangeTestMode::TX_PING)
                ? RangeTestMode::RX_PONG : RangeTestMode::TX_PING;
            refreshRangeControls();
            sendRangeConfig(true);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnSf = makeRangePillBtn(ctrlRow, 34, COL_CARD, COL_BORDER, &_lblRngSfBtn, "SF9");
        lv_obj_add_event_cb(btnSf, [](lv_event_t*) {
            _rngSf = (_rngSf >= 9) ? 7 : (_rngSf + 1);
            refreshRangeControls();
            sendRangeConfig(false);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnPwr = makeRangePillBtn(ctrlRow, 38, COL_CARD, COL_BORDER, &_lblRngPwrBtn, "14dB");
        lv_obj_add_event_cb(btnPwr, [](lv_event_t*) {
            _rngPwr = (_rngPwr >= 14) ? 2 : (_rngPwr + 4);
            refreshRangeControls();
            sendRangeConfig(false);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnRst = makeRangePillBtn(ctrlRow, 27, lv_color_hex(0x2A1822),
                                            lv_color_hex(0x7F1D1D), nullptr, "RST");
        lv_obj_add_event_cb(btnRst, [](lv_event_t*) {
            sendRangeConfig(true);
        }, LV_EVENT_CLICKED, nullptr);

        // Two telemetry cards (152x44, y=47..91)
        lv_obj_t* cardRow = makeBox(_scrRange);
        lv_obj_set_size(cardRow, 152, 44);
        lv_obj_align(cardRow, LV_ALIGN_TOP_MID, 0, 47);
        lv_obj_set_style_bg_opa(cardRow, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(cardRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(cardRow, 4, 0);

        makeRangeCard(cardRow, "LOCAL dBm", COL_CYAN, &_lblRngLocalRssi, &_lblRngLocalSnr);
        makeRangeCard(cardRow, "PEER dBm", COL_AMBER, &_lblRngPeerRssi, &_lblRngPeerSnr);

        // Signal bar + RTT status row (152x14, y=95..109)
        lv_obj_t* sigRow = makeBox(_scrRange);
        lv_obj_set_size(sigRow, 152, 14);
        lv_obj_align(sigRow, LV_ALIGN_TOP_MID, 0, 95);
        lv_obj_set_style_bg_opa(sigRow, LV_OPA_TRANSP, 0);

        lv_obj_t* sigShell = makeBox(sigRow);
        lv_obj_set_size(sigShell, 84, 8);
        lv_obj_align(sigShell, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_color(sigShell, COL_CARD, 0);
        lv_obj_set_style_border_color(sigShell, COL_BORDER, 0);
        lv_obj_set_style_border_width(sigShell, 1, 0);
        lv_obj_set_style_radius(sigShell, 3, 0);

        _rngSigFill = makeBox(sigShell);
        lv_obj_set_size(_rngSigFill, 0, 4);
        lv_obj_set_pos(_rngSigFill, 1, 1);
        lv_obj_set_style_bg_color(_rngSigFill, COL_EMERALD, 0);
        lv_obj_set_style_radius(_rngSigFill, 2, 0);

        _lblRngRtt = lv_label_create(sigRow);
        lv_label_set_text(_lblRngRtt, "Ready");
        lv_obj_set_style_text_font(_lblRngRtt, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblRngRtt, COL_MUTED, 0);
        lv_obj_align(_lblRngRtt, LV_ALIGN_RIGHT_MID, 0, 0);

        // Footer (160x16, y=112..128)
        lv_obj_t* foot = makeBox(_scrRange);
        lv_obj_set_size(foot, 160, 16);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(foot, COL_FOOTER, 0);
        lv_obj_set_style_border_color(foot, COL_BORDER, 0);
        lv_obj_set_style_border_width(foot, 1, 0);
        lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);

        _lblRngStats = lv_label_create(foot);
        lv_label_set_text(_lblRngStats, "OK 0/0 L:0%");
        lv_obj_set_style_text_font(_lblRngStats, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblRngStats, COL_EMERALD, 0);
        lv_obj_align(_lblRngStats, LV_ALIGN_LEFT_MID, 5, 0);

        lv_obj_t* lblExit = lv_label_create(foot);
        lv_label_set_text(lblExit, "BK Exit");
        lv_obj_set_style_text_font(lblExit, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblExit, COL_MUTED, 0);
        lv_obj_align(lblExit, LV_ALIGN_RIGHT_MID, -5, 0);

        lv_group_add_obj(_grpRange, _btnRngMode);
        lv_group_add_obj(_grpRange, btnSf);
        lv_group_add_obj(_grpRange, btnPwr);
        lv_group_add_obj(_grpRange, btnRst);
        lv_group_add_obj(_grpRange, btnBack);
    }

    static void openRangeTest() {
        _rngMode = RangeTestMode::TX_PING;
        _rngSf   = 9;
        _rngPwr  = 14;
        refreshRangeControls();

        RangeStats initSt{};
        initSt.mode       = _rngMode;
        initSt.sf         = _rngSf;
        initSt.txPowerDbm = _rngPwr;
        onRangeUpdate(initSt);

        lv_scr_load(_scrRange);
        if (DisplayAndKeypad::keypadIndev) {
            lv_indev_set_group(DisplayAndKeypad::keypadIndev, _grpRange);
        }
        lv_group_focus_obj(_btnRngMode);
        sendRangeConfig(true);
    }

    static void closeRangeTest() {
        RadioCmd cmd{};
        cmd.type      = RadioCmdType::RANGE_CONFIG;
        cmd.rangeMode = RangeTestMode::OFF;
        xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        showHome();
    }

    static void setSettingsToast(const char* msg, lv_color_t col) {
        if (_lblSetStatus) {
            lv_obj_set_style_text_color(_lblSetStatus, col, 0);
            lv_label_set_text(_lblSetStatus, msg);
        }
    }

    static void refreshSettingsLabels() {
        AppSettingsData cfg = AppSettings::get();
        if (_lblSetSleepVal) {
            char buf[12];
            AppSettings::formatSleepLabel(cfg.screenSleepSec, buf, sizeof(buf));
            lv_label_set_text(_lblSetSleepVal, buf);
        }
        if (_lblSetPairVal) {
            lv_label_set_text_fmt(_lblSetPairVal, "%us", static_cast<unsigned int>(cfg.pairWindowSec));
        }
        if (_lblSetSasVal) {
            lv_label_set_text_fmt(_lblSetSasVal, "%us", static_cast<unsigned int>(cfg.sasTimeoutSec));
        }
        if (_lblSetLockVal) {
            char buf[12];
            AppSettings::formatAutoLockLabel(cfg.autoLockSec, buf, sizeof(buf));
            lv_label_set_text(_lblSetLockVal, buf);
        }
        if (_lblSetBeepVal) {
            lv_label_set_text(_lblSetBeepVal, cfg.msgBeep ? "ON" : "OFF");
            lv_obj_set_style_text_color(_lblSetBeepVal, cfg.msgBeep ? COL_EMERALD : COL_MUTED, 0);
        }
    }

    static void saveDeviceName(bool showToast) {
        if (!_taDevName) return;
        const char* raw = lv_textarea_get_text(_taDevName);
        AppSettingsData cfg = AppSettings::get();
        if (strcmp(cfg.deviceName, raw ? raw : "") == 0) return;

        memset(cfg.deviceName, 0, sizeof(cfg.deviceName));
        if (raw) strncpy(cfg.deviceName, raw, sizeof(cfg.deviceName) - 1);
        AppSettings::save(cfg);

        AppSettingsData saved = AppSettings::get();
        if (strcmp(lv_textarea_get_text(_taDevName), saved.deviceName) != 0) {
            lv_textarea_set_text(_taDevName, saved.deviceName);
        }
        if (showToast) {
            setSettingsToast("Name saved", COL_EMERALD);
        }
    }

    static void closeSettings() {
        saveDeviceName(false);
        showHome();
    }

    static void handleSettingsEscKey(lv_event_t* e) {
        if (lv_event_get_key(e) == LV_KEY_ESC) {
            closeSettings();
        }
    }

    static lv_obj_t* makeSettingToggleRow(lv_obj_t* parent, const char* title,
                                          lv_obj_t** outValLbl) {
        lv_obj_t* btn = lv_btn_create(parent);
        lv_obj_set_size(btn, 152, 22);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        clearFocusHalo(btn);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_radius(btn, 5, 0);
        lv_obj_set_style_bg_color(btn, COL_CARD, 0);
        lv_obj_set_style_bg_color(btn, COL_CARD_FOCUS, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btn, COL_CARD_FOCUS, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btn, COL_BORDER, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, COL_AMBER, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, COL_AMBER, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btn, handleSettingsEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lblTitle = lv_label_create(btn);
        lv_label_set_text(lblTitle, title);
        lv_obj_set_style_text_font(lblTitle, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblTitle, COL_TEXT, 0);
        lv_obj_align(lblTitle, LV_ALIGN_LEFT_MID, 6, 0);

        lv_obj_t* lblVal = lv_label_create(btn);
        lv_label_set_text(lblVal, "--");
        lv_obj_set_style_text_font(lblVal, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblVal, COL_CYAN, 0);
        lv_obj_align(lblVal, LV_ALIGN_RIGHT_MID, -6, 0);
        if (outValLbl) *outValLbl = lblVal;
        return btn;
    }

    static void buildSettingsScreen() {
        // Top header bar (160x20)
        lv_obj_t* bar = makeBox(_scrSettings);
        lv_obj_set_size(bar, 160, 20);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
        lv_obj_set_style_border_color(bar, COL_BORDER, 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);

        lv_obj_t* btnBack = lv_btn_create(bar);
        lv_obj_set_size(btnBack, 22, 16);
        lv_obj_align(btnBack, LV_ALIGN_LEFT_MID, 3, 0);
        clearFocusHalo(btnBack);
        lv_obj_set_style_pad_all(btnBack, 0, 0);
        lv_obj_set_style_radius(btnBack, 4, 0);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x243B55), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btnBack, lv_color_hex(0x243B55), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btnBack, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(btnBack, 1, 0);
        lv_obj_set_style_border_color(btnBack, COL_AMBER, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btnBack, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btnBack, COL_AMBER, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btnBack, 1, LV_STATE_FOCUS_KEY);
        lv_obj_add_event_cb(btnBack, [](lv_event_t*) { closeSettings(); }, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(btnBack, handleSettingsEscKey, LV_EVENT_KEY, nullptr);

        lv_obj_t* lblBack = lv_label_create(btnBack);
        lv_label_set_text(lblBack, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_font(lblBack, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblBack, COL_TEXT, 0);
        lv_obj_center(lblBack);

        lv_obj_t* title = lv_label_create(bar);
        lv_label_set_text(title, "SETTINGS");
        lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(title, COL_TEXT, 0);
        lv_obj_align(title, LV_ALIGN_LEFT_MID, 29, 0);

        lv_obj_t* t9Pill = makeBox(bar);
        lv_obj_set_size(t9Pill, 28, 14);
        lv_obj_align(t9Pill, LV_ALIGN_RIGHT_MID, -3, 0);
        lv_obj_set_style_bg_color(t9Pill, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_color(t9Pill, COL_AMBER, 0);
        lv_obj_set_style_border_width(t9Pill, 1, 0);
        lv_obj_set_style_radius(t9Pill, 4, 0);

        _lblSetT9Mode = lv_label_create(t9Pill);
        lv_label_set_text(_lblSetT9Mode, T9Keypad::modeLabel());
        lv_obj_set_style_text_font(_lblSetT9Mode, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblSetT9Mode, COL_AMBER, 0);
        lv_obj_center(_lblSetT9Mode);

        // Scrollable settings list (160x92, y=20..112)
        _settingsList = makeBox(_scrSettings);
        lv_obj_add_flag(_settingsList, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(_settingsList, 160, 92);
        lv_obj_align(_settingsList, LV_ALIGN_TOP_MID, 0, 20);
        lv_obj_set_flex_flow(_settingsList, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_color(_settingsList, COL_BG, 0);
        lv_obj_set_style_pad_all(_settingsList, 4, 0);
        lv_obj_set_style_pad_row(_settingsList, 4, 0);
        styleThinScrollbar(_settingsList);

        // Device Name Card (152x38)
        lv_obj_t* nameCard = makeBox(_settingsList);
        lv_obj_set_size(nameCard, 152, 38);
        lv_obj_set_style_bg_color(nameCard, COL_CARD, 0);
        lv_obj_set_style_border_color(nameCard, COL_BORDER, 0);
        lv_obj_set_style_border_width(nameCard, 1, 0);
        lv_obj_set_style_radius(nameCard, 5, 0);

        lv_obj_t* lblNameHdr = lv_label_create(nameCard);
        lv_label_set_text(lblNameHdr, "My Peer Name");
        lv_obj_set_style_text_font(lblNameHdr, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lblNameHdr, COL_MUTED, 0);
        lv_obj_set_pos(lblNameHdr, 5, 2);

        _taDevName = lv_textarea_create(nameCard);
        lv_textarea_set_one_line(_taDevName, true);
        lv_obj_set_size(_taDevName, 142, 20);
        lv_obj_align(_taDevName, LV_ALIGN_BOTTOM_MID, 0, -2);
        lv_textarea_set_max_length(_taDevName, 15);
        lv_textarea_set_placeholder_text(_taDevName, "Peer name...");
        lv_obj_add_flag(_taDevName, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        clearFocusHalo(_taDevName);
        lv_obj_set_style_pad_top(_taDevName, 2, 0);
        lv_obj_set_style_pad_bottom(_taDevName, 2, 0);
        lv_obj_set_style_pad_left(_taDevName, 5, 0);
        lv_obj_set_style_pad_right(_taDevName, 5, 0);
        lv_obj_set_style_bg_color(_taDevName, COL_BG, 0);
        lv_obj_set_style_bg_color(_taDevName, COL_CARD_FOCUS, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(_taDevName, COL_CARD_FOCUS, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_text_color(_taDevName, COL_TEXT, 0);
        lv_obj_set_style_text_font(_taDevName, &lv_font_montserrat_12, 0);
        lv_obj_set_style_border_color(_taDevName, lv_color_hex(0x2A3A54), 0);
        lv_obj_set_style_border_width(_taDevName, 1, 0);
        lv_obj_set_style_border_color(_taDevName, COL_AMBER, LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(_taDevName, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(_taDevName, COL_AMBER, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(_taDevName, 1, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_radius(_taDevName, 4, 0);
        lv_obj_add_event_cb(_taDevName, [](lv_event_t*) { saveDeviceName(true); }, LV_EVENT_READY, nullptr);
        lv_obj_add_event_cb(_taDevName, [](lv_event_t*) { saveDeviceName(false); }, LV_EVENT_DEFOCUSED, nullptr);
        lv_obj_add_event_cb(_taDevName, [](lv_event_t* e) {
            lv_obj_t* card = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
            if (card) lv_obj_scroll_to_view(card, LV_ANIM_OFF);
        }, LV_EVENT_FOCUSED, nameCard);
        lv_obj_add_event_cb(_taDevName, handleSettingsEscKey, LV_EVENT_KEY, nullptr);

        // Toggle rows
        lv_obj_t* btnSleep = makeSettingToggleRow(_settingsList, "Screen Sleep", &_lblSetSleepVal);
        lv_obj_add_event_cb(btnSleep, [](lv_event_t*) {
            AppSettingsData cfg = AppSettings::get();
            cfg.screenSleepSec = AppSettings::nextScreenSleep(cfg.screenSleepSec);
            AppSettings::save(cfg);
            refreshSettingsLabels();
            setSettingsToast("Screen sleep updated", COL_CYAN);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnPair = makeSettingToggleRow(_settingsList, "Pair Window", &_lblSetPairVal);
        lv_obj_add_event_cb(btnPair, [](lv_event_t*) {
            AppSettingsData cfg = AppSettings::get();
            cfg.pairWindowSec = AppSettings::nextPairWindow(cfg.pairWindowSec);
            AppSettings::save(cfg);
            refreshSettingsLabels();
            setSettingsToast("Pair window updated", COL_CYAN);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnSas = makeSettingToggleRow(_settingsList, "SAS Timeout", &_lblSetSasVal);
        lv_obj_add_event_cb(btnSas, [](lv_event_t*) {
            AppSettingsData cfg = AppSettings::get();
            cfg.sasTimeoutSec = AppSettings::nextSasTimeout(cfg.sasTimeoutSec);
            AppSettings::save(cfg);
            refreshSettingsLabels();
            setSettingsToast("SAS timeout updated", COL_CYAN);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnBeep = makeSettingToggleRow(_settingsList, "Msg Beep", &_lblSetBeepVal);
        lv_obj_add_event_cb(btnBeep, [](lv_event_t*) {
            AppSettingsData cfg = AppSettings::get();
            cfg.msgBeep = !cfg.msgBeep;
            AppSettings::save(cfg);
            refreshSettingsLabels();
            if (cfg.msgBeep) DisplayAndKeypad::playConfirmChirp();
            setSettingsToast(cfg.msgBeep ? "Msg beep ON" : "Msg beep OFF",
                             cfg.msgBeep ? COL_EMERALD : COL_MUTED);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* btnAutoLock = makeSettingToggleRow(_settingsList, "Auto-Lock", &_lblSetLockVal);
        lv_obj_add_event_cb(btnAutoLock, [](lv_event_t*) {
            AppSettingsData cfg = AppSettings::get();
            cfg.autoLockSec = AppSettings::nextAutoLock(cfg.autoLockSec);
            AppSettings::save(cfg);
            refreshSettingsLabels();
            setSettingsToast("Auto-lock updated", COL_CYAN);
        }, LV_EVENT_CLICKED, nullptr);

        lv_obj_t* lblLockNowVal = nullptr;
        lv_obj_t* btnLockNow = makeSettingToggleRow(_settingsList, "Lock Now", &lblLockNowVal);
        if (lblLockNowVal) {
            lv_label_set_text(lblLockNowVal, LV_SYMBOL_RIGHT);
            lv_obj_set_style_text_color(lblLockNowVal, COL_CORAL, 0);
        }
        lv_obj_add_event_cb(btnLockNow, [](lv_event_t*) {
            RadioCmd cmd{};
            cmd.type = RadioCmdType::LOCK_VAULT;
            xQueueSend(gRadioQueue, &cmd, pdMS_TO_TICKS(50));
        }, LV_EVENT_CLICKED, nullptr);

        // Bottom toast/hint bar (160x16)
        lv_obj_t* foot = makeBox(_scrSettings);
        lv_obj_set_size(foot, 160, 16);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(foot, COL_FOOTER, 0);
        lv_obj_set_style_border_color(foot, COL_BORDER, 0);
        lv_obj_set_style_border_width(foot, 1, 0);
        lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);

        _lblSetStatus = lv_label_create(foot);
        lv_obj_set_width(_lblSetStatus, 152);
        lv_label_set_long_mode(_lblSetStatus, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(_lblSetStatus, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(_lblSetStatus, COL_MUTED, 0);
        lv_label_set_text(_lblSetStatus, LV_SYMBOL_OK " Toggle | Back Home");
        lv_obj_align(_lblSetStatus, LV_ALIGN_LEFT_MID, 5, 0);

        lv_group_add_obj(_grpSettings, _taDevName);
        lv_group_add_obj(_grpSettings, btnSleep);
        lv_group_add_obj(_grpSettings, btnPair);
        lv_group_add_obj(_grpSettings, btnSas);
        lv_group_add_obj(_grpSettings, btnBeep);
        lv_group_add_obj(_grpSettings, btnAutoLock);
        lv_group_add_obj(_grpSettings, btnLockNow);
        lv_group_add_obj(_grpSettings, btnBack);

        refreshSettingsLabels();
    }

    static void showSettings() {
        AppSettingsData cfg = AppSettings::get();
        if (_taDevName) {
            lv_textarea_set_text(_taDevName, cfg.deviceName);
        }
        refreshSettingsLabels();
        updateT9Indicator();
        setSettingsToast(LV_SYMBOL_OK " Toggle | Back Home", COL_MUTED);
        if (_settingsList) {
            lv_obj_scroll_to_y(_settingsList, 0, LV_ANIM_OFF);
        }
        lv_scr_load(_scrSettings);
        if (DisplayAndKeypad::keypadIndev) {
            lv_indev_set_group(DisplayAndKeypad::keypadIndev, _grpSettings);
        }
        if (_taDevName) {
            lv_group_focus_obj(_taDevName);
        }
    }
};
