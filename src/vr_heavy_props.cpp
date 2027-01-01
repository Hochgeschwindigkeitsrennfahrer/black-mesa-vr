// Props with weight. What is in one hand hangs on it (PropWeight::Swing: it sags, comes along late, tips toward its heavy
// end), and a prop too heavy or too big for one hand wants both, as in Half-Life: Alyx (row "Heavy props need both hands"):
//  - a Use press with the hand at such a prop grips it: the glove stays on it and pulls, enough to drag and tip it, never to
//    lift it (PropWeight::Pull); a press from further away does nothing but a hint;
//  - the other hand's press on the same prop lifts it: the game's own pickup, started here, so its limits, throws, glass and
//    crates stay the game's and vr_carry.cpp's. Where it is comes from both hands (PropWeight::Pair) and its weight;
//  - one hand let go: it falls, the other hand still has hold of it. Let go while swinging it: thrown;
//  - a prop the game picks up in one hand some other way is put down again.
// Any other carried prop with room for it takes the second hand too (row "Second hand holds props too"): it moves with
// both, and stays in whichever hand is left on it. The game's Use stays with the hand that carries.
// A hand with a weapon holds nothing else (its trigger fires): both hands empty for all of this but the plain carry.
// No game address of its own: the Use input, PlayerUse and the physics calls are the checked ones other features have.
#include "bmvr_prof.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "hooks.h"
#include "offsets.h"

#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vr_heavy_props.h"
#include "vr_game_lift.h"
#include "vr_carry_weapon.h"
#include "vr_phys.h"
#include "vr_prop_grip_game.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <vector>

namespace
{
    using namespace HeavyProps;
    using namespace FingerFit;
    using namespace ServerDataMap;

    constexpr double kThrowWaitSec = 0.12;   // swung and one hand opens: the other one's let-go this soon after is the same throw
    constexpr float kSlip = 18.f;            // hand moved this far against the prop since it gripped: it slips off
    constexpr float kApart = 11.f;           // lifted: hands this much further apart than at the start
    constexpr float kWrungDeg = 110.f;       // lifted, held up by a wall or railing and turned this far against the hands: no arms do that
    constexpr double kWrungSec = 0.25;       // ... for this long
    constexpr float kThrowSpeed = 60.f;      // hand faster than this at the let-go: a throw (vr_carry.cpp kThrowMinSpeed)
    constexpr float kLiftShare = 0.6f;       // of its weight, one hand's pull
    constexpr float kPullFrom = 2.f, kPullTo = 0.7f;   // units: one hand on it, this far from its grip it pulls, until this near
    constexpr float kRisePlay = 4.f;         // units: one hand on it, this far up or down along the way does not lift or press it
    constexpr float kDragHeight = 6.f;       // units above its lowest point: one hand's pull along the floor
    constexpr float kStands = 0.97f;         // cosine: tipped less than this it still stands
    constexpr float kToppled = 0.6f;         // cosine: tipped this far it falls by itself, and slides from then on
    constexpr float kWristPlay = 0.2f;       // radians: one hand on it, turned less does not turn it
    constexpr double kFitWaitSec = 0.8, kTakeWaitSec = 0.6, kDropWaitSec = 0.6;
    constexpr float kFadeSec = 0.045f;       // a hand that let go: back to its controller

    constexpr unsigned char kMoveTypeVPhysics = 6;

    enum Phase { kNone, kHeld, kAsked, kCarried, kDropping, kShared };   // kShared: carried by H.first, the other hand is on it too
    struct Grip
    {
        bool on = false;
        bool mute = false;       // its press is spent until it is let go
        M34 grab, palm;          // prop -> hand: as gripped; with the palm brought to its box
        M34 from;                // as grab, but by the controller itself: the pull goes by how far that went since
        M34 room;                // ... and that controller then, tracking space
        PropGrip::Eased fit;     // ... the fingers' fit
        unsigned asked = 0;      // ... and which request it is
        double t0 = 0.0;         // gripped
        bool pulling = false;    // kPullFrom
        bool topples = false;    // ... from high up: it tips over instead of sliding, until it lies
        V3 up, foot;             // ... the world's up then and the edge it goes over, in the prop's frame
        V3 footAt;               // ... which stays here (world)
        void Regrip(const M34& at, const M34& to) { room = at; from = to; }
        M34 Now(double now) const { return fit.At(grab, now); }
    };
    // Against a railing: the prop is drawn there, and the hand stays on it instead of going on without it.
    struct HeldUp
    {
        M34 at;                  // where the server has it, its steps smoothed (world)
        float share = 0.f;       // 0..1 of the way there
        bool Step(bool blocked, const M34& server, float dt)   // true: some of it
        {
            if (blocked)
                at = share > 0.f ? PropGrip::Between(at, server, 1.f - std::exp(-dt / 0.04f)) : server;
            share += ((blocked ? 1.f : 0.f) - share) * (1.f - std::exp(-dt / 0.05f));
            if (!blocked && share < 0.01f)
                share = 0.f;
            return share > 0.f;
        }
    };
    // All of it under VR::m_ControllerMutex.
    struct Heavy
    {
        Phase phase = kNone;
        int index = 0;
        void* server = nullptr;
        PropWeight::What what;
        V3 centre, size;
        Grip hand[2];            // [0] left
        int first = 0;           // the hand that had it first
        double since = 0.0;      // the phase
        bool sent = false;       // kAsked: the Use went to the server
        M34 drawn;               // world, as drawn (HeavyPropFrameStart)
        bool drawnOk = false;
        // Lifted by both, in tracking space without the turn (as the controllers' positions):
        bool lifted = false;
        PropWeight::Pair pair;
        PropWeight::Swing swing;
        M34 prop;                // where the hands want it
        M34 shown;               // where it is drawn, the gloves on it: there, or held up by what is in the way
        HeldUp up;
        double wrung = 0.0;      // shown turned more than kWrungDeg against the hands since then, 0 = it is not
        bool Wrung(double now) const { return lifted && wrung > 0.0 && now - wrung > kWrungSec; }
        double pulled = 0.0;     // the last pull
        double opened = 0.0;     // kShared: the carrying hand let go in a swing
    } H;
    struct Hang                  // a hand against its controller
    {
        bool on = false;
        V3 move, turn;           // as drawn
        V3 wantMove, wantTurn;   // as the prop is to follow it: without what holds the prop up
        HeldUp up;
        PropWeight::Swing swing;
        int index = 0;
        bool asGripped = false;  // the prop stays turned to the controller as in `grab` (it was the second hand on it)
        M34 grab;
        // Where it hangs from, the prop held at `hold` in the glove.
        M34 Want(const M34& room, const M34& hold) const
        {
            if (!asGripped)
                return room;
            M34 w = Mul(room, Mul(grab, PropWeight::Inverse(hold)));
            w.Move(room.Origin() - w.Origin());
            return w;
        }
    } g_Hang[2];
    struct Most                  // log: how far the thing in the hands was behind them
    {
        int index = 0;
        float kg = 0.f, move = 0.f, turn = 0.f;
        bool two = false;
        void Note(int i, float k, bool both, const M34& want, const M34& at)
        {
            if (index != i)
                Done(i);
            kg = k;
            two = both;
            move = (std::max)(move, Len(at.Origin() - want.Origin()));
            turn = (std::max)(turn, Len(PropWeight::TurnBetween(want, at)));
        }
        void Done(int next)
        {
            static int s_logs;
            if (index && s_logs++ < 100)
                Game::logMsg("Prop weight: entity %d (%.2f kg, %s) was up to %.1f u and %.0f degrees off the hand%s", index, kg,
                    two ? "both hands" : "one hand", move, RAD2DEG(turn), two ? "s" : "");
            *this = Most{};
            index = next;
        }
    } g_Most;
    std::atomic<int> g_Gripped{ 0 }, g_Hands{ 0 };
    std::atomic<bool> g_Lying{ false };   // gripped, not carried: the physics has it

