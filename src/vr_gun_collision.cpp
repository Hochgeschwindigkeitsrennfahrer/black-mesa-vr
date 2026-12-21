// Gun vs walls: the held gun is traced against the world every input frame.
// Contact pulses the gun hand; WeaponCollision also lowers the gun
// just far enough that it clears: muzzle turned down toward the off-side foot,
// both hands dropped a little and pulled in toward the chest (arms hanging
// relaxed). The hand itself is a proxy that sweeps and slides along surfaces
// (StepHandProxy), so it stays on this side of a railing or wall until the
// real hand goes around it. The
// lowering is one rigid transform (turn about the controller's aim point, then
// a shift), latched with the gun pose for each stereo pair and applied to the
// gun, the gun-hand angles, the gloves on the gun and the ammo panel alike.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "bmvr_flags.h"
#include "vr_engine_offhand.h"
#include "vr_ladder_rungs.h"
#include "vr_mag_reload.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace
{
    // World + props + glass + grates, no debris (cans), no player clip
    // (invisible). NPCs do get through it: Black Mesa's NPC models are
    // CONTENTS_SOLID, not MONSTER, so the gun skips them by class
    // (NpcsPassScope).
    constexpr unsigned int kGunWallMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    // The wall traces of the hand / gun collision: as CTraceFilterSkipTwoEntities,
    // and props up to a mass are no walls for the gun's lowering
    // (vr_prop_push.cpp; user 2026-12-13: guns pointed down at props). The
    // solid pose and the hands (m_HandTracePropsSolid) stop at every prop and
    // push it from there.
    class HandWallFilter : public CTraceFilterSkipTwoEntities
    {
    public:
        HandWallFilter(const VR* vr, IHandleEntity* player, IHandleEntity* vm, IHandleEntity* carried)
            : CTraceFilterSkipTwoEntities(player, vm, 0, carried), m_VR(vr) {}
        bool ShouldHitEntity(IHandleEntity* ent, int mask) override
        {
            if (!CTraceFilterSkipTwoEntities::ShouldHitEntity(ent, mask) || bmvr::staticprops::IsMisplaced(ent) || m_VR->IsCarriedPart(ent) || m_VR->IsLeverBox(ent) || m_VR->IsButtonBox(ent))
                return false;
            if (m_VR->m_HandTraceNpcsPass && ent && m_VR->IsNearbyNpc(ent))
                return false;
            // A door the other hand holds: as a prop, the gun is stopped, not lowered (its aim through the gap stays).
            return m_VR->m_HandTracePropsSolid || !(ent && (m_VR->IsGunPassProp(ent) || m_VR->IsHeldDoor(ent)));
        }
        // The engine asks a filter about static props only with this type, so
        // only on maps that have one to skip.
        TraceType GetTraceType() const override
        {
            return bmvr::staticprops::HasMisplaced() ? TraceType::TRACE_EVERYTHING_FILTER_PROPS : TraceType::TRACE_EVERYTHING;
        }

    protected:
        const VR* m_VR;
    };
    // The arm line (chest to hand): walls and railings only, never a prop the
    // hand can push (user 2026-12-13: pulling a crate in with the crowbar's
    // claw, the arm crossed the crate as it came close and held the bar
    // frozen; the hand / weapon itself still stops at props). Nor a door the
    // other hand holds: a gun reached through the gap would freeze at its edge.
    class ArmWallFilter : public HandWallFilter
    {
    public:
        using HandWallFilter::HandWallFilter;
        bool ShouldHitEntity(IHandleEntity* ent, int mask) override
        {
            return HandWallFilter::ShouldHitEntity(ent, mask) && !(ent && (m_VR->IsPushableProp(ent) || m_VR->IsHeldDoor(ent)));
        }
    };
    // Hand / weapon traces with every prop solid for the scope (the solid
    // weapon pose, free hands, the grenade hand).
    class PropsSolidScope
    {
    public:
        explicit PropsSolidScope(VR* vr) : m_VR(vr), m_Prev(vr->m_HandTracePropsSolid) { vr->m_HandTracePropsSolid = true; }
        ~PropsSolidScope() { m_VR->m_HandTracePropsSolid = m_Prev; }
        PropsSolidScope(const PropsSolidScope&) = delete;
        PropsSolidScope& operator=(const PropsSolidScope&) = delete;

    private:
        VR* m_VR;
        bool m_Prev;
    };
    // Gun traces that pass NPCs for the scope: aiming at a headcrab next to the
    // player lowered the gun as at a wall (user 2026-12-21). The crowbar, the
    // grenade hand and free hands still stop at them.
    class NpcsPassScope
    {
    public:
        explicit NpcsPassScope(VR* vr) : m_VR(vr), m_Prev(vr->m_HandTraceNpcsPass) { vr->m_HandTraceNpcsPass = true; }
        ~NpcsPassScope() { m_VR->m_HandTraceNpcsPass = m_Prev; }
        NpcsPassScope(const NpcsPassScope&) = delete;
        NpcsPassScope& operator=(const NpcsPassScope&) = delete;

    private:
        VR* m_VR;
        bool m_Prev;
    };
    constexpr float kBarrelHalf = 1.25f;     // hull half size around the barrel (HU)
    constexpr float kMuzzleMargin = 1.f;     // keep the muzzle this far off the surface
    constexpr float kCrowbarHookHalf = 1.f;  // crowbar claw part (0.7 thick, tip y -3.1 vs -2.2 + 1)
    constexpr float kClearMargin = 0.03f;    // lower this much (of the full pose) past the first clear one
    constexpr float kLowerPerSec = 6.f;      // full pose per second, going down
    // Coming back up: bmvr::g_GunRaisePerSec (Debug row, user 2026-12-06: was
    // 1.5 full poses/s, too slow).
    constexpr float kChestBelowEyeM = 0.30f; // chest point for the arm check
    // Full lowered pose per gun class: hands down, pulled in toward the chest
    // (not closer than keep, horizontal), and how much of the turn toward
    // the off-side foot. Pistols mostly drop the hand (user 2026-12-01: the
    // turn about the hand looked like a wrist flick, not relaxed arms).
    struct LowerPose { float dropM, pullInM, keepM, turnScale; };
    // Long guns: up to 30 cm in, to 10 cm from the chest (user 2026-12-01:
    // 15 cm / 22 cm still clipped against a wall, logged lower=1.00).
    constexpr LowerPose kLongGunPose{ 0.10f, 0.30f, 0.10f, 1.f };
    constexpr float kHandHalf = 1.5f;        // hand proxy hull half size (HU)
    constexpr float kArmHalf = 0.75f;        // the arm line's box half size (HU)
    constexpr float kShoulderBelowEyeM = 0.25f;
    constexpr float kShoulderSideM = 0.18f;
    // An arm kept crossing something this long, with the controller this far
    // from the held hand (walked away, a door carried it): let the hand go.
    // Playing in one spot it stays held (user 2026-12-04).
    constexpr DWORD kArmGiveUpMs = 2000;
    constexpr float kArmGiveUpM = 0.5f;
    // Proxy / solid pose this far off the controller: start over only when
    // the controller's pose is clear and reachable from the chest (the hand
    // came around), or at the teleport distance (user 2026-12-01: at 50 cm
    // it was easy to push through).
    constexpr float kProxyResetM = 0.5f;
    constexpr float kProxyTeleportM = 1.2f;
    // Letting go of a prop the pose rested on (within kPropGlideMs of the
    // last contact): this part of the way to the controller per frame
    // (~0.1 s at 90 Hz), done within kGlideEnd units.
    constexpr DWORD kPropGlideMs = 250;
    constexpr float kGlideFrac = 0.3f;
    constexpr float kGlideEnd = 1.5f;
    constexpr float kGlideStart = 6.f;      // a jump of more than this starts the swept glide
    constexpr DWORD kGlideMaxMs = 200;      // then the rest at once (a fast hand: no lag)
    constexpr LowerPose kPistolPose{ 0.25f, 0.20f, 0.18f, 0.45f };
    constexpr float kMaxLiftM = 0.5f;        // resting on a table / low wall: lift at most this
    constexpr float kLiftMarginHu = 0.5f;
    constexpr float kUpFacing = 0.6f;        // surface normal z above this = from below
    // Lowering (muzzle down, pulled in) only for a surface the barrel runs into
    // head-on: normal . barrel below -this (user 2026-12-04: MP5 resting on a
    // railing and moved down got pulled in through it; the solid pose holds the
    // gun on anything else).
    constexpr float kFrontFacing = 0.5f;
    // Head-on: the raw gun this far into the surface = the full lowered pose
    // (less = that share of it, never below the least pose that clears).
    constexpr float kLowerFullPushM = 0.15f;
    constexpr int kCoarseSteps = 8;
    constexpr int kBisectSteps = 4;
    constexpr DWORD kRearmMs = 100;          // clear this long before a new contact pulse
    constexpr float kScrapeStepHu = 3.f;
    constexpr DWORD kScrapeMinMs = 70;

    // Black Mesa's gun outlines: capsules in viewmodel model space (x forward,
    // y left, z up, model units) at the idle pose, gun bodypart only (no arms).
    // Two per gun, barrel + grip/magazine (user 2026-12-04: performance over
    // the last few %; --parts 3 would add ~10% on crossbow/gluon/hivehand).
    // Generated by tools/gun_collision_shape.py <dir with models/weapons/v_*.mdl> --cpp.
    struct GunCapsule { float a[3], b[3], r; };
    struct GunShapeDef { const char* key; int n; GunCapsule caps[6]; };
    const GunShapeDef kGunShapes[] = {
    // v_glock: 9359 verts, 100.0% inside (+0.75), worst 0.7 units out
    { "glock", 2, {
        { { 16.0f, -3.7f, -4.2f }, { 23.1f, -3.7f, -4.2f }, 1.8f },
        { { 16.6f, -3.7f, -8.4f }, { 15.2f, -3.8f, -9.1f }, 1.6f },
    } },
    // v_357: 8659 verts, 99.2% inside (+0.75), worst 1.1 units out
    { "357", 2, {
        { { 10.1f, -3.6f, -3.6f }, { 20.3f, -3.6f, -3.6f }, 1.5f },
        { { 10.3f, -4.0f, -12.8f }, { 10.8f, -3.7f, -8.4f }, 2.7f },
    } },
    // v_mp5: 13722 verts, 99.7% inside (+0.75), worst 0.9 units out
    { "mp5", 2, {
        { { -2.1f, -4.4f, -6.2f }, { 26.2f, -4.4f, -6.2f }, 3.5f },
        { { 23.6f, -4.3f, -10.5f }, { 0.5f, -4.9f, -10.5f }, 6.0f },
    } },
    // v_shotgun: 35122 verts, 98.6% inside (+0.75), worst 3.4 units out
    { "shotgun", 2, {
        { { 10.2f, -5.2f, -4.2f }, { 49.0f, -5.2f, -4.2f }, 3.5f },
        { { 11.7f, -7.9f, -9.2f }, { 34.1f, -6.3f, -8.3f }, 4.8f },
    } },
    // v_crossbow: 30756 verts, 74.4% inside (+0.75), worst 5.7 units out
    { "crossbow", 2, {
        { { -1.9f, -10.2f, -9.6f }, { 38.1f, -10.2f, -9.6f }, 3.5f },
        { { 30.5f, 1.0f, -10.6f }, { 29.0f, -19.6f, -10.5f }, 6.0f },
    } },
    // v_rpg: 40339 verts, 94.0% inside (+0.75), worst 10.9 units out
    { "rpg", 2, {
        { { -12.7f, -8.7f, -4.0f }, { 34.4f, -8.7f, -4.0f }, 3.5f },
        { { -9.7f, -11.4f, -5.6f }, { 31.8f, -10.7f, -3.1f }, 6.0f },
    } },
    // v_gauss: 36612 verts, 89.4% inside (+0.75), worst 8.8 units out
    { "gauss", 2, {
        { { 7.7f, -7.0f, -9.0f }, { 46.8f, -7.0f, -9.0f }, 3.5f },
        { { 10.9f, -13.2f, -10.3f }, { 31.8f, -7.7f, -7.9f }, 6.0f },
    } },
    // v_egon: 13557 verts, 81.3% inside (+0.75), worst 9.5 units out
    { "gluon", 2, {
        { { 0.9f, -7.2f, -11.2f }, { 32.2f, -7.2f, -11.2f }, 3.5f },
        { { 3.2f, -11.2f, -11.3f }, { 29.5f, -4.5f, -10.4f }, 6.0f },
    } },
    // v_hgun: 12777 verts, 78.0% inside (+0.75), worst 3.6 units out
    { "hgun", 2, {
        { { 20.3f, -9.8f, -10.0f }, { 46.1f, -9.8f, -10.0f }, 3.5f },
        { { 24.1f, -11.5f, -15.1f }, { 42.1f, -8.3f, -10.3f }, 6.0f },
    } },
    };
    constexpr float kShapeMarginHu = 0.25f;   // added to each part's radius (world units)
    constexpr float kHandSolidHalf = 1.f;     // the hand point "inside a surface" test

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
    // Same transform as the gun: turn about GunTrackPosRaw (in world
    // orientation with the yaw toWorld uses: CurrentTrackFrame = PairYaw),
    // then the tracking-space shift.
    const Vector raw = GunTrackPosRaw();
    Vector off = trackingPos - raw;
    Vector k{};
    float deg = 0.f;
    if (GunLowerNow(k, deg))
    {
        const float yaw = PairYaw();
        YawRotate(off, yaw);
        off = VectorRotate(off, k, deg);
        YawRotate(off, -yaw);
        RotateAngles(ang, k, deg);
    }
    trackingPos = raw + off + GunLowerShift();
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
    const bool turned = GunLowerNow(k, deg);
    if (!turned && GunLowerShift().LengthSqr() < 0.0001f)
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
    Vector offR = rawPos - GunTrackPosRaw(), offL = lowPos - GunTrackPos();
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
        Game::logMsg("Gun lower lock: %u checks, max %.2f cm / %.2f deg hand-vs-gun drift (turn %.0f deg, shift %.1f cm)%s",
            s_checks, s_maxCm, s_maxDeg, deg, m_VRScale > 0.f ? GunLowerShift().Length() / m_VRScale * 100.f : 0.f, (s_maxCm > 0.2f || s_maxDeg > 0.2f) ? " MISMATCH" : "");
        s_checks = 0;
        s_maxCm = s_maxDeg = 0.f;
    }
}

