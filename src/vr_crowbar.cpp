#include "bmvr_prof.h"
#include "vr.h"
#include "vr_ladder_rungs.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "in_buttons.h"

#include "bmvr_flags.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <cstring>
#include "bmvr_seh.h"

namespace
{
    constexpr float kSwingThresholdIps = 400.f; // hlvr_crowbar_swing_threshold
    constexpr float kMotionCheckRateSec = 0.01f;
    constexpr float kSpeedProbePastTipHu = 1.25f;  // swing speed measured here past the hit bar's tip
    constexpr float kBludgeonHullDim = 10.f;
    constexpr float kShaftHullDim = 2.0f;
    // Claw box half for the hit test (the wall check's kCrowbarHookHalf is 1;
    // a little wider here so a claw strike that grazes still lands).
    constexpr float kClawHitHalf = 1.5f;
    constexpr float kCrowbarModelScale = 1.60f;
    constexpr float kCrowbarRefireSec = 0.4f;
    // CrowbarFastRefire (A/B, user 2026-12-10): shorter, but one hit per
    // swing (the swing must slow below the threshold once between hits).
    constexpr float kCrowbarFastRefireSec = 0.25f;
    float CrowbarRefireSec() { return bmvr::g_CrowbarFastRefire ? kCrowbarFastRefireSec : kCrowbarRefireSec; }
    constexpr DWORD kAttackPulseMs = 180;
    constexpr float kSwingSoundIps = 160.f;
    const Vector kGripLocal(-3.f, 0.f, 0.f);

    // HL2VR vr_crowbar.mdl bind-pose attachment "grip" (model space, Source 3x4).
    // Column 0 = attachment forward, column 1 = left, column 2 = up.
    void GripLocalMatrix(VMatrix& out)
    {
        out.Identity();
        out.m[0][0] = 0.f;  out.m[0][1] = 0.f;   out.m[0][2] = 1.f; out.m[0][3] = -3.f;
        out.m[1][0] = 0.f;  out.m[1][1] = -1.f;  out.m[1][2] = 0.f; out.m[1][3] = 0.f;
        out.m[2][0] = 1.f;  out.m[2][1] = 0.f;   out.m[2][2] = 0.f; out.m[2][3] = 0.f;
        out.m[3][0] = 0.f;  out.m[3][1] = 0.f;   out.m[3][2] = 0.f; out.m[3][3] = 1.f;
    }

    // Bone v_crowbar.top in model space (attachment origin is identity on that bone).
    const Vector kTopLocal(15.016f, 0.f, 6.078f);

    void AngleMatrixSource(const QAngle& ang, const Vector& org, VMatrix& out)
    {
        Vector fwd, right, up;
        QAngle::AngleVectors(ang, &fwd, &right, &up);
        out.m[0][0] = fwd.x;   out.m[0][1] = -right.x; out.m[0][2] = up.x; out.m[0][3] = org.x;
        out.m[1][0] = fwd.y;   out.m[1][1] = -right.y; out.m[1][2] = up.y; out.m[1][3] = org.y;
        out.m[2][0] = fwd.z;   out.m[2][1] = -right.z; out.m[2][2] = up.z; out.m[2][3] = org.z;
        out.m[3][0] = 0.f;     out.m[3][1] = 0.f;      out.m[3][2] = 0.f; out.m[3][3] = 1.f;
    }

    void MatrixToOriginAngles(const VMatrix& m, Vector& origin, QAngle& angles)
    {
        origin.x = m.m[0][3];
        origin.y = m.m[1][3];
        origin.z = m.m[2][3];
        Vector fwd(m.m[0][0], m.m[1][0], m.m[2][0]);
        Vector up(m.m[0][2], m.m[1][2], m.m[2][2]);
        QAngle::VectorAngles(fwd, up, angles);
    }

    Vector TransformPoint(const VMatrix& m, const Vector& p)
    {
        return Vector(
            m.m[0][0] * p.x + m.m[0][1] * p.y + m.m[0][2] * p.z + m.m[0][3],
            m.m[1][0] * p.x + m.m[1][1] * p.y + m.m[1][2] * p.z + m.m[1][3],
            m.m[2][0] * p.x + m.m[2][1] * p.y + m.m[2][2] * p.z + m.m[2][3]);
    }

    Vector WorldToYawLocal(const Vector& world, const Vector& body, float yawDeg)
    {
        const Vector d = world - body;
        float s = 0.f, c = 1.f;
        SinCos(DEG2RAD(-yawDeg), &s, &c);
        return Vector(d.x * c - d.y * s, d.x * s + d.y * c, d.z);
    }

    Vector YawLocalToWorld(const Vector& local, const Vector& body, float yawDeg)
    {
        float s = 0.f, c = 1.f;
        SinCos(DEG2RAD(yawDeg), &s, &c);
        return body + Vector(local.x * c - local.y * s, local.x * s + local.y * c, local.z);
    }

    bool NameHas(const char* hay, const char* needle)
    {
        return hay && needle && std::strstr(hay, needle) != nullptr;
    }

    bool LooksLikeSmallMeleeTarget(Game* game, void* ent)
    {
        if (!game || !ent)
            return false;
        auto hit = [](const char* s) -> bool {
            if (!s || !s[0])
                return false;
            return std::strstr(s, "headcrab") || std::strstr(s, "Headcrab")
                || std::strstr(s, "zombie") || std::strstr(s, "Zombie")
                || std::strstr(s, "antlion") || std::strstr(s, "Antlion")
                || std::strstr(s, "manhack") || std::strstr(s, "Manhack")
                || std::strstr(s, "cscanner") || std::strstr(s, "scanner")
                || std::strstr(s, "snark") || std::strstr(s, "houndeye")
                || std::strstr(s, "bullsquid") || std::strstr(s, "ichthy");
        };
        auto* base = static_cast<C_BaseEntity*>(ent);
        return hit(game->GetEntityClientClassName(base)) || hit(game->GetEntityModelName(base));
    }

    // Isolated so DrawPhysicalCrowbar can keep C++ objects with destructors
    // (lock_guard) in the caller. MSVC forbids __try in those functions.
    int DrawPhysicalCrowbarModelSeh(void* modelRender, int flags, void* renderable,
        int entityIndex, void* model, const Vector* origin, const QAngle* angles,
        const float* world3x4)
    {
        if (!modelRender || !model || !origin || !angles)
            return -1;
        auto* render = static_cast<IModelRender*>(modelRender);
        const matrix3x4_t* xform = world3x4
            ? reinterpret_cast<const matrix3x4_t*>(world3x4) : nullptr;
        int drawn = 0;
        BMVR_TRY
        {
            drawn = render->DrawModel(
                flags,
                renderable,
                static_cast<int>(0xFFFFu),
                entityIndex,
                model,
                *origin,
                *angles,
                0,
                0,
                0,
                xform,
                nullptr);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
        return drawn;
    }

    void BuildScaledStudioWorld(const QAngle& ang, const Vector& org, float scale, float out[3][4])
    {
        Vector fwd, right, up;
        QAngle::AngleVectors(ang, &fwd, &right, &up);
        out[0][0] = fwd.x * scale;   out[0][1] = -right.x * scale; out[0][2] = up.x * scale; out[0][3] = org.x;
        out[1][0] = fwd.y * scale;   out[1][1] = -right.y * scale; out[1][2] = up.y * scale; out[1][3] = org.y;
        out[2][0] = fwd.z * scale;   out[2][1] = -right.z * scale; out[2][2] = up.z * scale; out[2][3] = org.z;
    }
}

void VR::EnsurePhysicalCrowbarModel()
{
    if (m_PhysicalCrowbarModel || !m_Game)
        return;
    // RegisterDynamicModel can return before the filesystem has the mdl;
    // retry for a couple of seconds of CreateMove, then give up until LevelInit.
    if (m_PhysicalCrowbarLoadTries >= 180)
        return;
    ++m_PhysicalCrowbarLoadTries;
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    m_PhysicalCrowbarModel = m_Game->FindOrLoadModel("models/weapons/vr_crowbar.mdl");
    QueryPerformanceCounter(&t1);
    if (m_PhysicalCrowbarModel)
        Game::logMsg("Physical crowbar loaded models/weapons/vr_crowbar.mdl tries=%d, %.1f ms",
            m_PhysicalCrowbarLoadTries, static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart));
    else if (m_PhysicalCrowbarLoadTries == 1 || m_PhysicalCrowbarLoadTries == 180)
        Game::logMsg("Physical crowbar model missing (try %d) — keep v_crowbar, HL2VR swing logic still runs",
            m_PhysicalCrowbarLoadTries);
}

bool VR::IsCrowbarWeaponModel(const char* model)
{
    if (!model || !model[0])
        return false;
    return NameHas(model, "crowbar") || NameHas(model, "Crowbar")
        || NameHas(model, "wrench") || NameHas(model, "Wrench");
}

bool VR::IsCrowbarEquipped() const
{
    if (m_EmptyHands || !m_HasHeldWeapon)
        return false;
    return ViewmodelIsCrowbar();
}

