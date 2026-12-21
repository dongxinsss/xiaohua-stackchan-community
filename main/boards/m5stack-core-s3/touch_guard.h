#pragma once
// Decides what one touch poll may do after an I2C read of the touch chip. A failed read
// never produces a sample (the old buffer is not reused); a short run of failures cancels
// the gesture in progress so a lost release cannot turn into a click, long press or
// volume change; a long run asks for a bounded recovery attempt.
// Pure logic, tested on the host by tools/stackchan/test_touch.cc.
#include <cstdint>

namespace touch_guard {

enum class Action { Sample, Skip, Cancel };

class Guard {
public:
    // Other devices on the shared I2C bus hold it for ~100 ms every few seconds (seen on
    // the robot with 2.2.13), so short runs of failed reads are normal and only skipped.
    static constexpr int kCancelAfter = 15;          // Consecutive failed polls: ~0.3-0.6 s.
    static constexpr int kRecoverAfter = 40;         // ~1 s of failures.
    static constexpr int64_t kRecoverEveryMs = 30000;

    Action OnRead(bool ok) {
        if (ok) {
            failures_ = 0;
            return Action::Sample;
        }
        if (failures_ < 1000000) ++failures_;
        return failures_ == kCancelAfter ? Action::Cancel : Action::Skip;
    }

    // True at most once per kRecoverEveryMs while reads keep failing.
    bool ShouldRecover(int64_t now_ms) {
        if (failures_ < kRecoverAfter) return false;
        if (recovered_ms_ >= 0 && now_ms - recovered_ms_ < kRecoverEveryMs) return false;
        recovered_ms_ = now_ms;
        return true;
    }

    int failures() const { return failures_; }

private:
    int failures_ = 0;
    int64_t recovered_ms_ = -1;
};

}  // namespace touch_guard
