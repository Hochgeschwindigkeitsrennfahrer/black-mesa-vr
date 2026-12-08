// Physical carry (always on since 2026-12-07): a prop carried with
// the game's Use pickup (CPlayerPickupController + CGrabController, server)
// is held like in the hand instead of in front of the view:
//  - at the grab, the prop's pose relative to the hand is stored (position
//    and rotation in hand space; a prop pointed at from further away is
//    pulled in until its surface touches the palm, keeping its rotation);
//  - every grab-controller tick the target is that pose on the hand now
//    (Hooks::dGrabSetTarget), so the prop turns with the hand;
//  - while held it does not block the player (collision group interactive
//    debris, which player movement ignores) instead of being kept outside
//    the hull; the group goes back once the dropped prop is clear of the player;
//  - it is drawn at the hand's latest pose while the server prop follows its
//    target (VR::PhysicalCarryDrawPose, called per eye view), not where the
//    last server tick + interpolation left it;
//  - a flare (prop_flare, also a weapon) sits in the fist instead: lower
//    end in the palm, burning end up and forward (kFlare*);
//  - letting go drops it at once (no wait to tell a carry from train
//    controls: the server says what is held) and it is thrown like a hand
//    grenade: the grenade throw estimator (VR::TryGetThrowVelocity, same
//    samples, Throw strength and stroke mode) on the carrying hand, grip
//    open = the release, plus the player's velocity, set with
//    IPhysicsObject::SetVelocity on the detached prop (the game's own detach
//    keeps the shadow controller's velocity, which by then is the
//    follow-through, clamped to 1.5 x sv_speed_run). A flare also tumbles
//    end over end. A slow hand is a plain drop.
// Approach after HL2VR (CVRPlayerPickupController::Init /
// GetObjectOffsetInHandSpace, CVRHandMotionController::DetachEntity,
// CVRPlayerHand::ShouldClientOverrideControllerPosition). BM's classes are
// not changed: their fields are read by name from the server datamaps.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "offsets.h"

#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "in_buttons.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <windows.h>

namespace
{
    using namespace ServerDataMap;

    constexpr int kCollisionGroupInteractiveDebris = 3;  // COLLISION_GROUP_INTERACTIVE_DEBRIS
    constexpr float kPalmGap = 1.f;          // pulled-in prop: its surface this far from the hand
    constexpr float kDrawMaxErr = 12.f;      // server prop this far off its target: drawn where the server has it
    constexpr float kHullHalf = 16.f, kHullHeight = 72.f, kHullMargin = 2.f;
    constexpr float kThrowMinSpeed = 60.f;   // hand slower than this at the release: a plain drop (u/s)
    constexpr float kThrowMaxSpeed = 500.f;  // ~13 m/s; flares: the grenade estimator's cap
    // Flare in the fist: developer rows bmvr::g_CarryFlare* (FlareHandPose).
    constexpr float kFlareSpinDeg = 540.f;   // thrown flare: end over end (local y, deg/s)

    // 3x3 rotation, columns forward / left / up (Source AngleMatrix).
    struct Mat3
    {
        Vector c[3];
    };

    Mat3 FromAngles(const QAngle& a)
    {
        Vector f, r, u;
        QAngle::AngleVectors(a, &f, &r, &u);
        Mat3 m;
        m.c[0] = f;
        m.c[1] = Vector(-r.x, -r.y, -r.z);
        m.c[2] = u;
        return m;
    }

    // Source MatrixAngles.
    QAngle ToAngles(const Mat3& m)
    {
        const Vector& f = m.c[0];
        const Vector& l = m.c[1];
        const Vector& u = m.c[2];
        const float xy = sqrtf(f.x * f.x + f.y * f.y);
        QAngle a;
        if (xy > 0.001f)
        {
            a.y = RAD2DEG(atan2f(f.y, f.x));
            a.x = RAD2DEG(atan2f(-f.z, xy));
            a.z = RAD2DEG(atan2f(l.z, u.z));
        }
        else
        {
            a.y = RAD2DEG(atan2f(-l.x, l.y));
            a.x = RAD2DEG(atan2f(-f.z, xy));
            a.z = 0.f;
        }
        return a;
    }

