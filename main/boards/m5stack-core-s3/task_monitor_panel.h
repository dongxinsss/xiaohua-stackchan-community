#pragma once

#include "lvgl.h"
#include "task_monitor.h"
#include <cstdio>
#include "task_monitor_icons.h"

namespace task_monitor {

inline const char* StageName(char stage) {
    switch (stage) {
        case 'T': return "思考";
        case 'R': return "读取";
        case 'W': return "编辑";
        case 'X': return "执行";
        case 'U': return "工具";
        case 'A': return "待授权";
        case 'D': return "已结束";
        case 'E': return "出错";
        case 'C': return "已中断";
        case 'F': return "工具错";
        case 'Q': return "未知";
        default: return "空闲";
    }
}

inline uint32_t Color(char stage) {
    switch (stage) {
        case 'g': return 0x57e5b5;
        case 'b': return 0x73baff;
        case 'y': return 0xffd568;
        case 'o': return 0xff914d;
        case 'r': return 0xff616e;
        case 'n': return 0x94a8c1;
        case 'A': return 0xffbb44;
        case 'E': case 'F': return 0xff646d;
        case 'I': case 'C': case 'Q': return 0x91a0b5;
        case 'D': return 0x64decd;
        default: return 0x70baff;
    }
}

// Screen-owned widgets, used only with the display lock held.
class Panel {
public:
    bool visible() const { return visible_ || active_page_ >= 0; }

    void Hide() {
        if (visible_) lv_obj_add_flag(panel_, LV_OBJ_FLAG_HIDDEN);
        visible_ = false;
        if (active_page_ >= 0) lv_obj_add_flag(meter_, LV_OBJ_FLAG_HIDDEN);
        active_page_ = -1;
    }

    void Show(const Rows& rows) {
        if (active_page_ >= 0) Hide();
        if (!panel_) Create();
        if (!visible_) lv_obj_remove_flag(panel_, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < 3; ++i) {
            auto& r = rows[i];
            auto& old = previous_[i];
            if (!visible_ || old.stage != r.stage || old.count != r.count) {
                lv_obj_set_style_text_color(states_[i], lv_color_hex(Color(r.stage)), 0);
                if (r.count > 1) {
                    lv_label_set_text_fmt(states_[i], "%s x%u", StageName(r.stage), r.count);
                } else {
                    lv_label_set_text(states_[i], StageName(r.stage));
                }
            }
            if (!visible_ || r.seconds != old.seconds || r.stage != old.stage) {
                char text[12] = "--:--";
                unsigned seconds = r.seconds;
                if (seconds >= 3600) {
                    std::snprintf(text, sizeof(text), "%uh%02u", seconds / 3600, seconds / 60 % 60);
                } else if (r.stage != 'I') {
                    std::snprintf(text, sizeof(text), "%02u:%02u", seconds / 60, seconds % 60);
                }
                lv_label_set_text(times_[i], text);
            }
        }
        previous_ = rows;
        visible_ = true;
    }

