// Flick measurement engine (pure, testable, no Windows dependencies).
//
// Purpose: during a 15-second calibration drill, record the user's fast
// mouse movements (from whichever input path the host actually delivers:
// Raw Input deltas preferred, then window messages, then cursor polls),
// segment them into flicks, and derive conservative per-axis gain
// suggestions from *correction behaviour*:
//   - overshoot: opposite-direction movement after the velocity peak
//   - undershoot: extra same-direction movement after settling
// When hit-marker verification ran (hit_verify.h: red = head, yellow =
// body), the head/body pulse counts GATE whether gains are suggested at
// all in Analyze; the numeric suggestion itself always comes from the
// endpoint-ratio estimator below, never from the colours/lift directly.
// The engine never sees the game screen or targets; it measures hand
// movement statistics only. Suggestions are bounded and require a
// minimum sample count per axis before they differ from neutral.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <vector>

struct FlickSample {
    unsigned long long tUs = 0;
    long dx = 0;
    long dy = 0;
    unsigned char source = 0; // 0=raw, 1=cursor poll, 2=window message
    bool rmb = false;         // right mouse button held (scoped state)
};

struct FlickDirectionStats {
    int count = 0;
    double medianOvershootRatio = 0.0;   // correction distance / flick displacement
    double medianUndershootRatio = 0.0;  // same-direction after settle / displacement
    double medianDurationMs = 0.0;
    double medianPeakSpeed = 0.0;        // counts/sec
};

struct HitColorCounts {
    int head = 0; // red-dominant hit-marker pulses (head hits)
    int body = 0; // yellow-dominant hit-marker pulses (body hits)
};

struct CalibrationSuggestion {
    bool enough = false;
    int confidence = 0; // 0 low, 1 medium, 2 high
    int totalFlicks = 0;
    int usedSamples = 0;
    int usedSource = -1;
    FlickDirectionStats up, down, left, right;
    double suggestedHGain = 1.0;
    double suggestedVGain = 1.0;
    double emuSensMultiplier = 1.0;  // multiply current emulator Sensitivity by this
    double emuRatioMultiplier = 1.0; // multiply current SensitivityRatioY by this
    // Hit-marker colour evidence (HitVerify=1). The VGain suggestion is a
    // simple rule set over these plus the measured aim lift:
    //   body-heavy + short lift        -> raise VGain (aim stops at the chest)
    //   overshoot above the head       -> lower VGain (corrections after up-flicks)
    //   head-heavy + steady            -> hold VGain
    int headHits = 0;
    int bodyHits = 0;
    int aboveCount = 0;     // up-flicks followed by a downward correction (log only)
    double avgLiftPx = 0.0; // mean upward flick travel (input units, log only)
    bool hitEvidence = false;
    int shots = 0; // deduped fire-button edges during the drill (log only)
    // Endpoint-ratio estimator: per qualified flick r = E/P (net travel to
    // the settled endpoint / main travel before correction). The suggested
    // gain multiplier is the median of r per axis -- no fitted coefficients.
    double medianRatioH = 1.0, medianRatioV = 1.0;
    double iqrRatioH = 0.0, iqrRatioV = 0.0;
    int ratiosH = 0, ratiosV = 0;
    bool enoughH = false, enoughV = false; // per-axis gates (drills are often vertical-only)
    int droppedSamples = 0; // inputs silently dropped at the storage cap (logged)
    // Other input-stabilizer proposals from the same sample (log/Apply only).
    bool hasSmooth = false;         double suggestedSmooth = 0.0;
    bool hasDeadzone = false;       int suggestedDeadzone = 0;
    bool hasSpikeClamp = false;     int suggestedSpikeClamp = 0;
    bool hasCursorSnap = false;     int suggestedCursorSnap = 0;
    bool hasCursorResyncMs = false; int suggestedCursorResyncMs = 0;
};

class FlickMeasurer {
public:
    void Clear()
    {
        std::lock_guard<std::mutex> lk(mu_);
        samples_.clear();
        dropped_ = 0;
    }