    void Publish()
    {
        const int bits = (H.hand[0].on ? 1 : 0) | (H.hand[1].on ? 2 : 0);
        g_Hands.store(bits, std::memory_order_release);
        g_Gripped.store(H.phase != kNone ? H.index : 0, std::memory_order_release);
        g_Lying.store(H.phase == kHeld, std::memory_order_release);
    }
    double Now()
    {
        LARGE_INTEGER f{}, c{};
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&c);
        return f.QuadPart ? static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart) : 0.0;
    }
    V3 Of(const Vector& v) { return { v.x, v.y, v.z }; }
    Vector Of(const V3& v) { return Vector(v.x, v.y, v.z); }
    M34 Yawed(const M34& m, float deg, bool place)   // turned about the world's up; place: its origin too
    {
        const float a = DEG2RAD(deg), c = std::cos(a), s = std::sin(a);
        M34 o = m;
        for (int i = 0; i < (place ? 4 : 3); ++i)
        {
            o.m[0][i] = m.m[0][i] * c - m.m[1][i] * s;
            o.m[1][i] = m.m[0][i] * s + m.m[1][i] * c;
        }
        return o;
    }
    M34 Shifted(const M34& m, const V3& by)   // the same turn, at m's point `by`
    {
        M34 o = m;
        o.Move(m.Dir(by));
        return o;
    }
    vr::ETrackedControllerRole Role(int h) { return h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand; }
    const char* Name(int h) { return h == 0 ? "left" : "right"; }
    constexpr int kLogs = 200;
    int g_Logs = 0;

    // The game calls a lift with both hands needs are there. After a game update they may not be: every prop then goes
    // in one hand as before, or a heavy one could not be carried at all.
    bool CanLiftWithBoth(void* phys)
    {
        return CarryWeapon::On() && BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff) && BMVR_OFFSET_OK(kServerEntity_ObjectCapsVtOff)
            && VrPhys::Slot(phys, Offsets::kIPhysicsObject_IsMoveableVt, Offsets::kCPhysicsObject_IsMoveable_VPhysics)
            && VrPhys::Slot(phys, Offsets::kIPhysicsObject_GetMassVt, Offsets::kCPhysicsObject_GetMass_VPhysics);
    }
}

namespace
{
    const void* const* VtableOf(const void* ent)
    {
        const void* const* vt = nullptr;
        BMVR_TRY { vt = ent ? *static_cast<const void* const* const*>(ent) : nullptr; }
        __except (EXCEPTION_EXECUTE_HANDLER) { vt = nullptr; }
        return vt;
    }

    GameLift::Limit LimitOfClass(const void* const* vt)
    {
        constexpr int kUseSlot = 0x1A8 / 4;
        constexpr size_t kMost = 512;
        GameLift::Limit limit = GameLift::Limit::None;
        BMVR_TRY { limit = GameLift::InCode(static_cast<const unsigned char*>(vt[kUseSlot]), kMost); }
        __except (EXCEPTION_EXECUTE_HANDLER) { limit = GameLift::Limit::None; }
        return limit;
    }
}

// The game's own answer for this thing's class (vr_game_lift.h), read once per class.
bool GameLift::AnyWeight(const void* ent)
{
    static std::mutex s_mutex;
    static std::vector<std::pair<const void*, Limit>> s_known;   // by vtable
    const void* const* vt = VtableOf(ent);
    if (!vt)
        return false;
    std::lock_guard<std::mutex> lock(s_mutex);
    for (const auto& k : s_known)
        if (k.first == vt)
            return k.second == Limit::Any;
    const Limit limit = LimitOfClass(vt);
    s_known.emplace_back(vt, limit);
    const void* map = DataMapOf(const_cast<void*>(ent));
    const char* cls = map ? DataMapClass(map) : nullptr;
    Game::logMsg("Game pickup: %s is lifted %s", cls ? cls : "?", limit == Limit::Any ? "at any weight" : limit == Limit::Limited ? "up to 35 kg"
        : "in no way we know (taken as up to 35 kg)");
    return limit == Limit::Any;
}

float HeavyProps::Gap(const V3& p, const VR::PropBox& b)
{
    const V3 l = PropWeight::Inverse(Pose(b.origin, b.angles)).Point(p);
    const V3 out{ (std::max)({ b.mins.x - l.x, l.x - b.maxs.x, 0.f }), (std::max)({ b.mins.y - l.y, l.y - b.maxs.y, 0.f }),
        (std::max)({ b.mins.z - l.z, l.z - b.maxs.z, 0.f }) };
    return Len(out);
}

VR::InHands VR::HandsNow() const
{
    InHands n;
    auto put = [&](int h, int index, InHands::By by) {
        n.index[h] = index;
        n.by[h] = by;
    };
    for (int h = 0; h < 2; ++h)
        if (const int held = HeldIn(h).index)
            put(h, held, InHands::By::Held);
    bool gunLeft = false;
    if (const int gun = HeldGun(gunLeft))
        put(gunLeft ? 0 : 1, gun, InHands::By::Gun);
    if (const int heavy = HeavyPropGripped())
        for (int h = 0; h < 2; ++h)
            if (HeavyPropInHand(h == 0) && !n.Full(h))
                put(h, heavy, InHands::By::Grip);
    return n;
}

int VR::HeavyPropGripped() const { return g_Gripped.load(std::memory_order_acquire); }

bool VR::HeavyPropSolidFor(bool physLeft) const
{
    return g_Lying.load(std::memory_order_acquire) && !HeavyPropInHand(physLeft) && bmvr::g_HeldPropSolid && bmvr::g_WeaponCollision;
}

bool VR::HeavyPropInHand(bool physLeft) const { return (g_Hands.load(std::memory_order_acquire) & (physLeft ? 1 : 2)) != 0; }

// The controller itself, without what it holds: tracking space without the turn.
bool VR::HeavyHandRoom(int h, FingerFit::M34& room) const
{
    if (!(h == 0 ? m_LeftControllerTrackingValid : m_PhysicalRightTrackingValid))
        return false;
    room = Yawed(Pose(h == 0 ? m_LeftControllerPosAbs : m_PhysicalRightPosAbs, h == 0 ? m_LeftControllerAngAbs : m_PhysicalRightAngAbs),
        -m_RotationOffsetY.load(std::memory_order_acquire), false);
    return true;
}

FingerFit::M34 VR::HeavyToWorld(const FingerFit::M34& room) const
{
    M34 w = Yawed(room, PairYaw(), false);
    const Vector p = ControllerTrackingToWorld(BodyOrigin(), Of(room.Origin()));
    w.Move(Of(p) - w.Origin());
    return w;
}

FingerFit::M34 VR::HeavyToRoom(const FingerFit::M34& world, const FingerFit::M34& near_) const
{
    const V3 at = HeavyToWorld(near_).Origin();
    M34 d = world;
    d.Move(at * -1.f);
    d = Yawed(d, -PairYaw(), true);
    d.Move(near_.Origin());
    return d;
}

