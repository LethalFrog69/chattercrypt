#pragma once

#include <Arduino.h>
#include <lvgl.h>
#include <vector>
#include <string>
#include "AppEvents.h"

class ChatterAppUI {
public:
    struct PeerEntry {
        uint64_t    uid;
        std::string label;
        bool        paired;
        bool        hasLink     = false;
        int16_t     lastRssi10  = 0;
        int16_t     lastSnr10   = 0;
        uint16_t    unreadCount = 0;
        lv_obj_t*   subLbl      = nullptr;
    };

    static void init(uint64_t myUid);

    static lv_obj_t* activeComposer();

    static bool isPinComposer(lv_obj_t* ta);

    static void onPinResult(bool unlocked, uint32_t retryWaitSec = 0);

    static void onPinChangeResult(bool success, uint32_t retryWaitSec = 0);

    static void onVaultLocked();

    static void onDiscoveryState(bool active);

    static void onLinkQuality(uint64_t peerUid, int16_t rssi10, int16_t snr10);

    static void setLockHoldProgress(int pct);

    static void updateT9Indicator();

    static void updateBattery(int percent);

    static void addOrUpdatePeer(uint64_t uid, const char* nickname, bool paired);

    static void onIncomingMessage(uint64_t senderUid, const uint8_t* data, size_t len);

    static void onDeliveryStatus(uint32_t msgId, bool delivered);

    static void onPairResult(uint64_t peerUid, bool success);

    static void showSasPrompt(uint64_t peerUid, uint32_t sasCode);

    static uint64_t findPeerUid(uint16_t shortId = 0);

    static void printPeersToSerial();

private:
    // Modern Dark Vault Palette
    static const lv_color_t COL_BG;
    static const lv_color_t COL_SURFACE;
    static const lv_color_t COL_FOOTER;
    static const lv_color_t COL_CARD;
    static const lv_color_t COL_CARD_FOCUS;
    static const lv_color_t COL_BORDER;
    static const lv_color_t COL_CYAN;
    static const lv_color_t COL_EMERALD;
    static const lv_color_t COL_AMBER;
    static const lv_color_t COL_CORAL;
    static const lv_color_t COL_TEXT;
    static const lv_color_t COL_MUTED;

    struct PendingBubble {
        uint32_t  msgId;
        lv_obj_t* dot;
    };

    enum class PinFlow : uint8_t {
        UNLOCK,
        CHANGE_CURRENT,
        CHANGE_NEW,
        CHANGE_CONFIRM
    };

    static PinFlow     _pinFlow;
    static char        _pinCurBuf[16];
    static char        _pinNewBuf[16];
    static uint64_t    _myUid;
    static uint64_t    _activePeerUid;
    static lv_obj_t*   _scrPin;
    static lv_group_t* _grpPin;
    static lv_obj_t*   _taPin;
    static lv_obj_t*   _lblPinTitle;
    static lv_obj_t*   _lblPinStatus;
    static lv_obj_t*   _lblPinBtn;
    static lv_obj_t*   _lblPinHint;
    static lv_obj_t*   _pinDots[6];
    static lv_obj_t*   _lblPinOverflow;

    static lv_obj_t*   _scrHome;
    static lv_obj_t*   _scrPeers;
    static lv_obj_t*   _scrChat;
    static lv_obj_t*   _scrSettings;
    static lv_group_t* _grpHome;
    static lv_group_t* _grpPeers;
    static lv_group_t* _grpChat;
    static lv_group_t* _grpSettings;

    static lv_obj_t*   _rfPill;
    static lv_obj_t*   _lblRfPill;
    static lv_obj_t*   _batFill;
    static lv_obj_t*   _lblBattery;
    static lv_obj_t*   _lblStatus;
    static lv_obj_t*   _btnMenuMsgs;
    static lv_obj_t*   _btnMenuSettings;
    static lv_obj_t*   _lblMenuMsgsSub;
    static lv_obj_t*   _menuUnreadBadge;
    static lv_obj_t*   _lblMenuUnread;
    static lv_obj_t*   _lockOverlay;
    static lv_obj_t*   _lockOverlayFill;