bool VR::ComputePhysicalCrowbarPose(Vector& origin, QAngle& angles, Vector& topPos, Vector& topFwd, Vector& shaftStart) const
{
    Vector body{};
    Vector handTracking{};
    QAngle handAng{};
    bool phys = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        if (!m_ControllerPoseValid)
            return false;
        body = BodyOrigin();
        if (m_FreeBar.active)
        {
            const FreeBar& b = m_FreeBar;
            if (!b.held[b.lead]) return false;
            // Where the hands have it, as below: the drawn one stops at what a swing is to hit.
            origin = b.wantCentre;
            shaftStart = b.wantCentre - b.wantAxis*12.25f;
            topPos = b.wantCentre + b.wantAxis*12.25f;
            topFwd = b.wantAxis;
            QAngle::VectorAngles(b.wantFace,b.wantAxis,angles);
            return true;
        }
        phys = m_PhysicalRightTrackingValid;
        handTracking = phys ? m_PhysicalRightPosAbs : m_RightControllerPosAbs;
        handAng = phys ? m_PhysicalRightAngAbs : m_RightControllerAngAbs;
    }
    if (body.LengthSqr() <= 1.f)
        return false;

    const Vector handPos = ControllerTrackingToWorld(body, handTracking);
    VMatrix hand{};
    AngleMatrixSource(handAng, handPos, hand);
    VMatrix grip{};
    GripLocalMatrix(grip);
    VMatrix invGrip = grip.InverseTR();
    VMatrix weapon{};
    hand.MatrixMul(invGrip, weapon);
    MatrixToOriginAngles(weapon, origin, angles);
    float nx = 0.f, ny = 0.f, nz = 0.f, nax = 0.f, nay = 0.f, naz = 0.f;
    ApplyViewmodelNumpadExtras(nx, ny, nz, nax, nay, naz);
    if (fabsf(nax) >= 0.01f || fabsf(nay) >= 0.01f || fabsf(naz) >= 0.01f
        || fabsf(nx) >= 0.01f || fabsf(ny) >= 0.01f || fabsf(nz) >= 0.01f)
    {
        Vector fwd, right, up;
        QAngle::AngleVectors(angles, &fwd, &right, &up);
        fwd = VectorRotate(fwd, up, nay);
        right = VectorRotate(right, up, nay);
        fwd = VectorRotate(fwd, right, nax);
        up = VectorRotate(up, right, nax);
        right = VectorRotate(right, fwd, naz);
        up = VectorRotate(up, fwd, naz);
        QAngle::VectorAngles(fwd, up, angles);
        origin -= fwd * nx;
        origin -= right * ny;
        origin -= up * nz;
        AngleMatrixSource(angles, origin, weapon);
    }
    // Scale the mesh around the grip so the handle stays in the palm while
    // the tip grows. Scaling about the model origin would shove the shaft
    // through the HEV glove.
    const Vector topLocal = kTopLocal * kCrowbarModelScale
        + kGripLocal * (1.f - kCrowbarModelScale);
    topPos = TransformPoint(weapon, topLocal);
    shaftStart = TransformPoint(weapon, kGripLocal);
    topFwd = Vector(weapon.m[0][0], weapon.m[1][0], weapon.m[2][0]);
    if (VectorNormalize(topFwd) <= 0.01f)
        QAngle::AngleVectors(angles, &topFwd, nullptr, nullptr);
    // The crowbar on screen is v_crowbar posed by the viewmodel table, not
    // this HL2VR grip frame; since its hand moved down (76be190) the sweep
    // ran ~9 cm above the drawn bar and wall hits landed high (user,
    // 2026-11-18). Sweep along the bar as last drawn, carried by the
    // controller now.
    Vector startLocal{}, tipLocal{};
    DWORD drawnMs = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        startLocal = m_DrawnCrowbarStartLocal;
        tipLocal = m_DrawnCrowbarTipLocal;
        drawnMs = m_DrawnCrowbarMs;
    }
    if (bmvr::g_CrowbarHitDrawnBar && drawnMs != 0 && GetTickCount() - drawnMs < 1000)
    {
        // The real controller, not the drawn bar: CrowbarWallBlock holds the
        // drawn bar at walls, the swing / hit test keeps working as before.
        Vector ctrl{};
        QAngle ctrlAng{};
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            ctrl = ControllerTrackingToWorld(body, GunTrackPosRaw());
            ctrlAng = GunTrackAngRaw();
        }
        Vector cf, cr, cu;
        QAngle::AngleVectors(ctrlAng, &cf, &cr, &cu);
        const Vector s = ctrl + cf * startLocal.x + cr * startLocal.y + cu * startLocal.z;
        const Vector t = ctrl + cf * tipLocal.x + cr * tipLocal.y + cu * tipLocal.z;
        Vector along = t - s;
        if (VectorNormalize(along) > 1.f)
        {
            shaftStart = s;
            topPos = t;
            topFwd = along;
        }
    }
    return origin.LengthSqr() > 1.f;
}

// The drawn claw (NoteDrawnCrowbarBar's hook locals, the part the wall check
// collides too) where the real controller puts it now, like the bar in
// ComputePhysicalCrowbarPose. False without a fresh drawn sample.
bool VR::CrowbarClawWorld(Vector& base, Vector& tip) const
{
    Vector hb{}, ht{}, body{}, ctrl{};
    QAngle ctrlAng{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        if (m_FreeBar.active)
        {
            const FreeBar& b = m_FreeBar;
            base = b.wantCentre + b.wantAxis*11.5f + b.wantFace*0.5f;
            tip = b.wantCentre + b.wantAxis*11.f + b.wantFace*3.7f;
            return b.held[b.lead];
        }
        if (m_DrawnCrowbarMs == 0 || GetTickCount() - m_DrawnCrowbarMs >= 1000)
            return false;
        hb = m_DrawnCrowbarHookBaseLocal;
        ht = m_DrawnCrowbarHookTipLocal;
        body = BodyOrigin();
        ctrl = ControllerTrackingToWorld(body, GunTrackPosRaw());
        ctrlAng = GunTrackAngRaw();
    }
    const float len2 = (ht - hb).LengthSqr();
    if (!(len2 > 1.f && len2 < 100.f) || body.LengthSqr() <= 1.f)
        return false;
    Vector cf, cr, cu;
    QAngle::AngleVectors(ctrlAng, &cf, &cr, &cu);
    base = ctrl + cf * hb.x + cr * hb.y + cu * hb.z;
    tip = ctrl + cf * ht.x + cr * ht.y + cu * ht.z;
    return true;
}

void VR::NoteDrawnPalm(const Vector& local, const Vector* joints)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    // While the wall check holds or turns the drawn hand, the bones are no
    // longer in the controller's frame: keep the free-hand sample.
    if (m_GunWallTouching && m_DrawnPalmMs != 0)
    {
        m_DrawnPalmMs = GetTickCount();
        return;
    }
    if (local.Length() > 12.f)
        return;
    m_DrawnPalmLocal = local;
    std::copy(joints, joints + std::size(m_DrawnHandJoints), std::begin(m_DrawnHandJoints));
    m_DrawnPalmMs = GetTickCount();
}

bool VR::DrawnHandJoints(const Vector& cf, const Vector& cr, const Vector& cu, Vector* out) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (m_DrawnPalmMs == 0 || GetTickCount() - m_DrawnPalmMs > 1000)
        return false;
    for (const Vector& j : m_DrawnHandJoints)
        *out++ = cf * j.x + cr * j.y + cu * j.z;
    return true;
}

// The hand on the weapon, as parts along its bones (user 2026-12-22: one thick
// box from the wrist to the knuckles). Joints: wrist, then thumb, index,
// middle, ring, pinky, three each. A closed hand: the bones of the palm's two
// sides, the three rows of knuckles across the fingers, the index finger on
// its own (it lies on the trigger) and the thumb. Radii as HandShapeFromJoints.
bool VR::AddHandPart(const Vector& cf, const Vector& cr, const Vector& cu, WeaponSweepShape& shape, bool fist) const
{
    Vector j[16];
    if (!DrawnHandJoints(cf, cr, cu, j))
        return false;
    const float len = (j[7] - j[0]).Length();
    if (!(len > 1.f && len < 12.f))
        return false;
    for (const Vector& p : j)
        if (!((p - j[0]).Length() < 3.f * len))
            return false;
    if (fist)   // guns: one box around it
    {
        if (shape.n >= WeaponSweepShape::kMax)
            return false;
        shape.a[shape.n] = j[0];
        shape.b[shape.n] = j[7];
        shape.half[shape.n++] = std::clamp(len * 0.5f, 1.f, 3.f);
        return true;
    }
    Vector tip = j[6] - j[5];
    VectorNormalize(tip);
    const struct { Vector a, b; float r; } parts[] = {
        { j[0], j[4], 0.17f }, { j[0], j[13], 0.17f },                          // palm
        { j[4], j[13], 0.13f }, { j[8], j[14], 0.11f }, { j[9], j[15], 0.10f }, // knuckles
        { j[4], j[5], 0.10f }, { j[5], j[6] + tip * (0.15f * len), 0.09f },     // index
        { j[1], j[3], 0.14f },                                                  // thumb
    };
    for (const auto& p : parts)
        if (shape.n < WeaponSweepShape::kMax)
        {
            shape.a[shape.n] = p.a;
            shape.b[shape.n] = p.b;
            shape.half[shape.n++] = p.r * len;
        }
    return true;
}

Vector VR::PalmRel(const Vector& cf, const Vector& cr, const Vector& cu) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (m_DrawnPalmMs == 0 || GetTickCount() - m_DrawnPalmMs > 1000)
        return Vector{};
    return cf * m_DrawnPalmLocal.x + cr * m_DrawnPalmLocal.y + cu * m_DrawnPalmLocal.z;
}

void VR::NoteDrawnCrowbarBar(const Vector& startLocal, const Vector& tipLocal, const Vector& buttLocal,
    const Vector& hookBaseLocal, const Vector& hookTipLocal)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_DrawnCrowbarHookBaseLocal = hookBaseLocal;
    m_DrawnCrowbarHookTipLocal = hookTipLocal;
    m_DrawnCrowbarStartLocal = startLocal;
    m_DrawnCrowbarTipLocal = tipLocal;
    m_DrawnCrowbarButtLocal = buttLocal;
    m_DrawnCrowbarMs = GetTickCount();
}

void VR::NoteDrawnCrowbarBone(const Vector (&bone)[4])
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    std::copy(std::begin(bone), std::end(bone), std::begin(m_DrawnCrowbarBone));
}

bool VR::DrawPhysicalCrowbar(void* modelRender, const ModelRenderInfo_t& vmInfo)
{
    thread_local int s_drawDepth = 0;
    if (s_drawDepth > 0)
        return false;
    if (!modelRender || !m_Game || !m_Game->m_ModelRender)
        return false;
    if (IsMenuUp())
        return false;
    const char* infoName = nullptr;
    if (vmInfo.pModel && m_Game->m_ModelInfo)
        infoName = m_Game->m_ModelInfo->GetModelName(vmInfo.pModel);
    if (NameHas(infoName, "vr_crowbar"))
        return false;
    const bool infoCrowbar = NameHas(infoName, "crowbar") || NameHas(infoName, "Crowbar");
    bool heldCrowbar = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        heldCrowbar = NameHas(m_LastViewmodelModel.c_str(), "crowbar")
            || NameHas(m_LastViewmodelModel.c_str(), "Crowbar");
    }
    if (!infoCrowbar && !heldCrowbar)
        return false;
    EnsurePhysicalCrowbarModel();
    if (!m_PhysicalCrowbarModel)
        return false;

    Vector origin{}, top{}, topFwd{}, shaftStart{};
    QAngle angles{};
    if (!ComputePhysicalCrowbarPose(origin, angles, top, topFwd, shaftStart))
        return false;

    int flags = vmInfo.flags;
    if (flags == 0)
        flags = 1; // STUDIO_RENDER
    const Vector drawOrigin = origin + (shaftStart - origin) * (1.f - kCrowbarModelScale);
    float world3x4[3][4]{};
    BuildScaledStudioWorld(angles, drawOrigin, kCrowbarModelScale, world3x4);
    ++s_drawDepth;
    const int drawn = DrawPhysicalCrowbarModelSeh(
        modelRender,
        flags,
        nullptr,
        -1,
        m_PhysicalCrowbarModel,
        &drawOrigin,
        &angles,
        &world3x4[0][0]);
    --s_drawDepth;
    if (drawn < 0)
    {
        Game::logMsg("Physical crowbar DrawModel SEH — disabling mesh swap");
        m_PhysicalCrowbarModel = nullptr;
        m_PhysicalCrowbarLoadTries = 180;
        return false;
    }
    static int s_drawLog;
    if (s_drawLog < 6)
    {
        Game::logMsg("Physical crowbar DrawModel origin=(%.1f,%.1f,%.1f) drawn=%d",
            origin.x, origin.y, origin.z, drawn);
        ++s_drawLog;
    }
    return true;
}

