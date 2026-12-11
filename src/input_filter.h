// Mouse delta stabilizer (pure, testable, no Windows dependencies).
//
// IMPORTANT SCOPE:
//   * Symmetric horizontal/vertical delta filtering plus optional static
//     per-axis calibration gains (user-set, default neutral 1.0).
//   * No target logic, no auto-aim, no recoil compensation, no Y-only tricks.
//   * When cfg.enabled == false the delta is returned untouched.
//
// Filter order: axis gain -> spike clamp -> deadzone -> smoothing.
//   * EMA smoothing removes high-frequency jitter; steady motion is preserved;
//     quickly changing motion incurs a brief smoothing lag.
//   * Optional dtMs makes the EMA time-weighted (a^(dt/16.7ms)) so smoothing
//     is consistent across polling rates; dtMs==0 keeps legacy per-event EMA.
//   * gainX/gainY are static per-axis calibration gains (1.0 = neutral),
//     applied to the delta before clamp/deadzone/smoothing.

#pragma once

#include <cmath>

struct InputFilterCfg {
    bool  enabled    = false;
    int   deadzone   = 0;      // counts; per-axis |delta| <= deadzone -> 0
    float smooth     = 0.0f;   // 0.0 = off, up to 0.95 (higher = smoother + laggier)
    int   spikeClamp = 0;      // 0 = off; per-axis delta clamped to +/- this
    float gainX      = 1.0f;   // horizontal calibration gain
    float gainY      = 1.0f;   // vertical calibration gain
};

struct InputFilterState {
    float fx = 0.0f;           // internal EMA state (x)
    float fy = 0.0f;           // internal EMA state (y)
    float resX = 0.0f;         // sub-deadzone residual accumulator (x)
    float resY = 0.0f;         // sub-deadzone residual accumulator (y)
};