// Panel "Collision box scale" (thickness of every wall-check box; the prop
// pushes use it too, vr_prop_push.cpp).
float VR::CollisionBoxScale()
{
    const float k = bmvr::g_CollisionScale;
    return std::isfinite(k) ? std::clamp(k, 0.1f, 2.f) : 1.f;
}

namespace
{
    float CollisionScale() { return VR::CollisionBoxScale(); }
}

bool VR::ArmBlocked(const Vector& chest, const Vector& hand, float handHalf) const
{
    Vector d = hand - chest;
    const float len = VectorNormalize(d);
    // Up to just short of the hand's centre (user 2026-12-04: the arm went
    // past a thin railing). It stopped a hand box's half short (up to 5.5
    // units for a free hand): with the hand just past the railing the bar sat
    // in that unchecked piece, the hand box having slid over it.
    (void)handHalf;
    const float stop = len - 1.f;
    if (!(stop > 1.f) || !std::isfinite(stop))
        return false;
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    ArmWallFilter filter(this, player, vm, CarriedPropClientEntity());
    const float a = kArmHalf * CollisionScale();
    Ray_t ray;
    ray.Init(chest, chest + d * stop, Vector(-a, -a, -a), Vector(a, a, a));
    CGameTrace tr{};
    tr.fraction = 1.f;
    m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
    ++m_WallTraceCount;
    return !tr.startsolid && tr.fraction < 1.f;
}

Vector VR::ShoulderPoint(const Vector& body, bool physicalLeft, float scale) const
{
    Vector f, r, u;
    GetViewBasis(&f, &r, &u);
    r.z = 0.f;
    if (VectorNormalize(r) < 0.01f)
        r = Vector(0.f, -1.f, 0.f);
    // The body turns slower than the head (user 2026-12-04: a head turn swung
    // the shoulder, and the arm line with it, through a railing): the side
    // vector follows the head's with a ~0.5 s lag.
    const DWORD now = GetTickCount();
    if (!m_ShoulderSideMs || now - m_ShoulderSideMs > 500 || m_ShoulderSide.LengthSqr() < 0.25f)
        m_ShoulderSide = r;
    else if (now != m_ShoulderSideMs)
    {
        const float k = std::clamp((now - m_ShoulderSideMs) / 500.f, 0.f, 1.f);
        Vector s = m_ShoulderSide + (r - m_ShoulderSide) * k;
        if (VectorNormalize(s) > 0.01f)
            m_ShoulderSide = s;
    }
    m_ShoulderSideMs = now;
    r = m_ShoulderSide;
    return GetViewOrigin(body) - Vector(0.f, 0.f, kShoulderBelowEyeM * scale)
        + r * ((physicalLeft ? -kShoulderSideM : kShoulderSideM) * scale);
}

bool VR::StepHandProxy(const Vector& target, const Vector& chest, float scale, Vector& normal, Vector& proxy, DWORD& armSince,
    bool& proxyValid, float half)
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    const float hh = (half > 0.f ? half : kHandHalf) * CollisionScale();
    const Vector mins(-hh, -hh, -hh);
    const Vector maxs(hh, hh, hh);
    auto sweep = [&](const Vector& from, const Vector& to, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, mins, maxs);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
    };
    // Start (or start over after a teleport / level change / stuck proxy):
    // the hand as seen from the chest, in front of any surface between.
    bool restart = !proxyValid || (proxy - target).Length() > kProxyTeleportM * scale;
    // Not while the arm holds this hand or crosses something from it (user
    // 2026-12-04: the hand jumped through the railing as soon as the
    // controller was in plain view of the body).
    if (!restart && (proxy - target).Length() > kProxyResetM * scale && !armSince
        && !ArmBlocked(chest, proxy, hh))
    {
        CGameTrace tr;
        sweep(chest, target, tr);
        restart = !tr.startsolid && !(tr.fraction < 1.f);
    }
    if (restart)
    {
        CGameTrace tr;
        sweep(chest, target, tr);
        proxy = (tr.startsolid || !(tr.fraction < 1.f)) ? target : tr.endpos;
        proxyValid = true;
    }
    // Collide and slide: up to three planes.
    m_HandProxyHit = nullptr;
    const Vector start = proxy;
    Vector pos = proxy;
    Vector want = target;
    bool blocked = false;
    for (int i = 0; i < 3; ++i)
    {
        if ((want - pos).LengthSqr() < 0.0001f)
            break;
        CGameTrace tr;
        sweep(pos, want, tr);
        if (tr.startsolid)
        {
            // Proxy inside something (a door closed on it, a mover): let go.
            pos = target;
            blocked = false;
            break;
        }
        pos = tr.endpos;
        if (!(tr.fraction < 1.f))
            break;
        blocked = true;
        m_HandProxyHit = tr.m_pEnt;
        m_HandProxyHitBox = tr.hitbox;
        normal = tr.plane.normal;
        pos += normal * 0.05f;
        Vector rest = want - pos;
        rest -= normal * rest.Dot(normal);
        want = pos + rest;
    }
    // The arm (user 2026-12-04: the hand went round a railing, which an arm
    // through it cannot): a step that puts the shoulder-to-hand line through
    // something is not taken, the hand stays. Also when the arm already
    // crosses something (it got past: a fast move, the shoulder moved): the
    // hand stays where it is until the arm to the controller's hand is clear
    // again (pull back), at most kArmGiveUpMs (a door closed on the arm, the
    // body walked round).
    const DWORD nowMs = GetTickCount();
    const bool startArm = ArmBlocked(chest, start, hh);
    bool armHold = false;
    if ((pos - start).LengthSqr() > 0.0001f && ArmBlocked(chest, pos, hh))
    {
        if (!startArm)
        {
            // Half the step, else none.
            const Vector half1 = start + (pos - start) * 0.5f;
            CGameTrace tr;
            sweep(start, half1, tr);
            pos = (!tr.startsolid && !(tr.fraction < 1.f) && !ArmBlocked(chest, half1, hh)) ? half1 : start;
            armHold = true;
        }
        else if (!armSince || nowMs - armSince < kArmGiveUpMs || (target - start).Length() < kArmGiveUpM * scale)
        {
            pos = start;
            armHold = true;
        }
    }
    if (!armHold || !startArm)
        armSince = (armHold && startArm) ? armSince : 0;
    if (armHold && startArm && !armSince)
        armSince = nowMs ? nowMs : 1;
    if (armHold)
    {
        blocked = true;
        ++m_ArmHolds;
        static DWORD s_logMs;
        if (GetTickCount() - s_logMs > 2000)
        {
            s_logMs = GetTickCount();
            Game::logMsg("Arm holds a hand: the shoulder-to-hand line would cross something (hand %.1f units short)",
                (target - pos).Length());
        }
    }
    proxy = pos;
    return blocked || (pos - target).LengthSqr() > 0.25f;
}

void VR::BuildGunSweepShape(const Vector& muzzleRel, const Vector& drawnCtrl, bool lowered, const Vector& lowerAxis,
    float lowerDeg, WeaponSweepShape& out) const
{
    out = WeaponSweepShape{};
    std::string key;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        key = m_VmClass.numpadKey;
    }
    const GunShapeDef* def = nullptr;
    for (const GunShapeDef& d : kGunShapes)
        if (key == d.key)
            def = &d;
    Vector vo{}, vf{}, vr{}, vu{};
    const float s = ViewmodelVisualScale();
    if (def && GunFrameNow(vo, vf, vr, vu))
    {
        auto rel = [&](const float* m) {
            Vector w = vo + (vf * m[0] - vr * m[1] + vu * m[2]) * s;
            Vector r = w - drawnCtrl;
            return lowered ? VectorRotate(r, lowerAxis, -lowerDeg) : r;
        };
        for (int i = 0; i < def->n && i < WeaponSweepShape::kMax; ++i)
        {
            out.a[i] = rel(def->caps[i].a);
            out.b[i] = rel(def->caps[i].b);
            out.half[i] = def->caps[i].r * s + kShapeMarginHu;
        }
        out.n = std::min(def->n, WeaponSweepShape::kMax);
        out.fromModel = true;
        static std::string s_logged;
        if (s_logged != key)
        {
            s_logged = key;
            // Sanity: the spine's front end should sit just behind the muzzle.
            Game::logMsg("Gun shape %s: %d parts from the model (scale %.2f), spine front %.1fHU from the muzzle",
                key.c_str(), out.n, s, (out.b[0] - muzzleRel).Length());
        }
        return;
    }
    Vector d = muzzleRel;
    VectorNormalize(d);
    out.n = 1;
    out.a[0] = Vector{};
    out.b[0] = muzzleRel + d * kMuzzleMargin;
    out.half[0] = kBarrelHalf;
}