    Vector Apply(const Mat3& m, const Vector& v) { return m.c[0] * v.x + m.c[1] * v.y + m.c[2] * v.z; }
    Vector ApplyT(const Mat3& m, const Vector& v) { return Vector(m.c[0].Dot(v), m.c[1].Dot(v), m.c[2].Dot(v)); }
    // a * b
    Mat3 Mul(const Mat3& a, const Mat3& b)
    {
        Mat3 r;
        for (int k = 0; k < 3; ++k)
            r.c[k] = Apply(a, b.c[k]);
        return r;
    }
    // a^T * b
    Mat3 MulT(const Mat3& a, const Mat3& b)
    {
        Mat3 r;
        for (int k = 0; k < 3; ++k)
            r.c[k] = ApplyT(a, b.c[k]);
        return r;
    }

    // Server fields, resolved once per datamap.
    struct PlayerFields { const void* map = nullptr; int useEntity = -1, absOrigin = -1, absVelocity = -1, buttonPressed = -1; } g_PlayerF;
    struct PickupFields { const void* map = nullptr; int grab = -1, attached = -1; } g_PickupF;
    struct PropFields
    {
        const void* map = nullptr;
        bool ok = false;
        int absOrigin = -1, absAngles = -1, absVelocity = -1, group = -1, mins = -1, maxs = -1, phys = -1;
    } g_PropF;

    void ResolvePlayer(const void* map)
    {
        if (g_PlayerF.map == map)
            return;
        g_PlayerF.map = map;
        g_PlayerF.useEntity = FindField(map, "m_hUseEntity", kFieldEHandle);
        g_PlayerF.absOrigin = FindField(map, "m_vecAbsOrigin", kFieldPositionVector);
        g_PlayerF.absVelocity = FindField(map, "m_vecAbsVelocity", kFieldVector);
        // PlayerUse reads it at 0xADC (stable 26768221, offsets.h kCBasePlayer_PlayerUse_Server).
        g_PlayerF.buttonPressed = FindField(map, "m_afButtonPressed", kFieldInteger);
        Game::logMsg("Physical carry: player fields useEntity 0x%X absOrigin 0x%X absVelocity 0x%X buttonPressed 0x%X",
            g_PlayerF.useEntity, g_PlayerF.absOrigin, g_PlayerF.absVelocity, g_PlayerF.buttonPressed);
    }

    void ResolvePickup(const void* map)
    {
        if (g_PickupF.map == map)
            return;
        g_PickupF = PickupFields{};
        g_PickupF.map = map;
        const void* grabMap = nullptr;
        g_PickupF.grab = FindEmbedded(map, "m_grabController", grabMap);
        g_PickupF.attached = grabMap ? FindField(grabMap, "m_attachedEntity", kFieldEHandle) : -1;
        const char* cls = DataMapClass(map);
        const char* gcls = grabMap ? DataMapClass(grabMap) : nullptr;
        Game::logMsg("Physical carry: pickup '%s' grab controller 0x%X ('%s') attached 0x%X",
            cls ? cls : "?", g_PickupF.grab, gcls ? gcls : "?", g_PickupF.attached);
    }

    void ResolveProp(const void* map)
    {
        if (g_PropF.map == map)
            return;
        PropFields f;
        f.map = map;
        f.absOrigin = FindField(map, "m_vecAbsOrigin", kFieldPositionVector);
        f.absAngles = FindField(map, "m_angAbsRotation", kFieldVector);
        f.absVelocity = FindField(map, "m_vecAbsVelocity", kFieldVector);
        f.group = FindField(map, "m_CollisionGroup", kFieldInteger);
        f.phys = FindField(map, "m_pPhysicsObject", kFieldCustom);   // 0x1E4 in stable 26768221
        const void* coll = nullptr;
        const int base = FindEmbedded(map, "m_Collision", coll);
        const int mn = coll ? FindField(coll, "m_vecMins", kFieldVector) : -1;
        const int mx = coll ? FindField(coll, "m_vecMaxs", kFieldVector) : -1;
        if (base > 0 && mn >= 0 && mx >= 0)
        {
            f.mins = base + mn;
            f.maxs = base + mx;
        }
        f.ok = f.absOrigin > 0 && f.absAngles > 0 && f.mins > 0 && f.maxs > 0;
        g_PropF = f;
        const char* cls = DataMapClass(map);
        Game::logMsg("Physical carry: prop class '%s' fields %s (absOrigin 0x%X absAngles 0x%X absVelocity 0x%X group 0x%X mins 0x%X maxs 0x%X phys 0x%X)",
            cls ? cls : "?", f.ok ? "ok" : "MISSING: this prop is carried the game's way", f.absOrigin, f.absAngles,
            f.absVelocity, f.group, f.mins, f.maxs, f.phys);
    }