inline long IF_Round(float v)
{
    return (long)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

// Returns true when the delta was modified.
inline bool FilterDelta(const InputFilterCfg& cfg, InputFilterState& st,
                        long& dx, long& dy,
                        bool* clamped = nullptr, bool* zeroed = nullptr,
                        unsigned long dtMs = 0)
{
    if (clamped) *clamped = false;
    if (zeroed)  *zeroed  = false;
    if (!cfg.enabled) { st.resX = 0.0f; st.resY = 0.0f; return false; }

    const long ox = dx;
    const long oy = dy;

    // 0) per-axis calibration gains (guarded: invalid/non-finite -> neutral)
    {
        const float gx = (cfg.gainX > 0.0f && std::isfinite(cfg.gainX)) ? cfg.gainX : 1.0f;
        const float gy = (cfg.gainY > 0.0f && std::isfinite(cfg.gainY)) ? cfg.gainY : 1.0f;
        if (gx != 1.0f) dx = IF_Round((float)dx * gx);
        if (gy != 1.0f) dy = IF_Round((float)dy * gy);
    }

    // 1) spike clamp
    if (cfg.spikeClamp > 0) {
        if (dx >  cfg.spikeClamp) { dx =  cfg.spikeClamp; if (clamped) *clamped = true; }
        if (dx < -cfg.spikeClamp) { dx = -cfg.spikeClamp; if (clamped) *clamped = true; }
        if (dy >  cfg.spikeClamp) { dy =  cfg.spikeClamp; if (clamped) *clamped = true; }
        if (dy < -cfg.spikeClamp) { dy = -cfg.spikeClamp; if (clamped) *clamped = true; }
    }

    // 2) deadzone with residual carry (lossless slow motion).
    //    Sub-threshold movement ACCUMULATES instead of being discarded:
    //    a steady +1/event creep still adds up (emitted in bursts once the
    //    accumulator exceeds the deadzone), while alternating +/-1 jitter
    //    cancels inside the accumulator and stays suppressed. The old
    //    hard-zero discarded ~1/3 of all raw events (every +/-1 count) and
    //    made slow aim feel sticky/dead. A residual from an isolated
    //    micro-tap flushes into the next same-direction movement.
    if (cfg.deadzone > 0) {
        st.resX += (float)dx;
        st.resY += (float)dy;
        if (std::fabs(st.resX) <= (float)cfg.deadzone) {
            if (dx != 0 && zeroed) *zeroed = true;
            dx = 0;
        } else {
            dx = IF_Round(st.resX);
            st.resX = 0.0f;
        }
        if (std::fabs(st.resY) <= (float)cfg.deadzone) {
            if (dy != 0 && zeroed) *zeroed = true;
            dy = 0;
        } else {
            dy = IF_Round(st.resY);
            st.resY = 0.0f;
        }
    }

    // 3) exponential smoothing (EMA); steady motion preserved, brief lag.
    //    dtMs>0 makes it time-weighted: a_eff = a^(dt/16.6667ms).
    if (cfg.smooth > 0.0f && std::isfinite(cfg.smooth)) {
        float a = cfg.smooth;
        if (a > 0.95f) a = 0.95f; // contract cap: a>=1 freezes/unstabilizes the EMA
        if (dtMs > 0 && a > 0.0f && a < 1.0f)
            a = (float)std::pow((double)a, (double)dtMs / 16.6667);
        st.fx = a * st.fx + (1.0f - a) * (float)dx;
        st.fy = a * st.fy + (1.0f - a) * (float)dy;

        dx = IF_Round(st.fx);
        dy = IF_Round(st.fy);
    }

    return (dx != ox) || (dy != oy);
}

// ---- position (absolute) filtering for polled cursor positions ------------
// Some hosts (e.g. Qt's qwindows platform plugin used by BlueStacks) poll
// GetCursorPos instead of delivering raw deltas. Filtering positions works by
// filtering successive position *deltas* and integrating them, which keeps the
// reported position continuous while removing jitter:
//
//   * rawDelta == 0 polls are NOT new input: reported position is kept as-is
//     and the EMA is not advanced (no phantom creep on duplicate polls).
//   * a jump larger than snapPx (teleport / pointer-lock warp to center) or a
//     long idle gap snaps reported == raw and resets the EMA, so the filter
//     never lags permanently behind the real cursor (UI stays aligned).
enum PosFilterResult { PF_PASS = 0, PF_FILTERED = 1, PF_SNAPPED = 2 };

struct PosFilterState {
    long lastRawX = 0;
    long lastRawY = 0;
    long lastRepX = 0;
    long lastRepY = 0;
    bool init = false;
    unsigned long lastTickMs = 0;
    InputFilterState ema;
};

inline int FilterPosition(const InputFilterCfg& cfg, PosFilterState& st,
                          long rawX, long rawY, long& outX, long& outY,
                          unsigned long nowMs, int snapPx, int resyncMs)
{
    outX = rawX;
    outY = rawY;

    if (!cfg.enabled) {
        st.lastRawX = rawX; st.lastRawY = rawY;
        st.lastRepX = rawX; st.lastRepY = rawY;
        st.init = true; st.lastTickMs = nowMs;
        return PF_PASS;
    }

    if (!st.init) {
        st.lastRawX = rawX; st.lastRawY = rawY;
        st.lastRepX = rawX; st.lastRepY = rawY;
        st.init = true; st.lastTickMs = nowMs;
        st.ema.fx = 0.0f; st.ema.fy = 0.0f; st.ema.resX = 0.0f; st.ema.resY = 0.0f;
        return PF_PASS;
    }

    const long dxr = rawX - st.lastRawX;
    const long dyr = rawY - st.lastRawY;

    // duplicate poll of the same position: keep reported, do not advance EMA
    if (dxr == 0 && dyr == 0) {
        outX = st.lastRepX;
        outY = st.lastRepY;
        st.lastTickMs = nowMs;
        return (outX != rawX || outY != rawY) ? PF_FILTERED : PF_PASS;
    }

    const bool idleGap = (resyncMs > 0) && (nowMs - st.lastTickMs > (unsigned long)resyncMs);
    const bool jump = (snapPx > 0) &&
        (dxr > snapPx || dxr < -snapPx || dyr > snapPx || dyr < -snapPx);

    if (idleGap || jump) {
        st.lastRawX = rawX; st.lastRawY = rawY;
        st.lastRepX = rawX; st.lastRepY = rawY;
        st.lastTickMs = nowMs;
        st.ema.fx = 0.0f; st.ema.fy = 0.0f; st.ema.resX = 0.0f; st.ema.resY = 0.0f;
        return PF_SNAPPED;
    }

    // Cumulative drift guard: micro-steps eaten by the deadzone can lag the
    // reported position behind the real cursor without bound; snap resyncs.
    if (snapPx > 0) {
        const long errX = rawX - st.lastRepX;
        const long errY = rawY - st.lastRepY;
        const long aeX = errX < 0 ? -errX : errX;
        const long aeY = errY < 0 ? -errY : errY;
        if (aeX > snapPx || aeY > snapPx) {
            st.lastRawX = rawX; st.lastRawY = rawY;
            st.lastRepX = rawX; st.lastRepY = rawY;
            st.lastTickMs = nowMs;
            st.ema.fx = 0.0f; st.ema.fy = 0.0f; st.ema.resX = 0.0f; st.ema.resY = 0.0f;
            return PF_SNAPPED;
        }
    }

    long dxf = dxr;
    long dyf = dyr;
    const unsigned long dtMs = nowMs - st.lastTickMs;
    FilterDelta(cfg, st.ema, dxf, dyf, nullptr, nullptr, dtMs);

    outX = st.lastRepX + dxf;
    outY = st.lastRepY + dyf;

    st.lastRawX = rawX; st.lastRawY = rawY;
    st.lastRepX = outX; st.lastRepY = outY;
    st.lastTickMs = nowMs;

    return (outX != rawX || outY != rawY) ? PF_FILTERED : PF_PASS;
}