int VR::WeaponShapeHit(const WeaponSweepShape& s, const Vector& hand, const Vector& axis, float deg,
    float* depth, Vector* normal, CollisionDebug* dbg, int dbgKind) const
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    const bool turn = deg != 0.f && axis.LengthSqr() > 0.5f;
    auto at = [&](const Vector& r) { return hand + (turn ? VectorRotate(r, axis, deg) : r); };
    auto trace = [&](const Vector& from, const Vector& to, const Vector& mins, const Vector& maxs, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, mins, maxs);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        ++m_WallTraceCount;
    };
    bool handSolid = false;
    {
        CGameTrace tr;
        const float hs = kHandSolidHalf * CollisionScale();
        const Vector h(hs, hs, hs);
        const Vector palm = at(s.palm);
        trace(palm, palm, h * -1.f, h, tr);
        handSolid = tr.startsolid;
        if (handSolid && !dbg)
            return 2;
    }
    const float scaleHalf = CollisionScale();
    Vector pa[WeaponSweepShape::kMax], pb[WeaponSweepShape::kMax];
    Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
    for (int i = 0; i < s.n; ++i)
    {
        pa[i] = at(s.a[i]);
        pb[i] = at(s.b[i]);
        for (const Vector& p : { pa[i], pb[i] })
            for (int k = 0; k < 3; ++k)
            {
                lo[k] = std::min(lo[k], p[k] - (s.half[i] * scaleHalf));
                hi[k] = std::max(hi[k], p[k] + (s.half[i] * scaleHalf));
            }
    }
    // Broadphase: the whole weapon's box touches nothing -> clear (one trace).
    if (!dbg && s.n > 1)
    {
        const Vector c = (lo + hi) * 0.5f;
        CGameTrace tr;
        trace(c, c, lo - c, hi - c, tr);
        if (!tr.startsolid && !tr.allsolid)
            return 0;
    }
    int result = 0;
    float best = -1.f;
    for (int i = 0; i < s.n; ++i)
    {
        // From the end nearer the hand outward; a point part from the hand.
        Vector from = pa[i], to = pb[i];
        if ((to - from).LengthSqr() < 0.01f)
            from = hand;
        else if ((pb[i] - hand).LengthSqr() < (pa[i] - hand).LengthSqr())
            std::swap(from, to);
        const Vector h((s.half[i] * scaleHalf), (s.half[i] * scaleHalf), (s.half[i] * scaleHalf));
        CGameTrace tr;
        trace(from, to, h * -1.f, h, tr);
        const float len = (to - from).Length();
        const bool hit = tr.startsolid || tr.fraction < 1.f;
        if (dbg && dbg->count < 16)
        {
            CollisionDebug::Sweep& sw = dbg->sweeps[dbg->count++];
            sw.s = from;
            sw.e = to;
            sw.half = (s.half[i] * scaleHalf);
            sw.kind = dbgKind >= 0 ? dbgKind
                : tr.startsolid ? CollisionDebug::StartSolid : hit ? CollisionDebug::Hit : CollisionDebug::Clear;
            sw.hitPos = tr.endpos;
            sw.hitNormal = tr.plane.normal;
        }
        if (!hit)
            continue;
        result = 1;
        // A part that starts inside a surface reports no normal. Probe it from
        // above its lower end: a floor / table top answers with an up-facing
        // normal, so the "resting on it" lift can take over (else the gun
        // stays in the table). Walls keep no normal -> lowering, as before.
        Vector n = tr.plane.normal;
        if (tr.startsolid && (normal || dbg))
        {
            n = Vector{};
            const Vector low = from.z < to.z ? from : to;
            const Vector top = low + Vector(0.f, 0.f, 2.f * (s.half[i] * scaleHalf) + 4.f);
            CGameTrace up;
            trace(top, low, h * -1.f, h, up);
            if (!up.startsolid && up.fraction < 1.f)
                n = up.plane.normal;
            if (dbg && dbg->count > 0)
                dbg->sweeps[dbg->count - 1].hitNormal = n;
        }
        const float dep = tr.startsolid ? len + (s.half[i] * scaleHalf) : (1.f - tr.fraction) * len;
        if (dep > best)
        {
            best = dep;
            if (depth)
                *depth = dep;
            if (normal)
                *normal = n;
        }
        if (!dbg && !depth && !normal)
            break;
    }
    return handSolid ? 2 : result;
}

