// Gun vs walls: the held gun's barrel is traced against the world every input
// frame. Contact pulses the gun hand (GunWallHaptics); GunWallBlock pushes the
// gun back along the barrel so it stops at the surface instead of clipping
// through. The push goes into GunTrackPos (m_GunBlockTrack), so the viewmodel,
// both gloves on it, the laser and the shot origin move back together while
// the controller keeps tracking freely.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "bmvr_flags.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
    // World + props + glass + grates. No NPCs (bumping a scientist should
    // not shove the gun), no debris (cans), no player clip (invisible).
    constexpr unsigned int kGunWallMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    constexpr float kBarrelHalf = 1.25f;     // hull half size around the barrel (HU)
    constexpr float kMuzzleMargin = 1.f;     // stop this far before the surface
    constexpr float kMaxPushHu = 24.f;       // ~45 cm; deeper and the gun clips (no gun in the face)
    constexpr float kReleaseHuPerSec = 140.f;
    constexpr DWORD kRearmMs = 100;          // clear this long before a new contact pulse
    constexpr float kScrapeStepHu = 3.f;
    constexpr DWORD kScrapeMinMs = 70;

    void YawRotate(Vector& v, float yawDeg)
    {
        const float rad = yawDeg * (3.14159265f / 180.f);
        const float s = sinf(rad);
        const float c = cosf(rad);
        const float nx = v.x * c - v.y * s;
        const float ny = v.x * s + v.y * c;
        v.x = nx;
        v.y = ny;
    }

    bool ThrownOrPlaced(const std::string& model)
    {
        static const char* kNames[] = { "grenade", "Grenade", "frag", "tripmine", "Tripmine",
            "satchel", "Satchel", "snark", "Snark" };
        for (const char* n : kNames)
            if (model.find(n) != std::string::npos)
                return true;
        return false;
    }
}

void VR::UpdateGunWallBlock()
{
    static Vector s_blockWorld{};
    const DWORD now = GetTickCount();
    const float dt = (m_GunWallPrevMs != 0 && now > m_GunWallPrevMs)
        ? std::min(0.1f, (now - m_GunWallPrevMs) / 1000.f) : 0.011f;
    m_GunWallPrevMs = now;

    auto reset = [&]() {
        s_blockWorld = Vector{};
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_GunBlockTrack = Vector{};
        m_GunWallTouching = false;
        m_GunWallPrevGrip = Vector{};
    };

    std::string model;
    Vector body{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        model = m_LastViewmodelModel;
        body = m_HasStereoBodyOrigin ? m_StereoBodyOrigin : m_SetupOrigin;
    }
    const bool eligible = (bmvr::g_GunWallHaptics || bmvr::g_GunWallBlock)
        && m_IsVREnabled && m_ControllerPoseValid && m_Game && m_Game->m_EngineTrace
        && m_HasHeldWeapon && !m_EmptyHands && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && !m_ScopeZoomActive && !IsCrowbarEquipped() && !ViewmodelIsSnark() && !ViewmodelIsSatchel()
        && !ThrownOrPlaced(model) && body.LengthSqr() > 1.f;
    if (!eligible)
    {
        reset();
        return;
    }

    // Grip where the controller really is, muzzle as drawn (blocked pose)
    // moved back by the same push: the push is a pure translation.
    Vector rawGrip{}, blockedGrip{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        rawGrip = ControllerTrackingToWorld(body, GunTrackPosRaw());
        blockedGrip = ControllerTrackingToWorld(body, GunTrackPos());
    }
    Vector muzzle{};
    if (!TryGetVrMuzzleWorld(muzzle))
    {
        reset();
        return;
    }
    const Vector rawMuzzle = muzzle - (blockedGrip - rawGrip);
    Vector dir = rawMuzzle - rawGrip;
    const float barrelLen = VectorNormalize(dir);
    if (!(barrelLen > 2.f && barrelLen < 80.f) || !std::isfinite(barrelLen))
    {
        reset();
        return;
    }

    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    CTraceFilterSkipTwoEntities filter(player, vm, 0);

    Vector target{};          // world push-back that puts the muzzle at the surface
    bool touching = false;
    {
        const float traceLen = barrelLen + kMuzzleMargin;
        const Vector end = rawGrip + dir * traceLen;
        const Vector mins(-kBarrelHalf, -kBarrelHalf, -kBarrelHalf);
        const Vector maxs(kBarrelHalf, kBarrelHalf, kBarrelHalf);
        Ray_t ray;
        ray.Init(rawGrip, end, mins, maxs);
        CGameTrace tr{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
        if (!tr.startsolid && tr.fraction < 1.f)
        {
            touching = true;
            target = dir * -((1.f - tr.fraction) * traceLen);
        }
        else if (tr.startsolid)
        {
            // The hand itself is in the wall: find the surface between the
            // eye and the hand and put the muzzle on it.
            const Vector eye = GetViewOrigin(body);
            Ray_t back;
            back.Init(eye, rawGrip);
            CGameTrace btr{};
            btr.fraction = 1.f;
            m_Game->m_EngineTrace->TraceRay(back, kGunWallMask, &filter, &btr);
            if (!btr.startsolid && btr.fraction < 1.f)
            {
                touching = true;
                target = (btr.endpos - dir * (barrelLen + kMuzzleMargin + kBarrelHalf)) - rawGrip;
            }
        }
    }
    const float depth = target.Length();
    if (depth > kMaxPushHu)
        target *= kMaxPushHu / depth;

    // Haptics: a knock on contact, scaled by hand speed; light ticks while
    // the barrel is pushed further in or slides.
    float speed = 0.f;
    if (m_GunWallPrevGrip.LengthSqr() > 1.f && dt > 0.f)
        speed = (rawGrip - m_GunWallPrevGrip).Length() / dt;
    m_GunWallPrevGrip = rawGrip;
    if (bmvr::g_GunWallHaptics)
    {
        if (touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs)
        {
            const float amp = std::clamp(0.3f + speed / 150.f, 0.3f, 1.f);
            PulseHandHapticSeconds(GunHandRole(), 0.025f + 0.025f * amp, amp);
            if (m_TwoHandActive)
            {
                const vr::ETrackedControllerRole off = GunHandRole() == vr::TrackedControllerRole_LeftHand
                    ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand;
                PulseHandHapticSeconds(off, 0.025f + 0.02f * amp, amp * 0.6f);
            }
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
        else if (touching && m_GunWallTouching && now - m_GunWallLastPulseMs >= kScrapeMinMs
            && (fabsf(depth - m_GunWallLastPulseDepth) >= kScrapeStepHu || speed > 60.f))
        {
            PulseHandHapticSeconds(GunHandRole(), 0.02f, 0.18f);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
    }
    if (!touching && m_GunWallTouching)
        m_GunWallClearSinceMs = now;
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Gun wall contact: %s depth=%.1fHU speed=%.0fHU/s block=%d", model.c_str(), depth, speed,
                bmvr::g_GunWallBlock ? 1 : 0);
        }
    }

    // Push-back: snaps in (never clips), eases out when the hand pulls away.
    if (!bmvr::g_GunWallBlock)
        target = Vector{};
    if (target.Length() >= s_blockWorld.Length())
        s_blockWorld = target;
    else
    {
        const Vector diff = target - s_blockWorld;
        const float len = diff.Length();
        const float step = kReleaseHuPerSec * dt;
        s_blockWorld = len <= step ? target : s_blockWorld + diff * (step / len);
    }

    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    Vector track = s_blockWorld;
    YawRotate(track, -PairYaw());
    m_GunBlockTrack = track;
    m_GunWallTouching = touching;
}
