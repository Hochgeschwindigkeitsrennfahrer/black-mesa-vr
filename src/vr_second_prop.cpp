// A prop in each hand (user 2026-12-25; row "A prop in each hand"). The game's pickup carries one prop. With one in a hand
// the other hand's Use on another prop takes that one too: the mod holds it (VR::SecondCarry*, vr_carry.cpp), fingers,
// weight and throw as the carried one.
// Once the hand with the game's prop is empty, the game picks up the one left (its press goes to the game's Use, aimed at
// that prop: VR::PointedCarryBegin). So everything else a held prop does - the second hand on it, handing it over, what
// it bumps into - only has to know the one the game carries.
// Not here: flares (their place in the fist and their fire are the game's carry; taken first, the other hand can take a prop) and props that want both hands.
#include "vr.h"
#include "game.h"
#include "sdk.h"

#include "bmvr_flags.h"
#include "vr_heavy_props.h"
#include "vr_phys.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace
{
    using namespace HeavyProps;

    constexpr float kMaxKg = 35.f, kMaxSize = 128.f;   // the game's limits (CBasePlayer::CanPickupObject)
    constexpr float kReach = 60.f;                     // pointed at, not lit
    constexpr int kUseHeld = 0x10, kUseHold = 0x40;    // as the lit props (vr_pickup.cpp)
    constexpr double kPassSec = 0.4, kPassAgainSec = 0.3;
    constexpr int kPassTries = 3;
    constexpr double kFitSec = 0.066, kMaxGapSec = 0.04;   // the throw, as VR::TryGetThrowVelocity
    constexpr double kFitAfterSec = 0.016;                  // so long after the grip opened its hand still counts

    double Now()
    {
        static LARGE_INTEGER f{};
        if (!f.QuadPart)
            QueryPerformanceFrequency(&f);
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart);
    }

    // Under VR::m_ControllerMutex.
    struct Second
    {
        bool was[2] = {}, mute[2] = {};
        // The game taking it over.
        double passT = 0.0, waitUntil = 0.0;
        int tries = 0;
        double openT = 0.0;      // its grip opened
        // Its hand's last places (tracking space) by the runtime's pose time, for the throw.
        static constexpr int kN = 32;
        V3 at[kN];
        double t[kN] = {};
        int n = 0;
        double seen = 0.0;       // the last one came in
    } S;
}

bool VR::HandMayTakeSecond(int h) const
{
    const Carried c = CarriedNow();
    return bmvr::g_PropEachHand && c.index && c.left != (h == 0) && !HeavyPropGripped() && SecondPropHand() < 0 && !m_OnGun;
}

// Its controller's speed, world (the turn of the wrist does not count, as for the carried one).
bool VR::SecondPropHandVelocity(Vector& out) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    double tm = 0.0, stt = 0.0;
    V3 xm, stx;
    int k = 0;
    for (; k < (std::min)(S.n, Second::kN); ++k)
    {
        const int i = (S.n - 1 - k) % Second::kN;
        if (S.t[(S.n - 1) % Second::kN] - S.t[i] > kFitSec || (k > 0 && S.t[(i + 1) % Second::kN] - S.t[i] > kMaxGapSec))
            break;
        tm += S.t[i];
        xm = xm + S.at[i];
    }
    if (k < 3 || Now() - S.seen > 0.1)
        return false;
    tm /= k;
    xm = xm * (1.f / k);
    for (int j = 0; j < k; ++j)
    {
        const int i = (S.n - 1 - j) % Second::kN;
        stt += (S.t[i] - tm) * (S.t[i] - tm);
        stx = stx + (S.at[i] - xm) * static_cast<float>(S.t[i] - tm);
    }
    if (stt <= 1e-9)
        return false;
    M34 none, one;
    one.Move(stx * static_cast<float>(1.0 / stt));
    const V3 v = HeavyToWorld(one).Origin() - HeavyToWorld(none).Origin();
    out = Vector(v.x, v.y, v.z);
    return std::isfinite(v.x + v.y + v.z);
}

void VR::NoteSecondPropHand(const Vector& trackingPos, int64_t poseTimeNs)
{
    const double t = poseTimeNs > 0 ? static_cast<double>(poseTimeNs) * 1e-9 : Now();
    const int last = (S.n + Second::kN - 1) % Second::kN;
    const V3 p{ trackingPos.x, trackingPos.y, trackingPos.z };
    if (!std::isfinite(p.x + p.y + p.z) || (S.n > 0 && (t <= S.t[last] || (poseTimeNs <= 0 && Len(p - S.at[last]) <= 0.f))))
        return;   // the same pose again
    S.at[S.n % Second::kN] = p;
    S.t[S.n % Second::kN] = t;
    ++S.n;
    S.seen = Now();
}

