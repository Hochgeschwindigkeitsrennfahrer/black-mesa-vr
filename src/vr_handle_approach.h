#pragma once
#include <algorithm>

// The bare hand goes into its pose as it comes near a push button or push bar (user 2026-12-27: as at the guns' slides,
// vr_grip_approach.h; the same panel row turns it off): the whole way, by the distance (VR::PhysicalButtonStep). All of it
// by the distance where the hand took the pose at once before, so nothing about a press changes.
// Not at door handles, levers, valves and ladder rungs: fingers bent before the grip ran into the handle (headset, user
// 2026-12-28). There they are the player's own until the grab.
// Maths only. tools/tests/handle_approach_test.cpp.
namespace HandleApproach
{
    // Units from the thing: nothing from `start`, the whole of it up to `full`.
    struct Reach
    {
        float full, start;
    };
    inline constexpr Reach kButton{ 10.f, 18.f };

    inline float Share(float dist, const Reach& r)
    {
        const float k = std::clamp((r.start - dist) / (r.start - r.full), 0.f, 1.f);
        return k * k * (3.f - 2.f * k);
    }
}
