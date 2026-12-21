#pragma once
// Turns successive task frames into reminders (approval wait, long task error or end,
// low quota) and keeps them in a small priority queue until they are actually shown.
// Pure logic, no ESP-IDF: tested on the host by tools/stackchan/test_events.cc.
#include "task_monitor.h"

namespace task_monitor {

// Lower value = higher priority.
enum class Kind : uint8_t { Approval = 0, Error = 1, Finished = 2, LowQuota = 3, Care = 4 };

struct Reminder {
    Kind kind = Kind::Finished;
    int8_t index = -1;     // App index (0-2), limit slot (app*2 + window) for LowQuota,
                           // 0 = sit / 1 = water for Care.
    int8_t percent = -1;   // LowQuota: remaining percent when it dropped.
    int64_t at_ms = 0;     // When it was raised.
};

class EventDetector {
public:
    static constexpr unsigned kLongTaskSeconds = 120;
    static constexpr int64_t kApprovalRepeatMs = 3 * 60 * 1000;
    static constexpr int kApprovalMaxRepeats = 2;
    static constexpr int kLowPercent = 10;    // Default; the web page can change it.
    // Alert at or below `low` percent remaining; re-armed above low + 10.
    void SetLowPercent(int low) {
        low_percent_ = low;
        rearm_percent_ = low + 10 > 100 ? 100 : low + 10;
    }
    static constexpr int64_t kStaleMs = 10 * 60 * 1000;  // Task-end reminders expire after this.
    static constexpr int kCapacity = 8;
    static constexpr int64_t kCareStaleMs = 15 * 60 * 1000;  // A late sit/water nudge is moot.

    // Care reminders come from the Mac, not from frames.
    void RaiseCare(int which, int64_t now_ms) {
        Reminder r;
        r.kind = Kind::Care;
        r.index = static_cast<int8_t>(which ? 1 : 0);
        r.at_ms = now_ms;
        Push(r);
    }

    // Call for every valid frame, in order. Raises reminders into the queue.
    void Update(const Rows& rows, const Limits& limits, int64_t now_ms) {
        for (int i = 0; i < 3; ++i) {
            const Row& prev = prev_[i];
            const Row& cur = rows[i];
            const auto app = static_cast<int8_t>(i);
            // Approval: entering 'A', then a few gentle repeats while still waiting.
            if (cur.stage == 'A') {
                if (prev.stage != 'A' || !have_prev_) {
                    approval_since_[i] = now_ms;
                    approval_repeats_[i] = 0;
                    Push({Kind::Approval, app, -1, now_ms});
                } else if (approval_repeats_[i] < kApprovalMaxRepeats &&
                           now_ms - approval_since_[i] >= kApprovalRepeatMs * (approval_repeats_[i] + 1)) {
                    ++approval_repeats_[i];
                    Push({Kind::Approval, app, -1, now_ms});
                }
            }
            if (Tracking(cur.stage)) {
                // A clearly shorter elapsed time means the Mac moved on to a new task (new
                // prompt or another session): do not carry the previous run time over.
                if (have_prev_ && Tracking(prev.stage) && cur.seconds + 2 < prev.seconds)
                    run_seconds_[i] = cur.seconds;
                else if (cur.seconds > run_seconds_[i])
                    run_seconds_[i] = cur.seconds;
            }
            // Task end: running -> Done/Error, after at least kLongTaskSeconds. The terminal
            // frame carries the duration of the session that ended; the tracked time is only
            // a fallback for frames without one.
            if (have_prev_ && Tracking(prev.stage) && (cur.stage == 'D' || cur.stage == 'E')) {
                const unsigned ran = cur.seconds ? cur.seconds : run_seconds_[i];
                if (ran >= kLongTaskSeconds)
                    Push({cur.stage == 'D' ? Kind::Finished : Kind::Error, app, -1, now_ms});
            }
            if (!Tracking(cur.stage)) run_seconds_[i] = 0;
        }
        // Low quota: once per drop, re-armed when the window recovers above rearm_percent_.
        for (int s = 0; s < 6; ++s) {
            const int p = limits[s].percent;
            if (p < 0) continue;
            if (p > rearm_percent_) armed_[s] = true;
            else if (p <= low_percent_ && armed_[s]) {
                armed_[s] = false;
                Push({Kind::LowQuota, static_cast<int8_t>(s), static_cast<int8_t>(p), now_ms});
            }
        }
        prev_ = rows;
        limits_ = limits;
        have_prev_ = true;
    }

