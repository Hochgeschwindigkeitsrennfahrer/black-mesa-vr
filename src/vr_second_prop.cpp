// The hands' input for what they hold (the hold itself: VR::Carry*, vr_carry.cpp). Each hand has its own, a prop, a flare or
// an item on its way to its place on the body; what is in the other one makes no difference (user 2026-12-27; until then
// the game carried the first and the mod the second).
// Not here: props that want both hands (vr_heavy_props.cpp).
#include "vr_ammo_item.h"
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

    constexpr double kSqueezeSec = 0.3;                // trigger, then grip within this: one squeeze
    constexpr double kLookSec = 0.05;                  // what the open hand is at, this often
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

    // Under VR::m_ControllerMutex. All by hand, [0] left.
    struct Hands
    {
        bool was[2] = {}, had[2] = {};
        bool mute[2] = {};           // its press does nothing more until it is let go
        bool pull[2] = {};           // this press asked for a magazine: nothing else's until it is let go
        struct Slot
        {
            double openT = 0.0;      // its grip opened
            bool item = false;       // an item on its way to its place on the body (vr_pickup.cpp)
            bool atPlace = false;    // ... and there now
            bool away = false;       // ... was not there since it was taken
        } slot[2];
        // The hand's last places (tracking space) by the runtime's pose time, for its speed.
        struct Track
        {
            static constexpr int kN = 32;
            V3 at[kN];
            double t[kN] = {};
            int n = 0;
            double seen = 0.0;       // the last one came in
        } track[2];
    } S;
    vr::ETrackedControllerRole Role(int h) { return h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand; }
    void* PlayerOf(Game* game)
    {
        return game && game->m_EngineClient ? game->ServerEntityByIndex(game->m_EngineClient->GetLocalPlayer()) : nullptr;
    }
}

bool VR::HandMayTakeSecond(int h) const
{
    return bmvr::g_PropEachHand && HeldIn(1 - h).index && !HeldIn(h).index && !HeavyPropGripped() && !m_OnGun;
}

// Its controller's speed, world: not the player's walking or turning, nor the turn of the wrist.
bool VR::HandVelocity(int h, Vector& out) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const Hands::Track& T = S.track[h];
    double tm = 0.0, stt = 0.0;
    V3 xm, stx;
    int k = 0;
    for (; k < (std::min)(T.n, Hands::Track::kN); ++k)
    {
        const int i = (T.n - 1 - k) % Hands::Track::kN;
        if (T.t[(T.n - 1) % Hands::Track::kN] - T.t[i] > kFitSec || (k > 0 && T.t[(i + 1) % Hands::Track::kN] - T.t[i] > kMaxGapSec))
            break;
        tm += T.t[i];
        xm = xm + T.at[i];
    }
    if (k < 3 || Now() - T.seen > 0.1)
        return false;
    tm /= k;
    xm = xm * (1.f / k);
    for (int j = 0; j < k; ++j)
    {
        const int i = (T.n - 1 - j) % Hands::Track::kN;
        stt += (T.t[i] - tm) * (T.t[i] - tm);
        stx = stx + (T.at[i] - xm) * static_cast<float>(T.t[i] - tm);
    }
    if (stt <= 1e-9)
        return false;
    M34 none, one;
    one.Move(stx * static_cast<float>(1.0 / stt));
    const V3 v = HeavyToWorld(one).Origin() - HeavyToWorld(none).Origin();
    out = Vector(v.x, v.y, v.z);
    return std::isfinite(v.x + v.y + v.z);
}

void VR::NoteHandPose(int h, const Vector& trackingPos, int64_t poseTimeNs)
{
    Hands::Track& T = S.track[h];
    const double t = poseTimeNs > 0 ? static_cast<double>(poseTimeNs) * 1e-9 : Now();
    const int last = (T.n + Hands::Track::kN - 1) % Hands::Track::kN;
    const V3 p{ trackingPos.x, trackingPos.y, trackingPos.z };
    if (!std::isfinite(p.x + p.y + p.z) || (T.n > 0 && (t <= T.t[last] || (poseTimeNs <= 0 && Len(p - T.at[last]) <= 0.f))))
        return;   // the same pose again
    T.at[T.n % Hands::Track::kN] = p;
    T.t[T.n % Hands::Track::kN] = t;
    ++T.n;
    T.seen = Now();
}

bool VR::TakeItemInHand(int h, int index)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (HeldIn(h).index)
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
    if (!CarryTake(h == 0, index, false))
        return false;
    S.slot[h] = Hands::Slot{};
    S.slot[h].item = true;
    Buzz(bmvr::haptics::Ev::Pickup, Role(h));
    return true;
}