bool VR::TryGetMeleeContact(MeleeContact& out) const
{
    if (!m_MeleeBladeAnglesValid || GetTickCount() > m_MeleeAttackUntilMs + 50)
        return false;
    out = m_MeleeContact;
    return out.reach > 0.f;
}

// A crowbar hit holds IN_ATTACK for kAttackPulseMs. A grab at the hip right
// after (or during) a swing switched weapons inside that pulse, and quick draw
// let the new gun fire 0.12 s after the switch: crouched in a vent the hand on
// its way to the pistol hip struck the floor, and the pistol fired at once
// (user 2026-12-08, log: MotionSwing hit, then "first shot 0.13 s after the
// switch" with no trigger press). The viewmodel still shows the crowbar for a
// few frames after the switch goes out, so new hits wait out the refire time.
void VR::CancelMeleeForWeaponSwitch()
{
    const DWORD nowMs = GetTickCount();
    const DWORD until = m_MeleeAttackUntilMs;
    if (nowMs < until)
        Game::logMsg("Weapon switch: crowbar hit pulse dropped (%u ms left)", static_cast<unsigned>(until - nowMs));
    m_MeleeAttackUntilMs = 0;
    m_CrowbarNextAttackMs = nowMs + static_cast<DWORD>(CrowbarRefireSec() * 1000.f);
}

bool bmvr::FreeCrowbar(uint32_t controllerFamily)
{
    return g_FreeCrowbar >= 1.5f || (g_FreeCrowbar >= 0.5f && (controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_FRAME
        || controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_KNUCKLES));
}

bool VR::FreeCrowbarOn() const
{
    return bmvr::FreeCrowbar(m_ControllerFamily);
}

bool VR::FreeBarAway() const
{
    return FreeBarActive() && !FreeBarInHand(bmvr::g_LeftHanded ? 0 : 1);
}

bool VR::BarGrabFree(int h) const
{
    const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
    return !m_ItemAtHand[s].load() && !m_GripGrab[h] && !HandHoldsProp(h==0) && !m_ValvePin[h].valid && !m_LadderPin[h].valid;
}

// The gun hand's holster zone that takes the crowbar: its own, or a Dynamic one when it has none. -1 = none there.
int VR::BarSlotAt(const Vector& pos) const
{
    constexpr int kCrowbar = 0;   // bmvr::GestureWeaponParts
    bool home = false;
    for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
        home = home || static_cast<int>(std::lround(bmvr::g_GestureRight[z])) == kCrowbar;
    for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
    {
        const int set = static_cast<int>(std::lround(bmvr::g_GestureRight[z]));
        if ((set == kCrowbar || (set == bmvr::kGestureDynamic && !home)) && PointInSlotZone(pos, z, false, 0.03f))
            return z;
    }
    return -1;
}

// The trigger on the crowbar that is lit: it comes to that hand, as an item does. A hand that has the crowbar uses nothing else.
void VR::TakeBarOnTrigger(bool& leftUse, bool& rightUse)
{
    static bool s_was[2], s_lock[2];
    bool* use[2] = { &leftUse, &rightUse };
    for (int h = 0; h < 2; ++h)
    {
        const bool pressed = *use[h], edge = pressed && !s_was[h];
        s_was[h] = pressed;
        s_lock[h] = s_lock[h] && pressed;
        const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
        // Lit until just before the press counts: the squeeze moves the aim.
        const bool lit = m_BarLit[s].load() || (!m_PickupTarget[s].load() && m_BarLitMs[s].load()
            && GetTickCount() - m_BarLitMs[s].load() <= 250);
        if (edge && lit && FreeBarActive() && !FreeBarInHand(0) && !FreeBarInHand(1))
        {
            s_lock[h] = true;
            m_BarPull.store(h + 1);
            Buzz(bmvr::haptics::Ev::Hover, h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
        }
        if (s_lock[h] || FreeBarInHand(h))
            *use[h] = false;
    }
}

bool VR::BarWins(int h, const Vector& pos, const Vector& aim, const Vector& sight, float other, bool prop, bool& lit, float& nearness, float& gap)
{
    lit = false;
    gap = 1e9f;
    Vector centre, axis;
    bool loose;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        const FreeBar& b = m_FreeBar;
        const bool main = h == (bmvr::g_LeftHanded ? 0 : 1);
        if (!FreeCrowbarOn() || !ViewmodelIsCrowbar() || GunOutOfSight() || !m_HasHeldWeapon || b.fly >= 0 || b.held[h]
            || (!b.active && (main || b.axis.LengthSqr() < 0.5f)))
            return false;
        loose = b.active && !b.held[0] && !b.held[1];
        centre = b.centre;
        axis = b.axis;
    }
    // The constants of the items' own choice (UpdatePickupTargets).
    constexpr float kTouch = 5.f, kThick = 1.5f, kRay = 2.f, kCone = 0.16f, kAimed = 10.f;
    gap = (pos - centre - axis * std::clamp((pos - centre).Dot(axis), -12.25f, 12.25f)).Length();
    const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
    const float keep = m_BarLit[s].load() ? 1.1f : 1.f;
    const float reach = PickupReach();
    const float touch = gap < (kTouch + 0.5f) * keep ? gap * 0.01f : 1e9f;
    float score = touch;
    Vector at = centre + axis * std::clamp((pos - centre).Dot(axis), -12.25f, 12.25f);
    if (!loose)
        score -= score < 1.f ? kAimed : 0.f;   // on what the other hand has: that one is meant
    else
        for (int i = -6; i <= 6; ++i)
        {
            const Vector p = centre + axis * (i * 2.04f), d = p - pos;
            const float along = d.Dot(aim), perp = (d - aim * along).Length(), dist = d.Length();
            if (along <= 0.f || (touch > 1.f && !bmvr::g_FreeCrowbarPull) || dist > (reach + kThick) * keep)
                continue;
            const float allowed = (kThick + kRay + along * kCone) * keep;
            if (perp > allowed)
                continue;
            const float v = std::min(perp / allowed + dist / reach * 0.5f, touch) * (keep > 1.f ? 0.7f : 1.f) - (!prop && perp <= kThick + kRay * keep ? kAimed : 0.f);
            if (v < score)
            {
                score = v;
                at = p;
            }
        }
    if (score > 1e8f || score >= other || !BarInSight(sight, at))
        return false;
    lit = loose;
    nearness = std::clamp(1.f - gap / reach, 0.f, 1.f);
    return true;
}

