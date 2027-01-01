// The game's screen shake in the hands (user 2027-01-02): faintly in both wherever the view shakes, and heavy in a hand on the
// test chamber's cart, whose bars shake with the room. Read from the view itself, so near or far, strong or weak and every map
// come by themselves: the eye point jumps about over the player's own place, which a walk or a lift does not do.
#include "vr.h"
#include "game.h"
#include "bmvr_flags.h"
#include "bmvr_prof.h"
#include <algorithm>
#include <cmath>

namespace
{
    constexpr float kSmoothSec = 0.25f;
    constexpr float kLeast = 0.15f;          // units per frame: less is no shake
    constexpr float kFull = 0.9f;            // ... and from here on it is as strong as it gets (the chamber at its worst: 0.8)
    constexpr double kEverySec = 0.09;       // pulses overlap a little: one long rumble
    constexpr float kCartLeast = 0.55f;

    Vector g_Off{}, g_Step{};
    float g_Shake = 0.f, g_Peak = 0.f;
    double g_T = 0.0, g_Next = 0.0;
}

bool VR::HandleShakeCommand(const char* cmd)
{
    if (!cmd || std::strcmp(cmd, "bmvr_shake_peak") != 0)
        return false;
    Game::logMsg("Screen shake: now %.3f, most since the last time %.3f units a frame", g_Shake, g_Peak);
    g_Peak = 0.f;
    return true;
}

// Each frame, before the eyes are drawn. view: the game's own eye point, its shake in it.
void VR::UpdateScreenShake(const Vector& view)
{
    BMVR_PROF("vr UpdateScreenShake");
    LARGE_INTEGER q{}, f{};
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    const double t = static_cast<double>(q.QuadPart) / static_cast<double>(f.QuadPart);
    const float dt = static_cast<float>(t - g_T);
    g_T = t;
    Vector me{};
    if (!m_GameplayEligible || !m_Game || !m_Game->LocalPlayerAbsOrigin(me))
    {
        g_Shake = 0.f;
        return;
    }
    const Vector off = view - me;
    const Vector step(off.x - g_Off.x, off.y - g_Off.y, 0.f);   // (up and down: stairs and crouching)
    const float jerk = (step - g_Step).Length() * 0.5f;         // a shake turns round all the time, a slide does not
    g_Off = off;
    g_Step = step;
    if (dt < 0.25f && jerk < 40.f)
        g_Shake += (jerk - g_Shake) * (1.f - expf(-dt / kSmoothSec));
    else
        g_Shake = 0.f;
    g_Peak = (std::max)(g_Peak, g_Shake);
    if (g_Shake < kLeast || t < g_Next || IsMenuUp())
        return;
    g_Next = t + kEverySec;
    const float strength = (std::min)(1.f, g_Shake / kFull);
    static int s_logs = 0;
    static float s_told = 0.f;
    if (std::fabs(g_Shake - s_told) > 0.3f && s_logs < 60)
    {
        ++s_logs;
        s_told = g_Shake;
        Game::logMsg("Screen shake in the hands: %.2f units a frame, strength %.2f", g_Shake, strength);
    }
    for (int h = 0; h < 2; ++h)
    {
        const auto hand = h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
        if (m_ValvePin[h].valid && m_ValvePin[h].cart)
            Buzz(bmvr::haptics::Ev::CartShake, hand, kCartLeast + (1.f - kCartLeast) * strength);
        else if (bmvr::g_ScreenShakeHaptics > 0.f)
            Buzz(bmvr::haptics::Ev::ScreenShake, hand, bmvr::g_ScreenShakeHaptics * strength);
    }
}
