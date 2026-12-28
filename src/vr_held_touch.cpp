// A carried prop against the player's other hand and what that holds, a weapon or a grenade (user 2026-12-25: "held prop
// physics collisions with your weapons and hands"; row "Held props are solid").
//  - The other hand and its weapon stop at it with the traces that stop them at props lying around (vr_gun_collision.cpp).
//    The hand that holds it passes it: VR::m_HandTraceHeldProp, set per hand.
//  - It gives way in the hand that holds it. That arm is a spring already (PropWeight::Swing); what presses on it is one
//    too, so the two share the way, and the glove goes along with the prop. A new contact is a blow besides.
//  - Moved into a hand or a weapon that keeps still, it takes the place they had last frame along (it would be in them
//    before their next trace, and that starts out clear); from there they are traced back to their controller, up to it.
// The prop's place is the drawn one, the client's (VR::CarryDrawPoseOf). A blow with the crowbar is the game's hit
// as well (VR::UpdateCrowbarMelee).
// A prop in each hand (user 2026-12-25): the two stop at each other by their own meshes (vr_prop_touch.h).
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vr_heavy_props.h"
#include "vr_prop_grip_game.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
    using namespace FingerFit;
    using namespace HeavyProps;

    constexpr unsigned int kSolidMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    constexpr float kMaxMove = 24.f;        // moved further in one frame: a teleport
    constexpr float kMaxCarried = 8.f;      // what rests on it goes along this far in one frame, not with a hitch's snap
    constexpr float kStillMove = 0.02f;
    constexpr float kArmKg = 8.f, kBounce = 0.2f;   // the arm behind a blow (vr_prop_push.cpp kHandMassKg)
    constexpr float kMinBlow = 12.f;        // u/s into it below this: it only leans on it
    constexpr float kMinInsideWay = 60.f;   // in it: pushed the way that goes from this speed on, else away from it
    constexpr float kMaxSpeed = 600.f;      // u/s: tracking glitches
    constexpr float kInsideDepth = 1.5f;    // in it with no surface to go by: pushed off as if this deep
    constexpr DWORD kNewContactMs = 200;

    // Game thread, but for the touch and its age (m_ControllerMutex).
    struct Held
    {
        const C_BaseEntity* client = nullptr;
        bool left = false;
        bool moved = false;     // `was` is last frame's place of the same prop
        M34 was, now;
        float kg = 1.f, radius = 0.f;
        V3 centre;              // of its box, in its own frame
        PropWeight::Touch touch;
        int touchAge = 0;       // frames since it was seen
        DWORD touchMs = 0;
        V3 out;                 // the side touched last, in its own frame
        DWORD outMs = 0;
    } g_Held;

    V3 Of(const Vector& v) { return { v.x, v.y, v.z }; }
    Vector Of(const V3& v) { return Vector(v.x, v.y, v.z); }

    class HeldOnlyFilter : public CTraceFilter
    {
    public:
        HeldOnlyFilter() : CTraceFilter(nullptr, 0) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override { return ent && static_cast<const void*>(ent) == static_cast<const void*>(g_Held.client); }
        TraceType GetTraceType() const override { return TraceType::TRACE_ENTITIES_ONLY; }
    };

    // The prop in each hand. Game thread, under VR::m_ControllerMutex.
    struct Both
    {
        int index[2] = {};
        std::shared_ptr<const PropTouch::Solid> solid[2];
        bool box[2] = {};       // no mesh: its box
        bool clear = false;     // they are not in each other (taken so, or pushed past what an arm holds: they pass until they are out)
        DWORD metMs = 0;
    } g_Both;
    constexpr float kMostGive = 8.5f;   // PropWeight::Swing lets a prop hang no further off than 9

    // It is on the way of a box from one place to another.
    bool Meets(IEngineTrace* trace, const Vector& from, const Vector& to, float half)
    {
        HeldOnlyFilter only;
        const Vector e(half, half, half);
        Ray_t ray;
        ray.Init(from, to, e * -1.f, e);
        CGameTrace tr{};
        tr.fraction = 1.f;
        trace->TraceRay(ray, kSolidMask, &only, &tr);
        return tr.startsolid || tr.allsolid || tr.fraction < 1.f;
    }
}

