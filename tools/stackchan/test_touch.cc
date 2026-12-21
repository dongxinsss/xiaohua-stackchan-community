// Host test for touch_guard.h: failed touch reads never become samples or gestures.
#include "touch_guard.h"
#include "volume_swipe.h"
#include <cassert>
#include <cstdio>

using touch_guard::Action;
using touch_guard::Guard;

int main() {
    {   // First read fails: skipped, never sampled (old/uninitialised buffer unused).
        Guard g;
        assert(g.OnRead(false) == Action::Skip);
        assert(g.OnRead(true) == Action::Sample);
    }
    {   // A ~100 ms bus stall (5 failed polls, as seen on the robot) is only skipped.
        Guard g;
        for (int i = 0; i < 5; ++i) assert(g.OnRead(false) == Action::Skip);
        assert(g.OnRead(true) == Action::Sample);
    }
    {   // A long run cancels exactly once; a new run cancels again.
        Guard g;
        for (int i = 1; i < Guard::kCancelAfter; ++i) assert(g.OnRead(false) == Action::Skip);
        assert(g.OnRead(false) == Action::Cancel);
        for (int i = 0; i < 10; ++i) assert(g.OnRead(false) == Action::Skip);
        assert(g.OnRead(true) == Action::Sample && g.failures() == 0);
        for (int i = 1; i < Guard::kCancelAfter; ++i) g.OnRead(false);
        assert(g.OnRead(false) == Action::Cancel);
        static_assert(Guard::kRecoverAfter > Guard::kCancelAfter, "cancel before recovery");
    }
    {   // Recovery: only after a long run, then at most every 30 s.
        Guard g;
        int64_t t = 0;
        for (int i = 0; i < Guard::kRecoverAfter - 1; ++i, t += 20) { g.OnRead(false); assert(!g.ShouldRecover(t)); }
        g.OnRead(false);
        assert(g.ShouldRecover(t));
        assert(!g.ShouldRecover(t + 1000));
        assert(g.ShouldRecover(t + Guard::kRecoverEveryMs));
        g.OnRead(true);
        assert(!g.ShouldRecover(t + 100000));
    }
    {   // A cancelled volume swipe is no longer active and carries no change.
        stackchan::VolumeSwipe v;
        v.Begin(300, 200, 1, 320, 240);
        v.Move(300, 120, 1, 0, 300);
        assert(v.active() && v.delta() != 0);
        v.Cancel();
        assert(!v.active() && v.delta() == 0);
    }
    std::puts("PASS: failed first read, skip/cancel runs, bounded recovery, swipe cancel");
}