// A single rigid shaft. Coordinates are Source units from its midpoint, positive toward the hook.
// The engine item stays in inventory. Holstering ends this local simulation.
// Freshly drawn it is the game's own weapon in the gun hand, drawn, posed and swung as without any of this (not active). The
// simulation takes over where it is then seen, when the other hand takes hold of it.
// In one hand it stays like any other weapon, squeezed or not (user 2027-01-01: whether it stayed was a guess). Only two hands
// drop it, by opening together. One hand letting go at a holster puts it away.
void VR::StepFreeBar(const Vector& body)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    FreeBar& b = m_FreeBar;
    const DWORD now = GetTickCount();
    const bool valid[2] = {m_LeftControllerTrackingValid, m_PhysicalRightTrackingValid};
    const int main = bmvr::g_LeftHanded ? 0 : 1;
    // Always followed, so the squeeze that drew it is none on the crowbar itself.
    bool pressed[2]{};
    for (int h=0; h<2; ++h)
    {
        if (!valid[h]) continue;
        const bool closed = PhysicalGripValue(h) > (b.down[h] ? 0.32f : 0.60f);
        pressed[h] = closed && !b.down[h];
        b.down[h] = closed;
    }
    auto inHand = [&]() {   // back to the drawn weapon
        FreeBar clean;
        clean.down[0] = b.down[0];
        clean.down[1] = b.down[1];
        clean.bone = b.bone;
        clean.sinceMs = clean.tick = now;
        b = clean;
        m_FreeBarMask.store(0);
        m_BarPull.store(0);
        m_BarStow.store(0);
        m_BarRecall.store(false);
    };
    // The game puts its weapon away while a hand carries something: a crowbar not in the gun hand stays where it is meanwhile.
    const bool putAway = m_EmptyHands || (m_GunHolsteredForCarry && !(b.active && !b.held[main]));
    if (!FreeCrowbarOn() || !ViewmodelIsCrowbar() || putAway || !m_HasHeldWeapon || !m_Game || m_VrPhase == VrPhase::Loading
        || (b.active && b.epoch != m_LoadEpoch))
    {
        inHand();
        return;
    }
    if (MenuGameplayBlocked() || m_WeaponMenuOpen || !m_ControllerPoseValid || body.LengthSqr() < 1.f) return;
    if ((!b.active && !valid[main]) || (b.held[0] && !valid[0]) || (b.held[1] && !valid[1]))
    {
        m_CrowbarLastMotionCheckMs = 0;
        return;
    }
    if (m_BarRecall.exchange(false) && b.active && !b.held[0] && !b.held[1])
    {
        inHand();
        Game::logMsg("Free crowbar: back in the gun hand from its holster");
        return;
    }
    Vector f[2], r[2], u[2], p[2];
    for (int h = 0; h < 2; ++h)
    {
        QAngle::AngleVectors(h ? m_PhysicalRightAngAbs : m_LeftControllerAngAbs, &f[h], &r[h], &u[h]);
        p[h] = ControllerTrackingToWorld(body, h ? m_PhysicalRightPosAbs : m_LeftControllerPosAbs);
    }
    auto local = [&](Vector v, int h) { return Vector(v.Dot(f[h]), v.Dot(r[h]), v.Dot(u[h])); };
    auto world = [&](Vector v, int h) { return f[h]*v.x + r[h]*v.y + u[h]*v.z; };
    auto remember = [&]() {
        b.localAxis = local(b.axis, b.lead);
        b.localFace = local(b.face, b.lead);
    };
    const float dt = std::min(0.05f, (now - b.tick) * 0.001f);
    b.tick = now;
    bool changed = false;
    // As drawn, in that hand (the other hand: mirrored).
    auto holdPose = [&](int h, Vector& centre, Vector& axis, Vector& face) {
        auto side = [&](Vector v) { if (h != main) v.y = -v.y; return world(v, h); };
        centre = p[h] + side(m_BarHold.centre);
        axis = side(m_BarHold.axis);
        face = side(m_BarHold.face);
        VectorNormalize(axis);
        face -= axis*axis.Dot(face);
        VectorNormalize(face);
    };
    // Hand h holds the bar where it is now, at the place nearest to the hand.
    auto takeAsIs = [&](int h) {
        b.at[h] = std::clamp((p[h]-b.centre).Dot(b.axis), -10.f, 9.f);
        b.off[h] = local(b.centre + b.axis*b.at[h] - p[h], h);
        b.held[h] = true;
        b.lead = h;
        remember();
    };
    auto letGo = [&](int h) {   // true: into the holster instead, or still waiting for that
        if (b.stowMs)
        {
            if (now - b.stowMs < 400) return true;
            m_BarStow.store(0);
            b.stowMs = 0;
            return false;
        }
        const int zone = bmvr::g_FreeCrowbarStow ? BarSlotAt(h ? m_PhysicalRightPosAbs : m_LeftControllerPosAbs) : -1;
        if (zone < 0) return false;
        m_BarStow.store(zone + 1);
        b.stowMs = now ? now : 1;
        return true;
    };
    if (pressed[0] || pressed[1])
    {
        b.stowMs = 0;
        m_BarStow.store(0);
    }
    if (!b.active)
    {
        const Vector prev = b.centre;
        const bool had = b.axis.LengthSqr() > 0.5f;
        // Where it was last drawn, in the gun controller's frame (NoteDrawnCrowbarBone: columns x, y, z = along the bar, origin).
        const bool drawn = m_DrawnCrowbarMs != 0 && now - m_DrawnCrowbarMs < 300 && now - b.sinceMs > 100
            && std::fabs(m_DrawnCrowbarBone[2].LengthSqr() - 1.f) < 0.2f;
        if (drawn)
        {
            Vector cf, cr, cu;
            QAngle::AngleVectors(GunTrackAngRaw(), &cf, &cr, &cu);
            auto out = [&](const Vector& v) { return cf*v.x + cr*v.y + cu*v.z; };
            b.axis = out(m_DrawnCrowbarBone[2]);
            b.face = out(m_DrawnCrowbarBone[1]) * -1.f;
            b.centre = ControllerTrackingToWorld(body, GunTrackPosRaw()) + out(m_DrawnCrowbarBone[3]) - b.face*1.5f;
            VectorNormalize(b.axis);
            // Settled, and not in a swing: how it is held, for a crowbar that comes back to a hand.
            if (now - b.sinceMs > 1500 && !m_GunWallTouching && now > m_MeleeAttackUntilMs + 1000)
            {
                const BarHold seen{ local(b.centre - p[main], main), local(b.axis, main), local(b.face, main) };
                if (seen.centre.Length() < 15.f)
                    m_BarHold = seen;
            }
        }
        else
            holdPose(main, b.centre, b.axis, b.face);
        if (had && dt > 0.f)
        {
            Vector v = (b.centre-prev)*(1.f/dt);
            const float speed = v.Length();
            if (speed > 350.f) v = v*(350.f/speed);
            b.velocity = b.velocity + (v-b.velocity)*std::min(1.f,dt*24.f);
        }
        // Not the squeeze that drew it: the weapon can be there before that one was seen here.
        b.gripped = b.gripped || (pressed[main] && now - b.sinceMs > 200);
        if (b.gripped && !b.down[main] && !letGo(main))
            b.gripped = false;
        const int o = 1-main;
        const float at = std::clamp((p[o]-b.centre).Dot(b.axis), -10.f, 9.f);
        const bool taken = pressed[o] && BarGrabFree(o) && (p[o] - b.centre - b.axis*at).Length() <= 5.5f;
        if (!taken)
            return;
        b.epoch = m_LoadEpoch;
        b.active = changed = true;
        takeAsIs(main);
        b.sticky[main] = !b.down[main];
    }
    int pull = m_BarPull.exchange(0);
    // The grip at a crowbar no hand has is the same as the trigger on it: it settles into the normal hold and stays in that
    // hand when it opens (user 2027-01-01, both hands alike).
    for (int h=0; h<2 && !pull; ++h)
        if (!changed && pressed[h] && !b.held[0] && !b.held[1] && BarGrabFree(h)
            && (p[h] - b.centre - b.axis*std::clamp((p[h]-b.centre).Dot(b.axis), -10.f, 9.f)).Length() <= 5.5f)
            pull = h+1;
    if (pull && !b.held[0] && !b.held[1] && b.fly < 0 && valid[pull-1])
    {
        b.fly = pull-1;
        b.flyMs = now;
        b.flyCentre = b.centre;
        b.flyAxis = b.axis;
        b.flyFace = b.face;
        b.flyDur = static_cast<DWORD>(std::min(350.f, 120.f + 90.f*(p[b.fly]-b.centre).Length()/39.37f));
        b.velocity = Vector{};
    }
    if (b.fly >= 0)
    {
        const int h = b.fly;
        if (!valid[h])
            b.fly = -1;
        else
        {
            const float t = std::min(1.f, static_cast<float>(now-b.flyMs)/static_cast<float>(b.flyDur));
            const float k = t*t*(3.f-2.f*t);
            Vector centre, axis, face;
            holdPose(h, centre, axis, face);
            b.centre = b.flyCentre + (centre-b.flyCentre)*k;
            b.axis = b.flyAxis + (axis-b.flyAxis)*k;
            b.face = b.flyFace + (face-b.flyFace)*k;
            if (VectorNormalize(b.axis) < 0.05f) b.axis = axis;
            b.face -= b.axis*b.axis.Dot(b.face);
            if (VectorNormalize(b.face) < 0.05f) b.face = CrossProduct(b.axis, std::fabs(b.axis.z)<0.8f ? Vector(0,0,1) : Vector(1,0,0));
            VectorNormalize(b.face);
            b.pin[0].valid = b.pin[1].valid = false;
            if (t < 1.f)
            {
                m_FreeBarMask.store(4u | (1u << h));
                return;
            }
            Game::logMsg("Free crowbar: came to the %s hand", h ? "right" : "left");
            if (h == main)
            {
                inHand();
                return;
            }
            b.fly = -1;
            takeAsIs(h);
            b.sticky[h] = changed = true;
            b.cameMs = now;
        }
    }
    for (int h=0; h<2; ++h)
    {
        // Not a squeeze that belongs to the pickup itself (the gun hand: gripped, above).
        if (pressed[h] && !(h != main && b.sticky[h] && b.cameMs && now - b.cameMs < 200)) b.sticky[h] = false;
        if (!b.held[h] || b.down[h] || b.sticky[h] || !valid[h]) continue;
        if (!b.held[1-h])
        {
            if (letGo(h)) continue;
            if (!b.partMs || now - b.partMs > 250)
            {
                b.sticky[h] = true;
                continue;
            }
        }
        b.partMs = b.held[1-h] ? (now ? now : 1) : 0;
        b.held[h] = false;
        b.off[h] = Vector{};
        changed = true;
        if (b.held[1-h])
        {
            b.lead = 1-h;
            remember();
        }
    }
    for (int h=0; h<2; ++h)
    {
        if (!pressed[h] || b.held[h] || !BarGrabFree(h)) continue;
        const Vector d = p[h] - b.centre;
        const float at = std::clamp(d.Dot(b.axis), -10.f, 9.f);
        if ((d - b.axis*at).Length() > 5.5f) continue;
        const int o = 1-h;
        const bool handOver = b.held[o] && b.sticky[o] && !b.down[o];   // that hand is open: it goes to this one
        if (b.held[o] && !handOver && std::fabs(at-b.at[o]) < 2.8f) continue;
        b.at[h] = at;
        b.off[h] = Vector{};
        b.held[h] = true;
        changed = true;
        b.partMs = 0;
        b.sticky[o] = false;
        if (handOver)
            b.held[o] = false;
        if (!b.held[o])
        {
            b.lead = h;
            remember();
        }
    }
    const int lead = b.lead, other = 1-lead;
    const Vector hand[2] = {p[0] + world(b.off[0],0), p[1] + world(b.off[1],1)};
    if (b.velocity.LengthSqr() > 20.f*20.f) b.movedMs = now;
    if (b.held[lead])
    {
        // Only where the hands want it. Where it is drawn: UpdateFreeBarWallBlock, this same frame.
        const Vector prev = b.wantCentre;
        b.wantAxis = world(b.localAxis, lead);
        b.wantFace = world(b.localFace, lead);
        if (b.held[other])
        {
            Vector line = (hand[other] - hand[lead]) * (b.at[other] > b.at[lead] ? 1.f : -1.f);
            if (VectorNormalize(line) > 2.f) b.wantAxis = line;
        }
        b.wantCentre = hand[lead] - b.wantAxis*b.at[lead];
        if (b.held[other])
            b.wantCentre = (b.wantCentre + hand[other] - b.wantAxis*b.at[other])*0.5f;
        b.wantFace -= b.wantAxis*b.wantAxis.Dot(b.wantFace);
        if (VectorNormalize(b.wantFace) < 0.01f)
        {
            b.wantFace = CrossProduct(b.wantAxis, std::fabs(b.wantAxis.z)<0.8f ? Vector(0,0,1) : Vector(1,0,0));
            VectorNormalize(b.wantFace);
        }
        b.regrip |= changed;
        if (changed) b.velocity = Vector{};
        else if (dt > 0.f)
        {
            Vector v = (b.wantCentre-prev)*(1.f/dt);
            const float speed = v.Length();
            if (speed > 350.f) v = v*(350.f/speed);
            b.velocity = b.velocity + (v-b.velocity)*std::min(1.f,dt*24.f);
        }
    }
    else if (dt > 0.f && m_Game->m_EngineTrace && m_Game->m_EngineClient)
    {
        // Sweep both ends and the centre. Gravity tips a shaft resting on just one end.
        CTraceFilterSkipSelf filter(m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer()), 0);
        b.velocity.z -= 600.f*dt;
        Vector delta = b.velocity*dt;
        float best = 1.f;
        Vector normal{};
        for (float x : {-12.f,0.f,12.f})
        {
            const Vector a = b.centre + b.axis*x;
            Ray_t ray;
            ray.Init(a,a+delta,Vector(-1,-1,-1),Vector(1,1,1));
            CGameTrace tr{};
            tr.fraction = 1.f;
            TraceRayProps(ray,MASK_SHOT_HULL,&filter,&tr);
            if (tr.allsolid || tr.startsolid) continue;
            if (tr.fraction < best) { best = tr.fraction; normal = tr.plane.normal; }
        }
        b.centre += delta*best;
        if (best < 1.f)
        {
            b.velocity = (b.velocity - normal*b.velocity.Dot(normal))*0.70f;
            if (normal.z > 0.6f)
            {
                Vector flat = b.axis - normal*b.axis.Dot(normal);
                if (VectorNormalize(flat) < 0.01f) flat = b.face;
                b.axis += (flat-b.axis)*std::min(1.f,dt*14.f);
                VectorNormalize(b.axis);
            }
        }
    }
    DrawFreeBarAt(b.centre, b.axis, b.face);
    m_FreeBarMask.store(4u | (b.held[0] ? 1u : 0u) | (b.held[1] ? 2u : 0u));
    if (changed)
    {
        m_CrowbarLastMotionCheckMs = 0;
        m_CrowbarPrevStrikeValid = false;
        m_MeleeAttackUntilMs = 0;
        Game::logMsg("Free crowbar: left=%d right=%d grips=%.1f/%.1f", b.held[0], b.held[1], b.at[0], b.at[1]);
    }
}

