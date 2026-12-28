#pragma once
// Glow smoothing for one light glow seen by two eyes (GlowSmooth, hooks.cpp
// GlowStereoSmooth). No game dependencies: tools/tests/glow_smooth_test.cpp.
#include <algorithm>
#include <cmath>

namespace bmvr
{
    struct GlowSmoothState
    {
        float raw[2] = {};
        double seenMs[2] = { -1e9, -1e9 };
        double zeroSinceMs[2] = { -1.0, -1.0 };   // -1 = not reading 0
        float ema = 0.f;
        double emaMs = 0.0;
    };

    // e = eye index (0 / 1); returns the brightness to draw in that eye.
    inline float GlowSmoothStep(GlowSmoothState& st, bool fresh, int e, float raw, double now, double tauMs, double hideMs)
    {
        const int o = 1 - e;
        // New, or not asked for a while (off screen, reused handle): start from now.
        if (fresh || now - (std::max)(st.seenMs[0], st.seenMs[1]) > 500.0)
        {
            st = GlowSmoothState{};
            st.ema = raw;
            st.emaMs = now;
        }
        // The other eye still draws this glow? Measured against this eye's
        // previous call, not against now: a hitch (menu opening) delays both
        // eyes, and must not count as "the other eye is gone".
        const bool first = st.seenMs[e] < 0.0;
        const double prevMs = first ? now : st.seenMs[e];
        const bool otherActive = st.seenMs[o] >= prevMs - 100.0;
        st.raw[e] = raw;
        st.seenMs[e] = now;
        if (raw > 0.f)
            st.zeroSinceMs[e] = -1.0;
        else if (st.zeroSinceMs[e] < 0.0)
            st.zeroSinceMs[e] = first ? now - hideMs : now;   // new and 0: hidden at once
        const auto hidden = [&](int i) { return st.zeroSinceMs[i] >= 0.0 && now - st.zeroSinceMs[i] >= hideMs; };
        if (hidden(e))
        {
            // Really hidden in this eye: dark now; if the other eye agrees (or
            // is gone), the glow restarts from 0 when it shows again. Otherwise
            // the average is the other eye's: its clock (emaMs) stays alone, or
            // a glow only one eye sees fades in over 10+ s.
            if (hidden(o) || !otherActive)
            {
                st.ema = 0.f;
                st.emaMs = now;
            }
            return 0.f;
        }
        // First sample after a restart, and the other eye does not see it: this
        // eye's own value, not a fade from the other eye's 0.
        if (first && hidden(o))
        {
            st.ema = raw;
            st.emaMs = now;
        }
        float sum = raw;
        int n = 1;
        if (otherActive && !hidden(o))
        {
            sum += st.raw[o];
            ++n;
        }
        const float target = sum / static_cast<float>(n);
        const double dt = now - st.emaMs;
        const float a = tauMs > 0.0 ? static_cast<float>(1.0 - std::exp(-(std::max)(dt, 0.0) / tauMs)) : 1.f;
        st.ema += a * (target - st.ema);
        st.emaMs = now;
        return st.ema;
    }

    // The step as it was before e8254326 (GlowFadeMode 0), only to compare in the
    // headset: "other eye gone" is measured against now, and the eye that does
    // not see the glow moves the shared fade clock too. Keep it unchanged.
    inline float GlowSmoothStepOld(GlowSmoothState& st, bool fresh, int e, float raw, double now, double tauMs, double hideMs)
    {
        const int o = 1 - e;
        if (fresh || now - (std::max)(st.seenMs[0], st.seenMs[1]) > 500.0)
        {
            st = GlowSmoothState{};
            st.ema = raw;
            st.emaMs = now;
        }
        st.raw[e] = raw;
        st.seenMs[e] = now;
        if (raw > 0.f)
            st.zeroSinceMs[e] = -1.0;
        else if (st.zeroSinceMs[e] < 0.0)
            st.zeroSinceMs[e] = now;
        const auto hidden = [&](int i) { return st.zeroSinceMs[i] >= 0.0 && now - st.zeroSinceMs[i] >= hideMs; };
        float out;
        if (hidden(e))
        {
            if (hidden(o) || now - st.seenMs[o] > 100.0)
                st.ema = 0.f;
            out = 0.f;
        }
        else
        {
            float sum = raw;
            int n = 1;
            if (now - st.seenMs[o] <= 100.0 && !hidden(o))
            {
                sum += st.raw[o];
                ++n;
            }
            const float target = sum / static_cast<float>(n);
            const double dt = now - st.emaMs;
            const float a = tauMs > 0.0 ? static_cast<float>(1.0 - std::exp(-(std::max)(dt, 0.0) / tauMs)) : 1.f;
            st.ema += a * (target - st.ema);
            out = st.ema;
        }
        st.emaMs = now;
        return out;
    }
}