// Entity `index` as a prop that wants both hands.
bool VR::IsHeavyProp(int index, PropBox& box, PropWeight::What& what) const
{
    void* server = index > 0 ? m_Game->ServerEntityByIndex(index) : nullptr;
    int caps = 0;
    C_BaseEntity* client = server ? m_Game->GetClientEntity(index) : nullptr;
    unsigned char moveType = 0;
    if (!client || index == m_PushGroundIndex || !ReadAt(client, Offsets::kCBaseEntity_MoveType, moveType) || moveType != kMoveTypeVPhysics
        || !ServerPropBox(server, box) || !CanLiftWithBoth(box.phys) || !MovesForHand(server, box.phys) || !ServerUseCaps(server, caps) || !(caps & 0x10) || (caps & 0x40))   // as the lit props (vr_pickup.cpp)
        return false;
    // An item is taken, not carried: the gun a soldier drops has a use, moves and weighs enough for both hands, and Use
    // on it did nothing (2026-12-25).
    PickupTaker taker;
    const void* map = DataMapOf(server);
    if (map && FindPickupTaker(server, FindField(map, "m_pfnTouch", kFieldFunction), taker))
        return false;
    // The game's pickup limits (CBasePlayer::CanPickupObject): a tram has a use and moves too.
    const float mass = VrPhys::GetMass(box.phys);
    const Vector size = box.maxs - box.mins;
    if (!GameLift::AnyWeight(server)
        && (!PropWeight::CanCarry(m_Game->GetEntityModelName(client), mass, kMaxCarryKg) || (std::max)({ size.x, size.y, size.z }) > kMaxCarrySize))
        return false;
    what = PropWeight::Of(m_Game->GetEntityModelName(client), mass, Of(size));
    return what.hands == 2;
}

// Use picks it up (impulse, not a button held in), it moves, and it is within the game's limits.
VR::PropHands VR::PropHandsFor(int index, PropBox& box) const
{
    void* server = index > 0 && m_Game ? m_Game->ServerEntityByIndex(index) : nullptr;
    int caps = 0;
    if (!server || !ServerUseCaps(server, caps) || !(caps & kUseCapsCarry) || (caps & 0x40))
        return PropHands::None;
    if (!ServerPropBox(server, box))
        return PropHands::Unread;
    const float mass = VrPhys::GetMass(box.phys);
    const Vector size = box.maxs - box.mins;
    C_BaseEntity* client = m_Game->GetClientEntity(index);
    if (!MovesForHand(server, box.phys))
        return PropHands::None;
    if (!GameLift::AnyWeight(server) && ((mass > 0.f && !PropWeight::CanCarry(client ? m_Game->GetEntityModelName(client) : nullptr, mass, kMaxCarryKg))
        || (std::max)({ size.x, size.y, size.z }) > kMaxCarrySize))
        return PropHands::None;
    if (!(mass > 0.f))
        return PropHands::Unread;
    PropWeight::What what;
    return bmvr::g_HeavyPropsTwoHands && IsHeavyProp(index, box, what) ? PropHands::Both : PropHands::One;
}

bool VR::HandTakesProp(int h, int index, PropAsk ask) const
{
    if (PlayerDead())
        return false;
    const bool lit = ask == PropAsk::Lit || ask == PropAsk::StaysLit;
    if (lit && index > 0 && index == HeavyPropGripped() && HeavyPropInHand(h == 0))
        return false;
    PropBox box;
    M34 room;
    const PropHands hands = PropHandsFor(index, box);
    if (hands == PropHands::None)
        return false;
    if (hands == PropHands::Unread)
        return lit;   // not one the mod can measure: the game decides
    if (hands == PropHands::One && lit)
        return true;   // how far: the highlight's own reach
    if (!HeavyHandRoom(h, room))
        return false;
    const float gap = Gap(HeavyToWorld(room).Origin(), box);
    if (hands == PropHands::One)
        return gap <= (ask == PropAsk::Grip ? kGripReach : kPointReach);
    // Both hands: only near enough to grip it, with nothing else carried. A unit more once lit: no flicker at the edge.
    return ask == PropAsk::Second ? false : ask == PropAsk::Grip ? gap <= kGripReach
        : !CarriedNow().index && gap <= (ask == PropAsk::StaysLit ? kHeavyReach : kHeavyReach - 1.f);
}

float VR::HeavyPropTooFar(int h, int index, float most) const
{
    PropBox box;
    M34 room;
    if (!m_Game || !ServerPropBox(m_Game->ServerEntityByIndex(index), box) || !HeavyHandRoom(h, room))
        return 1.f;
    constexpr float kThere = kHeavyReach - 1.f;   // as HandTakesProp
    return std::clamp((Gap(HeavyToWorld(room).Origin(), box) - kThere) / (most - kThere), 0.f, 1.f);
}

// The heavy prop that hand is at (at = true), or only points at. 0 = none, or something else there is meant.
int VR::HeavyPropAtHand(int h, bool& at)
{
    at = false;
    M34 room;
    if (!m_Game || PlayerDead() || !m_Game->m_ClientEntityList || !HeavyHandRoom(h, room))
        return 0;
    const V3 hand = HeavyToWorld(room).Origin();
    PropBox box;
    PropWeight::What what;
    // Lit for this hand, or pointed at.
    int aim = m_PickupTarget[(h == 0) != bmvr::g_LeftHanded ? 0 : 1].load(std::memory_order_acquire);
    if (!aim)
        aim = HandAimEntityIndex(h == 0, nullptr);
    const bool aimHeavy = aim && IsHeavyProp(aim, box, what);
    int farAim = 0;
    const float aimGap = aimHeavy ? Gap(hand, box) : 0.f;
    if (aimHeavy && aimGap <= kTouch)
    {
        at = true;
        return aim;
    }
    int caps = 0;
    if (aim && !aimHeavy && ServerUseCaps(m_Game->ServerEntityByIndex(aim), caps) && (caps & (0x10 | 0x20 | 0x40)))
        return 0;   // a button, a can on the crate
    // Outlined with dashes and not hit by the aim line itself: that one is meant, the press gets its hint.
    if (!aimHeavy)
        if (const int far_ = m_PickupTooFar[(h == 0) != bmvr::g_LeftHanded ? 0 : 1].load(std::memory_order_relaxed); far_ && IsHeavyProp(far_, box, what))
            farAim = far_;
    int best = 0;
    float gap = aimHeavy && aimGap > kHeavyReach ? kHeavyReach : kTouch;
    const int hi = (std::min)(m_Game->m_ClientEntityList->GetHighestEntityIndex(), 8191);
    for (int e = 1; e <= hi; ++e)
    {
        const void* ent = m_Game->m_ClientEntityList->GetClientEntity(e);
        Vector o{};
        if (!ent || !ReadAt(ent, Offsets::kCBaseEntity_AbsOrigin, o) || !(Len(Of(o) - hand) < 90.f) || !IsHeavyProp(e, box, what))
            continue;
        const float g = Gap(hand, box);
        if (g <= gap)
        {
            gap = g;
            best = e;
        }
    }
    // What it is at, before what it only points at (a supply crate on a big one).
    if (!best && aimHeavy)
    {
        at = aimGap <= kHeavyReach;
        return aim;
    }
    if (!best && farAim)
        return farAim;
    at = best != 0;
    return best;
}

