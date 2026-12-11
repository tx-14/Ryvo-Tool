// Phase 0 hit verification: counts shot edges and center-ROI hit pulses so
// real hit-marker evidence can be compared with the user's manual counts.
// Pure logic, no Win32/GL dependencies, unit-tested by
// test/hitverifytest.cpp. Counters are logged, and the head/body pulse
// counts additionally GATE the flick analyzer's VGain suggestion (see
// flick_measure.h Analyze); they never alter rendering or input directly.
//
// A "pulse" is a sampled frame where many NEW saturated-red (head marker),
// yellow/orange (body marker) or bright-white pixels appear compared with
// the previous sampled frame. Successive frames of the same marker are not
// new, so a persistent marker counts once; a second marker appearing later
// counts again (raw), while pulses closer than kPulseDedupUs are merged
// (dedup) to absorb marker pop-in animation. Each NEW deduped pulse is
// classified head (red-dominant) or body (yellow-dominant) for the
// colour-based VGain suggestion; white-only markers stay unclassified.
#pragma once

#include <vector>
#include <cstring>

struct HitVerifyState {
    std::vector<unsigned char> prev; // previous ROI sample (RGBA quads)
    bool havePrev = false;

    unsigned long long frames = 0;       // ROI samples analyzed
    unsigned long long pulses = 0;       // threshold crossings (raw)
    unsigned long long pulsesDedup = 0;  // merged pulses (>= kPulseDedupUs apart)
    unsigned long long redPx = 0;        // summed new red pixels (head marker)
    unsigned long long yellowPx = 0;     // summed new yellow pixels (body marker)
    unsigned long long whitePx = 0;      // summed new white pixels
    unsigned long long headPulses = 0;   // deduped pulses dominated by red
    unsigned long long bodyPulses = 0;   // deduped pulses dominated by yellow
    unsigned long long shots = 0;        // deduped fire-button rising edges

    unsigned long long lastPulseUs = 0;
    unsigned long long lastShotUs = 0;
    bool shotDown = false;

    enum : unsigned long long {
        kShotDedupUs  = 50000ULL,   // 50 ms: same click seen by several sources
        kPulseDedupUs = 200000ULL   // 200 ms: marker pop-in animation
    };

    void Reset() {
        prev.clear();
        havePrev = false;
        frames = pulses = pulsesDedup = redPx = yellowPx = whitePx = shots = 0;
        headPulses = bodyPulses = 0;
        lastPulseUs = lastShotUs = 0;
        shotDown = false;
    }

    // One ROI sample: px = w*h RGBA byte quads. The first sample of a size is
    // a baseline (never a pulse). Returns 1 when this sample opens a NEW
    // deduped pulse; *outRed/*outWhite then carry the new-pixel counts.
    int FeedFrame(unsigned long long tUs, const unsigned char* px, int w, int h,
                  int minCount, int* outRed, int* outYellow, int* outWhite) {
        if (outRed)   *outRed = 0;
        if (outYellow) *outYellow = 0;
        if (outWhite) *outWhite = 0;
        if (!px || w <= 0 || h <= 0) return 0;

        const size_t n = (size_t)w * (size_t)h * 4;
        if (!havePrev || prev.size() != n) {
            prev.assign(n, 0);
            havePrev = true;
            if (n) memcpy(prev.data(), px, n); // baseline: no pulse on frame 1
            ++frames;
            return 0;
        }

        const unsigned char* pr = prev.data();
        int newRed = 0, newYellow = 0, newWhite = 0;
        for (size_t i = 0; i < n; i += 4) {
            // glReadPixels(GL_RGBA) delivers R,G,B,A byte order.
            const int r = px[i], g = px[i + 1], b = px[i + 2];
            const int rr = pr[i], pg = pr[i + 1], pb = pr[i + 2];
            // Saturated red: red channel dominates both others by a wide margin.
            const bool red  = (r >= 130 && r >= g * 2 + 40 && r >= b * 2 + 40 && r - g >= 50);
            // Yellow/orange: green and red both high, blue crushed. Disjoint
            // from the red test (yellow needs g >= 2r/3, red needs g <= (r-40)/2).
            const bool yel  = (r >= 165 && g >= 125 && b <= 130 && r - b >= 60 && g - b >= 35 && g * 3 >= r * 2);
            const bool wht  = (r >= 205 && g >= 205 && b >= 205);
            const bool pred = (rr >= 130 && rr >= pg * 2 + 40 && rr >= pb * 2 + 40 && rr - pg >= 50);
            const bool pyel = (rr >= 165 && pg >= 125 && pb <= 130 && rr - pb >= 60 && pg - pb >= 35 && pg * 3 >= rr * 2);
            const bool pwht = (rr >= 205 && pg >= 205 && pb >= 205);
            if (red  && !pred) ++newRed;
            if (yel  && !pyel) ++newYellow;
            if (wht  && !pwht) ++newWhite;
        }
        memcpy(prev.data(), px, n);
        ++frames;
        redPx    += (unsigned long long)newRed;
        yellowPx += (unsigned long long)newYellow;
        whitePx  += (unsigned long long)newWhite;

        const int total = newRed + newYellow + newWhite;
        if (total < minCount || total <= 0) return 0;
        ++pulses;
        if (lastPulseUs && tUs - lastPulseUs < kPulseDedupUs) return 0;
        lastPulseUs = tUs;
        ++pulsesDedup;
        // Head/body classification of a NEW marker: red-dominant = head hit,
        // yellow-dominant = body hit. White-dominant pulses stay unclassified
        // and only feed the raw counters.
        if (newRed > 0 && newRed >= newYellow && newRed >= newWhite) ++headPulses;
        else if (newYellow > 0 && newYellow > newRed && newYellow >= newWhite) ++bodyPulses;
        if (outRed)   *outRed = newRed;
        if (outYellow) *outYellow = newYellow;
        if (outWhite) *outWhite = newWhite;
        return 1;
    }

    // Mouse fire-button (left) state from ANY input source. A rising edge
    // counts one shot; repeats from other sources inside kShotDedupUs are
    // merged. Returns 1 when a shot was counted.
    int FeedShot(unsigned long long tUs, bool down) {
        if (down == shotDown) return 0;
        shotDown = down;
        if (!down) return 0;
        if (lastShotUs && tUs - lastShotUs < kShotDedupUs) return 0;
        lastShotUs = tUs;
        ++shots;
        return 1;
    }
};