    static lv_obj_t*   _settingsList;
    static lv_obj_t*   _taDevName;
    static lv_obj_t*   _lblSetT9Mode;
    static lv_obj_t*   _lblSetSleepVal;
    static lv_obj_t*   _lblSetPairVal;
    static lv_obj_t*   _lblSetSasVal;
    static lv_obj_t*   _lblSetLockVal;
    static lv_obj_t*   _lblSetBeepVal;
    static lv_obj_t*   _lblSetStatus;

    static lv_obj_t*   _peersRfPill;
    static lv_obj_t*   _lblPeersRfPill;
    static lv_obj_t*   _lblPeersStatus;
    static lv_obj_t*   _peersBtnBack;
    static lv_obj_t*   _peerList;

    static lv_obj_t*   _peerDot;
    static lv_obj_t*   _lblChatTitle;
    static lv_obj_t*   _chatBars[4];
    static lv_obj_t*   _lblT9Mode;
    static lv_obj_t*   _chatHistory;
    static lv_obj_t*   _taComposer;

    static bool        _discoveryActive;
    static bool        _hasGlobalLink;
    static int16_t     _lastGlobalRssi10;
    static int16_t     _lastGlobalSnr10;

    static std::vector<PeerEntry>     _peers;
    static std::vector<PendingBubble> _pendingBubbles;

    static void formatTenths(char* out, size_t n, int16_t val10, bool showPlus);

    static lv_color_t linkColor(int16_t rssi10);

    static int linkBars(int16_t rssi10);

    static void formatPeerSub(const PeerEntry& peer, char* out, size_t n);

    static void refreshRfPills();

    static void updateChatLinkMeter(bool hasLink, int16_t rssi10);

    static uint16_t shortUid(uint64_t uid);

    static lv_color_t peerAccentColor(uint64_t uid);

    static lv_obj_t* makeBox(lv_obj_t* parent);

    static void clearFocusHalo(lv_obj_t* obj);

    static void styleScreen(lv_obj_t* scr);

    static void styleThinScrollbar(lv_obj_t* obj);

    static void updatePinDots();

    static void clearPinField();

    static void clearPinFlowBuffers();

    static void applyPinFlowChrome();

    static void startChangePinFlow();

    static void cancelChangePinFlow();

    static void handlePinEscKey(lv_event_t* e);

    static void submitPin();

    static void buildLockHoldOverlay();

    static void buildPinScreen();

    static void showPinScreen();

    static lv_obj_t* makeMenuItem(lv_obj_t* parent, const char* symbol,
                                  const char* title, const char* subtitle,
                                  lv_color_t focusBg, lv_color_t accent,
                                  lv_color_t icoBgCol, lv_obj_t** outSubLbl);

    static uint32_t totalUnreadCount();

    static void updateMenuPeerCount();

    static void buildHomeScreen();

    static void handlePeersEscKey(lv_event_t* e);

    static void buildPeersScreen();

    static void rebuildPeerList();

    static void handleChatEscKey(lv_event_t* e);

    static void buildChatScreen();

    static void showHome();

    static void showPeers();

    static void openChat(uint64_t peerUid);

    static void sendCurrentMessage();

    static void appendChatBubble(const char* text, bool outgoing, uint32_t pendingMsgId);

    static void setStatusToast(const char* msg, lv_color_t col);

    static void setSettingsToast(const char* msg, lv_color_t col);

    static void refreshSettingsLabels();

    static void saveDeviceName(bool showToast);

    static void closeSettings();

    static void handleSettingsEscKey(lv_event_t* e);

    static lv_obj_t* makeSettingToggleRow(lv_obj_t* parent, const char* title,
                                          lv_obj_t** outValLbl);

    static void buildSettingsScreen();

    static void showSettings();
};