bool VR::SolidPoseStep(const Vector& rawDir, const WeaponSweepShape& shape, const Vector& targetP,
    const Vector& targetD, const Vector& chest, float scale, Vector& outP, Vector& outD, Vector& normal)
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    // 0 clear, 1 hit (normal), 2 in solid. The shape turned from rawDir to d.
    // With armCheck: a pose whose arm (chest to palm) crosses something counts
    // as hit too (the crowbar has no hand proxy; user 2026-12-04: arms go
    // round railings).
    bool armCheck = false;
    const float palmHalf = kHandSolidHalf * CollisionScale();
    auto poseHit = [&](const Vector& hand, const Vector& d, Vector* n) -> int {
        Vector axis = CrossProduct(rawDir, d);
        const float deg = acosf(std::clamp(rawDir.Dot(d), -1.f, 1.f)) * 57.29578f;
        const bool turn = VectorNormalize(axis) > 0.001f && deg > 0.01f;
        const int r = WeaponShapeHit(shape, hand, axis, turn ? deg : 0.f, nullptr, n, nullptr);
        if (r == 0 && armCheck && ArmBlocked(chest, hand + shape.palm, palmHalf))
        {
            ++m_ArmHolds;
            return 1;
        }
        return r;
    };
    auto lerpDir = [&](const Vector& from, const Vector& to, float t) {
        Vector ax = CrossProduct(from, to);
        const float deg = acosf(std::clamp(from.Dot(to), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(ax) < 0.001f)
            return t < 0.5f ? from : to;
        Vector d = VectorRotate(from, ax, deg * t);
        VectorNormalize(d);
        return d;
    };
    // Start over: first frame, teleport distance, or far off while the
    // wanted pose is clear and the hand is reachable from the chest.
    bool restart = !m_SolidPoseValid || (m_SolidPoseP - targetP).Length() > kProxyTeleportM * scale;
    // Not while the arm holds the pose or crosses something from it (user
    // 2026-12-04 snapshots: the crowbar jumped through the railing as soon as
    // the controller was in plain view of the body).
    if (!restart && (m_SolidPoseP - targetP).Length() > kProxyResetM * scale && !m_SolidPoseArmSince
        && !ArmBlocked(chest, m_SolidPoseP + shape.palm, palmHalf) && poseHit(targetP, targetD, nullptr) == 0)
    {
        Ray_t ray;
        ray.Init(chest, targetP, Vector(-kHandHalf, -kHandHalf, -kHandHalf), Vector(kHandHalf, kHandHalf, kHandHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        restart = !tr.startsolid && !(tr.fraction < 1.f);
    }
    // Resting on a prop the hand can push (a claw pull the prop did not
    // follow, the hand gone on): no jump to the controller, the pose glides
    // there through the prop over a few frames.
    const bool onProp = m_SolidPosePropMs && GetTickCount() - m_SolidPosePropMs < kPropGlideMs;
    if (restart && m_SolidPoseValid && (onProp || m_SolidPoseGlide)
        && (m_SolidPoseP - targetP).Length() < 2.f * kProxyTeleportM * scale)
    {
        restart = false;
        if (m_SolidPoseGlide != 2)
            m_SolidPoseGlideMs = GetTickCount();
        m_SolidPoseGlide = 2;
    }
    if (restart)
    {
        m_SolidPoseP = targetP;
        m_SolidPoseD = targetD;
        m_SolidPoseN = Vector{};
        m_SolidPoseValid = true;
        m_SolidPoseGlide = 0;
    }
    if (m_SolidPoseGlide == 2)
    {
        const float len = (targetP - m_SolidPoseP).Length();
        const bool done = len < kGlideEnd || GetTickCount() - m_SolidPoseGlideMs > kGlideMaxMs;
        outP = done ? targetP : m_SolidPoseP + (targetP - m_SolidPoseP) * kGlideFrac;
        outD = done ? targetD : lerpDir(m_SolidPoseD, targetD, kGlideFrac);
        if (done)
            m_SolidPoseGlide = 0;
        normal = Vector{};
        m_SolidPoseN = Vector{};
        m_SolidPoseArmSince = 0;
        m_SolidPoseP = outP;
        m_SolidPoseD = outD;
        return false;
    }
    const Vector prevP = m_SolidPoseP, prevD = m_SolidPoseD;
    Vector p0 = m_SolidPoseP;
    const Vector d0 = m_SolidPoseD;
    // The arm: always checked. Already crossing something (it got past: a fast
    // move, the shoulder moved; user 2026-12-04 snapshots: arm red, crowbar
    // free): the pose stays until the controller's arm is clear again (pull
    // back), at most kArmGiveUpMs (a door, walking round).
    {
        const DWORD nowMs = GetTickCount();
        const bool startArm = ArmBlocked(chest, p0 + shape.palm, palmHalf);
        // The way out has to keep the arm clear too, not only its end (the
        // controller in plain view of the body behind the railing): the
        // first step toward the controller, a hand's width.
        bool targetArm = startArm;
        if (startArm)
        {
            const float dist = (targetP - p0).Length();
            const Vector first = dist > 2.f ? p0 + (targetP - p0) * (2.f / dist) : targetP;
            targetArm = ArmBlocked(chest, first + shape.palm, palmHalf)
                || ArmBlocked(chest, targetP + shape.palm, palmHalf);
        }
        if (startArm && targetArm && (!m_SolidPoseArmSince || nowMs - m_SolidPoseArmSince < kArmGiveUpMs
            || (targetP - p0).Length() < kArmGiveUpM * scale))
        {
            if (!m_SolidPoseArmSince)
                m_SolidPoseArmSince = nowMs ? nowMs : 1;
            ++m_ArmHolds;
            outP = p0;
            outD = d0;
            normal = Vector{};
            m_SolidPoseP = outP;
            m_SolidPoseD = outD;
            return true;
        }
        if (!startArm || !targetArm)
            m_SolidPoseArmSince = 0;
        // Arm clear at the start: steps that would cross something are hits.
        // Leaving a hold: the steps after the first one too. Given up (held
        // too long): no arm check, the pose follows (still solid itself).
        armCheck = !startArm || !targetArm;
    }
    outP = targetP;
    outD = targetD;
    bool held = false;
    bool start = poseHit(p0, d0, nullptr) == 0;
    if (!start)
    {
        // Last frame's pose slid into the surface it rests on (the crowbar's
        // shape comes from the animated bones: idle sway alone did it, and the
        // bar then followed the controller through the wall until all of it
        // was clear again; user 2026-12-04 snapshots). Back out along the
        // contact normal, or pull the weapon back along itself, before letting
        // go (a mover / door closing on it).
        // A door the other hand swings into the weapon pushes it off its face.
        Vector doorN{};
        const bool door = HeldDoorFaceToward(p0 + shape.palm, doorN);
        for (float k : { 0.25f, 0.5f, 1.f, 2.f, 4.f })
        {
            if (door && poseHit(p0 + doorN * k, d0, nullptr) == 0)
            {
                p0 = p0 + doorN * k;
                start = true;
                break;
            }
            const bool hasN = m_SolidPoseN.LengthSqr() > 0.25f;
            for (const Vector& c : { hasN ? p0 + m_SolidPoseN * k : p0 - d0 * k, p0 - d0 * k })
            {
                if (poseHit(c, d0, nullptr) == 0)
                {
                    p0 = c;
                    start = true;
                    break;
                }
            }
            if (start)
                break;
        }
        // Started inside (first frame, after a reset or weapon switch with the
        // controller in a wall): the same pose drawn back along the arm toward
        // the chest, the nearest clear one; the sweep below then brings it to
        // the surface. Before, it followed the controller through the wall
        // until all of the weapon was clear again.
        for (float f : { 0.85f, 0.7f, 0.5f, 0.3f })
        {
            if (start)
                break;
            const Vector c = chest + (targetP - chest) * f;
            if (poseHit(c, targetD, nullptr) == 0)
            {
                p0 = c;
                m_SolidPoseD = targetD;
                start = true;
            }
        }
    }
    const Vector d0s = m_SolidPoseD;
    if (start)
    {
        auto at = [&](float t, Vector& p, Vector& d) {
            p = p0 + (targetP - p0) * t;
            d = lerpDir(d0s, targetD, t);
        };
        float clear = 0.f, blocked = -1.f;
        // Steps of at most 1.5 units (user 2026-12-04: 8 steps over a long
        // move jumped a thin railing), 8..24.
        const int steps = std::clamp(static_cast<int>(ceilf((targetP - p0).Length() / 1.5f)), kCoarseSteps, 24);
        for (int i = 1; i <= steps; ++i)
        {
            const float t = static_cast<float>(i) / steps;
            Vector p, d, n{};
            at(t, p, d);
            if (poseHit(p, d, &n) != 0)
            {
                blocked = t;
                normal = n;
                break;
            }
            clear = t;
        }
        if (blocked >= 0.f)
        {
            for (int b = 0; b < kBisectSteps + 1; ++b)
            {
                const float mid = 0.5f * (clear + blocked);
                Vector p, d, n{};
                at(mid, p, d);
                if (poseHit(p, d, &n) == 0)
                    clear = mid;
                else
                {
                    blocked = mid;
                    normal = n;
                }
            }
            at(clear, outP, outD);
            held = true;
            m_SolidPoseN = normal;
            // A small gap to the surface, so a shape that sways a little (the
            // crowbar's animated bones) does not start inside it next frame.
            if (normal.LengthSqr() > 0.25f && poseHit(outP + normal * 0.25f, outD, nullptr) == 0)
                outP += normal * 0.25f;
            // Slide: the rest of the hand motion along the surface.
            Vector rest = targetP - outP;
            rest -= normal * rest.Dot(normal);
            for (int k = 0; k < 2 && rest.LengthSqr() > 0.01f; ++k)
            {
                if (poseHit(outP + rest, outD, nullptr) == 0)
                {
                    outP += rest;
                    break;
                }
                rest *= 0.5f;
            }
        }
    }
    // else: last frame's pose is blocked now (a mover, a door): follow.
    // Just slipped off a prop it rested on (the claw past the crate's edge):
    // the free path to the controller over a few frames, not in one.
    if (held)
        m_SolidPoseGlide = 0;
    else if (start && (onProp || m_SolidPoseGlide == 1))
    {
        const float len = (outP - prevP).Length();
        if (m_SolidPoseGlide == 0 && len > kGlideStart)
        {
            m_SolidPoseGlide = 1;
            m_SolidPoseGlideMs = GetTickCount();
        }
        if (len < kGlideEnd || GetTickCount() - m_SolidPoseGlideMs > kGlideMaxMs)
            m_SolidPoseGlide = 0;
        else if (m_SolidPoseGlide == 1)
        {
            outP = prevP + (outP - prevP) * kGlideFrac;
            outD = lerpDir(prevD, outD, kGlideFrac);
        }
    }
    m_SolidPoseP = outP;
    m_SolidPoseD = outD;
    return held;
}

void VR::UpdateFreeHandsSolid()
{
    Vector body{}, pos[2]{};
    QAngle ang[2]{};
    bool ok[2]{}, gunHeld = false, twoHand = false, pinned[2]{};
    FingerRecess recess[2];
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        recess[0] = m_FingerRecess[0];
        recess[1] = m_FingerRecess[1];
        body = BodyOrigin();
        ok[0] = m_LeftControllerTrackingValid;
        ok[1] = m_PhysicalRightTrackingValid;
        pos[0] = m_LeftControllerPosAbs;
        pos[1] = m_PhysicalRightPosAbs;
        ang[0] = m_LeftControllerAngAbs;
        ang[1] = m_PhysicalRightAngAbs;
        gunHeld = m_HasHeldWeapon && !m_EmptyHands;
        twoHand = m_TwoHandActive;
        pinned[0] = m_LadderPin[0].valid && bmvr::g_PhysicalLadders;
        pinned[1] = m_LadderPin[1].valid && bmvr::g_PhysicalLadders;
    }
    const bool base = bmvr::g_WeaponCollision && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked() && body.LengthSqr() > 1.f;
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    const float yaw = PairYaw();
    // Hands stop at props and push them (vr_prop_push.cpp).
    PropsSolidScope solidProps(this);
    for (int hnd = 0; hnd < 2; ++hnd)
    {
        const bool left = hnd == 0;
        const Vector chest = ShoulderPoint(body, left, scale);   // this hand's shoulder
        const bool gunHand = left == bmvr::g_LeftHanded;
        // The gun hand with a weapon: the gun / crowbar check owns it. The off
        // hand on the gun goes with the gun; a hand on a rung stays there.
        // A hand at a physical valve / lever handle: no collision (power
        // switch handles sit in a recess the hand box could not enter,
        // user 2026-12-07).
        const bool atValve = base && ok[hnd] && HandAtPhysicalValve(hnd, ControllerTrackingToWorld(body, pos[hnd]));
        const bool isFree = base && ok[hnd] && !(gunHand && gunHeld) && !(!gunHand && twoHand) && !pinned[hnd] && !atValve;
        if (!isFree)
        {
            m_FreeHandProxyValid[hnd] = false;
            m_PushHandPrevValid[hnd] = false;
            m_OffGunValid[hnd] = false;
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            m_FreeHandShiftValid[hnd] = false;
            continue;
        }
        // The whole drawn hand (user 2026-12-04: the box sat at the wrist and
        // the fingers went through): one box around the glove's 16 joints as
        // the glove pass published them against this controller
        // (EngineOffHand, game-drawn hands), + 0.75 for the skin. Without a
        // fresh pose: a 3-unit box a little in front of the controller.
        Vector f, r, u;
        QAngle::AngleVectors(ang[hnd], &f, &r, &u);
        const Vector ctrl = ControllerTrackingToWorld(body, pos[hnd]);
        Vector centreLocal(1.5f, 0.f, -0.5f);
        float half = 3.f;
        {
            float rel[EngineOffHand::kJoints][12];
            int anchor = -1;
            // Published by glove role: [0] left, [1] right (left-handed mode: swapped).
            const int side = (left != bmvr::g_LeftHanded) ? 0 : 1;
            if (EngineOffHand::Read(side, rel, 250, &anchor) && anchor == EngineOffHand::kController)
            {
                Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
                for (int j = 0; j < EngineOffHand::kJoints; ++j)
                {
                    const Vector p(rel[j][3], rel[j][7], rel[j][11]);
                    for (int k = 0; k < 3; ++k)
                    {
                        lo[k] = std::min(lo[k], p[k]);
                        hi[k] = std::max(hi[k], p[k]);
                    }
                }
                const Vector ext = hi - lo;
                const float m = std::max({ ext.x, ext.y, ext.z });
                if (std::isfinite(m) && m > 0.5f && m < 20.f && (lo + hi).Length() < 30.f)
                {
                    centreLocal = (lo + hi) * 0.5f;
                    half = std::clamp(m * 0.5f + 0.75f, 1.5f, 5.f);
                }
            }
        }
        const Vector palm = ctrl + f * centreLocal.x + r * centreLocal.y + u * centreLocal.z;
        Vector normal{};
        const int holdsBefore = m_ArmHolds;
        // The pointing finger at a button in a recess (a vending machine's
        // sodas): the collision there is one box 10 cm in front of the
        // buttons, the drawn finger stopped short of them (user 2026-12-21).
        // No collision, only the fingertip stops at the button's face; when
        // it leaves, the hand starts over in front of the surfaces.
        const bool atRecess = recess[hnd].ms && GetTickCount64() - recess[hnd].ms < 250;
        bool blocked = false;
        if (atRecess)
        {
            const Vector& t = recess[hnd].tipLocal;
            const float in = (recess[hnd].face - (ctrl + f * t.x + r * t.y + u * t.z)).Dot(recess[hnd].normal);
            blocked = in > 0.f;
            normal = recess[hnd].normal;
            m_FreeHandProxy[hnd] = palm + normal * std::max(0.f, in);
            m_FreeHandProxyValid[hnd] = false;
            m_FreeHandArmSince[hnd] = 0;
            m_HandProxyHit = nullptr;
        }
        else
            blocked = StepHandProxy(palm, chest, scale, normal, m_FreeHandProxy[hnd], m_FreeHandArmSince[hnd], m_FreeHandProxyValid[hnd], half);
        // The off hand next to a held gun: it stops at the gun and the gun
        // hand too (not where it grabs or loads, StepOffhandAgainstGun).
        if (!gunHand && gunHeld && bmvr::g_OffhandGunCollision)
        {
            const bool ammo = MagReload::g_State.load(std::memory_order_relaxed) == MagReload::kInHand;
            if (StepOffhandAgainstGun(hnd, body, m_FreeHandProxy[hnd], ammo))
                blocked = true;
        }
        else
            m_OffGunValid[hnd] = false;
        const bool armHeldNow = m_ArmHolds != holdsBefore;
        // A prop the hand stopped at is pushed by the controller behind it
        // (vr_prop_push.cpp).
        if (!atRecess)
            PushPropsWithHandProxy(hnd, m_FreeHandProxy[hnd], palm, half * CollisionScale(),
            left ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
        Vector d = m_FreeHandProxy[hnd] - palm;
        {
            std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
            FreeHandDebug& fd = m_FreeHandDbg[hnd];
            fd.ms = GetTickCount() ? GetTickCount() : 1;
            fd.target = palm - body;
            fd.proxy = m_FreeHandProxy[hnd] - body;
            fd.chest = chest - body;
            fd.half = half * CollisionScale();
            fd.armBlocked = ArmBlocked(chest, palm, half * CollisionScale());
            static DWORD s_secMs[2];
            static int s_holds[2];
            if (armHeldNow)
                ++s_holds[hnd];
            if (GetTickCount() - s_secMs[hnd] > 1000)
            {
                s_secMs[hnd] = GetTickCount();
                fd.armHolds = s_holds[hnd];
                s_holds[hnd] = 0;
            }
        }
        const bool moved = d.LengthSqr() > 0.0025f && d.LengthSqr() < 60.f * 60.f;
        {
            static bool s_was[2];
            static DWORD s_logMs[2], s_clearSince[2], s_pulseMs[2], s_prevMs[2];
            static float s_pulseDepth[2];
            static Vector s_prevPalm[2];
            const DWORD now = GetTickCount();
            const bool touch = blocked || d.LengthSqr() > 0.25f;
            const float depth = d.Length();
            float speed = 0.f;
            if (s_prevMs[hnd] && now > s_prevMs[hnd] && now - s_prevMs[hnd] < 200)
                speed = (palm - s_prevPalm[hnd]).Length() / ((now - s_prevMs[hnd]) / 1000.f);
            s_prevPalm[hnd] = palm;
            s_prevMs[hnd] = now;
            if (touch && !s_was[hnd] && now - s_logMs[hnd] > 5000)
            {
                s_logMs[hnd] = now;
                const char* hit = m_HandProxyHit
                    ? m_Game->GetEntityModelName(static_cast<C_BaseEntity*>(const_cast<void*>(m_HandProxyHit))) : "nothing / the arm line";
                Game::logMsg("Free hand %s held at a surface: %.1f units from the controller, normal %.2f,%.2f,%.2f, at (%.0f,%.0f,%.0f), hit %s (hitbox %d)",
                    left ? "left" : "right", depth, normal.x, normal.y, normal.z,
                    m_FreeHandProxy[hnd].x, m_FreeHandProxy[hnd].y, m_FreeHandProxy[hnd].z, hit ? hit : "?", m_HandProxyHitBox);
            }
            // Haptics as the guns (user 2026-12-04: empty hands gave no buzz):
            // a knock on contact by hand speed, ticks while pushed in / sliding.
            if (bmvr::g_WeaponCollision)
            {
                const vr::ETrackedControllerRole role = left ? vr::TrackedControllerRole_LeftHand
                                                             : vr::TrackedControllerRole_RightHand;
                if (touch && !s_was[hnd] && now - s_clearSince[hnd] >= kRearmMs)
                {
                    const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);   // x the event's strength
                    Buzz(bmvr::haptics::Ev::HandKnock, role, knock, 0.75f + 0.25f * knock);
                    s_pulseMs[hnd] = now;
                    s_pulseDepth[hnd] = depth;
                }
                else if (touch && s_was[hnd] && now - s_pulseMs[hnd] >= kScrapeMinMs
                    && (fabsf(depth - s_pulseDepth[hnd]) >= kScrapeStepHu || speed > 60.f))
                {
                    Buzz(bmvr::haptics::Ev::HandScrape, role);
                    s_pulseMs[hnd] = now;
                    s_pulseDepth[hnd] = depth;
                }
            }
            if (!touch && s_was[hnd])
                s_clearSince[hnd] = now;
            s_was[hnd] = touch;
        }
        if (moved)
            YawRotate(d, -yaw);
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_FreeHandShift[hnd] = moved ? d : Vector{};
        m_FreeHandShiftValid[hnd] = moved;
    }
}

namespace
{
    // Off hand vs the held gun (OffhandGunCollision). The palm is a ball;
    // the gun is its model capsules (kGunShapes) + the gun hand's fist.
    constexpr float kOffGunHandR = 2.f;       // palm ball radius (HU, ~5 cm)
    constexpr float kOffGunAmmoR = 3.f;       // with a magazine / shell / rocket in it
    // Reaching for something on the gun: a grab zone score (1 = its edge)
    // below this, or ammo this near its well -> no collision at all.
    constexpr float kOffGunZoneScore = 1.25f;
    constexpr float kOffGunWellCm = 15.f;
    constexpr DWORD kOffGunRecentMs = 200;
    // Controller this far past the held hand (pushed right through the gun):
    // let go; the hand then passes freely until it is out of the gun.
    constexpr float kOffGunGiveUpHu = 15.f;

    float PointSegDist(const Vector& p, const Vector& a, const Vector& b, Vector& closest)
    {
        const Vector ab = b - a;
        const float l2 = ab.LengthSqr();
        float t = l2 > 1e-6f ? (p - a).Dot(ab) / l2 : 0.f;
        t = std::clamp(t, 0.f, 1.f);
        closest = a + ab * t;
        return (p - closest).Length();
    }
}

bool VR::StepOffhandAgainstGun(int hnd, const Vector& body, Vector& proxy, bool ammo)
{
    auto off = [&]() {
        m_OffGunValid[hnd] = false;
        return false;
    };
    using namespace MagReload;
    const DWORD now = GetTickCount();
    auto recent = [&](unsigned ms) { return ms != 0 && now - ms < kOffGunRecentMs; };
    // Never in the way of grabbing or loading (the reload code reads the
    // drawn hand, so a held-back hand would miss the well / the handle):
    // a part held or riding its rail, the hand near a grab zone, the ammo
    // near its well.
    if (g_BoltGrab.load(std::memory_order_relaxed) || g_MagHold.load(std::memory_order_relaxed)
        || g_MagSlide.load(std::memory_order_relaxed) >= 0.f || g_RpgInsert.load(std::memory_order_relaxed) >= 0.f
        || g_ScrubActive.load(std::memory_order_relaxed)
        || recent(g_GloveShiftMs.load(std::memory_order_relaxed))
        || recent(g_HandleTargetMs.load(std::memory_order_relaxed))
        || recent(g_SupportHandFromGunMs.load(std::memory_order_relaxed))
        || g_SupportScore.load(std::memory_order_relaxed) < kOffGunZoneScore
        || g_BoltScore.load(std::memory_order_relaxed) < kOffGunZoneScore
        || g_MagScore.load(std::memory_order_relaxed) < kOffGunZoneScore
        || (ammo && (g_NearWell.load(std::memory_order_relaxed)
            || g_SeatDistCm.load(std::memory_order_relaxed) < kOffGunWellCm)))
        return off();
    Vector muzzle{};
    if (!TryGetVrMuzzleWorld(muzzle))
        return off();
    // The gun as drawn (lowered / held at a wall included), in the drawn
    // gun hand's frame: a hand resting on it moves with it.
    const Vector ctrl = ControllerTrackingToWorld(body, GunTrackPos());
    Vector cf, cr, cu;
    QAngle::AngleVectors(GunTrackAng(), &cf, &cr, &cu);
    WeaponSweepShape shape;
    BuildGunSweepShape(muzzle - ctrl, ctrl, false, Vector{}, 0.f, shape);
    if (!shape.fromModel)
        return off();   // crowbar, grenades, unknown guns
    AddHandPart(cf, cr, cu, shape);
    auto loc = [&](const Vector& w) { return Vector(w.Dot(cf), w.Dot(cr), w.Dot(cu)); };
    const float k = CollisionScale();
    const float r = (ammo ? kOffGunAmmoR : kOffGunHandR) * k;
    Vector la[WeaponSweepShape::kMax], lb[WeaponSweepShape::kMax];
    float rad[WeaponSweepShape::kMax];
    for (int i = 0; i < shape.n; ++i)
    {
        la[i] = loc(shape.a[i]);
        lb[i] = loc(shape.b[i]);
        rad[i] = shape.half[i] * k + r;
    }
    auto inside = [&](const Vector& p, Vector* n) {
        float best = 0.f;
        bool any = false;
        for (int i = 0; i < shape.n; ++i)
        {
            Vector c;
            const float d = PointSegDist(p, la[i], lb[i], c);
            const float pen = rad[i] - d;
            if (pen <= 0.f || (any && pen <= best))
                continue;
            any = true;
            best = pen;
            if (n)
                *n = d > 1e-3f ? (p - c) * (1.f / d) : Vector(0.f, 0.f, 1.f);
        }
        return any;
    };
    const Vector target = loc(proxy - ctrl);
    if (!m_OffGunValid[hnd] || (target - m_OffGunLocal[hnd]).Length() > 60.f)
    {
        m_OffGunValid[hnd] = true;
        m_OffGunInside[hnd] = inside(target, nullptr);
        m_OffGunLocal[hnd] = target;
        return false;
    }
    // Started inside (a grab or reload let go there, the gun came onto the
    // hand): free until it is out, no pop.
    Vector p = m_OffGunLocal[hnd];
    if (m_OffGunInside[hnd] || inside(p, nullptr))
    {
        m_OffGunInside[hnd] = inside(target, nullptr);
        m_OffGunLocal[hnd] = target;
        return false;
    }
    // Collide and slide, up to three surfaces.
    Vector want = target;
    Vector normal{};
    bool blocked = false;
    for (int it = 0; it < 3; ++it)
    {
        const Vector d = want - p;
        const float len = d.Length();
        if (len < 0.01f)
            break;
        const int steps = std::clamp(static_cast<int>(std::ceil(len / 0.5f)), 1, 64);
        float s0 = 0.f, s1 = -1.f;
        for (int j = 1; j <= steps; ++j)
        {
            const float s = static_cast<float>(j) / steps;
            if (inside(p + d * s, nullptr))
            {
                s1 = s;
                break;
            }
            s0 = s;
        }
        if (s1 < 0.f)
        {
            p = want;
            break;
        }
        for (int b = 0; b < 6; ++b)
        {
            const float mid = 0.5f * (s0 + s1);
            if (inside(p + d * mid, nullptr))
                s1 = mid;
            else
                s0 = mid;
        }
        inside(p + d * s1, &normal);
        p += d * s0;
        blocked = true;
        Vector rest = want - p;
        const float into = rest.Dot(normal);
        if (into < 0.f)
            rest -= normal * into;
        want = p + rest;
    }
    if ((target - p).Length() > kOffGunGiveUpHu * k)
    {
        m_OffGunInside[hnd] = inside(target, nullptr);
        m_OffGunLocal[hnd] = target;
        return false;
    }
    m_OffGunLocal[hnd] = p;
    if (!blocked)
        return false;
    proxy = ctrl + cf * p.x + cr * p.y + cu * p.z;
    static DWORD s_logMs;
    if (now - s_logMs > 5000)
    {
        s_logMs = now;
        Game::logMsg("Off hand held at the gun: %.1f units from the controller%s, normal %.2f,%.2f,%.2f (gun hand frame)",
            (target - p).Length(), ammo ? " (ammo in hand)" : "", normal.x, normal.y, normal.z);
    }
    return true;
}

void VR::ApplyFreeHandSolid(bool physicalLeft, Vector& trackingPos) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const int hnd = physicalLeft ? 0 : 1;
    if (m_FreeHandShiftValid[hnd])
        trackingPos += m_FreeHandShift[hnd];
}

