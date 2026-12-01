// Gun vs walls: the held gun's barrel is traced against the world every input
// frame. Contact pulses the gun hand (GunWallHaptics); GunWallBlock lowers the
// gun (turns it about the hand toward the off-side foot) just far enough that
// the whole barrel clears, instead of letting it clip through. The turn is one
// rigid rotation (axis + degrees, latched with the gun pose for each stereo
// pair) applied to the gun basis, the gun-hand angles, the gloves on the gun
// and the ammo panel, so they stay locked together.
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
    constexpr float kMuzzleMargin = 1.f;     // keep the muzzle this far off the surface
    constexpr float kClearMarginDeg = 2.f;   // lower this much past the first clear angle
    constexpr float kLowerDegPerSec = 720.f; // into the lowered pose
    constexpr float kRaiseDegPerSec = 180.f; // back up when the wall is gone
    constexpr int kCoarseSteps = 8;
    constexpr int kBisectSteps = 4;
    constexpr DWORD kRearmMs = 100;          // clear this long before a new contact pulse
    constexpr float kScrapeStepHu = 3.f;
    constexpr DWORD kScrapeMinMs = 70;

    // Tracking -> world orientation for yawDeg > 0 (as ControllerTrackingToWorld).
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

    void RotateAngles(QAngle& ang, const Vector& axis, float deg)
    {
        Vector f, r, u;
        QAngle::AngleVectors(ang, &f, &r, &u);
        f = VectorRotate(f, axis, deg);
        u = VectorRotate(u, axis, deg);
        QAngle out{};
        QAngle::VectorAngles(f, u, out);
        if (std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z))
            ang = out;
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

bool VR::GunLowerNow(Vector& axisWorld, float& deg) const
{
    const bool latched = m_StereoFramePoseActive;
    deg = latched ? m_StereoFrameGunLowerDeg : m_GunLowerDeg;
    if (!(deg > 0.01f))
        return false;
    const Vector& l = latched ? m_StereoFrameGunLowerAxis : m_GunLowerAxis;
    Vector f, r, u;
    GunBasisRaw(f, r, u);
    axisWorld = f * l.x + r * l.y + u * l.z;
    return VectorNormalize(axisWorld) > 0.5f;
}

void VR::GunBasis(Vector& f, Vector& r, Vector& u) const
{
    GunBasisRaw(f, r, u);
    Vector k{};
    float deg = 0.f;
    if (!GunLowerNow(k, deg))
        return;
    f = VectorRotate(f, k, deg);
    r = VectorRotate(r, k, deg);
    u = VectorRotate(u, k, deg);
}

QAngle VR::GunTrackAng() const
{
    QAngle ang = GunTrackAngRaw();
    Vector k{};
    float deg = 0.f;
    if (GunLowerNow(k, deg))
        RotateAngles(ang, k, deg);
    return ang;
}

void VR::ApplyGunLowerToHandPose(Vector& trackingPos, QAngle& ang) const
{
    Vector k{};
    float deg = 0.f;
    if (!GunLowerNow(k, deg))
        return;
    // About the gun pivot, in world orientation with the yaw toWorld uses
    // (CurrentTrackFrame = PairYaw), so the drawn hand turns exactly with the gun.
    const float yaw = PairYaw();
    const Vector pivot = GunTrackPos();
    Vector off = trackingPos - pivot;
    YawRotate(off, yaw);
    off = VectorRotate(off, k, deg);
    YawRotate(off, -yaw);
    trackingPos = pivot + off;
    RotateAngles(ang, k, deg);
}

void VR::ApplyGunLowerToHandPoses(Vector& leftPos, QAngle& leftAng, Vector& rightPos, QAngle& rightAng) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (!m_HasHeldWeapon || m_EmptyHands)
        return;
    const bool gunLeft = bmvr::g_LeftHanded;
    if (gunLeft)
        ApplyGunLowerToHandPose(leftPos, leftAng);
    else
        ApplyGunLowerToHandPose(rightPos, rightAng);
    // Support hand on the gun (its draw pose was put on the raw gun).
    if (m_TwoHandActive && m_TwoHandDrawValid)
    {
        if (gunLeft)
            ApplyGunLowerToHandPose(rightPos, rightAng);
        else
            ApplyGunLowerToHandPose(leftPos, leftAng);
    }
}