    template <typename T>
    bool ReadAt(const void* base, int off, T& out)
    {
        if (!base || off <= 0)
            return false;
        bool ok = false;
        BMVR_TRY
        {
            std::memcpy(&out, static_cast<const char*>(base) + off, sizeof(T));
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    template <typename T>
    bool WriteAt(void* base, int off, const T& v)
    {
        if (!base || off <= 0)
            return false;
        bool ok = false;
        BMVR_TRY
        {
            std::memcpy(static_cast<char*>(base) + off, &v, sizeof(T));
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // The prop's IPhysicsObject slot fn (SetVelocity / GetVelocity), only when
    // it is the vphysics.dll function traced in offsets.h.
    void* PhysSlot(void* phys, int vt, int rva)
    {
        static uintptr_t s_vphysics = 0;
        if (!s_vphysics)
            s_vphysics = reinterpret_cast<uintptr_t>(GetModuleHandleA("vphysics.dll"));
        if (!phys || !s_vphysics)
            return nullptr;
        void* fn = nullptr;
        BMVR_TRY { fn = Vfn(phys, vt); }
        __except (EXCEPTION_EXECUTE_HANDLER) { fn = nullptr; }
        if (reinterpret_cast<uintptr_t>(fn) != s_vphysics + static_cast<uintptr_t>(rva))
        {
            static bool s_logged;
            if (!s_logged)
            {
                s_logged = true;
                Game::logMsg("Physical carry: IPhysicsObject slot 0x%X is %p, not vphysics+0x%X: hand throw off", vt, fn, rva);
                Game::noteMissingOffset("IPhysicsObject velocity slots");
            }
            return nullptr;
        }
        return fn;
    }

    void* PropPhys(void* prop)
    {
        void* phys = nullptr;
        if (g_PropF.phys > 0 && ReadAt(prop, g_PropF.phys, phys))
            return phys;
        return nullptr;
    }

    bool PhysGetVelocity(void* prop, Vector& v)
    {
        void* phys = PropPhys(prop);
        void* fn = PhysSlot(phys, Offsets::kIPhysicsObject_GetVelocityVt, Offsets::kCPhysicsObject_GetVelocity_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, Vector*, void*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, &v, nullptr); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    bool PhysSetVelocity(void* prop, const Vector& v, const Vector* angular = nullptr)
    {
        void* phys = PropPhys(prop);
        void* fn = PhysSlot(phys, Offsets::kIPhysicsObject_SetVelocityVt, Offsets::kCPhysicsObject_SetVelocity_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, const Vector*, const void*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, &v, angular); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // Flare in the fist (hand frame forward/left/up, model +z = burning end,
    // hull z -6.5..6.2): axis g_CarryFlareTilt up from the hand's forward,
    // model y along the hand's left, the model point g_CarryFlareGrip (x the
    // drawn size) at the hand point plus the forward/up/left offsets. Read
    // every tick, so the rows act at once. The side offset is as tuned in
    // the left hand; the right hand mirrors it (user 2026-12-07: tuned in
    // the left, wrong in the right).
    void FlareHandPose(bool left, Vector& localPos, Mat3& localRot)
    {
        float sn = 0.f, cs = 1.f;
        SinCos(DEG2RAD(bmvr::g_CarryFlareTilt), &sn, &cs);
        localRot.c[0] = Vector(sn, 0.f, -cs);
        localRot.c[1] = Vector(0.f, 1.f, 0.f);
        localRot.c[2] = Vector(cs, 0.f, sn);
        localPos = localRot.c[2] * (-bmvr::g_CarryFlareGrip * bmvr::g_CarryFlareScale)
            + Vector(bmvr::g_CarryFlareForward, left ? bmvr::g_CarryFlareLeft : -bmvr::g_CarryFlareLeft, bmvr::g_CarryFlareUp);
    }

    bool IsFlareClass(const char* cls)
    {
        return cls && strstr(cls, "Flare") != nullptr;
    }

    double NowSec()
    {
        static LARGE_INTEGER freq{};
        if (!freq.QuadPart)
            QueryPerformanceFrequency(&freq);
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart);
    }

    // Server-thread state of the carry the mod drives.
    struct Carry
    {
        bool active = false;
        uint32_t pickupHandle = 0;
        uint32_t handle = 0;
        int index = 0;
        void* ent = nullptr;
        bool left = false;
        Vector localPos{};
        Mat3 localRot{};
        Vector target{};
        float err = 0.f;
        int savedGroup = -1;     // group to put back (-1 = not changed)
        // After the release.
        bool restorePending = false;
        void* restoreEnt = nullptr;
        int restoreIndex = 0;
        double releaseT = 0.0;
        bool flare = false;
        bool throwPending = false;   // grip opened: thrown after the game's detach
        double throwT = 0.0;
        int measureTicks = 0;
        float handSpeedAtRelease = 0.f;
        float propSpeedMax = 0.f;
        // Draw diagnostics (per 2 s window while held): the server prop's
        // distance from its last target, ticks past kDrawMaxErr (drawn where
        // the server has it), hand <-> server draw switches, player speed.
        struct Stats
        {
            int ticks = 0, over = 0, switches = 0;
            float errMax = 0.f, errSum = 0.f, speedMax = 0.f;
            void Add(float err, bool wasOver, float speed)
            {
                ++ticks;
                errMax = (std::max)(errMax, err);
                errSum += err;
                speedMax = (std::max)(speedMax, speed);
                const bool isOver = err > kDrawMaxErr;
                over += isOver ? 1 : 0;
                switches += (ticks > 1 && isOver != wasOver) ? 1 : 0;
            }
        } win, total;
        double winT = 0.0;
    } g_C;

    void LogCarryStats(const char* what, const Carry::Stats& st)
    {
        if (st.ticks <= 0)
            return;
        Game::logMsg("Physical carry: %s entity %d: %d ticks, prop off its target avg %.1f max %.1f u, past %.0f u (server pose drawn) in %d ticks, %d hand/server draw switches, player speed max %.0f u/s",
            what, g_C.index, st.ticks, st.errSum / st.ticks, st.errMax, kDrawMaxErr, st.over, st.switches, st.speedMax);
    }

    // Shared with the render thread (draw pose).
    struct Shared
    {
        std::mutex lock;
        bool active = false;
        int index = 0;
        bool left = false;
        bool flare = false;
        Vector localPos{};
        Mat3 localRot{};
        float err = 0.f;
    } g_Shared;

    void PublishShared()
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        g_Shared.active = g_C.active;
        g_Shared.index = g_C.index;
        g_Shared.left = g_C.left;
        g_Shared.flare = g_C.flare;
        g_Shared.localPos = g_C.localPos;
        g_Shared.localRot = g_C.localRot;
        g_Shared.err = g_C.err;
    }
}

bool VR::CarryHandPose(bool left, Vector& origin, QAngle& angles) const
{
    // Where that glove is drawn (the bare controller point sat a hand's width
    // beside the drawn left glove, headless 2026-12-07).
    if (!HandWorldPoseForDraw(!left, origin, angles))
        return false;
    return origin.LengthSqr() > 1.f;
}

bool VR::PhysicalCarryTarget(void* grabController, Vector& pos, QAngle& ang)
{
    if (!m_Game || !m_Game->m_EngineClient || !UseGrabActive() || !grabController)
        return false;
    void* player = m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer());
    const void* pmap = player ? DataMapOf(player) : nullptr;
    if (!pmap)
        return false;
    ResolvePlayer(pmap);
    uint32_t pickupH = 0;
    if (!ReadAt(player, g_PlayerF.useEntity, pickupH) || pickupH == 0 || pickupH == 0xFFFFFFFFu)
        return false;
    void* pickup = m_Game->ServerEntityByIndex(static_cast<int>(pickupH & Offsets::kEHandleEntryMask));
    const void* kmap = pickup ? DataMapOf(pickup) : nullptr;
    if (!kmap)
        return false;
    ResolvePickup(kmap);
    // Only the player's own pickup controller (not a physcannon / NPC grab).
    if (g_PickupF.grab <= 0 || static_cast<char*>(pickup) + g_PickupF.grab != grabController)
        return false;
    uint32_t propH = 0;
    if (!ReadAt(grabController, g_PickupF.attached, propH) || propH == 0 || propH == 0xFFFFFFFFu)
        return false;
    const int index = static_cast<int>(propH & Offsets::kEHandleEntryMask);
    void* prop = m_Game->ServerEntityByIndex(index);
    const void* omap = prop ? DataMapOf(prop) : nullptr;
    if (!omap)
        return false;
    ResolveProp(omap);
    if (!g_PropF.ok)
        return false;

    Vector origin{}, mins{}, maxs{};
    QAngle angles{};
    if (!ReadAt(prop, g_PropF.absOrigin, origin) || !ReadAt(prop, g_PropF.absAngles, angles)
        || !ReadAt(prop, g_PropF.mins, mins) || !ReadAt(prop, g_PropF.maxs, maxs))
        return false;

    const Vector curOrigin = origin;
    const bool left = m_GrabHandLeft;
    Vector hand{};
    QAngle handAng{};
    if (!CarryHandPose(left, hand, handAng))
        return false;
    const Mat3 handRot = FromAngles(handAng);

    if (!g_C.active || g_C.handle != propH || g_C.pickupHandle != pickupH || g_C.ent != prop)
    {
        // New carry: store the prop's pose in hand space. A prop further
        // than touching (pointed at, the game's Use reach) comes to the palm
        // along the line hand -> its centre, keeping its rotation.
        const Mat3 propRot = FromAngles(angles);
        const Vector centreLocal = (mins + maxs) * 0.5f;
        const Vector size = maxs - mins;
        const Vector centre = origin + Apply(propRot, centreLocal);
        Vector d = centre - hand;
        const float dist = d.Length();
        float pulled = 0.f;
        if (dist > 0.01f)
        {
            const Vector dir = d * (1.f / dist);
            const Vector u = ApplyT(propRot, dir);
            const float halfAlong = 0.5f * (fabsf(size.x * u.x) + fabsf(size.y * u.y) + fabsf(size.z * u.z));
            const float want = halfAlong + kPalmGap;
            if (dist > want)
            {
                pulled = dist - want;
                origin = origin - dir * pulled;
            }
        }
        // Earlier carry still waiting to give its prop the old group back:
        // done now (a new prop is in the hand).
        if (g_C.restorePending && g_C.restoreEnt && g_C.savedGroup >= 0
            && m_Game->ServerEntityByIndex(g_C.restoreIndex) == g_C.restoreEnt)
            WriteAt(g_C.restoreEnt, g_PropF.group, g_C.savedGroup);
        g_C = Carry{};
        g_C.active = true;
        g_C.pickupHandle = pickupH;
        g_C.handle = propH;
        g_C.index = index;
        g_C.ent = prop;
        g_C.left = left;
        g_C.localPos = ApplyT(handRot, origin - hand);
        g_C.localRot = MulT(handRot, propRot);
        const char* cls = DataMapClass(omap);
        g_C.flare = IsFlareClass(cls);
        CarryThrowBegin(left);
        int group = -1;
        if (ReadAt(prop, g_PropF.group, group) && group != kCollisionGroupInteractiveDebris
            && WriteAt(prop, g_PropF.group, kCollisionGroupInteractiveDebris))
            g_C.savedGroup = group;
        Game::logMsg("Physical carry: grab %s hand, entity %d '%s'%s, offset (%.1f %.1f %.1f) |%.1f|, pulled in %.1f, size (%.0f %.0f %.0f), group %d -> %d",
            left ? "left" : "right", index, cls ? cls : "?", g_C.flare ? " (flare: in the fist)" : "", g_C.localPos.x, g_C.localPos.y, g_C.localPos.z,
            g_C.localPos.Length(), pulled, size.x, size.y, size.z, group,
            g_C.savedGroup >= 0 ? kCollisionGroupInteractiveDebris : group);
    }

    if (g_C.flare)
        FlareHandPose(g_C.left, g_C.localPos, g_C.localRot);
    pos = hand + Apply(handRot, g_C.localPos);
    ang = ToAngles(Mul(handRot, g_C.localRot));
    // How far the server prop is from where it should be (its last
    // target; the first tick: from where it is going). Large = pulled in
    // still, or blocked: drawn where the server has it.
    const bool wasOver = g_C.err > kDrawMaxErr;
    g_C.err = (curOrigin - (g_C.target.LengthSqr() > 0.f ? g_C.target : pos)).Length();
    g_C.target = pos;
    PublishShared();
    {
        Vector pv{};
        if (g_PlayerF.absVelocity > 0)
            ReadAt(player, g_PlayerF.absVelocity, pv);
        const float speed = sqrtf(pv.x * pv.x + pv.y * pv.y);
        g_C.win.Add(g_C.err, wasOver, speed);
        g_C.total.Add(g_C.err, wasOver, speed);
        const double now = NowSec();
        if (g_C.winT <= 0.0)
            g_C.winT = now;
        else if (now - g_C.winT >= 2.0)
        {
            // Only windows that drew the server pose or moved (log once a
            // window, not per frame).
            if (g_C.win.over > 0 || g_C.win.speedMax > 20.f)
                LogCarryStats("2 s window,", g_C.win);
            g_C.win = Carry::Stats{};
            g_C.winT = now;
        }
    }
    return true;
}

void VR::PhysicalCarryServerTick(void* player)
{
    if (!m_Game)
        return;
    const void* pmap = player ? DataMapOf(player) : nullptr;
    if (pmap)
        ResolvePlayer(pmap);

    if (g_C.active)
    {
        uint32_t useH = 0;
        const bool held = pmap && ReadAt(player, g_PlayerF.useEntity, useH) && useH == g_C.pickupHandle;
        const bool gone = m_Game->ServerEntityByIndex(g_C.index) != g_C.ent;
        if (!held || gone)
        {
            // Thrown like a hand grenade: the grenade estimator on this
            // hand, grip open = the release. Only when the grip opened: a
            // game drop (blocked prop, alt-fire) keeps the game's velocity.
            LogCarryStats("held", g_C.total);
            Vector hv{};
            const bool haveV = g_C.throwPending && TryGetThrowVelocity(hv);
            CarryThrowEnd();
            g_C.active = false;
            g_C.handSpeedAtRelease = haveV ? hv.Length() : -1.f;
            const char* how = "drop";
            if (!gone && !held && haveV && hv.Length() >= kThrowMinSpeed)
            {
                Vector v = hv;
                const float s = v.Length();
                if (!g_C.flare && s > kThrowMaxSpeed)
                    v = v * (kThrowMaxSpeed / s);
                Vector playerVel{};
                if (pmap && g_PlayerF.absVelocity > 0)
                    ReadAt(player, g_PlayerF.absVelocity, playerVel);
                v += playerVel;
                const Vector spin(0.f, kFlareSpinDeg, 0.f);
                how = PhysSetVelocity(g_C.ent, v, g_C.flare ? &spin : nullptr) ? "throw" : "throw failed";
                if (bmvr::g_PerfLog)
                    LogLastThrow();
            }
            g_C.releaseT = NowSec();
            g_C.measureTicks = gone ? 0 : 8;
            g_C.propSpeedMax = 0.f;
            g_C.restorePending = !gone && g_C.savedGroup >= 0;
            g_C.restoreEnt = g_C.ent;
            g_C.restoreIndex = g_C.index;
            PublishShared();
            Game::logMsg("Physical carry: released entity %d (%s), hand speed %.0f u/s (%s), %.0f ms after the grip opened",
                g_C.index, gone ? "prop gone" : !held ? "let go" : "switched off", g_C.handSpeedAtRelease, how,
                g_C.throwPending ? (NowSec() - g_C.throwT) * 1000.0 : -1.0);
            g_C.throwPending = false;
        }
    }

    // After the release: the prop's speed (does the throw keep the hand's?).
    if (g_C.measureTicks > 0)
    {
        Vector v{};
        if (m_Game->ServerEntityByIndex(g_C.restoreIndex) == g_C.restoreEnt && PhysGetVelocity(g_C.restoreEnt, v))
            g_C.propSpeedMax = (std::max)(g_C.propSpeedMax, v.Length());
        if (--g_C.measureTicks == 0)
            Game::logMsg("Physical carry: after the release the prop reached %.0f u/s (hand %.0f u/s)",
                g_C.propSpeedMax, g_C.handSpeedAtRelease);
    }

    // Give the dropped prop its collision group back once it is clear of
    // the player (else the player is stuck in it).
    if (g_C.restorePending)
    {
        void* ent = g_C.restoreEnt;
        if (m_Game->ServerEntityByIndex(g_C.restoreIndex) != ent)
        {
            g_C.restorePending = false;
            return;
        }
        Vector po{}, o{}, mins{}, maxs{};
        QAngle a{};
        if (!pmap || !ReadAt(player, g_PlayerF.absOrigin, po) || !ReadAt(ent, g_PropF.absOrigin, o)
            || !ReadAt(ent, g_PropF.absAngles, a) || !ReadAt(ent, g_PropF.mins, mins) || !ReadAt(ent, g_PropF.maxs, maxs))
            return;
        const Mat3 r = FromAngles(a);
        Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
        for (int k = 0; k < 8; ++k)
        {
            const Vector c((k & 1) ? maxs.x : mins.x, (k & 2) ? maxs.y : mins.y, (k & 4) ? maxs.z : mins.z);
            const Vector w = o + Apply(r, c);
            lo.x = (std::min)(lo.x, w.x); lo.y = (std::min)(lo.y, w.y); lo.z = (std::min)(lo.z, w.z);
            hi.x = (std::max)(hi.x, w.x); hi.y = (std::max)(hi.y, w.y); hi.z = (std::max)(hi.z, w.z);
        }
        const float m = kHullHalf + kHullMargin;
        const bool overlap = hi.x > po.x - m && lo.x < po.x + m && hi.y > po.y - m && lo.y < po.y + m
            && hi.z > po.z - kHullMargin && lo.z < po.z + kHullHeight + kHullMargin;
        if (!overlap)
        {
            WriteAt(ent, g_PropF.group, g_C.savedGroup);
            g_C.restorePending = false;
            Game::logMsg("Physical carry: entity %d collision group %d back after %.2f s",
                g_C.restoreIndex, g_C.savedGroup, NowSec() - g_C.releaseT);
        }
    }
}

bool VR::CarryServerUseDrop(void* player, void(__thiscall* playerUse)(void*))
{
    if (!player || !playerUse)
        return false;
    const void* pmap = DataMapOf(player);
    if (!pmap)
        return false;
    ResolvePlayer(pmap);
    uint32_t useH = 0;
    int pressed = 0;
    if (!ReadAt(player, g_PlayerF.useEntity, useH) || useH == 0 || useH == 0xFFFFFFFFu
        || !ReadAt(player, g_PlayerF.buttonPressed, pressed))
        return false;
    // The game's own path for a Use press while something is held
    // (PlayerUse: pressed IN_USE -> ClearUseEntity -> Use(USE_OFF)), with
    // the press only in m_afButtonPressed for this call.
    if (!WriteAt(player, g_PlayerF.buttonPressed, pressed | IN_USE))
        return false;
    bool ok = false;
    BMVR_TRY
    {
        playerUse(player);
        ok = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    WriteAt(player, g_PlayerF.buttonPressed, pressed);
    uint32_t after = 0;
    const bool dropped = ok && ReadAt(player, g_PlayerF.useEntity, after) && after != useH;
    Game::logMsg("Carry: Use near a ladder sent to the server's PlayerUse only (no ladder mount): %s",
        !ok ? "PlayerUse faulted" : dropped ? "dropped" : "still held");
    return ok;
}

bool VR::PhysicalCarryNoteGripOpen()
{
    if (!g_C.active)
        return false;
    CarryThrowRelease();
    g_C.throwPending = true;
    g_C.throwT = NowSec();
    return true;
}

bool VR::PhysicalCarryDrawPose(int& index, Vector& origin, QAngle& angles, float& scale) const
{
    scale = 0.f;
    bool left = false;
    Vector localPos{};
    Mat3 localRot{};
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        if (!g_Shared.active || g_Shared.err > kDrawMaxErr)
            return false;
        index = g_Shared.index;
        left = g_Shared.left;
        localPos = g_Shared.localPos;
        localRot = g_Shared.localRot;
        if (g_Shared.flare)
            scale = bmvr::g_CarryFlareScale;
    }
    Vector hand{};
    QAngle handAng{};
    if (!CarryHandPose(left, hand, handAng))
        return false;
    const Mat3 handRot = FromAngles(handAng);
    origin = hand + Apply(handRot, localPos);
    angles = ToAngles(Mul(handRot, localRot));
    return true;
}

C_BaseEntity* VR::CarriedPropClientEntity() const
{
    if (!m_Game)
        return nullptr;
    int index = 0;
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        if (!g_Shared.active)
            return nullptr;
        index = g_Shared.index;
    }
    return index > 0 ? m_Game->GetClientEntity(index) : nullptr;
}

bool VR::CarryFlareInHand(bool physicalLeft) const
{
    std::lock_guard<std::mutex> lock(g_Shared.lock);
    return g_Shared.active && g_Shared.flare && g_Shared.left == physicalLeft;
}
