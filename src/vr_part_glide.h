#pragma once

#include <algorithm>
#include <cmath>

// How the gun's moving parts (slide, handle, magazine) travel between two places instead of being in the other one a
// frame later. Only maths (no game types): used by hooks.cpp. Times are seconds on a
// clock that stands still between the two eyes (FrameSeconds), so both see the part in the same place.
namespace PartGlide
{
    inline constexpr double kGap = 0.06;      // not drawn for this long: nothing to go on from
    inline constexpr float kActAt = 0.85f;    // share of the hand's stroke where the action cycles (VR::UpdateMagReload)
    inline constexpr float kTugAt = 0.2f;     // the same for a slide held open: a short tug lets it go

    // How far back a slide / handle is for a hand that has pulled it `pull` (0..1) of handStroke. Where the hand has
    // further to go than the part, the part starts with the hand and meets its stop where the action cycles; going with
    // the hand all the way it stood at its stop for the last 2 cm before the click.
    inline float Stroke(float pull, float travel, float handStroke)
    {
        if (!(travel > 0.f))
            return 0.f;
        if (handStroke <= travel * 1.001f)
            return std::clamp(pull * handStroke, 0.f, travel);
        const float x = std::clamp(pull / kActAt, 0.f, 1.f);
        const float start = (std::min)(kActAt * handStroke / travel, 1.5f);   // above 2 it would overshoot
        return travel * (start * x + (1.f - start) * x * x);
    }

    // A part that springs home: with the hand while it is held, and when it is let go (or the action closes) from where
    // it was drawn to its place, faster and faster as a spring drives it.
    struct Home
    {
        double t = -1.0;
        float last = 0.f, from = 0.f, age = 0.f, dur = 0.f;
        // target: where it belongs now (0 = home). sprung: it was let go this draw. travel: a whole way, done in `seconds`.
        float Draw(float target, bool sprung, double now, float travel, float seconds)
        {
            const double gone = now - t;
            if (t < 0.0 || gone < 0.0 || gone > kGap)
            {
                from = 0.f;
                last = target;
                sprung = false;
            }
            const float dt = t < 0.0 ? 0.f : static_cast<float>(std::clamp(gone, 0.0, kGap));
            t = now;
            if (sprung && last > target && travel > 0.f)
            {
                from = last - target;
                age = 0.f;
                dur = seconds * std::sqrt((std::min)(from / travel, 1.f));
            }
            if (from > 0.f)
            {
                age += dt;
                const float k = dur > 1e-4f ? age / dur : 1.f;
                if (k >= 1.f)
                    from = 0.f;
                else
                    target += from * (1.f - k * k);
            }
            last = target;
            return target;
        }
    };

    // 0..1, towards `to` in `seconds` for a whole way; one step per frame.
    struct Share
    {
        double t = -1.0;
        float v = 0.f;
        float Step(double now, float to, float seconds)
        {
            const double gone = now - t;
            const float d = t < 0.0 || gone < 0.0 ? 0.f : static_cast<float>((std::min)(gone, kGap)) / seconds;
            t = now;
            v = v < to ? (std::min)(v + d, to) : (std::max)(v - d, to);
            return v;
        }
        void Reset(double now) { t = now; v = 0.f; }
        float Eased() const { return v * v * (3.f - 2.f * v); }
    };

    // Seconds for a magazine to go home from this far (cm) and this much turned (degrees): 60-140 ms.
    inline float SeatSeconds(float cm, float deg)
    {
        return 0.06f + 0.08f * std::clamp((std::max)(cm / 10.f, deg / 40.f), 0.f, 1.f);
    }
}
