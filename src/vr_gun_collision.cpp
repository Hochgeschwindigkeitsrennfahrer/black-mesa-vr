// Gun vs walls: the held gun is traced against the world every input frame.
// Contact pulses the gun hand (GunWallHaptics). GunWallBlock lowers the gun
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
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace
{
    // World + props + glass + grates. No NPCs (bumping a scientist should
    // not shove the gun), no debris (cans), no player clip (invisible).
    constexpr unsigned int kGunWallMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    constexpr float kBarrelHalf = 1.25f;     // hull half size around the barrel (HU)
    constexpr float kMuzzleMargin = 1.f;     // keep the muzzle this far off the surface
    constexpr float kClearMargin = 0.03f;    // lower this much (of the full pose) past the first clear one
    constexpr float kLowerPerSec = 6.f;      // full pose per second, going down
    constexpr float kRaisePerSec = 1.5f;     // and coming back up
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
    // Proxy / solid pose this far off the controller: start over only when
    // the controller's pose is clear and reachable from the chest (the hand
    // came around), or at the teleport distance (user 2026-12-01: at 50 cm
    // it was easy to push through).
    constexpr float kProxyResetM = 0.5f;
    constexpr float kProxyTeleportM = 1.2f;
    constexpr LowerPose kPistolPose{ 0.25f, 0.20f, 0.18f, 0.45f };
    constexpr float kMaxLiftM = 0.5f;        // resting on a table / low wall: lift at most this
    constexpr float kLiftMarginHu = 0.5f;
    constexpr float kUpFacing = 0.6f;        // surface normal z above this = from below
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

bool VR::StepHandProxy(const Vector& target, const Vector& chest, float scale, Vector& normal)
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    CTraceFilterSkipTwoEntities filter(player, vm, 0);
    const Vector mins(-kHandHalf, -kHandHalf, -kHandHalf);
    const Vector maxs(kHandHalf, kHandHalf, kHandHalf);
    auto sweep = [&](const Vector& from, const Vector& to, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, mins, maxs);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
    };
    // Start (or start over after a teleport / level change / stuck proxy):
    // the hand as seen from the chest, in front of any surface between.
    bool restart = !m_HandProxyValid || (m_HandProxy - target).Length() > kProxyTeleportM * scale;
    if (!restart && (m_HandProxy - target).Length() > kProxyResetM * scale)
    {
        CGameTrace tr;
        sweep(chest, target, tr);
        restart = !tr.startsolid && !(tr.fraction < 1.f);
    }
    if (restart)
    {
        CGameTrace tr;
        sweep(chest, target, tr);
        m_HandProxy = (tr.startsolid || !(tr.fraction < 1.f)) ? target : tr.endpos;
        m_HandProxyValid = true;
    }
    // Collide and slide: up to three planes.
    Vector pos = m_HandProxy;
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
        normal = tr.plane.normal;
        pos += normal * 0.05f;
        Vector rest = want - pos;
        rest -= normal * rest.Dot(normal);
        want = pos + rest;
    }
    m_HandProxy = pos;
    return blocked || (pos - target).LengthSqr() > 0.25f;
}

