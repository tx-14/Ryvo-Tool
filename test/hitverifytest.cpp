// Unit test for src/hit_verify.h (Phase 0 hit verification logic).
#include "../src/hit_verify.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

// Build a w*h RGBA frame; fill a rectangle with a given color.
static void Fill(std::vector<unsigned char>& f, int w, int h,
                 int x0, int y0, int x1, int y1,
                 unsigned char r, unsigned char g, unsigned char b)
{
    f.assign((size_t)w * h * 4, 0);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            size_t i = ((size_t)y * w + x) * 4;
            f[i] = r; f[i + 1] = g; f[i + 2] = b; f[i + 3] = 255;
        }
}

int main()
{
    const int W = 80, H = 60, MINC = 20;
    HitVerifyState st;
    std::vector<unsigned char> f;
    int nr = -1, ny = -1, nw = -1;

    // --- frame 1 with red already visible = baseline, never a pulse --------
    Fill(f, W, H, 30, 20, 50, 30, 255, 0, 0); // 200 red px present from start
    CHECK(st.FeedFrame(1000, f.data(), W, H, MINC, &nr, &ny, &nw) == 0);
    CHECK(st.frames == 1);

    // --- unchanged next frame = no new pixels = no pulse -------------------
    CHECK(st.FeedFrame(34000, f.data(), W, H, MINC, &nr, &ny, &nw) == 0);
    CHECK(st.pulses == 0);

    // --- new red cluster appears (damage number) = pulse -------------------
    Fill(f, W, H, 30, 20, 50, 30, 255, 0, 0); // keep old cluster as baseline (RGBA)
    for (int y = 40; y < 50; ++y)
        for (int x = 10; x < 30; ++x) {
            size_t i = ((size_t)y * W + x) * 4;
            f[i] = 255; f[i + 1] = 0; f[i + 2] = 0; f[i + 3] = 255; // new red cluster
        }
    CHECK(st.FeedFrame(70000, f.data(), W, H, MINC, &nr, &ny, &nw) == 1);
    CHECK(nr == 200 && ny == 0 && nw == 0);
    CHECK(st.headPulses == 1 && st.bodyPulses == 0); // red-dominant = head
    CHECK(st.pulses == 1 && st.pulsesDedup == 1);

    // --- second sample of the SAME marker = no new pixels ------------------
    CHECK(st.FeedFrame(104000, f.data(), W, H, MINC, &nr, &ny, &nw) == 0);
    CHECK(st.pulses == 1);

    // --- tiny change below minCount = no pulse -----------------------------
    f[((size_t)45 * W + 25) * 4] = 0;     // (black px, no-op) net change ~1 new red px
    f[((size_t)45 * W + 26) * 4] = 255;   // appears elsewhere: total < minCount
    CHECK(st.FeedFrame(140000, f.data(), W, H, MINC, &nr, &ny, &nw) == 0);

    // --- pulse inside dedup window = raw++ but not deduped -----------------
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            size_t i = ((size_t)y * W + x) * 4;
            f[i] = 255; f[i + 1] = 255; f[i + 2] = 255; f[i + 3] = 255; // 64 white
        }
    CHECK(st.FeedFrame(200000, f.data(), W, H, MINC, &nr, &ny, &nw) == 0); // <200ms after 70000? 200000-70000=130000 <200000
    CHECK(st.pulses == 2 && st.pulsesDedup == 1);
    CHECK(nw == 0); // not reported (merged)

    // --- same white cluster next frame = nothing new -----------------------
    CHECK(st.FeedFrame(400000, f.data(), W, H, MINC, &nr, &ny, &nw) == 0);
    CHECK(st.pulses == 2);

    // --- pulse after the dedup window = deduped pulse with white count -----
    for (int y = 50; y < 58; ++y)
        for (int x = 60; x < 70; ++x) { // 80 new white px
            size_t i = ((size_t)y * W + x) * 4;
            f[i] = 255; f[i + 1] = 255; f[i + 2] = 255; f[i + 3] = 255;
        }
    CHECK(st.FeedFrame(650000, f.data(), W, H, MINC, &nr, &ny, &nw) == 1); // 250ms after 400000
    CHECK(nw == 80 && nr == 0);
    CHECK(st.pulses == 3 && st.pulsesDedup == 2);
    CHECK(st.headPulses == 1 && st.bodyPulses == 0); // white-only pulse stays unclassified

    // --- size change = new baseline (no crash, no pulse) -------------------
    Fill(f, 64, 48, 0, 0, 64, 48, 255, 0, 0);
    CHECK(st.FeedFrame(900000, f.data(), 64, 48, MINC, &nr, &ny, &nw) == 0);
    CHECK(st.frames == 9);

    // --- shot edges --------------------------------------------------------
    CHECK(st.FeedShot(1000000, true) == 1);
    CHECK(st.shots == 1);
    CHECK(st.FeedShot(1001000, true) == 0);   // repeat / second source, same click
    CHECK(st.FeedShot(1005000, true) == 0);   // still within 50 ms dedup
    CHECK(st.FeedShot(1030000, false) == 0);  // release: not a shot
    CHECK(st.FeedShot(1060000, true) == 1);   // new click 60ms after shot 1
    CHECK(st.shots == 2);
    CHECK(st.FeedShot(1070000, false) == 0);
    CHECK(st.FeedShot(1130000, true) == 1);   // re-click 70ms after shot 2
    CHECK(st.shots == 3);

    // --- yellow (body) classification + white-dominant stays unclassified --
    {
        HitVerifyState s2;
        std::vector<unsigned char> g;
        int r2 = -1, y2 = -1, w2 = -1;
        Fill(g, W, H, 0, 0, 0, 0, 0, 0, 0); // all-zero baseline frame
        CHECK(s2.FeedFrame(0, g.data(), W, H, MINC, &r2, &y2, &w2) == 0);
        for (int y = 10; y < 20; ++y)
            for (int x = 10; x < 30; ++x) {
                size_t i = ((size_t)y * W + x) * 4;
                g[i] = 255; g[i + 1] = 200; g[i + 2] = 0; g[i + 3] = 255; // 200 yellow px
            }
        CHECK(s2.FeedFrame(500000, g.data(), W, H, MINC, &r2, &y2, &w2) == 1);
        CHECK(y2 == 200 && r2 == 0 && w2 == 0);
        CHECK(s2.bodyPulses == 1 && s2.headPulses == 0);
        for (int y = 30; y < 38; ++y)
            for (int x = 40; x < 50; ++x) {
                size_t i = ((size_t)y * W + x) * 4;
                g[i] = 255; g[i + 1] = 255; g[i + 2] = 255; g[i + 3] = 255; // 80 white px
            }
        for (int x = 60; x < 65; ++x) {
            size_t i = ((size_t)50 * W + x) * 4;
            g[i] = 255; g[i + 1] = 0; g[i + 2] = 0; g[i + 3] = 255; // 5 red px
        }
        CHECK(s2.FeedFrame(900000, g.data(), W, H, MINC, &r2, &y2, &w2) == 1);
        CHECK(r2 == 5 && y2 == 0 && w2 == 80);
        CHECK(s2.bodyPulses == 1 && s2.headPulses == 0); // white-dominant: unclassified
    }

    // --- reset -------------------------------------------------------------
    st.Reset();
    CHECK(st.frames == 0 && st.shots == 0 && st.pulses == 0 && !st.havePrev);

    if (g_fail == 0) { printf("hitverifytest: ALL PASS\n"); return 0; }
    printf("hitverifytest: %d FAILED\n", g_fail);
    return 1;
}
