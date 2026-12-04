#pragma once

#include <Arduino.h>
#include <lvgl.h>
#include <functional>

class SasDialog {
public:
    using ResultCb = std::function<void(bool accepted)>;

    static void show(uint64_t peerUid, uint32_t sasCode, ResultCb cb);
    static void close();

private:
    static lv_obj_t*   _overlay;
    static lv_group_t* _modalGroup;
    static lv_group_t* _prevGroup;
    static lv_indev_t* _indev;
    static ResultCb    _cb;

    static uint16_t    shortUid(uint64_t uid);
    static lv_obj_t*   makeBox(lv_obj_t* parent);
    static void        clearFocusHalo(lv_obj_t* obj);
    static lv_obj_t*   makeButton(lv_obj_t* parent, const char* text,
                                  lv_color_t bg, lv_color_t border, bool acceptVal);
    static void        onButtonClick(lv_event_t* e);
    static lv_indev_t* findKeypadIndev();
};
