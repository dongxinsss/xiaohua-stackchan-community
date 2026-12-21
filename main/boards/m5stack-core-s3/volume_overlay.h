#pragma once
#include "lvgl.h"

namespace stackchan {
// Owned by the display. Both Show and the timer run under the LVGL lock.
class VolumeOverlay {
public:
    void Show(int value, bool released) {
        if (!box_) Create();
        lv_timer_pause(timer_);
        lv_obj_remove_flag(box_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(box_);
        lv_label_set_text(icon_, !value ? LV_SYMBOL_MUTE :
                          value < 50 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX);
        lv_label_set_text_fmt(number_, "%d%%", value);
        lv_bar_set_value(bar_, value, LV_ANIM_OFF);
        lv_obj_set_style_text_color(icon_, lv_color_hex(value ? 0x64ebce : 0xff997c), 0);
        if (released) {
            lv_timer_reset(timer_);
            lv_timer_resume(timer_);
        }
    }

private:
    lv_obj_t *box_ = nullptr, *pill_ = nullptr, *bar_ = nullptr, *number_ = nullptr, *icon_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    lv_obj_t* Label(lv_align_t align, int x) {
        auto* label = lv_label_create(pill_);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(0xf6faff), 0);
        lv_obj_align(label, align, x, 0);
        return label;
    }
    void Create() {
        box_ = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(box_);
        lv_obj_remove_flag(box_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(box_, LV_OBJ_FLAG_SCROLLABLE);
        // Cover just the header. The first quota card begins at y=44.
        lv_obj_set_size(box_, 320, 44);
        lv_obj_align(box_, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_bg_color(box_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(box_, LV_OPA_COVER, 0);
        pill_ = lv_obj_create(box_);
        lv_obj_remove_style_all(pill_);
        lv_obj_remove_flag(pill_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(pill_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(pill_, 212, 36);
        lv_obj_center(pill_);
        lv_obj_set_style_radius(pill_, 18, 0);
        lv_obj_set_style_bg_color(pill_, lv_color_hex(0x102234), 0);
        lv_obj_set_style_bg_opa(pill_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(pill_, 1, 0);
        lv_obj_set_style_border_color(pill_, lv_color_hex(0x375369), 0);
        icon_ = Label(LV_ALIGN_LEFT_MID, 15);
        number_ = Label(LV_ALIGN_RIGHT_MID, -14);
        bar_ = lv_bar_create(pill_);
        lv_obj_remove_style_all(bar_);
        lv_obj_remove_flag(bar_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(bar_, 110, 9);
        lv_obj_align(bar_, LV_ALIGN_LEFT_MID, 42, 0);
        lv_bar_set_range(bar_, 0, 100);
        lv_obj_set_style_radius(bar_, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_radius(bar_, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar_, lv_color_hex(0x334b61), 0);
        lv_obj_set_style_bg_color(bar_, lv_color_hex(0x64ebce), LV_PART_INDICATOR);
        timer_ = lv_timer_create([](lv_timer_t* t) {
            lv_obj_add_flag(static_cast<lv_obj_t*>(lv_timer_get_user_data(t)), LV_OBJ_FLAG_HIDDEN);
            lv_timer_pause(t);
        }, 1200, box_);
    }
};
}  // namespace stackchan