void VR::StoreCollisionDebug(const CollisionDebug& d, const Vector& body)
{
    CollisionDebug rel = d;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        rel.palmLocal = m_DrawnPalmMs ? m_DrawnPalmLocal : Vector{};
    }
    for (int i = 0; i < rel.count; ++i)
    {
        CollisionDebug::Sweep& sw = rel.sweeps[i];
        sw.s -= body;
        sw.e -= body;
        sw.hitPos -= body;
    }
    rel.ms = GetTickCount();
    if (!rel.ms)
        rel.ms = 1;
    std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
    m_CollisionDbg = rel;
}

// Body-relative HU; s, e = box centres; hit / n only on a hit.
std::string VR::CollisionDebugText() const
{
    CollisionDebug cd;
    {
        std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
        cd = m_CollisionDbg;
    }
    std::string fh;
    {
        std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
        for (int i = 0; i < 2; ++i)
        {
            const FreeHandDebug& d = m_FreeHandDbg[i];
            if (!d.ms || GetTickCount() - d.ms > 250)
                continue;
            char b[200];
            std::snprintf(b, sizeof(b), "collision_freehand %s palm %.2f %.2f %.2f drawn %.2f %.2f %.2f moved %.1f half %.1f arm_blocked %d arm_holds_1s %d shoulder %.2f %.2f %.2f\n",
                i == 0 ? "left" : "right", d.target.x, d.target.y, d.target.z, d.proxy.x, d.proxy.y, d.proxy.z,
                (d.proxy - d.target).Length(), d.half, d.armBlocked ? 1 : 0, d.armHolds, d.chest.x, d.chest.y, d.chest.z);
            fh += b;
        }
    }
    if (!cd.ms)
        return "collision none (no gun / crowbar wall check yet)\n" + fh;
    static const char* kKind[] = { "clear", "hit", "startsolid", "drawn", "hand", "handproxy", "arm" };
    std::string t;
    char b[320];
    std::snprintf(b, sizeof(b), "collision %s model %s age_ms %lu block %d held %d lower %.2f turn %.1f traces %d us %.0f palm %.1f %.1f %.1f\n",
        cd.crowbar ? "crowbar" : "gun", cd.model[0] ? cd.model : "-",
        static_cast<unsigned long>(GetTickCount() - cd.ms), cd.block ? 1 : 0, cd.held ? 1 : 0, cd.lower, cd.turnDeg,
        cd.traces, cd.us, cd.palmLocal.x, cd.palmLocal.y, cd.palmLocal.z);
    t += b;
    for (int i = 0; i < cd.count && i < 16; ++i)
    {
        const CollisionDebug::Sweep& sw = cd.sweeps[i];
        const char* kind = (sw.kind >= 0 && sw.kind <= 6) ? kKind[sw.kind] : "?";
        int n = std::snprintf(b, sizeof(b), "collision_sweep %d %s half %.2f s %.2f %.2f %.2f e %.2f %.2f %.2f len %.1f",
            i, kind, sw.half, sw.s.x, sw.s.y, sw.s.z, sw.e.x, sw.e.y, sw.e.z, (sw.e - sw.s).Length());
        if (sw.kind == CollisionDebug::Hit && n > 0 && n < static_cast<int>(sizeof(b)))
            std::snprintf(b + n, sizeof(b) - n, " hit %.2f %.2f %.2f n %.2f %.2f %.2f", sw.hitPos.x, sw.hitPos.y,
                sw.hitPos.z, sw.hitNormal.x, sw.hitNormal.y, sw.hitNormal.z);
        t += b;
        t += '\n';
    }
    return t + fh;
}

