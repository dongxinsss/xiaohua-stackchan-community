#pragma once
// Care reminders decided on the Mac (sitting too long, drink water). The Mac watches
// keyboard/mouse idle time and repeats one short line for about a minute over USB and
// Wi-Fi; the robot shows each sequence number once.
//   SN1:<K><NNNN>*<CRC>\n   K = S (sit) or W (water), NNNN = decimal sequence,
//   CRC = CRC-16/CCITT-FALSE over the 9 bytes before '*', 4 upper-case hex digits.
// Pure logic, tested on the host by tools/stackchan/test_care.cc.
#include "task_link.h"
#include <cstring>

namespace care {

enum class Nudge { None, Sit, Water };

class Line {
public:
    // Returns Sit/Water once per new sequence number of that kind.
    Nudge Feed(char ch) {
        if (ch != '\n') {
            if (length_ < sizeof(line_)) line_[length_++] = ch;
            else length_ = sizeof(line_) + 1;  // Too long: drop the whole line.
            return Nudge::None;
        }
        size_t size = length_;
        length_ = 0;
        if (size && line_[size - 1] == '\r') --size;
        if (size != 14 || std::memcmp(line_, "SN1:", 4) || line_[9] != '*') return Nudge::None;
        const char k = line_[4];
        if (k != 'S' && k != 'W') return Nudge::None;
        int seq = 0;
        for (int i = 5; i < 9; ++i) {
            if (line_[i] < '0' || line_[i] > '9') return Nudge::None;
            seq = seq * 10 + (line_[i] - '0');
        }
        const uint16_t crc = task_link::Crc16(line_, 9);
        for (int i = 0; i < 4; ++i)
            if (line_[10 + i] != "0123456789ABCDEF"[(crc >> (12 - i * 4)) & 15]) return Nudge::None;
        int& last = last_[k == 'W'];
        if (seq == last) return Nudge::None;  // A repeat of one already shown.
        last = seq;
        return k == 'S' ? Nudge::Sit : Nudge::Water;
    }

private:
    char line_[16];
    size_t length_ = 0;
    int last_[2] = {-1, -1};
};

}  // namespace care