void VR::UpdateSecondProp(bool& leftUse, bool& rightUse)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    bool use[2] = { leftUse, rightUse };
    const bool pressed[2] = { leftUse, rightUse };
    const double now = Now();
    m_SecondPassOn = -1;
    for (int h = 0; h < 2; ++h)
        if (!pressed[h])
            S.mute[h] = false;
    const int held = SecondPropHand();
    if (held >= 0 && m_Game)
    {
        const Carried carried = CarriedNow();
        if (!pressed[held] && S.openT <= 0.0)
            S.openT = now;
        if (S.openT > 0.0 && now - S.openT < kFitAfterSec)
            use[held] = false;
        else if (S.openT > 0.0 || !bmvr::g_PropEachHand || m_OnGun)
        {
            Vector v{};
            const bool open = S.openT > 0.0;
            void* player = m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr;
            const bool swung = open && SecondPropHandVelocity(v);
            v = v * ThrowSpeedScale();
            SecondCarryLetGo(player, swung ? &v : nullptr, open ? "grip opened" : "switched off");
            S.mute[held] = pressed[held];
            use[held] = false;
        }
        else
        {
            // The other hand is empty and the game's Use is free: the game picks this one up.
            const bool start = S.passT <= 0.0 && !carried.index && !m_GrabLatched && !m_GrabUseEntityHeld && !pressed[1 - held]
                && now > S.waitUntil && S.tries < kPassTries;
            if (start)
            {
                S.passT = now;
                ++S.tries;
                m_CarryRequestIndex.store(SecondNow().index, std::memory_order_relaxed);
                m_CarryRequestMs.store(GetTickCount(), std::memory_order_relaxed);
                m_CarryRequestSeq.fetch_add(1, std::memory_order_acq_rel);
                m_SecondPassOn = held;
            }
            if (S.passT > 0.0 && now - S.passT > kPassSec)
            {
                S.passT = 0.0;
                S.waitUntil = now + kPassAgainSec;
                Game::logMsg("Second prop: the game did not take entity %d over (try %d)%s", SecondNow().index, S.tries,
                    S.tries < kPassTries ? "" : ": stays as it is");
            }
            use[held] = S.passT > 0.0;
        }
    }
    else
        S.passT = 0.0;

    for (int h = 0; h < 2 && SecondPropHand() < 0; ++h)
    {
        if (!pressed[h] || S.was[h] || S.mute[h] || !m_Game || !HandMayTakeSecond(h))
            continue;
        // What this hand has lit, or points at.
        const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
        int index = m_PickupTarget[s].load(std::memory_order_acquire);
        if (index && !m_PickupTargetCarry[s].load(std::memory_order_relaxed))
            continue;   // an item
        if (!index)
            index = HandAimEntityIndex(h == 0, nullptr);
        const Carried carried = CarriedNow();
        void* server = index > 0 && index != carried.index ? m_Game->ServerEntityByIndex(index) : nullptr;
        PropBox box, other;
        PropWeight::What what;
        M34 room;
        int caps = 0;
        if (!server || CarryOwnsServerEntity(server) || index == m_PushGroundIndex || !ServerUseCaps(server, caps) || !(caps & kUseHeld)
            || (caps & kUseHold) || !ServerPropBox(server, box) || !VrPhys::IsMoveable(box.phys) || !HeavyHandRoom(h, room))
            continue;
        const float kg = VrPhys::GetMass(box.phys);
        const Vector size = box.maxs - box.mins;
        const V3 hand = HeavyToWorld(room).Origin();
        const float gap = Gap(hand, box);
        if (!(kg > 0.f && kg <= kMaxKg) || (std::max)({ size.x, size.y, size.z }) > kMaxSize || gap > kReach
            || (bmvr::g_HeavyPropsTwoHands && IsHeavyProp(index, box, what)))
            continue;
        // At the prop in the other hand as well: that one is meant when it is clearly nearer (to join or take it over).
        if ((PropTakesSecondHand(h) || PhysicalCarryHandNear(h == 0)) && ServerPropBox(m_Game->ServerEntityByIndex(carried.index), other)
            && Gap(hand, other) <= 0.6f * gap)
            continue;
        if (!SecondCarryTake(h == 0, index))
        {
            // A flare: the game's Use would drop the carried prop and put the flare in that hand.
            S.mute[h] = true;
            static int s_logs = 0;
            if (s_logs++ < 5)
                Game::logMsg("Second prop: entity %d is not taken while the other hand carries (a flare goes first)", index);
            continue;
        }
        S.n = 0;
        S.openT = 0.0;
        S.passT = S.waitUntil = 0.0;
        S.tries = 0;
        use[h] = false;
        Buzz(bmvr::haptics::Ev::Pickup, h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
    }
    for (int h = 0; h < 2; ++h)
    {
        S.was[h] = pressed[h];
        if (S.mute[h])
            use[h] = false;
    }
    leftUse = use[0];
    rightUse = use[1];
}
