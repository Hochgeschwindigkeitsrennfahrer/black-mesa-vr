// A prop in each hand (user 2026-12-25; row "A prop in each hand"). The game's pickup carries one prop. With one in a hand
// the other hand's Use on another prop takes that one too: the mod holds it (VR::SecondCarry*, vr_carry.cpp), fingers,
// weight and throw as the carried one.
// Once the hand with the game's prop is empty, the game picks up the one left (its press goes to the game's Use, aimed at
// that prop: VR::PointedCarryBegin). So everything else a held prop does - the second hand on it, handing it over, what
// it bumps into - only has to know the one the game carries.
// Not here: flares (their place in the fist and their fire are the game's carry; taken first, the other hand can take a prop) and props that want both hands.
#include "vr_dropped_gun.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "offsets.h"

#include "bmvr_flags.h"
#include "vr_heavy_props.h"
#include "vr_mag_reload.h"
#include "vr_phys.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
    using namespace HeavyProps;

    constexpr float kMaxKg = 35.f, kMaxSize = 128.f;   // the game's limits (CBasePlayer::CanPickupObject)
    constexpr float kReach = 60.f;                     // pointed at, not lit
    constexpr int kUseHeld = 0x10, kUseHold = 0x40;    // as the lit props (vr_pickup.cpp)
    constexpr float kGripReach = 6.f;                  // hand to the prop's box: the grip takes it, 15 cm (user 2026-12-26: 20 was too far)
    constexpr double kSqueezeSec = 0.3;                // trigger, then grip within this: one squeeze
    constexpr double kLookSec = 0.05;                  // what the open hand is at, this often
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
        bool item = false;       // an item on its way to its place on the body (vr_pickup.cpp)
        bool atPlace = false;    // ... and there now
        bool away = false;       // ... was not there since it was taken
        int held = -1;           // the hand it was in last time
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

bool VR::TakeItemInHand(int h, int index)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (SecondPropHand() >= 0)
        return false;
    // Items a map pins in place (spawnflag 2 "Motion Disabled": a quarter of the health packs) counted as not holdable, so use
    // took them at once (user 2026-12-26, bm_c2a5a). A ragdoll frees all its bodies by its own input, before its first one.
    PropBox box;
    void* server = m_Game ? m_Game->ServerEntityByIndex(index) : nullptr;
    const bool pinned = server && ServerPropBox(server, box) && !VrPhys::IsMoveable(box.phys);
    if (pinned)
    {
        const bool all = SendEntityInput(server, "EnableMotion", m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()));
        const bool freed = VrPhys::IsMoveable(box.phys) || (VrPhys::EnableMotion(box.phys, true) && VrPhys::IsMoveable(box.phys));
        Game::logMsg("Put away: entity %d was pinned by the map, %s", index, !freed ? "stays so" : all ? "freed (its own input)" : "freed");
    }
    if (!SecondCarryTake(h == 0, index))
        return false;
    S.n = 0;
    S.item = true;
    S.atPlace = S.away = false;
    S.held = h;
    S.openT = S.passT = S.waitUntil = 0.0;
    S.tries = 0;
    Buzz(bmvr::haptics::Ev::Pickup, h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
    return true;
}

bool VR::ItemInOtherHand(int h) const
{
    bool gunLeft = false;
    M34 room;
    PropBox box;
    return m_Game && bmvr::StashOn() && S.item && !m_OnGun && SecondPropHand() == 1 - h && !(HeldGun(gunLeft) && gunLeft == (h == 0))
        && ((h == 0) != bmvr::g_LeftHanded || m_EmptyHands || !m_HasHeldWeapon)
        && HeavyHandRoom(h, room) && ServerPropBox(m_Game->ServerEntityByIndex(SecondNow().index), box)
        && Gap(HeavyToWorld(room).Origin(), box) <= kGripReach;
}

