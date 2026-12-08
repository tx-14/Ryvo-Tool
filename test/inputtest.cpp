// Unit test for src/input_filter.h  (pure, no Windows needed)
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include "../src/input_filter.h"

static int g_fail = 0;
#define CHECK(cond) do { if(!(cond)) { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while(0)

int main()
{
    // 1) disabled -> perfect pass-through
    {
        InputFilterCfg c; c.enabled = false; c.deadzone = 3; c.smooth = 0.5f; c.spikeClamp = 1;
        InputFilterState s;
        long dx = 5, dy = -7;
        CHECK(!FilterDelta(c, s, dx, dy));
        CHECK(dx == 5 && dy == -7);
    }

    // 2) enabled but all knobs zero -> unchanged
    {
        InputFilterCfg c; c.enabled = true;   // rest default 0
        InputFilterState s;
        long dx = 123, dy = -45;
        CHECK(!FilterDelta(c, s, dx, dy));
        CHECK(dx == 123 && dy == -45);
    }

    // 3) spike clamp
    {
        InputFilterCfg c; c.enabled = true; c.spikeClamp = 100;
        InputFilterState s;
        long dx = 5000, dy = -5000;
        CHECK(FilterDelta(c, s, dx, dy));
        CHECK(dx == 100 && dy == -100);
    }

    // 4) deadzone: per-axis
    {
        InputFilterCfg c; c.enabled = true; c.deadzone = 2;
        InputFilterState s;
        long dx = 1, dy = 5;
        CHECK(FilterDelta(c, s, dx, dy));
        CHECK(dx == 0 && dy == 5);
        long dx2 = -3, dy2 = -1;
        CHECK(FilterDelta(c, s, dx2, dy2));
        CHECK(dx2 == -3 && dy2 == 0);
        long dx3 = 2, dy3 = 0;      // |2| <= 2 -> zeroed
        CHECK(FilterDelta(c, s, dx3, dy3));   // dx3 changes 2->0
        CHECK(dx3 == 0);
    }

    // 5) smoothing attenuates alternating jitter but preserves total (no drift)
    {
        InputFilterCfg c; c.enabled = true; c.smooth = 0.5f;
        InputFilterState s;
        long total = 0;   // alternate +1/-1 around a slow +0.5 trend
        for (int i = 0; i < 200; ++i) {
            long dx = (i % 2 == 0) ? 1 : -1;   // pure noise, zero mean
            long dy = 0;
            FilterDelta(c, s, dx, dy);
            total += dx;
        }
        printf("alternating +/-1 with smooth=0.5 -> total=%ld\n", total);
        CHECK(std::abs(total) <= 3);   // noise strongly attenuated

        // steady motion preserved: 100 events of +4 -> outputs sum ~ +400
        InputFilterState s2;
        long sum = 0;
        for (int i = 0; i < 100; ++i) { long dx = 4, dy = 0; FilterDelta(c, s2, dx, dy); sum += dx; }
        printf("steady +4 with smooth=0.5 -> sum=%ld\n", sum);
        CHECK(std::abs(sum - 400) <= 3);
    }

    // 6) symmetry X == Y
    {
        InputFilterCfg c; c.enabled = true; c.smooth = 0.3f; c.deadzone = 1; c.spikeClamp = 50;
        InputFilterState sx, sy;   // independent but symmetric checks
        for (int i = 0; i < 50; ++i) {
            long vx = (i % 5) - 2;   // -2..2
            long ax = vx, ay = vx;
            FilterDelta(c, sx, ax, ay);   // filter both axes together with same value
            CHECK(ax == ay);
        }
    }

    // 7) clamp applies before smoothing; deadzone before smoothing; order sanity
    {
        InputFilterCfg c; c.enabled = true; c.spikeClamp = 10; c.smooth = 0.5f;
        InputFilterState s;
        long dx = 1000, dy = 0;
        FilterDelta(c, s, dx, dy);   // clamped to 10 then smoothed with residual
        CHECK(dx <= 10);
    }

    // 8) FilterPosition: disabled -> pass-through; duplicate polls don't creep
    {
        InputFilterCfg c; c.enabled = false; c.smooth = 0.5f;
        PosFilterState st;
        long ox = 0, oy = 0;
        CHECK(FilterPosition(c, st, 100, 50, ox, oy, 0, 400, 600) == PF_PASS);
        CHECK(ox == 100 && oy == 50);

        InputFilterCfg c2; c2.enabled = true; c2.smooth = 0.5f; c2.deadzone = 1;
        PosFilterState st2;
        long x = 0, y = 0;
        FilterPosition(c2, st2, 100, 100, x, y, 0, 400, 600);          // init
        FilterPosition(c2, st2, 110, 100, x, y, 10, 400, 600);         // +10 smoothed
        long px = x, py = y;
        int r = FilterPosition(c2, st2, 110, 100, x, y, 20, 400, 600); // duplicate poll
        CHECK(x == px && y == py);                                     // no phantom move
        (void)r;
    }

    // 9) FilterPosition: snap on jump and on idle resync; deadzone on positions
    {
        InputFilterCfg c; c.enabled = true; c.deadzone = 2; c.smooth = 0.0f;
        PosFilterState st;
        long x = 0, y = 0;
        FilterPosition(c, st, 500, 300, x, y, 0, 400, 600);
        CHECK(FilterPosition(c, st, 501, 300, x, y, 10, 400, 600) == PF_FILTERED);
        CHECK(x == 500 && y == 300);                                   // deadzone ate +1
        CHECK(FilterPosition(c, st, 1500, 300, x, y, 20, 400, 600) == PF_SNAPPED);
        CHECK(x == 1500 && y == 300);                                  // teleport snapped
        // idle gap -> next poll resyncs to raw
        FilterPosition(c, st, 1510, 300, x, y, 30, 400, 600);
        CHECK(FilterPosition(c, st, 1511, 300, x, y, 5000, 400, 600) == PF_SNAPPED);
        CHECK(x == 1511);
    }

    // 10) FilterPosition: steady motion preserved through position integration
    {
        InputFilterCfg c; c.enabled = true; c.smooth = 0.5f;
        PosFilterState st;
        long x = 0, y = 0;
        unsigned long t = 0;
        FilterPosition(c, st, 0, 0, x, y, t, 10000, 0);
        for (int i = 1; i <= 100; ++i) {
            t += 5;
            FilterPosition(c, st, i * 4, 0, x, y, t, 10000, 0);
        }
        printf("position steady +4 x100 smooth=0.5 dt=5ms -> reported x=%ld (expect ~384 with dt-weighted EMA)\n", x);
        CHECK(std::abs(x - 384) <= 3);
    }

    // 11) gains scale deltas per axis; dt-weighted EMA converges faster over long gaps
    {
        InputFilterCfg c; c.enabled = true; c.gainX = 2.0f; c.gainY = 0.5f; // smooth=0
        InputFilterState s;
        long dx = 10, dy = 20;
        CHECK(FilterDelta(c, s, dx, dy));
        CHECK(dx == 20 && dy == 10);
    }
    {
        InputFilterCfg c; c.enabled = true; c.smooth = 0.5f;
        InputFilterState s1, s2;
        long a1 = 100, a2 = 100, zz = 0;
        FilterDelta(c, s1, a1, zz);            // dt=0 legacy: out=50
        FilterDelta(c, s2, a2, zz, nullptr, nullptr, 100); // dt=100ms: a_eff=0.5^6~0.016 -> out~98
        printf("dt test: legacy=%ld dt100=%ld\n", a1, a2);
        CHECK(a1 == 50);
        CHECK(a2 >= 90);
    }

    if (g_fail == 0) printf("RESULT: PASS\n"); else printf("RESULT: FAIL (%d)\n", g_fail);
    return g_fail ? 2 : 0;
}
