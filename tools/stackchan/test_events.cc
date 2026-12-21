// Host test for task_monitor_events.h (reminder detection and queue).
// Run with tools/stackchan/run_tests.sh.
#include "task_monitor_events.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace task_monitor;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static Rows R(char a, unsigned as, char b = 'I', unsigned bs = 0, char c = 'I', unsigned cs = 0) {
    Rows r;
    auto set = [](Row& row, char st, unsigned s) {
        row.stage = st; row.seconds = s; row.count = std::strchr("IDEC", st) ? 0 : 1;
    };
    set(r[0], a, as); set(r[1], b, bs); set(r[2], c, cs);
    return r;
}

static Limits L(int p0 = -1, int p2 = -1, int p1 = -1) {
    Limits l;
    l[0].percent = p0; l[2].percent = p2; l[1].percent = p1;
    return l;
}

static std::vector<Reminder> Drain(EventDetector& d, int64_t now) {
    std::vector<Reminder> out;
    Reminder r;
    while (d.Next(now, &r)) out.push_back(r);
    return out;
}

static bool Is(const Reminder& r, Kind k, int index) { return r.kind == k && r.index == index; }

// Feed one frame and return what would be shown right away.
static std::vector<Reminder> Step(EventDetector& d, const Rows& rows, const Limits& l, int64_t now) {
    d.Update(rows, l, now);
    return Drain(d, now);
}