// The gun in the hand has no magazine and the off hand brings one that came out of another gun or off the floor: from here
// on it is one as from the pouch (user 2026-12-26: it had to be put away and taken out again). Its rounds go to the reserve,
// which the reload takes from.
bool VR::TakeHeldMagazineForGun(const char* ammo)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const int h = bmvr::g_LeftHanded ? 1 : 0;
    if (!m_Game || !m_Game->m_EngineClient || !bmvr::StashOn() || SecondPropHand() != h || !S.item || S.openT > 0.0
        || !OffHandTrackingValid() || !GunHandPhysTrackingValid())
        return false;
    const int index = SecondNow().index;
    if (!IsPulledMagazine(index))
        return false;
    // Hand to hand: before the magazine is at the well, where the reload's own rail takes it.
    constexpr float kNearM = 0.35f;
    const Vector body = BodyOrigin();
    const float apart = (ControllerTrackingToWorld(body, OffHandPosAbs()) - ControllerTrackingToWorld(body, GunHandPhysPosAbs())).Length()
        / (m_VRScale > 1.f ? m_VRScale : 39.37f);
    if (!(apart < kNearM))
        return false;
    void* player = m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer());
    void* mag = m_Game->ServerEntityByIndex(index);
    char cls[64];
    if (!player || !mag || std::strcmp(ServerItemClass(mag, cls), ammo) != 0)
        return false;
    const bool room = ItemWanted(index);
    if (!room && !SendEntityInput(mag, "Kill", player))
        return false;
    m_MagInGunMs.store(GetTickCount(), std::memory_order_relaxed);
    m_MagInGun.store(index, std::memory_order_release);
    SecondCarryLetGo(player, nullptr, "for the gun");
    if (room)
        StashPutAway(h, index);
    S.held = -1;
    S.mute[h] = true;
    // This squeeze is the reload's: it read the grip as open while the hand held a prop.
    m_GripGrab[h] = false;
    m_OffGripSpent.store(false, std::memory_order_relaxed);
    Game::logMsg("Put away: magazine %d goes into the gun, hands %.0f cm apart%s", index, apart * 100.f, room ? "" : " (reserve full)");
    return true;
}

void VR::NoteGunMagazine(int entityIndex, const Vector& at)
{
    bool left = false;
    if (HeldGun(left) != entityIndex)
        return;
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    m_GunMagIndex = entityIndex;
    m_GunMagAt = at;
}

void VR::NoteHeldGunPull(int gun)
{
    void* server = m_Game->ServerEntityByIndex(gun);
    char cls[64];
    const DroppedGun::Def* d = server ? DroppedGun::Of(ServerItemClass(server, cls)) : nullptr;
    if (!d || d == &DroppedGun::kDefs[0])
        return;   // the MP5's: from its draw
    static float s_bones[Offsets::kMaxStudioBones][12];
    void* ent = m_Game->GetClientEntity(gun);
    if (!ent || !m_Game->ClientSetupBones(ent, s_bones))
        return;
    const float* b = s_bones[0];
    const float* p = d->at;
    NoteGunMagazine(gun, Vector(b[0] * p[0] + b[1] * p[1] + b[2] * p[2] + b[3], b[4] * p[0] + b[5] * p[1] + b[6] * p[2] + b[7],
        b[8] * p[0] + b[9] * p[1] + b[10] * p[2] + b[11]));
}

bool VR::GunMagazineAt(int gun, Vector& at) const
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    if (m_GunMagIndex != gun)
        return false;
    at = m_GunMagAt;
    return true;
}

bool VR::HandAtGunMagazine(int h) const
{
    bool left = false;
    const int gun = HeldGun(left);
    Vector hand{};
    QAngle ha{};
    if (!gun || left == (h == 0) || DroppedGunEmptied(gun) || !CarryHandPose(h == 0, hand, ha))
        return false;
    Vector at{};
    constexpr float kReach = 7.f;
    return GunMagazineAt(gun, at) && (at - hand).Length() < kReach;
}