void VR::HeavyPropFrameStart()
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    H.drawnOk = false;
    C_BaseEntity* ent = H.phase != kNone && m_Game ? m_Game->GetClientEntity(H.index) : nullptr;
    Vector o{};
    QAngle a{};
    if (!ent || !ReadAt(ent, Offsets::kCBaseEntity_AbsOrigin, o) || !ReadAt(ent, Offsets::kCBaseEntity_AbsAngles, a) || !std::isfinite(o.x))
        return;
    H.drawn = Pose(o, a);
    H.drawnOk = true;
}

// Where a hand on the prop (not lifted) is drawn, world.
static bool OnProp(int h, M34& world)
{
    if (!H.hand[h].on || H.lifted || !H.drawnOk)
        return false;
    world = Mul(H.drawn, PropWeight::Inverse(H.hand[h].Now(Now())));
    return true;
}

void VR::HeavyGrip(int h, const M34* drawn)
{
    PropBox box;
    M34 room;
    if (!ServerPropBox(H.server, box) || !HeavyHandRoom(h, room))
        return;
    const M34 prop = drawn ? *drawn : Pose(box.origin, box.angles), bare = HeavyToWorld(room);
    // From the glove as drawn: a real hand goes into the prop, the glove stops at it (as the carry takes it, vr_carry.cpp).
    M34 hand = bare;
    Vector at{};
    QAngle turn{};
    if (CarryHandPose(h == 0, at, turn) && Len(Of(at) - bare.Origin()) < kSlip)
        hand = Pose(at, turn);
    Grip& g = H.hand[h];
    g = Grip{};
    g.on = true;
    g.t0 = Now();
    g.grab = Mul(PropWeight::Inverse(hand), prop);
    g.Regrip(room, Mul(PropWeight::Inverse(bare), prop));
    // No fit: the palm at its box.
    const V3 l = PropWeight::Inverse(prop).Point(hand.Origin());
    const V3 q{ std::clamp(l.x, box.mins.x, box.maxs.x), std::clamp(l.y, box.mins.y, box.maxs.y), std::clamp(l.z, box.mins.z, box.maxs.z) };
    const V3 way = q - l;
    M34 palm = hand;
    if (Len(way) > 1.f)
        palm.Move(prop.Dir(way * (1.f - 1.f / Len(way))));
    g.palm = Mul(PropWeight::Inverse(palm), prop);
    g.asked = PropGrip::Ask(h == 0, g.grab, Of(box.mins), Of(box.maxs));
    Buzz(bmvr::haptics::Ev::TwoHandGrab, Role(h));
    HeavyPropFrameStart();
    if (g_Logs++ < kLogs)
        Game::logMsg("Heavy prop: %s hand on entity %d (%.1f kg%s), %.1f u from its box", Name(h), H.index, H.what.kg,
            H.what.named ? "" : ", by the game's mass and size", Len(way));
}

// The hand lets go (mute: its press stays spent). The glove goes back to its controller from where it is.
void VR::HeavyLetGo(int h, bool mute)
{
    Grip& g = H.hand[h];
    M34 world, room;
    if (g.on && OnProp(h, world) && HeavyHandRoom(h, room))
    {
        const M34 at = HeavyToRoom(world, room);
        g_Hang[h].move = at.Origin() - room.Origin();
        g_Hang[h].turn = PropWeight::TurnBetween(room, at);
        g_Hang[h].on = Len(g_Hang[h].move) < 2.f * kSlip;
    }
    g.on = false;
    g.mute = g.mute || mute;
}

void VR::HeavyHint(int h, bool miss, bool tooFar)
{
    if (miss)
        Buzz(bmvr::haptics::Ev::PickupMiss, Role(h));
    ShowUsageHint(UsageHint::BothHands, "TOO HEAVY FOR ONE HAND", 2,
        GunInHand() ? "PUT THE WEAPON AWAY, USE BOTH HANDS" : tooFar ? "MOVE CLOSER, GRIP IT WITH BOTH HANDS" : "GRIP IT WITH BOTH HANDS");
}

bool VR::CarryLeavesAimToGun() const { return GunInHand() && CarriedNow().index != 0; }

bool VR::PropTakesSecondHand(int h) const
{
    const Carried c = CarriedNow();
    M34 room;
    Vector o{};
    QAngle a{};
    int index = 0;
    C_BaseEntity* client = nullptr;
    if (!bmvr::g_PropSecondHand || !c.index || c.left == (h == 0) || !m_Game || m_OnGun || HeldIn(h).index
        || (bmvr::g_HeavyPropsTwoHands && c.weight.hands == 2)
        || !(client = m_Game->GetClientEntity(c.index)) || !PropWeight::RoomForTwo(m_Game->GetEntityModelName(client), c.size)
        || !HeavyHandRoom(h, room) || !CarryDrawPoseOf(c.left ? 0 : 1, index, o, a) || index != c.index)
        return false;
    VR::PropBox box;
    box.origin = o;
    box.angles = a;
    box.mins = Of(c.centre - c.size * 0.5f);
    box.maxs = Of(c.centre + c.size * 0.5f);
    return Gap(HeavyToWorld(room).Origin(), box) <= kHeavyReach;
}

bool VR::HeldPropAtHand(int h, float reach) const
{
    PropBox box;
    M34 room;
    if (!HeavyHandRoom(h, room))
        return false;
    const V3 hand = HeavyToWorld(room).Origin();
    if (H.phase == kHeld && H.hand[1 - h].on)
        return ServerPropBox(H.server, box) && Gap(hand, box) <= reach;
    if (!PropTakesSecondHand(h) && !PhysicalCarryHandNear(h == 0))
        return false;
    return !ServerPropBox(m_Game->ServerEntityByIndex(CarriedNow().index), box) || Gap(hand, box) <= reach;   // no box: a flare
}

bool VR::HandOnHeldProp(int h, float reach) const
{
    PropBox box;
    M34 room;
    const int index = HeldIn(1 - h).index;
    return index && m_Game && ServerPropBox(m_Game->ServerEntityByIndex(index), box) && HeavyHandRoom(h, room)
        && Gap(HeavyToWorld(room).Origin(), box) <= reach;
}

// Both hands had it, `keep` still has: from where it is drawn it comes back to that hand.
void VR::PropBackToOneHand(int keep)
{
    M34 room;
    if (H.lifted && HeavyHandRoom(keep, room))
    {
        Hang& g = g_Hang[keep];
        g.index = H.index;
        const M34 hold = H.hand[keep].Now(Now());
        g.swing.GoOn(Mul(H.prop, PropWeight::Inverse(hold)), g.Want(room, hold), H.swing);
    }
    H.hand[0].on = H.hand[1].on = false;
    H.lifted = false;
    H.phase = kNone;
}

