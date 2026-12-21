#include "task_monitor_policy.h"
#include <cassert>
#include <cstdio>

using namespace task_monitor;

struct Fixture {
    Dashboard panel;
    Rows rows;
    Limits limits;
    Fixture() {
        limits[0].percent = 0;
        limits[5].seconds = 250;
    }
    bool poll(int64_t now, char focus = 'I', bool fresh = true, bool linked = true) {
        return panel.Update(now, linked, fresh, rows, limits, focus);
    }
    void hold(int64_t now, int length, int movement = 0, char focus = 'I') {
        panel.Begin(true);
        panel.Release(now, length, movement, focus, limits);
    }
};

int main() {
    {
        Fixture f;
        for (int t = 0; t <= 120000; t += 250) {
            assert(!f.poll(t, 'I', t % 1000 == 0));
            int pages[] = {0, 1, 2, 4, -1};
            assert(f.panel.page() == pages[t/8000 % 5]);
        }
        assert(!f.poll(121000, 'D') && !f.poll(122000, 'C'));
        assert(f.poll(123000, 'E'));
        assert(!f.poll(124000, 'E'));
        f.rows[1] = {'X', 1, 0};
        assert(f.poll(125000, 'E')); // Another AI still working behind a terminal error.
        assert(!f.poll(125250, 'E', false));
        for (char stage : {'A','F','X','T','W','U','R'}) {
            f.rows[1].stage = stage;
            assert(f.poll(126000 + stage, stage));
        }
        // Unconfirmed (Q) sessions must not keep waking the robot (2.2.13).
        Fixture q;
        q.rows[0] = {'Q', 1, 1900};
        for (int t = 0; t < 5000; t += 250) assert(!q.poll(t, 'Q'));
    }
    {
        for (auto ms : {499, 500, 649, 1251, 1499, 1500, 1799, 3501, 60000}) {
            Fixture f;
            f.poll(0);
            f.hold(ms, ms);
            f.poll(ms);
            assert(f.panel.enabled() && f.panel.page() == AutoPage(f.limits, ms/8000));
        }
        for (auto ms : {650, 1250}) {
            Fixture f;
            f.poll(0);
            f.hold(ms, ms, 5);
            f.poll(ms);
            assert(f.panel.page() == 1);
            f.hold(ms + 800, 800); // Second hold began inside cooldown.
            f.poll(ms + 800);
            assert(f.panel.page() == 1);
            f.poll(ms + 14999);
            assert(f.panel.page() == 1);
            f.poll(ms + 15000);
            assert(f.panel.page() == 0);
        }
        for (auto ms : {1800, 3500}) {
            Fixture f;
            f.poll(0);
            f.hold(ms, ms, 2);
            f.rows[0] = {'A', 1, 0};
            assert(!f.poll(ms, 'A') && !f.panel.enabled());
            f.poll(10000, 'I', false, false);
            assert(!f.poll(11000, 'A'));
            f.hold(14000, ms, 0, 'A');
            assert(f.panel.enabled() && f.poll(14000, 'A'));
        }
    }
    {
        Fixture f;
        f.poll(0);
        f.hold(800, 800, 6);
        f.hold(3200, 1800, 3);
        f.poll(3200);
        assert(f.panel.enabled() && f.panel.page() == 0);
        f.panel.Begin(true);
        f.panel.Cancel();
        f.panel.Release(5200, 2000, 0, 'I', f.limits);
        assert(f.panel.enabled());
        f.panel.Begin(true);
        f.poll(8000);
        assert(f.panel.page() == 0); // No auto advance under fingertip.
        f.panel.Release(8300, 800, 0, 'I', f.limits);
        f.poll(8300);
        assert(f.panel.page() == 1);
        f.hold(9600, 800);
        f.poll(9600);
        assert(f.panel.page() == 2);
        f.hold(10900, 800);
        f.poll(10900);
        assert(f.panel.page() == 4); // Skip missing Codex.
        f.hold(12200, 800);
        f.poll(12200);
        assert(f.panel.page() == 0);
        f.panel.Begin(true);
        f.poll(13000, 'I', false, false);
        f.panel.Release(13200, 800, 0, 'I', f.limits);
        f.poll(13200);
        assert(f.panel.page() == 0);
        f.hold(14600, 800);
        f.poll(14600);
        f.limits[5] = {};
        f.poll(14900);
        assert(f.panel.page() == 0);
    }
    {
        Fixture f;
        f.poll(0);
        f.hold(800, 800);
        f.poll(800);
        f.rows[0] = {'X',1,0};
        assert(f.poll(1000, 'X') && f.panel.page() == -1);
        f.hold(2300, 800, 0, 'X');
        f.poll(2300, 'X');
        assert(f.panel.page() == 0);
        for (char stage : {'A','F','E'}) {
            assert(SelectView(true, true, false, stage, 2) == View::Tasks);
            assert(SelectView(true, false, false, stage, 2) == View::Face);
            assert(SelectView(true, true, true, stage, 2) == View::Face);
            f.poll(3000, stage);
            assert(f.panel.page() == -1);
        }
        f.panel.Begin(true);
        f.poll(4000, 'I', false, false);
        assert(!f.panel.pressing());
    }
    for (int manual : {-1, 0, 65535}) {
        assert(RingColor(true, manual, 12, true, 37) == 0);
        assert(RingColor(false, manual, 12, true, 37) == (manual < 0 ? 37 : manual));
        assert(RingColor(false, manual, 12, false, 37) == (manual < 0 ? 12 : manual));
    }
    std::puts("PASS: 120s idle, active/error, gesture windows, movement, pages, reconnect, priority, ring");
}
