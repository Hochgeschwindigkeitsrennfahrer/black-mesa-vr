#pragma once
#include <algorithm>
#include <cmath>

// How much of the crossbow's scope picture (ScopePip) shows on its lens, and how often it is drawn anew. By the lens' place
// against the two eyes as the headset gives them, not by where they look: the same with and without eye tracking.
namespace ScopeFade
{
    inline constexpr float kFullDeg = 20.f, kGoneDeg = 35.f;   // the nearest eye off the scope's own line
    inline constexpr float kFaint = 0.25f, kFainter = 0.1f;    // shown less than this: every 2nd / 3rd frame does

    inline float Smooth(float t)
    {
        t = std::clamp(t, 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    }
    // cosOff: between the scope's direction and the way from the eye to the lens. 1 = it can be looked through, 0 = from the side.
    // The picture costs as much faint as full (user 2026-12-29: held at the hip the crossbow took the frame rate down).
    inline float Angle(float cosOff)
    {
        const float deg = std::acos(std::clamp(cosOff, -1.f, 1.f)) * 57.29578f;
        return Smooth((kGoneDeg - deg) / (kGoneDeg - kFullDeg));
    }
    inline unsigned Every(float shown, unsigned setting)
    {
        return (std::max)(setting, shown < kFainter ? 3u : shown < kFaint ? 2u : 1u);
    }
    // since: frames since the last picture, 0 = there is none yet. True: draw it now.
    inline bool Due(unsigned& since, unsigned every)
    {
        if (since > 0 && since < every)
        {
            ++since;
            return false;
        }
        since = 1;
        return true;
    }
}