// The bar as drawn, and the hands on it.
void VR::DrawFreeBarAt(const Vector& centre, const Vector& axis, const Vector& face)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    FreeBar& b = m_FreeBar;
    b.centre = centre;
    b.axis = axis;
    b.face = face - axis*axis.Dot(face);
    if (VectorNormalize(b.face) < 0.01f)
    {
        b.face = CrossProduct(b.axis, std::fabs(b.axis.z)<0.8f ? Vector(0,0,1) : Vector(1,0,0));
        VectorNormalize(b.face);
    }
    for (int h=0; h<2; ++h)
    {
        LadderPin& pin = b.pin[h];
        pin.valid = pin.hasAxis = b.held[h];
        pin.axis = b.axis;
        pin.world = pin.rung = b.centre + b.axis*b.at[h];
        pin.out = b.face;
    }
}

// Bone to world, 3x4 rows. The shaft is at y=1.5, the hook points toward -Y.
void VR::BarBone(float* m) const
{
    const FreeBar& b = m_FreeBar;
    const Vector y = b.face * -1.f, x = CrossProduct(y,b.axis);
    const Vector cols[] = {x,y,b.axis,b.centre-y*1.5f};
    for (int c=0;c<4;++c)
    {
        m[c]=cols[c].x; m[c+4]=cols[c].y; m[c+8]=cols[c].z;
    }
}

bool VR::PoseFreeBar(float* bones, int count, int bar)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    auto& b = m_FreeBar;
    b.bone = bar;
    if (!b.active || bar < 0 || bar >= count) return false;
    // Only crowbar_new carries the rigid mesh.
    float pose[12];
    BarBone(pose);
    for (int i=0;i<count;++i)
        for (int k=0;k<12;++k)
            bones[i*12+k] = i==bar || k%4==3 ? pose[k] : 0.f;
    return true;
}

void VR::UpdateCrowbarMelee()
{
    BMVR_PROF("vr UpdateCrowbarMelee");
    const bool attackWindow = GetTickCount() < m_MeleeAttackUntilMs;
    if (!m_ControllerPoseValid || !m_Game)
    {
        m_PerformingMelee = false;
        m_MeleeBladeAnglesValid = false;
        m_CrowbarLastMotionCheckMs = 0;
        return;
    }

    EnsurePhysicalCrowbarModel();

    // Same crowbar/wrench test as IsCrowbarWeaponModel, classified once in
    // NoteViewmodelModel; the old per-frame std::string copy of the model
    // path under m_ControllerMutex heap-allocated every Present.
    if (!ViewmodelIsCrowbar() || GunOutOfSight() || (m_FreeBar.active && !m_FreeBar.held[m_FreeBar.lead]))
    {
        m_MeleeNewSwing = true;
        m_MeleeHitEntity = nullptr;
        m_PerformingMelee = false;
        m_MeleeBladeAnglesValid = false;
        m_CrowbarLastMotionCheckMs = 0;
        VectorClear(m_CrowbarPrevTipLocal);
        m_CrowbarPrevStrikeValid = false;
        return;
    }

    Vector origin{}, top{}, topFwd{}, shaftStart{};
    QAngle angles{};
    if (!ComputePhysicalCrowbarPose(origin, angles, top, topFwd, shaftStart))
    {
        m_PerformingMelee = attackWindow;
        return;
    }

    Vector body = BodyOrigin();
    const float yaw = GetViewAngle().y;
    // Swing speed at the model's end: the hit bar's tip sits 1.25 u in
    // (collision box half, c9243ff), which cut the measured speed ~7% and made
    // a hit need a harder swing (user 2026-12-07).
    const Vector tipLocal = WorldToYawLocal(top + topFwd * kSpeedProbePastTipHu, body, yaw);

    // The parts that strike, as drawn (the same bar and claw the wall check
    // collides): the bar's tip, its middle, the claw's end. Kept per motion
    // sample relative to the body and view yaw, so the swept test below
    // covers the swing itself, not walking or a snap turn.
    Vector clawBase{}, clawTip{};
    const bool haveClaw = CrowbarClawWorld(clawBase, clawTip);
    enum { kStrikeTip, kStrikeMid, kStrikeClaw, kStrikeCount };
    const Vector strike[kStrikeCount] = { top, (shaftStart + top) * 0.5f, haveClaw ? clawTip : top };
    const int nStrike = haveClaw ? 3 : 2;
    auto noteSample = [&](DWORD at) {
        m_CrowbarPrevTipLocal = tipLocal;
        m_CrowbarLastMotionCheckMs = at;
        for (int i = 0; i < kStrikeCount; ++i)
            m_CrowbarPrevStrikeLocal[i] = WorldToYawLocal(strike[i], body, yaw);
        m_CrowbarPrevStrikeValid = haveClaw;   // a claw that comes and goes: no sweep from a stand-in
    };

    const DWORD nowMs = GetTickCount();
    if (m_CrowbarNextAttackMs != 0 && nowMs < m_CrowbarNextAttackMs)
    {
        noteSample(nowMs);
        m_PerformingMelee = attackWindow;
        if (!m_PerformingMelee)
            m_MeleeBladeAnglesValid = false;
        return;
    }

    if (m_CrowbarPrevTipLocal.LengthSqr() <= 0.01f || m_CrowbarLastMotionCheckMs == 0)
    {
        noteSample(nowMs);
        m_PerformingMelee = attackWindow;
        return;
    }

    float dt = static_cast<float>(nowMs - m_CrowbarLastMotionCheckMs) * 0.001f;
    if (dt < kMotionCheckRateSec)
    {
        m_PerformingMelee = attackWindow;
        return;
    }
    // After a gap (a hitch, a load) the last sample is too old to sweep from.
    const bool sweepOk = m_CrowbarPrevStrikeValid && dt <= 0.08f;
    if (dt > 0.08f)
        dt = 0.08f;

    Vector motion = tipLocal - m_CrowbarPrevTipLocal;
    const float distHu = VectorNormalize(motion);
    const float velocityIps = distHu / dt;
    const bool isSwinging = velocityIps > kSwingThresholdIps && distHu > 0.05f;

    Vector prevStrike[kStrikeCount];
    for (int i = 0; i < kStrikeCount; ++i)
        prevStrike[i] = YawLocalToWorld(m_CrowbarPrevStrikeLocal[i], body, yaw);
    noteSample(nowMs);

    if (!isSwinging)
    {
        m_MeleeNewSwing = true;
        m_PerformingMelee = attackWindow;
        if (!m_PerformingMelee)
            m_MeleeBladeAnglesValid = false;
        return;
    }

    Vector dir{};
    {
        float s = 0.f, c = 1.f;
        SinCos(DEG2RAD(yaw), &s, &c);
        dir.x = motion.x * c - motion.y * s;
        dir.y = motion.x * s + motion.y * c;
        dir.z = motion.z;
    }
    if (VectorNormalize(dir) <= 0.01f)
        dir = topFwd;

    // Contact, from the crowbar as drawn (user 2026-12-12: hit with the tip
    // the model collides with). Before, one snapshot per sample: a box round
    // the bar to 3 u past its tip, a line along the swing at the tip and a
    // big box for small enemies. A fast swing (4-8 u between samples) could
    // pass a thin target, and the claw never hit. Now, in order:
    //  1. swept: the bar's tip, its middle and the claw's end, each from
    //     where the last sample had it to now (first contact on the path);
    //  2. the bar and the claw where they are now (already touching);
    //  3. the small-enemy assist (headcrabs, snarks ...), as before.
    const Vector shaftEnd = top;
    C_BaseEntity* player = nullptr;
    if (m_Game->m_EngineClient)
        player = m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer());
    // The bar as drawn goes through these too (HandWallFilter): no strike on an open gun rack's unseen front.
    class StrikeFilter : public CTraceFilterSkipSelf
    {
    public:
        using CTraceFilterSkipSelf::CTraceFilterSkipSelf;
        TraceType GetTraceType() const override
        {
            return bmvr::staticprops::HasMisplaced() ? TraceType::TRACE_EVERYTHING_FILTER_PROPS : TraceType::TRACE_EVERYTHING;
        }
        bool ShouldHitEntity(IHandleEntity* e, int mask) override
        {
            return CTraceFilterSkipSelf::ShouldHitEntity(e, mask) && !bmvr::staticprops::IsMisplaced(e);
        }
    } filter(player, 0);
    CGameTrace tr{};
    tr.fraction = 1.f;
    tr.m_pEnt = nullptr;
    bool hit = false;
    bool assist = false;
    bool onShaft = false;   // contact on the bar's box skin: aim at its centre line
    const char* part = "";
    auto traceBox = [&](const Vector& a, const Vector& b, float half, CGameTrace& out) -> bool {
        Ray_t ray;
        if (half > 0.f)
            ray.Init(a, b, Vector(-half, -half, -half), Vector(half, half, half));
        else
            ray.Init(a, b);
        out.fraction = 1.f;
        out.m_pEnt = nullptr;
        TraceRayProps(ray, MASK_SHOT_HULL, &filter, &out);
        return out.fraction < 1.f && out.m_pEnt && out.m_pEnt != player;
    };
    if (m_Game->m_EngineTrace)
    {
        static const char* const kPartName[kStrikeCount] = { "tip", "bar", "claw" };
        if (sweepOk)
        {
            float best = 2.f;
            for (int i = 0; i < nStrike; ++i)
            {
                // A point that barely moved adds nothing to the static test below.
                if ((strike[i] - prevStrike[i]).LengthSqr() < 0.25f)
                    continue;
                CGameTrace st{};
                const float half = i == kStrikeClaw ? kClawHitHalf : kShaftHullDim;
                if (traceBox(prevStrike[i], strike[i], half, st) && !st.startsolid && st.fraction < best)
                {
                    best = st.fraction;
                    std::memcpy(&tr, &st, sizeof(tr));
                    hit = true;
                    part = kPartName[i];
                }
            }
        }
        if (!hit && traceBox(shaftStart, shaftEnd, kShaftHullDim, tr))
        {
            hit = true;
            onShaft = true;
            part = "bar (touching)";
        }
        if (!hit && haveClaw && traceBox(clawBase, clawTip, kClawHitHalf, tr))
        {
            hit = true;
            part = "claw (touching)";
        }
        if (!hit)
        {
            const float hullR = 1.732f * kBludgeonHullDim;
            CGameTrace hullTr{};
            if (traceBox(top + dir * hullR, shaftEnd, kBludgeonHullDim, hullTr)
                && LooksLikeSmallMeleeTarget(m_Game, hullTr.m_pEnt))
            {
                std::memcpy(&tr, &hullTr, sizeof(tr));
                hit = true;
                onShaft = true;
                part = "small-enemy assist";
                assist = true;
            }
        }
    }

    if (velocityIps > kSwingSoundIps && nowMs >= m_CrowbarNextSwingSoundMs)
    {
        m_Game->EmitPlayerSound("Weapon_Crowbar.Single");
        m_CrowbarNextSwingSoundMs = nowMs + static_cast<DWORD>(CrowbarRefireSec() * 1000.f);
    }

    // Fast refire: still the swing that hit last time (never slowed below
    // the threshold since), no second hit from it.
    if (hit && bmvr::g_CrowbarFastRefire && !m_MeleeNewSwing)
    {
        static DWORD s_sameSwingLogMs = 0;
        if (nowMs - s_sameSwingLogMs > 2000)
        {
            s_sameSwingLogMs = nowMs;
            Game::logMsg("Crowbar: contact in the same swing as the last hit, no second hit (%.0f in/s)", velocityIps);
        }
        hit = false;
    }
    if (!hit)
    {
        m_PerformingMelee = attackWindow;
        if (!m_PerformingMelee)
            m_MeleeBladeAnglesValid = false;
        return;
    }

    m_MeleeNewSwing = false;
    m_MeleeHitEntity = tr.m_pEnt;
    // Client Weapon_ShootPosition can start at the bar. Server melee still
    // comes from the player's eyes along cmd viewangles, so aim from the
    // view origin at the contact so that 56 hu ray can actually land.
    Vector hitPos = tr.endpos;
    if (hitPos.LengthSqr() <= 1.f)
        hitPos = top;
    // Hull contact is on the box skin. Aim the server melee ray at the
    // shaft centreline so hits don't register high / wide / past the tip.
    // A swept hit's endpos is already the strike point where it touched.
    if (onShaft)
    {
        Vector along = shaftEnd - shaftStart;
        const float len = VectorNormalize(along);
        if (len > 0.01f)
        {
            const float t = std::clamp(DotProduct(hitPos - shaftStart, along), 0.f, len);
            hitPos = shaftStart + along * t;
        }
    }
    // Aim from the game's own eye (EyePosition: origin + view offset, ducked
    // when crouched), where the server's melee ray starts. Not m_SetupOrigin
    // (physical crouch keeps it at standing height: hits in a vent went into
    // the floor, 2026-12-05) and not the real head either (physically
    // crouched it stays ~10 u above the ducked eye, so the parallel server
    // ray still passed under the target, 2026-12-07). Button crouch: the
    // head is at the ducked eye anyway.
    Vector eye{};
    if (!m_Game->LocalPlayerEyePosition(eye))
        eye = m_SetupOrigin.LengthSqr() > 1.f ? GetViewOrigin(m_SetupOrigin) : body;
    Vector toHit = hitPos - eye;
    if (VectorNormalize(toHit) <= 0.01f)
        toHit = dir;
    m_MeleeTraceOrigin = hitPos;
    m_MeleeContact.at = hitPos;
    m_MeleeContact.swing = dir;
    m_MeleeContact.into = tr.plane.normal.LengthSqr() > 0.5f ? tr.plane.normal * -1.f : dir;
    m_MeleeContact.reach = assist ? 30.f : 12.f;
    QAngle::VectorAngles(toHit, m_MeleeBladeAngles);
    if (m_MeleeBladeAngles.x > 180.f) m_MeleeBladeAngles.x -= 360.f;
    if (m_MeleeBladeAngles.x < -180.f) m_MeleeBladeAngles.x += 360.f;
    if (m_MeleeBladeAngles.x < -89.f) m_MeleeBladeAngles.x = -89.f;
    if (m_MeleeBladeAngles.x > 89.f) m_MeleeBladeAngles.x = 89.f;
    m_MeleeBladeAngles.z = 0.f;
    m_MeleeBladeAnglesValid = true;
    m_MeleeAttackUntilMs = nowMs + kAttackPulseMs;
    m_CrowbarNextAttackMs = nowMs + static_cast<DWORD>(CrowbarRefireSec() * 1000.f);
    m_MeleeHitSeq.fetch_add(1, std::memory_order_acq_rel);
    m_PerformingMelee = true;
    // The hit in the hand, by swing speed (user 2026-12-14: a tap and a full swing
    // felt the same; then hits felt softer than bumping a railing). Real hits run
    // ~420-910 in/s (log, 15 hits): 400 in/s (the swing threshold) = 0.75, 800+ = 1.0.
    // User 2026-12-15: wall hits still too soft (log: most hits 450-650 in/s = amp ~0.8);
    // a crowbar levers even a soft hit into the hand: every hit at full strength (length
    // by swing speed), at CrowbarHitHz, then with CrowbarRing the bar rings: three
    // decaying ticks once the hit has played (developer rows, A/B).
    {
        const float t = std::clamp((velocityIps - kSwingThresholdIps) / 400.f, 0.f, 1.f);
        const float msScale = 0.7f + 0.3f * t;
        const auto impactHand = m_FreeBar.active ? (m_FreeBar.lead ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand) : GunHandRole();
        Buzz(bmvr::haptics::Ev::CrowbarHit, impactHand, 1.f, msScale, bmvr::g_CrowbarHitHz);
        if (bmvr::g_CrowbarRing)
        {
            const DWORD hitMs = static_cast<DWORD>(bmvr::haptics::Get(bmvr::haptics::Ev::CrowbarHit).ms * msScale);
            BuzzLater(hitMs + 5, bmvr::haptics::Ev::CrowbarRing, impactHand, 1.f);
            BuzzLater(hitMs + 40, bmvr::haptics::Ev::CrowbarRing, impactHand, 0.6f);
            BuzzLater(hitMs + 75, bmvr::haptics::Ev::CrowbarRing, impactHand, 0.35f);
        }
        m_CrowbarHitHapticMs = nowMs ? nowMs : 1;
    }

    // Own budget while physically crouched, so those swings still log late
    // in a session.
    static int s_hitLog, s_crouchHitLog;
    int& hitLog = m_CrouchView.active ? s_crouchHitLog : s_hitLog;
    if (hitLog < 16)
    {
        Game::logMsg("Crowbar MotionSwing hit (%s) vel=%.0f in/s origin=(%.1f,%.1f,%.1f) frac=%.2f eye z=%.1f%s pitch=%.0f",
            part, velocityIps, m_MeleeTraceOrigin.x, m_MeleeTraceOrigin.y, m_MeleeTraceOrigin.z, tr.fraction,
            eye.z, m_CrouchView.active ? " (physical crouch)" : "", m_MeleeBladeAngles.x);
        ++hitLog;
    }
}

