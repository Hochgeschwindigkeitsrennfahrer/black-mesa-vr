#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

// The bare hand goes into its pose as it comes near something of the map (user 2026-12-27: as at the guns' slides,
// vr_grip_approach.h; the same panel row turns it off).
//  - Push buttons: the whole way, by the distance to the button (VR::PhysicalButtonStep). There by the distance where the
//    hand took the pose at once before, so nothing about a press changes.
//  - Door handles, levers, valves and ladder rungs: the fingers only bend part of the way toward the grip; the grab does the
//    rest. The hand itself is not moved.
// Maths and state only: the client tick writes how near each hand is (VR::PhysicalValveStep, the ladder step), the glove
// pass bends the fingers. tools/tests/handle_approach_test.cpp.
namespace HandleApproach
{
    // Units from the thing: nothing from `start`, the whole of it up to `full`.
    struct Reach
    {
        float full, start;
    };
    inline constexpr Reach kButton{ 10.f, 18.f };
    inline constexpr Reach kHandle{ 4.f, 12.f };   // grabs within 7 (levers), 8 (doors)
    inline constexpr Reach kRung{ 4.f, 12.f };     // grabs within 12
    // How much of the grip the whole bend is.
    inline constexpr float kBend = 0.5f;
    // The bend follows the distance with this lag (seconds): the ticks and a hand grabbing past do not show as jumps.
    inline constexpr float kLag = 0.07f;

    inline float Share(float dist, const Reach& r)
    {
        const float k = std::clamp((r.start - dist) / (r.start - r.full), 0.f, 1.f);
        return k * k * (3.f - 2.f * k);
    }

    // How near each physical hand (0 left) is, 0..1. Written by the client tick.
    inline std::atomic<float> g_Handle[2]{}, g_Rung[2]{};

    // Glove pass, per eye: the bend of that hand now. seconds: the same for both eyes.
    inline float Bend(int hand, float seconds)
    {
        struct State
        {
            float at = 0.f, seconds = -1.f;
        };
        static State s_state[2];
        State& s = s_state[hand];
        const float to = kBend * std::max(g_Handle[hand].load(std::memory_order_relaxed), g_Rung[hand].load(std::memory_order_relaxed));
        const float dt = seconds - s.seconds;
        s.seconds = seconds;
        if (dt > 0.f)
            s.at += (to - s.at) * (dt < 0.25f ? 1.f - std::exp(-dt / kLag) : 1.f);
        return s.at < 0.002f ? 0.f : s.at;
    }

    // A finger the player holds at `curl`, bent toward the grip: never opened.
    inline float Bent(float curl, float grip, float bend) { return curl + std::max(0.f, grip - curl) * bend; }
}
