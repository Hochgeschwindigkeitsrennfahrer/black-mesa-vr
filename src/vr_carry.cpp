// What the hands hold (user 2026-12-27: "the same (single) approach"): one hold per hand, moved by the mod. The game's own
// pickup (one prop, CPlayerPickupController) only says what is taken: its start hands the prop over (vr_carry_weapon.cpp,
// VR::CarryFromGame) and is taken down again.
//  - At the grab the prop's pose relative to the hand is stored (a prop pointed at from further away is pulled in until its
//    surface touches the palm, keeping its rotation); every server tick its speed is set to what brings it to that pose on
//    the hand now, so walls and other props still stop it (VR::CarryTick);
//  - while held it does not block the player (collision group interactive debris); the group goes back once the dropped prop
//    is clear of the player; its solid children (a power plug's prop_dynamic on its func_physbox) get the same group, else
//    the player stands on the prop in the hand and is launched / dragged;
//  - it is drawn at the hand's latest pose while the server prop follows (VR::CarryDrawPoseOf);
//  - the prop gets the game's own pickup and drop calls (vr_pickup_signal.cpp): maps listen to them;
//  - let go it leaves at the hand's speed plus the player's; a slow hand is a plain drop. A flare keeps the grenade estimate
//    and tumbles end over end.
// Approach after HL2VR (CVRPlayerPickupController::Init / GetObjectOffsetInHandSpace, CVRHandMotionController::DetachEntity,
// CVRPlayerHand::ShouldClientOverrideControllerPosition). BM's fields are read by name from the server datamaps.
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
#include "vr_pickup_signal.h"
#include "vr_prop_smash.h"
#include "vr_held_clutter.h"
#include "vr_crate_smack.h"
#include "in_buttons.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <windows.h>

namespace
{
    using namespace ServerDataMap;

    constexpr int kCollisionGroupDebris = 1;             // COLLISION_GROUP_DEBRIS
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

    // A prop taken from further away is drawn on its way from where it lay to the hand. The server's is slower (it must not ram
    // what is in between), so its distance only counts once it has had the time to get there.
    struct Reach
    {
        PropGrip::M34 from;   // where it lay, in the world
        double t0 = 0.0, until = 0.0;
        float sec = 0.f;      // 0 = it was at the hand already
        void Begin(const PropGrip::M34& lay, float dist, double now)
        {
            from = lay;
            t0 = now;
            sec = dist > 0.5f ? std::clamp(dist / 500.f, 0.03f, 0.09f) : 0.f;
            until = sec > 0.f ? now + 0.1 + dist / 300.f : 0.0;   // 300 u/s: CarryTick's kMostCatchUp
        }
        bool ServerOnItsWay(double now) const { return now < until; }
        PropGrip::M34 At(const PropGrip::M34& held, double now) const
        {
            if (sec <= 0.f || now >= t0 + sec)
                return held;
            const float left = 1.f - std::clamp(static_cast<float>((now - t0) / sec), 0.f, 1.f);
            return PropGrip::Between(from, held, 1.f - left * left);   // off at once, slower at the hand
        }
    };