void VR::HeldFromGame(int h, int index)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    S.slot[h] = Hands::Slot{};
    S.slot[h].item = bmvr::HeldItemsOn() && ItemStashPlace(index) != StashPlace::None;
    ClearUseGrab();   // the press was for this
    if (HeavyPropGripped() != index)   // both hands: vr_heavy_props.cpp
        Buzz(bmvr::haptics::Ev::Pickup, Role(h));
}

// The giving hand's press does nothing more.
void VR::HeldSlotMoved(int to)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    S.slot[to] = S.slot[1 - to];
    S.slot[to].openT = 0.0;
    S.slot[1 - to] = Hands::Slot{};
    S.had[to] = true;
    S.had[1 - to] = false;
    S.mute[1 - to] = true;
}

int VR::HeldItemHand() const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    for (int h = 0; h < 2; ++h)
        if (S.slot[h].item && HeldIn(h).index)
            return h;
    return -1;
}

bool VR::ItemInOtherHand(int h) const
{
    M34 room;
    PropBox box;
    const InHands hands = HandsNow();
    return m_Game && bmvr::HeldItemsOn() && S.slot[1 - h].item && !m_OnGun && hands.by[1 - h] == InHands::By::Held && !hands.Full(h)
        && ((h == 0) != bmvr::g_LeftHanded || m_EmptyHands || !m_HasHeldWeapon)
        && HeavyHandRoom(h, room) && ServerPropBox(m_Game->ServerEntityByIndex(hands.index[1 - h]), box)
        && Gap(HeavyToWorld(room).Origin(), box) <= kGripReach;
}