// The other hand's press is taken out.
void VR::UpdatePropSecondHand(const bool pressed[2], const bool press[2], bool& leftUse, bool& rightUse)
{
    BMVR_PROF("vr UpdatePropSecondHand");
    const double now = Now();
    const Carried carried = CarriedNow();
    bool use[2] = { leftUse, rightUse };
    if (H.phase == kNone && !(carried.index && SecondNow().index))
        for (int h = 0; h < 2; ++h)
        {
            Vector o{};
            QAngle a{};
            int index = 0;
            M34 room[2];
            // Something else lit for that hand: that is what the press is for (user 2026-12-27).
            if (!press[h] || H.hand[h].mute || m_PickupTarget[(h == 0) != bmvr::g_LeftHanded ? 0 : 1].load(std::memory_order_acquire) || !PropTakesSecondHand(h)
                || !HeavyHandRoom(0, room[0]) || !HeavyHandRoom(1, room[1]) || !CarryDrawPoseOf(carried.left ? 0 : 1, index, o, a))
                continue;
            const int f = 1 - h;
            H.index = index;
            H.server = m_Game->ServerEntityByIndex(index);
            H.what = carried.weight;
            H.centre = carried.centre;
            H.size = carried.size;
            H.first = f;
            H.opened = 0.0;
            H.lifted = false;
            const M34 drawn = Pose(o, a);
            HeavyGrip(h, &drawn);
            if (!H.hand[h].on)
                break;
            H.hand[f] = Grip{};
            H.hand[f].on = true;
            H.prop = HeavyToRoom(drawn, room[f]);
            H.pair.Begin(H.prop, room);
            const M34 at = Shifted(H.prop, H.pair.Middle());
            H.swing.GoOn(at, at, g_Hang[f].swing);
            H.lifted = true;
            H.wrung = 0.0;
            H.phase = kShared;
            H.since = now;
            break;
        }
    if (H.phase != kShared)
        return;
    const int f = H.first, s = 1 - f;
    M34 room[2];
    const char* how = nullptr;
    H.hand[f].grab = carried.hold;   // the carry has that one, its fit too
    if (carried.index != H.index || !bmvr::g_PropSecondHand || m_OnGun)
    {
        // The game let it go, the row was switched off.
        PropBackToOneHand(f);
        H.hand[s].mute = true;
        how = "no longer in both hands";
    }
    else if (H.Wrung(now) || (HeavyHandRoom(0, room[0]) && HeavyHandRoom(1, room[1]) && H.pair.Apart(room) > kApart))
    {
        PropBackToOneHand(f);
        H.hand[s].mute = true;
        Buzz(bmvr::haptics::Ev::PickupMiss, Role(s));
        how = "slipped off";
    }
    else if (!pressed[s])
    {
        PropBackToOneHand(f);
        how = "let go of";
    }
    else if (!pressed[f])
    {
        // A swing: both hands mean to let go, never in the same frame.
        Vector v{};
        if (H.opened <= 0.0 && HandVelocity(f, v) && v.Length() >= kThrowSpeed)
            H.opened = now;
        if (H.opened <= 0.0 || now - H.opened >= kThrowWaitSec)
        {
            const Grip g = H.hand[s];
            g_Hang[s].asGripped = true;   // the glove turned to fit the prop then: not the prop back by that now
            g_Hang[s].grab = g.grab;
            PropBackToOneHand(s);
            PhysicalCarryHandOver(s == 0, &g.grab, &g.fit);
            if (g_Logs++ < kLogs)
                Game::logMsg("Second hand: entity %d stays in the %s hand", H.index, Name(s));
        }
    }
    else
        H.opened = 0.0;
    if (how && g_Logs++ < kLogs)
        Game::logMsg("Second hand: %s %s entity %d", Name(s), how, H.index);
    if (H.phase == kShared)
        use[s] = false;
    leftUse = use[0];
    rightUse = use[1];
}

bool VR::UpdateHeavyProps(bool& leftUse, bool& rightUse)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (HandHoldsProp(!bmvr::g_LeftHanded) || m_GripGrab[bmvr::g_LeftHanded ? 1 : 0])
        m_OffGripSpent.store(true, std::memory_order_relaxed);
    else if (PhysicalGripValue(GunHandIsLeft() ? 1 : 0) < 0.2f)
        m_OffGripSpent.store(false, std::memory_order_relaxed);
    static bool s_was[2];
    const bool pressed[2] = { leftUse, rightUse }, press[2] = { leftUse && !s_was[0], rightUse && !s_was[1] };
    s_was[0] = leftUse;
    s_was[1] = rightUse;
    const double now = Now();
    const Carried carried = CarriedNow();
    auto enter = [&](Phase p) {
        H.phase = p;
        H.since = now;
        // Lying again after a lift: it hung and turned in the hands meanwhile, so the hand still on it counts from here.
        for (int h = 0; h < 2 && p == kHeld && H.drawnOk; ++h)
            if (M34 room; H.hand[h].on && HeavyHandRoom(h, room))
                H.hand[h].Regrip(room, Mul(PropWeight::Inverse(HeavyToWorld(room)), H.drawn));
    };
    auto drop = [&] {
        enter(kDropping);
    };
    auto held = [&] { return H.hand[0].on || H.hand[1].on; };
    for (int h = 0; h < 2; ++h)
        if (!pressed[h])
            H.hand[h].mute = false;

    if (H.phase != kNone && ((!bmvr::g_HeavyPropsTwoHands && H.phase != kShared) || !m_Game || m_Game->ServerEntityByIndex(H.index) != H.server))
    {
        // Broken, a new map, the row switched off.
        HeavyLetGo(0, true);
        HeavyLetGo(1, true);
        if (H.phase >= kAsked && H.phase != kShared)
            ClearUseGrab();
        enter(kNone);
    }
    if (m_Game)
        UpdatePropSecondHand(pressed, press, leftUse, rightUse);

    // The fingers' fit (vr_prop_grip_game.h).
    for (int h = 0; h < 2; ++h)
    {
        Grip& g = H.hand[h];
        if (!g.on || (H.phase == kShared && h == H.first))
            continue;
        M34 hold;
        if (PropGrip::Answer(h == 0, hold, g.fit.Any() ? g.asked : 0))   // the carry's own request is not for here
            g.fit.Add(hold, now);
        else if (!g.fit.Any() && (!PropGrip::Waiting(h == 0) || now - g.t0 > kFitWaitSec))
            g.fit.Add(g.palm, now);
    }

    if (!bmvr::g_HeavyPropsTwoHands || !m_Game || H.phase == kShared)
    {
        for (int h = 0; h < 2; ++h)
            if (H.hand[h].mute)
                (h == 0 ? leftUse : rightUse) = false;
        Publish();
        return false;
    }

    // Lifted, or about to be.
    if (H.phase == kAsked || H.phase == kCarried)
    {
        const bool has = carried.index == H.index;
        if (H.phase == kAsked && has)
        {
            enter(kCarried);
            Buzz(bmvr::haptics::Ev::Pickup, Role(0));
            Buzz(bmvr::haptics::Ev::Pickup, Role(1));
        }
        M34 room[2];
        // Rolling along a railing it turned round and round, both gloves on it (user 2026-12-28).
        const bool wrung = H.Wrung(now);
        const bool apart = wrung || (H.lifted && HeavyHandRoom(0, room[0]) && HeavyHandRoom(1, room[1]) && H.pair.Apart(room) > kApart);
        if (H.phase == kCarried && !has)
        {
            // It got away (blocked, broken, a script).
            HeavyLetGo(0, true);
            HeavyLetGo(1, true);
            drop();
        }
        else if (H.phase == kAsked && now - H.since > kTakeWaitSec)
        {
            if (g_Logs++ < kLogs)
                Game::logMsg("Heavy prop: entity %d was not taken", H.index);
            ClearUseGrab();
            enter(kHeld);
        }
        else if (!pressed[0] || !pressed[1] || apart)
        {
            Vector v{};
            const float speed = H.phase == kCarried && !apart && HandVelocity(H.first, v) ? v.Length() : 0.f;
            const bool thrown = speed >= kThrowSpeed;
            v = v * ThrowSpeedScale();
            if (H.phase == kCarried)
                CarryLetGo(m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr, H.first,
                    thrown ? &v : nullptr, "both hands' prop");
            for (int h = 0; h < 2; ++h)
                if (!pressed[h] || apart || thrown)
                    HeavyLetGo(h, true);
            if (apart)
            {
                Buzz(bmvr::haptics::Ev::PickupMiss, Role(0));
                Buzz(bmvr::haptics::Ev::PickupMiss, Role(1));
            }
            if (g_Logs++ < kLogs)
                Game::logMsg("Heavy prop: entity %d %s, hand %.0f u/s%s", H.index, wrung ? "turned out of the hands" : apart ? "slipped, hands apart" : thrown ? "thrown" : "let go",
                    speed, held() ? ", one hand still on it" : "");
            drop();
        }
    }
    else if (H.phase == kDropping)
    {
        if (carried.index != H.index && now - H.since > 0.05)
        {
            ClearUseGrab();
            enter(held() ? kHeld : kNone);
        }
        else if (now - H.since > kDropWaitSec)
        {
            HeavyLetGo(0, true);
            HeavyLetGo(1, true);
            enter(kNone);
        }
    }

    // On it with a hand (or both, when the game would not take it).
    if (H.phase == kHeld)
    {
        for (int h = 0; h < 2; ++h)
        {
            M34 room;
            if (!H.hand[h].on)
                continue;
            // By how far the hand went since the grip, as the pull: not by its way to the glove. The glove goes to the prop
            // from up to kHeavyReach away, and a barrel gripped from 8 u off slipped at once (user 2026-12-27).
            const float gone = H.drawnOk && HeavyHandRoom(h, room)
                ? Len(HeavyToWorld(room).Origin() - Mul(H.drawn, PropWeight::Inverse(H.hand[h].from)).Origin()) : 0.f;
            const bool slip = gone > kSlip;
            if (!pressed[h] || slip)
            {
                if (g_Logs++ < kLogs)
                    Game::logMsg("Heavy prop: %s hand %s entity %d, %.1f u from where it gripped, after %.2f s (tilted %.0f degrees)", Name(h),
                        slip ? "slipped off" : "let go of", H.index, gone, now - H.hand[h].t0,
                        H.drawnOk ? RAD2DEG(std::acos(std::clamp(H.drawn.m[2][2], -1.f, 1.f))) : 0.f);
                HeavyLetGo(h, slip);
                if (slip)
                    Buzz(bmvr::haptics::Ev::PickupMiss, Role(h));
            }
        }
        if (!held())
            enter(kNone);
    }

    for (int h = 0; h < 2 && H.phase <= kHeld; ++h)
    {
        if (!press[h] || H.hand[h].mute || H.hand[h].on)
            continue;
        bool at = false;
        if (H.phase == kHeld)
        {
            PropBox box;
            M34 room;
            if (!ServerPropBox(H.server, box) || !HeavyHandRoom(h, room) || Gap(HeavyToWorld(room).Origin(), box) > kHeavyReach)
                continue;   // that hand is at something else
            HeavyGrip(h);
        }
        else if (const int index = HeavyPropAtHand(h, at))
        {
            if (!at || carried.index)
            {
                // Only pointed at, or the other hand is full.
                H.hand[h].mute = true;
                HeavyHint(h, true, !at && !carried.index);
                if (g_Logs++ < kLogs)
                    Game::logMsg("Heavy prop: entity %d %s (%s hand)", index, carried.index ? "wanted while something is carried" : "is out of the hand's reach", Name(h));
                continue;
            }
            PropBox box;
            H.index = index;
            H.server = m_Game->ServerEntityByIndex(index);
            IsHeavyProp(index, box, H.what);
            H.centre = Of((box.mins + box.maxs) * 0.5f);
            H.size = Of(box.maxs - box.mins);
            H.first = h;
            H.lifted = false;
            enter(kHeld);
            HeavyGrip(h);
            if (!H.hand[h].on)
                enter(kNone);
            else if (GunInHand())
                HeavyHint(h, false);   // the other hand cannot help yet
        }
        if (H.phase == kHeld && H.hand[0].on && H.hand[1].on)
        {
            PropBox box;
            M34 room[2];
            if (!carried.index && ServerPropBox(H.server, box) && HeavyHandRoom(0, room[0]) && HeavyHandRoom(1, room[1]))
            {
                H.pair.Begin(HeavyToRoom(Pose(box.origin, box.angles), room[0]), room);
                H.lifted = false;
                H.sent = false;
                ClearUseGrab();
                enter(kAsked);
            }
        }
    }
    const bool owns = H.phase >= kAsked;
    if (H.hand[0].on || H.hand[0].mute)
        leftUse = false;
    if (H.hand[1].on || H.hand[1].mute)
        rightUse = false;
    Publish();
    return owns;
}

