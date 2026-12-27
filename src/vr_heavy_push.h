// A hand at a prop that takes both hands to carry. The maps give many of these next to no mass (a big box: 3 kg), so a
// hand laid on one threw it about (user 2026-12-27). To a hand they are heavy: one lying on top does nothing, and from the
// side it takes a real push.
#pragma once
#include <algorithm>

namespace HeavyPush
{
    constexpr float kLeastKg = 40.f;     // what such a prop weighs at least against a hand
    constexpr float kArmForceN = 400.f, kUnitsPerMetre = 39.37f, kArmKg = 8.f, kBounce = 0.2f;   // as vr_prop_push.cpp
    constexpr float kFirmDepth = 3.f;    // u the controller is past the surface before it gives way
    constexpr float kDepthTau = 0.3f;    // s to close what is more than that
    constexpr float kMostSpeed = 100.f;  // u/s a push brings it to
    constexpr float kKnockFrom = 30.f;   // u/s into it: slower is a touch, no knock

    // How much faster (u/s) it goes the way the hand presses. depth: the controller past its surface; approach: the hand's
    // speed into it; own: its speed that way already.
    inline float Gain(float kg, float depth, float approach, float own, bool newContact, float dt, bool& knock)
    {
        const float felt = std::max(kg, kLeastKg);
        float push = 0.f;
        if (depth > kFirmDepth)
            push = std::clamp(std::min(approach + (depth - kFirmDepth) / kDepthTau, kMostSpeed) - own, 0.f,
                kArmForceN * kUnitsPerMetre * dt / felt);
        const float hit = newContact ? (1.f + kBounce) * kArmKg / (felt + kArmKg) * std::max(0.f, approach - kKnockFrom - std::max(own, 0.f)) : 0.f;
        knock = hit > push;
        return std::max(hit, push);
    }
}
