#pragma once
#include <algorithm>
#include <cmath>

// Virtual stock (VirtualStock, developer row, off by default): with two hands on a long
// gun the aim runs from a stock point behind the gun hand to the support hand, instead of
// from hand to hand. That line is about twice as long and the gun hand's shake is filtered
// out of it.
//
// The stock point is not a guessed shoulder: it starts where the gun's own butt is and
// follows it, slowly while the difference is small (shake) and dragged along at once past
// a leash. So the aim never differs from the hands' own by more than about
// leash / (stock + hand distance), and settles on it when they hold still.
// Positions are relative to the neck, so a step or a lean takes the stock point along.
namespace bmvr::stock
{
    constexpr float kLengthM = 0.30f;    // gun hand to butt
    constexpr float kNearM = 0.30f;      // butt this close to the shoulders: full effect
    constexpr float kFarM = 0.42f;       // none from here (gun at the hip)
    constexpr float kFadeSec = 0.25f;

    struct Tuning { float followSec, leashM; };
    inline Tuning ForLevel(int level)
    {
        return level >= 2 ? Tuning{ 0.50f, 0.030f } : Tuning{ 0.25f, 0.015f };
    }

    template <class V>
    struct Filter
    {
        V anchor{};          // relative to the neck, metres or units (see scale)
        float weight = 0.f;
        bool valid = false;

        void Reset() { valid = false; weight = 0.f; }

        // butt: where the hands put the butt now, relative to the neck. scale: units per
        // metre. Returns the stock point, relative to the neck.
        V Step(const V& butt, float dt, float scale, const Tuning& t, float wantWeight)
        {
            if (!valid || dt <= 0.f || dt > 0.1f)
            {
                anchor = butt;
                weight = valid ? weight : 0.f;
                valid = true;
                return anchor;
            }
            anchor = anchor + (butt - anchor) * (1.f - std::exp(-dt / t.followSec));
            const V gap = anchor - butt;
            const float len = std::sqrt(gap.x * gap.x + gap.y * gap.y + gap.z * gap.z);
            const float leash = t.leashM * scale;
            if (len > leash)
                anchor = butt + gap * (leash / len);
            const float step = dt / kFadeSec;
            weight += std::clamp(wantWeight - weight, -step, step);
            return anchor;
        }
    };

    // Distance butt - shoulder height (metres) to 0..1.
    inline float ShoulderWeight(float distM)
    {
        const float k = std::clamp((kFarM - distM) / (kFarM - kNearM), 0.f, 1.f);
        return k * k * (3.f - 2.f * k);
    }
}
