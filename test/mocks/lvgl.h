#pragma once

#include <cstdint>
#include <string>

struct lv_obj_t {
    std::string text;
};

inline void lv_textarea_add_char(lv_obj_t* ta, uint32_t c) {
    if (ta) ta->text.push_back(static_cast<char>(c));
}

inline void lv_textarea_del_char(lv_obj_t* ta) {
    if (ta && !ta->text.empty()) ta->text.pop_back();
}
