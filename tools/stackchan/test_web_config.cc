// Host test for main/boards/m5stack-core-s3/web_config.h.
#include "web_config.h"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace web_config;

int main() {
    // Keys fit NVS (15 chars), are unique and defaults are in range.
    for (int i = 0; i < kCount; ++i) {
        assert(strlen(kFields[i].key) <= 15);
        assert(Find(kFields[i].key) == i);
        assert(kFields[i].min <= kFields[i].def && kFields[i].def <= kFields[i].max);
    }
    assert(Find("nope") == -1);

    Values v;
    int cur[kCount];
    v.Copy(cur);
    assert(Validate(cur) == nullptr);
    assert(v.Get(WakeNear) == 35 && v.Get(WakeFar) == 45 && v.Get(QuotaLow) == 10);

    // Out of range or far < near: rejected, nothing changes.
    int bad[kCount];
    v.Copy(bad);
    bad[ScanSeconds] = 2;
    assert(v.Apply(bad) && v.Get(ScanSeconds) == 15);
    v.Copy(bad);
    bad[WakeNear] = 50;
    bad[WakeFar] = 40;
    assert(v.Apply(bad) && v.Get(WakeNear) == 35);

    int good[kCount];
    v.Copy(good);
    good[WakeNear] = 32;
    good[WakeFar] = 32;  // Equal is allowed: no presence gating.
    good[RemindCare] = 0;
    assert(v.Apply(good) == nullptr && v.Get(WakeNear) == 32 && v.Get(RemindCare) == 0);
    v.Reset();
    assert(v.Get(RemindCare) == 1);

    // Quiet hours, across midnight, same-day, and off.
    assert(InQuiet(23, 23, 8) && InQuiet(3, 23, 8) && !InQuiet(8, 23, 8) && !InQuiet(12, 23, 8));
    assert(InQuiet(13, 12, 14) && !InQuiet(14, 12, 14) && !InQuiet(11, 12, 14));
    for (int h = 0; h < 24; ++h) assert(!InQuiet(h, 7, 7));

    // Wi-Fi power save: switch on, or inside the power-save hours; none by default.
    assert(v.Get(WifiSave) == 1 && v.Get(SaveFrom) == v.Get(SaveTo));
    assert(WifiSaving(true, false) && WifiSaving(false, true) && !WifiSaving(false, false));
    assert(InQuiet(2, 0, 8) && !InQuiet(9, 0, 8));

    // PIN: right, wrong, prefix, longer, lockout and recovery.
    PinGuard g;
    assert(g.Check("123456", "123456", 0) == PinGuard::Result::Ok);
    assert(g.Check("12345", "123456", 0) == PinGuard::Result::Wrong);
    assert(g.Check("1234567", "123456", 0) == PinGuard::Result::Wrong);
    assert(g.Check("", "123456", 0) == PinGuard::Result::Wrong);
    assert(g.Check(nullptr, "123456", 0) == PinGuard::Result::Wrong);
    assert(g.Check("000000", "123456", 0) == PinGuard::Result::Wrong);  // 5th wrong: locked.
    assert(g.Check("123456", "123456", 1000) == PinGuard::Result::Locked);
    assert(g.LockedFor(1000) == PinGuard::kLockMs - 1000);
    assert(g.Check("123456", "123456", PinGuard::kLockMs) == PinGuard::Result::Ok);
    assert(g.Check("", "", PinGuard::kLockMs) == PinGuard::Result::Wrong);  // No PIN set: never Ok.

    puts("PASS test_web_config");
    return 0;
}
