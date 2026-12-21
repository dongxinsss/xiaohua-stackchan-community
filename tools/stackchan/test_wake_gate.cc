// Host test for main/audio/wake_words/wake_gate.h.
#include "wake_gate.h"

#include <cassert>
#include <cstdio>

using namespace wake_gate;

int main() {
    // No camera: nobody can ever be seen, so the presence threshold applies.
    assert(Required(false, false, 1000, 0) == kPresent);

    Presence p;
    p.SetCamera(true);
    assert(p.Required(10'000) == kAbsent);          // Camera works, nobody seen yet.
    p.Mark(10'000);
    assert(p.Required(10'000) == kPresent);
    assert(p.Required(10'000 + kWindowMs) == kPresent);
    assert(p.Required(10'000 + kWindowMs + 1) == kAbsent);  // Three minutes later.

    // Millisecond counter wrap (uint32 after ~49 days).
    p.Mark(0xFFFFFF00u);
    assert(p.Required(0x00000100u) == kPresent);

    // The two near misses seen on 2026-12-20 (0.3788, 0.3966): accepted only with someone in front.
    assert(0.3788f >= kPresent && 0.3788f < kAbsent);
    assert(0.3966f >= kPresent && 0.3966f < kAbsent);
    // The clear wake seen earlier (0.5330) passes either way; 0.30..0.35 never does.
    assert(0.5330f >= kAbsent && 0.32f < kPresent);
    static_assert(kPresent < kAbsent, "presence must lower the bar");

    // Runtime limits and the candidate log (newest first, at most Log::kSize).
    Presence q;
    q.SetCamera(true);
    q.SetLimits(30, 50, 1);
    assert(!q.Judge(0.40f, 1000));                 // Nobody seen: needs 0.50.
    assert(q.Judge(0.55f, 2000));                  // Accepted, and marks presence...
    assert(q.Judge(0.31f, 3000));                  // ...so 0.30 applies for a minute.
    assert(!q.Judge(0.40f, 3000 + 60 * 1000 + 1)); // Window over.
    Entry e[Log::kSize];
    int n = q.log().Snapshot(e, Log::kSize);
    assert(n == 4 && !e[0].off && e[0].prob_milli == 400 && !e[0].accepted && e[0].need_pct == 50 && !e[0].near);
    assert(e[1].prob_milli == 310 && e[1].accepted && e[1].near && e[1].need_pct == 30);
    q.SetEnabled(false);                           // Switched off: even a sure wake is refused.
    assert(!q.Judge(0.95f, 4000) && q.log().Snapshot(e, 1) == 1 && e[0].off && !e[0].accepted);
    q.SetEnabled(true);
    for (int i = 0; i < 40; ++i) q.Judge(0.1f, 100000 + i);
    assert(q.log().Snapshot(e, Log::kSize) == Log::kSize && e[0].at_ms == 100039);

    puts("PASS test_wake_gate");
    return 0;
}
