// Unit tests for src/flick_measure.h (pure synthetic streams, no Windows).
#include <cstdio>
#include <cmath>
#include <vector>
#include "../src/flick_measure.h"

static int g_fail = 0;
#define CHECK(cond) do { if(!(cond)) { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while(0)

// Append one flick (triangular velocity over durMs at 2ms bins) along (ux,uy),
// total displacement `dist` counts. Then optional immediate reverse correction
// (corrCounts opposite over corrMs) and/or post-settle same-direction extra
// (underCounts after a quiet gap). Returns advanced time (us).
static unsigned long long AppendFlick(std::vector<FlickSample>& v, unsigned long long t,
                                      double ux, double uy, double dist, double durMs,
                                      double corrCounts, double corrMs,
                                      double underCounts, int gapBeforeMs)
{
    for (int g = 0; g < gapBeforeMs; g += 2) { v.push_back(FlickSample{t, 0, 0, 0, false}); t += 2000; }
    int n = (int)(durMs / 2.0);
    if (n < 2) n = 2;
    double sumW = 0;
    for (int i = 0; i < n; ++i) sumW += std::sin(3.14159265 * (i + 0.5) / n);
    for (int i = 0; i < n; ++i) {
        double w = std::sin(3.14159265 * (i + 0.5) / n) / sumW;
        long dx = (long)std::lround(dist * w * ux);
        long dy = (long)std::lround(dist * w * uy);
        v.push_back(FlickSample{t, dx, dy, 0, false});
        t += 2000;
    }
    if (corrCounts > 0.5) {
        int m = (int)(corrMs / 2.0); if (m < 2) m = 2;
        double s2 = 0; for (int i = 0; i < m; ++i) s2 += std::sin(3.14159265 * (i + 0.5) / m);
        for (int i = 0; i < m; ++i) {
            double w = std::sin(3.14159265 * (i + 0.5) / m) / s2;
            long dx = (long)std::lround(corrCounts * w * (-ux));
            long dy = (long)std::lround(corrCounts * w * (-uy));
            v.push_back(FlickSample{t, dx, dy, 0, false});
            t += 2000;
        }
    }
    // quiet settle gap (60 ms) before optional undershoot extra
    for (int g = 0; g < 60; g += 2) { v.push_back(FlickSample{t, 0, 0, 0, false}); t += 2000; }
    if (underCounts > 0.5) {
        int m = 20; // 40 ms
        double s2 = 0; for (int i = 0; i < m; ++i) s2 += std::sin(3.14159265 * (i + 0.5) / m);
        for (int i = 0; i < m; ++i) {
            double w = std::sin(3.14159265 * (i + 0.5) / m) / s2;
            long dx = (long)std::lround(underCounts * w * ux);
            long dy = (long)std::lround(underCounts * w * uy);
            v.push_back(FlickSample{t, dx, dy, 0, false});
            t += 2000;
        }
    }
    return t;
}

static void FeedInto(FlickMeasurer& m, const std::vector<FlickSample>& v)
{
    for (auto& s : v) m.Add(s.tUs, s.dx, s.dy, s.rmb, s.source);
}