    // Something is in the way of a held prop (a railing): it is pressed against it softly instead of driven into it at
    // full speed every tick, which made it bounce (user 2026-12-27, a barrel in both hands). Along it, it still moves freely.
    struct InTheWay
    {
        static constexpr float kPress = 15.f, kFull = 300.f;   // u/s into it
        Vector dir{};          // into what blocks it
        float press = kFull;   // how fast it may go that way now
        int behind = 0;        // ticks in a row it did not get where it was sent
        Vector sent{}, was{};
        bool have = false;
        bool Blocked() const { return press < kFull; }
        void Moved(const Vector& o, float dt)
        {
            if (have && dt > 0.f && dt < 0.1f)
            {
                const Vector went = o - was;
                const float t = (std::min)(dt, 1.f / 60.f);   // it moves by the tick, dt is the clock's
                if (Blocked())
                {
                    const float wanted = sent.Dot(dir) * t;
                    if (wanted < 0.05f * t || went.Dot(dir) > 0.5f * wanted)
                        press = (std::min)(press * 2.f, kFull);   // free again, or turned away from it
                    else
                        press = kPress;
                }
                else if (const float s = sent.Length(); s > 40.f)
                {
                    behind = went.Dot(sent) < 0.4f * s * s * t ? behind + 1 : 0;
                    if (behind >= 2)
                    {
                        const Vector miss = sent * t - went;
                        dir = miss * (1.f / (std::max)(miss.Length(), 0.001f));
                        press = kPress;
                        behind = 0;
                    }
                }
                else
                    behind = 0;
            }
            was = o;
            have = true;
        }
        void Limit(Vector& v)
        {
            if (const float into = v.Dot(dir); Blocked() && into > press)
                v = v - dir * (into - press);
            sent = v;
        }
    };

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
    } g_CWs[2];                 // by the hand that threw it, [0] left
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
            cls ? cls : "?", f.ok ? "ok" : "MISSING: this prop cannot be held", f.absOrigin, f.absAngles,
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
    // The pose that sits at (at, rot) in the physics body's axes; body: those axes.
    bool PoseOnBody(void* phys, const Vector& at, const Mat3& rot, Vector& o, QAngle& a, Mat3& body)
    {
        Vector p{};
        QAngle ang{};
        if (!VrPhys::GetPosition(phys, p, ang))
            return false;
        body = FromAngles(ang);
        o = p + Apply(body, at);
        a = ToAngles(Mul(body, rot));
        return true;
    }
    bool KitPose(void* phys, Vector& o, QAngle& a, Mat3& body) { return PoseOnBody(phys, kKitAt, kKitRot, o, a, body); }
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

    // One hold: server state.
    struct Carry
    {
        bool active = false;
        int index = 0;
        void* ent = nullptr;
        bool left = false;
        Vector localPos{};
        Mat3 localRot{};
        PropGrip::Eased fit;
        Reach reach;
        InTheWay way;
        bool arrived = false;   // it has been in the hand: from then on the glove stays on it
        double nearT = 0.0;     // last within kDrawMaxErr: a hard swing leaves it further behind for a moment
        PropGrip::M34 at;    // where the server has it
        Vector target{};
        bool kit = false;   // a health kit (KitPose)
        // Another ragdoll (a dead headcrab): its entity's angles never change, so turned to the hand by those it turned on and
        // on (headset, 2026-12-28). Its entity's pose as it was at the grab goes with its physics body: here in the body's axes.
        bool limp = false;
        Vector limpAt{};
        Mat3 limpRot{};
        float err = 0.f;
        int savedGroup = -1;     // group to put back (-1 = not changed)
        // Solid children parented to the prop (a power plug's solid
        // tpplug.mdl prop_dynamic on its func_physbox, user 2026-12-14: the
        // player stood on it and was launched / dragged): passed through
        // like the prop, their groups go back with it.
        struct Child { void* ent = nullptr; int index = 0; int group = -1; };
        static constexpr int kMaxChildren = 8;
        Child children[kMaxChildren];
        int childCount = 0;
        // Every solid child (changed or already passable) and every drawn
        // model, client = server index: the hand / arm traces skip them like
        // the prop itself, the hand is fitted to them.
        int parts[kMaxChildren] = {};
        int partCount = 0;
        // After the release.
        bool restorePending = false;
        void* restoreEnt = nullptr;
        int restoreIndex = 0;
        double releaseT = 0.0;
        bool flare = false;
        bool crate = false;          // CItem_Crate (supply crate): ThrowBreaksCrates
        double tickT = 0.0;          // the last target
        double t0 = 0.0;             // taken: the earlier of two is the first (CarriedNow)
        bool told = false;           // the prop was told it is in the player's hands (vr_pickup_signal.h)
        float mass = -1.f;           // kg, the prop's own
        PropWeight::What weight;     // what it weighs in the hand (vr_prop_weight.h)
        PropGrip::V3 boxCentre, boxSize;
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
        } total;
        double winT = 0.0;           // last within reach of its place
    };
    bool LimpBegin(Carry& c, void* phys, const Vector& o, const Mat3& rot)
    {
        Vector at{};
        QAngle ang{};
        if (!VrPhys::GetPosition(phys, at, ang))
            return false;
        const Mat3 b = FromAngles(ang);
        c.limpAt = ApplyT(b, o - at);
        c.limpRot = MulT(b, rot);
        return c.limp = true;
    }
    bool LimpPose(const Carry& c, void* phys, Vector& o, QAngle& a, Mat3& body) { return PoseOnBody(phys, c.limpAt, c.limpRot, o, a, body); }
    Carry g_H[2];   // by hand, [0] left
    Carry g_G;      // a lying gun held to pull its magazine (vr_pickup.cpp), the other hand may hold something
    // Let go, until their groups are back.
    Carry g_Loose[4];

    std::atomic<bool> g_NewLevel{ false };
    // The one taken first, nullptr = both hands empty.
    const Carry* First()
    {
        const Carry &l = g_H[0], &r = g_H[1];
        if (l.active && r.active)
            return l.t0 <= r.t0 ? &l : &r;
        return l.active ? &l : r.active ? &r : nullptr;
    }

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
        bool crate = false;     // a supply crate (vr_crate_smack.h)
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
    } g_STs[2];   // by hand, [0] left

    void SmashBegin(Game* game, const Carry& hold, bool held, float slowed = 1.f)
    {
        SmashTrack& st = g_STs[hold.left ? 0 : 1];
        st = SmashTrack{};
        const bool crate = held && hold.crate && bmvr::g_ThrowBreaksCrates;
        if (!(bmvr::g_PropSmash || crate) || hold.flare || !(hold.mass >= kSmashMinKg))
            return;
        st.crate = crate;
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
        if (!(bmvr::g_PropSmash || st.crate) || game->ServerEntityByIndex(st.index) != st.ent || (st.held && !(g_H[which].active && g_H[which].ent == st.ent))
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
        if (st.held ? vr->HandVelocity(which, v) : PhysGetVelocity(st.ent, v))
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
        if (st.crate && CrateSmack::Check(vr, game, player, p))
            st = SmashTrack{};   // once per grab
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
        const Carry* const held = First();
        const bool watch = held || now < g_W.untilT || c.radius > 0.f;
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
                Vector po{};
                if (held && game->ServerEntityByIndex(held->index) == held->ent && ReadAt(held->ent, g_PropF.absOrigin, po))
                    propDist = (po - o).Length();
                char cs[160];
                FormatConstraint(c, o, cs, sizeof cs);
                Game::logMsg("Player jump: moved %.1f u past its own velocity in %d tick(s): moved (%.1f %.1f %.1f), own (%.1f %.1f %.1f), now at (%.0f %.0f %.0f); %s; ground %s %d; prop %.0f u away; %s%s",
                    extra, n, moved.x, moved.y, moved.z, own.x, own.y, own.z, o.x, o.y, o.z,
                    held ? "carrying" : "after the release", gcls, gi, propDist, cs,
                    g_W.jumpLines == kJumpLinesMax ? " (last jump line this carry)" : "");
            }
        }
        // Pushed with real velocity (past sprint speed, 320) while carrying.
        const float hspeed = sqrtf(v.x * v.x + v.y * v.y);
        if (held && hspeed > 340.f && g_W.jumpLines < kJumpLinesMax)
        {
            ++g_W.jumpLines;
            uint32_t gh = 0;
            ReadAt(player, g_PlayerF.groundEnt, gh);
            int gi = -1;
            const char* gcls = EntClass(game, gh, gi);
            Vector po{};
            float propDist = -1.f;
            if (game->ServerEntityByIndex(held->index) == held->ent && ReadAt(held->ent, g_PropF.absOrigin, po))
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
                    held ? "carrying" : "after the release");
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
            // A model that nothing collides with is still what the hand holds: Blue Shift's plug in its unseen box (user
            // 2026-12-28, the glove closed on the box, in the air beside the plug).
            C_BaseEntity* drawn = game->GetClientEntity(idx);
            const char* mdl = solid == 0 && drawn && !game->EntityNoDraw(drawn) ? game->GetEntityModelName(drawn) : nullptr;
            if ((solid != 0 || (mdl && std::strstr(mdl, ".mdl"))) && hold.partCount < Carry::kMaxChildren)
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

    // In the hand: the collision groups (its children's too). Returns the group it had. A supply crate smacked into something
    // breaks: it is held at its own weight (the game's pickup made it 1 kg), and the impact goes by that.
    int BeginHold(Game* game, Carry& hold)
    {
        int group = -1;
        if (ReadAt(hold.ent, g_PropF.group, group) && group != kCollisionGroupInteractiveDebris
            && SetCollisionGroup(hold.ent, kCollisionGroupInteractiveDebris))
            hold.savedGroup = group == kCollisionGroupDebris ? -1 : group;   // debris stays interactive, as after the game's own
            // pickup (CPlayerPickupController::Init): debris passes characters, so a thrown flare lit nobody (user 2026-12-30)
        else if (group == kCollisionGroupInteractiveDebris)
            VrPhys::RecheckCollisions(PropPhys(hold.ent));   // no change of group: vphysics would not ask again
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
            c.savedGroup = o.savedGroup;
            c.childCount = o.childCount;
            std::copy(o.children, o.children + o.childCount, c.children);
            o = Carry{};
        };
        from(g_H[0]);
        from(g_H[1]);
        from(g_G);
        for (Carry& o : g_Loose)
            from(o);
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
        CrateWatch& cw = g_CWs[hold.left ? 0 : 1];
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
        Reach reach;
        bool blocked = false, arrived = false;
        PropGrip::M34 at;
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
        double t0 = 0.0;
    } g_Shared[3];   // by hand, [0] left; [2] g_G's

    Carry& Slot(int which) { return which == 2 ? g_G : g_H[which ? 1 : 0]; }   // as CarryDrawPoseOf
    void PublishShared(int which)
    {
        const Carry& hold = Slot(which);
        Shared& sh = g_Shared[which];
        std::lock_guard<std::mutex> lock(sh.lock);
        sh.active = hold.active;
        sh.t0 = hold.t0;
        sh.index = hold.index;
        sh.left = hold.left;
        sh.localPos = hold.localPos;
        sh.localRot = hold.localRot;
        sh.fit = hold.fit;
        sh.reach = hold.reach;
        sh.arrived = hold.arrived;
        sh.blocked = hold.arrived && (hold.way.Blocked() || hold.tickT - hold.nearT > 0.15);
        sh.at = hold.at;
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
    bool HeldBlocked(int h, M34& at)
    {
        Shared& sh = g_Shared[h ? 1 : 0];
        std::lock_guard<std::mutex> lock(sh.lock);
        at = sh.at;
        return sh.active && sh.blocked;
    }
    Carried HeldIn(int h) { return NowOf(g_Shared[h ? 1 : 0]); }
    // The one taken first and the other one.
    static int FirstHand()
    {
        double t[2] = {};
        for (int h = 0; h < 2; ++h)
        {
            std::lock_guard<std::mutex> lock(g_Shared[h].lock);
            t[h] = g_Shared[h].active ? g_Shared[h].t0 : 0.0;
        }
        return t[0] <= 0.0 && t[1] <= 0.0 ? -1 : t[1] <= 0.0 || (t[0] > 0.0 && t[0] <= t[1]) ? 0 : 1;
    }
    Carried CarriedNow()
    {
        const int h = FirstHand();
        return h < 0 ? Carried{} : HeldIn(h);
    }
    Carried SecondNow()
    {
        const int h = FirstHand();
        return h < 0 ? Carried{} : HeldIn(1 - h);
    }
}