// The game's pickup wants entity `index` in hand h (VR::CarryFromGame). False: it is for both hands and only one asks. That
// one keeps hold of it when it is there, the prop stays where it is.
bool VR::HeavyPropMayBeCarried(int index, int& h)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (H.phase == kAsked && H.index == index)
    {
        h = H.first;
        return true;
    }
    if (HeldIn(1 - h).index && !bmvr::g_PropEachHand)
        return false;
    PropBox box;
    PropWeight::What what;
    if (!bmvr::g_HeavyPropsTwoHands || m_OnGun || !IsHeavyProp(index, box, what))
        return true;
    M34 room;
    if (H.phase == kNone && HeavyHandRoom(h, room) && Gap(HeavyToWorld(room).Origin(), box) <= kHeavyReach)
    {
        H.index = index;
        H.server = m_Game->ServerEntityByIndex(index);
        H.what = what;
        H.centre = Of((box.mins + box.maxs) * 0.5f);
        H.size = Of(box.maxs - box.mins);
        H.first = h;
        H.lifted = false;
        HeavyGrip(h);
        if (H.hand[h].on)
        {
            H.phase = kHeld;
            H.since = Now();
        }
    }
    else
    {
        H.hand[h].mute = true;
        HeavyHint(h);
    }
    ClearUseGrab();
    return false;
}

// The game's pickup refuses what weighs over kMaxCarryKg in the map, its Use does nothing then. One the hands take by the
// weight table goes to them without it. False: the game's Use as ever.
// Not what the game lifts at any weight: that goes by its own Use, which does more (it switches the ground turret on).
bool VR::CarryPastGameLimit(void* prop)
{
    PropBox box;
    if (!CarryWeapon::On() || GameLift::AnyWeight(prop) || !ServerPropBox(prop, box) || !(VrPhys::GetMass(box.phys) > kMaxCarryKg))
        return false;
    int index = 0;
    for (int e = 1; e <= static_cast<int>(Offsets::kEHandleEntryMask) && !index; ++e)
        if (m_Game->ServerEntityByIndex(e) == prop)
            index = e;
    const PropHands hands = index ? PropHandsFor(index, box) : PropHands::None;
    return (hands == PropHands::One || hands == PropHands::Both) && CarryFromGame(prop);
}

