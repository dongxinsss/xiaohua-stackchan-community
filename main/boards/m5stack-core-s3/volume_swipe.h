#pragma once

#include <algorithm>
#include <cstdlib>
#include <cstdint>

namespace stackchan {
class VolumeSwipe {
public:
    static constexpr int kEdgeWidth = 44;
    void Begin(int x, int y, int fingers, int width, int height) {
        candidate_ = fingers == 1 && x >= width - kEdgeWidth && x < width && y >= 0 && y < height;
        active_ = false;
        anchor_ = y;
        delta_ = 0;
        height_ = height;
        width_ = width;
    }

    // Only the first deliberate motion chooses the gesture. A long press
    // remains available for petting and the dashboard's stationary holds.
    bool Move(int x, int y, int fingers, int dx, int64_t held) {
        if (fingers != 1 || x < 0 || y < 0 || x >= width_ || y >= height_)
            candidate_ = false;
        if (!candidate_) return false;
        const int rise = anchor_ - y;
        if (!active_) {
            if (held >= 500 || std::abs(dx) >= 16) {
                candidate_ = false;
                return false;
            }
            if (std::abs(rise) < 18) return false;
            if (std::abs(rise) < 2 * std::abs(dx)) {
                candidate_ = false;
                return false;
            }
            active_ = true;
        }
        // Four pixels per volume point, relative to the starting volume.
        int next = rise / 4;
        if (next == delta_) return false;
        delta_ = next;
        return true;
    }
    bool active() const { return active_; }
    int delta() const { return delta_; }
    // Touch data became unreliable: drop the gesture (the caller restores the volume).
    void Cancel() { candidate_ = active_ = false; delta_ = 0; }
    static int Target(int base, int delta) { return std::clamp(base + delta, 0, 100); }

private:
    bool candidate_ = false, active_ = false;
    int anchor_ = 0, delta_ = 0, height_ = 0, width_ = 0;
};
}  // namespace stackchan