void VR::LogCollisionLines(const std::string& prefix, const std::string& text)
{
    size_t a = 0;
    while (a < text.size())
    {
        size_t e = text.find('\n', a);
        if (e == std::string::npos)
            e = text.size();
        Game::logMsg("%s: %s", prefix.c_str(), text.substr(a, e - a).c_str());
        a = e + 1;
    }
}


void VR::UpdateTripmineAim(const Vector& body)
{
    std::string key;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        key = m_VmClass.numpadKey;
    }
    bool valid = false;
    QAngle aim{};
    if (bmvr::g_TripmineFaceAim && key == "tripmine" && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && body.LengthSqr() > 1.f)
    {
        // Out of the mine's back, as GetAimAngles: the gun hand's -up.
        Vector cf, cr, cu;
        QAngle::AngleVectors(GetRightControllerAbsAngle(), &cf, &cr, &cu);
        Vector dir = cu * -1.f;
        const Vector hand = ControllerTrackingToWorld(body, GunTrackPos());
        Vector eye{};
        if (VectorNormalize(dir) > 0.01f && hand.LengthSqr() > 1.f && m_Game->LocalPlayerEyePosition(eye))
        {
            // From a little behind the hand (held at the wall by the hand
            // box, it can sit right on it) to 48 units in front.
            C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
            C_BaseEntity* vm = m_Game->GetViewModelEntity();
            CTraceFilterSkipTwoEntities filter(player, vm, 0, CarriedPropClientEntity());
            Ray_t ray;
            ray.Init(hand - dir * 4.f, hand + dir * 48.f);
            CGameTrace tr{};
            tr.fraction = 1.f;
            m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
            if (!tr.startsolid && tr.fraction < 1.f)
            {
                // Just short of the wall: the game's ray from its eye ends on it.
                Vector toWall = (tr.endpos + tr.plane.normal * 0.5f) - eye;
                if (VectorNormalize(toWall) > 0.01f)
                {
                    QAngle::VectorAngles(toWall, aim);
                    if (aim.x > 180.f) aim.x -= 360.f;
                    aim.x = std::clamp(aim.x, -89.f, 89.f);
                    aim.z = 0.f;
                    valid = true;
                }
            }
        }
    }
    static bool s_logged = false;
    if (valid && !s_logged)
    {
        s_logged = true;
        Game::logMsg("Tripmine: aimed from the game's eye onto the wall in front of the hand (%.1f, %.1f)", aim.x, aim.y);
    }
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_TripmineAimValid = valid;
    m_TripmineAim = aim;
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
        m_GunLowerShift = Vector{};
        m_GunLowerAmount = 0.f;
        m_GunWallTouching = false;
        m_GunWallPrevGrip = Vector{};
        m_HandProxyValid = false;
        m_PushGunPrevValid = false;
        m_PushHandPrevValid[2] = false;
        m_SolidPoseValid = false;
    };

    if (ViewmodelIsCrowbar())
    {
        m_PushHandPrevValid[2] = false;
        UpdateCrowbarWallBlock(dt);
        return;
    }
    m_CrowbarWallPrevValid = false;

    std::string model;
    Vector body{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        model = m_LastViewmodelModel;
        body = BodyOrigin();
    }
    UpdateTripmineAim(body);
    if (ViewmodelIsSnark() || ViewmodelIsSatchel() || ThrownOrPlaced(model))
    {
        const bool handEligible = bmvr::g_WeaponCollision && m_IsVREnabled && m_ControllerPoseValid && m_Game
            && m_Game->m_EngineTrace && m_HasHeldWeapon && !m_EmptyHands && !m_WeaponMenuOpen && !IsMenuUp()
            && !MenuGameplayBlocked() && body.LengthSqr() > 1.f;
        if (!handEligible)
        {
            reset();
            return;
        }
        UpdateThrowableHandBlock(body, dt);
        return;
    }
    m_PushHandPrevValid[2] = false;   // the grenade hand's (UpdateThrowableHandBlock)
    const bool eligible = bmvr::g_WeaponCollision
        && m_IsVREnabled && m_ControllerPoseValid && m_Game && m_Game->m_EngineTrace
        && m_HasHeldWeapon && !m_EmptyHands && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && !m_ScopeZoomActive && !IsCrowbarEquipped() && !ViewmodelIsSnark() && !ViewmodelIsSatchel()
        && !ThrownOrPlaced(model) && body.LengthSqr() > 1.f;
    if (!eligible)
    {
        reset();
        return;
    }

    NpcsPassScope npcsPass(this);
    // The raw (unlowered) gun: the controller's aim point, and the muzzle as
    // drawn taken back through the current lowering. One lock = one pose.
    LARGE_INTEGER qpc0{}, qpcF{};
    QueryPerformanceCounter(&qpc0);
    m_WallTraceCount = 0;
    Vector pivot{}, rel{}, rawF{}, rawR{}, rawU{};
    float yaw = 0.f;
    bool pistol = false;
    WeaponSweepShape shape;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pistol = m_VmClass.offhandPistol;
        Vector muzzle{};
        if (!TryGetVrMuzzleWorld(muzzle))
        {
            reset();
            return;
        }
        pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
        const Vector drawnCtrl = ControllerTrackingToWorld(body, GunTrackPos());
        rel = muzzle - drawnCtrl;
        Vector k{};
        float deg = 0.f;
        const bool lowered = GunLowerNow(k, deg);
        if (lowered)
            rel = VectorRotate(rel, k, -deg);
        BuildGunSweepShape(rel, drawnCtrl, lowered, k, deg, shape);
        GunBasisRaw(rawF, rawR, rawU);
        Vector cf{}, cr{}, cu{};
        QAngle::AngleVectors(GunTrackAngRaw(), &cf, &cr, &cu);
        shape.palm = PalmRel(cf, cr, cu);
        AddHandPart(cf, cr, cu, shape);
        yaw = PairYaw();
    }
    {
        std::lock_guard<std::mutex> lock(m_GunSmashLock);
        m_GunSmashParts.ms = GetTickCount64();
        m_GunSmashParts.pivot = pivot;
        m_GunSmashParts.shape = shape;
    }
    Vector dir = rel;
    const float barrelLen = VectorNormalize(dir);
    if (!(barrelLen > 2.f && barrelLen < 80.f) || !std::isfinite(barrelLen))
    {
        reset();
        return;
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;

    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    // The gun (model outline, or hand to muzzle) at hand, turned by deg about
    // axis. 0 clear, 1 hit, 2 hand in solid.
    auto barrelHit = [&](const Vector& hand, const Vector& axis, float deg, float* depth, Vector* normal = nullptr,
                         CollisionDebug* dbgOut = nullptr) -> int {
        return WeaponShapeHit(shape, hand, axis, deg, depth, normal, dbgOut);
    };
    const Vector eye = GetViewOrigin(body);
    const Vector chest = ShoulderPoint(body, bmvr::g_LeftHanded, scale);   // the gun hand's shoulder
    // Hand proxy: the drawn hand, held on this side of surfaces.
    Vector armNormal{};
    // The proxy follows the palm; proxy = the controller point it carries.
    const Vector palmRel = shape.palm;
    const bool through = bmvr::g_WeaponCollision && StepHandProxy(pivot + palmRel, chest, scale, armNormal, m_HandProxy, m_HandProxyArmSince, m_HandProxyValid);
    const Vector proxy = bmvr::g_WeaponCollision ? m_HandProxy - palmRel : pivot;
    // A pose's hand must be reachable from the proxy without passing a surface.
    auto armBlocked = [&](const Vector& hand, Vector* hitPos, Vector* normal = nullptr) -> bool {
        Ray_t ray;
        ray.Init(proxy + palmRel, hand + palmRel, Vector(-kHandHalf, -kHandHalf, -kHandHalf),
            Vector(kHandHalf, kHandHalf, kHandHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        if (tr.startsolid || !(tr.fraction < 1.f))
            return false;
        if (hitPos)
            *hitPos = tr.endpos;
        if (normal)
            *normal = tr.plane.normal;
        return true;
    };

    float depth = 0.f;
    Vector hitNormal{};
    CollisionDebug dbg;
    std::snprintf(dbg.model, sizeof(dbg.model), "%s", model.c_str());
    dbg.block = bmvr::g_WeaponCollision;
    const int hit0 = barrelHit(pivot, Vector{}, 0.f, &depth, &hitNormal, &dbg);
    if (dbg.count <= 13)
    {
        CollisionDebug::Sweep& hs = dbg.sweeps[dbg.count++];
        hs.s = hs.e = pivot + palmRel;
        hs.half = kHandHalf * CollisionScale();
        hs.kind = CollisionDebug::HandTracked;
        // The arm: chest to the hand the gun is drawn at (the proxy).
        CollisionDebug::Sweep& as = dbg.sweeps[dbg.count++];
        as.s = chest;
        as.e = proxy + palmRel;
        as.kind = ArmBlocked(as.s, as.e, kHandSolidHalf) ? CollisionDebug::Hit : CollisionDebug::Arm;
        if (bmvr::g_WeaponCollision && (proxy - pivot).LengthSqr() > 0.25f)
        {
            CollisionDebug::Sweep& ps = dbg.sweeps[dbg.count++];
            ps.s = ps.e = proxy + palmRel;
            ps.half = kHandHalf * CollisionScale();
            ps.kind = CollisionDebug::HandProxy;
        }
    }
    Vector pull = proxy - pivot;
    // Pushed down onto a table / low wall (surface facing up): lowering would
    // drive the gun further in. Rest on it instead (lift, below).
    const bool fromBelow = (hit0 == 1 && hitNormal.z > kUpFacing) || (through && armNormal.z > kUpFacing);
    const Vector base = proxy;
    LowerPose pose = pistol ? kPistolPose : kLongGunPose;
    // Long guns, low ready (user 2026-12-06): both hands down and in, the gun
    // hand less than the support hand, muzzle diagonally down past the
    // off-side foot (not straight down at the feet, which read as a turn
    // about the gun-hand wrist). Debug rows GUN LOWERING.
    if (!pistol)
        pose.dropM = std::clamp(bmvr::g_GunLowerDropCm, 0.f, 50.f) * 0.01f;
    const bool touching = hit0 == 1 || through;

    // Full lowered pose: muzzle toward the off-side foot (right hand -> left
    // foot), hands down a little and in toward the chest.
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
    Vector lowDir{};
    const float eyeAboveFeet = eye.z - body.z;
    if (!pistol)
    {
        const float down = std::clamp(bmvr::g_GunLowerDownDeg, 10.f, 85.f) * 0.0174533f;
        const float in = std::clamp(bmvr::g_GunLowerInDeg, 0.f, 80.f) * 0.0174533f;
        lowDir = (vf * cosf(in) + inward * sinf(in)) * cosf(down) - Vector(0.f, 0.f, sinf(down));
    }
    else if (eyeAboveFeet > 20.f && eyeAboveFeet < 100.f)
        lowDir = Vector(eye.x, eye.y, body.z) + vf * 4.f + inward * 5.f - base;
    else
        lowDir = Vector(0.f, 0.f, -1.f) + vf * 0.15f + inward * 0.3f;
    VectorNormalize(lowDir);
    Vector axis = CrossProduct(dir, lowDir);
    const float fullDeg = acosf(std::clamp(dir.Dot(lowDir), -1.f, 1.f)) * 57.29578f * pose.turnScale;
    if (VectorNormalize(axis) < 0.01f)
    {
        axis = rawR * -1.f;   // straight up/down: turn muzzle-down about the gun's right
        VectorNormalize(axis);
    }
    Vector fullShift(0.f, 0.f, -pose.dropM * scale);
    {
        Vector toChest(chest.x - base.x, chest.y - base.y, 0.f);
        const float horiz = VectorNormalize(toChest);
        const float in = std::clamp(horiz - pose.keepM * scale, 0.f, pose.pullInM * scale);
        fullShift += toChest * in;
    }

    // Smallest amount of the lowered pose that clears the gun (and keeps the
    // hand on the chest's side): coarse steps, then bisect.
    auto clearAt = [&](float a) -> bool {
        const Vector hand = base + fullShift * a;
        if (a > 0.f && armBlocked(hand, nullptr))
            return false;
        return barrelHit(hand, axis, fullDeg * a, nullptr) == 0;
    };
    float want = 0.f;
    float baseDepth = depth;
    const int hitBase = through ? barrelHit(base, Vector{}, 0.f, &baseDepth) : hit0;
    // No normal = the barrel starts inside a wall (pistols nearly always: the
    // short barrel is past the surface before the first trace). That is the
    // head-on case, so it lowers (user 2026-12-06: the glock only went down,
    // never in, logged lower=0.00 depth=6.3 barrel=3.5 on every contact).
    const bool beside = bmvr::g_WeaponCollision && hitNormal.LengthSqr() > 0.25f && hitNormal.Dot(dir) >= -kFrontFacing;
    if (fromBelow)
        want = 0.f;                // resting on it: no lowering (lift below)
    else if (hitBase == 2)
        // Hand inside the wall: head-on, the full pose brings the hands in
        // (the solid pose keeps it on this side); else (table, railing) hold.
        want = beside ? m_GunLowerAmount : 1.f;
    else if (hitBase == 1 && beside)
        want = 0.f;                // under / beside the gun: just held (SolidPoseStep)
    else if (hitBase == 1)
    {
        want = 1.f;
        float blocked = 0.f;
        for (int i = 1; i <= kCoarseSteps; ++i)
        {
            const float a = static_cast<float>(i) / kCoarseSteps;
            if (clearAt(a))
            {
                float clear = a;
                for (int b = 0; b < kBisectSteps; ++b)
                {
                    const float mid = 0.5f * (blocked + clear);
                    if (clearAt(mid))
                        clear = mid;
                    else
                        blocked = mid;
                }
                want = std::min(1.f, clear + kClearMargin);
                break;
            }
            blocked = a;
        }
        // Not just the least that clears: pushing further in brings the gun
        // further into the relaxed pose (user 2026-12-06: walking into a wall
        // the MP5 kept its aim and only slid back, logged lower 0.06..0.20).
        want = std::max(want, std::clamp(baseDepth / (kLowerFullPushM * scale), 0.f, 1.f));
    }
    const float wantDeg = want * fullDeg;

    // Haptics: a knock on contact, scaled by hand speed; light ticks while
    // the barrel is pushed further in or slides.
    float speed = 0.f;
    if (m_GunWallPrevGrip.LengthSqr() > 1.f && dt > 0.f)
        speed = (pivot - m_GunWallPrevGrip).Length() / dt;
    m_GunWallPrevGrip = pivot;
    if (bmvr::g_WeaponCollision)
    {
        if (touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs)
        {
            const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);   // x the event's strength
            Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole(), knock, 0.75f + 0.25f * knock);
            if (const auto off = SupportHandRole(); off != vr::TrackedControllerRole_Invalid)
                Buzz(bmvr::haptics::Ev::GunKnock, off, knock * 0.6f, 0.75f + 0.25f * knock);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
        else if (touching && m_GunWallTouching && now - m_GunWallLastPulseMs >= kScrapeMinMs
            && (fabsf(depth - m_GunWallLastPulseDepth) >= kScrapeStepHu || speed > 60.f))
        {
            Buzz(bmvr::haptics::Ev::GunScrape, GunHandRole());
            // Support hand on the gun: the slide ticks too (the first knock above already was).
            if (const auto off = SupportHandRole(); off != vr::TrackedControllerRole_Invalid)
                Buzz(bmvr::haptics::Ev::GunScrape, off, 0.67f);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
    }
    static float s_peakLower, s_peakDepth;
    if (touching)
    {
        s_peakLower = std::max(s_peakLower, m_GunLowerAmount);
        s_peakDepth = std::max(s_peakDepth, baseDepth);
    }
    if (!touching && m_GunWallTouching)
    {
        m_GunWallClearSinceMs = now;
        static DWORD s_endLogMs;
        if (now - s_endLogMs > 5000)
        {
            s_endLogMs = now;
            Game::logMsg("Gun wall contact end: %s peak lower=%.2f peak depth=%.1fHU", model.c_str(), s_peakLower, s_peakDepth);
        }
        s_peakLower = s_peakDepth = 0.f;
    }
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Gun wall contact: %s depth=%.1fHU through=%d below=%d pistol=%d twohand=%d barrel=%.1fHU speed=%.0fHU/s lower=%.2f (%.0f/%.0fdeg) block=%d", model.c_str(),
                depth, through ? 1 : 0, fromBelow ? 1 : 0, pistol ? 1 : 0, m_TwoHandActive ? 1 : 0, barrelLen, speed, want, wantDeg, fullDeg, bmvr::g_WeaponCollision ? 1 : 0);
        }
    }

    if (!bmvr::g_WeaponCollision)
    {
        want = 0.f;
        pull = Vector{};
    }
    float cur = m_GunLowerAmount;
    if (want > cur)
        cur = std::min(want, cur + kLowerPerSec * dt);
    else
        cur = std::max(want, cur - std::clamp(bmvr::g_GunRaisePerSec, 0.5f, 20.f) * dt);
    if (cur < 0.001f)
        cur = 0.f;
    // Resistance from below: the pose as it will be drawn, lifted straight up
    // just enough that gun and arm stay on top of the surface. Follows the
    // surface each frame (no easing), so it feels solid.
    float lift = 0.f;
    if (bmvr::g_WeaponCollision)
    {
        const Vector up(0.f, 0.f, 1.f);
        const Vector hand0 = base + fullShift * cur;
        auto blockedFromBelow = [&](float h) -> int {   // 0 clear, 1 from below, 2 other
            const Vector hand = hand0 + up * h;
            Vector n{};
            const int bh = barrelHit(hand, axis, fullDeg * cur, nullptr, &n);
            if (bh == 1)
                return n.z > kUpFacing ? 1 : 2;
            if (bh == 2)
                return 1;   // hand inside the table top
            if (armBlocked(hand, nullptr, &n))
                return n.z > kUpFacing ? 1 : 2;
            return 0;
        };
        if (blockedFromBelow(0.f) == 1)
        {
            const float maxH = kMaxLiftM * scale;
            float blocked = 0.f, clear = -1.f;
            for (int i = 1; i <= kCoarseSteps; ++i)
            {
                const float h = maxH * i / kCoarseSteps;
                if (blockedFromBelow(h) != 1)
                {
                    clear = h;
                    break;
                }
                blocked = h;
            }
            if (clear < 0.f)
                lift = maxH;
            else
            {
                for (int b = 0; b < kBisectSteps + 1; ++b)
                {
                    const float mid = 0.5f * (blocked + clear);
                    if (blockedFromBelow(mid) != 1)
                        clear = mid;
                    else
                        blocked = mid;
                }
                lift = clear + kLiftMarginHu;
            }
        }
    }
    // The surface hold and the lift follow the surface (no easing); the pose eases.
    Vector shiftW = pull + fullShift * cur + Vector(0.f, 0.f, lift);
    Vector outAxis = axis;
    float outDeg = cur * fullDeg;
    bool held = false;
    if (bmvr::g_WeaponCollision)
    {
        // Solid gun: the wanted (lowered / lifted) pose is reached from last
        // frame's drawn pose without passing a surface; when lowering cannot
        // clear, the gun stops at the contact instead of clipping.
        // Props are solid here (not for the lowering above): the gun stops at
        // them and slides, and pushes them from there (user 2026-12-13: a gun
        // that passed props got them stuck on it and spinning).
        Vector targetD = VectorRotate(dir, axis, outDeg);
        VectorNormalize(targetD);
        Vector drawnP{}, drawnD{}, n{};
        const Vector wanted = pivot + shiftW;
        {
            PropsSolidScope solidProps(this);
            CarrySolidPoseWithProp();
            held = SolidPoseStep(dir, shape, wanted, targetD, chest, scale, drawnP, drawnD, n);
        }
        // Against a door the other hand holds: a knock (a wall's is above, a prop's is its push).
        Vector doorN{};
        if (held && !touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs
            && HeldDoorFaceToward(drawnP + shape.palm, doorN) && fabsf(n.Dot(doorN)) > 0.7f)
        {
            const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);
            Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole(), knock, 0.75f + 0.25f * knock);
            static int s_logs = 0;
            if (s_logs++ < 20)
                Game::logMsg("Gun stops at the held door: %s %.1f units from the controller, normal %.2f,%.2f,%.2f", model.c_str(),
                    (drawnP - wanted).Length(), n.x, n.y, n.z);
        }
        shiftW = drawnP - pivot;
        outAxis = CrossProduct(dir, drawnD);
        outDeg = acosf(std::clamp(dir.Dot(drawnD), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(outAxis) < 0.001f)
        {
            outAxis = axis;
            outDeg = 0.f;
        }
        // Props: those the held gun rests on, or (drawn where the controller
        // has it) one that came into it.
        if (held)
        {
            HeldWeaponPose hp;
            hp.p = drawnP;
            hp.axis = outAxis;
            hp.deg = outDeg;
            hp.n = n;
            hp.target = wanted;
            PushPropsWithShape(shape, pivot, 1, GunHandRole(), &hp);
        }
        else if (hit0 == 0 && !through && shiftW.LengthSqr() < 0.01f && outDeg < 0.5f)
            PushPropsWithShape(shape, pivot, 1, GunHandRole(), nullptr);
        else
            m_PushGunPrevValid = false;
    }
    else
        m_PushGunPrevValid = false;
    // The barrel as it will be drawn, when that is not where the controller has it.
    if (shiftW.LengthSqr() > 0.01f || outDeg > 0.5f)
    {
        for (int i = 0; i < shape.n && dbg.count < 16; ++i)
        {
            CollisionDebug::Sweep& ds = dbg.sweeps[dbg.count++];
            const Vector p = pivot + shiftW;
            ds.s = p + (outDeg != 0.f ? VectorRotate(shape.a[i], outAxis, outDeg) : shape.a[i]);
            ds.e = p + (outDeg != 0.f ? VectorRotate(shape.b[i], outAxis, outDeg) : shape.b[i]);
            ds.half = shape.half[i];
            ds.kind = CollisionDebug::Drawn;
        }
    }
    QueryPerformanceCounter(&qpcF);
    {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        dbg.us = f.QuadPart ? static_cast<float>((qpcF.QuadPart - qpc0.QuadPart) * 1000000.0 / f.QuadPart) : 0.f;
    }
    dbg.traces = m_WallTraceCount;
    dbg.held = held;
    dbg.lower = cur;
    dbg.turnDeg = outDeg;
    StoreCollisionDebug(dbg, body);

    Vector shift = shiftW;
    YawRotate(shift, -yaw);

    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    // Axis in the raw gun basis: the draw rebuilds it from the same basis it
    // turns, so gun, hands and panel get the identical rotation.
    m_GunLowerAxis = Vector(outAxis.Dot(rawF), outAxis.Dot(rawR), outAxis.Dot(rawU));
    m_GunLowerAmount = cur;
    m_GunLowerDeg = outDeg;
    m_GunLowerShift = shift;
    m_GunWallTouching = touching || held;
}