void VR::HeavyPropServerTick(void* player)
{
    if (!player || !m_Game)
        return;
    void *take = nullptr, *pulled = nullptr;
    V3 hand[2], grip[2];
    bool pull[2] = { false, false };
    float turnTo[2] = { 0.f, 0.f };   // one hand on it: to turn at about the world's up (radians/s)
    float feltKg = 1.f;
    float dt = 0.f;
    PropBox box;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        const double now = Now();
        if (H.phase == kAsked && !H.sent)
        {
            H.sent = true;
            if (m_Game->ServerEntityByIndex(H.index) == H.server)
                take = H.server;
        }
        if (H.phase == kHeld && H.index != m_PushGroundIndex && m_Game->ServerEntityByIndex(H.index) == H.server && ServerPropBox(H.server, box))
        {
            // By the frame's time: the pushes add up until the next physics step (as VR::PushPropContact).
            dt = static_cast<float>(now - H.pulled);
            H.pulled = now;
            if (dt > 0.1f)
                dt = 0.f;   // the first one, a hitch
            const M34 prop = Pose(box.origin, box.angles);
            for (int h = 0; h < 2 && dt > 0.f; ++h)
            {
                M34 room;
                if (!H.hand[h].on || !HeavyHandRoom(h, room))
                    continue;
                pull[h] = true;
                // At the glove on the prop, by how far the hand went since it gripped (from a little off the prop: that gap
                // alone does not drag it in). Both ends of the pull at the glove: measured at the controller, beside it, a
                // hand held still kept turning a barrel round (tour 2026-12-27).
                const V3 glove = PropWeight::Inverse(H.hand[h].Now(now)).Origin();
                M34 then = H.hand[h].room;
                then.Move(room.Origin() - then.Origin());   // Move adds
                grip[h] = prop.Point(glove);
                const M34 thenW = HeavyToWorld(then);
                hand[h] = thenW.Point(H.hand[h].from.Point(glove));
                // Held as it was turned, and the wrist turns it on beyond a little play: by its grip alone it swung round the
                // hand from the least shake.
                const float wrist = PropWeight::TurnBetween(thenW, HeavyToWorld(room)).z;
                const float to = PropWeight::TurnBetween(prop, Mul(thenW, H.hand[h].from)).z + wrist - std::clamp(wrist, -kWristPlay, kWristPlay);
                turnTo[h] = std::clamp(to / 0.25f, -1.5f, 1.5f);
            }
            pulled = H.server;
            feltKg = H.what.kg;
        }
    }
    if (take && !CarryPastGameLimit(take) && !Hooks::ServerUse(player, take, 3) && g_Logs++ < kLogs)
        Game::logMsg("Heavy prop: Use not possible");
    if (!pulled)
        return;
    const M34 prop = Pose(box.origin, box.angles);
    const V3 centre = prop.Point(Of((box.mins + box.maxs) * 0.5f));
    const float kg = VrPhys::GetMass(box.phys);
    for (int h = 0; h < 2; ++h)
    {
        Vector v{}, w{};
        if (!pull[h] || !(kg > 0.f) || !VrPhys::GetVelocity(box.phys, v, &w))
            continue;
        const bool alone = !pull[1 - h];
        bool foot = false;
        if (alone)
        {
            // Dragged, not toppled: pulled at the height of the hand, the floor's friction tipped a barrel over, and a hand a
            // little higher than it gripped lifted one side (a monitor fell over instead of coming along, headless 2026-12-28).
            const float rise = hand[h].z - grip[h].z;
            hand[h].z = grip[h].z + std::copysign((std::max)(std::fabs(rise) - kRisePlay, 0.f), rise);
            const V3 half = Of(box.maxs - box.mins) * 0.5f;
            const float lowest = centre.z - std::fabs(prop.m[2][0]) * half.x - std::fabs(prop.m[2][1]) * half.y - std::fabs(prop.m[2][2]) * half.z;
            // Gripped high for its width it topples (user 2026-12-28), as a real one does.
            Grip& g = H.hand[h];
            const V3 pullWay = hand[h] - grip[h];
            const float high = grip[h].z - lowest, tip = PropWeight::TipHeight(prop, Of(box.maxs - box.mins), pullWay);
            if (!g.pulling)
                g.up = PropWeight::Inverse(prop).Dir({ 0.f, 0.f, 1.f });
            const float upright = prop.Dir(g.up).z;
            const float level = std::hypot(pullWay.x, pullWay.y);
            if (upright > kStands)   // once it goes over it does so to the end
            {
                const bool was = g.topples && g.pulling;
                g.topples = high > tip && level > 1.f;
                if (g.topples && !was)
                {
                    const float out = tip * PropWeight::kFriction / level;   // half its width that way
                    g.footAt = V3{ centre.x + pullWay.x * out, centre.y + pullWay.y * out, lowest };
                    g.foot = PropWeight::Inverse(prop).Point(g.footAt);
                }
            }
            else if (upright < kToppled)
                g.topples = false;
            foot = g.topples;
            if (!g.pulling && Len(pullWay) > kPullFrom && g_Logs++ < kLogs)
                Game::logMsg("Heavy prop: %s hand pulls entity %d from %.0f u up, %s (topples from %.0f)", Name(h), H.index, high, foot ? "it topples" : "it slides", tip);
            const float down = foot ? 0.f : (std::max)(high - kDragHeight, 0.f);
            hand[h].z -= down;
            grip[h].z -= down;
        }
        // It stands by its weight until the hand really pulls: a push smaller than the floor's friction made it creep in the
        // engine, the wrong way at that, so a barrel one hand held still swung round it (measured 2026-12-27).
        bool& pulling = H.hand[h].pulling;
        const float way = Len(hand[h] - grip[h]);
        // Tipped, it stays in the hand's pull: let go of each time it had come along, it rocked back and walked forward instead.
        pulling = !alone || (foot && pulling) || way > (pulling ? kPullTo : kPullFrom) || std::fabs(turnTo[h]) > (pulling ? 0.4f : 1.4f);
        if (!pulling)
            continue;
        const V3 spin = prop.Dir({ DEG2RAD(w.x), DEG2RAD(w.y), DEG2RAD(w.z) });
        const V3 push = PropWeight::Pull(prop, hand[h], grip[h], Of(v) + Cross(spin, grip[h] - centre), centre, Of(box.maxs - box.mins), kg, feltKg,
            kLiftShare, dt);
        const Vector at = Of(grip[h]);
        VrPhys::ApplyForceOffset(box.phys, Of(push), at);
        if (Vector v2{}, w2{}; foot && VrPhys::GetVelocity(box.phys, v2, &w2))
        {
            // The game's floor is too smooth for it (pulled at the top, a barrel slid along upright): the edge it goes over is
            // held where it stands, as by a second hand.
            const V3 edge = prop.Point(H.hand[h].foot);
            V3 hold = PropWeight::Pull(prop, H.hand[h].footAt, edge, Of(v2) + Cross(prop.Dir({ DEG2RAD(w2.x), DEG2RAD(w2.y), DEG2RAD(w2.z) }), edge - centre),
                centre, Of(box.maxs - box.mins), kg, feltKg, 0.f, dt);
            hold.z = 0.f;
            VrPhys::ApplyForceOffset(box.phys, Of(hold), Of(edge));
        }
        V3 apart;
        const V3 turn = PropWeight::Steady(prop, spin, Of(box.maxs - box.mins), kg, dt, apart);
        if (Len(turn) > 0.01f)
        {
            VrPhys::ApplyForceOffset(box.phys, Of(turn), Of(grip[h] + apart));
            VrPhys::ApplyForceOffset(box.phys, Of(turn * -1.f), at);
        }
        // Its turn about the world's up by the hand, firm enough for the friction too.
        if (alone && VrPhys::GetVelocity(box.phys, v, &w))
        {
            const V3 now = prop.Dir({ DEG2RAD(w.x), DEG2RAD(w.y), DEG2RAD(w.z) });
            const V3 more = PropWeight::Inverse(prop).Dir({ 0.f, 0.f, (turnTo[h] - now.z) * (1.f - std::exp(-dt / 0.02f)) });
            w = Vector(w.x + RAD2DEG(more.x), w.y + RAD2DEG(more.y), w.z + RAD2DEG(more.z));
            VrPhys::SetVelocity(box.phys, v, &w);
        }
    }
}