void VR::CheckGunLowerLock(const Vector& rawPos, const QAngle& rawAng, const Vector& lowPos, const QAngle& lowAng) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    Vector k{};
    float deg = 0.f;
    if (!GunLowerNow(k, deg))
        return;
    // Hand pose in the gun's own frame (viewmodel basis and aim angles),
    // raw vs lowered: equal when gun, gloves and ammo panel turn as one.
    const float yaw = PairYaw();
    Vector rF, rR, rU, lF, lR, lU;
    GunBasisRaw(rF, rR, rU);
    GunBasis(lF, lR, lU);
    Vector aRF, aLF, hRF, hRU, hLF, hLU;
    QAngle::AngleVectors(GunTrackAngRaw(), &aRF, nullptr, nullptr);
    QAngle::AngleVectors(GunTrackAng(), &aLF, nullptr, nullptr);
    QAngle::AngleVectors(rawAng, &hRF, nullptr, &hRU);
    QAngle::AngleVectors(lowAng, &hLF, nullptr, &hLU);
    Vector offR = rawPos - GunTrackPos(), offL = lowPos - GunTrackPos();
    YawRotate(offR, yaw);
    YawRotate(offL, yaw);
    auto local = [](const Vector& v, const Vector& f, const Vector& r, const Vector& u) {
        return Vector(v.Dot(f), v.Dot(r), v.Dot(u));
    };
    const float posHu = (local(offR, rF, rR, rU) - local(offL, lF, lR, lU)).Length();
    const float fwdErr = (local(hRF, rF, rR, rU) - local(hLF, lF, lR, lU)).Length();
    const float upErr = (local(hRU, rF, rR, rU) - local(hLU, lF, lR, lU)).Length();
    const float aimErr = (local(aRF, rF, rR, rU) - local(aLF, lF, lR, lU)).Length();
    const float angDeg = asinf(std::min(1.f, std::max({ fwdErr, upErr, aimErr }))) * 57.29578f;
    const float cm = m_VRScale > 0.f ? posHu / m_VRScale * 100.f : 0.f;
    static DWORD s_logMs;
    static float s_maxCm, s_maxDeg;
    static unsigned s_checks;
    ++s_checks;
    s_maxCm = std::max(s_maxCm, cm);
    s_maxDeg = std::max(s_maxDeg, angDeg);
    const DWORD now = GetTickCount();
    if (now - s_logMs > 5000 || (s_logMs == 0))
    {
        s_logMs = now;
        Game::logMsg("Gun lower lock: %u checks, max %.2f cm / %.2f deg hand-vs-gun drift (lowered %.0f deg)%s",
            s_checks, s_maxCm, s_maxDeg, deg, (s_maxCm > 0.2f || s_maxDeg > 0.2f) ? " MISMATCH" : "");
        s_checks = 0;
        s_maxCm = s_maxDeg = 0.f;
    }
}