bool VR::HeldPropsMeet(InHand prop[2], float dt)
{
    Both& b = g_Both;
    if (!prop[0].index || !prop[1].index || dt <= 0.f)
    {
        if (b.index[0])
            b = Both{};
        return false;
    }
    if (dt > 0.1f)
        return false;   // a hitch: the arms start anew
    for (int h = 0; h < 2; ++h)
    {
        if (b.index[h] != prop[h].index)
        {
            b.index[h] = prop[h].index;
            b.solid[h] = nullptr;
            b.box[h] = b.clear = false;
        }
        if (!b.solid[h] || b.box[h])
        {
            if (auto mesh = PropGrip::SolidOf(h == 0))
            {
                b.solid[h] = mesh;
                b.box[h] = b.clear = false;
            }
            else if (!b.solid[h] && !PropGrip::Waiting(h == 0))
            {
                b.solid[h] = PropTouch::MakeBox(prop[h].centre, prop[h].size);
                b.box[h] = true;
            }
        }
        if (!b.solid[h])
            return false;
        prop[h].body.solid = b.solid[h].get();
    }
    PropTouch::Body &l = prop[0].body, &r = prop[1].body;
    if (!b.clear)
    {
        b.clear = !PropTouch::Inside(l, r);
        return false;
    }
    const V3 speed = ((l.to.Origin() - l.from.Origin()) - (r.to.Origin() - r.from.Origin())) * (1.f / dt);
    const PropTouch::Met met = PropTouch::Meet(l, r);
    if (!met.on)
        return false;
    b.clear = !met.in && Len(l.to.Origin() - prop[0].want) < kMostGive && Len(r.to.Origin() - prop[1].want) < kMostGive;
    const DWORD now = GetTickCount();
    const bool fresh = now - b.metMs > kNewContactMs;
    b.metMs = now;
    if (!fresh)
        return true;
    // Felt in both hands, by how hard.
    const float hit = std::clamp(-Dot(speed, met.into), 0.f, kMaxSpeed), amp = std::clamp(0.12f + hit / 250.f, 0.12f, 0.7f) / 0.7f;
    Buzz(bmvr::haptics::Ev::PropPush, vr::TrackedControllerRole_LeftHand, amp);
    Buzz(bmvr::haptics::Ev::PropPush, vr::TrackedControllerRole_RightHand, amp);
    static int s_logs;
    if (s_logs++ < 60)
        Game::logMsg("Held props: entity %d (%.2f kg%s) and %d (%.2f kg%s) meet at %.0f u/s%s", b.index[0], l.kg, b.box[0] ? ", its box" : "", b.index[1], r.kg,
            b.box[1] ? ", its box" : "", hit, b.clear ? "" : ", pushed through");
    return true;
}

PropWeight::Touch HeavyProps::TakeTouch()
{
    const PropWeight::Touch t = g_Held.touch;
    g_Held.touch.hit = {};
    return t;
}

bool VR::HeldPropSolidFor(bool physLeft) const
{
    return g_Held.client && g_Held.left != physLeft && !HeavyPropInHand(physLeft) && !SecondNow().index;   // a prop in each hand: those stop at each other
}

bool VR::HeldPropTouched() const
{
    return g_Held.client && GetTickCount() - g_Held.touchMs < kNewContactMs;
}

bool VR::NoteHeldProp(const C_BaseEntity* carried)
{
    const Carried c = CarriedNow();
    {   // Pressed on for as long as this frame's traces say, however often the weight is stepped in it.
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        if (++g_Held.touchAge > 1 || !carried)
            g_Held.touch = PropWeight::Touch{};
    }
    // A gun passes: its physics model is one block round all of it, 30 x 18 x 4 units for the MP5, and the other hand's gun
    // stopped at the air in it (user 2026-12-26). A magazine off the floor too (IsCarriedPart).
    const char* cls = carried && m_Game ? m_Game->GetEntityClientClassName(const_cast<C_BaseEntity*>(carried)) : nullptr;
    const bool gun = cls && std::strncmp(cls, "CWeapon", 7) == 0;
    Vector o{};
    QAngle a{};
    if (!carried || gun || !c.index || IsPulledMagazine(c.index) || !bmvr::g_HeldPropSolid || !bmvr::g_WeaponCollision || !m_IsVREnabled || !m_Game || !m_Game->m_EngineTrace
        || !ServerDataMap::ReadAt(carried, Offsets::kCBaseEntity_AbsOrigin, o) || !ServerDataMap::ReadAt(carried, Offsets::kCBaseEntity_AbsAngles, a)
        || !std::isfinite(o.x) || !std::isfinite(a.x))
    {
        g_Held.client = nullptr;
        return false;
    }
    const M34 now = Pose(o, a);
    g_Held.moved = g_Held.client == carried && g_Held.left == c.left && Len(now.Origin() - g_Held.now.Origin()) < kMaxMove;
    g_Held.was = g_Held.moved ? g_Held.now : now;
    g_Held.now = now;
    g_Held.client = carried;
    g_Held.left = c.left;
    g_Held.kg = (std::max)(c.weight.kg, 0.1f);
    g_Held.centre = c.centre;
    g_Held.radius = 0.5f * Len(c.size);
    return true;
}

Vector VR::MoveWithHeldProp(Vector& p, Vector* dir) const
{
    const M34 way = Mul(g_Held.now, PropWeight::Inverse(g_Held.was));
    const V3 from = Of(p), to = way.Point(from);
    if (Len(to - from) > kMaxCarried)
        return Vector{};
    p = Of(to);
    if (dir)
        *dir = Of(Unit(way.Dir(Of(*dir))));
    // Off the side they touch; not touched yet: on the way it goes.
    if (GetTickCount() - g_Held.outMs < kNewContactMs)
        return Of(g_Held.now.Dir(g_Held.out));
    return Of(Unit(to - from));
}