bool VR::SolidPoseStep(const Vector& rawDir, const Vector& relS, const Vector& relT, const Vector& targetP,
    const Vector& targetD, const Vector& chest, float scale, Vector& outP, Vector& outD, Vector& normal)
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    CTraceFilterSkipTwoEntities filter(player, vm, 0);
    const Vector mins(-kBarrelHalf, -kBarrelHalf, -kBarrelHalf);
    const Vector maxs(kBarrelHalf, kBarrelHalf, kBarrelHalf);
    // 0 clear, 1 hit (normal), 2 in solid. The bar turned from rawDir to d.
    auto poseHit = [&](const Vector& hand, const Vector& d, Vector* n) -> int {
        Vector axis = CrossProduct(rawDir, d);
        const float deg = acosf(std::clamp(rawDir.Dot(d), -1.f, 1.f)) * 57.29578f;
        const bool turn = VectorNormalize(axis) > 0.001f && deg > 0.01f;
        const Vector s0 = hand + (turn ? VectorRotate(relS, axis, deg) : relS);
        const Vector t0 = hand + (turn ? VectorRotate(relT, axis, deg) : relT);
        Vector along = t0 - s0;
        if (VectorNormalize(along) < 1.f)
            return 0;
        Ray_t ray;
        ray.Init(s0, t0 + along * kMuzzleMargin, mins, maxs);
        CGameTrace tr{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
        if (tr.startsolid)
            return 2;
        if (tr.fraction < 1.f)
        {
            if (n)
                *n = tr.plane.normal;
            return 1;
        }
        return 0;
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
    if (!restart && (m_SolidPoseP - targetP).Length() > kProxyResetM * scale && poseHit(targetP, targetD, nullptr) == 0)
    {
        Ray_t ray;
        ray.Init(chest, targetP, Vector(-kHandHalf, -kHandHalf, -kHandHalf), Vector(kHandHalf, kHandHalf, kHandHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
        restart = !tr.startsolid && !(tr.fraction < 1.f);
    }
    if (restart)
    {
        m_SolidPoseP = targetP;
        m_SolidPoseD = targetD;
        m_SolidPoseValid = true;
    }
    const Vector p0 = m_SolidPoseP;
    const Vector d0 = m_SolidPoseD;
    outP = targetP;
    outD = targetD;
    bool held = false;
    if (poseHit(p0, d0, nullptr) == 0)
    {
        auto at = [&](float t, Vector& p, Vector& d) {
            p = p0 + (targetP - p0) * t;
            d = lerpDir(d0, targetD, t);
        };
        float clear = 0.f, blocked = -1.f;
        for (int i = 1; i <= kCoarseSteps; ++i)
        {
            const float t = static_cast<float>(i) / kCoarseSteps;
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
    m_SolidPoseP = outP;
    m_SolidPoseD = outD;
    return held;
}

void VR::StoreCollisionDebug(const CollisionDebug& d, const Vector& body)
{
    CollisionDebug rel = d;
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
    if (!cd.ms)
        return "collision none (no gun / crowbar wall check yet)\n";
    static const char* kKind[] = { "clear", "hit", "startsolid", "drawn", "hand", "handproxy", "arm" };
    std::string t;
    char b[320];
    std::snprintf(b, sizeof(b), "collision %s model %s age_ms %lu block %d held %d lower %.2f turn %.1f\n",
        cd.crowbar ? "crowbar" : "gun", cd.model[0] ? cd.model : "-",
        static_cast<unsigned long>(GetTickCount() - cd.ms), cd.block ? 1 : 0, cd.held ? 1 : 0, cd.lower, cd.turnDeg);
    t += b;
    for (int i = 0; i < cd.count && i < 6; ++i)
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
    return t;
}

void VR::CollisionSnapshot()
{
    static int s_n = 0;
    ++s_n;
    Game::logMsg("Collision snapshot %d: map %s, gun lowered %.2f, touching %d", s_n,
        m_CurrentMapName.empty() ? "-" : m_CurrentMapName.c_str(), m_GunLowerAmount, m_GunWallTouching ? 1 : 0);
    LogCollisionLines("Collision snapshot " + std::to_string(s_n), CollisionDebugText());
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
        m_SolidPoseValid = false;
    };

    if (ViewmodelIsCrowbar())
    {
        UpdateCrowbarWallBlock(dt);
        return;
    }
    m_CrowbarWallPrevValid = false;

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

    // The raw (unlowered) gun: the controller's aim point, and the muzzle as
    // drawn taken back through the current lowering. One lock = one pose.
    Vector pivot{}, rel{}, rawF{}, rawR{}, rawU{};
    float yaw = 0.f;
    bool pistol = false;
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
        rel = muzzle - ControllerTrackingToWorld(body, GunTrackPos());
        Vector k{};
        float deg = 0.f;
        if (GunLowerNow(k, deg))
            rel = VectorRotate(rel, k, -deg);
        GunBasisRaw(rawF, rawR, rawU);
        yaw = PairYaw();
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
    CTraceFilterSkipTwoEntities filter(player, vm, 0);
    const Vector mins(-kBarrelHalf, -kBarrelHalf, -kBarrelHalf);
    const Vector maxs(kBarrelHalf, kBarrelHalf, kBarrelHalf);
    // Whole barrel, hand to muzzle (+margin), so a railing across the middle
    // counts as much as a wall at the tip. 0 clear, 1 hit, 2 hand in solid.
    auto barrelHit = [&](const Vector& hand, const Vector& muzzleRel, float* depth, Vector* normal = nullptr,
                         CollisionDebug::Sweep* dbg = nullptr) -> int {
        Vector d = muzzleRel;
        const float len = VectorNormalize(d);
        const float traceLen = len + kMuzzleMargin;
        Ray_t ray;
        ray.Init(hand, hand + d * traceLen, mins, maxs);
        CGameTrace tr{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
        if (dbg)
        {
            dbg->s = hand;
            dbg->e = hand + d * traceLen;
            dbg->half = kBarrelHalf;
            dbg->kind = tr.startsolid ? CollisionDebug::StartSolid
                : tr.fraction < 1.f ? CollisionDebug::Hit : CollisionDebug::Clear;
            dbg->hitPos = tr.endpos;
            dbg->hitNormal = tr.plane.normal;
        }
        if (tr.startsolid)
            return 2;
        if (tr.fraction < 1.f)
        {
            if (depth)
                *depth = (1.f - tr.fraction) * traceLen;
            if (normal)
                *normal = tr.plane.normal;
            return 1;
        }
        return 0;
    };
    const Vector eye = GetViewOrigin(body);
    const Vector chest = eye - Vector(0.f, 0.f, kChestBelowEyeM * scale);
    // Hand proxy: the drawn hand, held on this side of surfaces.
    Vector armNormal{};
    const bool through = bmvr::g_GunWallBlock && StepHandProxy(pivot, chest, scale, armNormal);
    const Vector proxy = bmvr::g_GunWallBlock ? m_HandProxy : pivot;
    // A pose's hand must be reachable from the proxy without passing a surface.
    auto armBlocked = [&](const Vector& hand, Vector* hitPos, Vector* normal = nullptr) -> bool {
        Ray_t ray;
        ray.Init(proxy, hand, Vector(-kHandHalf, -kHandHalf, -kHandHalf), Vector(kHandHalf, kHandHalf, kHandHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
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
    dbg.block = bmvr::g_GunWallBlock;
    const int hit0 = barrelHit(pivot, rel, &depth, &hitNormal, &dbg.sweeps[dbg.count++]);
    {
        CollisionDebug::Sweep& hs = dbg.sweeps[dbg.count++];
        hs.s = hs.e = pivot;
        hs.half = kHandHalf;
        hs.kind = CollisionDebug::HandTracked;
        // The arm: chest to the hand the gun is drawn at (the proxy with GunWallBlock).
        CollisionDebug::Sweep& as = dbg.sweeps[dbg.count++];
        as.s = chest;
        as.e = proxy;
        as.kind = CollisionDebug::Arm;
        if (bmvr::g_GunWallBlock && (proxy - pivot).LengthSqr() > 0.25f)
        {
            CollisionDebug::Sweep& ps = dbg.sweeps[dbg.count++];
            ps.s = ps.e = proxy;
            ps.half = kHandHalf;
            ps.kind = CollisionDebug::HandProxy;
        }
    }
    Vector pull = proxy - pivot;
    // Pushed down onto a table / low wall (surface facing up): lowering would
    // drive the gun further in. Rest on it instead (lift, below).
    const bool fromBelow = (hit0 == 1 && hitNormal.z > kUpFacing) || (through && armNormal.z > kUpFacing);
    const Vector base = proxy;
    const LowerPose& pose = pistol ? kPistolPose : kLongGunPose;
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
    if (eyeAboveFeet > 20.f && eyeAboveFeet < 100.f)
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
        return barrelHit(hand, VectorRotate(rel, axis, fullDeg * a), nullptr) == 0;
    };
    float want = 0.f;
    const int hitBase = through ? barrelHit(base, rel, nullptr) : hit0;
    if (fromBelow)
        want = 0.f;                // resting on it: no lowering (lift below)
    else if (hitBase == 2)
        want = m_GunLowerAmount;   // hand inside the wall: lowering cannot help, hold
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
    }
    const float wantDeg = want * fullDeg;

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
            Game::logMsg("Gun wall contact: %s depth=%.1fHU through=%d below=%d pistol=%d twohand=%d barrel=%.1fHU speed=%.0fHU/s lower=%.2f (%.0f/%.0fdeg) block=%d", model.c_str(),
                depth, through ? 1 : 0, fromBelow ? 1 : 0, pistol ? 1 : 0, m_TwoHandActive ? 1 : 0, barrelLen, speed, want, wantDeg, fullDeg, bmvr::g_GunWallBlock ? 1 : 0);
        }
    }

    if (!bmvr::g_GunWallBlock)
    {
        want = 0.f;
        pull = Vector{};
    }
    float cur = m_GunLowerAmount;
    if (want > cur)
        cur = std::min(want, cur + kLowerPerSec * dt);
    else
        cur = std::max(want, cur - kRaisePerSec * dt);
    if (cur < 0.001f)
        cur = 0.f;
    // Resistance from below: the pose as it will be drawn, lifted straight up
    // just enough that gun and arm stay on top of the surface. Follows the
    // surface each frame (no easing), so it feels solid.
    float lift = 0.f;
    if (bmvr::g_GunWallBlock)
    {
        const Vector up(0.f, 0.f, 1.f);
        const Vector hand0 = base + fullShift * cur;
        const Vector muz = VectorRotate(rel, axis, fullDeg * cur);
        auto blockedFromBelow = [&](float h) -> int {   // 0 clear, 1 from below, 2 other
            const Vector hand = hand0 + up * h;
            Vector n{};
            const int bh = barrelHit(hand, muz, nullptr, &n);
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
    if (bmvr::g_GunWallBlock)
    {
        // Solid gun: the wanted (lowered / lifted) pose is reached from last
        // frame's drawn pose without passing a surface; when lowering cannot
        // clear, the gun stops at the contact instead of clipping.
        Vector targetD = VectorRotate(dir, axis, outDeg);
        VectorNormalize(targetD);
        Vector drawnP{}, drawnD{}, n{};
        held = SolidPoseStep(dir, Vector{}, rel, pivot + shiftW, targetD, chest, scale, drawnP, drawnD, n);
        shiftW = drawnP - pivot;
        outAxis = CrossProduct(dir, drawnD);
        outDeg = acosf(std::clamp(dir.Dot(drawnD), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(outAxis) < 0.001f)
        {
            outAxis = axis;
            outDeg = 0.f;
        }
    }
    // The barrel as it will be drawn, when that is not where the controller has it.
    if (shiftW.LengthSqr() > 0.01f || outDeg > 0.5f)
    {
        CollisionDebug::Sweep& ds = dbg.sweeps[dbg.count++];
        ds.s = pivot + shiftW;
        ds.e = ds.s + (outDeg != 0.f ? VectorRotate(rel, outAxis, outDeg) : rel);
        ds.half = kBarrelHalf;
        ds.kind = CollisionDebug::Drawn;
    }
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
        m_HandProxyValid = false;
        m_SolidPoseValid = false;
    };
    Vector body{}, startLocal{}, tipLocal{};
    DWORD drawnMs = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        body = m_HasStereoBodyOrigin ? m_StereoBodyOrigin : m_SetupOrigin;
        // The whole bar, its own near end past the fist to the tip (user
        // 2026-12-01: from the hand only, pushing down led with the
        // unchecked end and went straight through).
        startLocal = m_DrawnCrowbarButtLocal;
        tipLocal = m_DrawnCrowbarTipLocal;
        drawnMs = m_DrawnCrowbarMs;
    }
    const bool eligible = bmvr::g_GunWallBlock && m_IsVREnabled && m_ControllerPoseValid && m_Game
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

    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    CTraceFilterSkipTwoEntities filter(player, vm, 0);
    const Vector mins(-kBarrelHalf, -kBarrelHalf, -kBarrelHalf);
    const Vector maxs(kBarrelHalf, kBarrelHalf, kBarrelHalf);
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
    const Vector chest = GetViewOrigin(body) - Vector(0.f, 0.f, kChestBelowEyeM * scale);
    Vector drawnP{}, drawnD{}, normal{};
    const bool held = SolidPoseStep(tDir, relS, relT, pivot, tDir, chest, scale, drawnP, drawnD, normal);
    Vector axis{};
    const float turn = held ? turnTo(drawnD, axis) : 0.f;
    // Debug view / snapshot / capture: the bar where the controller has it
    // (one extra trace), the hand, the arm and the bar as drawn.
    {
        CollisionDebug dbg;
        dbg.crowbar = true;
        dbg.block = true;
        dbg.held = held;
        dbg.turnDeg = turn;
        std::snprintf(dbg.model, sizeof(dbg.model), "crowbar");
        {
            CollisionDebug::Sweep& bs = dbg.sweeps[dbg.count++];
            Vector d = relT - relS;
            VectorNormalize(d);
            bs.s = pivot + relS;
            bs.e = pivot + relT + d * kMuzzleMargin;
            bs.half = kBarrelHalf;
            Ray_t ray;
            ray.Init(bs.s, bs.e, mins, maxs);
            CGameTrace tr{};
            tr.fraction = 1.f;
            m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
            bs.kind = tr.startsolid ? CollisionDebug::StartSolid
                : tr.fraction < 1.f ? CollisionDebug::Hit : CollisionDebug::Clear;
            bs.hitPos = tr.endpos;
            bs.hitNormal = tr.plane.normal;
        }
        {
            CollisionDebug::Sweep& hs = dbg.sweeps[dbg.count++];
            hs.s = hs.e = pivot;
            hs.half = kHandHalf;
            hs.kind = CollisionDebug::HandTracked;
        }
        {
            CollisionDebug::Sweep& as = dbg.sweeps[dbg.count++];
            as.s = chest;
            as.e = held ? drawnP : pivot;
            as.kind = CollisionDebug::Arm;
        }
        if (held)
        {
            CollisionDebug::Sweep& ds = dbg.sweeps[dbg.count++];
            const bool t = turn != 0.f;
            ds.s = drawnP + (t ? VectorRotate(relS, axis, turn) : relS);
            ds.e = drawnP + (t ? VectorRotate(relT, axis, turn) : relT);
            ds.half = kBarrelHalf;
            ds.kind = CollisionDebug::Drawn;
        }
        StoreCollisionDebug(dbg, body);
    }
    const Vector pull = drawnP - pivot;
    const bool touching = held;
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