bool VR::HeavyPropPose(int index, Vector& origin, QAngle& angles, bool drawn) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (!H.lifted || index != H.index)
        return false;
    Unpose(HeavyToWorld(drawn ? H.shown : H.prop), origin, angles);
    return std::isfinite(origin.x) && std::isfinite(angles.x);
}

void VR::StepPropWeight()
{
    static double s_last;
    const double now = Now();
    const float dt = static_cast<float>((std::min)(now - s_last, 1.0));
    s_last = now;
    const Carried carried = CarriedNow();
    const PropWeight::Touch touch = TakeTouch();
    if (H.phase == kShared)
        H.hand[H.first].grab = carried.hold;
    const float amount = std::clamp(bmvr::g_PropWeight, 0.f, 2.f);
    M34 room[2];
    const bool ok[2] = { HeavyHandRoom(0, room[0]), HeavyHandRoom(1, room[1]) };
    bool hangs[2] = { false, false };
    auto hang = [&](int h, const M34& at) {
        g_Hang[h].move = at.Origin() - room[h].Origin();
        g_Hang[h].turn = PropWeight::TurnBetween(room[h], at);
        g_Hang[h].on = hangs[h] = true;
    };
    const bool lifted = H.phase >= kAsked && carried.index == H.index;
    if (!lifted)
        H.lifted = false;
    else if (ok[0] && ok[1] && (H.lifted || H.drawnOk))
    {
        const V3 mid = H.pair.Middle();
        if (!H.lifted)
        {
            H.lifted = true;
            H.up = HeldUp{};
            H.wrung = 0.0;
            H.prop = HeavyToRoom(H.drawn, room[0]);
            H.swing.Reset(Shifted(H.prop, mid));
        }
        PropWeight::Load l;
        l.kg = H.what.kg * amount;
        l.centre = H.centre - mid;
        l.size = H.size;
        l.apart = (std::max)(H.pair.Width(), 8.f);
        const M34 want = Shifted(H.pair.Prop(room), mid), at = H.swing.Step(want, l, dt);
        H.prop = Shifted(at, mid * -1.f);
        g_Most.Note(H.index, l.kg, true, want, at);
        M34 server;
        const bool blocked = HeldBlocked(carried.left ? 0 : 1, server);
        H.shown = H.up.Step(blocked, server, dt) ? PropGrip::Between(H.prop, HeavyToRoom(H.up.at, room[0]), H.up.share) : H.prop;
        if (!(Len(PropWeight::TurnBetween(H.prop, H.shown)) > DEG2RAD(kWrungDeg)))
            H.wrung = 0.0;
        else if (H.wrung <= 0.0)
            H.wrung = now;
        for (int h = 0; h < 2; ++h)
            if (H.hand[h].on)
                hang(h, Mul(H.shown, PropWeight::Inverse(H.hand[h].Now(now))));
    }
    // In one hand each.
    bool used[2] = { false, false };
    const Carried second = SecondNow();
    const bool meet = !lifted && carried.index && second.index && carried.left != second.left && bmvr::g_HeldPropSolid && bmvr::g_WeaponCollision;
    InHand in[2];
    auto single = [&](const Carried& c, bool first) {
        const int h = c.left ? 0 : 1;
        if (!c.index || !ok[h] || !(amount > 0.01f || meet || (g_Hang[h].asGripped && g_Hang[h].index == c.index)))
            return;
        Hang& g = g_Hang[h];
        used[h] = true;
        if (g.index != c.index || !g.swing.Running())
        {
            g.index = c.index;
            g.asGripped = false;
            g.swing.Reset(room[h]);
        }
        const M34 want = g.Want(room[h], c.hold);
        PropWeight::Load l;
        l.kg = (std::max)(c.weight.kg * amount, g.asGripped || meet ? 0.15f : 0.f);   // with the weight off it still comes to the hand smoothly
        l.centre = c.hold.Point(c.centre);
        l.size = c.size;
        if (first)
            l.touch = touch;
        InHand& i = in[h];
        i.body.from = g.swing.Now();
        const M34 at = g.swing.Step(want, l, dt);
        i.index = c.index;
        i.body.hold = c.hold;
        i.body.kg = l.kg;
        i.body.inertia = PropWeight::Inertia(l);
        i.body.to = at;
        i.centre = c.centre;
        i.size = c.size;
        i.want = want.Origin();
        hang(h, at);
        if (first)
            g_Most.Note(c.index, l.kg, false, want, at);
    };
    if (!lifted)
        single(carried, true);
    single(second, false);
    if (HeldPropsMeet(in, meet ? dt : 0.f))
        for (int h = 0; h < 2; ++h)
        {
            g_Hang[h].swing.Pushed(in[h].body.to, dt);
            hang(h, in[h].body.to);
        }
    for (int h = 0; h < 2; ++h)
        if (!used[h])
            g_Hang[h].index = 0;
    // One hand's prop held up by something: the glove goes to it, the prop goes on following the hand without that.
    for (int h = 0; h < 2; ++h)
    {
        Hang& g = g_Hang[h];
        g.wantMove = hangs[h] ? g.move : V3{};
        g.wantTurn = hangs[h] ? g.turn : V3{};
        const Carried c = lifted ? Carried{} : HeldIn(h);
        M34 server;
        const bool blocked = c.index && HeldBlocked(h, server);
        if (!c.index || !ok[h])
            g.up = HeldUp{};
        else if (g.up.Step(blocked, server, dt))
        {
            M34 free = PropWeight::Turned(room[h], g.wantTurn);
            free.Move(g.wantMove);
            hang(h, PropGrip::Between(free, HeavyToRoom(Mul(g.up.at, PropWeight::Inverse(c.hold)), room[h]), g.up.share));
        }
    }
    if (!carried.index && g_Most.index)
        g_Most.Done(0);
    for (int k = 0; k < 2; ++k)
        if (g_Hang[k].on && !hangs[k])
        {
            const float keep = std::exp(-dt / kFadeSec);
            g_Hang[k].move = g_Hang[k].move * keep;
            g_Hang[k].turn = g_Hang[k].turn * keep;
            g_Hang[k].on = Len(g_Hang[k].move) > 0.02f || Len(g_Hang[k].turn) > 0.002f;
        }
}

void VR::LoadedHandPose(bool physLeft, const Vector& body, Vector& trackingPos, QAngle& ang, bool wanted) const
{
    const int h = physLeft ? 0 : 1;
    M34 world;
    Vector o{};
    QAngle a{};
    if (OnProp(h, world))
    {
        Unpose(world, o, a);
        Vector d = o - ControllerTrackingToWorld(body, trackingPos);
        if (!(d.LengthSqr() < 60.f * 60.f) || !std::isfinite(a.x))
            return;
        M34 way;
        way.Move(Of(d));
        trackingPos += Of(Yawed(way, -PairYaw(), true).Origin());
        ang = a;
        return;
    }
    const Hang& g = g_Hang[h];
    if (!g.on)
        return;
    const float yaw = PairYaw();
    const V3 move = wanted ? g.wantMove : g.move;
    Unpose(Yawed(PropWeight::Turned(Yawed(Pose(trackingPos, ang), -yaw, false), wanted ? g.wantTurn : g.turn), yaw, false), o, a);
    if (!std::isfinite(a.x) || !std::isfinite(move.x))
        return;
    trackingPos += Of(move);
    ang = a;
}