    char ShowQuota(const Limits& limits, int page) {
        if (!meter_) CreateMeter();
        const bool changed = active_page_ != page;
        if (changed) {
            Hide();
            lv_obj_remove_flag(meter_, LV_OBJ_FLAG_HIDDEN);
            active_page_ = page;
            const bool detail = page >= 2;
            lv_label_set_text(title_, detail ? names_[page-2] : (page ? "每周剩余" : "5 小时剩余"));
            lv_obj_set_x(title_, detail ? 54 : 14);
            lv_label_set_text(hint_, detail ? "剩余额度" : "距重置");
            if (detail) {
                SetLogo(header_logo_, page-2, 36);
                lv_obj_remove_flag(header_logo_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(cards_[2], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(header_logo_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(cards_[2], LV_OBJ_FLAG_HIDDEN);
            }
            for (int i = 0; i < 5; ++i) {
                lv_obj_set_x(dots_[i], detail ? 164+i*10 : 134+i*12);
                lv_obj_set_style_bg_color(dots_[i], lv_color_hex(page == i ? 0x68ebd6 : 0x36465a), 0);
            }
        }
        int minimum = 101;
        for (int i = 0; i < (page < 2 ? 3 : 2); ++i) {
            const int slot = page < 2 ? 2*i + page : 2*(page-2)+i;
            const auto& q = limits[slot];
            if (q.percent >= 0 && q.percent < minimum) minimum = q.percent;
            if (changed || last_[i].percent != q.percent || last_[i].seconds != q.seconds) {
                UpdateCard(i, q, page >= 2, changed);
                last_[i] = q;
            }
        }
        return Tint(minimum);
    }

private:
    static char Tint(int value) {
        if (value < 0 || value > 100) return 'n';
        return value == 0 ? 'r' : value <= 10 ? 'o' : value <= 30 ? 'y' : value <= 50 ? 'b' : 'g';
    }

    static lv_obj_t* Box(lv_obj_t* parent, int x, int y, int w, int h, int radius, uint32_t rgb) {
        auto* box = lv_obj_create(parent);
        lv_obj_remove_style_all(box);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(box, x, y);
        lv_obj_set_size(box, w, h);
        lv_obj_set_style_radius(box, radius, 0);
        lv_obj_set_style_bg_color(box, lv_color_hex(rgb), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        return box;
    }

    static lv_obj_t* Text(lv_obj_t* parent, int x, int y, uint32_t color, bool small = false) {
        auto* l = lv_label_create(parent);
        lv_obj_set_pos(l, x, y);
        lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
        if (small) lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_label_set_text(l, "");
        return l;
    }

    static void SetLogo(lv_obj_t* img, int index, int side) {
        static lv_image_dsc_t images[2][3] = {};
        auto& d = images[side == 36][index];
        if (!d.data) {
            d.header.magic = LV_IMAGE_HEADER_MAGIC;
            d.header.cf = LV_COLOR_FORMAT_RGB565A8;
            d.header.w = d.header.h = side;
            d.header.stride = side * 2;
            d.data_size = side * side * 3;
            d.data = side == 36 ? icons36[index] : icons24[index];
        }
        lv_image_set_src(img, &d);
    }

    void CreateMeter() {
        meter_ = Box(lv_screen_active(), 0, 0, 320, 240, 0, 0x080f1d);
        header_logo_ = lv_image_create(meter_);
        lv_obj_set_pos(header_logo_, 10, 4);
        title_ = Text(meter_, 14, 9, 0xf2f7ff);
        hint_ = Text(meter_, 0, 0, 0x9bb4ce);
        lv_obj_align(hint_, LV_ALIGN_TOP_RIGHT, -18, 9);
        for (int i = 0; i < 5; ++i) dots_[i] = Box(meter_, 134+i*12, 19, 8, 5, 3, 0);
        for (int i = 0; i < 3; ++i) {
            auto* c = cards_[i] = Box(meter_, 8, 44+i*64, 304, 59, 12, 0x142235);
            auto* logo = lv_image_create(c);
            SetLogo(logo, i, 36);
            lv_obj_set_pos(logo, 7, 11);
            logos_[i] = logo;
            labels_[i] = Text(c, 50, 5, 0xf4f7ff);
            values_[i] = Text(c, 0, 0, 0xffffff);
            lv_obj_align(values_[i], LV_ALIGN_TOP_RIGHT, -12, 5);
            clocks_[i] = Text(c, 0, 0, 0xbdd0e6, true);
            bars_[i] = Box(c, 50, 39, 146, 7, 4, 0x33445b);
            fills_[i] = Box(bars_[i], 0, 0, 0, 7, 4, 0);
        }
    }

    void UpdateCard(int i, const Limit& q, bool detail, bool layout) {
        if (layout) {
            lv_obj_set_y(cards_[i], 44 + i*(detail ? 96 : 64));
            lv_obj_set_height(cards_[i], detail ? 88 : 59);
            if (detail) lv_obj_add_flag(logos_[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(logos_[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(labels_[i], detail ? 14 : 50, detail ? 10 : 5);
            lv_label_set_text(labels_[i], detail ? (i ? "每周" : "5 小时") : names_[i]);
            lv_obj_set_pos(bars_[i], detail ? 14 : 50, detail ? 44 : 39);
            lv_obj_set_width(bars_[i], detail ? 276 : 136);
            lv_obj_align(values_[i], LV_ALIGN_TOP_RIGHT, -12, detail ? 10 : 5);
            lv_obj_align(clocks_[i], LV_ALIGN_TOP_RIGHT, -12, detail ? 60 : 34);
            if (!reset_[i] && detail) {
                reset_[i] = Text(cards_[i], 14, 55, 0x9bb4ce);
                lv_label_set_text(reset_[i], "距重置");
            }
            if (reset_[i]) lv_obj_set_flag(reset_[i], LV_OBJ_FLAG_HIDDEN, !detail);
        }
        if (layout || last_[i].percent != q.percent) {
            const auto tint = lv_color_hex(Color(Tint(q.percent)));
            lv_obj_set_style_text_color(values_[i], tint, 0);
            lv_obj_set_style_bg_color(fills_[i], tint, 0);
            lv_obj_set_width(fills_[i], q.percent > 0 ? ((detail ? 276 : 136)*q.percent+99)/100 : 0);
            if (q.percent < 0) lv_label_set_text(values_[i], "--");
            else lv_label_set_text_fmt(values_[i], "%d%%", q.percent);
        }
        char text[24] = "--:--:--";
        const int s = q.seconds;
        if (s >= 86400)
            std::snprintf(text, sizeof(text), "%dd %02d:%02d:%02d", s/86400, s/3600%24, s/60%60, s%60);
        else if (s >= 0)
            std::snprintf(text, sizeof(text), "%02d:%02d:%02d", s/3600, s/60%60, s%60);
        if (std::strcmp(lv_label_get_text(clocks_[i]), text)) lv_label_set_text(clocks_[i], text);
    }

    inline static constexpr const char* names_[3] = {"Claude", "Codex", "Antigravity"};
    int active_page_ = -1;
    lv_obj_t *meter_ = nullptr, *title_ = nullptr, *header_logo_ = nullptr, *hint_ = nullptr;
    lv_obj_t *dots_[5] = {}, *cards_[3] = {}, *logos_[3] = {}, *labels_[3] = {}, *values_[3] = {};
    lv_obj_t *clocks_[3] = {}, *bars_[3] = {}, *fills_[3] = {}, *reset_[3] = {};
    Limit last_[3];

    void Create() {
        panel_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(panel_);
        lv_obj_set_size(panel_, 320, 90);
        lv_obj_align(panel_, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_remove_flag(panel_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(panel_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(panel_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(panel_, lv_color_hex(0x09121e), 0);

        for (int i = 0; i < 3; ++i) {
            auto label = [&](int x, uint32_t color) {
                auto* l = lv_label_create(panel_);
                lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
                lv_obj_align(l, LV_ALIGN_LEFT_MID, x, (i - 1) * 30);
                return l;
            };
            auto* img = lv_image_create(panel_);
            SetLogo(img, i, 24);
            lv_obj_align(img, LV_ALIGN_LEFT_MID, 5, (i-1)*30);
            lv_label_set_text(label(34, 0xe5edf7), names_[i]);
            states_[i] = label(147, 0);
            times_[i] = label(252, 0xb1c1d4);
        }
    }

    lv_obj_t* panel_ = nullptr;
    lv_obj_t* states_[3] = {};
    lv_obj_t* times_[3] = {};
    Rows previous_;
    bool visible_ = false;
};
}  // namespace task_monitor
