#pragma once
#include "task_monitor.h"

namespace task_monitor {

inline uint16_t RingColor(bool sleeping, int manual, uint16_t emotion,
                          bool show_panel, uint16_t panel) {
    if (sleeping) return 0;
    if (manual >= 0) return static_cast<uint16_t>(manual); // 0 is explicit off.
    return show_panel ? panel : emotion;
}

inline bool HasPage(const Limits& limits, int page) {
    for (int i = 0; i < 6; ++i)
        if (Matches(page, i) && limits[i].present()) return true;
    return false;
}

// Only ESP_TIMER_TASK touches this state. All times in milliseconds.
class Dashboard {
public:
    bool enabled() const { return enabled_; }
    int page() const { return page_; }

    // Called once per poll. Only fresh task data can reset the sleep timer.
    bool Update(int64_t now, bool connected, bool fresh, const Rows& rows,
                const Limits& limits, char focus) {
        if (!connected) {
            ResetPages();
            active_ = error_ = pressing_ = false;
            return false;
        }
        bool active = false;
        for (const auto& row : rows) active |= row.count > 0 && row.stage != 'Q';
        const bool new_error = focus == 'E' && !error_;
        if ((active && !active_) || new_error) pressing_ = false;
        if (!enabled_ || Alert(focus) || (active && !active_) ||
            now >= until_ || (manual_ >= 0 && !HasPage(limits, manual_)))
            manual_ = -1;
        active_ = active;
        error_ = focus == 'E';
        if (enabled_ && focus == 'I' && manual_ < 0) {
            if (rotation_ < 0) rotation_ = now;
            if (!pressing_ || (page_ >= 0 && !HasPage(limits, page_)))
                page_ = AutoPage(limits, (now - rotation_) / 8000);
        } else {
            rotation_ = -1;
            page_ = manual_;
        }
        return enabled_ && fresh && (active || new_error);
    }

    void Begin(bool eligible) { pressing_ = eligible; }
    void Cancel() { pressing_ = false; }
    bool pressing() const { return pressing_; }

    void Release(int64_t now, int64_t held, int peak, char focus, const Limits& limits) {
        const bool eligible = pressing_;
        pressing_ = false;
        if (!eligible || now - held < cooldown_) return;
        if (held >= 1800 && held <= 3500 && peak < 3) {
            enabled_ = !enabled_;
            ResetPages();
        } else if (held >= 650 && held <= 1250 && peak <= 5 && enabled_ && !Alert(focus)) {
            int next = page_ + 1;
            while (next < 5 && !HasPage(limits, next)) ++next;
            manual_ = next < 5 ? next : -1;
            rotation_ = -1;
            until_ = now + 15000;
        } else {
            return;
        }
        cooldown_ = now + 350;
    }

private:
    void ResetPages() { rotation_ = page_ = manual_ = -1; }
    bool enabled_ = true, active_ = false, error_ = false, pressing_ = false;
    int page_ = -1, manual_ = -1;
    int64_t rotation_ = -1, until_ = 0, cooldown_ = 0;
};
} // namespace task_monitor