// The gun in the hand wants a magazine, shell or rocket and the off hand holds one that was picked up: from here on it is one
// as from the pouch, wherever the hand is (user 2026-12-28: it stayed a prop until the hands were 35 cm apart). Its rounds go
// to the reserve, which the reload takes from.
bool VR::TakeHeldMagazineForGun(int weapon, int* rounds)
{
    AmmoItem::Def def;
    if (!AmmoItem::Of(weapon, def))
        return false;
    // The one just ejected first: taken at once this one ended its drawing, so it came up at the player instead of falling off
    // the gun (user 2026-12-28: from the right shoulder).
    if (EjectedMagOnItsWay())
        return false;
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const int h = bmvr::g_LeftHanded ? 1 : 0;
    if (!m_Game || !m_Game->m_EngineClient || !bmvr::HeldItemsOn() || !HeldIn(h).index || !S.slot[h].item || S.slot[h].openT > 0.0
        || !OffHandTrackingValid())
        return false;
    const int index = HeldIn(h).index;
    void* player = m_Game->ServerEntityByIndex(m_Game->m_EngineClient->GetLocalPlayer());
    void* mag = m_Game->ServerEntityByIndex(index);
    char cls[64];
    if (!player || !mag || std::strcmp(ServerItemClass(mag, cls), def.cls) != 0)
        return false;
    // An empty one goes into the hand and the gun as any other (user 2026-12-28), with nothing for the reserve.
    const bool empty = IsEmptyMagazine(index);
    if (empty && !rounds)
        return false;
    // One that was dropped: its own rounds, without the pickup's sound, also past a full reserve (this reload takes them out).
    const bool mapGun = StandInOf(mag) != nullptr;
    const int own = empty ? 0 : CreditDroppedMagazine(player, mag);
    const bool room = !empty && !own && ItemWanted(index);
    // A whole box of shells is not gone for the one that goes in.
    if (!empty && !own && !room && weapon == MagReload::kWeaponShotgun)
        return false;
    if (!room && !SendEntityInput(mag, "Kill", player) && !own)
        return false;
    // A rocket with a full reserve: this one goes in, not one of those, so one on top until the reload takes it.
    if (int type = -1, have = 0; weapon == MagReload::kWeaponRpg && !empty && !own && !room)
        if (void* gun = m_Game->ServerActiveWeapon(); gun && ServerDataMap::ReadAt(gun, Offsets::kServerWeapon_PrimaryAmmoType, type) && type >= 0 && type < 32
            && ServerDataMap::ReadAt(player, Offsets::kServerPlayer_Ammo + type * 4, have) && have > 0 && m_Game->WriteServerReserve(type, have + 1))
            Game::logMsg("Put away: rocket with a full reserve, %d -> %d", have, have + 1);
    float at[12];
    if (int shells = 0; PulledMagDrawn(index, at, shells))
    {
        std::lock_guard<std::mutex> drawn(m_GunMagLock);
        std::memcpy(m_MagTakenAt, at, sizeof(at));
        m_MagTaken.fetch_add(1, std::memory_order_release);
    }
    m_MagInGunMs.store(GetTickCount(), std::memory_order_relaxed);
    m_MagInGun.store(index, std::memory_order_release);
    CarryLetGo(player, h, nullptr, "for the gun");
    if (rounds)
        *rounds = empty ? 0 : own ? own : -1;
    if (room)
        StashPutAway(h, index);
    // One shell (or two) stays in the hand: heard, or the others seem lost (user 2026-12-30). With `room` and out of a gun
    // the map placed (StandInServerTick) the game's pickup plays it.
    else if (weapon == MagReload::kWeaponShotgun && !mapGun && own > (bmvr::g_ShotgunTwoShells ? 2 : 1))
        m_Game->PlayUiSound("items/ammo_pickup.wav");
    S.had[h] = false;
    S.mute[h] = true;
    // This squeeze is the reload's: it read the grip as open while the hand held a prop.
    m_GripGrab[h] = false;
    m_OffGripSpent.store(false, std::memory_order_relaxed);
    Game::logMsg("Put away: %s %d is the reload's now%s", def.cls, index, empty ? ", empty" : own ? ", its own rounds" : room ? "" : " (reserve full)");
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
        CarryLetGo(player, 2, nullptr, pressed[h] ? "switched off" : "grip opened");
        return;
    }
    NoteHeldGunPull(gun);
    // The gun hand only without a weapon in it.
    const bool free = !HeldIn(other).index && !m_StashPull && !m_StashWait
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
        if (lit ? Gap(hand, box) <= kGripReach : HandTakesProp(h, index, PropAsk::Grip))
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
            && (off ? !TwoHandGripSqueezed() && !m_SupportNearGun.load(std::memory_order_acquire) && !MagReload::OffHandSqueezeIsGuns()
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

// One hand and what it holds: let go when it opens, thrown at the hand's speed, or put away at its place on the body.
void VR::UpdateHeldProp(int h, bool pressed)
{
    Hands::Slot& s = S.slot[h];
    const int index = HeldIn(h).index;
    if (HeavyPropGripped() == index)
    {
        s.openT = 0.0;
        return;   // both hands are on it: vr_heavy_props.cpp
    }
    const double now = Now();
    const bool flare = m_CarryThrowHand.load(std::memory_order_acquire) == (h == 0 ? 1 : 0);   // thrown as a grenade is
    if (!pressed && s.openT <= 0.0)
    {
        s.openT = now;
        if (flare)
            CarryThrowRelease();
    }
    const bool open = s.openT > 0.0;
    if (open && now - s.openT < kFitAfterSec)
        return;
    const StashPlace place = s.item && bmvr::HeldItemsOn() ? ItemStashPlace(index) : StashPlace::None;
    bool put = false, itself = false;
    if (open)
        put = place != StashPlace::None && HandAtStashPlace(h, place) && !IsEmptyMagazine(index);
    else if (place != StashPlace::None)
    {
        const bool there = HandAtStashPlace(h, place);
        if (there && !s.atPlace)
            StashPlaceHaptic(h, index);
        s.atPlace = there;
        s.away = s.away || !there;
        // Brought there it goes in by itself, as a magazine into a gun (user 2026-12-26). Not one picked up right there, nor
        // one the player has no room for: those stay in the hand.
        put = itself = s.away && HandAtStashPlace(h, place, true) && ItemWanted(index);
    }
    if (!open && !put && !m_OnGun && !(s.item && !bmvr::HeldItemsOn()))
        return;
    Vector v{};
    bool swung = false;
    if (open && !put)
    {
        // Ammo let go of next to the pouch: where the hand was, to tell a near miss from a drop.
        if (static int s_logs = 0; place == StashPlace::Pouch && s_logs < 40)
        {
            ++s_logs;
            float along = 0.f, lateral = 0.f, height = 0.f;
            ZoneCoords(h == 0 ? m_LeftControllerPosAbs : m_PhysicalRightPosAbs, along, lateral, height);
            Game::logMsg("Put away: entity %d let go outside the pouch, %s hand %.0f cm ahead, %.0f to the gun side, %.0f up from the eyes", index,
                h == 0 ? "left" : "right", along * 100.f, lateral * 100.f, height * 100.f);
        }
        swung = flare ? TryGetThrowVelocity(v, false) : HandVelocity(h, v);
        if (!flare)
            v = v * ThrowSpeedScale();
    }
    CarryLetGo(PlayerOf(m_Game), h, swung ? &v : nullptr, itself ? "put away by itself" : put ? "put away" : open ? "grip opened" : "switched off");
    if (put)
        StashPutAway(h, index);
    S.had[h] = false;
    S.mute[h] = pressed;
    // The grip is still closed, in the ammo pouch: no magazine for the gun out of the same squeeze.
    if (itself && (h == 0) != bmvr::g_LeftHanded)
        MagReload::g_SqueezeSpent.store(true, std::memory_order_relaxed);
}

// Alt-fire with empty hands: the game's own flat throw (CPlayerPickupController::Use on a fire press: an impulse by its mass).
void VR::ThrowHeldAhead()
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const Carried c = CarriedNow();
    Vector at{}, ahead{};
    QAngle turn{};
    PropBox box;
    if (!c.index || HeavyPropGripped() || !m_Game || !CarryHandPose(c.left, at, turn) || !ServerPropBox(m_Game->ServerEntityByIndex(c.index), box))
        return;
    QAngle::AngleVectors(turn, &ahead, nullptr, nullptr);
    const float kg = std::clamp(VrPhys::GetMass(box.phys), 0.5f, 15.f);
    ahead = ahead * (1000.f * (0.5f + (kg - 0.5f) / 14.5f * 3.5f) / kg);
    const int h = c.left ? 0 : 1;
    CarryLetGo(PlayerOf(m_Game), h, &ahead, "alt-fire");
    S.had[h] = false;
    S.mute[h] = true;
}