int main()
{
    // 1) clean rightward flicks, no correction -> neutral suggestion
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("clean right: flicks=%d right=%d suggH=%.3f enough=%d\n", s.totalFlicks, s.right.count, s.suggestedHGain, (int)s.enough);
        CHECK(s.right.count >= 10);
        CHECK(std::fabs(s.suggestedHGain - 1.0) <= 0.06);
    }
    // 2) upward flicks with 30% overshoot correction -> endpoint ratio ~0.70
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 90, 60, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("up overshoot: flicks=%d up=%d medV=%.3f suggV=%.3f enough=%d\n", s.totalFlicks, s.up.count, s.medianRatioV, s.suggestedVGain, (int)s.enough);
        CHECK(s.up.count >= 10);
        CHECK(s.suggestedVGain >= 0.65 && s.suggestedVGain <= 0.85);
        CHECK(s.enough);
    }
    // 3) upward undershoot (extra same-direction after settle) -> ratio ~1.30
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 0, 0, 90, 400);
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("up undershoot: flicks=%d medV=%.3f suggV=%.3f enough=%d\n", s.totalFlicks, s.medianRatioV, s.suggestedVGain, (int)s.enough);
        CHECK(s.up.count >= 10);
        CHECK(s.suggestedVGain >= 1.08 && s.suggestedVGain <= 1.30);
        CHECK(s.enough);
    }
    // 4) insufficient data -> neutral, enough=false
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 3; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 60, 40, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("few: flicks=%d enough=%d suggH=%.3f\n", s.totalFlicks, (int)s.enough, s.suggestedHGain);
        CHECK(!s.enough);
        CHECK(s.suggestedHGain == 1.0 && s.suggestedVGain == 1.0);
    }
    // 5) up-flicks with 30% undershoot extension -> ratio 1.30 (same stream
    //    as case 3), regardless of body-heavy colours (never in the value)
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 0, 0, 90, 400);
        FlickMeasurer meas; FeedInto(meas, v);
        HitColorCounts colors{2, 10};
        auto s = meas.Analyze(1.0, 1.0, &colors);
        printf("short undershoot: head=%d body=%d lift=%.1f medV=%.3f suggV=%.3f enough=%d\n",
               s.headHits, s.bodyHits, s.avgLiftPx, s.medianRatioV, s.suggestedVGain, (int)s.enough);
        CHECK(s.bodyHits == 10 && s.headHits == 2);
        CHECK(s.suggestedVGain >= 1.20 && s.suggestedVGain <= 1.30);
        CHECK(s.enough);
    }
    // 6) frequent upward overshoot -> lower VGain
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 90, 60, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v);
        HitColorCounts colors{10, 2};
        auto s = meas.Analyze(1.0, 1.0, &colors);
        printf("head overshoot: above=%d avgLift=%.1f suggV=%.3f enough=%d\n",
               s.aboveCount, s.avgLiftPx, s.suggestedVGain, (int)s.enough);
        CHECK(s.aboveCount >= 2);
        CHECK(s.suggestedVGain >= 0.65 && s.suggestedVGain <= 0.80);
        CHECK(s.enough);
    }
    // 7) too few total hit events -> withhold suggestion
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v);
        HitColorCounts colors{2, 2};
        auto s = meas.Analyze(1.0, 1.0, &colors);
        printf("few hit events: head=%d body=%d enough=%d\n",
               s.headHits, s.bodyHits, (int)s.enough);
        CHECK(!s.enough);
        CHECK(s.suggestedHGain == 1.0 && s.suggestedVGain == 1.0);
    }
    // 8) wildly inconsistent endpoints (alternating over/undershoot) -> the
    //    spread gate rejects: precise-or-nothing, no averaged invention
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) {
            if (i % 2) t = AppendFlick(v, t, 0, -1, 300, 120, 0, 0, 90, 400);
            else       t = AppendFlick(v, t, 0, -1, 300, 120, 90, 60, 0, 400);
        }
        FlickMeasurer meas; FeedInto(meas, v);
        auto s = meas.Analyze(1.0, 1.0);
        printf("dispersed: medV=%.3f iqrV=%.3f enough=%d enoughH=%d enoughV=%d suggV=%.3f suggH=%.3f\n",
               s.medianRatioV, s.iqrRatioV, (int)s.enough, (int)s.enoughH, (int)s.enoughV, s.suggestedVGain, s.suggestedHGain);
        CHECK(s.iqrRatioV > 0.20);
        CHECK(!s.enoughV);          // vertical evidence rejected...
        CHECK(s.enoughH);           // ...but clean horizontal evidence stands
        CHECK(s.enough);
        CHECK(s.suggestedVGain == 1.0); // insufficient axis stays neutral
    }
    // 9) stabilizer proposals plumbing on a clean balanced stream: dwell
    //    jitter stats exist, cursor proposals need cursor samples (absent)
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 0, 0, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v);
        auto s = meas.Analyze(1.0, 1.0);
        printf("params: enough=%d smooth=%.2f/%d dz=%d/%d spike=%d/%d snap=%d/%d resync=%d/%d\n",
               (int)s.enough, s.suggestedSmooth, (int)s.hasSmooth,
               s.suggestedDeadzone, (int)s.hasDeadzone,
               s.suggestedSpikeClamp, (int)s.hasSpikeClamp,
               s.suggestedCursorSnap, (int)s.hasCursorSnap,
               s.suggestedCursorResyncMs, (int)s.hasCursorResyncMs);
        CHECK(s.enough);
        CHECK(s.hasSmooth && s.suggestedSmooth >= 0.0 && s.suggestedSmooth <= 0.95);
        CHECK(s.hasDeadzone && s.suggestedDeadzone >= 0 && s.suggestedDeadzone <= 64);
        CHECK(s.hasCursorResyncMs && s.suggestedCursorResyncMs >= 300 && s.suggestedCursorResyncMs <= 1000);
        CHECK(!s.hasCursorSnap); // no source=1 samples in this stream
    }
    // 10) vertical-only drill (the field failure: nH=0, nV>=10) -> VGain
    //     suggested from V evidence alone, HGain stays neutral
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 90, 60, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v);
        HitColorCounts colors{6, 6};
        auto s = meas.Analyze(1.25, 1.25, &colors);
        printf("vertical-only: nH=%d nV=%d enoughH=%d enoughV=%d suggH=%.3f suggV=%.3f\n",
               s.ratiosH, s.ratiosV, (int)s.enoughH, (int)s.enoughV, s.suggestedHGain, s.suggestedVGain);
        CHECK(s.ratiosH == 0);
        CHECK(s.enoughV && !s.enoughH && s.enough);
        CHECK(s.suggestedHGain == 1.25); // untouched axis keeps current gain
        CHECK(s.suggestedVGain >= 0.80 && s.suggestedVGain <= 0.95); // 1.25 * ~0.70
    }
    // 11) large-amplitude jitter is NOT stillness: with no genuine dwell the
    //     Smooth/Deadzone proposals must be absent (field failure saturated
    //     them at 0.95 / 10 from deceleration tails)
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 150; ++i) { // 300ms of +-20-count jitter bins
            v.push_back(FlickSample{t, (i % 2) ? 20 : -20, 0, 0, false}); t += 2000;
        }
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 0);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 0, 0, 0, 0);
        FlickMeasurer meas; FeedInto(meas, v);
        auto s = meas.Analyze(1.0, 1.0);
        printf("loud jitter: enough=%d smooth=%d dz=%d spike=%d suggSmooth=%.2f suggDz=%d\n",
               (int)s.enough, (int)s.hasSmooth, (int)s.hasDeadzone, (int)s.hasSpikeClamp,
               s.suggestedSmooth, s.suggestedDeadzone);
        CHECK(!s.hasSmooth);
        CHECK(!s.hasDeadzone);
        CHECK(!s.hasSpikeClamp); // p99.5*2 stays below the 200 floor here
    }
    // 12) genuine small still jitter (+-1 count) -> proposals exist but are
    //     hard-capped at Smooth<=0.25 / Deadzone<=3
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        const long jx[4] = {1, -1, 0, 0}, jy[4] = {0, 1, -1, 0};
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 125; ++i) { // 250ms of +-1 still jitter at the end
            v.push_back(FlickSample{t, jx[i % 4], jy[i % 4], 0, false}); t += 2000;
        }
        FlickMeasurer meas; FeedInto(meas, v);
        auto s = meas.Analyze(1.0, 1.0);
        printf("still jitter: enough=%d flicks=%d nH=%d nV=%d medH=%.3f medV=%.3f iqrH=%.3f iqrV=%.3f src=%d smooth=%.2f/%d dz=%d/%d resync=%d/%d\n",
               (int)s.enough, s.totalFlicks, s.ratiosH, s.ratiosV, s.medianRatioH, s.medianRatioV,
               s.iqrRatioH, s.iqrRatioV, s.usedSource,
               s.suggestedSmooth, (int)s.hasSmooth,
               s.suggestedDeadzone, (int)s.hasDeadzone,
               s.suggestedCursorResyncMs, (int)s.hasCursorResyncMs);
        CHECK(s.hasSmooth && s.suggestedSmooth >= 0.0 && s.suggestedSmooth <= 0.25);
        CHECK(s.hasDeadzone && s.suggestedDeadzone >= 0 && s.suggestedDeadzone <= 3);
    }

    // 13) left + down directions (only right/up were covered before)
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, -1, 0, 300, 120, 0, 0, 0, 400);
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, 1, 300, 120, 90, 60, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("left/down: left=%d down=%d medV=%.3f suggV=%.3f enough=%d\n",
               s.left.count, s.down.count, s.medianRatioV, s.suggestedVGain, (int)s.enough);
        CHECK(s.left.count >= 10);
        CHECK(s.down.count >= 10);
        CHECK(s.suggestedVGain >= 0.65 && s.suggestedVGain <= 0.85);
        CHECK(s.enough);
    }
    // 14) sparse stream: no long zero gaps between flicks (gapBefore=0)
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 0);
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("sparse: flicks=%d right=%d suggH=%.3f\n", s.totalFlicks, s.right.count, s.suggestedHGain);
        CHECK(s.totalFlicks >= 10);
        CHECK(s.right.count >= 10);
    }
    // 15) cursor-poll-only source (source=1) is selected and analyzed
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 0, -1, 300, 120, 90, 60, 0, 400);
        for (auto& smp : v) smp.source = 1;
        FlickMeasurer meas; FeedInto(meas, v); auto s = meas.Analyze(1.0, 1.0);
        printf("cursor-source: used=%d up=%d suggV=%.3f enough=%d\n", s.usedSource, s.up.count, s.suggestedVGain, (int)s.enough);
        CHECK(s.usedSource == 1);
        CHECK(s.up.count >= 10);
        CHECK(s.enough);
    }
    // 16) NaN current gains never produce NaN suggestions
    {
        std::vector<FlickSample> v; unsigned long long t = 0;
        for (int i = 0; i < 12; ++i) t = AppendFlick(v, t, 1, 0, 300, 120, 0, 0, 0, 400);
        FlickMeasurer meas; FeedInto(meas, v);
        auto s = meas.Analyze(std::nan(""), std::nan(""));
        printf("nan gains: suggH=%.3f suggV=%.3f finite=%d/%d\n",
               s.suggestedHGain, s.suggestedVGain,
               (int)std::isfinite(s.suggestedHGain), (int)std::isfinite(s.suggestedVGain));
        CHECK(std::isfinite(s.suggestedHGain));
        CHECK(std::isfinite(s.suggestedVGain));
        CHECK(s.suggestedHGain == 1.0 && s.suggestedVGain == 1.0); // NaN current -> neutral, not a bound
    }

    if (g_fail == 0) printf("RESULT: PASS\n"); else printf("RESULT: FAIL (%d)\n", g_fail);
    return g_fail ? 2 : 0;
}