// The gun hand at a surface (crowbar, throwables): a knock on contact scaled
// by hand speed, light ticks while it is pushed further in / slides. Reads
// m_GunWallTouching as last frame's contact: call before it is updated.
void VR::GunHandContactHaptics(bool touching, float depth, const Vector& grip, float dt)
{
    const DWORD now = GetTickCount();
    float speed = 0.f;
    if (m_GunWallPrevGrip.LengthSqr() > 1.f && dt > 0.f)
        speed = (grip - m_GunWallPrevGrip).Length() / dt;
    m_GunWallPrevGrip = grip;
    if (bmvr::g_WeaponCollision)
    {
        if (touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs)
        {
            const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);   // x the event's strength
            // A crowbar swing into the wall already buzzed as a hit: no second knock.
            // A bump is a bump, gun or crowbar (user 2026-12-14): the same as a gun's
            // (at most 0.6, under the weakest crowbar hit, 0.75).
            if (m_CrowbarHitHapticMs == 0 || now - m_CrowbarHitHapticMs > 150)
                Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole(), knock, 0.75f + 0.25f * knock);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
        else if (touching && m_GunWallTouching && now - m_GunWallLastPulseMs >= kScrapeMinMs
            && (fabsf(depth - m_GunWallLastPulseDepth) >= kScrapeStepHu || speed > 60.f))
        {
            Buzz(bmvr::haptics::Ev::GunScrape, GunHandRole());
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
    }
    if (!touching && m_GunWallTouching)
        m_GunWallClearSinceMs = now;
}

