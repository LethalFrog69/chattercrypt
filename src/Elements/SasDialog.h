#pragma once

#include <Arduino.h>
#include <lvgl.h>
#include <functional>

class SasDialog {
public:
    using ResultCb = std::function<void(bool accepted)>;

    static void show(uint64_t peerUid, uint32_t sasCode, ResultCb cb) {
        close();
        _cb = cb;

        _overlay = makeBox(lv_layer_top());
        lv_obj_set_size(_overlay, 160, 128);
        lv_obj_set_style_bg_color(_overlay, lv_color_hex(0x050810), 0);
        lv_obj_set_style_bg_opa(_overlay, LV_OPA_80, 0);

        lv_obj_t* card = makeBox(_overlay);
        lv_obj_set_size(card, 148, 114);
        lv_obj_center(card);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_all(card, 6, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x111827), 0);
        lv_obj_set_style_border_color(card, lv_color_hex(0x38BDF8), 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_radius(card, 8, 0);

        // Header row: status dot + VERIFY PAIR + peer shortUid
        lv_obj_t* hdrRow = makeBox(card);
        lv_obj_set_size(hdrRow, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(hdrRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(hdrRow, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_opa(hdrRow, LV_OPA_TRANSP, 0);
        lv_obj_set_style_pad_column(hdrRow, 5, 0);

        lv_obj_t* dot = makeBox(hdrRow);
        lv_obj_set_size(dot, 6, 6);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(0x34D399), 0);

        lv_obj_t* title = lv_label_create(hdrRow);
        lv_label_set_text_fmt(title, "VERIFY PAIR %04X",
                              static_cast<unsigned int>(shortUid(peerUid)));
        lv_obj_set_style_text_font(title, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8), 0);

        // Inset SAS code pill
        lv_obj_t* codePill = makeBox(card);
        lv_obj_set_size(codePill, 132, 34);
        lv_obj_set_style_bg_color(codePill, lv_color_hex(0x090D16), 0);
        lv_obj_set_style_border_color(codePill, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_width(codePill, 1, 0);
        lv_obj_set_style_radius(codePill, 6, 0);

        uint32_t hi = sasCode / 1000;
        uint32_t lo = sasCode % 1000;
        lv_obj_t* codeLbl = lv_label_create(codePill);
        lv_label_set_text_fmt(codeLbl, "%03lu %03lu",
                              static_cast<unsigned long>(hi),
                              static_cast<unsigned long>(lo));
        lv_obj_set_style_text_font(codeLbl, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(codeLbl, lv_color_hex(0x34D399), 0);
        lv_obj_set_style_text_letter_space(codeLbl, 2, 0);
        lv_obj_center(codeLbl);

        lv_obj_t* sub = lv_label_create(card);
        lv_label_set_text(sub, "Match code on both units");
        lv_obj_set_style_text_font(sub, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(0x94A3B8), 0);

        // Action buttons
        lv_obj_t* row = makeBox(card);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);

        lv_obj_t* btnReject = makeButton(row, "Reject",
                                         lv_color_hex(0x7F1D1D),
                                         lv_color_hex(0xF87171), false);
        lv_obj_t* btnMatch  = makeButton(row, "Match",
                                         lv_color_hex(0x14532D),
                                         lv_color_hex(0x34D399), true);

        _modalGroup = lv_group_create();
        lv_group_add_obj(_modalGroup, btnReject);
        lv_group_add_obj(_modalGroup, btnMatch);
        lv_group_focus_obj(btnReject);

        _indev = findKeypadIndev();
        if (_indev) {
            _prevGroup = _indev->group;
            lv_indev_set_group(_indev, _modalGroup);
        }
    }

    static void close() {
        if (_indev && _prevGroup) {
            lv_indev_set_group(_indev, _prevGroup);
            _prevGroup = nullptr;
        }
        if (_modalGroup) {
            lv_group_del(_modalGroup);
            _modalGroup = nullptr;
        }
        if (_overlay) {
            lv_obj_del(_overlay);
            _overlay = nullptr;
        }
    }

private:
    static inline lv_obj_t*   _overlay    = nullptr;
    static inline lv_group_t* _modalGroup = nullptr;
    static inline lv_group_t* _prevGroup  = nullptr;
    static inline lv_indev_t* _indev      = nullptr;
    static inline ResultCb    _cb         = nullptr;

    static uint16_t shortUid(uint64_t uid) {
        return static_cast<uint16_t>((uid >> 32) & 0xFFFF);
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

    static lv_obj_t* makeButton(lv_obj_t* parent, const char* text,
                                lv_color_t bg, lv_color_t border, bool acceptVal) {
        lv_obj_t* btn = lv_btn_create(parent);
        lv_obj_set_size(btn, 62, 24);
        clearFocusHalo(btn);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_radius(btn, 6, 0);
        lv_color_t focusBg = lv_color_hex(acceptVal ? 0x15803D : 0xB91C1C);
        lv_obj_set_style_bg_color(btn, bg, 0);
        lv_obj_set_style_bg_color(btn, focusBg, LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(btn, focusBg, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_color(btn, border, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, lv_color_white(), LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(btn, lv_color_white(), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(btn, 1, LV_STATE_FOCUS_KEY);

        lv_obj_add_event_cb(btn, onButtonClick, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(acceptVal ? 1 : 0));

        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, text);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xF1F5F9), 0);
        lv_obj_center(lbl);
        return btn;
    }

    static void onButtonClick(lv_event_t* e) {
        bool accepted = (reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)) == 1);
        ResultCb cb = _cb;
        close();
        if (cb) cb(accepted);
    }

    static lv_indev_t* findKeypadIndev() {
        lv_indev_t* d = lv_indev_get_next(nullptr);
        while (d) {
            if (lv_indev_get_type(d) == LV_INDEV_TYPE_KEYPAD) return d;
            d = lv_indev_get_next(d);
        }
        return nullptr;
    }
};