    // Highest-priority reminder that is still worth showing, removed from the queue.
    // Call only when it can be shown right away; hand it back with Requeue otherwise.
    bool Next(int64_t now_ms, Reminder* out) {
        while (count_ > 0) {
            int best = 0;
            for (int i = 1; i < count_; ++i)
                if (Before(queue_[i], queue_[best])) best = i;
            const Reminder r = queue_[best];
            Remove(best);
            if (Valid(r, now_ms)) { *out = r; return true; }
        }
        return false;
    }

    void Requeue(const Reminder& r) { Push(r); }
    int pending() const { return count_; }

    // Link lost: forget sessions and their reminders; keep quota arming, low-quota and
    // care reminders so a reconnect neither re-alerts nor loses a pending warning.
    void Reset() {
        prev_ = Rows{};
        have_prev_ = false;
        for (auto& r : run_seconds_) r = 0;
        int kept = 0;
        for (int i = 0; i < count_; ++i)
            if (queue_[i].kind == Kind::LowQuota || queue_[i].kind == Kind::Care) queue_[kept++] = queue_[i];
        count_ = kept;
    }

private:
    // Stages during which a task is still running (Q = running, not confirmed by the Mac).
    static bool Tracking(char stage) { return stage && std::strchr("TRWXUAFQ", stage); }

    static bool Before(const Reminder& a, const Reminder& b) {
        return a.kind != b.kind ? a.kind < b.kind : a.at_ms < b.at_ms;
    }

    bool Valid(const Reminder& r, int64_t now_ms) const {
        switch (r.kind) {
            case Kind::Approval:  // Only while that app is still waiting.
                return have_prev_ && prev_[r.index].stage == 'A';
            case Kind::LowQuota: {  // Only while the window is still low.
                const int p = limits_[r.index].percent;
                return p >= 0 && p <= rearm_percent_;
            }
            case Kind::Care:
                return now_ms - r.at_ms <= kCareStaleMs;
            default:
                return now_ms - r.at_ms <= kStaleMs;
        }
    }

    // The same kind for the same app/slot is merged. A full queue drops its least
    // important entry, or the new one if that is the least important.
    void Push(const Reminder& r) {
        for (int i = 0; i < count_; ++i) {
            if (queue_[i].kind == r.kind && queue_[i].index == r.index) {
                queue_[i] = r;
                return;
            }
        }
        if (count_ == kCapacity) {
            int worst = 0;
            for (int i = 1; i < count_; ++i)
                if (Before(queue_[worst], queue_[i])) worst = i;
            if (!Before(r, queue_[worst])) return;
            Remove(worst);
        }
        queue_[count_++] = r;
    }

    void Remove(int i) {
        for (int j = i + 1; j < count_; ++j) queue_[j - 1] = queue_[j];
        --count_;
    }

    Rows prev_;
    Limits limits_;
    bool have_prev_ = false;
    int low_percent_ = kLowPercent, rearm_percent_ = kLowPercent + 10;
    unsigned run_seconds_[3] = {};
    int64_t approval_since_[3] = {};
    int approval_repeats_[3] = {};
    bool armed_[6] = {true, true, true, true, true, true};
    Reminder queue_[kCapacity];
    int count_ = 0;
};

}  // namespace task_monitor
