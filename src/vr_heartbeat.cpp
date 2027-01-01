#include "bmvr_prof.h"
#include "vr.h"
#include "vr_heartbeat.h"
#include "bmvr_flags.h"
#include "vr_haptics.h"
#include "vr_wrist_hud.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace
{
    // The last lub, for the drawing (render thread): when (ms, 0 = none yet) and how long to its dub.
    std::atomic<uint32_t> g_LubMs{ 0 };
    std::atomic<float> g_Dub{ 0.2f };
}

float bmvr::heartbeat::Glow(float since, float dub)
{
    auto beat = [](float t, float top) {   // up in 30 ms, then fading
        return t <= 0.f ? 0.f : top * (std::min)(t / 0.03f, 1.f) * std::exp(-(std::max)(t - 0.03f, 0.f) / 0.13f);
    };
    return kDim + (1.f - kDim) * (std::max)(beat(since, 1.f), beat(since - dub, 0.8f));
}

// Game thread, every frame: the next lub or dub when it is due.
void VR::UpdateHeartbeat()
{
    BMVR_PROF("vr UpdateHeartbeat");
    static uint32_t s_nextMs = 0;
    static bool s_dubNext = false, s_wasLow = false;
    if (m_VrPhase != VrPhase::Gameplay || PauseUiActive() || !m_Game)
        return;
    int health = -1, armor, clip, reserve, secondary, air;
    if (!m_Game->ReadWristHudValues(health, armor, clip, reserve, secondary, air) || health <= 0)
        return;
    const bool low = health <= bmvr::kHudLowHealth, begins = low && !s_wasLow;
    s_wasLow = low;
    if (!low)
        return;
    const uint32_t now = GetTickCount();
    if (begins)   // at once
    {
        s_nextMs = now;
        s_dubNext = false;
    }
    const int32_t late = static_cast<int32_t>(now - s_nextMs);
    if (late < 0 && late > -2000)
        return;
    const bmvr::heartbeat::Pace pace = bmvr::heartbeat::PaceAt(static_cast<float>(health) / bmvr::kHudLowHealth);
    const bool dub = s_dubNext && late < 1000;   // after a pause: from the lub
    if (!dub)
    {
        g_Dub.store(pace.dub, std::memory_order_relaxed);
        g_LubMs.store(now ? now : 1, std::memory_order_release);
    }
    // Row "Low health vibration"; off, the HUD still pulses.
    if (bmvr::g_LowHealthHaptic)
        for (const auto hand : { vr::TrackedControllerRole_LeftHand, vr::TrackedControllerRole_RightHand })
            Buzz(dub ? bmvr::haptics::Ev::HeartDub : bmvr::haptics::Ev::HeartLub, hand, bmvr::g_HeartbeatStrength);
    s_nextMs = now + static_cast<uint32_t>((dub ? pace.rest : pace.dub) * 1000.f + 0.5f);
    s_dubNext = !dub;
}

// Render thread: how bright low health's red is now, the same in both eyes. Steady while no heart beats (paused).
float VR::HeartGlow() const
{
    static uint32_t s_tick = ~0u;
    static float s_glow = 1.f;
    if (m_PresentTick != s_tick)
    {
        s_tick = m_PresentTick;
        const uint32_t lub = g_LubMs.load(std::memory_order_acquire);
        const float since = static_cast<int32_t>(GetTickCount() - lub) * 0.001f;
        s_glow = lub && since < 1.5f ? bmvr::heartbeat::Glow((std::max)(since, 0.f), g_Dub.load(std::memory_order_relaxed)) : 1.f;
    }
    return s_glow;
}
