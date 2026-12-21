#include "volume_swipe.h"
#include <cassert>
#include <cstdio>

int main() {
    using stackchan::VolumeSwipe;
    VolumeSwipe v;
    for (int x=0; x<320; ++x) {
        v.Begin(x,120,1,320,240);
        assert(!v.Move(x,103,1,0,60));
        assert(v.Move(x,102,1,0,80) == (x>=276));
        assert(v.active() == (x>=276));
    }
    v.Begin(300,120,1,320,240);
    assert(v.Move(296,80,1,-4,120) && v.delta()==10);
    assert(!v.Move(296,79,1,-4,160));
    assert(v.Move(300,120,1,0,220) && v.delta()==0);
    assert(v.Move(300,200,1,0,2000) && v.delta()==-20);
    assert(!v.Move(300,100,2,0,2200));
    assert(!v.Move(300,80,1,0,2400) && v.delta()==-20 && v.active());
    for (int i=0; i<=100; ++i) {
        assert(VolumeSwipe::Target(i,-101)==0 && VolumeSwipe::Target(i,101)==100);
        assert(VolumeSwipe::Target(i,0)==i);
    }
    v.Begin(300,120,1,320,240);
    assert(!v.Move(280,120,1,-20,70) && !v.Move(298,80,1,-2,190));
    v.Begin(300,120,1,320,240);
    assert(!v.Move(300,70,1,0,500));
    v.Begin(300,120,2,320,240);
    assert(!v.Move(300,80,1,0,200));
    v.Begin(300,120,1,320,240);
    assert(!v.Move(300,4095,1,0,70) && !v.active());
    v.Begin(300,120,1,320,240);
    assert(!v.Move(287,140,1,-13,70) && !v.active());
    puts("PASS: edge, motion threshold, reversal, limits, long hold, diagonals and multi-touch");
}