// Hand throw, after Lambda1VR (hlsdk CBasePlayer::GetThrowVelocity + the
// engine's vr_throw_window), reworked for accuracy:
// - one sample per new controller pose, differenced on the runtime's pose
//   time. Sampling once per game frame (~170/s) on the game's clock while
//   poses arrive at 90/s made the step speeds swing between about half and
//   twice the real speed, and taking the fastest step picked the spikes.
// - the speed and direction come from the strongest least-squares line
//   through ~66 ms of poses near the trigger release (see
//   TryGetThrowVelocity), not from single steps, so the pose wobble and the
//   pose rate (90/s, or ~45/s when the game runs at half rate) do not change
//   the result much. bmvr_throw_stroke 1 uses the whole throwing stroke.
// - the window is anchored on the trigger release (0.15 s before to 0.03 s
//   after): Black Mesa throws only once its pin-pull/throw animation has
//   run, when the arm has stopped or come back.
// - the grenade leaves from where the hand was at the release.
namespace
{
    double ThrowNowSec()
    {
        return std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    struct ThrowDiag
    {
        float peakStep = 0.f;      // fastest single pose step (u/s, before scaling)
        float avg = 0.f;           // averaged hand speed used
        float elevDeg = 0.f;
        double peakVsRelease = 0.0; // s, negative = before the release
        double releaseAge = -1.0;   // s from the release to the throw, -1 = no release seen
        int steps = 0;
        bool capped = false;
        float uncapped = 0.f;
        float spanMs = 0.f;          // pose-time span the speed was measured over
        double spanVsRelease = 0.0;  // s, end of that span vs the release
        char stepsText[512] = {};    // raw step speeds "u/s/dt" in the window
        const char* fitMode = "";
        int fitPoses = 0;
        float releaseFit = -1.f;     // fitted speed at the release, -1 = none
        // comparison estimates (u/s before scaling, elevation in degrees)
        float strokeSpeed = -1.f, strokeElev = 0.f, strokeMs = 0.f, strokeLen = 0.f;
        double strokeStartVsRelease = 0.0;
        float peakFitSpeed = -1.f, peakFitElev = 0.f;
        float span33Speed = -1.f, span33Elev = 0.f;
        // Whole-swing view (soft-throw analysis, 2026-12-13): the window
        // above may miss the arm's real peak when the trigger is let go
        // early or late. Hand speed in 33 ms bins around the release (or the
        // throw when no release was seen), plus the hold length.
        double holdSec = -1.0;       // pin pulled -> release, -1 = unknown
        float swingPeak = -1.f;      // fastest bin (u/s, before scaling)
        double swingPeakVsRelease = 0.0;
        char profileText[512] = {};
    };
    ThrowDiag g_LastThrowDiag;
    int g_ThrowSeq;                  // throws estimated this session
}

// Called with m_ControllerMutex held, once per controller update.
void VR::RecordThrowPose(const Vector& trackingPos, int64_t poseTimeNs)
{
    if (!std::isfinite(trackingPos.x) || !std::isfinite(trackingPos.y) || !std::isfinite(trackingPos.z))
        return;
    const double now = ThrowNowSec();
    double poseT = now;
    if (poseTimeNs > 0)
    {
        // Same pose as last time: nothing new from the runtime.
        if (poseTimeNs == m_ThrowLastPoseNs)
            return;
        m_ThrowLastPoseNs = poseTimeNs;
        poseT = static_cast<double>(poseTimeNs) * 1e-9;
    }
    else if (trackingPos.x == m_ThrowLastLocal.x && trackingPos.y == m_ThrowLastLocal.y && trackingPos.z == m_ThrowLastLocal.z)
    {
        return;   // no pose time (OpenVR): an unchanged position is a repeated pose
    }
    m_ThrowLastLocal = trackingPos;
    m_ThrowSamples[m_ThrowSampleNext] = { now, poseT, trackingPos };
    m_ThrowSampleNext = (m_ThrowSampleNext + 1) % kThrowSamples;
}

void VR::SampleThrowHand()
{
    BMVR_PROF("vr SampleThrowHand");
    if (!m_ControllerPoseValid || !m_GameplayEligible)
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_ThrowHandValid = false;
        return;
    }
    Vector body = BodyOrigin();
    if (body.LengthSqr() <= 1.f)
        return;
    // Satchel (VrSatchelHands): the left hand throws. Physical carry: the
    // carrying hand, released by its grip (CarryThrowRelease), not the trigger.
    const int carryHand = m_CarryThrowHand.load(std::memory_order_acquire);
    const bool leftHand = carryHand >= 0 ? carryHand == 1 : m_ThrowFromLeft.load(std::memory_order_relaxed);
    Vector hand = leftHand ? GetLeftControllerAbsPos(body) : GetRightControllerAbsPos(body);
    SampleThrowLook(body);
    const double now = ThrowNowSec();
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    // The gun hand held at a wall (UpdateThrowableHandBlock): the throw
    // leaves from the hand as drawn, not from the controller past the wall.
    if (carryHand < 0 && leftHand == bmvr::g_LeftHanded)
        hand += ControllerTrackingToWorld(body, GunTrackPos()) - ControllerTrackingToWorld(body, GunTrackPosRaw());
    const bool attack = carryHand < 0 && (m_HeldButtons.load(std::memory_order_acquire) & IN_ATTACK) != 0;
    if (!m_ThrowAttackHeld && attack)
        m_ThrowPressT = now;   // pin pulled
    if (m_ThrowAttackHeld && !attack && now >= m_ThrowReleaseLockUntil)
    {
        m_ThrowReleaseT = now;
        m_ThrowReleaseOffset = hand - body;
    }
    m_ThrowAttackHeld = attack;
    m_ThrowHandWorld = hand;
    m_ThrowBodyWorld = body;
    m_ThrowHandValid = true;
}