bool VR::CarryHandPose(bool left, Vector& origin, QAngle& angles, bool wanted) const
{
    // Where that glove is drawn (the bare controller point sat a hand's width
    // beside the drawn left glove, headless 2026-12-07).
    if (!HandWorldPoseForDraw(!left, origin, angles, wanted))
        return false;
    return origin.LengthSqr() > 1.f;
}

void VR::PhysicalCarryServerTick(void* player)
{
    if (!m_Game)
        return;
    const void* pmap = player ? DataMapOf(player) : nullptr;
    if (pmap)
        ResolvePlayer(pmap);

    if (pmap)
    {
        WatchPlayer(m_Game, player);
        SmashTick(this, m_Game, player, 0);
        SmashTick(this, m_Game, player, 1);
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

    for (Carry& c : g_Loose)
        RestoreWhenClear(m_Game, player, pmap, c);
    if (void* const asked = PickupSignal::TakeDropAsked())
        for (int which = 0; which < 3; ++which)
            if (Slot(which).active && PickupSignal::DropAsked(Slot(which).ent, asked))
                CarryLetGo(player, which, nullptr, "the game asked for it");
    if (player && g_NewLevel.exchange(false))
    {
        int cleared = 0;
        for (int e = 1; e <= static_cast<int>(Offsets::kEHandleEntryMask); ++e)
        {
            void* ent = m_Game->ServerEntityByIndex(e);
            if (const void* map = ent && !g_PropF.ok ? DataMapOf(ent) : nullptr)
                ResolveProp(map);
            void* phys = ent && !CarryOwnsServerEntity(ent) ? PropPhys(ent) : nullptr;
            bool was = false;
            if (phys && VrPhys::SetPlayerHeld(phys, false, &was) && was)
                ++cleared;
        }
        if (cleared)
            Game::logMsg("Physical carry: %d prop(s) were saved in the player's hands, free now", cleared);
    }
    for (int which = 0; which < 3; ++which)
        CarryTick(player, which);
}

void VR::CarryNewLevel() { g_NewLevel = true; }

float VR::HeldPropMass(void* phys) const
{
    for (const Carry& c : g_H)
        if (c.active && m_Game && m_Game->ServerEntityByIndex(c.index) == c.ent && PropPhys(c.ent) == phys)
            return c.mass;
    return 0.f;
}

// The time the held props are drawn for: one for the whole frame, else a moving one is not at the same place in both eyes.
static std::atomic<double> g_DrawT{ 0.0 };
static double DrawNow()
{
    const double now = NowSec(), frame = g_DrawT.load(std::memory_order_relaxed);
    return now - frame < 0.05 ? frame : now;
}

bool VR::CarryDrawPoseOf(int which, int& index, Vector& origin, QAngle& angles) const
{
    const double now = DrawNow();
    Shared& sh = g_Shared[which];
    bool left = false;
    Vector localPos{};
    Mat3 localRot{};
    PropGrip::Eased fit;
    Reach reach;
    {
        std::lock_guard<std::mutex> lock(sh.lock);
        if (!sh.active)
            return false;
        index = sh.index;
    }
    if (which < 2 && HeavyPropPose(index, origin, angles, true))   // in both hands: it knows what is in the way
        return true;
    {
        std::lock_guard<std::mutex> lock(sh.lock);
        // Held up: the glove is drawn on it (StepPropWeight). One that never got to the hand, or a gun: where the server has it.
        if (!sh.active || sh.index != index || (sh.err > kDrawMaxErr && !sh.reach.ServerOnItsWay(now) && (which == 2 || !sh.arrived)))
            return false;
        reach = sh.reach;
        left = sh.left;
        localPos = sh.localPos;
        localRot = sh.localRot;
        fit = sh.fit;
    }
    HeldPose(fit, now, localPos, localRot);
    Vector hand{};
    QAngle handAng{};
    if (!CarryHandPose(left, hand, handAng))
        return false;
    const Mat3 handRot = FromAngles(handAng);
    HeavyProps::Unpose(reach.At(GripPose(hand + Apply(handRot, localPos), Mul(handRot, localRot)), now), origin, angles);
    return true;
}

bool VR::HeldIsKit(int which, int entityIndex) const
{
    Shared& sh = g_Shared[which ? 1 : 0];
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
    const int index = HeavyProps::CarriedNow().index;
    return index > 0 && m_Game ? m_Game->GetClientEntity(index) : nullptr;
}

bool VR::CarryPropInHand(bool physicalLeft) const
{
    return HeavyPropInHand(physicalLeft) || HeavyProps::HeldIn(physicalLeft ? 0 : 1).index != 0;
}

void VR::CarryCollectGrip(void (*invalidateBones)(void* clientEnt))
{
    g_DrawT.store(NowSec(), std::memory_order_relaxed);   // once per frame, before the props are placed
    for (const bool left : { true, false })
    {
        if (!PropGrip::Collecting(left))
            continue;
        int index = HeavyPropInHand(left) ? HeavyPropGripped() : 0, count = 0, parts[Carry::kMaxChildren];
        if (!index)
        {
            bool gunLeft = false;
            Shared& sh = HeldGun(gunLeft) && gunLeft == left ? g_Shared[2] : g_Shared[left ? 0 : 1];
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
    const Carry& c = g_H[left ? 1 : 0];   // the other hand's
    if (!c.active || g_H[left ? 0 : 1].active || !m_Game || m_Game->ServerEntityByIndex(c.index) != c.ent)
        return false;
    Vector hand{};
    QAngle ha{};
    if (!CarryHandPose(left, hand, ha))
        return false;
    Vector o{}, mins{}, maxs{};
    QAngle a{};
    if (!ReadAt(c.ent, g_PropF.absOrigin, o) || !ReadAt(c.ent, g_PropF.absAngles, a)
        || !ReadAt(c.ent, g_PropF.mins, mins) || !ReadAt(c.ent, g_PropF.maxs, maxs))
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
            gap, c.index, kHandOverReach);
    }
    return gap <= kHandOverReach;
}

// What the other hand holds is in this one from here on. as: how this one has hold of it already (both hands were on it);
// nullptr = where it is now, brought to the palm.
void VR::PhysicalCarryHandOver(bool left, const FingerFit::M34* as, const PropGrip::Eased* fit)
{
    const int to = left ? 0 : 1, from = 1 - to;
    if (!g_H[from].active || g_H[to].active)
        return;
    Vector o{}, hand{};
    QAngle a{}, ha{};
    Carry& c = g_H[to];
    c = g_H[from];
    g_H[from] = Carry{};
    c.left = left;
    c.target = Vector(0.f, 0.f, 0.f);
    c.reach = Reach{};
    c.way = InTheWay{};
    float pulled = 0.f;
    if (as && fit)
    {
        c.localPos = Vector(as->m[0][3], as->m[1][3], as->m[2][3]);
        for (int k = 0; k < 3; ++k)
            c.localRot.c[k] = Vector(as->m[0][k], as->m[1][k], as->m[2][k]);
        c.fit = *fit;
    }
    else if (CarryHandPose(left, hand, ha) && ReadAt(c.ent, g_PropF.absOrigin, o) && ReadAt(c.ent, g_PropF.absAngles, a))
    {
        Mat3 body;
        if (c.kit)
            KitPose(PropPhys(c.ent), o, a, body);
        else if (c.limp)
            LimpPose(c, PropPhys(c.ent), o, a, body);
        const Mat3 handRot = FromAngles(ha), rot = FromAngles(a);
        const Vector mid(c.boxCentre.x, c.boxCentre.y, c.boxCentre.z), size(c.boxSize.x, c.boxSize.y, c.boxSize.z), half = size * 0.5f;
        const Vector mins = mid - half, maxs = mid + half;
        c.fit = PropGrip::Eased{};
        PropGrip::Ask(left, GripPose(ApplyT(handRot, o - hand), MulT(handRot, rot)), { mins.x, mins.y, mins.z }, { maxs.x, maxs.y, maxs.z });
        pulled = PullIn(o, o + Apply(rot, mid), size, rot, hand);
        c.localPos = ApplyT(handRot, o - hand);
        c.localRot = MulT(handRot, rot);
    }
    std::swap(g_STs[0], g_STs[1]);
    if (c.flare)
        CarryThrowBegin(left);
    PublishShared(from);
    PublishShared(to);
    HeldSlotMoved(to);
    Game::logMsg("Physical carry: entity %d handed from the %s hand to the %s hand, pulled in %.1f", c.index, left ? "right" : "left",
        left ? "left" : "right", pulled);
}

bool VR::CarryOwnsServerEntity(void* ent) const
{
    if (!ent)
        return false;
    void* e = ent;
    for (int depth = 0; e && depth < 5; ++depth)
    {
        if ((g_H[0].active && e == g_H[0].ent) || (g_H[1].active && e == g_H[1].ent) || (g_G.active && e == g_G.ent))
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
    // Dropped magazines, shells and rockets: their collision models are up to 12 units of air round them, the gun jumped off a
    // shell let go at it (user 2026-12-28). Hands and guns pass them.
    for (const PulledMagItem& m : m_PulledMags)
        if (const int i = m.index.load(std::memory_order_relaxed))
            if (C_BaseEntity* e = m_Game->GetClientEntity(i); e && static_cast<IHandleEntity*>(e) == ent)
                return true;
    int idx[3 * Carry::kMaxChildren + 7];
    int n = 0;
    if (const int heavy = HeavyPropGripped(); heavy && !m_HandTraceHeavyProp)
        idx[n++] = heavy;
    for (Shared& each : g_Shared)
    {
        Shared* const sh = &each;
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
    Shared& sh = g_Shared[which];
    std::lock_guard<std::mutex> lock(sh.lock);
    if (sh.letGoIndex <= 0 || !bmvr::g_LetGoPassesHands)
        return 0;
    ageSec = NowSec() - sh.letGoT;
    return sh.letGoIndex;
}

void VR::ClearLetGoProp(int index)
{
    for (Shared& s : g_Shared)
    {
        std::lock_guard<std::mutex> lock(s.lock);
        if (s.letGoIndex == index)
            s.letGoIndex = 0;
    }
}

bool ServerDataMap::SetServerCollisionGroup(void* ent, int group) { return SetCollisionGroup(ent, group); }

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

// tell: the prop hears that the player has it, as from the game's pickup. Not an item on its way to its place on the body: to
// the map it is picked up when it goes in there.
bool VR::CarryTake(bool left, int index, bool tell, bool gun)
{
    const int which = gun ? 2 : left ? 0 : 1;
    Carry& T = Slot(which);
    void* prop = index > 0 && m_Game ? m_Game->ServerEntityByIndex(index) : nullptr;
    const void* omap = prop ? DataMapOf(prop) : nullptr;
    if (!omap || T.active || CarryOwnsServerEntity(prop))
        return false;
    ResolveProp(omap);
    const char* cls = DataMapClass(omap);
    void* phys = PropPhys(prop);
    Vector o{}, mins{}, maxs{}, v{}, hand{};
    QAngle a{}, ha{};
    if (!g_PropF.ok || !phys || !(VrPhys::IsMoveable(phys) || (tell && MovesForHand(prop, phys))) || !VrPhys::GetVelocity(phys, v)
        || !ReadAt(prop, g_PropF.absOrigin, o) || !ReadAt(prop, g_PropF.absAngles, a) || !ReadAt(prop, g_PropF.mins, mins)
        || !ReadAt(prop, g_PropF.maxs, maxs) || !CarryHandPose(left, hand, ha))
        return false;
    // Pinned, as a plug in its socket: the game's own pickup call frees it, so that one goes first.
    void* player = m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr;
    bool told = false;
    if (!VrPhys::IsMoveable(phys))
    {
        told = PickupSignal::Taken(prop, player);
        phys = PropPhys(prop);
        const bool freed = phys && VrPhys::IsMoveable(phys);
        Game::logMsg("Physical carry: entity %d was pinned, %s by the game's pickup call", index, freed ? "freed" : "NOT freed");
        if (!freed)
            return false;
    }
    Mat3 body;
    const bool kit = IsKitClass(cls) && KitPose(phys, o, a, body);
    if (kit)
        mins = kKitMins, maxs = kKitMaxs;
    const Mat3 handRot = FromAngles(ha), rot = FromAngles(a);
    const Vector mid = (mins + maxs) * 0.5f, size = maxs - mins;
    const bool both = !gun && HeavyPropGripped() == index;   // in both hands: it stays where it is, they have it already
    T = Carry{};
    T.kit = kit;
    if (!kit && DataMapChainHas(omap, "CRagdollProp"))
        Game::logMsg("Physical carry: entity %d is limp, held by its physics body: %s", index, LimpBegin(T, phys, o, rot) ? "ok" : "NO (pose not readable)");
    T.t0 = NowSec();
    T.flare = IsFlareClass(cls);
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
    if (!both)
        PropGrip::Ask(left, byGrip ? GripPose(gunPos, gunRot) : GripPose(ApplyT(handRot, o - hand), MulT(handRot, rot)), { mins.x, mins.y, mins.z },
            { maxs.x, maxs.y, maxs.z });
    const PropGrip::M34 lay = GripPose(o, rot);
    const float pulled = both ? 0.f : byGrip ? (hand + Apply(handRot, gunPos) - o).Length() : PullIn(o, o + Apply(rot, mid), size, rot, hand);
    T.reach.Begin(lay, pulled, T.t0);
    T.localPos = byGrip ? gunPos : ApplyT(handRot, o - hand);
    T.localRot = byGrip ? gunRot : MulT(handRot, rot);
    T.crate = cls && (std::strcmp(cls, "CItem_Crate") == 0 || std::strcmp(cls, "CItem_ItemCrate") == 0);
    T.mass = VrPhys::GetMass(phys);
    T.boxCentre = { mid.x, mid.y, mid.z };
    T.boxSize = { size.x, size.y, size.z };
    C_BaseEntity* client = m_Game->GetClientEntity(index);
    T.weight = PropWeight::Of(client ? m_Game->GetEntityModelName(client) : nullptr, T.mass, T.boxSize);
    Adopt(T);
    if (!gun)
        HeldClutter::Begin(prop);
    const int group = BeginHold(m_Game, T);
    if (!gun)
        SmashBegin(m_Game, T, true);
    if (T.flare)
        CarryThrowBegin(left);
    ClearLetGoProp(index);
    PublishShared(which);
    g_W.jumpLines = 0;
    if (!gun)
        VrPhys::SetPlayerHeld(phys, true);
    T.told = told || (tell && PickupSignal::Taken(prop, player));
    char name[64];
    ReadName(prop, g_PropF.name, name, sizeof name);
    Game::logMsg("Physical carry: grab %s hand, entity %d '%s' name '%s'%s%s (%.1f kg, %.2f kg in the hand), pulled in %.1f u, size (%.0f %.0f %.0f), group %d%s",
        left ? "left" : "right", index, cls ? cls : "?", name, both ? ", both hands" : "", gun ? ", to unload" : "", T.mass, T.weight.kg, pulled,
        size.x, size.y, size.z, group, T.told ? ", told" : tell ? ", HAS NO PICKUP CALLS" : "");
    return true;
}

// The game's pickup begins (vr_carry_weapon.cpp): the prop goes into the hand that asked for it instead. True: seen to, the
// game's is not to go on.
bool VR::CarryFromGame(void* prop)
{
    if (!m_IsVREnabled || !m_Game || !prop)
        return false;
    int index = 0;
    for (int e = 1; e <= static_cast<int>(Offsets::kEHandleEntryMask) && !index; ++e)   // Blue Shift: 3294 (2048 left it to the game, floating)
        if (m_Game->ServerEntityByIndex(e) == prop)
            index = e;
    if (!index)
        return false;
    int h = m_GrabLatched ? (m_GrabHandLeft ? 0 : 1) : m_FreeUseHeld.load(std::memory_order_acquire)
        ? (m_FreeUseLeft.load(std::memory_order_relaxed) ? 0 : 1) : m_LastGrabHandLeft ? 0 : 1;
    if (!PropMayBeUsed(h, index))
    {
        static int s_logs;
        if (s_logs++ < 60)
            Game::logMsg("Physical carry: entity %d not taken, it was not lit (%s hand)", index, h == 0 ? "left" : "right");
        return true;
    }
    if (!HeavyPropMayBeCarried(index, h))
        return true;
    if (g_H[h].active || CarryOwnsServerEntity(prop))
        return true;
    if (!CarryTake(h == 0, index, true))
        return false;
    HeldFromGame(h, index);
    return true;
}

// No motion controller: it is moved to the hand by its speed, as a thrown one gets its own, so walls and other props still
// stop it.
void VR::CarryTick(void* player, int which)
{
    Carry& T = Slot(which);
    if (!m_Game || !T.active)
        return;
    const double now = NowSec();
    const float dt = static_cast<float>(now - T.tickT);   // since the last target
    if (T.tickT > 0.0 && dt < 0.004f)
        return;
    T.tickT = now;
    void* phys = m_Game->ServerEntityByIndex(T.index) == T.ent ? PropPhys(T.ent) : nullptr;
    Vector o{}, hand{};
    QAngle a{}, ha{};
    if (!phys || !player || !VrPhys::IsMoveable(phys) || !ReadAt(T.ent, g_PropF.absOrigin, o) || !ReadAt(T.ent, g_PropF.absAngles, a))
    {
        CarryLetGo(player, which, nullptr, "gone");
        return;
    }
    Mat3 body = FromAngles(a);   // the physics body's axes
    if ((T.kit && !KitPose(phys, o, a, body)) || (T.limp && !LimpPose(T, phys, o, a, body)))
        return;
    if (!CarryHandPose(T.left, hand, ha, true))
        return;
    if (PropGrip::M34 hold; PropGrip::Answer(T.left, hold))
        T.fit.Add(hold, now);
    Vector pos = T.localPos;
    Mat3 rot = T.localRot;
    HeldPose(T.fit, now, pos, rot);
    const Mat3 handRot = FromAngles(ha), cur = FromAngles(a);
    pos = hand + Apply(handRot, pos);
    rot = Mul(handRot, rot);
    const float mostBehind = T.arrived && which < 2 ? 30.f : 45.f;   // the glove is drawn on it: sooner too far
    if (Vector p{}; which < 2 && HeavyPropPose(T.index, p, ha, false))   // in both hands
    {
        pos = p;
        rot = FromAngles(ha);
    }
    const bool wasBlocked = T.way.Blocked();
    T.way.Moved(o, dt);
    if (T.way.Blocked() != wasBlocked)
    {
        static int s_logs;
        if (s_logs++ < 60)
            Game::logMsg("Physical carry: entity %d %s, %.1f u behind the hand", T.index, wasBlocked ? "free again" : "against something", T.err);
    }
    // The hand's own speed, and what is left of the way within a few ticks.
    constexpr float kTau = 0.035f, kMost = 700.f, kMostCatchUp = 300.f, kMostTurn = 1200.f;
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
    T.way.Limit(v);
    const PropWeight::V3 turn = PropWeight::TurnBetween(GripPose(o, cur), GripPose(o, rot));
    Vector w = ApplyT(body, Vector(turn.x, turn.y, turn.z)) * RAD2DEG(1.f / kTau);
    const float mostTurn = T.way.Blocked() ? 120.f : kMostTurn;   // nor turned into it with force
    if (const float s = w.Length(); s > mostTurn)
        w = w * (mostTurn / s);
    T.err = T.target.LengthSqr() > 0.f ? (o - T.target).Length() : (o - pos).Length();
    T.target = pos;
    T.at = GripPose(o, cur);   // its own axes, as `hold`; a kit's body lies a quarter turn off them
    T.arrived = T.arrived || T.err < 6.f;
    if (T.err < kDrawMaxErr || T.nearT <= 0.0)
        T.nearT = now;
    if (T.err < mostBehind)
        T.winT = now;
    if (!std::isfinite(v.x + v.y + v.z + w.x + w.y + w.z) || (T.winT > 0.0 && now - T.winT > kBlockedSec))
    {
        CarryLetGo(player, which, nullptr, "caught behind something");
        return;
    }
    if (T.winT <= 0.0)
        T.winT = now;
    if (!VrPhys::SetVelocity(phys, v, &w))
    {
        CarryLetGo(player, which, nullptr, "cannot be moved");
        return;
    }
    T.total.Add(T.err, T.err > kDrawMaxErr, 0.f);
    PublishShared(which);
}

// speed: what it leaves with (the hand's), nullptr = just dropped.
void VR::CarryLetGo(void* player, int which, const Vector* speed, const char* why)
{
    Carry& T = Slot(which);
    Shared& sh = g_Shared[which];
    if (!T.active)
        return;
    const bool gone = !m_Game || m_Game->ServerEntityByIndex(T.index) != T.ent;
    const char* how = "dropped";
    HeldClutter::End(T.ent);
    if (!gone && which < 2)
        VrPhys::RecheckCollisions(PropPhys(T.ent));   // its group changes back later, or not at all
    if (player)
        if (const void* pmap = DataMapOf(player))
            ResolvePlayer(pmap);
    if (!gone)
    {
        T.active = false;
        if (which < 2)
            VrPhys::SetPlayerHeld(PropPhys(T.ent), false);
        // Before it gets its speed, as the game's drop does. Always "dropped": the game never knew a throw by hand either.
        if (T.told)
            PickupSignal::LetGo(T.ent, player, false);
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
    if (T.flare)
        CarryThrowEnd();
    LogCarryStats("held", T.index, T.total);
    Game::logMsg("Physical carry: released entity %d by the %s hand (%s), hand speed %.0f u/s: %s", T.index, T.left ? "left" : "right", why,
        speed ? speed->Length() : 0.f, gone ? "gone" : how);
    if (gone)
        RestoreChildren(m_Game, T);
    else
        Loosen(m_Game, T, T.ent, T.index, NowSec());
    PublishShared(which);
    g_W.untilT = NowSec() + 3.0;
    std::lock_guard<std::mutex> lock(sh.lock);
    sh.letGoIndex = gone || !bmvr::g_LetGoPassesHands ? 0 : T.index;
    sh.letGoT = NowSec();
}

int VR::HeldGun(bool& left) const
{
    std::lock_guard<std::mutex> lock(g_Shared[2].lock);
    left = g_Shared[2].left;
    return g_Shared[2].active ? g_Shared[2].index : 0;
}

const void* VR::SecondPropClientEntity() const
{
    const int index = HeavyProps::SecondNow().index;
    return index > 0 && m_Game ? m_Game->GetClientEntity(index) : nullptr;
}