void VR::UpdateHeldProps(bool& leftUse, bool& rightUse)
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    bool use[2] = { leftUse, rightUse };
    const bool pressed[2] = { leftUse, rightUse };
    for (int h = 0; h < 2; ++h)
    {
        if (!pressed[h])
            S.mute[h] = S.pull[h] = false;
        const bool has = m_Game && HeldIn(h).index;
        if (S.had[h] && !has && pressed[h])
            S.mute[h] = true;   // it slipped out: the press does nothing else
        S.had[h] = has;
        if (has)
            UpdateHeldProp(h, pressed[h]);
    }
    auto fresh = [&](int h) { return pressed[h] && !S.was[h] && !S.mute[h] && m_Game && !HeldIn(h).index; };

    // From hand to hand it stays an item.
    for (int h = 0; h < 2; ++h)
        if (fresh(h) && ItemInOtherHand(h))
        {
            PhysicalCarryHandOver(h == 0);
            break;
        }

    UpdateHeldGun(use, pressed, S.was);
    if (m_StashPull || m_StashWait)
    {
        if (pressed[m_StashPullHand])
            use[m_StashPullHand] = false, S.pull[m_StashPullHand] = true;
        else
            m_StashPull = m_StashWait = 0;   // let go before the magazine was there: it drops
    }
    // Also while the server makes the magazine, with neither of the two set: the press counted as a new one then and took the
    // whole gun as well (2026-12-28, 2 of 4 runs).
    for (int h = 0; h < 2; ++h)
        if (S.pull[h] && !HeldIn(h).index)
            use[h] = false;
    for (int h = 0; h < 2; ++h)
        if (bmvr::StashOn() && use[h] && fresh(h) && StashOnUsePress(h))
        {
            use[h] = false;
            S.pull[h] = true;
        }
    // Something in the other hand: what this one has lit or points at, else that one, taken over.
    for (int h = 0; h < 2; ++h)
    {
        if (!use[h] || !fresh(h) || !HeldIn(1 - h).index || HeavyPropGripped())
            continue;
        const bool near_ = PhysicalCarryHandNear(h == 0), join = PropTakesSecondHand(h);
        const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
        int index = m_PickupTarget[s].load(std::memory_order_acquire);
        const bool item = index && !m_PickupTargetCarry[s].load(std::memory_order_relaxed);
        const bool lit = index != 0, litOnly = bmvr::PickupGrabOn() && bmvr::g_PickupCarryGlow;
        if (!lit && !litOnly)
            index = HandAimEntityIndex(h == 0, nullptr);   // else only what is lit (user 2026-12-27)
        PropBox box, other;
        M34 room;
        void* server = index > 0 ? m_Game->ServerEntityByIndex(index) : nullptr;
        if (!item && HandMayTakeSecond(h) && server && !CarryOwnsServerEntity(server) && index != m_PushGroundIndex
            && HandTakesProp(h, index, PropAsk::Second) && ServerPropBox(server, box) && HeavyHandRoom(h, room))
        {
            const V3 hand = HeavyToWorld(room).Origin();
            // At the prop in the other hand as well: that one is meant when it is clearly nearer (to join or take it over).
            const bool that = !litOnly && (join || near_) && ServerPropBox(m_Game->ServerEntityByIndex(HeldIn(1 - h).index), other)
                && Gap(hand, other) <= 0.6f * Gap(hand, box);
            if (!that && CarryTake(h == 0, index, true))
            {
                S.slot[h] = Hands::Slot{};
                use[h] = false;
                // A flare lights in its own Use, which this pickup goes without (CProp_Flare, server.dll).
                char cls[64];
                if (std::strcmp(ServerItemClass(server, cls), "prop_flare") == 0)
                    SendEntityInput(server, "TurnOn", PlayerOf(m_Game));
                Buzz(bmvr::haptics::Ev::Pickup, Role(h));
                continue;
            }
        }
        if (!lit && near_ && !join)
            PhysicalCarryHandOver(h == 0);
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