void VR::CarryThrowBegin(bool left)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_CarryThrowHand.store(left ? 1 : 0, std::memory_order_release);
    m_ThrowAttackHeld = false;
    m_ThrowPressT = ThrowNowSec();
    m_ThrowReleaseT = 0.0;
}

void VR::CarryThrowRelease()
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (m_CarryThrowHand.load(std::memory_order_acquire) < 0)
        return;
    m_ThrowReleaseT = ThrowNowSec();
    m_ThrowReleaseOffset = m_ThrowHandWorld - m_ThrowBodyWorld;
}

void VR::CarryThrowEnd()
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_CarryThrowHand.store(-1, std::memory_order_release);
}

bool VR::TryGetThrowOrigin(Vector& out)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (!m_ThrowHandValid)
        return false;
    // The hand at the trigger release, carried along with the player.
    if (m_ThrowReleaseT > 0.0 && ThrowNowSec() - m_ThrowReleaseT < 1.0)
        out = m_ThrowBodyWorld + m_ThrowReleaseOffset;
    else
        out = m_ThrowHandWorld;
    return true;
}

// Row "Throw strength": the hand's speed -> what it throws leaves with.
float VR::ThrowSpeedScale() { return (2.f / 3.f) * std::max(0.1f, bmvr::g_ThrowScale); }

