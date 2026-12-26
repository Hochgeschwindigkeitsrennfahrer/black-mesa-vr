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
//    its solid children (a power plug's tpplug.mdl prop_dynamic parented to
//    the func_physbox) get the same group, else the player stands on the
//    prop in the hand and is launched / dragged;
//  - it is drawn at the hand's latest pose while the server prop follows its
//    target (VR::PhysicalCarryDrawPose, called per eye view), not where the
//    last server tick + interpolation left it;
//  - a flare (prop_flare) is held like any prop (its fixed pose in the fist is gone, user 2026-12-25); only its throw is
//    its own;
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
#include "vr_w_mp5_mag.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "offsets.h"

#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vr_phys.h"
#include "vr_heavy_props.h"
#include "vr_prop_grip_game.h"
#include "vr_prop_smash.h"
#include "in_buttons.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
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
    constexpr float kHandOverReach = 10.f;   // free hand this close to the carried prop's box: Use takes it over
    constexpr float kThrowMinSpeed = 60.f;   // hand slower than this at the release: a plain drop (u/s)
    constexpr float kThrowJoule = 260.f;     // most energy of a throw ("Throw speed by prop weight")
    constexpr float kThrowMaxSpeed = 500.f;  // ~13 m/s; flares: the grenade estimator's cap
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

    // Where the prop is held against the hand: as it was grabbed, then eased to the fitted hold (vr_prop_grip.h) when the
    // answer is there. The server's target and the drawn prop both ask here; the glove closes its fingers for the same hold.
    PropGrip::M34 GripPose(const Vector& pos, const Mat3& rot)
    {
        PropGrip::M34 m;
        for (int c = 0; c < 4; ++c)
        {
            const Vector& v = c < 3 ? rot.c[c] : pos;
            m.m[0][c] = v.x;
            m.m[1][c] = v.y;
            m.m[2][c] = v.z;
        }
        return m;
    }
    void HeldPose(const PropGrip::Eased& fit, double now, Vector& localPos, Mat3& localRot)
    {
        if (!fit.Any())
            return;
        const PropGrip::M34 m = fit.At(GripPose(localPos, localRot), now);
        for (int c = 0; c < 3; ++c)
            localRot.c[c] = Vector(m.m[0][c], m.m[1][c], m.m[2][c]);
        localPos = Vector(m.m[0][3], m.m[1][3], m.m[2][3]);
    }

    // Server fields, resolved once per datamap.
    struct PlayerFields
    {
        const void* map = nullptr;
        int useEntity = -1, absOrigin = -1, absVelocity = -1, buttonPressed = -1;
        // Diagnostics: point_playermoveconstraint state (the power cord
        // plugs of bm_c4a1a1 switch one on at the pickup), ground, tick base.
        int constraintEnt = -1, constraintCenter = -1, constraintRadius = -1, constraintWidth = -1,
            constraintSpeed = -1, groundEnt = -1, tickBase = -1;
    } g_PlayerF;
    // Thrown supply crate, watched for a few seconds (ThrowBreaksCrates diagnostics,
    // user 2026-12-15: thrown crates did not break although the flags were set).
    constexpr double kCrateRearmSec = 0.1;   // first contact sooner than this = re-armed once
    struct CrateWatch
    {
        void* ent = nullptr;
        int index = 0;
        double t0 = 0.0;
        int first = -1, byPlayer = -1, health = -1, energy = -1;
        bool lastFirst = true;
        int lastHp = 0;
        float lastSpeed = 0.f, peakSpeed = 0.f, mapEnergy = -1.f;
        bool energyRestored = true;
        bool rearmed = false;   // an instant first contact (hand / player) re-armed the flag once
    } g_CWs[2];                 // [1] thrown by the hand the mod held it in (g_T)
    struct PickupFields { const void* map = nullptr; int grab = -1, attached = -1, error = -1, errorTime = -1, savedMass = -1; } g_PickupF;
    struct PropFields
    {
        const void* map = nullptr;
        bool ok = false;
        int absOrigin = -1, absAngles = -1, absVelocity = -1, group = -1, mins = -1, maxs = -1, phys = -1;
        int name = -1, parent = -1;   // diagnostics: m_iName, m_hMoveParent
        int moveChild = -1, movePeer = -1;   // CBaseEntity hierarchy (same offset in every entity)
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
        g_PlayerF.constraintEnt = FindField(map, "m_hConstraintEntity", kFieldEHandle);
        g_PlayerF.constraintCenter = FindField(map, "m_vecConstraintCenter", kFieldVector);
        if (g_PlayerF.constraintCenter < 0)
            g_PlayerF.constraintCenter = FindField(map, "m_vecConstraintCenter", kFieldPositionVector);
        g_PlayerF.constraintRadius = FindField(map, "m_flConstraintRadius", kFieldFloat);
        g_PlayerF.constraintWidth = FindField(map, "m_flConstraintWidth", kFieldFloat);
        g_PlayerF.constraintSpeed = FindField(map, "m_flConstraintSpeedFactor", kFieldFloat);
        g_PlayerF.groundEnt = FindField(map, "m_hGroundEntity", kFieldEHandle);
        g_PlayerF.tickBase = FindField(map, "m_nTickBase", kFieldInteger);
        Game::logMsg("Physical carry: player fields useEntity 0x%X absOrigin 0x%X absVelocity 0x%X buttonPressed 0x%X | move constraint ent 0x%X centre 0x%X radius 0x%X width 0x%X speed 0x%X, ground 0x%X, tick base 0x%X",
            g_PlayerF.useEntity, g_PlayerF.absOrigin, g_PlayerF.absVelocity, g_PlayerF.buttonPressed,
            g_PlayerF.constraintEnt, g_PlayerF.constraintCenter, g_PlayerF.constraintRadius, g_PlayerF.constraintWidth,
            g_PlayerF.constraintSpeed, g_PlayerF.groundEnt, g_PlayerF.tickBase);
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
        // The game's own carry error (CGrabController::ComputeError: a prop
        // that stays far from its target is dropped by the game).
        g_PickupF.error = grabMap ? FindField(grabMap, "m_error", kFieldFloat) : -1;
        g_PickupF.errorTime = grabMap ? FindField(grabMap, "m_errorTime", kFieldFloat) : -1;
        g_PickupF.savedMass = grabMap ? FindField(grabMap, "m_savedMass", kFieldFloat) : -1;   // its real mass: carried at 1 kg
        const char* cls = DataMapClass(map);
        const char* gcls = grabMap ? DataMapClass(grabMap) : nullptr;
        Game::logMsg("Physical carry: pickup '%s' grab controller 0x%X ('%s') attached 0x%X error 0x%X errorTime 0x%X",
            cls ? cls : "?", g_PickupF.grab, gcls ? gcls : "?", g_PickupF.attached, g_PickupF.error, g_PickupF.errorTime);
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
        f.name = FindField(map, "m_iName", kFieldString);
        f.parent = FindField(map, "m_hMoveParent", kFieldEHandle);
        f.moveChild = FindField(map, "m_hMoveChild", kFieldEHandle);
        f.movePeer = FindField(map, "m_hMovePeer", kFieldEHandle);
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

    void* PropPhys(void* prop)
    {
        void* phys = nullptr;
        if (g_PropF.phys > 0 && ReadAt(prop, g_PropF.phys, phys))
            return phys;
        return nullptr;
    }

    // A lying health kit is a ragdoll of two bodies: its entity's angles say nothing, and its first body is on Bone02.
    // Its pose = that body's x the bone's poseToBone (w_medkit.mdl, both builds); the box is its case, in the mesh's own axes:
    // the belt beyond y 3.1 swings, it is not held by that.
    constexpr int kKitBone = 1;
    const Vector kKitAt(5.97f, 0.96f, -0.09f), kKitMins(-7.69f, -12.47f, 0.09f), kKitMaxs(8.93f, 3.15f, 3.70f);
    const Mat3 kKitRot{ { Vector(0.f, -1.f, 0.f), Vector(1.f, 0.f, 0.f), Vector(0.f, 0.f, 1.f) } };
    bool IsKitClass(const char* cls) { return cls && std::strcmp(cls, "CItem_HealthKitRagdoll") == 0; }
    bool KitPose(void* phys, Vector& o, QAngle& a, Mat3& body)
    {
        Vector at{};
        QAngle ang{};
        if (!VrPhys::GetPosition(phys, at, ang))
            return false;
        body = FromAngles(ang);
        o = at + Apply(body, kKitAt);
        a = ToAngles(Mul(body, kKitRot));
        return true;
    }
    // The same from the drawn model's bones (3x4 rows each).
    bool KitPoseOfBones(const void* boneToWorld, Vector& o, Mat3& rot)
    {
        float b[3][4];
        BMVR_TRY { std::memcpy(b, static_cast<const float*>(boneToWorld) + kKitBone * 12, sizeof(b)); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        Mat3 bone;
        for (int c = 0; c < 3; ++c)
            bone.c[c] = Vector(b[0][c], b[1][c], b[2][c]);
        rot = Mul(bone, kKitRot);
        o = Vector(b[0][3], b[1][3], b[2][3]) + Apply(bone, kKitAt);
        return true;
    }
    bool KitGripPose(const void* boneToWorld, PropGrip::M34& out)
    {
        Vector o{};
        Mat3 rot;
        if (!KitPoseOfBones(boneToWorld, o, rot))
            return false;
        out = GripPose(o, rot);
        return true;
    }
    // Back to its body: what the game's pickup moves.
    void KitToBody(Vector& pos, QAngle& ang)
    {
        Mat3 back;   // kKitRot's inverse
        for (int c = 0; c < 3; ++c)
            back.c[c] = Vector(kKitRot.c[0][c], kKitRot.c[1][c], kKitRot.c[2][c]);
        const Mat3 body = Mul(FromAngles(ang), back);
        pos -= Apply(body, kKitAt);
        ang = ToAngles(body);
    }

    // Through the checked slots (vr_phys.h).
    bool PhysGetVelocity(void* prop, Vector& v) { return VrPhys::GetVelocity(PropPhys(prop), v); }
    bool PhysSetVelocity(void* prop, const Vector& v, const Vector* angular = nullptr)
    {
        return VrPhys::SetVelocity(PropPhys(prop), v, angular);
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
        PropGrip::Eased fit;
        Vector target{};
        bool kit = false;   // a health kit (KitPose)
        float err = 0.f;
        int savedGroup = -1;     // group to put back (-1 = not changed)
        bool reanchor = false;   // handed to the other hand: pose in that hand at the next target
        // Solid children parented to the prop (a power plug's solid
        // tpplug.mdl prop_dynamic on its func_physbox, user 2026-12-14: the
        // player stood on it and was launched / dragged): passed through
        // like the prop, their groups go back with it.
        struct Child { void* ent = nullptr; int index = 0; int group = -1; };
        static constexpr int kMaxChildren = 8;
        Child children[kMaxChildren];
        int childCount = 0;
        // Every solid child (changed or already passable), client = server
        // index: the hand / arm traces skip them like the prop itself.
        int parts[kMaxChildren] = {};
        int partCount = 0;
        // After the release.
        bool restorePending = false;
        void* restoreEnt = nullptr;
        int restoreIndex = 0;
        double releaseT = 0.0;
        bool flare = false;
        bool crate = false;          // CItem_Crate (supply crate): ThrowBreaksCrates
        // Carried supply crate: m_impactEnergyScale raised while in the hand
        // (CarryCrateEnergyScale), map value given back at the release.
        int crateEnergyField = -1;
        float crateMapEnergy = -1.f;
        bool crateEnergyRaised = false;
        bool throwPending = false;   // grip opened: thrown after the game's detach
        double throwT = 0.0;
        int measureTicks = 0;
        float handSpeedAtRelease = 0.f;
        float propSpeedMax = 0.f;
        float mass = -1.f;           // kg, the prop's own (not the 1 kg it is carried at)
        PropWeight::What weight;     // what it weighs in the hand (vr_prop_weight.h)
        PropGrip::V3 boxCentre, boxSize;
        float gameErr = -1.f, gameErrTime = -1.f;   // CGrabController m_error / m_errorTime, last target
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
    // The second prop, in the other hand (vr_second_prop.cpp): the game carries one only, this one the mod moves. And
    // those let go from there, until their groups are back.
    Carry g_T;
    Carry g_G;   // a lying gun held to pull its magazine (vr_pickup.cpp), the other hand may hold g_T
    Carry g_Loose[4];

    // The prop in the hand, or the one just thrown, against windows and vents (vr_prop_smash.h).
    constexpr float kSmashMinKg = 0.9f;      // paper, mice, pads: never
    constexpr float kSmashLightKg = 2.f;     // the game's own limit for props on glass: under it, a hard throw only
    constexpr double kSmashThrownSec = 3.0;
    constexpr double kSmashStepSec = 0.1;    // a held prop's speeds this old still count (the glass has stopped it)
    struct SmashTrack
    {
        void* ent = nullptr;
        int index = 0;
        bool held = false;
        float mass = -1.f;
        float slowed = 1.f;     // thrown: how much its weight in the hand took off its speed
        double t0 = 0.0, stepT[PropSmash::Prop::kSteps]{};
        Vector v[PropSmash::Prop::kSteps]{};   // newest first
        int steps = 0;
        void Push(const Vector& s, double t)
        {
            for (int i = PropSmash::Prop::kSteps - 1; i > 0; --i)
            {
                v[i] = v[i - 1];
                stepT[i] = stepT[i - 1];
            }
            v[0] = s;
            stepT[0] = t;
            steps = (std::min)(steps + 1, PropSmash::Prop::kSteps);
        }
    } g_STs[2];   // [1] the second prop

    void SmashBegin(Game* game, const Carry& hold, bool held, float slowed = 1.f)
    {
        SmashTrack& st = g_STs[&hold == &g_T ? 1 : 0];
        st = SmashTrack{};
        if (!bmvr::g_PropSmash || hold.flare || !(hold.mass >= kSmashMinKg))
            return;
        st.ent = hold.ent;
        st.index = hold.index;
        st.held = held;
        st.mass = hold.mass;
        st.slowed = slowed;
        st.t0 = NowSec();
        PropSmash::Scan(game);
    }

    void SmashTick(VR* vr, Game* game, void* player, int which)
    {
        SmashTrack& st = g_STs[which];
        if (!st.ent)
            return;
        const double now = NowSec();
        if (!bmvr::g_PropSmash || game->ServerEntityByIndex(st.index) != st.ent || (st.held && !(which ? g_T : g_C).active)
            || (!st.held && now - st.t0 > kSmashThrownSec))
        {
            st = SmashTrack{};
            return;
        }
        Vector o{}, mins{}, maxs{};
        QAngle a{};
        if (!ReadAt(st.ent, g_PropF.absOrigin, o) || !ReadAt(st.ent, g_PropF.absAngles, a)
            || !ReadAt(st.ent, g_PropF.mins, mins) || !ReadAt(st.ent, g_PropF.maxs, maxs))
            return;
        // Held: the swing of the hand itself, not the player's walking or turning.
        Vector v{};
        if (st.held ? (which ? vr->SecondPropHandVelocity(v) : vr->CarryHandVelocity(v)) : PhysGetVelocity(st.ent, v))
            st.Push(v, now);
        PropSmash::Prop p;
        p.index = st.index;
        p.held = st.held;
        // Slowed by its weight it breaks the glass from the same throw (as the supply crates).
        p.needCmS = st.held ? bmvr::g_PropSmashCmS
            : (st.mass < kSmashLightKg ? bmvr::g_PropSmashLightCmS : bmvr::g_PropSmashThrowCmS) / st.slowed;
        const Mat3 r = FromAngles(a);
        p.centre = o + Apply(r, (mins + maxs) * 0.5f);
        const Vector half = (maxs - mins) * 0.5f;
        for (int k = 0; k < 3; ++k)
        {
            p.axis[k] = r.c[k];
            p.half[k] = (&half.x)[k];
        }
        // Thrown: this tick's and the last one's (it may just have bounced off).
        const int most = st.held ? PropSmash::Prop::kSteps : 2;
        for (int i = 0; i < st.steps && i < most && now - st.stepT[i] < kSmashStepSec; ++i)
            p.v[p.steps++] = st.v[i];
        PropSmash::Check(game, player, p);
    }

    // Give a carried crate its map impact energy scale back (release, replaced carry).
    void RestoreCarriedCrateEnergy(Carry& hold)
    {
        if (hold.crateEnergyRaised && hold.ent && hold.crateEnergyField > 0)
            WriteAt(hold.ent, hold.crateEnergyField, hold.crateMapEnergy);
        hold.crateEnergyRaised = false;
    }

    void LogCarryStats(const char* what, int index, const Carry::Stats& st)
    {
        if (st.ticks <= 0)
            return;
        Game::logMsg("Physical carry: %s entity %d: %d ticks, prop off its target avg %.1f max %.1f u, past %.0f u (server pose drawn) in %d ticks, %d hand/server draw switches, player speed max %.0f u/s",
            what, index, st.ticks, st.errSum / st.ticks, st.errMax, kDrawMaxErr, st.over, st.switches, st.speedMax);
    }

    // m_iName and other string_t fields: a guarded copy ("" when unreadable).
    void ReadName(const void* ent, int off, char* out, size_t n)
    {
        out[0] = 0;
        const char* p = nullptr;
        if (!ReadAt(ent, off, p) || !p)
            return;
        BMVR_TRY
        {
            size_t k = 0;
            for (; k + 1 < n && p[k]; ++k)
                out[k] = p[k];
            out[k] = 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
    }

    const char* EntClass(Game* game, uint32_t h, int& index)
    {
        index = -1;
        if (h == 0 || h == 0xFFFFFFFFu)
            return "none";
        index = static_cast<int>(h & Offsets::kEHandleEntryMask);
        if (index == 0)
            return "world";
        void* e = game->ServerEntityByIndex(index);
        const void* m = e ? DataMapOf(e) : nullptr;
        const char* c = m ? DataMapClass(m) : nullptr;
        return c ? c : "?";
    }

    // Player diagnostics around a carry (user 2026-12-14: picking up a
    // power cord plug moved the player around; the bm_c4a1a1 plugs switch
    // a point_playermoveconstraint on at the pickup: radius around the
    // socket, movement slowed in its outer band, outside = the map drops
    // the plug). Per server tick while carrying, 3 s after a release and
    // while a move constraint is on: moves the player's own velocity does
    // not explain, the constraint switching, a 2 s window of the player's
    // distance to its centre.
    struct PlayerWatch
    {
        bool have = false;
        int lastTick = 0;
        Vector lastOrigin{};
        double untilT = 0.0;
        int jumpLines = 0;          // per carry, capped
        float lastRadius = 0.f, lastDist = -1.f;
        double constraintOnT = 0.0;
        double winT = 0.0;
        int winTicks = 0, winBand = 0, winOutside = 0;
        float winDistMin = 1e9f, winDistMax = 0.f, winSpeedMax = 0.f, winUnexplained = 0.f;
    } g_W;
    constexpr float kJumpLogMin = 4.f;   // u in one step past the player's own velocity
    constexpr int kJumpLinesMax = 40;

    struct MoveConstraint
    {
        float radius = 0.f, width = 0.f, speed = 0.f;
        Vector centre{};
        uint32_t ent = 0;
    };

    MoveConstraint ReadMoveConstraint(const void* player)
    {
        MoveConstraint c;
        ReadAt(player, g_PlayerF.constraintRadius, c.radius);
        ReadAt(player, g_PlayerF.constraintWidth, c.width);
        ReadAt(player, g_PlayerF.constraintSpeed, c.speed);
        ReadAt(player, g_PlayerF.constraintCenter, c.centre);
        ReadAt(player, g_PlayerF.constraintEnt, c.ent);
        return c;
    }

    void FormatConstraint(const MoveConstraint& c, const Vector& player, char* out, size_t n)
    {
        if (c.radius <= 0.f)
            snprintf(out, n, "no move constraint");
        else
            snprintf(out, n, "move constraint: player %.0f u from its centre (radius %.0f, slowed past %.0f to x%.2f)",
                (player - c.centre).Length(), c.radius, c.radius - c.width, c.speed);
    }

    void WatchPlayer(Game* game, void* player)
    {
        Vector o{}, v{};
        if (!ReadAt(player, g_PlayerF.absOrigin, o))
            return;
        ReadAt(player, g_PlayerF.absVelocity, v);
        const MoveConstraint c = ReadMoveConstraint(player);
        const double now = NowSec();
        const float dist = c.radius > 0.f ? (o - c.centre).Length() : -1.f;
        if ((c.radius > 0.f) != (g_W.lastRadius > 0.f))
        {
            if (c.radius > 0.f)
            {
                int idx = -1;
                const char* cls = EntClass(game, c.ent, idx);
                g_W.constraintOnT = now;
                Game::logMsg("Player move constraint on (%s %d): centre (%.0f %.0f %.0f) radius %.0f, width %.0f (slowed to x%.2f past %.0f u from the centre, moving out), player %.0f u from the centre%s",
                    cls, idx, c.centre.x, c.centre.y, c.centre.z, c.radius, c.width, c.speed, c.radius - c.width, dist,
                    dist > c.radius ? ": ALREADY OUTSIDE (the map breaks it = drops the plug)" : "");
            }
            else
                Game::logMsg("Player move constraint off after %.2f s (player %.0f u from its centre at the last tick)",
                    now - g_W.constraintOnT, g_W.lastDist);
            g_W.lastRadius = c.radius;
        }
        g_W.lastDist = dist;
        const bool watch = g_C.active || now < g_W.untilT || c.radius > 0.f;
        if (!watch)
        {
            g_W.have = false;
            return;
        }

        int tick = 0;
        const bool haveTick = ReadAt(player, g_PlayerF.tickBase, tick);
        const int n = (g_W.have && haveTick) ? tick - g_W.lastTick : 1;
        if (g_W.have && n == 0)
            return;   // no server tick since the last usercmd
        if (g_W.have && n > 0 && n < 8)
        {
            const float dt = static_cast<float>(n) * game->TickInterval();
            const Vector moved = o - g_W.lastOrigin;
            const Vector own = v * dt;
            const float extra = (moved - own).Length();
            if (extra > 1.f)
                g_W.winUnexplained += extra;
            if (extra > kJumpLogMin && g_W.jumpLines < kJumpLinesMax)
            {
                ++g_W.jumpLines;
                uint32_t gh = 0;
                ReadAt(player, g_PlayerF.groundEnt, gh);
                int gi = -1;
                const char* gcls = EntClass(game, gh, gi);
                float propDist = -1.f;
                void* prop = g_C.active ? g_C.ent : g_C.restoreEnt;
                const int pidx = g_C.active ? g_C.index : g_C.restoreIndex;
                Vector po{};
                if (prop && game->ServerEntityByIndex(pidx) == prop && ReadAt(prop, g_PropF.absOrigin, po))
                    propDist = (po - o).Length();
                char cs[160];
                FormatConstraint(c, o, cs, sizeof cs);
                Game::logMsg("Player jump: moved %.1f u past its own velocity in %d tick(s): moved (%.1f %.1f %.1f), own (%.1f %.1f %.1f), now at (%.0f %.0f %.0f); %s; ground %s %d; prop %.0f u away; %s%s",
                    extra, n, moved.x, moved.y, moved.z, own.x, own.y, own.z, o.x, o.y, o.z,
                    g_C.active ? "carrying" : "after the release", gcls, gi, propDist, cs,
                    g_W.jumpLines == kJumpLinesMax ? " (last jump line this carry)" : "");
            }
        }
        // Pushed with real velocity (past sprint speed, 320) while carrying.
        const float hspeed = sqrtf(v.x * v.x + v.y * v.y);
        if (g_C.active && hspeed > 340.f && g_W.jumpLines < kJumpLinesMax)
        {
            ++g_W.jumpLines;
            uint32_t gh = 0;
            ReadAt(player, g_PlayerF.groundEnt, gh);
            int gi = -1;
            const char* gcls = EntClass(game, gh, gi);
            Vector po{};
            float propDist = -1.f;
            if (g_C.ent && game->ServerEntityByIndex(g_C.index) == g_C.ent && ReadAt(g_C.ent, g_PropF.absOrigin, po))
                propDist = (po - o).Length();
            Game::logMsg("Player fast: %.0f u/s (velocity %.0f %.0f %.0f) while carrying, at (%.0f %.0f %.0f), ground %s %d, prop %.0f u away",
                hspeed, v.x, v.y, v.z, o.x, o.y, o.z, gcls, gi, propDist);
        }
        g_W.have = true;
        g_W.lastTick = tick;
        g_W.lastOrigin = o;

        if (c.radius > 0.f)
        {
            ++g_W.winTicks;
            g_W.winDistMin = (std::min)(g_W.winDistMin, dist);
            g_W.winDistMax = (std::max)(g_W.winDistMax, dist);
            g_W.winBand += (dist > c.radius - c.width && dist <= c.radius) ? 1 : 0;
            g_W.winOutside += dist > c.radius ? 1 : 0;
            g_W.winSpeedMax = (std::max)(g_W.winSpeedMax, sqrtf(v.x * v.x + v.y * v.y));
        }
        if (g_W.winT <= 0.0)
            g_W.winT = now;
        else if (now - g_W.winT >= 2.0)
        {
            if (g_W.winTicks > 0)
                Game::logMsg("Player move constraint, 2 s: %d ticks, player %.0f..%.0f u from the centre (radius %.0f, slowed past %.0f), %d ticks slowed, %d outside, speed max %.0f u/s, moved %.1f u past its own velocity",
                    g_W.winTicks, g_W.winDistMin, g_W.winDistMax, c.radius, c.radius - c.width, g_W.winBand, g_W.winOutside,
                    g_W.winSpeedMax, g_W.winUnexplained);
            else if (g_W.winUnexplained > 4.f)
                Game::logMsg("Player watch, 2 s: moved %.1f u past its own velocity (%s)", g_W.winUnexplained,
                    g_C.active ? "carrying" : "after the release");
            g_W.winT = now;
            g_W.winTicks = g_W.winBand = g_W.winOutside = 0;
            g_W.winDistMin = 1e9f;
            g_W.winDistMax = g_W.winSpeedMax = g_W.winUnexplained = 0.f;
        }
    }

    // The game's own CBaseEntity::SetCollisionGroup (offsets.h), checked
    // once: it has the physics objects recheck their contacts. A bare write
    // of m_CollisionGroup does not (until 2026-12-15; suspect in a vphysics
    // crash with a chair in the hand). Not the traced function: the groups
    // stay as they are.
    bool SetCollisionGroup(void* ent, int group)
    {
        using Fn = void(__thiscall*)(void*, int);
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static Fn s_fn = nullptr;
        if (s_state == 0)
        {
            s_state = -1;
            unsigned char* base = reinterpret_cast<unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kBytes[] = { 0x55, 0x8B, 0xEC, 0x53, 0x8B, 0xD9, 0x56, 0x57, 0x8B, 0x7D, 0x08,
                0x39, 0xBB, 0xE0, 0x01, 0x00, 0x00 };
            bool match = false;
            if (base)
            {
                BMVR_TRY { match = std::memcmp(base + Offsets::kCBaseEntity_SetCollisionGroup_Server, kBytes, sizeof(kBytes)) == 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            if (match)
            {
                s_fn = reinterpret_cast<Fn>(base + Offsets::kCBaseEntity_SetCollisionGroup_Server);
                s_state = 1;
            }
            Game::logMsg("Physical carry: server SetCollisionGroup rva 0x%X %s", Offsets::kCBaseEntity_SetCollisionGroup_Server,
                match ? "ok" : "bytes differ: a carried prop can block the player");
            if (!match)
                Game::noteMissingOffset("server SetCollisionGroup (physical carry)");
        }
        if (!s_fn || !ent)
            return false;
        bool ok = false;
        BMVR_TRY { s_fn(ent, group); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        if (!ok)
        {
            static bool s_logged = false;
            if (!s_logged)
                Game::logMsg("Physical carry: SetCollisionGroup(%d) faulted", group);
            s_logged = true;
        }
        return ok;
    }

    // The carried prop's children (m_hMoveChild, then each one's
    // m_hMovePeer; their own children too), solid ones moved to interactive
    // debris. Server-only children (no edict) are not reachable and skipped.
    void PassChildren(Game* game, Carry& hold, void* ent, int depth, int& visited)
    {
        uint32_t h = 0;
        if (depth > 3 || !ReadAt(ent, g_PropF.moveChild, h))
            return;
        while (h != 0 && h != 0xFFFFFFFFu && visited < 32)
        {
            ++visited;
            const int idx = static_cast<int>(h & Offsets::kEHandleEntryMask);
            void* c = game->ServerEntityByIndex(idx);
            const void* cmap = c ? DataMapOf(c) : nullptr;
            if (!cmap)
            {
                Game::logMsg("Physical carry: child handle %08X not reachable (server-only entity?)", h);
                break;   // its peer handle is on the entity itself
            }
            const char* ccls = DataMapClass(cmap);
            const int gOff = FindField(cmap, "m_CollisionGroup", kFieldInteger);
            const void* coll = nullptr;
            const int cbase = FindEmbedded(cmap, "m_Collision", coll);
            const int sOff = coll ? FindField(coll, "m_nSolidType", kFieldCharacter) : -1;
            unsigned char solid = 255;   // unknown = treated as solid
            if (cbase > 0 && sOff >= 0)
                ReadAt(c, cbase + sOff, solid);
            int group = -1;
            const bool readG = ReadAt(c, gOff, group);
            const bool change = readG && solid != 0 && group != kCollisionGroupInteractiveDebris
                && hold.childCount < Carry::kMaxChildren;
            if (solid != 0 && hold.partCount < Carry::kMaxChildren)
                hold.parts[hold.partCount++] = idx;
            if (change && SetCollisionGroup(c, kCollisionGroupInteractiveDebris))
                hold.children[hold.childCount++] = Carry::Child{c, idx, group};
            char name[64];
            ReadName(c, g_PropF.name, name, sizeof name);
            Game::logMsg("Physical carry: child entity %d '%s' name '%s', solid %d, group %d%s",
                idx, ccls ? ccls : "?", name, solid == 255 ? -1 : static_cast<int>(solid), group,
                change ? " -> 3 (passable while carried)" : "");
            PassChildren(game, hold, c, depth + 1, visited);
            if (!ReadAt(c, g_PropF.movePeer, h))
                break;
        }
    }

    // Groups back (children still the same entities only).
    void RestoreChildren(Game* game, Carry& hold)
    {
        for (int i = 0; i < hold.childCount; ++i)
        {
            const Carry::Child& ch = hold.children[i];
            if (ch.ent && game->ServerEntityByIndex(ch.index) == ch.ent)
                SetCollisionGroup(ch.ent, ch.group);
        }
        hold.childCount = 0;
    }

    // A prop further than touching (pointed at, the game's Use reach, or
    // handed over) comes to the palm along the line hand -> its centre,
    // keeping its rotation. Returns how far.
    float PullIn(Vector& o, const Vector& centre, const Vector& size, const Mat3& propRot, const Vector& hand)
    {
        Vector d = centre - hand;
        const float dist = d.Length();
        if (dist <= 0.01f)
            return 0.f;
        const Vector dir = d * (1.f / dist);
        const Vector u = ApplyT(propRot, dir);
        const float halfAlong = 0.5f * (fabsf(size.x * u.x) + fabsf(size.y * u.y) + fabsf(size.z * u.z));
        const float want = halfAlong + kPalmGap;
        if (dist <= want)
            return 0.f;
        o = o - dir * (dist - want);
        return dist - want;
    }

    // In the hand: a crate's impact energy, the collision groups (its children's too). Returns the group it had.
    int BeginHold(Game* game, Carry& hold, const void* omap)
    {
        // A carried supply crate breaks when smacked into something, as in HL2VR:
        // the game's pickup carries props at 1 kg (REDUCED_CARRY_MASS), HL2VR's
        // hands at 10 kg (vrplayer_hands.cpp), and impact energy goes with the
        // mass; BM's crates also have physdamagescale 0.1. Raise the crate's
        // impact energy scale while it is in the hand (1.0 = HL2VR's 10 kg x 0.1).
        // Hits from the player do not count (the game: players cannot
        // damage held objects). Not the second prop: the mod holds it at its own weight.
        if (hold.crate && &hold != &g_T && bmvr::g_CarryCrateEnergyScale > 0.f)
        {
            hold.crateEnergyField = omap ? FindField(omap, "m_impactEnergyScale", kFieldFloat) : -1;
            if (hold.crateEnergyField > 0 && ReadAt(hold.ent, hold.crateEnergyField, hold.crateMapEnergy)
                && hold.crateMapEnergy >= 0.f && bmvr::g_CarryCrateEnergyScale > hold.crateMapEnergy
                && WriteAt(hold.ent, hold.crateEnergyField, bmvr::g_CarryCrateEnergyScale))
                hold.crateEnergyRaised = true;
            Game::logMsg("Crate carry: entity %d impact energy scale %.2f -> %.2f while held (field %d)",
                hold.index, hold.crateMapEnergy, hold.crateEnergyRaised ? bmvr::g_CarryCrateEnergyScale : hold.crateMapEnergy,
                hold.crateEnergyField);
        }
        int group = -1;
        if (ReadAt(hold.ent, g_PropF.group, group) && group != kCollisionGroupInteractiveDebris
            && SetCollisionGroup(hold.ent, kCollisionGroupInteractiveDebris))
            hold.savedGroup = group;
        int visited = 0;
        PassChildren(game, hold, hold.ent, 0, visited);
        return group;
    }

    // Let go, its hold needed for another one: its groups go back once it is clear of the player.
    void Loosen(Game* game, const Carry& hold, void* ent, int index, double t)
    {
        if (hold.savedGroup < 0 && !hold.childCount)
            return;
        Carry* to = &g_Loose[0];
        for (Carry& c : g_Loose)
            if (!c.restorePending || (to->restorePending && c.releaseT < to->releaseT))
                to = &c;
        if (to->restorePending && game->ServerEntityByIndex(to->restoreIndex) == to->restoreEnt)
        {
            if (to->savedGroup >= 0)
                SetCollisionGroup(to->restoreEnt, to->savedGroup);
            RestoreChildren(game, *to);
        }
        *to = hold;
        to->active = false;
        to->restorePending = true;
        to->restoreEnt = ent;
        to->restoreIndex = index;
        to->releaseT = t;
    }

    // What an earlier hold of the same prop still has to put back is this one's to put back.
    void Adopt(Carry& c)
    {
        auto from = [&](Carry& o) {
            if (&o == &c || o.ent != c.ent || o.index != c.index || (!o.active && !o.restorePending))
                return;
            RestoreCarriedCrateEnergy(o);
            c.savedGroup = o.savedGroup;
            c.childCount = o.childCount;
            std::copy(o.children, o.children + o.childCount, c.children);
            o = Carry{};
        };
        from(g_T);
        from(g_G);
        for (Carry& o : g_Loose)
            from(o);
        if (!g_C.active)
            from(g_C);
    }

    // Give the dropped prop its collision group back once it is clear of
    // the player (else the player is stuck in it).
    void RestoreWhenClear(Game* game, void* player, const void* pmap, Carry& hold)
    {
        if (!hold.restorePending)
            return;
        void* ent = hold.restoreEnt;
        if (game->ServerEntityByIndex(hold.restoreIndex) != ent)
        {
            RestoreChildren(game, hold);
            hold.restorePending = false;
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
            if (hold.savedGroup >= 0)
                SetCollisionGroup(ent, hold.savedGroup);
            const int nChildren = hold.childCount;
            RestoreChildren(game, hold);
            hold.restorePending = false;
            Game::logMsg("Physical carry: entity %d collision group %d back after %.2f s (%d child(ren) too)",
                hold.restoreIndex, hold.savedGroup, NowSec() - hold.releaseT, nChildren);
        }
    }

    // The prop leaves the hand at that speed (the hand's own), less by its weight, plus the player's.
    const char* ThrowProp(Game* game, void* player, Carry& hold, const Vector& hv)
    {
        CrateWatch& cw = g_CWs[&hold == &g_T ? 1 : 0];
        Vector v = hv;
        const float s = v.Length();
        if (!hold.flare && s > kThrowMaxSpeed)
            v = v * (kThrowMaxSpeed / s);
        // Heavier props leave slower (an arm's push, not a fixed speed).
        float mass = -1.f, weightScale = 1.f, slowed = 1.f;
        if (bmvr::g_ThrowByWeight && !hold.flare)
        {
            auto scale = [](float kg) { return kg > 0.f && std::isfinite(kg) ? std::clamp(std::sqrt(10.f / kg), 0.35f, 1.f) : 1.f; };
            mass = VrPhys::GetMass(PropPhys(hold.ent));
            weightScale = scale(mass);
            if (bmvr::g_PropWeight > 0.f)
            {
                // By what it weighs in the hand, and no more than arms can put into it: 20 kg at 5 m/s.
                const float before = weightScale, most = 39.37f * std::sqrt(2.f * kThrowJoule / (std::max)(hold.weight.kg, 0.01f));
                mass = hold.weight.kg;
                weightScale = (std::min)(scale(mass), most / (std::max)(v.Length(), 1.f));
                slowed = (std::max)(before / weightScale, 1.f);
            }
            v = v * weightScale;
        }
        Vector playerVel{};
        if (player && g_PlayerF.absVelocity > 0)
            ReadAt(player, g_PlayerF.absVelocity, playerVel);
        v += playerVel;
        const Vector spin(0.f, kFlareSpinDeg, 0.f);
        const char* how = PhysSetVelocity(hold.ent, v, hold.flare ? &spin : nullptr) ? "throw" : "throw failed";
        if (std::strcmp(how, "throw") == 0)
            SmashBegin(game, hold, false, slowed);
        if (mass > 0.f)
            Game::logMsg("Physical carry: throw of a %.1f kg prop at x%.2f speed", mass, weightScale);
        // A thrown supply crate breaks like a launched prop: CPhysicsProp's first
        // collision after a launch takes x10 damage unless the player threw it
        // (adapted from HL2VR's CItem_ItemCrate::OnPhysGunDrop, item_itemcrate.cpp).
        if (bmvr::g_ThrowBreaksCrates && hold.crate && std::strcmp(how, "throw") == 0)
        {
            const void* cmap = DataMapOf(hold.ent);
            const int first = cmap ? FindField(cmap, "m_bFirstCollisionAfterLaunch", kFieldBoolean) : -1;
            const int byPlayer = cmap ? FindField(cmap, "m_bThrownByPlayer", kFieldBoolean) : -1;
            const bool ok = first > 0 && WriteAt(hold.ent, first, true);
            if (ok && byPlayer > 0)
                WriteAt(hold.ent, byPlayer, false);
            // Watch it (and, with ThrowCrateEnergyScale > 0, lift the map's physics
            // damage scale (physdamagescale, 0.1 on the supply crates) until the
            // first impact).
            cw = CrateWatch{};
            cw.ent = hold.ent;
            cw.index = hold.index;
            cw.t0 = NowSec();
            cw.first = first;
            cw.byPlayer = byPlayer;
            cw.health = cmap ? FindField(cmap, "m_iHealth", kFieldInteger) : -1;
            cw.energy = cmap ? FindField(cmap, "m_impactEnergyScale", kFieldFloat) : -1;
            ReadAt(hold.ent, cw.health, cw.lastHp);
            ReadAt(hold.ent, cw.energy, cw.mapEnergy);
            // Slowed by its weight it breaks from the same throw: the damage goes by speed squared.
            const float energyScale = bmvr::g_ThrowCrateEnergyScale * slowed * slowed;
            if (energyScale > 0.f && cw.mapEnergy >= 0.f && energyScale > cw.mapEnergy && WriteAt(hold.ent, cw.energy, energyScale))
                cw.energyRestored = false;
            cw.lastSpeed = v.Length();
            Game::logMsg("Crate throw: entity %d thrown at %.0f u/s: first-impact flag %s (fields %d/%d), health %d (field %d), "
                "impact energy scale %.2f -> %.2f (field %d)",
                hold.index, v.Length(), ok ? "set" : "FIELD NOT FOUND", first, byPlayer, cw.lastHp, cw.health,
                cw.mapEnergy, cw.energyRestored ? cw.mapEnergy : energyScale, cw.energy);
        }
        return how;
    }

    // Shared with the render thread (draw pose).
    struct Shared
    {
        std::mutex lock;
        bool active = false;
        int index = 0;
        bool left = false;
        Vector localPos{};
        Mat3 localRot{};
        PropGrip::Eased fit;
        PropWeight::What weight;
        PropGrip::V3 boxCentre, boxSize;
        bool kit = false;
        float err = 0.f;
        int parts[Carry::kMaxChildren] = {};
        int partCount = 0;
        // The prop just let go, still in the hand: hands and guns pass it
        // until it is clear of them (VR::IsCarriedPart, vr_prop_push.cpp).
        int letGoIndex = 0;
        double letGoT = 0.0;
    } g_Shared, g_SharedT, g_SharedG;   // g_C's, g_T's, g_G's

    void PublishShared(const Carry& hold = g_C)
    {
        Shared& sh = &hold == &g_T ? g_SharedT : &hold == &g_G ? g_SharedG : g_Shared;
        std::lock_guard<std::mutex> lock(sh.lock);
        sh.active = hold.active;
        sh.index = hold.index;
        sh.left = hold.left;
        sh.localPos = hold.localPos;
        sh.localRot = hold.localRot;
        sh.fit = hold.fit;
        sh.weight = hold.weight;
        sh.boxCentre = hold.boxCentre;
        sh.boxSize = hold.boxSize;
        sh.err = hold.err;
        sh.kit = hold.kit;
        sh.partCount = hold.partCount;
        for (int i = 0; i < hold.partCount; ++i)
            sh.parts[i] = hold.parts[i];
    }
}

namespace HeavyProps
{
    M34 Pose(const Vector& origin, const QAngle& angles) { return GripPose(origin, FromAngles(angles)); }

    void Unpose(const M34& m, Vector& origin, QAngle& angles)
    {
        Mat3 r;
        for (int c = 0; c < 3; ++c)
            r.c[c] = Vector(m.m[0][c], m.m[1][c], m.m[2][c]);
        origin = Vector(m.m[0][3], m.m[1][3], m.m[2][3]);
        angles = ToAngles(r);
    }

    static Carried NowOf(Shared& sh)
    {
        Carried c;
        std::lock_guard<std::mutex> lock(sh.lock);
        if (!sh.active)
            return c;
        c.index = sh.index;
        c.left = sh.left;
        c.weight = sh.weight;
        c.centre = sh.boxCentre;
        c.size = sh.boxSize;
        Vector pos = sh.localPos;
        Mat3 rot = sh.localRot;
        HeldPose(sh.fit, NowSec(), pos, rot);
        c.hold = GripPose(pos, rot);
        return c;
    }
    Carried CarriedNow() { return NowOf(g_Shared); }
    Carried SecondNow() { return NowOf(g_SharedT); }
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
    Mat3 kitBody;
    const bool kit = IsKitClass(DataMapClass(omap)) && KitPose(PropPhys(prop), origin, angles, kitBody);
    if (kit)
        mins = kKitMins, maxs = kKitMaxs;

    const Vector curOrigin = origin;
    const bool left = m_GrabHandLeft;
    Vector hand{};
    QAngle handAng{};
    if (!CarryHandPose(left, hand, handAng))
        return false;
    const Mat3 handRot = FromAngles(handAng);

    const Mat3 propRot = FromAngles(angles);
    const Vector centreLocal = (mins + maxs) * 0.5f;
    const Vector size = maxs - mins;
    const Vector centre = origin + Apply(propRot, centreLocal);
    auto pullIn = [&](Vector& o) { return PullIn(o, centre, size, propRot, hand); };

    // The hand's grip on it, from where it is now (before it is pulled in).
    auto askGrip = [&] {
        PropGrip::Ask(left, GripPose(ApplyT(handRot, curOrigin - hand), MulT(handRot, propRot)), { mins.x, mins.y, mins.z }, { maxs.x, maxs.y, maxs.z });
    };

    if (g_C.active && g_C.reanchor && g_C.handle == propH && g_C.pickupHandle == pickupH && g_C.ent == prop)
    {
        // Handed to the other hand (VR::PhysicalCarryHandOver): the prop's
        // pose in the new hand, from where it is now; groups stay changed.
        Vector o = origin;
        const float pulled = pullIn(o);
        g_C.reanchor = false;
        g_C.left = left;
        g_C.localPos = ApplyT(handRot, o - hand);
        g_C.localRot = MulT(handRot, propRot);
        g_C.target = Vector(0.f, 0.f, 0.f);
        g_C.fit = PropGrip::Eased{};
        askGrip();
        CarryThrowBegin(left);
        Game::logMsg("Physical carry: entity %d now in the %s hand, offset (%.1f %.1f %.1f) |%.1f|, pulled in %.1f",
            index, left ? "left" : "right", g_C.localPos.x, g_C.localPos.y, g_C.localPos.z, g_C.localPos.Length(), pulled);
    }

    if (!g_C.active || g_C.handle != propH || g_C.pickupHandle != pickupH || g_C.ent != prop)
    {
        // New carry: store the prop's pose in hand space. In both hands (vr_heavy_props.cpp): it stays where it is, they
        // have it already.
        const bool bothHands = HeavyPropGripped() == index;
        const bool second = g_T.active && g_T.ent == prop, stays = second && g_T.left == left;   // was the second prop
        const Carry was = second ? g_T : Carry{};
        const float pulled = bothHands || stays ? 0.f : pullIn(origin);
        // A carry the game replaced without a release (user 2026-12-14: a
        // second pickup of the same plug left the first holding it): its
        // groups back first.
        if (g_C.active)
        {
            Game::logMsg("Physical carry: carry of entity %d replaced without a release (pickup %08X -> %08X): its groups back",
                g_C.index, g_C.pickupHandle, pickupH);
            if (g_C.savedGroup >= 0 && g_C.ent && m_Game->ServerEntityByIndex(g_C.index) == g_C.ent)
            {
                SetCollisionGroup(g_C.ent, g_C.savedGroup);
                RestoreCarriedCrateEnergy(g_C);
            }
            RestoreChildren(m_Game, g_C);
            CarryThrowEnd();
        }
        // The one before still has to get its group back: later, it may be on the player yet.
        else if (g_C.restorePending && g_C.restoreEnt)
            Loosen(m_Game, g_C, g_C.restoreEnt, g_C.restoreIndex, g_C.releaseT);
        g_C = Carry{};
        g_C.active = true;
        g_C.kit = kit;
        {
            std::lock_guard<std::mutex> lock(g_Shared.lock);
            g_Shared.letGoIndex = 0;
        }
        g_C.pickupHandle = pickupH;
        g_C.handle = propH;
        g_C.index = index;
        g_C.ent = prop;
        g_C.left = left;
        g_C.localPos = ApplyT(handRot, origin - hand);
        g_C.localRot = MulT(handRot, propRot);
        if (stays)
        {
            g_C.localPos = was.localPos;
            g_C.localRot = was.localRot;
            g_C.fit = was.fit;
        }
        Adopt(g_C);
        if (second)
            PublishShared(g_T);
        const char* cls = DataMapClass(omap);
        g_C.flare = IsFlareClass(cls);
        if (!bothHands && !stays)
            askGrip();
        g_C.crate = cls && (std::strcmp(cls, "CItem_Crate") == 0 || std::strcmp(cls, "CItem_ItemCrate") == 0);
        ReadAt(grabController, g_PickupF.savedMass, g_C.mass);
        g_C.boxCentre = { centreLocal.x, centreLocal.y, centreLocal.z };
        g_C.boxSize = { size.x, size.y, size.z };
        {
            C_BaseEntity* client = m_Game->GetClientEntity(index);
            g_C.weight = PropWeight::Of(client ? m_Game->GetEntityModelName(client) : nullptr, g_C.mass, g_C.boxSize);
        }
        SmashBegin(m_Game, g_C, true);
        CarryThrowBegin(left);
        const int group = BeginHold(m_Game, g_C, omap);
        Game::logMsg("Physical carry: grab %s hand, entity %d '%s'%s, offset (%.1f %.1f %.1f) |%.1f|, pulled in %.1f, size (%.0f %.0f %.0f), group %d -> %d",
            left ? "left" : "right", index, cls ? cls : "?", g_C.flare ? " (flare)" : "", g_C.localPos.x, g_C.localPos.y, g_C.localPos.z,
            g_C.localPos.Length(), pulled, size.x, size.y, size.z, group,
            g_C.savedGroup >= 0 ? kCollisionGroupInteractiveDebris : group);
        {
            char name[64];
            ReadName(prop, g_PropF.name, name, sizeof name);
            uint32_t parentH = 0;
            ReadAt(prop, g_PropF.parent, parentH);
            int parentIdx = -1;
            const char* parentCls = EntClass(m_Game, parentH, parentIdx);
            void* phys = PropPhys(prop);
            Vector po{};
            ReadAt(player, g_PlayerF.absOrigin, po);
            char cs[160];
            FormatConstraint(ReadMoveConstraint(player), po, cs, sizeof cs);
            Game::logMsg("Physical carry: entity %d name '%s', own mass %.1f kg (carried at %.1f), in the hand %.2f kg%s, moveable %d, parent %s %d; prop centre (%.0f %.0f %.0f) %.0f u from the player at (%.0f %.0f %.0f), hand %.0f u from the player; %s",
                index, name, g_C.mass, VrPhys::GetMass(phys), g_C.weight.kg, bothHands ? " (both hands)" : "", VrPhys::IsMoveable(phys) ? 1 : 0, parentCls, parentIdx,
                centre.x, centre.y, centre.z, (centre - po).Length(), po.x, po.y, po.z, (hand - po).Length(), cs);
        }
        g_W.jumpLines = 0;
    }

    if (PropGrip::M34 hold; PropGrip::Answer(g_C.left, hold))
        g_C.fit.Add(hold, NowSec());
    Vector heldPos = g_C.localPos;
    Mat3 heldRot = g_C.localRot;
    HeldPose(g_C.fit, NowSec(), heldPos, heldRot);
    pos = hand + Apply(handRot, heldPos);
    ang = ToAngles(Mul(handRot, heldRot));
    HeavyPropPose(index, pos, ang);
    // How far the server prop is from where it should be (its last
    // target; the first tick: from where it is going). Large = pulled in
    // still, or blocked: drawn where the server has it.
    ReadAt(grabController, g_PickupF.error, g_C.gameErr);
    ReadAt(grabController, g_PickupF.errorTime, g_C.gameErrTime);
    const bool wasOver = g_C.err > kDrawMaxErr;
    g_C.err = (curOrigin - (g_C.target.LengthSqr() > 0.f ? g_C.target : pos)).Length();
    g_C.target = pos;
    if (kit)
        KitToBody(pos, ang);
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
                LogCarryStats("2 s window,", g_C.index, g_C.win);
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
            LogCarryStats("held", g_C.index, g_C.total);
            Vector hv{};
            // Props leave at the hand's speed at the let-go; flares keep the
            // grenade estimate (strongest stretch; user 2026-12-15).
            const bool haveV = g_C.throwPending && TryGetThrowVelocity(hv, !g_C.flare);
            CarryThrowEnd();
            if (!gone)
                RestoreCarriedCrateEnergy(g_C);
            g_C.active = false;
            g_C.handSpeedAtRelease = haveV ? hv.Length() : -1.f;
            const char* how = "drop";
            if (!gone && !held && haveV && hv.Length() >= kThrowMinSpeed)
            {
                how = ThrowProp(m_Game, player, g_C, hv);
                if (bmvr::g_PerfLog)
                    LogLastThrow();
            }
            g_C.releaseT = NowSec();
            g_C.measureTicks = gone ? 0 : 8;
            g_C.propSpeedMax = 0.f;
            g_C.restorePending = !gone && (g_C.savedGroup >= 0 || g_C.childCount > 0);
            if (gone)
                RestoreChildren(m_Game, g_C);
            g_C.restoreEnt = g_C.ent;
            g_C.restoreIndex = g_C.index;
            PublishShared();
            {
                std::lock_guard<std::mutex> lock(g_Shared.lock);
                g_Shared.letGoIndex = gone || !bmvr::g_LetGoPassesHands ? 0 : g_C.index;
                g_Shared.letGoT = NowSec();
            }
            Game::logMsg("Physical carry: released entity %d (%s), hand speed %.0f u/s (%s), %.0f ms after the grip opened",
                g_C.index, gone ? "prop gone" : !held ? (g_C.throwPending ? "let go" : "GAME DROPPED IT, grip still closed") : "switched off",
                g_C.handSpeedAtRelease, how, g_C.throwPending ? (NowSec() - g_C.throwT) * 1000.0 : -1.0);
            {
                Vector po{};
                if (pmap)
                    ReadAt(player, g_PlayerF.absOrigin, po);
                char cs[160];
                FormatConstraint(pmap ? ReadMoveConstraint(player) : MoveConstraint{}, po, cs, sizeof cs);
                if (g_W.lastRadius > 0.f && pmap && ReadMoveConstraint(player).radius <= 0.f)
                    snprintf(cs, sizeof cs, "move constraint switched off this tick (player %.0f u from its centre the tick before)", g_W.lastDist);
                Game::logMsg("Physical carry: at the release: prop %.1f u off our target, game carry error %.1f u (for %.2f s); %s",
                    g_C.err, g_C.gameErr, g_C.gameErrTime, cs);
            }
            g_W.untilT = NowSec() + 3.0;
            g_C.throwPending = false;
        }
    }

    if (pmap)
    {
        WatchPlayer(m_Game, player);
        SmashTick(this, m_Game, player, 0);
        SmashTick(this, m_Game, player, 1);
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

    // Thrown supply crate: log the first impact, health changes and whether it broke (3 s).
    for (CrateWatch& cw : g_CWs)
    {
        if (!cw.ent)
            continue;
        const double age = NowSec() - cw.t0;
        auto restoreEnergy = [&](void* e) {
            if (!cw.energyRestored && e)
                WriteAt(e, cw.energy, cw.mapEnergy);
            cw.energyRestored = true;
        };
        if (m_Game->ServerEntityByIndex(cw.index) != cw.ent)
        {
            Game::logMsg("Crate throw: entity %d gone after %.2f s (broke), peak %.0f u/s", cw.index, age, cw.peakSpeed);
            cw = CrateWatch{};
        }
        else
        {
            Vector v{};
            const float sp = PhysGetVelocity(cw.ent, v) ? v.Length() : -1.f;
            bool firstNow = true;
            ReadAt(cw.ent, cw.first, firstNow);
            int hp = cw.lastHp;
            ReadAt(cw.ent, cw.health, hp);
            if (cw.lastFirst && !firstNow)
            {
                // Where it was (player feet = origin): tells a contact with the
                // player / the throwing hand from the floor.
                Vector co{}, po{};
                const bool haveCo = g_PropF.absOrigin > 0 && ReadAt(cw.ent, g_PropF.absOrigin, co);
                const bool havePo = pmap && g_PlayerF.absOrigin > 0 && ReadAt(player, g_PlayerF.absOrigin, po);
                char where[96] = "";
                if (haveCo && havePo)
                    snprintf(where, sizeof where, ", crate %.0f u above the player's feet, %.0f u from the player sideways",
                        co.z - po.z, Vector(co.x - po.x, co.y - po.y, 0.f).Length());
                // A contact right after the let-go that did no damage (the hand,
                // the player, a brush the crate was resting against) spent the
                // game's one x10 first impact (log 2026-12-19: 0.01-0.03 s, health
                // unchanged, crate then lands whole). Re-arm it once.
                const bool rearm = !cw.rearmed && age < kCrateRearmSec && hp == cw.lastHp
                    && bmvr::g_CrateRearmFirstImpact && WriteAt(cw.ent, cw.first, true);
                Game::logMsg("Crate throw: entity %d first impact after %.2f s at %.0f u/s (now %.0f), health %d -> %d%s%s",
                    cw.index, age, cw.lastSpeed, sp, cw.lastHp, hp, where,
                    rearm ? ": no damage this soon after the throw, first-impact flag set again" : "");
                if (rearm)
                {
                    cw.rearmed = true;
                    firstNow = true;
                }
                else
                    restoreEnergy(cw.ent);
            }
            else if (hp != cw.lastHp)
                Game::logMsg("Crate throw: entity %d health %d -> %d after %.2f s (speed %.0f -> %.0f)",
                    cw.index, cw.lastHp, hp, age, cw.lastSpeed, sp);
            cw.lastFirst = firstNow;
            cw.lastHp = hp;
            if (sp >= 0.f)
            {
                cw.lastSpeed = sp;
                cw.peakSpeed = (std::max)(cw.peakSpeed, sp);
            }
            if (age > 3.0)
            {
                Game::logMsg("Crate throw: entity %d still whole after 3 s, health %d, first-impact flag %s",
                    cw.index, hp, firstNow ? "never cleared (no impact seen)" : "cleared");
                restoreEnergy(cw.ent);
                cw = CrateWatch{};
            }
        }
    }

    RestoreWhenClear(m_Game, player, pmap, g_C);
    for (Carry& c : g_Loose)
        RestoreWhenClear(m_Game, player, pmap, c);
}

bool VR::CarryServerUseDrop(void* player, void(__thiscall* playerUse)(void*), const char* why)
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
    Game::logMsg("Carry: Use sent to the server's PlayerUse only (%s): %s",
        why, !ok ? "PlayerUse faulted" : dropped ? "dropped" : "still held");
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

bool VR::PhysicalCarryDrawPose(int& index, Vector& origin, QAngle& angles) const
{
    return CarryDrawPoseOf(0, index, origin, angles);
}

bool VR::CarryDrawPoseOf(int which, int& index, Vector& origin, QAngle& angles) const
{
    Shared& sh = which == 2 ? g_SharedG : which ? g_SharedT : g_Shared;
    bool left = false;
    Vector localPos{};
    Mat3 localRot{};
    PropGrip::Eased fit;
    {
        std::lock_guard<std::mutex> lock(sh.lock);
        if (!sh.active || sh.err > kDrawMaxErr)
            return false;
        index = sh.index;
        left = sh.left;
        localPos = sh.localPos;
        localRot = sh.localRot;
        fit = sh.fit;
    }
    if (!which && HeavyPropPose(index, origin, angles))
        return true;
    HeldPose(fit, NowSec(), localPos, localRot);
    Vector hand{};
    QAngle handAng{};
    if (!CarryHandPose(left, hand, handAng))
        return false;
    const Mat3 handRot = FromAngles(handAng);
    origin = hand + Apply(handRot, localPos);
    angles = ToAngles(Mul(handRot, localRot));
    return true;
}

bool VR::HeldIsKit(int which, int entityIndex) const
{
    Shared& sh = which ? g_SharedT : g_Shared;
    std::lock_guard<std::mutex> lock(sh.lock);
    return sh.active && sh.kit && sh.index == entityIndex;
}

bool VR::KitBox(void* serverEnt, PropBox& box)
{
    Mat3 body;
    if (!IsKitClass(DataMapClass(DataMapOf(serverEnt))) || !KitPose(box.phys, box.origin, box.angles, body))
        return false;
    box.mins = kKitMins;
    box.maxs = kKitMaxs;
    return true;
}

bool VR::HeldKitMove(int entityIndex, const void* boneToWorld, float out[12]) const
{
    int index = 0;
    Vector o{};
    QAngle a{};
    const int which = HeldIsKit(0, entityIndex) ? 0 : HeldIsKit(1, entityIndex) ? 1 : -1;
    Vector at{};
    Mat3 is;
    if (!boneToWorld || which < 0 || !CarryDrawPoseOf(which, index, o, a) || index != entityIndex || !KitPoseOfBones(boneToWorld, at, is))
        return false;
    // move x is = wanted
    const Mat3 want = FromAngles(a);
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            float v = 0.f;
            for (int k = 0; k < 3; ++k)
                v += (&want.c[k].x)[r] * (&is.c[k].x)[c];
            out[r * 4 + c] = v;
        }
        out[r * 4 + 3] = (&o.x)[r] - (out[r * 4] * at.x + out[r * 4 + 1] * at.y + out[r * 4 + 2] * at.z);
    }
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

bool VR::CarryPropInHand(bool physicalLeft) const
{
    if (HeavyPropInHand(physicalLeft))
        return true;
    if (SecondPropHand() == (physicalLeft ? 0 : 1))
        return true;
    std::lock_guard<std::mutex> lock(g_Shared.lock);
    return g_Shared.active && g_Shared.left == physicalLeft;
}

void VR::CarryCollectGrip(void (*invalidateBones)(void* clientEnt))
{
    for (const bool left : { true, false })
    {
        if (!PropGrip::Collecting(left))
            continue;
        int index = HeavyPropInHand(left) ? HeavyPropGripped() : 0, count = 0, parts[Carry::kMaxChildren];
        if (!index)
        {
            bool gunLeft = false;
            Shared& sh = HeldGun(gunLeft) && gunLeft == left ? g_SharedG : SecondPropHand() == (left ? 0 : 1) ? g_SharedT : g_Shared;
            std::lock_guard<std::mutex> lock(sh.lock);
            if (!sh.active || sh.left != left)
                continue;
            index = sh.index;
            count = sh.partCount;
            std::copy(sh.parts, sh.parts + count, parts);
        }
        const bool kit = HeldIsKit(0, index) || HeldIsKit(1, index);
        PropGrip::Collect(m_Game, left, index, parts, count, invalidateBones, kit ? KitGripPose : nullptr);
    }
}

bool VR::PhysicalCarryHandNear(bool left) const
{
    if (!g_C.active || !g_C.ent || !m_Game || g_C.left == left || m_Game->ServerEntityByIndex(g_C.index) != g_C.ent)
        return false;
    Vector hand{};
    QAngle ha{};
    if (!CarryHandPose(left, hand, ha))
        return false;
    Vector o{}, mins{}, maxs{};
    QAngle a{};
    if (!ReadAt(g_C.ent, g_PropF.absOrigin, o) || !ReadAt(g_C.ent, g_PropF.absAngles, a)
        || !ReadAt(g_C.ent, g_PropF.mins, mins) || !ReadAt(g_C.ent, g_PropF.maxs, maxs))
        return false;
    const Vector l = ApplyT(FromAngles(a), hand - o);
    auto out = [](float v, float lo, float hi) { return v < lo ? lo - v : (v > hi ? v - hi : 0.f); };
    const float dx = out(l.x, mins.x, maxs.x), dy = out(l.y, mins.y, maxs.y), dz = out(l.z, mins.z, maxs.z);
    const float gap = sqrtf(dx * dx + dy * dy + dz * dz);
    static int s_log;
    if (s_log < 20)
    {
        ++s_log;
        Game::logMsg("Physical carry: %s hand %.1f u from carried entity %d (hand-over within %.0f)", left ? "left" : "right",
            gap, g_C.index, kHandOverReach);
    }
    return gap <= kHandOverReach;
}

void VR::PhysicalCarryHandOver(bool left)
{
    if (!g_C.active)
        return;
    g_C.reanchor = true;
    CarryThrowEnd();
    Game::logMsg("Physical carry: entity %d handed from the %s hand to the %s hand", g_C.index,
        g_C.left ? "left" : "right", left ? "left" : "right");
}

void VR::PhysicalCarryStaysIn(bool left, const FingerFit::M34& grab, const PropGrip::Eased& fit)
{
    if (!g_C.active)
        return;
    g_C.left = left;
    g_C.reanchor = false;
    g_C.localPos = Vector(grab.m[0][3], grab.m[1][3], grab.m[2][3]);
    for (int c = 0; c < 3; ++c)
        g_C.localRot.c[c] = Vector(grab.m[0][c], grab.m[1][c], grab.m[2][c]);
    g_C.fit = fit;
    CarryThrowEnd();
    CarryThrowBegin(left);
    PublishShared();
}

bool VR::CarryOwnsServerEntity(void* ent) const
{
    if (!ent)
        return false;
    void* e = ent;
    for (int depth = 0; e && depth < 5; ++depth)
    {
        if ((g_C.active && e == g_C.ent) || (g_T.active && e == g_T.ent) || (g_G.active && e == g_G.ent))
            return true;
        uint32_t h = 0;
        if (!ReadAt(e, g_PropF.parent, h) || h == 0 || h == 0xFFFFFFFFu)
            return false;
        e = m_Game->ServerEntityByIndex(static_cast<int>(h & Offsets::kEHandleEntryMask));
    }
    return false;
}

bool VR::IsCarriedPart(IHandleEntity* ent) const
{
    if (!ent || !m_Game)
        return false;
    int idx[3 * Carry::kMaxChildren + 7];
    int n = 0;
    if (const int heavy = HeavyPropGripped(); heavy && !m_HandTraceHeavyProp)
        idx[n++] = heavy;
    for (Shared* sh : { &g_Shared, &g_SharedT, &g_SharedG })
    {
        std::lock_guard<std::mutex> lock(sh->lock);
        if (sh->letGoIndex > 0 && bmvr::g_LetGoPassesHands)
            idx[n++] = sh->letGoIndex;
        if (sh->active)
        {
            idx[n++] = sh->index;
            for (int i = 0; i < sh->partCount; ++i)
                idx[n++] = sh->parts[i];
        }
    }
    if (n == 0)
        return false;
    for (int i = 0; i < n; ++i)
    {
        C_BaseEntity* e = idx[i] > 0 ? m_Game->GetClientEntity(idx[i]) : nullptr;
        if (e && static_cast<IHandleEntity*>(e) == ent)
            return true;
    }
    return false;
}

int VR::LetGoPropIndex(int which, double& ageSec) const
{
    Shared& sh = which == 2 ? g_SharedG : which ? g_SharedT : g_Shared;
    std::lock_guard<std::mutex> lock(sh.lock);
    if (sh.letGoIndex <= 0 || !bmvr::g_LetGoPassesHands)
        return 0;
    ageSec = NowSec() - sh.letGoT;
    return sh.letGoIndex;
}

void VR::ClearLetGoProp(int index)
{
    for (Shared* s : { &g_Shared, &g_SharedT, &g_SharedG })
    {
        std::lock_guard<std::mutex> lock(s->lock);
        if (s->letGoIndex == index)
            s->letGoIndex = 0;
    }
}

bool ServerDataMap::SetServerCollisionGroup(void* ent, int group) { return SetCollisionGroup(ent, group); }

// The second prop (vr_second_prop.cpp). No pickup of the game's: it is moved to the hand by its speed, as a thrown one
// gets its own, so walls and other props still stop it.
void VR::NoteGunMesh(int entityIndex, const Vector& origin, const QAngle& angles, const float mesh[12])
{
    // Lit = lying there: one in a soldier's hands is drawn by the hand, not by its entity.
    if (entityIndex != m_PickupTarget[0].load(std::memory_order_acquire) && entityIndex != m_PickupTarget[1].load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    if (m_GunMeshKnown)
        return;
    bmvr::wmp5::Mat m, ent, inv;
    std::memcpy(m, mesh, sizeof(m));
    const Mat3 r = FromAngles(angles);
    for (int i = 0; i < 3; ++i)
    {
        for (int c = 0; c < 3; ++c)
            ent[i][c] = (&r.c[c].x)[i];
        ent[i][3] = (&origin.x)[i];
    }
    bmvr::wmp5::Inverse(ent, inv);
    bmvr::wmp5::Mat rel;
    bmvr::wmp5::Mul(inv, m, rel);
    if (std::fabs(rel[0][3]) + std::fabs(rel[1][3]) + std::fabs(rel[2][3]) > 40.f)
        return;   // not drawn where the entity is
    std::memcpy(m_GunMeshInEntity, rel, sizeof(rel));
    m_GunMeshKnown = true;
    Game::logMsg("Dropped MP5: mesh in its entity: %.2f %.2f %.2f, x axis %.2f %.2f %.2f", rel[0][3], rel[1][3], rel[2][3], rel[0][0], rel[1][0], rel[2][0]);
}

// The pose of its entity in the hand that has the pistol grip in the fist and the barrel ahead.
bool VR::GunByItsGrip(Vector& pos, float (&axes)[9]) const
{
    bmvr::wmp5::Mat rel, inv, at;
    {
        std::lock_guard<std::mutex> lock(m_GunMagLock);
        if (!m_GunMeshKnown)
            return false;
        std::memcpy(rel, m_GunMeshInEntity, sizeof(rel));
    }
    bmvr::wmp5::Inverse(rel, inv);
    bmvr::wmp5::Mul(bmvr::wmp5::kMeshInHand, inv, at);
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            axes[c * 3 + r] = at[r][c];
    pos = Vector(at[0][3], at[1][3], at[2][3]);
    return true;
}

bool VR::SecondCarryTake(bool left, int index, bool gun)
{
    Carry& T = gun ? g_G : g_T;
    void* prop = index > 0 && m_Game ? m_Game->ServerEntityByIndex(index) : nullptr;
    const void* omap = prop ? DataMapOf(prop) : nullptr;
    if (!omap || T.active || (g_C.active && g_C.ent == prop) || (gun ? g_T : g_G).ent == prop)
        return false;
    ResolveProp(omap);
    const char* cls = DataMapClass(omap);
    void* phys = PropPhys(prop);
    Vector o{}, mins{}, maxs{}, v{}, hand{};
    QAngle a{}, ha{};
    if (!g_PropF.ok || IsFlareClass(cls) || !phys || !VrPhys::IsMoveable(phys) || !VrPhys::GetVelocity(phys, v)
        || !ReadAt(prop, g_PropF.absOrigin, o) || !ReadAt(prop, g_PropF.absAngles, a) || !ReadAt(prop, g_PropF.mins, mins)
        || !ReadAt(prop, g_PropF.maxs, maxs) || !CarryHandPose(left, hand, ha))
        return false;
    Mat3 body;
    const bool kit = IsKitClass(cls) && KitPose(phys, o, a, body);
    if (kit)
        mins = kKitMins, maxs = kKitMaxs;
    const Mat3 handRot = FromAngles(ha), rot = FromAngles(a);
    const Vector mid = (mins + maxs) * 0.5f, size = maxs - mins;
    T = Carry{};
    T.kit = kit;
    T.active = true;
    T.index = index;
    T.ent = prop;
    T.left = left;
    Vector gunPos{};
    Mat3 gunRot;
    float axes[9];
    const bool byGrip = gun && cls && std::strcmp(cls, "CWeapon_MP5") == 0 && GunByItsGrip(gunPos, axes);
    for (int c = 0; byGrip && c < 3; ++c)
        gunRot.c[c] = Vector(axes[c * 3], axes[c * 3 + 1], axes[c * 3 + 2]);
    PropGrip::Ask(left, byGrip ? GripPose(gunPos, gunRot) : GripPose(ApplyT(handRot, o - hand), MulT(handRot, rot)), { mins.x, mins.y, mins.z },
        { maxs.x, maxs.y, maxs.z });
    const float pulled = byGrip ? (hand + Apply(handRot, gunPos) - o).Length() : PullIn(o, o + Apply(rot, mid), size, rot, hand);
    T.localPos = byGrip ? gunPos : ApplyT(handRot, o - hand);
    T.localRot = byGrip ? gunRot : MulT(handRot, rot);
    T.crate = cls && (std::strcmp(cls, "CItem_Crate") == 0 || std::strcmp(cls, "CItem_ItemCrate") == 0);
    T.mass = VrPhys::GetMass(phys);
    T.boxCentre = { mid.x, mid.y, mid.z };
    T.boxSize = { size.x, size.y, size.z };
    C_BaseEntity* client = m_Game->GetClientEntity(index);
    T.weight = PropWeight::Of(client ? m_Game->GetEntityModelName(client) : nullptr, T.mass, T.boxSize);
    Adopt(T);
    BeginHold(m_Game, T, omap);
    if (!gun)
        SmashBegin(m_Game, T, true);
    ClearLetGoProp(index);
    PublishShared(T);
    Game::logMsg("Second prop: %s hand takes entity %d '%s' (%.1f kg, %.2f kg in the hand), pulled in %.1f u", left ? "left" : "right", index,
        cls ? cls : "?", T.mass, T.weight.kg, pulled);
    return true;
}

void VR::SecondCarryServerTick(void* player)
{
    SecondCarryTick(player, false);
    SecondCarryTick(player, true);
}

void VR::SecondCarryTick(void* player, bool gun)
{
    Carry& T = gun ? g_G : g_T;
    if (!m_Game || !T.active)
        return;
    const double now = NowSec();
    const float dt = static_cast<float>(now - T.throwT);   // since the last target
    if (T.throwT > 0.0 && dt < 0.004f)
        return;
    T.throwT = now;
    void* phys = m_Game->ServerEntityByIndex(T.index) == T.ent ? PropPhys(T.ent) : nullptr;
    Vector o{}, hand{};
    QAngle a{}, ha{};
    if (!phys || !player || !VrPhys::IsMoveable(phys) || !ReadAt(T.ent, g_PropF.absOrigin, o) || !ReadAt(T.ent, g_PropF.absAngles, a))
    {
        SecondCarryLetGo(player, nullptr, "gone", gun);
        return;
    }
    Mat3 body = FromAngles(a);
    if (T.kit && !KitPose(phys, o, a, body))
        return;
    if (!CarryHandPose(T.left, hand, ha))
        return;
    if (PropGrip::M34 hold; PropGrip::Answer(T.left, hold))
        T.fit.Add(hold, now);
    Vector pos = T.localPos;
    Mat3 rot = T.localRot;
    HeldPose(T.fit, now, pos, rot);
    const Mat3 handRot = FromAngles(ha), cur = FromAngles(a);
    pos = hand + Apply(handRot, pos);
    rot = Mul(handRot, rot);
    // The hand's own speed, and what is left of the way within a few ticks.
    constexpr float kTau = 0.035f, kMost = 700.f, kMostCatchUp = 300.f, kMostTurn = 1200.f, kBlockedU = 45.f;
    constexpr double kBlockedSec = 0.5;
    Vector v = (pos - o) * (1.f / kTau);
    if (const float s = v.Length(); s > kMostCatchUp)
        v = v * (kMostCatchUp / s);   // not rammed into what is in its way
    if (T.target.LengthSqr() > 0.f && dt < 0.1f)
    {
        const Vector moved = pos - T.target;
        if (moved.Length() < 24.f)   // not a teleport
            v += moved * (0.8f / dt);
    }
    if (const float s = v.Length(); s > kMost)
        v = v * (kMost / s);
    const PropWeight::V3 turn = PropWeight::TurnBetween(GripPose(o, cur), GripPose(o, rot));
    Vector w = ApplyT(body, Vector(turn.x, turn.y, turn.z)) * RAD2DEG(1.f / kTau);
    if (const float s = w.Length(); s > kMostTurn)
        w = w * (kMostTurn / s);
    T.err = T.target.LengthSqr() > 0.f ? (o - T.target).Length() : (o - pos).Length();
    T.target = pos;
    if (T.err < kBlockedU)
        T.winT = now;
    if (!std::isfinite(v.x + v.y + v.z + w.x + w.y + w.z) || (T.winT > 0.0 && now - T.winT > kBlockedSec))
    {
        SecondCarryLetGo(player, nullptr, "caught behind something", gun);
        return;
    }
    if (T.winT <= 0.0)
        T.winT = now;
    if (!VrPhys::SetVelocity(phys, v, &w))
    {
        SecondCarryLetGo(player, nullptr, "cannot be moved", gun);
        return;
    }
    T.total.Add(T.err, T.err > kDrawMaxErr, 0.f);
    PublishShared(T);
}

// speed: the hand's, nullptr = just dropped.
void VR::SecondCarryLetGo(void* player, const Vector* speed, const char* why, bool gun)
{
    Carry& T = gun ? g_G : g_T;
    Shared& sh = gun ? g_SharedG : g_SharedT;
    if (!T.active)
        return;
    const bool gone = !m_Game || m_Game->ServerEntityByIndex(T.index) != T.ent;
    const char* how = "dropped";
    if (player)
        if (const void* pmap = DataMapOf(player))
            ResolvePlayer(pmap);
    if (!gone)
    {
        RestoreCarriedCrateEnergy(T);
        T.active = false;
        if (speed && speed->Length() >= kThrowMinSpeed)
            how = ThrowProp(m_Game, player, T, *speed);
        else
        {
            // Not on at the speed that brought it to the hand.
            Vector v = speed ? *speed : Vector{}, pv{};
            if (player && g_PlayerF.absVelocity > 0 && ReadAt(player, g_PlayerF.absVelocity, pv))
                v += pv;
            const Vector none{};
            PhysSetVelocity(T.ent, v, &none);
        }
    }
    T.active = false;
    LogCarryStats("second prop, held", T.index, T.total);
    Game::logMsg("Second prop: entity %d let go by the %s hand (%s), hand %.0f u/s: %s", T.index, T.left ? "left" : "right", why,
        speed ? speed->Length() : 0.f, gone ? "gone" : how);
    if (gone)
        RestoreChildren(m_Game, T);
    else
        Loosen(m_Game, T, T.ent, T.index, NowSec());
    PublishShared(T);
    std::lock_guard<std::mutex> lock(sh.lock);
    sh.letGoIndex = gone || !bmvr::g_LetGoPassesHands ? 0 : T.index;
    sh.letGoT = NowSec();
}

int VR::HeldGun(bool& left) const
{
    std::lock_guard<std::mutex> lock(g_SharedG.lock);
    left = g_SharedG.left;
    return g_SharedG.active ? g_SharedG.index : 0;
}

int VR::SecondPropHand() const
{
    std::lock_guard<std::mutex> lock(g_SharedT.lock);
    return !g_SharedT.active ? -1 : g_SharedT.left ? 0 : 1;
}

const void* VR::SecondPropClientEntity() const
{
    const int index = HeavyProps::SecondNow().index;
    return index > 0 && m_Game ? m_Game->GetClientEntity(index) : nullptr;
}