// A lying MP5 of a kind the player has, picked up in one hand: the other one pulls its magazine out, letting go drops it.
void VR::UpdateHeldGun(bool (&use)[2], const bool (&pressed)[2], const bool (&was)[2])
{
    bool left = false;
    const int gun = HeldGun(left);
    if (!gun || !m_Game)
    {
        m_AtGunMag = false;
        return;
    }
    const int h = left ? 0 : 1, other = 1 - h;
    use[h] = false;
    if (!pressed[h] || !bmvr::StashOn() || m_OnGun)
    {
        void* player = m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr;
        SecondCarryLetGo(player, nullptr, pressed[h] ? "switched off" : "grip opened", true);
        return;
    }
    NoteHeldGunPull(gun);
    // The gun hand only without a weapon in it.
    const bool free = SecondPropHand() < 0 && !m_StashPull && !m_StashWait
        && ((other == 0) != bmvr::g_LeftHanded || m_EmptyHands || !m_HasHeldWeapon);
    const bool there = free && HandAtGunMagazine(other);
    if (there && !m_AtGunMag)
        Buzz(bmvr::haptics::Ev::Hover, other == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
    m_AtGunMag = there;
    // The game's Use on the gun in the hand would collect it.
    use[other] = false;
    if (there && pressed[other] && !was[other])
    {
        m_StashPull = gun;
        m_StashPullHand = other;
        m_StashPullT = Now() * 1000.0;
    }
}

// What the hand itself is at (not what it only points at): an item, a prop it can carry or push, the prop in the other hand.
bool VR::PropAtHand(int h)
{
    if (!m_Game || (bmvr::StashOn() && HandAtGunMagazine(h)) || HeldPropAtHand(h, kGripReach) || ItemInOtherHand(h))
        return m_Game != nullptr;
    M34 room;
    if (!HeavyHandRoom(h, room))
        return false;
    const V3 hand = HeavyToWorld(room).Origin();
    const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
    int index = m_PickupTarget[s].load(std::memory_order_acquire);
    const bool lit = index != 0;
    if (!lit)
        index = HandAimEntityIndex(h == 0, nullptr);   // props not lit: the rows for it are off
    void* server = index > 0 ? m_Game->ServerEntityByIndex(index) : nullptr;
    PropBox box;
    if (server && ServerPropBox(server, box))
    {
        int caps = 0;
        const Vector size = box.maxs - box.mins;
        if (Gap(hand, box) <= kGripReach
            && (lit || (ServerUseCaps(server, caps) && (caps & kUseHeld) && !(caps & kUseHold) && VrPhys::IsMoveable(box.phys)
                && VrPhys::GetMass(box.phys) <= kMaxKg && (std::max)({ size.x, size.y, size.z }) <= kMaxSize)))
            return true;
    }
    else if (lit)
        for (const PickupCand& c : m_PickupCands)   // an item without a physics box
            if (c.index == index && Len(V3{ c.centre.x, c.centre.y, c.centre.z } - hand) <= c.radius + kGripReach)
                return true;
    bool at = false;
    return bmvr::g_HeavyPropsTwoHands && (index = HeavyPropAtHand(h, at)) != 0 && at
        && ServerPropBox(m_Game->ServerEntityByIndex(index), box) && Gap(hand, box) <= kGripReach;
}

// Half-Life: Alyx's rule (user 2026-12-26): grip and trigger both take what the hand is at, and it stays until every button
// that holds it is open; from a distance only the trigger. The grip's own jobs come first: gesture zones, ladders, handles,
// the gun's support hand and its reload.
void VR::UpdateGripGrab(bool& leftUse, bool& rightUse, bool handsOwned)
{
    static bool s_was[2], s_trigWas[2], s_handle[2], s_target[2], s_at[2];
    static double s_trigT[2], s_lookT[2];
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    bool* use[2] = { &leftUse, &rightUse };
    const double now = Now();
    const bool ladder = m_LadderActive.load(std::memory_order_acquire);
    m_HandTriggerMs.store(GetTickCount64(), std::memory_order_relaxed);
    for (int h = 0; h < 2; ++h)
    {
        const bool trigger = *use[h] && !handsOwned;
        m_HandTrigger[h].store(trigger, std::memory_order_release);
        const float g = PhysicalGripValue(h);
        const bool grip = g >= (s_was[h] ? 0.45f : 0.55f), edge = grip && !s_was[h];
        s_was[h] = grip;
        const bool off = (h == 0) != bmvr::g_LeftHanded;
        // The trigger took a handle: no Use until it opens.
        if (!trigger)
            s_handle[h] = false;
        else if ((!s_trigWas[h] || m_ValvePin[h].valid) && m_HandleTrigger[h].load(std::memory_order_acquire) && !m_GripGrab[h])
            s_handle[h] = true;
        const bool trigEdge = trigger && !s_trigWas[h];
        s_trigWas[h] = trigger;
        if (s_handle[h])
            *use[h] = false;
        if (!grip || handsOwned)
            m_GripGrab[h] = false;
        const bool free = !handsOwned && !ladder && !s_handle[h] && !m_ValvePin[h].valid && !m_LadderPin[h].valid
            && !m_LadderTouch[h].load(std::memory_order_acquire) && !m_ValveTouch[h].load(std::memory_order_acquire)
            && !m_ZoneTakesGrip[off ? 0 : 1] && !m_WeaponMenuOpen && !m_SettingsOpen
            && (off ? !m_TwoHandActive && !m_SupportNearGun.load(std::memory_order_acquire) && !MagReload::OffHandSqueezeIsGuns()
                    && MagReload::g_State.load(std::memory_order_relaxed) != MagReload::kInHand && !SatchelHandsActive()
                : m_EmptyHands || !m_HasHeldWeapon);
        if (!free)
            s_at[h] = false;
        else if (!m_GripGrab[h] && !trigger && (edge || now - s_lookT[h] > kLookSec))
        {
            s_lookT[h] = now;
            s_at[h] = !HandHoldsProp(h == 0) && PropAtHand(h);
        }
        if (trigEdge)
        {
            s_trigT[h] = now;
            s_target[h] = s_at[h] || m_PickupTarget[off ? 0 : 1].load(std::memory_order_acquire) != 0;
        }
        // The whole hand closed, the trigger a moment before the grip: one squeeze.
        const bool same = trigger && s_target[h] && now - s_trigT[h] < kSqueezeSec;
        if (edge && free && (trigger ? same : s_at[h]))
        {
            m_GripGrab[h] = true;
            static int s_logs = 0;
            if (s_logs++ < 40)
                Game::logMsg("Grip grab: %s hand%s", h == 0 ? "left" : "right", trigger ? ", with the trigger" : "");
        }
        m_GripAtProp[h].store(m_GripGrab[h] || (free && (trigger ? same : s_at[h])), std::memory_order_release);
        if (m_GripGrab[h])
            *use[h] = true;
    }
}

// An item the game itself carries (one in each hand: the other is the mod's) goes to its place on the body like the mod's.
// At the pouch or chest: a light tick when it goes in there, a clear "no" when there is no room for it (user 2026-12-27:
// the red outline is easily missed, and the pouch then seemed not to work).
void VR::StashPlaceHaptic(int h, int index)
{
    const auto hand = h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
    if (ItemWanted(index))
    {
        Buzz(bmvr::haptics::Ev::Hover, hand);
        return;
    }
    RefuseHaptic(hand);
    static int s_logs;
    if (s_logs++ < 40)
        Game::logMsg("Put away: entity %d at its place in the %s hand, no room for it", index, h == 0 ? "left" : "right");
}

void VR::UpdateCarriedItem(const bool (&pressed)[2])
{
    struct Item
    {
        int index = 0, h = 0, asks = 0;
        bool away = false, at = false;   // was not at its place since it was taken; is there now
        bool put = false, ask = false;   // on its way in; ask: the grip is still closed, the game has to let go of it
        double t = 0.0, next = 0.0;
    };
    static Item I;
    const Carried c = CarriedNow();
    const double now = Now();
    if (I.put)
    {
        if (c.index != I.index)
        {
            if (I.ask && pressed[I.h])
            {
                ClearUseGrab();
                S.mute[I.h] = true;
            }
            StashPutAway(I.h, I.index);
            I = Item{};
            return;
        }
        I.ask = I.ask && pressed[I.h];   // opened after all: the usual release drops it
        if (now - I.t > 1.0)
        {
            Game::logMsg("Put away: the game did not let go of entity %d", I.index);
            I.put = I.away = false;
        }
        else if (I.ask && I.asks < 5 && now >= I.next)
        {
            ++I.asks;
            I.next = now + 0.1;
            AskServerDrop();
        }
        return;
    }
    const StashPlace place = c.index && m_Game && bmvr::StashOn() && !m_OnGun ? ItemStashPlace(c.index) : StashPlace::None;
    if (place == StashPlace::None)
    {
        I = Item{};
        return;
    }
    const int h = c.left ? 0 : 1;
    if (I.index != c.index || I.h != h)
    {
        I = Item{};
        I.index = c.index;
        I.h = h;
        Game::logMsg("Put away: entity %d is carried by the game in the %s hand, goes to its place too", c.index, h == 0 ? "left" : "right");
    }
    const bool there = HandAtStashPlace(h, place);
    if (there && !I.at)
        StashPlaceHaptic(h, c.index);
    I.at = there;
    I.away = I.away || !there;
    const bool opened = there && !pressed[h];
    if (!opened && !(I.away && HandAtStashPlace(h, place, true) && ItemWanted(c.index)))
        return;
    I.put = true;
    I.ask = !opened;
    I.t = now;
    if (!opened && (h == 0) != bmvr::g_LeftHanded)   // as for the mod's: no magazine for the gun out of the same squeeze
        MagReload::g_SqueezeSpent.store(true, std::memory_order_relaxed);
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
    UpdateCarriedItem(pressed);
    const int held = SecondPropHand();
    if (S.held >= 0 && held < 0 && pressed[S.held])
        S.mute[S.held] = true;   // it slipped out: the press does nothing else
    S.held = held;
    if (held >= 0 && m_Game)
    {
        const Carried carried = CarriedNow();
        if (!pressed[held] && S.openT <= 0.0)
            S.openT = now;
        if (S.openT > 0.0 && now - S.openT < kFitAfterSec)
            use[held] = false;
        else if (S.openT > 0.0 || !(S.item ? bmvr::StashOn() : bmvr::g_PropEachHand) || m_OnGun)
        {
            Vector v{};
            const bool open = S.openT > 0.0;
            void* player = m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr;
            const int index = SecondNow().index;
            const bool put = open && S.item && HandAtStashPlace(held, ItemStashPlace(index));
            const bool swung = open && !put && SecondPropHandVelocity(v);
            v = v * ThrowSpeedScale();
            SecondCarryLetGo(player, swung ? &v : nullptr, put ? "put away" : open ? "grip opened" : "switched off");
            if (put)
                StashPutAway(held, index);
            S.held = -1;
            S.mute[held] = pressed[held];
            use[held] = false;
        }
        else if (S.item)
        {
            use[held] = false;   // never the game's own carry
            const int index = SecondNow().index;
            const StashPlace place = ItemStashPlace(index);
            const bool there = HandAtStashPlace(held, place);
            if (there && !S.atPlace)
                StashPlaceHaptic(held, index);
            S.atPlace = there;
            S.away = S.away || !there;
            // Brought there it goes in by itself, as a magazine into a gun (user 2026-12-26). Not one picked up right there, nor
            // one the player has no room for: those stay in the hand.
            if (S.away && HandAtStashPlace(held, place, true) && ItemWanted(index))
            {
                void* player = m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr;
                SecondCarryLetGo(player, nullptr, "put away by itself");
                StashPutAway(held, index);
                S.held = -1;
                S.mute[held] = true;
                // The grip is still closed, in the ammo pouch: no magazine for the gun out of the same squeeze.
                if ((held == 0) != bmvr::g_LeftHanded)
                    MagReload::g_SqueezeSpent.store(true, std::memory_order_relaxed);
            }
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

    // From hand to hand it stays an item (the game's own pickup took it: no pouch or chest after that, nor into the gun).
    for (int h = 0; h < 2; ++h)
        if (pressed[h] && !S.was[h] && !S.mute[h] && ItemInOtherHand(h))
        {
            const int index = SecondNow().index;
            SecondCarryLetGo(m_Game->m_EngineClient ? m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer()) : nullptr, nullptr,
                "to the other hand");
            S.held = -1;
            if (TakeItemInHand(h, index))
                use[h] = false;
            S.mute[1 - h] = pressed[1 - h];
            break;
        }

    UpdateHeldGun(use, pressed, S.was);
    if (m_StashPull || m_StashWait)
    {
        if (pressed[m_StashPullHand])
            use[m_StashPullHand] = false;
        else
            m_StashPull = m_StashWait = 0;   // let go before the magazine was there: it drops
    }
    for (int h = 0; h < 2; ++h)
        if (bmvr::StashOn() && pressed[h] && !S.was[h] && !S.mute[h] && m_Game && SecondPropHand() < 0 && StashOnUsePress(h))
            use[h] = false;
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
        S.item = false;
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