bool VR::TryGetThrowVelocity(Vector& out, bool atRelease)
{
    constexpr double kBeforeReleaseSec = 0.15;
    constexpr double kAfterReleaseSec = 0.03;
    constexpr double kMinStepSec = 0.003;
    constexpr double kMaxStepSec = 0.04;    // a gap in tracking, not one pose step
    constexpr float kMaxSpeed = 1500.f;
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (!m_ThrowHandValid)
        return false;
    const double now = ThrowNowSec();
    ThrowDiag diag;
    double since = now - kBeforeReleaseSec - kAfterReleaseSec;
    double until = now;
    if (m_ThrowReleaseT > 0.0 && now - m_ThrowReleaseT < 1.0)
    {
        since = m_ThrowReleaseT - kBeforeReleaseSec;
        until = m_ThrowReleaseT + kAfterReleaseSec;
        diag.releaseAge = now - m_ThrowReleaseT;
    }
    // Copy the window oldest first, with one sample of margin on each side
    // for the averaging.
    constexpr int kMax = 64;
    ThrowSample win[kMax];
    int n = 0;
    {
        const int newest = (m_ThrowSampleNext + kThrowSamples - 1) % kThrowSamples;
        int first = -1, count = 0;
        for (int k = 0; k < kThrowSamples; ++k)
        {
            const ThrowSample& smp = m_ThrowSamples[(newest - k + kThrowSamples) % kThrowSamples];
            if (smp.t <= 0.0)
                break;
            if (smp.t > until + 0.02)
                continue;
            first = k;
            ++count;
            if (smp.t < since - 0.02 || count >= kMax)
                break;
        }
        for (int k = first; k >= 0 && n < kMax; --k)
        {
            const ThrowSample& smp = m_ThrowSamples[(newest - k + kThrowSamples) % kThrowSamples];
            if (smp.t <= until + 0.02)
                win[n++] = smp;
        }
    }
    // Fastest single pose step whose end lies inside the window.
    int peak = -1;
    float peakSpeed = -1.f;
    for (int i = 1; i < n; ++i)
    {
        if (win[i].t < since || win[i].t > until)
            continue;
        const double dt = win[i].poseT - win[i - 1].poseT;
        if (dt < kMinStepSec || dt > kMaxStepSec)
            continue;
        const float sp = (win[i].local - win[i - 1].local).Length() / static_cast<float>(dt);
        ++diag.steps;
        if (sp > peakSpeed)
        {
            peakSpeed = sp;
            peak = i;
        }
    }
    if (peak < 0)
        return false;
    // Speed and direction = the strongest least-squares line through about
    // 66 ms of hand positions (pose time) ending inside the window. The PS VR2
    // Sense poses on SteamVR wobble: at 90/s every third pose barely moves
    // and the next ones catch up (steps like 353 49 392 391 50 372 u/s), so
    // the previous strongest ~33 ms span (two or three steps) depended on
    // where the wobble fell and picked different parts of the arm's arc from
    // throw to throw (10 vs 40 deg up). A fit over two wobble periods evens
    // it out. Not anchored on the release itself: on a curved swing that
    // made the result depend on when the trigger was let go (later = flatter
    // and slower); the fit at the release is logged for comparison.
    constexpr double kFitSec = 0.066;
    constexpr double kFitAfterReleaseSec = 0.016;   // release fit (log only)
    auto fitLine = [&](double t0, double t1, Vector& vel, int& lo, int& hi) -> bool {
        lo = hi = -1;
        double tm = 0.0;
        Vector xm(0, 0, 0);
        int cnt = 0;
        for (int i = 0; i < n; ++i)
        {
            if (win[i].t < t0 || win[i].t > t1)
                continue;
            if (lo >= 0 && win[i].poseT - win[hi].poseT > kMaxStepSec)
                return false;   // tracking gap inside the stretch
            if (lo < 0)
                lo = i;
            hi = i;
            tm += win[i].poseT;
            xm += win[i].local;
            ++cnt;
        }
        if (cnt < 3)
            return false;
        tm /= cnt;
        xm *= 1.f / static_cast<float>(cnt);
        double stt = 0.0;
        Vector stx(0, 0, 0);
        for (int i = lo; i <= hi; ++i)
        {
            const double dt = win[i].poseT - tm;
            stt += dt * dt;
            stx += (win[i].local - xm) * static_cast<float>(dt);
        }
        if (stt <= 1e-9)
            return false;
        vel = stx * static_cast<float>(1.0 / stt);
        return true;
    };
    Vector best(0, 0, 0);
    int lo = -1, hi = -1;
    // Strongest fitted stretch ending inside the window.
    Vector peakVel(0, 0, 0);
    int peakLo = -1, peakHi = -1;
    float peakFit = -1.f;
    for (int j = 0; j < n; ++j)
    {
        if (win[j].t < since || win[j].t > until)
            continue;
        Vector v;
        int a, b;
        if (fitLine(win[j].t - kFitSec - 1e-4, win[j].t + 1e-4, v, a, b) && v.Length() > peakFit)
        {
            peakFit = v.Length();
            peakVel = v;
            peakLo = a;
            peakHi = b;
        }
    }
    diag.fitMode = "peak";
    Vector relVel(0, 0, 0);
    bool relOk = false;
    if (diag.releaseAge >= 0.0)
    {
        const double r1 = m_ThrowReleaseT + kFitAfterReleaseSec;
        Vector v;
        int a, b;
        bool ok = fitLine(r1 - kFitSec, r1, v, a, b);
        if (!ok)   // poses too sparse (half rate): a wider stretch
            ok = fitLine(r1 - 1.5 * kFitSec, r1, v, a, b);
        diag.releaseFit = ok ? v.Length() : -1.f;
        relOk = ok;
        relVel = v;
    }
    auto elevOf = [](const Vector& v) {
        const float l = v.Length();
        return l > 0.f ? RAD2DEG(asinf(std::clamp(v.z / l, -1.f, 1.f))) : 0.f;
    };
    if (peakFit > 0.f)
    {
        diag.peakFitSpeed = peakFit;
        diag.peakFitElev = elevOf(peakVel);
    }
    {
        // Old estimate for comparison: strongest 25-50 ms span.
        float bestSp = -1.f;
        Vector bestV(0, 0, 0);
        for (int j = 1; j < n; ++j)
        {
            if (win[j].t < since || win[j].t > until)
                continue;
            for (int i = j - 1; i >= 0; --i)
            {
                if (win[i + 1].poseT - win[i].poseT > kMaxStepSec)
                    break;
                const double sp = win[j].poseT - win[i].poseT;
                if (sp > 0.050)
                    break;
                if (sp < 0.025)
                    continue;
                const Vector v = (win[j].local - win[i].local) * static_cast<float>(1.0 / sp);
                if (v.Length() > bestSp)
                {
                    bestSp = v.Length();
                    bestV = v;
                }
            }
        }
        if (bestSp > 0.f)
        {
            diag.span33Speed = bestSp;
            diag.span33Elev = elevOf(bestV);
        }
    }
    // The throwing stroke (used with bmvr_throw_stroke 1, always logged):
    // from the point of the hold (pin pulled -> trigger
    // let go, at most 1 s back) farthest from where the hand is at the
    // release, to the release. Its chord gives the direction and its length
    // over its duration the speed. Two positions half a metre apart, so the
    // pose wobble (a few mm) hardly matters, and neither does where the
    // speed peaked. If the hand rested at the far point, the stroke starts
    // when it left (the last pose still within 95 % of that distance).
    if (diag.releaseAge >= 0.0 && m_ThrowPressT > 0.0 && m_ThrowPressT < m_ThrowReleaseT)
    {
        constexpr double kMaxHoldSec = 1.0;
        constexpr double kReleaseSlackSec = 0.005;
        const double from = std::max(m_ThrowPressT, m_ThrowReleaseT - kMaxHoldSec);
        const double to = m_ThrowReleaseT + kReleaseSlackSec;
        // Oldest first.
        static ThrowSample hold[kThrowSamples];
        int hn = 0;
        const int newest = (m_ThrowSampleNext + kThrowSamples - 1) % kThrowSamples;
        int first = -1;
        for (int k = 0; k < kThrowSamples; ++k)
        {
            const ThrowSample& smp = m_ThrowSamples[(newest - k + kThrowSamples) % kThrowSamples];
            if (smp.t <= 0.0 || smp.t < from)
                break;
            first = k;
        }
        for (int k = first; k >= 0; --k)
        {
            const ThrowSample& smp = m_ThrowSamples[(newest - k + kThrowSamples) % kThrowSamples];
            if (smp.t <= to)
                hold[hn++] = smp;
        }
        if (hn >= 3)
        {
            const ThrowSample& end = hold[hn - 1];
            float maxD = 0.f;
            for (int i = 0; i < hn - 1; ++i)
                maxD = std::max(maxD, (hold[i].local - end.local).Length());
            int st = -1;
            for (int i = hn - 2; i >= 0; --i)
                if ((hold[i].local - end.local).Length() >= 0.95f * maxD)
                {
                    st = i;
                    break;
                }
            constexpr float kMinStrokeUnits = 4.f;   // ~10 cm
            constexpr double kMinStrokeSec = 0.03;
            if (st >= 0)
            {
                const double dur = end.poseT - hold[st].poseT;
                const Vector chord = end.local - hold[st].local;
                if (dur >= kMinStrokeSec && chord.Length() >= kMinStrokeUnits)
                {
                    // Mean stroke speed -> speed at the release: an arm
                    // accelerating from rest averages about 2/pi of its
                    // peak (sine profile), so x pi/2 keeps Throw strength
                    // roughly where it was tuned.
                    constexpr float kStrokeToRelease = 1.5708f;
                    const Vector v = chord * static_cast<float>(kStrokeToRelease / dur);
                    diag.strokeSpeed = v.Length();
                    diag.strokeElev = elevOf(v);
                    diag.strokeMs = static_cast<float>(dur * 1000.0);
                    diag.strokeLen = chord.Length();
                    diag.strokeStartVsRelease = hold[st].t - m_ThrowReleaseT;
                    if (bmvr::g_ThrowStroke)
                    {
                        best = v;
                        lo = hi = -2;   // marker: stroke used
                        diag.fitMode = "stroke";
                    }
                }
            }
        }
    }
    if (atRelease && relOk)
    {
        // Physical carry: the prop leaves with the hand's motion at the grip
        // opening, not the fastest moment before it.
        best = relVel;
        lo = hi = -3;
        diag.fitMode = "release";
    }
    else if (lo == -2)
    {
        // stroke: no fit span
    }
    else if (lo < 0 && peakLo >= 0)
    {
        best = peakVel;
        lo = peakLo;
        hi = peakHi;
    }
    else
    {
        // Poses too sparse for a fit: the fastest single step.
        lo = peak - 1;
        hi = peak;
        const double dt = win[hi].poseT - win[lo].poseT;
        if (dt < kMinStepSec)
            return false;
        best = (win[hi].local - win[lo].local) * static_cast<float>(1.0 / dt);
        diag.fitMode = "single step";
    }
    if (lo >= 0)
    {
        const double span = win[hi].poseT - win[lo].poseT;
        diag.fitPoses = hi - lo + 1;
        diag.spanMs = static_cast<float>(span * 1000.0);
        diag.spanVsRelease = m_ThrowReleaseT > 0.0 && diag.releaseAge >= 0.0 ? win[hi].t - m_ThrowReleaseT : 0.0;
    }
    {
        // Raw step speeds in the window, oldest first (u/s before scaling).
        int len = 0;
        diag.stepsText[0] = '\0';
        for (int i = 1; i < n && len < static_cast<int>(sizeof(diag.stepsText)) - 8; ++i)
        {
            const double dt = win[i].poseT - win[i - 1].poseT;
            if (dt <= 0.0)
                continue;
            const float sp = (win[i].local - win[i - 1].local).Length() / static_cast<float>(dt);
            len += snprintf(diag.stepsText + len, sizeof(diag.stepsText) - len, "%s%.0f/%.0fms",
                len ? " " : "", sp, dt * 1000.0);
        }
    }
    {
        // Whole swing: 33 ms bins from 600 ms before the anchor to 150 ms
        // after, each the chord between the last pose before the bin and the
        // last pose in it over their pose-time gap ("-" = no new pose).
        constexpr double kBinSec = 0.033;
        constexpr int kBinsBefore = 18, kBinsAfter = 5;
        const double anchor = diag.releaseAge >= 0.0 ? m_ThrowReleaseT : now;
        if (diag.releaseAge >= 0.0 && m_ThrowPressT > 0.0 && m_ThrowPressT < m_ThrowReleaseT)
            diag.holdSec = m_ThrowReleaseT - m_ThrowPressT;
        const int newest = (m_ThrowSampleNext + kThrowSamples - 1) % kThrowSamples;
        auto lastAtOrBefore = [&](double t) -> const ThrowSample* {
            for (int k = 0; k < kThrowSamples; ++k)
            {
                const ThrowSample& smp = m_ThrowSamples[(newest - k + kThrowSamples) % kThrowSamples];
                if (smp.t <= 0.0)
                    return nullptr;
                if (smp.t <= t)
                    return &smp;
            }
            return nullptr;
        };
        int len = 0;
        for (int b = -kBinsBefore; b < kBinsAfter && len < static_cast<int>(sizeof(diag.profileText)) - 12; ++b)
        {
            const double b0 = anchor + b * kBinSec, b1 = b0 + kBinSec;
            const ThrowSample* a = lastAtOrBefore(b0);
            const ThrowSample* e = lastAtOrBefore(b1);
            const char* sep = len ? " " : "";
            if (b == 0)
                sep = len ? " | " : "| ";   // anchor
            if (!a || !e || e == a || e->poseT - a->poseT < kMinStepSec)
            {
                len += snprintf(diag.profileText + len, sizeof(diag.profileText) - len, "%s-", sep);
                continue;
            }
            const float sp = (e->local - a->local).Length() / static_cast<float>(e->poseT - a->poseT);
            len += snprintf(diag.profileText + len, sizeof(diag.profileText) - len, "%s%.0f", sep, sp);
            if (sp > diag.swingPeak)
            {
                diag.swingPeak = sp;
                diag.swingPeakVsRelease = (b0 + b1) * 0.5 - anchor;
            }
        }
    }
    diag.peakStep = peakSpeed;
    diag.avg = best.Length();
    diag.peakVsRelease = m_ThrowReleaseT > 0.0 && diag.releaseAge >= 0.0 ? win[peak].t - m_ThrowReleaseT : 0.0;
    // Tracking space -> world: the stick-turn yaw only.
    float s = 0.f, c = 1.f;
    SinCos(DEG2RAD(m_RotationOffsetY.load(std::memory_order_acquire)), &s, &c);
    Vector world(best.x * c - best.y * s, best.x * s + best.y * c, best.z);
    world *= ThrowSpeedScale();
    const float speed = world.Length();
    diag.uncapped = speed;
    if (speed > 0.f)
        diag.elevDeg = RAD2DEG(asinf(std::clamp(world.z / speed, -1.f, 1.f)));
    if (speed > kMaxSpeed)
    {
        world *= kMaxSpeed / speed;
        diag.capped = true;
    }
    g_LastThrowDiag = diag;
    ++g_ThrowSeq;
    out = world;
    return true;
}

int VR::ThrowNumber() const { return g_ThrowSeq; }

void VR::LogLastThrow() const
{
    const ThrowDiag& d = g_LastThrowDiag;
    Game::logMsg("VR frag throw detail #%d: %.0f u/s before the cap, hand avg %.0f u/s (fastest step %.0f, %d steps), up %.0f deg, "
        "peak %+.0f ms vs release, thrown %.0f ms after release%s, scale %.2f",
        g_ThrowSeq, d.uncapped, d.avg, d.peakStep, d.steps, d.elevDeg, d.peakVsRelease * 1000.0,
        d.releaseAge >= 0.0 ? d.releaseAge * 1000.0 : -1.0,
        d.capped ? " (capped)" : "", bmvr::g_ThrowScale);
    Game::logMsg("VR frag throw estimates: used %s | stroke %.0f u/s up %.0f deg (%.0f units over %.0f ms, "
        "started %+.0f ms vs release) | 66 ms fit peak %.0f u/s up %.0f deg | release fit %.0f u/s | "
        "old 33 ms span %.0f u/s up %.0f deg",
        d.fitMode, d.strokeSpeed, d.strokeElev, d.strokeLen, d.strokeMs, d.strokeStartVsRelease * 1000.0,
        d.peakFitSpeed, d.peakFitElev, d.releaseFit, d.span33Speed, d.span33Elev);
    Game::logMsg("VR frag throw steps: window u/s/dt: %s", d.stepsText);
    Game::logMsg("VR frag throw swing #%d: hold %.0f ms, fastest 33 ms bin %.0f u/s at %+.0f ms vs %s "
        "(estimate window -150..+30 ms) | bins -600..+165 ms u/s: %s",
        g_ThrowSeq, d.holdSec >= 0.0 ? d.holdSec * 1000.0 : -1.0, d.swingPeak, d.swingPeakVsRelease * 1000.0,
        d.releaseAge >= 0.0 ? "release" : "throw (no release seen)", d.profileText);
}
