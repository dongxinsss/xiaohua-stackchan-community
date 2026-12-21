#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace task_monitor {
struct Row {
    char stage = 'I';
    unsigned count = 0;
    unsigned seconds = 0;
};
using Rows = std::array<Row, 3>;

struct Limit {
    int percent = -1;
    int seconds = -1;
    bool present() const { return percent >= 0 || seconds >= 0; }
};
using Limits = std::array<Limit, 6>; // Each app: 5 hours then 7 days.

inline bool Matches(int page, int slot) {
    return page < 2 ? slot % 2 == page : slot / 2 == page - 2;
}

inline int AutoPage(const Limits& limits, int tick) {
    int pages[6], count = 0;
    for (int p = 0; p < 5; ++p) {
        for (int i = 0; i < 6; ++i) {
            if (Matches(p, i) && limits[i].present()) {
                pages[count++] = p;
                break;
            }
        }
    }
    pages[count++] = -1; // Periodically restore the original face.
    return pages[tick % count];
}

inline bool Alert(char focus) {
    return focus == 'A' || focus == 'E' || focus == 'F';
}

enum class View { Face, Tasks, Quota };

inline View SelectView(bool enabled, bool idle, bool overlay, char focus, int page) {
    if (!enabled || !idle || overlay) return View::Face;
    if (page >= 0 && page <= 4 && !Alert(focus)) return View::Quota;
    return focus == 'I' ? View::Face : View::Tasks;
}

// SC2 adds six 9-byte fields (remaining percent + seconds, '-' for unavailable).
// Wire format SC1: + three 8-byte rows + * + four CRC-16/CCITT-FALSE hex digits + LF.
// Fixed storage. Commit all three rows together only after validation.
class Receiver {
public:
    bool Feed(char ch, int64_t now_ms) {
        if (ch != '\n') {
            if (length_ < sizeof(line_)) line_[length_++] = ch;
            return false;
        }
        const auto size = length_;
        length_ = 0;
        const bool extended = size == 87 && !std::memcmp(line_, "SC2:", 4);
        if (!extended && (size != 33 || std::memcmp(line_, "SC1:", 4))) return false;
        const int end = extended ? 82 : 28;
        if (line_[end] != '*') return false;
        uint16_t crc = 0xffff;
        for (int i = 0; i < end; ++i) {
            crc ^= static_cast<uint16_t>(static_cast<unsigned char>(line_[i])) << 8;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
            }
        }
        for (int i = 0; i < 4; ++i) {
            if (line_[end+1+i] != "0123456789ABCDEF"[(crc >> (12-i*4)) & 15]) return false;
        }
        Rows next;
        for (int i = 0; i < 3; ++i) {
            auto& row = next[i];
            const char* p = line_ + 4 + 8*i;
            row.stage = p[0];
            if (!row.stage || !std::strchr("ITRWXUADECFQ", row.stage)) return false;
            for (int j = 1; j < 8; ++j) {
                if (p[j] < '0' || p[j] > '9') return false;
                auto& field = j < 3 ? row.count : row.seconds;
                field = field * 10 + (p[j] - '0');
            }
            if ((row.count == 0) != (std::strchr("IDEC", row.stage) != nullptr)) return false;
            if (row.stage == 'I' && row.seconds) return false;
        }
        Limits limits;
        if (extended) {
            for (int i = 0; i < 6; ++i) {
                const char* field = line_ + 28 + 9*i;
                auto& q = limits[i];
                q.percent = Parse(field, 3);
                q.seconds = Parse(field + 3, 6);
                if (q.percent < -1 || q.percent > 100 || q.seconds < -1 ||
                    q.seconds == 0 || q.seconds > (i % 2 ? 604800 : 18000)) return false;
            }
        }
        limits_ = limits;
        rows_ = next;
        last_ms_ = now_ms;
        return true;
    }

    bool Connected(int64_t now_ms) const { return last_ms_ >= 0 && now_ms - last_ms_ < 5000; }

    // Q (2.2.13+): the Mac has not heard from that task for a long time and cannot confirm
    // it is still running. Shown as unknown; it neither wakes the robot nor blocks sleep.
    // Take over the last frame another receiver validated (Wi-Fi and USB parse separately).
    void Adopt(const Receiver& other, int64_t now_ms) {
        rows_ = other.rows_;
        limits_ = other.limits_;
        last_ms_ = now_ms;
    }
    const Rows& rows() const { return rows_; }

    const Limits& limits() const { return limits_; }

    char Focus() const {
        for (const char* priority = "AEFWRXUTQDC"; *priority; ++priority) {
            for (const auto& row : rows_) if (row.stage == *priority) return *priority;
        }
        return 'I';
    }

private:
    static int Parse(const char* p, int count) {
        if (!std::memcmp(p, "------", count)) return -1;
        int n = 0;
        for (int i = 0; i < count; ++i) {
            if (p[i] < '0' || p[i] > '9') return -2;
            n = n * 10 + p[i] - '0';
        }
        return n;
    }
    Limits limits_;
    char line_[88] = {};
    size_t length_ = 0;
    int64_t last_ms_ = -1;
    Rows rows_;
};
}  // namespace task_monitor
