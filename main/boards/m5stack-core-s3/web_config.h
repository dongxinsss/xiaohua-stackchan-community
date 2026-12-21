#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

// Settings the web admin page can change without reflashing. Pure logic (no ESP-IDF), so
// it is tested on the host by tools/stackchan/test_web_config.cc. Values are integers and
// are stored in NVS namespace "xh_web" under the same keys (at most 15 characters).
namespace web_config {

enum Id : int {
    WakeNear, WakeFar, WakeWindow, WakeOn,
    ScanOn, ScanSeconds,
    QuietFrom, QuietTo,
    QuotaLow,
    RemindApproval, RemindDone, RemindQuota, RemindCare,
    PresenceWake,
    WifiSave, SaveFrom, SaveTo,
    kCount
};

struct Field {
    const char* key;
    int min, max, def;
};

inline constexpr Field kFields[kCount] = {
    {"wake_near", 20, 80, 35},   // Wake confidence (percent) with someone in front.
    {"wake_far", 20, 90, 45},    // ... with nobody seen within the window.
    {"wake_win", 1, 30, 3},      // Window, minutes.
    {"wake_on", 0, 1, 1},        // Voice wake ("你好小花"); touch still starts a chat.
    {"scan_on", 0, 1, 1},        // Idle head scan.
    {"scan_sec", 5, 300, 15},    // Shortest pause between scans, seconds (plus as much jitter).
    {"quiet_from", 0, 23, 23},   // Quiet hours (no sounds); equal hours = never quiet.
    {"quiet_to", 0, 23, 8},
    {"quota_low", 1, 50, 10},    // Low-quota alert at or below this remaining percent.
    {"rem_approve", 0, 1, 1},
    {"rem_done", 0, 1, 1},       // Task finished / failed.
    {"rem_quota", 0, 1, 1},
    {"rem_care", 0, 1, 1},       // Sitting / water.
    {"presence", 0, 1, 1},       // Wake the screen when someone moves in front.
    {"wifi_ps", 0, 1, 1},        // Wi-Fi power save while idle (off: full speed when idle too).
    {"save_from", 0, 23, 0},     // Power-save hours: Wi-Fi saving, no head scan, no presence
    {"save_to", 0, 23, 0},       // wake. Equal hours = no power-save hours.
};

inline int Find(const char* key) {
    for (int i = 0; i < kCount; ++i)
        if (strcmp(kFields[i].key, key) == 0) return i;
    return -1;
}

// Checks a complete proposal. Returns nullptr when valid, else a short reason.
inline const char* Validate(const int v[kCount]) {
    for (int i = 0; i < kCount; ++i)
        if (v[i] < kFields[i].min || v[i] > kFields[i].max) return kFields[i].key;
    if (v[WakeFar] < v[WakeNear]) return "wake_far must be >= wake_near";
    return nullptr;
}

// Quiet from `from` (inclusive) to `to` (exclusive), across midnight when from > to.
inline bool InQuiet(int hour, int from, int to) {
    if (from == to) return false;
    return from < to ? hour >= from && hour < to : hour >= from || hour < to;
}

// Wi-Fi power save while idle: the switch, or inside the power-save hours.
inline bool WifiSaving(bool switch_on, bool in_save_hours) { return switch_on || in_save_hours; }

class Values {
public:
    Values() { Reset(); }
    int Get(int id) const { return v_[id].load(std::memory_order_relaxed); }
    void Copy(int out[kCount]) const {
        for (int i = 0; i < kCount; ++i) out[i] = Get(i);
    }
    // All or nothing.
    const char* Apply(const int v[kCount]) {
        if (const char* why = Validate(v)) return why;
        for (int i = 0; i < kCount; ++i) v_[i] = v[i];
        return nullptr;
    }
    void Reset() {
        for (int i = 0; i < kCount; ++i) v_[i] = kFields[i].def;
    }

private:
    std::atomic<int> v_[kCount];
};

inline Values& Shared() {
    static Values values;
    return values;
}

// Wrong PINs: after kMaxFails in a row, everything is refused for kLockMs.
class PinGuard {
public:
    static constexpr int kMaxFails = 5;
    static constexpr int64_t kLockMs = 60 * 1000;
    enum class Result { Ok, Wrong, Locked };

    Result Check(const char* given, const char* pin, int64_t now_ms) {
        if (locked_until_ > now_ms) return Result::Locked;
        if (Same(given, pin)) {
            fails_ = 0;
            return Result::Ok;
        }
        if (++fails_ >= kMaxFails) {
            fails_ = 0;
            locked_until_ = now_ms + kLockMs;
        }
        return Result::Wrong;
    }
    int64_t LockedFor(int64_t now_ms) const { return locked_until_ > now_ms ? locked_until_ - now_ms : 0; }

private:
    // Compares every byte of the expected PIN, whatever the input.
    static bool Same(const char* given, const char* pin) {
        if (!given || !pin || !*pin) return false;
        const size_t n = strlen(pin), g = strlen(given);
        unsigned diff = g != n;
        for (size_t i = 0; i < n; ++i) diff |= (unsigned char)((i < g ? given[i] : 0) ^ pin[i]);
        return diff == 0;
    }
    int fails_ = 0;
    int64_t locked_until_ = 0;
};

}  // namespace web_config