void VR::UpdateGunWallBlock()
{
    const DWORD now = GetTickCount();
    const float dt = (m_GunWallPrevMs != 0 && now > m_GunWallPrevMs)
        ? std::min(0.1f, (now - m_GunWallPrevMs) / 1000.f) : 0.011f;
    m_GunWallPrevMs = now;

    auto reset = [&]() {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_GunLowerDeg = 0.f;
        m_GunLowerAxis = Vector{};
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

    // Pivot (the gun's turn point = the hand) and the muzzle where the raw,
    // unlowered gun would put it: the drawn muzzle turned back by the current
    // lowering. One lock so both come from the same pose.
    Vector pivot{}, muzzle{}, rawF{}, rawR{}, rawU{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pivot = GetRightControllerAbsPos(body);
        if (!TryGetVrMuzzleWorld(muzzle))
        {
            reset();
            return;
        }
        Vector k{};
        float deg = 0.f;
        if (GunLowerNow(k, deg))
            muzzle = pivot + VectorRotate(muzzle - pivot, k, -deg);
        GunBasisRaw(rawF, rawR, rawU);
    }
    const Vector rel = muzzle - pivot;
    Vector dir = rel;
    const float barrelLen = VectorNormalize(dir);
    if (!(barrelLen > 2.f && barrelLen < 80.f) || !std::isfinite(barrelLen))
    {
        reset();
        return;
    }

    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    CTraceFilterSkipTwoEntities filter(player, vm, 0);
    const Vector mins(-kBarrelHalf, -kBarrelHalf, -kBarrelHalf);
    const Vector maxs(kBarrelHalf, kBarrelHalf, kBarrelHalf);
    // Whole barrel, hand to muzzle (+margin), so a railing across the middle
    // counts as much as a wall at the tip. 0 clear, 1 hit, 2 hand in solid.
    auto barrelHit = [&](const Vector& muzzleRel, float* depth) -> int {
        Vector d = muzzleRel;
        const float len = VectorNormalize(d);
        const float traceLen = len + kMuzzleMargin;
        Ray_t ray;
        ray.Init(pivot, pivot + d * traceLen, mins, maxs);
        CGameTrace tr{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
        if (tr.startsolid)
            return 2;
        if (tr.fraction < 1.f)
        {
            if (depth)
                *depth = (1.f - tr.fraction) * traceLen;
            return 1;
        }
        return 0;
    };

    float depth = 0.f;
    const int hit0 = barrelHit(rel, &depth);
    const bool touching = hit0 == 1;

    // Lowered pose: the barrel turned toward the off-side foot (right hand ->
    // left foot), about the hand.
    Vector vf, vr, vu;
    GetViewBasis(&vf, &vr, &vu);
    vf.z = 0.f;
    vr.z = 0.f;
    if (VectorNormalize(vf) < 0.01f || VectorNormalize(vr) < 0.01f)
    {
        vf = Vector(dir.x, dir.y, 0.f);
        VectorNormalize(vf);
        vr = Vector(vf.y, -vf.x, 0.f);
    }
    const Vector inward = bmvr::g_LeftHanded ? vr : vr * -1.f;
    const Vector eye = GetViewOrigin(body);
    Vector lowDir{};
    const float eyeAboveFeet = eye.z - body.z;
    if (eyeAboveFeet > 20.f && eyeAboveFeet < 100.f)
        lowDir = Vector(eye.x, eye.y, body.z) + vf * 4.f + inward * 5.f - pivot;
    else
        lowDir = Vector(0.f, 0.f, -1.f) + vf * 0.15f + inward * 0.3f;
    VectorNormalize(lowDir);
    Vector axis = CrossProduct(dir, lowDir);
    const float fullDeg = acosf(std::clamp(dir.Dot(lowDir), -1.f, 1.f)) * 57.29578f;
    if (VectorNormalize(axis) < 0.01f)
    {
        axis = rawR * -1.f;   // straight up/down: turn muzzle-down about the gun's right
        VectorNormalize(axis);
    }

    // Smallest turn that clears the barrel: coarse steps, then bisect.
    float wantDeg = 0.f;
    if (hit0 == 2)
        wantDeg = m_GunLowerDeg;   // hand inside the wall: lowering cannot help, hold
    else if (hit0 == 1 && fullDeg > 1.f)
    {
        wantDeg = fullDeg;
        float blocked = 0.f;
        for (int i = 1; i <= kCoarseSteps; ++i)
        {
            const float a = fullDeg * i / kCoarseSteps;
            if (barrelHit(VectorRotate(rel, axis, a), nullptr) == 0)
            {
                float clear = a;
                for (int b = 0; b < kBisectSteps; ++b)
                {
                    const float mid = 0.5f * (blocked + clear);
                    if (barrelHit(VectorRotate(rel, axis, mid), nullptr) == 0)
                        clear = mid;
                    else
                        blocked = mid;
                }
                wantDeg = std::min(fullDeg, clear + kClearMarginDeg);
                break;
            }
            blocked = a;
        }
    }

    // Haptics: a knock on contact, scaled by hand speed; light ticks while
    // the barrel is pushed further in or slides.
    float speed = 0.f;
    if (m_GunWallPrevGrip.LengthSqr() > 1.f && dt > 0.f)
        speed = (pivot - m_GunWallPrevGrip).Length() / dt;
    m_GunWallPrevGrip = pivot;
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
            Game::logMsg("Gun wall contact: %s depth=%.1fHU speed=%.0fHU/s lower=%.0f/%.0fdeg block=%d", model.c_str(),
                depth, speed, wantDeg, fullDeg, bmvr::g_GunWallBlock ? 1 : 0);
        }
    }

    if (!bmvr::g_GunWallBlock)
        wantDeg = 0.f;
    float cur = m_GunLowerDeg;
    if (wantDeg > cur)
        cur = std::min(wantDeg, cur + kLowerDegPerSec * dt);
    else
        cur = std::max(wantDeg, cur - kRaiseDegPerSec * dt);

    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    // Axis in the raw gun basis: the draw rebuilds it from the same basis it
    // turns, so gun, hands and panel get the identical rotation.
    m_GunLowerAxis = Vector(axis.Dot(rawF), axis.Dot(rawR), axis.Dot(rawU));
    m_GunLowerDeg = cur > 0.01f ? cur : 0.f;
    m_GunWallTouching = touching;
}
