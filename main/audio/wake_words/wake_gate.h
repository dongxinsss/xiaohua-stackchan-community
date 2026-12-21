#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

// Wake confidence gate. MultiNet still detects from the base threshold (0.30), so near
// misses get logged, but a wake is accepted only at the "near" threshold when someone was
// seen in front of the camera (or talked to the robot) within the window, and at the "far"
// threshold otherwise. The three limits can be changed at runtime (web admin page).
namespace wake_gate {

constexpr float kPresent = 0.35f;              // Defaults.
constexpr float kAbsent = 0.45f;
constexpr uint32_t kWindowMs = 3 * 60 * 1000;

inline float Required(bool camera, bool seen, uint32_t now_ms, uint32_t last_ms,
                      float near = kPresent, float far = kAbsent, uint32_t window_ms = kWindowMs) {
    if (!camera) return near;  // Without a camera nobody can be seen.
    return seen && (uint32_t)(now_ms - last_ms) <= window_ms ? near : far;
}

// The last few wake candidates, accepted or not, newest first (for the admin page).
struct Entry {
    uint32_t at_ms = 0;
    uint16_t prob_milli = 0;
    uint8_t need_pct = 0;
    bool accepted = false;
    bool near = false;  // The "someone present" threshold applied.
    bool off = false;   // Voice wake was switched off on the web page.
};

class Log {
public:
    static constexpr int kSize = 16;
    void Add(const Entry& e) {
        std::lock_guard<std::mutex> lock(mutex_);
        ring_[next_] = e;
        next_ = (next_ + 1) % kSize;
        if (count_ < kSize) ++count_;
    }
    int Snapshot(Entry* out, int max) const {
        std::lock_guard<std::mutex> lock(mutex_);
        int n = count_ < max ? count_ : max;
        for (int i = 0; i < n; ++i) out[i] = ring_[(next_ - 1 - i + kSize) % kSize];
        return n;
    }

private:
    mutable std::mutex mutex_;
    Entry ring_[kSize];
    int next_ = 0, count_ = 0;
};

// Written by the camera task, the wake task and the web server; read by the wake task.
class Presence {
public:
    void SetCamera(bool ok) { camera_ = ok; }
    void Mark(uint32_t now_ms) {
        last_ms_ = now_ms;
        seen_ = true;
    }
    // Percent thresholds and window in minutes, already validated by the caller.
    void SetLimits(int near_pct, int far_pct, int window_min) {
        near_pct_ = near_pct;
        far_pct_ = far_pct;
        window_ms_ = (uint32_t)window_min * 60 * 1000;
    }
    void SetEnabled(bool on) { enabled_ = on; }
    bool enabled() const { return enabled_; }
    float Near() const { return near_pct_ / 100.0f; }
    float Required(uint32_t now_ms) const {
        return wake_gate::Required(camera_, seen_, now_ms, last_ms_, near_pct_ / 100.0f,
                                   far_pct_ / 100.0f, window_ms_);
    }
    // Called for every candidate; returns whether the wake is accepted.
    bool Judge(float prob, uint32_t now_ms) {
        const float need = Required(now_ms);
        const bool ok = enabled_ && prob >= need;
        Entry e;
        e.at_ms = now_ms;
        e.prob_milli = (uint16_t)(prob < 0 ? 0 : prob > 1 ? 1000 : prob * 1000 + 0.5f);
        e.need_pct = (uint8_t)(need * 100 + 0.5f);
        e.accepted = ok;
        e.near = need <= Near();
        e.off = !enabled_;
        log_.Add(e);
        if (ok) Mark(now_ms);  // Follow-up wakes count as someone present.
        return ok;
    }
    const Log& log() const { return log_; }

private:
    std::atomic<bool> enabled_{true};
    std::atomic<bool> camera_{false};
    std::atomic<bool> seen_{false};
    std::atomic<uint32_t> last_ms_{0};
    std::atomic<int> near_pct_{35};
    std::atomic<int> far_pct_{45};
    std::atomic<uint32_t> window_ms_{kWindowMs};
    Log log_;
};

inline Presence& Shared() {
    static Presence presence;
    return presence;
}

}  // namespace wake_gate
