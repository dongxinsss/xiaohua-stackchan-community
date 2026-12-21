// Host test for care_nudge.h and the Care reminder kind in task_monitor_events.h.
#include "care_nudge.h"
#include "task_monitor_events.h"
#include <cassert>
#include <cstdio>
#include <string>

using care::Nudge;

static Nudge FeedAll(care::Line& l, const std::string& s) {
    Nudge got = Nudge::None;
    for (char c : s) {
        const Nudge n = l.Feed(c);
        if (n != Nudge::None) got = n;
    }
    return got;
}

int main() {
    {   // Valid lines (vectors shared with test_monitor.py), each sequence shown once.
        care::Line l;
        assert(FeedAll(l, "SN1:S0042*D45E\n") == Nudge::Sit);
        assert(FeedAll(l, "SN1:S0042*D45E\n") == Nudge::None);     // Repeat (USB + Wi-Fi).
        assert(FeedAll(l, "SN1:W0007*C139\r\n") == Nudge::Water);   // Kinds tracked apart.
        assert(FeedAll(l, "SN1:S0043*") == Nudge::None);            // Incomplete line...
        assert(FeedAll(l, "SC1:junk\n") == Nudge::None);            // ...is dropped at '\n'.
    }
    {   // Corrupt or foreign lines never raise anything.
        care::Line l;
        assert(FeedAll(l, "SN1:S0042*D45F\n") == Nudge::None);   // Bad CRC.
        assert(FeedAll(l, "SN1:X0042*D45E\n") == Nudge::None);   // Unknown kind.
        assert(FeedAll(l, "SN1:S00A2*D45E\n") == Nudge::None);   // Not a number.
        assert(FeedAll(l, "SN1:S0042*D45E" + std::string(40, 'x') + "\n") == Nudge::None);
        assert(FeedAll(l, "SN1:S0042*D45E\n") == Nudge::Sit);    // Still works afterwards.
    }
    {   // Care reminders: lowest priority, merged, kept on link loss, stale after 15 min.
        task_monitor::EventDetector d;
        task_monitor::Rows rows{};
        task_monitor::Limits limits{};
        for (auto& q : limits) q.percent = -1;
        d.RaiseCare(0, 1000);
        d.RaiseCare(0, 2000);                                     // Same kind: merged.
        d.RaiseCare(1, 3000);
        assert(d.pending() == 2);
        d.Reset();                                                // USB/Wi-Fi dropped.
        assert(d.pending() == 2);
        rows[0] = {'A', 1, 5};
        d.Update(rows, limits, 4000);                             // An approval arrives.
        task_monitor::Reminder r;
        assert(d.Next(5000, &r) && r.kind == task_monitor::Kind::Approval);
        assert(d.Next(5000, &r) && r.kind == task_monitor::Kind::Care && r.index == 0);
        assert(!d.Next(3000 + task_monitor::EventDetector::kCareStaleMs + 1, &r));  // Water too late.
    }
    std::puts("PASS: care lines (crc, repeats, junk), care reminder priority and staleness");
}