int main() {
    {   // Approval fires on entry, repeats at 3 and 6 minutes, then stops.
        EventDetector d;
        CHECK(Step(d, R('T', 5), L(), 0).empty());
        auto v = Step(d, R('A', 6), L(), 1000);
        CHECK(v.size() == 1 && Is(v[0], Kind::Approval, 0));
        CHECK(Step(d, R('A', 7), L(), 2000).empty());
        CHECK(Step(d, R('A', 9), L(), 1000 + 180000).size() == 1);
        CHECK(Step(d, R('A', 9), L(), 1000 + 200000).empty());
        CHECK(Step(d, R('A', 9), L(), 1000 + 360000).size() == 1);
        CHECK(Step(d, R('A', 9), L(), 1000 + 540000).empty());
        CHECK(Step(d, R('X', 9), L(), 600000).empty());
        CHECK(Step(d, R('A', 9), L(), 601000).size() == 1);     // Re-entering fires again.
    }
    {   // P1-2: two apps start waiting in the same frame -> two reminders.
        EventDetector d;
        d.Update(R('T', 5, 'X', 5), L(), 0);
        auto v = Step(d, R('A', 6, 'A', 6), L(), 1000);
        CHECK(v.size() == 2 && Is(v[0], Kind::Approval, 0) && Is(v[1], Kind::Approval, 1));
    }
    {   // P1-2: two quota windows drop in the same frame -> two reminders; duplicates merge.
        EventDetector d;
        d.Update(R('I', 0), L(50, 50), 0);
        d.Update(R('I', 0), L(9, 7), 1000);
        d.Update(R('I', 0), L(8, 6), 2000);                     // Same drop: no new entries.
        CHECK(d.pending() == 2);
        auto v = Drain(d, 2000);
        CHECK(v.size() == 2 && Is(v[0], Kind::LowQuota, 0) && v[0].percent == 9 &&
              Is(v[1], Kind::LowQuota, 2) && v[1].percent == 7);
    }
    {   // Priority: approval, error, finished, low quota; all shown in that order.
        EventDetector d;
        d.Update(R('T', 200, 'T', 200, 'T', 5), L(50), 0);
        d.Update(R('D', 200, 'E', 200, 'A', 6), L(5), 1000);
        auto v = Drain(d, 1000);
        CHECK(v.size() == 4 && Is(v[0], Kind::Approval, 2) && Is(v[1], Kind::Error, 1) &&
              Is(v[2], Kind::Finished, 0) && Is(v[3], Kind::LowQuota, 0));
    }
    {   // P1-3: a 128 s task, then a new 1 s task in the same row: no finish reminder.
        EventDetector d;
        d.Update(R('X', 127), L(), 0);
        d.Update(R('X', 128), L(), 1000);
        d.Update(R('T', 0), L(), 2000);                          // New prompt, no D seen.
        CHECK(Step(d, R('D', 1), L(), 3000).empty());
        // Frames missed entirely: still active at 128 s, then a 1 s task already done.
        d.Update(R('X', 128), L(), 4000);
        CHECK(Step(d, R('D', 1), L(), 5000).empty());
    }
    {   // P1-3: 119 / 120 / 121 s boundaries, and the fallback when D carries no time.
        for (unsigned s : {119u, 120u, 121u}) {
            EventDetector d;
            d.Update(R('W', s - 1), L(), 0);
            CHECK(Step(d, R('D', s), L(), 1000).size() == (s >= 120 ? 1u : 0u));
        }
        EventDetector d;
        d.Update(R('W', 130), L(), 0);
        CHECK(Step(d, R('D', 0), L(), 1000).size() == 1);
    }
    {   // Cancelled (C) and short tasks never report; first frame after connect never reports.
        EventDetector d;
        CHECK(Step(d, R('D', 900), L(), 0).empty());
        d.Update(R('T', 500), L(), 1000);
        CHECK(Step(d, R('C', 500), L(), 2000).empty());
        d.Update(R('T', 10), L(), 3000);
        CHECK(Step(d, R('E', 11), L(), 4000).empty());
    }
    {   // Unconfirmed (Q) keeps the run going: T -> Q -> D still reports a long task.
        EventDetector d;
        d.Update(R('T', 100), L(), 0);
        d.Update(R('Q', 1900), L(), 1000);
        auto v = Step(d, R('D', 1900), L(), 2000);
        CHECK(v.size() == 1 && Is(v[0], Kind::Finished, 0));
    }
    {   // P1-4: held while busy, then only still-valid reminders are shown.
        EventDetector d;
        d.Update(R('T', 5, 'T', 300), L(50), 0);
        d.Update(R('A', 6, 'D', 300), L(5), 1000);               // Raised during a chat.
        d.Update(R('X', 9, 'D', 300), L(30), 5000);              // Approved; quota reset.
        auto v = Drain(d, 6000);
        CHECK(v.size() == 1 && Is(v[0], Kind::Finished, 1));
        d.Update(R('T', 5, 'T', 300), L(), 7000);
        d.Update(R('T', 6, 'D', 300), L(), 8000);
        CHECK(Drain(d, 8000 + EventDetector::kStaleMs + 1).empty());   // Too old to matter.
    }
    {   // Requeue hands a reminder back without duplicating it.
        EventDetector d;
        d.Update(R('T', 5), L(), 0);
        d.Update(R('A', 6), L(), 1000);
        Reminder r;
        CHECK(d.Next(1000, &r));
        d.Requeue(r);
        d.Requeue(r);
        CHECK(d.pending() == 1);
    }
    {   // Capacity: the queue keeps the most important reminders.
        EventDetector d;
        d.Update(R('T', 200, 'T', 200, 'T', 200), L(50, 50, 50), 0);
        Limits all; for (auto& q : all) q.percent = 50;
        d.Update(R('T', 200, 'T', 200, 'T', 200), all, 500);
        for (auto& q : all) q.percent = 5;
        d.Update(R('E', 200, 'E', 200, 'E', 200), all, 1000);  // 3 errors + 6 quota = 9.
        CHECK(d.pending() == EventDetector::kCapacity);
        auto v = Drain(d, 1000);
        CHECK(v.size() == 8 && v[0].kind == Kind::Error && v[2].kind == Kind::Error &&
              v[3].kind == Kind::LowQuota);
    }
    {   // Low quota: re-armed above 20%; link reset keeps arming and pending quota reminders.
        EventDetector d;
        d.Update(R('I', 0), L(50), 0);
        d.Update(R('I', 0), L(9), 1000);
        d.Reset();
        d.Update(R('I', 0), L(5), 3000);
        auto v = Drain(d, 3000);
        CHECK(v.size() == 1 && v[0].percent == 9);
        CHECK(Step(d, R('I', 0), L(15), 4000).empty());          // 11-20: not re-armed.
        CHECK(Step(d, R('I', 0), L(8), 5000).empty());
        CHECK(Step(d, R('I', 0), L(90), 6000).empty());          // Window reset.
        v = Step(d, R('I', 0), L(90, 7), 7000);
        CHECK(v.size() == 1 && Is(v[0], Kind::LowQuota, 2));
        v = Step(d, R('I', 0), L(10), 8000);
        CHECK(v.size() == 1 && Is(v[0], Kind::LowQuota, 0));
        CHECK(Step(d, R('I', 0), L(-1), 9000).empty());          // Unknown ignored.
    }
    if (failures) return EXIT_FAILURE;
    std::printf("events: all checks passed\n");
    return 0;
}