bool VR::HeldPropSwept(const Vector* a, const Vector* b, const float* half, int n) const
{
    if (!g_Held.client || !g_Held.moved || n < 1)
        return false;
    const V3 mid = g_Held.now.Point(g_Held.centre);
    const float turn = Len(PropWeight::TurnBetween(g_Held.was, g_Held.now));
    const float moved = Len(mid - g_Held.was.Point(g_Held.centre)) + turn * g_Held.radius;
    if (moved < kStillMove)
        return false;
    IEngineTrace* const trace = m_Game->m_EngineTrace;
    for (int i = 0; i < n; ++i)
    {
        const V3 p = Of(a[i]), way = Of(b[i]) - p;
        const float t = std::clamp(Dot(mid - p, way) / (std::max)(Dot(way, way), 0.01f), 0.f, 1.f);
        if (Len(p + way * t - mid) > g_Held.radius + moved + 1.8f * half[i])
            continue;
        // Where the prop now is, the box came from where it takes it along to.
        Vector a0 = a[i], b0 = b[i];
        MoveWithHeldProp(a0, nullptr);
        MoveWithHeldProp(b0, nullptr);
        if (Meets(trace, a[i], b[i], half[i]) || Meets(trace, a0, a[i], half[i]) || Meets(trace, b0, b[i], half[i]))
            return true;
    }
    return false;
}

bool VR::HeldPropIn(const Vector* at, const float* half, int n, float deep) const
{
    if (g_Held.client)
        for (int i = 0; i < n; ++i)
            if (Meets(m_Game->m_EngineTrace, at[i], at[i], (std::max)(half[i] - deep, 0.1f)))
                return true;
    return false;
}

void VR::TouchHeldProp(const Vector& contact, Vector into, const Vector& v, float depth, bool inside, vr::ETrackedControllerRole role)
{
    if (!g_Held.client)
        return;
    const V3 at = Of(contact);
    V3 own{};   // the prop's speed there
    if (g_Held.moved && m_PushDt > 0.f)
        own = (at - g_Held.was.Point(PropWeight::Inverse(g_Held.now).Point(at))) * (1.f / m_PushDt);
    const V3 rel = Of(v) - own;
    V3 n = Unit(Of(into));
    if (inside || Len(n) < 0.5f)
    {
        n = Len(rel) > kMinInsideWay ? Unit(rel) : Unit(g_Held.now.Point(g_Held.centre) - at);
        depth = kInsideDepth;
    }
    if (Len(n) < 0.5f || !std::isfinite(depth))
        return;
    const DWORD now = GetTickCount();
    if (!inside)
    {
        g_Held.out = PropWeight::Inverse(g_Held.now).Dir(n * -1.f);
        g_Held.outMs = now;
    }
    const bool fresh = now - g_Held.touchMs > kNewContactMs;
    g_Held.touchMs = now;
    const float speed = std::clamp(Dot(rel, n), 0.f, kMaxSpeed);
    const bool blow = fresh && speed > kMinBlow;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        Vector hand{};
        QAngle turn{};
        M34 room;
        if (!HeavyHandRoom(g_Held.left ? 0 : 1, room) || !CarryHandPose(g_Held.left, hand, turn))
            return;
        // The way it presses, from the world to the room (HeavyToRoom keeps a place in it: two of them).
        M34 tip;
        tip.Move(at);
        const V3 from = HeavyToRoom(tip, room).Origin();
        tip.Move(n);
        const V3 dir = Unit(HeavyToRoom(tip, room).Origin() - from);
        PropWeight::Touch& t = g_Held.touch;
        t.on = true;
        g_Held.touchAge = 0;
        t.at = PropWeight::Inverse(Pose(hand, turn)).Point(at);
        t.where = from;
        t.into = dir;
        t.depth = (std::max)(depth, 0.f);
        if (blow)
            t.hit = dir * ((1.f + kBounce) * speed * g_Held.kg * kArmKg / (g_Held.kg + kArmKg));
    }
    if (!fresh)
        return;
    // Felt in both hands, by how hard.
    const float amp = std::clamp(0.12f + speed / 250.f, 0.12f, 0.7f) / 0.7f;
    Buzz(bmvr::haptics::Ev::PropPush, role, amp);
    Buzz(bmvr::haptics::Ev::PropPush, g_Held.left ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand, amp);
    static int s_logs;
    if (s_logs++ < 60)
        Game::logMsg("Held prop: the %s hand%s touches it at %.0f u/s, %.1f u past its side%s (%.2f kg)", g_Held.left ? "right" : "left",
            GunInHand() && GunHandIsLeft() != g_Held.left ? "'s weapon" : "", speed, depth, inside ? " (in it)" : "", g_Held.kg);
}