    void Add(unsigned long long tUs, long dx, long dy, bool rmb, unsigned char source)
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (samples_.size() >= kMaxSamples) { ++dropped_; return; } // bounded storage, counted not silent
        samples_.push_back(FlickSample{tUs, dx, dy, source, rmb});
    }

    int Count() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return (int)samples_.size();
    }

    // hitColors != nullptr means HitVerify ran during the drill: the VGain
    // suggestion then comes from the colour/lift rule set with a simple
    // total-hit-event gate. Omit it for movement-only analysis.
    CalibrationSuggestion Analyze(double curHGain, double curVGain,
                                  const HitColorCounts* hitColors = nullptr) const
    {
        CalibrationSuggestion out;
        out.suggestedHGain = curHGain;
        out.suggestedVGain = curVGain;
        out.emuSensMultiplier = 1.0;
        out.emuRatioMultiplier = 1.0;
        if (hitColors) {
            out.hitEvidence = true;
            out.headHits = hitColors->head;
            out.bodyHits = hitColors->body;
        }

        std::vector<FlickSample> all;
        {
            std::lock_guard<std::mutex> lk(mu_);
            all = samples_;
            out.droppedSamples = dropped_;
        }
        if (all.size() < 50) return out;

        // Pick the dominant source by priority: raw > window > cursor.
        const int prio[3] = {0, 2, 1};
        std::vector<FlickSample> s;
        int usedSource = -1;
        for (int pi = 0; pi < 3; ++pi) {
            std::vector<FlickSample> cand;
            cand.reserve(all.size());
            for (const auto& x : all) if (x.source == prio[pi]) cand.push_back(x);
            if (cand.size() >= 100) { s = std::move(cand); usedSource = prio[pi]; break; }
            if (usedSource < 0 && !cand.empty() && pi == 2) { s = std::move(cand); usedSource = prio[pi]; }
        }
        if (s.empty()) return out;
        std::stable_sort(s.begin(), s.end(),
                         [](const FlickSample& a, const FlickSample& b) { return a.tUs < b.tUs; });
        out.usedSource = usedSource;
        out.usedSamples = (int)s.size();

        // --- bin into 2 ms buckets -------------------------------------------
        struct Bin { unsigned long long tUs; double dx, dy; bool rmb; };
        std::vector<Bin> bins;
        bins.reserve(s.size());
        for (const auto& x : s) {
            unsigned long long key = x.tUs / 2000ULL;
            if (!bins.empty() && bins.back().tUs == key * 2000ULL) {
                bins.back().dx += (double)x.dx;
                bins.back().dy += (double)x.dy;
                bins.back().rmb = bins.back().rmb || x.rmb;
            } else {
                bins.push_back(Bin{key * 2000ULL, (double)x.dx, (double)x.dy, x.rmb});
            }
        }
        if (bins.size() < 20) return out;

        // --- speeds and adaptive threshold -----------------------------------
        std::vector<double> speeds(bins.size(), 0.0);
        for (size_t i = 1; i < bins.size(); ++i) {
            double dt = (double)(bins[i].tUs - bins[i - 1].tUs) / 1e6;
            if (dt < 0.0005) dt = 0.0005;
            speeds[i] = std::hypot(bins[i].dx, bins[i].dy) / dt;
        }
        std::vector<double> sortedSpeeds = speeds;
        std::sort(sortedSpeeds.begin(), sortedSpeeds.end());
        double p90 = sortedSpeeds[(size_t)(sortedSpeeds.size() * 0.9)];
        const double thr = std::max(200.0, 0.22 * p90);
        if (p90 < 50.0) return out; // essentially no fast movement recorded

        struct Flick {
            int dir; // 0=up 1=down 2=left 3=right
            double disp = 0.0, over = 0.0, under = 0.0, durMs = 0.0, peak = 0.0;
            bool rmb = false;
            double mainTravel = 0.0; // same-direction travel before correction (P)
            double endRatio = 1.0;   // E/P: net settled travel / main travel
            bool ratioOk = false;
            unsigned long long tStartUs = 0, tEndUs = 0; // segment span (diagnostics)
        };
        std::vector<Flick> flicks;

        size_t i = 0;
        while (i < bins.size()) {
            if (speeds[i] <= thr) { ++i; continue; }
            // segment start; extend while fast, merging gaps <= 30 ms
            size_t start = i;
            size_t peakIdx = i;
            double peak = speeds[i];
            size_t j = i;
            size_t gap = 0;
            size_t lastFast = i;
            while (j < bins.size()) {
                if (speeds[j] > thr) {
                    gap = 0;
                    lastFast = j;
                    if (speeds[j] > peak) { peak = speeds[j]; peakIdx = j; }
                    ++j;
                } else {
                    if (++gap > 15) break; // 30 ms of slow bins ends flick
                    ++j;
                }
            }
            size_t end = lastFast + 1; // last fast bin exclusive (tail-safe)
            if (end <= start) { i = j > i ? j : i + 1; continue; }

            double tx = 0, ty = 0;
            bool rmb = false;
            for (size_t k = start; k < end; ++k) { tx += bins[k].dx; ty += bins[k].dy; rmb = rmb || bins[k].rmb; }
            double durMs = bins[end - 1].tUs >= bins[start].tUs
                               ? (double)(bins[end - 1].tUs - bins[start].tUs) / 1000.0 + 2.0 : 0.0;
            double mag = std::hypot(tx, ty);
            if (mag >= 25.0 && durMs >= 20.0 && durMs <= 900.0 && peak >= thr) {
                Flick f;
                double ux = tx / mag, uy = ty / mag;
                f.dir = (std::fabs(tx) >= std::fabs(ty)) ? (tx > 0 ? 3 : 2) : (ty < 0 ? 0 : 1);
                f.durMs = durMs; f.peak = peak; f.rmb = rmb;
                f.tStartUs = bins[start].tUs;
                f.tEndUs = bins[end - 1].tUs;
                // Main travel = projection accumulated up to the velocity
                // peak (before any correction reverses it); net total would
                // understate overshoot when correction cancels travel.
                double dispToPeak = 0.0;
                for (size_t k = start; k <= peakIdx && k < end; ++k)
                    dispToPeak += bins[k].dx * ux + bins[k].dy * uy;
                if (dispToPeak < 25.0) dispToPeak = mag;
                f.disp = dispToPeak;
                // Peak-independent endpoint totals over the whole segment:
                // P = all same-direction travel, E_seg = net signed travel.
                // (Peak-based P read r=1.000 on every real drill: corrections
                // after a late peak were never counted.)
                double segPos = 0.0, segNet = 0.0;
                for (size_t k = start; k < end; ++k) {
                    double proj = bins[k].dx * ux + bins[k].dy * uy;
                    segNet += proj;
                    if (proj > 0) segPos += proj;
                }
                // Overshoot: opposite movement after the peak, within the
                // segment and in one post-segment run started within 250 ms
                // after a >=40 ms quiet gap (consumed, not a new flick).
                double corr = 0.0;
                double posAfterPeak = 0.0;
                for (size_t k = peakIdx + 1; k < end; ++k) {
                    double proj = bins[k].dx * ux + bins[k].dy * uy;
                    if (proj < 0) corr += -proj;
                    else posAfterPeak += proj;
                }
                // First fast run within 250 ms after segment end may be the
                // endpoint correction. It is consumed only if it runs
                // OPPOSITE to the flick (a correction needs no quiet gap --
                // spray rarely goes quiet for 40ms, the old gate linked
                // almost nothing and read r=1.0) or follows a >=40 ms quiet
                // gap (undershoot extension). A same-direction run without
                // quiet is the next intentional flick: never consume it.
                double under = 0.0;
                double postSigned = 0.0;
                size_t resume = end;
                {
                    size_t k = end;
                    while (k < bins.size()) {
                        double sinceEndMs = (double)(bins[k].tUs - bins[end - 1].tUs) / 1000.0;
                        if (sinceEndMs > 250.0) break;
                        if (speeds[k] <= thr) { ++k; continue; }
                        double rtx = 0.0, rty = 0.0;
                        while (k < bins.size() && speeds[k] > thr) {
                            rtx += bins[k].dx; rty += bins[k].dy; ++k;
                        }
                        double rproj = rtx * ux + rty * uy;
                        // Same-direction consumption is capped at 60% of the
                        // main travel: a full-size fast run after a short
                        // pause is the NEXT intentional flick (rapid drill
                        // cadence), not an undershoot extension. Genuine
                        // settle-corrections are partial by nature.
                        if (rproj < 0 || (sinceEndMs >= 40.0 && rproj <= 0.6 * segPos)) {
                            if (rproj < 0) corr += -rproj; else under += rproj;
                            postSigned = rproj;
                            resume = k;
                        }
                        break;
                    }
                }
                f.over = (dispToPeak > 0) ? corr / dispToPeak : 0.0;
                f.under = (dispToPeak > 0) ? under / dispToPeak : 0.0;
                // Endpoint ratio: P = same-direction travel over the whole
                // segment; E = net segment travel plus the linked post run.
                // r = E/P is the exact gain multiplier that would have
                // landed this flick in one motion (linear hand->screen
                // mapping cancels out).
                (void)posAfterPeak;
                f.mainTravel = segPos;
                {
                    double netTravel = segNet + postSigned;
                    f.endRatio = (f.mainTravel > 0) ? netTravel / f.mainTravel : 1.0;
                    f.ratioOk = (f.mainTravel >= 25.0) && std::isfinite(f.endRatio) &&
                                f.endRatio >= 0.4 && f.endRatio <= 1.7;
                }
                flicks.push_back(f);
                i = (resume > end) ? resume : (j > i ? j : i + 1);
                continue;
            }
            i = j > i ? j : i + 1;
        }

        if (flicks.empty()) return out;
        out.totalFlicks = (int)flicks.size();

        auto medianOf = [](std::vector<double> v) {
            if (v.empty()) return 0.0;
            std::sort(v.begin(), v.end());
            size_t n = v.size();
            return (n % 2) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
        };
        auto fillStats = [&](FlickDirectionStats& d, const std::vector<const Flick*>& fs) {
            d.count = (int)fs.size();
            if (fs.empty()) return;
            std::vector<double> ov, un, du, pk;
            for (auto* f : fs) { ov.push_back(f->over); un.push_back(f->under); du.push_back(f->durMs); pk.push_back(f->peak); }
            d.medianOvershootRatio = medianOf(ov);
            d.medianUndershootRatio = medianOf(un);
            d.medianDurationMs = medianOf(du);
            d.medianPeakSpeed = medianOf(pk);
        };
        std::vector<const Flick*> up, dn, lf, rt;
        for (auto& f : flicks) {
            if (f.dir == 0) up.push_back(&f);
            else if (f.dir == 1) dn.push_back(&f);
            else if (f.dir == 2) lf.push_back(&f);
            else rt.push_back(&f);
        }
        fillStats(out.up, up); fillStats(out.down, dn);
        fillStats(out.left, lf); fillStats(out.right, rt);

        // --- aim lift: how far the hand throws the aim upward, and how often
        // it then comes back down (i.e. the crosshair went above the head).
        {
            double liftSum = 0.0;
            for (auto* f : up) {
                liftSum += f->mainTravel;
                if (f->ratioOk && f->endRatio < 0.90) ++out.aboveCount;
            }
            out.avgLiftPx = up.empty() ? 0.0 : liftSum / (double)up.size();
        }

        // --- Endpoint-ratio estimator (the only gain computation) ----------
        // r_i = E_i/P_i per qualified flick; suggested multiplier = median(r)
        // per axis. Hit-marker colours/lift are diagnostics only and never
        // enter the value. Acceptance is statistical: enough ratios per axis
        // and a tight spread (IQR), otherwise no suggestion is produced.
        auto pctOf = [](std::vector<double> v, double p) {
            if (v.empty()) return 0.0;
            std::sort(v.begin(), v.end());
            double idx = p * (double)(v.size() - 1);
            size_t lo = (size_t)idx;
            size_t hi = (lo + 1 < v.size()) ? lo + 1 : lo;
            double frac = idx - (double)lo;
            return v[lo] * (1.0 - frac) + v[hi] * frac;
        };
        std::vector<double> ratiosH, ratiosV;
        for (const auto& f : flicks) {
            if (!f.ratioOk) continue;
            if (f.dir == 2 || f.dir == 3) ratiosH.push_back(f.endRatio);
            else ratiosV.push_back(f.endRatio);
        }
        out.ratiosH = (int)ratiosH.size();
        out.ratiosV = (int)ratiosV.size();
        out.medianRatioH = ratiosH.empty() ? 1.0 : medianOf(ratiosH);
        out.medianRatioV = ratiosV.empty() ? 1.0 : medianOf(ratiosV);
        out.iqrRatioH = ratiosH.empty() ? 0.0 : pctOf(ratiosH, 0.75) - pctOf(ratiosH, 0.25);
        out.iqrRatioV = ratiosV.empty() ? 0.0 : pctOf(ratiosV, 0.75) - pctOf(ratiosV, 0.25);
        auto confFrom = [](int n, double iqr) {
            if (n >= 16 && iqr <= 0.08) return 2;
            if (n >= 8 && iqr <= 0.14) return 1;
            return 0;
        };
        const int confH = confFrom(out.ratiosH, out.iqrRatioH);
        const int confV = confFrom(out.ratiosV, out.iqrRatioV);

        // Per-axis independent gates: real drills are often vertical-only
        // (nH=0 in the field logs while nV>=10) -- one axis must not veto
        // the other. An axis without enough evidence keeps multiplier 1.0.
        const int hitEvents = out.headHits + out.bodyHits;
        bool enoughH = (out.ratiosH >= 8 && out.iqrRatioH <= 0.20 &&
                        out.medianRatioH >= 0.6 && out.medianRatioH <= 1.5);
        bool enoughV = (out.ratiosV >= 8 && out.iqrRatioV <= 0.20 &&
                        out.medianRatioV >= 0.6 && out.medianRatioV <= 1.5);
        if (out.hitEvidence) {
            enoughH = enoughH && (hitEvents >= 12) && (confH >= 1);
            enoughV = enoughV && (hitEvents >= 12) && (out.up.count >= 6) && (confV >= 1);
        }
        out.enoughH = enoughH;
        out.enoughV = enoughV;
        out.enough = enoughH || enoughV;
        out.confidence = (enoughH && enoughV) ? std::min(confH, confV)
                                              : (enoughH ? confH : confV);

        const double adjH = enoughH ? out.medianRatioH : 1.0;
        const double adjV = enoughV ? out.medianRatioV : 1.0;
        out.suggestedHGain = clampGain(curHGain * adjH);
        out.suggestedVGain = clampGain(curVGain * adjV);
        out.emuSensMultiplier = clampd(adjH, 0.5, 1.5);
        out.emuRatioMultiplier = clampd(adjV / (adjH != 0.0 ? adjH : 1.0), 0.5, 1.5);

        // --- Other stabilizer proposals from the same sample ---------------
        // Dwell = near-still runs (per-bin displacement <=2 counts) lasting
        // >=200 ms. The old relative-speed definition admitted deceleration
        // tails, saturating Smooth at 0.95 / Deadzone at 10 in the field.
        // Hard safety caps below (Smooth<=0.25, Deadzone<=3, Spike>=200 or
        // none, Resync 300..1000) bound every proposal regardless of input.
        {
            std::vector<double> dwellAbs, dwellSigned, dwellDurMs;
            size_t runStart = 0;
            bool inRun = false;
            auto flushRun = [&](size_t last) {
                if (!inRun || last < runStart) return;
                double dur = (double)(bins[last].tUs - bins[runStart].tUs) / 1000.0 + 2.0;
                if (dur < 200.0) return;
                dwellDurMs.push_back(dur);
                for (size_t k = runStart; k <= last; ++k) {
                    dwellAbs.push_back(std::fabs(bins[k].dx));
                    dwellAbs.push_back(std::fabs(bins[k].dy));
                    dwellSigned.push_back(bins[k].dx);
                    dwellSigned.push_back(bins[k].dy);
                }
            };
            for (size_t k = 0; k < bins.size(); ++k) {
                bool still = (std::fabs(bins[k].dx) + std::fabs(bins[k].dy)) <= 2.0;
                if (still) {
                    if (!inRun) { inRun = true; runStart = k; }
                } else if (inRun) {
                    flushRun(k - 1);
                    inRun = false;
                }
            }
            if (inRun && !bins.empty()) flushRun(bins.size() - 1);

            if (dwellAbs.size() >= 200) {
                double p95 = pctOf(dwellAbs, 0.95);
                int dz = (int)std::ceil(p95);
                if (dz < 0) dz = 0;
                if (dz > 3) dz = 3; // safety cap: larger deadzones feel sticky/choppy
                out.suggestedDeadzone = dz;
                out.hasDeadzone = true;

                // EMA y = a*y + (1-a)*x: white-noise var ratio = (1-a)/(1+a).
                // Solve a for residual std target 0.5 counts.
                double mean = 0.0;
                for (double v : dwellSigned) mean += v;
                mean /= (double)dwellSigned.size();
                double var = 0.0;
                for (double v : dwellSigned) var += (v - mean) * (v - mean);
                var /= (double)dwellSigned.size();
                const double t2 = 0.25; // (0.5 counts)^2
                double a = (var > t2) ? (var - t2) / (var + t2) : 0.0;
                a = clampd(a, 0.0, 0.25); // safety cap: 0.95 EMA feels like dragging through mud
                out.suggestedSmooth = std::round(a * 100.0) / 100.0;
                out.hasSmooth = true;
            }
            if (dwellDurMs.size() >= 3) {
                double med = medianOf(dwellDurMs);
                long v = std::lround(med * 2.0);
                if (v < 300) v = 300;
                if (v > 1000) v = 1000;
                out.suggestedCursorResyncMs = (int)v;
                out.hasCursorResyncMs = true;
            }
        }
        // Spike clamp: threshold above the legitimate fast-flick deltas of
        // the dominant source (per-axis |delta|, 99.5th percentile x2).
        {
            std::vector<double> mags;
            mags.reserve(s.size() * 2);
            for (const auto& x : s) {
                mags.push_back(std::fabs((double)x.dx));
                mags.push_back(std::fabs((double)x.dy));
            }
            if (mags.size() >= 500) {
                double p = pctOf(mags, 0.995);
                long v = (long)std::ceil(p * 2.0);
                // Floor 200: estimates below that would clip legitimate fast
                // flicks (field failure proposed 78) -- propose nothing then.
                if (v >= 200) {
                    if (v > 4096) v = 4096;
                    out.suggestedSpikeClamp = (int)v;
                    out.hasSpikeClamp = true;
                }
            }
        }
        // Cursor snap: 99th percentile cursor-poll jump x1.5 (same units the
        // position filter compares against its snap threshold).
        {
            std::vector<FlickSample> cur;
            for (const auto& x : all) if (x.source == 1) cur.push_back(x);
            std::stable_sort(cur.begin(), cur.end(),
                             [](const FlickSample& a, const FlickSample& b) { return a.tUs < b.tUs; });
            std::vector<double> jumps;
            for (size_t k = 1; k < cur.size(); ++k) {
                if (cur[k].tUs - cur[k - 1].tUs > 50000ULL) continue;
                // cursor samples are fed as per-poll deltas already
                jumps.push_back(std::hypot((double)cur[k].dx, (double)cur[k].dy));
            }
            if (jumps.size() >= 200) {
                double p = pctOf(jumps, 0.99);
                long v = (long)std::ceil(p * 1.5);
                if (v < 100) v = 100;
                if (v > 8192) v = 8192;
                out.suggestedCursorSnap = (int)v;
                out.hasCursorSnap = true;
            }
        }

        if (!out.enough) {
            // Not enough precise evidence: keep current values, no invention.
            out.suggestedHGain = curHGain;
            out.suggestedVGain = curVGain;
            out.suggestedSmooth = 0.0;
            out.suggestedDeadzone = 0;
            out.suggestedSpikeClamp = 0;
            out.suggestedCursorSnap = 0;
            out.suggestedCursorResyncMs = 0;
            out.hasSmooth = out.hasDeadzone = out.hasSpikeClamp = false;
            out.hasCursorSnap = out.hasCursorResyncMs = false;
            out.emuSensMultiplier = 1.0;
            out.emuRatioMultiplier = 1.0;
        }
        return out;
    }

private:
    static double clampd(double v, double lo, double hi) { if (!std::isfinite(v)) return lo; return v < lo ? lo : (v > hi ? hi : v); }
    static double clampGain(double v) { if (!std::isfinite(v)) return 1.0; return clampd(v, 0.7, 1.3); }
    static const size_t kMaxSamples = 30000;
    mutable std::mutex mu_;
    std::vector<FlickSample> samples_;
    int dropped_ = 0; // guarded by mu_; copied into the suggestion at Analyze
};
