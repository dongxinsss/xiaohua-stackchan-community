#include "wake_metrics.h"
#include <cassert>
#include <cstdio>
#include <vector>

int main() {
    wake_metrics::Levels levels;
    assert(!levels.Due() && levels.RmsDb() == -96 && levels.PeakDb() == -96);
    std::vector<int16_t> silence(80000);
    levels.Add(silence.data(), 79999);
    assert(!levels.Due());
    levels.Add(silence.data(), 1);
    assert(levels.Due() && levels.RmsDb() == -96 && levels.PeakDb() == -96);
    levels.Reset();
    int16_t half[] = {16384, -16384, 0, 0};
    levels.Add(half, 4);
    assert(std::abs(levels.PeakDb() + 6.0206f) < 0.001f);
    assert(std::abs(levels.RmsDb() + 9.0309f) < 0.001f);
    assert(levels.Rails() == 0);
    levels.Reset();
    std::vector<int16_t> full(512, INT16_MIN);
    full[0] = INT16_MAX;
    for (int i = 0; i < 157; ++i) {
        assert(!levels.Due());
        levels.Add(full.data(), full.size());
    }
    assert(levels.Due() && levels.Samples() == 80384 && levels.Rails() == 80384);
    assert(levels.PeakDb() == 0 && std::abs(levels.RmsDb()) < 0.001f);
    levels.Reset();
    assert(levels.Samples() == 0 && levels.Rails() == 0 && !levels.Due());
    std::puts("PASS: silence, dBFS, clipping, 512-sample cadence, reset");
}