// Grenade, tripmine, satchel, snark in the gun hand (user 2026-12-12: those
// hands went through walls; the gun check skipped them, having no barrel,
// and the free-hand check skips the hand holding a weapon). The hand box
// the free hands use, with the thing held in it, kept on this side of
// surfaces and of what the arm would cross (StepHandProxy). The result goes
// out as the gun shift (no turn), so the game-drawn hand and what it holds
// move together, and a throw leaves from where the hand is drawn.
void VR::UpdateThrowableHandBlock(const Vector& body, float dt)
{
    Vector pivot{}, f{}, r{}, u{};
    float yaw = 0.f;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
        QAngle::AngleVectors(GunTrackAngRaw(), &f, &r, &u);
        yaw = PairYaw();
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    const Vector chest = ShoulderPoint(body, bmvr::g_LeftHanded, scale);
    // The free hand's fallback box (no glove joints for a game-drawn hand):
    // a little in front of the controller, 3 units half size, which also
    // holds a grenade in the palm.
    constexpr float kHalf = 3.f;
    const Vector palmRel = f * 1.5f - u * 0.5f;
    const Vector palm = pivot + palmRel;
    Vector normal{};
    // A hand: it stops at props and pushes them (vr_prop_push.cpp).
    PropsSolidScope solidProps(this);
    const bool blocked = StepHandProxy(palm, chest, scale, normal, m_HandProxy, m_HandProxyArmSince,
        m_HandProxyValid, kHalf);
    PushPropsWithHandProxy(2, m_HandProxy, palm, kHalf * CollisionScale(), GunHandRole());
    m_PushGunPrevValid = false;
    Vector pull = m_HandProxy - palm;
    if (pull.LengthSqr() < 0.0025f || pull.LengthSqr() > 60.f * 60.f)
        pull = Vector{};
    const bool touching = blocked || pull.LengthSqr() > 0.25f;
    {
        CollisionDebug dbg;
        std::snprintf(dbg.model, sizeof(dbg.model), "%s", "throwable hand");
        dbg.block = true;
        CollisionDebug::Sweep& hs = dbg.sweeps[dbg.count++];
        hs.s = hs.e = palm;
        hs.half = kHalf * CollisionScale();
        hs.kind = CollisionDebug::HandTracked;
        if (pull.LengthSqr() > 0.f)
        {
            CollisionDebug::Sweep& ps = dbg.sweeps[dbg.count++];
            ps.s = ps.e = m_HandProxy;
            ps.half = kHalf * CollisionScale();
            ps.kind = CollisionDebug::HandProxy;
        }
        dbg.held = touching;
        StoreCollisionDebug(dbg, body);
    }
    GunHandContactHaptics(touching, pull.Length(), pivot, dt);
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        const DWORD now = GetTickCount();
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Throwable hand held at a surface: %.1f units from the controller, normal %.2f,%.2f,%.2f",
                pull.Length(), normal.x, normal.y, normal.z);
        }
    }
    YawRotate(pull, -yaw);
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_GunLowerAxis = Vector{};
    m_GunLowerDeg = 0.f;
    m_GunLowerAmount = 0.f;
    m_GunLowerShift = pull;
    m_GunWallTouching = touching;
    m_SolidPoseValid = false;
}

void VR::UpdateCrowbarWallBlock(float dt)
{
    (void)dt;
    auto reset = [&]() {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_GunLowerDeg = 0.f;
        m_GunLowerAxis = Vector{};
        m_GunLowerShift = Vector{};
        m_GunLowerAmount = 0.f;
        m_GunWallTouching = false;
        m_CrowbarWallPrevValid = false;
        m_PushGunPrevValid = false;
        m_HandProxyValid = false;
        m_SolidPoseValid = false;
    };
    Vector body{}, startLocal{}, tipLocal{}, hookBase{}, hookTip{};
    DWORD drawnMs = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        body = BodyOrigin();
        // The whole bar, its own near end past the fist to the tip (user
        // 2026-12-01: from the hand only, pushing down led with the
        // unchecked end and went straight through).
        startLocal = m_DrawnCrowbarButtLocal;
        tipLocal = m_DrawnCrowbarTipLocal;
        hookBase = m_DrawnCrowbarHookBaseLocal;
        hookTip = m_DrawnCrowbarHookTipLocal;
        drawnMs = m_DrawnCrowbarMs;
    }
    const bool eligible = bmvr::g_WeaponCollision && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && !m_EmptyHands && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && body.LengthSqr() > 1.f && drawnMs != 0 && GetTickCount() - drawnMs < 1000;
    if (!eligible)
    {
        reset();
        return;
    }

    // The bar where the real controller puts it (the drawn-bar locals are in
    // the drawn controller frame, which the transform moves rigidly).
    Vector pivot{}, cf{}, cr{}, cu{}, rawF{}, rawR{}, rawU{};
    float yaw = 0.f;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
        QAngle::AngleVectors(GunTrackAngRaw(), &cf, &cr, &cu);
        GunBasisRaw(rawF, rawR, rawU);
        yaw = PairYaw();
    }
    const Vector relS = cf * startLocal.x + cr * startLocal.y + cu * startLocal.z;
    const Vector relT = cf * tipLocal.x + cr * tipLocal.y + cu * tipLocal.z;
    Vector tDir = relT;
    const float tipDist = VectorNormalize(tDir);
    if (!(tipDist > 4.f && tipDist < 80.f) || !std::isfinite(tipDist))
    {
        reset();
        return;
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;

    // The crowbar (hand + bar) is one solid piece (user 2026-12-01: turning
    // the bar about a hand that kept moving forward only tilted the hand
    // while the rod slid through): SolidPoseStep.
    auto turnTo = [&](const Vector& d, Vector& axis) -> float {
        axis = CrossProduct(tDir, d);
        const float deg = acosf(std::clamp(tDir.Dot(d), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(axis) < 0.001f)
        {
            axis = cu;
            return 0.f;
        }
        return deg;
    };
    const Vector chest = ShoulderPoint(body, bmvr::g_LeftHanded, scale);   // the gun hand's shoulder
    Vector drawnP{}, drawnD{}, normal{};
    WeaponSweepShape shape;
    {
        Vector along = relT - relS;
        VectorNormalize(along);
        shape.n = 1;
        shape.a[0] = relS;
        // No muzzle margin: the bar's box already reaches its ends (user
        // 2026-12-04: the crowbar's box was too long at the top).
        shape.b[0] = relT;
        shape.half[0] = kBarrelHalf;
        shape.palm = PalmRel(cf, cr, cu);
        // The claw (user 2026-12-04: the hook went through walls).
        const Vector hb = cf * hookBase.x + cr * hookBase.y + cu * hookBase.z;
        const Vector ht = cf * hookTip.x + cr * hookTip.y + cu * hookTip.z;
        if ((ht - hb).LengthSqr() > 1.f && (ht - hb).LengthSqr() < 100.f)
        {
            shape.a[1] = hb;
            shape.b[1] = ht;
            shape.half[1] = kCrowbarHookHalf;
            shape.n = 2;
        }
        AddHandPart(cf, cr, cu, shape);
    }
    LARGE_INTEGER qpc0{}, qpcF{};
    QueryPerformanceCounter(&qpc0);
    m_WallTraceCount = 0;
    bool held = false;
    {
        // Props are solid for the bar as walls are (user 2026-12-13: props
        // the bar passed got stuck on it and spun).
        PropsSolidScope solidProps(this);
        CarrySolidPoseWithProp();
        held = SolidPoseStep(tDir, shape, pivot, tDir, chest, scale, drawnP, drawnD, normal);
    }
    Vector axis{};
    const float turn = held ? turnTo(drawnD, axis) : 0.f;
    // Props the bar rests on get the controller's push past them
    // (vr_prop_push.cpp; a swing also hits them through the melee).
    if (held)
    {
        HeldWeaponPose hp;
        hp.p = drawnP;
        hp.axis = axis;
        hp.deg = turn;
        hp.n = normal;
        hp.target = pivot;
        PushPropsWithShape(shape, pivot, 2, GunHandRole(), &hp);
    }
    else
        PushPropsWithShape(shape, pivot, 2, GunHandRole(), nullptr);
    // Debug view / snapshot / capture: the bar where the controller has it
    // (one extra trace), the hand, the arm and the bar as drawn.
    {
        CollisionDebug dbg;
        dbg.crowbar = true;
        dbg.block = true;
        dbg.held = held;
        dbg.turnDeg = turn;
        std::snprintf(dbg.model, sizeof(dbg.model), "crowbar");
        QueryPerformanceCounter(&qpcF);
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        dbg.us = f.QuadPart ? static_cast<float>((qpcF.QuadPart - qpc0.QuadPart) * 1000000.0 / f.QuadPart) : 0.f;
        dbg.traces = m_WallTraceCount;
        WeaponShapeHit(shape, pivot, Vector{}, 0.f, nullptr, nullptr, &dbg);
        {
            CollisionDebug::Sweep& hs = dbg.sweeps[dbg.count++];
            hs.s = hs.e = pivot + shape.palm;
            hs.half = kHandHalf * CollisionScale();
            hs.kind = CollisionDebug::HandTracked;
        }
        {
            CollisionDebug::Sweep& as = dbg.sweeps[dbg.count++];
            as.s = chest;
            as.e = (held ? drawnP : pivot) + shape.palm;
            as.kind = ArmBlocked(as.s, as.e, kHandSolidHalf) ? CollisionDebug::Hit : CollisionDebug::Arm;
        }
        if (held)
        {
            const bool t = turn != 0.f;
            for (int i = 0; i < shape.n && dbg.count < 16; ++i)
            {
                CollisionDebug::Sweep& ds = dbg.sweeps[dbg.count++];
                ds.s = drawnP + (t ? VectorRotate(shape.a[i], axis, turn) : shape.a[i]);
                ds.e = drawnP + (t ? VectorRotate(shape.b[i], axis, turn) : shape.b[i]);
                ds.half = shape.half[i];
                ds.kind = CollisionDebug::Drawn;
            }
        }
        StoreCollisionDebug(dbg, body);
    }
    const Vector pull = drawnP - pivot;
    const bool touching = held;
    // Haptics as the guns (user 2026-12-04: the crowbar on a railing gave no
    // buzz).
    GunHandContactHaptics(touching, pull.Length(), pivot, dt);
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        const DWORD now = GetTickCount();
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Crowbar wall contact: turn=%.0fdeg pull=%.1fHU normal=%.2f,%.2f,%.2f", turn, pull.Length(),
                normal.x, normal.y, normal.z);
        }
    }
    Vector shift = pull;
    YawRotate(shift, -yaw);
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_GunLowerAxis = Vector(axis.Dot(rawF), axis.Dot(rawR), axis.Dot(rawU));
    m_GunLowerDeg = turn;
    m_GunLowerAmount = 0.f;
    m_GunLowerShift = shift;
    m_GunWallTouching = touching;
}
