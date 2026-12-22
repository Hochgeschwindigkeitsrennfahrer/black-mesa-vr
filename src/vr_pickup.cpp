// Picking items up by pointing (player row "Point to pick up items", off by default, asked by the setup wizard; user
// 2026-12-13, after HL2VR's hand item pickup, items only): a hand that can
// press Use (the off hand; the gun hand with empty hands) points at an ammo
// box, health kit, battery, grenade or weapon lying in reach; that item glows
// as the reload guides do (stylised hologram outline, vr_hands.cpp), and Use
// on that hand takes it. The take is the item's own touch, the one walking
// over it runs (CBasePickup::PickupTouch, offsets.h; the health kit an NPC
// drops: its ragdoll's touch), so the game decides as always: a full player
// leaves it lying (a short "no" buzz).
// Which entities are items: vr_prop_push.cpp's nearby scan (FindPickupTaker;
// the suit is left to the game's own pickup scene).
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
    using namespace ServerDataMap;

    constexpr float kReachMetres = 2.f;     // from the hand to the item's bounds (user 2026-12-13)
    constexpr float kTouchReach = 5.f;      // the hand this near the bounds: that item, whatever the aim
    // Carriable props: from the hand to the prop's bounds, inside the reach
    // the hand's Use already carries from (the game lets go of a carry that
    // starts far off its hold point; the physical carry pulls it to the palm).
    constexpr float kCarryReach = 48.f;
    constexpr int kInUse = 0x20;            // IN_USE
    constexpr float kRayRadius = 2.f;       // aim slack at the hand
    constexpr float kConeTan = 0.16f;       // + this per unit along the aim (~9 degrees)
    constexpr float kKeepLit = 1.25f;       // the lit item: this much more reach and cone before it goes off
    constexpr DWORD kRelightMs = 180;       // back within this of going off: no fade-in again
    constexpr DWORD kSuppressMs = 600;      // taken with Use: not lit again for this long
    constexpr int kEFL_KILLME = 1;          // m_iEFlags: removed at the end of the frame

    // Line of sight: world only (props and other items do not hide it).
    class WorldOnlyFilter : public CTraceFilter
    {
    public:
        WorldOnlyFilter() : CTraceFilter(nullptr, 0) {}
        bool ShouldHitEntity(IHandleEntity*, int) override { return false; }
        TraceType GetTraceType() const override { return TraceType::TRACE_WORLD_ONLY; }
    };

    uintptr_t ServerBase()
    {
        static uintptr_t s_server = 0;
        if (!s_server)
            s_server = reinterpret_cast<uintptr_t>(GetModuleHandleA("server.dll"));
        return s_server;
    }

    // The health kit ragdoll's touch reads its kit link where offsets.h says
    // (`8B 97 <hItem>` at the site); checked once.
    bool HealthKitRagdollLinkOk(uintptr_t touchFn)
    {
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        if (s_state == 0)
        {
            bool match = false;
            BMVR_TRY
            {
                const unsigned char* p = reinterpret_cast<const unsigned char*>(touchFn + Offsets::kCItem_HealthKitRagdoll_hItemSite);
                std::int32_t field = 0;
                std::memcpy(&field, p + 2, sizeof(field));
                match = p[0] == 0x8B && p[1] == 0x97 && field == Offsets::kCItem_HealthKitRagdoll_hItem;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            s_state = match ? 1 : -1;
            Game::logMsg("Pickup by pointing: dropped health kits %s", match ? "ok" : "off (ragdoll touch bytes differ)");
            if (!match)
                Game::noteMissingOffset("health kit ragdoll link (pickup by pointing)");
        }
        return s_state == 1;
    }
}

float VR::PickupReach() const
{
    return kReachMetres * (m_VRScale > 1.f ? m_VRScale : 39.37f);
}

bool VR::FindPickupTaker(void* server, int touchOff, PickupTaker& out) const
{
    out = PickupTaker{};
    const uintptr_t base = ServerBase();
    if (!base || !server || touchOff <= 0 || !m_Game)
        return false;
    const uintptr_t pickupTouch = base + Offsets::kCBasePickup_PickupTouch_Server;
    uintptr_t touch = 0;
    if (ReadAt(server, touchOff, touch) && touch == pickupTouch)
    {
        out.fn = pickupTouch;
        out.self = out.item = server;
        return true;
    }
    // The health kit an NPC drops: a ragdoll whose touch (its vtable slot)
    // gives the player to the hidden kit it links.
    const uintptr_t ragdollTouch = base + Offsets::kCItem_HealthKitRagdoll_Touch_Server;
    uintptr_t slot = 0;
    BMVR_TRY
    {
        const uintptr_t* vt = *static_cast<uintptr_t* const*>(server);
        slot = vt ? vt[Offsets::kCItem_HealthKitRagdoll_TouchSlot / 4] : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { slot = 0; }
    if (slot != ragdollTouch || !HealthKitRagdollLinkOk(ragdollTouch))
        return false;
    // The kit: a CBasePickup (what the touch casts it to; its own touch is
    // cleared while the ragdoll stands in for it, user 2026-12-13: the kit
    // at the start of Blast Pit never lit).
    std::uint32_t link = 0xFFFFFFFFu;
    void* kit = nullptr;
    const void* kitMap = nullptr;
    const char* why = nullptr;
    if (!ReadAt(server, Offsets::kCItem_HealthKitRagdoll_hItem, link) || link == 0xFFFFFFFFu)
        why = "no kit linked";
    else if (!(kit = m_Game->ServerEntityByIndex(static_cast<int>(link & Offsets::kEHandleEntryMask))) || kit == server)
        why = "linked kit gone";
    else if (!(kitMap = DataMapOf(kit)) || !DataMapChainHas(kitMap, "CBasePickup"))
        why = "linked entity is no item";
    if (why)
    {
        static int s_logs;
        static std::uint32_t s_lastLink = 0;
        if (link != s_lastLink && s_logs < 10)
        {
            ++s_logs;
            s_lastLink = link;
            const char* cls = kitMap ? DataMapClass(kitMap) : nullptr;
            Game::logMsg("Pickup by pointing: dropped health kit skipped (%s; link 0x%08X, class %s)", why, link,
                cls ? cls : "?");
        }
        return false;
    }
    out.fn = ragdollTouch;
    out.self = server;
    out.item = kit;
    return true;
}

void VR::UpdatePickupTargets(const Vector& body)
{
    const float reach = PickupReach();
    const DWORD now = GetTickCount() ? GetTickCount() : 1;
    const int suppressIndex = m_PickupSuppressIndex.load(std::memory_order_relaxed);
    const DWORD suppressMs = m_PickupSuppressMs.load(std::memory_order_relaxed);
    Vector pos[2]{};
    QAngle ang[2]{};
    bool valid[2]{};
    bool eligible[2]{};
    bool carryOk = !CarriedPropClientEntity();   // nothing carried: a prop may be lit
    const bool base = bmvr::g_PickupPointing && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && !m_LadderActive.load(std::memory_order_relaxed) && body.LengthSqr() > 1.f && !m_PickupCands.empty();
    const bool satchel = SatchelHandsActive();
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        // [0] the off hand (Use on its trigger), [1] the gun hand (Use only
        // with empty hands), as UpdateUseGrab's left / right Use.
        for (int s = 0; s < 2; ++s)
        {
            const bool physLeft = (s == 0) != bmvr::g_LeftHanded;
            valid[s] = physLeft ? m_LeftControllerTrackingValid : m_PhysicalRightTrackingValid;
            if (valid[s])
            {
                pos[s] = ControllerTrackingToWorld(body, physLeft ? m_LeftControllerPosAbs : m_PhysicalRightPosAbs);
                ang[s] = physLeft ? m_LeftControllerAngAbs : m_PhysicalRightAngAbs;
            }
        }
        const bool holding = m_GrabLatched;
        carryOk = carryOk && !holding && !m_GrabUseEntityHeld;
        eligible[0] = base && valid[0] && !m_TwoHandActive && !satchel && !(holding && m_GrabHandLeft);
        eligible[1] = base && valid[1] && (m_EmptyHands || !m_HasHeldWeapon) && !(holding && !m_GrabHandLeft);
    }
    int target[2]{};
    bool carry[2]{};
    float nearness[2]{};
    WorldOnlyFilter world;
    for (int s = 0; s < 2; ++s)
    {
        if (!eligible[s])
            continue;
        Vector f{};
        QAngle::AngleVectors(ang[s], &f, nullptr, nullptr);
        if (VectorNormalize(f) < 0.01f)
            continue;
        const int prev = m_PickupTarget[s].load(std::memory_order_relaxed);
        struct Scored
        {
            const PickupCand* c;
            float score, dist;
        };
        Scored best[8];
        int nb = 0;
        for (const PickupCand& c : m_PickupCands)
        {
            if (c.carry && !carryOk)
                continue;
            if (c.index == suppressIndex && now - suppressMs < kSuppressMs)
                continue;   // just taken with Use
            // The one already lit stays lit a little past the edge of the reach
            // and the cone (user 2026-12-13: at the edge it went off and on,
            // fading in each time: it pulsed).
            const bool lit = c.index == prev;
            const Vector d = c.centre - pos[s];
            const float dist = d.Length();
            if (dist > ((c.carry ? kCarryReach : reach) + c.radius) * (lit ? kKeepLit : 1.f))
                continue;
            const float along = d.Dot(f);
            const float perp = (d - f * along).Length();
            const bool touch = dist < c.radius + kTouchReach;
            const float allowed = (c.radius + kRayRadius + std::max(along, 0.f) * kConeTan) * (lit ? kKeepLit : 1.f);
            if (!touch && (along < 0.f || perp > allowed))
                continue;
            float score = touch ? dist * 0.01f : perp / allowed + dist / reach * 0.5f;
            if (c.index == prev)
                score *= 0.7f;   // keep the item already lit against a neighbour
            const Scored sc{ &c, score, dist };
            if (nb < 8)
                best[nb++] = sc;
            else
            {
                Scored* worst = std::max_element(best, best + nb, [](const Scored& a, const Scored& b) { return a.score < b.score; });
                if (sc.score < worst->score)
                    *worst = sc;
            }
        }
        std::sort(best, best + nb, [](const Scored& a, const Scored& b) { return a.score < b.score; });
        // The best one the hand can see (no wall between): at most three traces.
        for (int i = 0; i < nb && i < 3; ++i)
        {
            const PickupCand& c = *best[i].c;
            Ray_t ray;
            ray.Init(pos[s], c.centre);
            CGameTrace tr{};
            tr.fraction = 1.f;
            m_Game->m_EngineTrace->TraceRay(ray, MASK_SHOT_HULL, &world, &tr);
            if (!tr.startsolid && tr.fraction < 1.f && (1.f - tr.fraction) * best[i].dist > c.radius + 1.f)
                continue;
            target[s] = c.index;
            carry[s] = c.carry;
            nearness[s] = std::clamp(1.f - std::max(best[i].dist - c.radius, 0.f) / (c.carry ? kCarryReach : reach), 0.f, 1.f);
            break;
        }
    }
    // One item lit once: both hands on it = the off hand's.
    if (target[0] && target[0] == target[1])
        target[1] = 0;

    PickupGlow glow[2];
    for (int s = 0; s < 2; ++s)
    {
        m_PickupTargetCarry[s].store(target[s] && carry[s], std::memory_order_relaxed);
        m_PickupTarget[s].store(target[s], std::memory_order_release);
        if (!target[s])
            continue;
        const PickupCand* c = nullptr;
        for (const PickupCand& k : m_PickupCands)
            if (k.index == target[s])
                c = &k;
        if (!c)
            continue;
        PickupGlow& g = glow[s];
        const char* mdl = m_Game->GetEntityModelName(static_cast<C_BaseEntity*>(const_cast<void*>(c->client)));
        Vector o{};
        QAngle a{};
        float scale = 1.f;
        if (!mdl || !mdl[0] || std::strlen(mdl) >= sizeof(g.model)
            || !ReadAt(c->client, Offsets::kCBaseEntity_AbsOrigin, o) || !ReadAt(c->client, Offsets::kCBaseEntity_AbsAngles, a))
            continue;
        if (!ReadAt(c->client, Offsets::kC_BaseAnimating_ModelScale, scale) || !(scale > 0.05f && scale < 20.f))
            scale = 1.f;
        Vector fw, rt, up;
        QAngle::AngleVectors(a, &fw, &rt, &up);
        // Model to world, rows: columns forward, left, up (AngleMatrix), origin.
        const float m[12] = { fw.x * scale, -rt.x * scale, up.x * scale, o.x,
                              fw.y * scale, -rt.y * scale, up.y * scale, o.y,
                              fw.z * scale, -rt.z * scale, up.z * scale, o.z };
        std::memcpy(g.world, m, sizeof(m));
        // The bones as the game draws it (user 2026-12-13: the grenade's
        // outline was off; a dropped health kit is a limp ragdoll).
        static float s_bones[Offsets::kMaxStudioBones][12];
        static_assert(PickupGlow::kBones <= Offsets::kMaxStudioBones, "glow bones");
        if (m_Game->ClientSetupBones(c->client, s_bones))
        {
            std::memcpy(g.bone, s_bones, sizeof(g.bone));
            g.bones = PickupGlow::kBones;
        }
        std::snprintf(g.model, sizeof(g.model), "%s", mdl);
        g.active = true;
        g.index = target[s];
        g.nearness = nearness[s];
        g.carry = carry[s];
    }
    std::lock_guard<std::mutex> lock(m_PickupMutex);
    for (int s = 0; s < 2; ++s)
    {
        PickupGlow& cur = m_PickupGlow[s];
        if (glow[s].active)
        {
            // The same item back within its fade-out: still at full (no new fade-in).
            const bool same = cur.index == glow[s].index && (cur.active || (cur.offMs && now - cur.offMs < kRelightMs));
            glow[s].sinceMs = same ? (cur.active ? cur.sinceMs : now - kRelightMs) : now;
            glow[s].offMs = 0;
            cur = glow[s];
        }
        else if (cur.active)
        {
            // Items fade out where they were (the draw), for a moment; props
            // go at once (no fade, user 2026-12-18).
            cur.active = false;
            cur.offMs = cur.carry ? 0 : now;
        }
    }
    static int s_last[2] = { -1, -1 };
    static int s_logs;
    for (int s = 0; s < 2; ++s)
        if (target[s] != s_last[s])
        {
            s_last[s] = target[s];
            if (target[s] && s_logs < 60)
            {
                ++s_logs;
                Game::logMsg("Pickup target (%s hand): entity %d %s%s, nearness %.2f", s == 0 ? "off" : "gun", target[s],
                    glow[s].model, carry[s] ? " (carry)" : "", nearness[s]);
            }
        }
}

bool VR::PickupGlowForDraw(PickupGlow out[2]) const
{
    std::lock_guard<std::mutex> lock(m_PickupMutex);
    out[0] = m_PickupGlow[0];
    out[1] = m_PickupGlow[1];
    return out[0].active || out[1].active || out[0].offMs || out[1].offMs;
}

void VR::EndPickupGlowNow(int hand)
{
    if (hand < 0 || hand > 1)
        return;
    std::lock_guard<std::mutex> lock(m_PickupMutex);
    m_PickupGlow[hand].active = false;
    m_PickupGlow[hand].offMs = 0;
}

bool VR::PickupOnUsePress(bool left)
{
    if (!bmvr::g_PickupPointing)
        return false;
    const int s = left ? 0 : 1;
    const int index = m_PickupTarget[s].load(std::memory_order_acquire);
    if (!index)
        return false;
    m_PickupSuppressIndex.store(index, std::memory_order_relaxed);
    m_PickupSuppressMs.store(GetTickCount(), std::memory_order_relaxed);
    EndPickupGlowNow(s);
    if (m_PickupTargetCarry[s].load(std::memory_order_relaxed))
    {
        // A prop: the press stays the game's Use (its carry, its latch and
        // release); the server Uses this prop on it (PointedCarryBegin).
        m_CarryRequestIndex.store(index, std::memory_order_relaxed);
        m_CarryRequestMs.store(GetTickCount(), std::memory_order_relaxed);
        m_CarryRequestSeq.fetch_add(1, std::memory_order_acq_rel);
        static int s_logs;
        if (s_logs++ < 40)
            Game::logMsg("Pickup by pointing: Use pressed on the lit prop (entity %d, %s hand)", index, left ? "off" : "gun");
        return false;
    }
    m_PickupRequestIndex.store(index, std::memory_order_relaxed);
    m_PickupRequestLeft.store(left, std::memory_order_relaxed);
    m_PickupRequestSeq.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

void VR::PickupServerTick(void* player)
{
    const uint32_t seq = m_PickupRequestSeq.load(std::memory_order_acquire);
    if (seq == m_PickupDoneSeq)
        return;
    m_PickupDoneSeq = seq;
    const int index = m_PickupRequestIndex.load(std::memory_order_relaxed);
    const bool left = m_PickupRequestLeft.load(std::memory_order_relaxed);
    if (!player || !m_Game || index <= 0)
        return;
    void* ent = m_Game->ServerEntityByIndex(index);
    const void* entMap = ent ? DataMapOf(ent) : nullptr;
    const int touchOff = entMap ? FindField(entMap, "m_pfnTouch", kFieldFunction) : -1;
    PickupTaker taker;
    if (!FindPickupTaker(ent, touchOff, taker))
    {
        static int s_skip;
        if (s_skip++ < 10)
            Game::logMsg("Pickup by pointing: entity %d is no item now: skipped", index);
        return;
    }
    // Taken or not: the item's own state (the kit, for a dropped one).
    void* item = taker.item;
    const void* map = DataMapOf(item);
    const int itemTouchOff = map ? FindField(map, "m_pfnTouch", kFieldFunction) : -1;
    const int eflagsOff = map ? FindField(map, "m_iEFlags", kFieldInteger) : -1;
    const int effectsOff = map ? FindField(map, "m_fEffects", kFieldInteger) : -1;
    uintptr_t touch = 0;   // PickupTouch (FindPickupTaker checked it)
    ReadAt(item, itemTouchOff, touch);
    using Fn = void(__thiscall*)(void*, void*);
    bool called = false;
    BMVR_TRY
    {
        reinterpret_cast<Fn>(taker.fn)(taker.self, player);
        called = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { called = false; }
    // Taken: removed (single player), or hidden for a respawn (touch cleared).
    int eflags = 0, effects = 0;
    uintptr_t after = 0;
    const bool removed = eflagsOff > 0 && ReadAt(item, eflagsOff, eflags) && (eflags & kEFL_KILLME);
    const bool hidden = (touch && itemTouchOff > 0 && ReadAt(item, itemTouchOff, after) && after != touch)
        || (effectsOff > 0 && ReadAt(item, effectsOff, effects) && (effects & Offsets::kEF_NODRAW));
    const bool taken = called && (removed || hidden);
    const bool physLeft = left != bmvr::g_LeftHanded;
    const vr::ETrackedControllerRole role = physLeft ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
    if (taken)
        Buzz(bmvr::haptics::Ev::Pickup, role);
    else
        Buzz(bmvr::haptics::Ev::PickupMiss, role);
    static int s_logs;
    if (s_logs++ < 80)
    {
        const char* cls = nullptr;
        const int clsOff = map ? FindField(map, "m_iClassname", kFieldString) : -1;
        ReadAt(item, clsOff, cls);
        char name[64]{};
        BMVR_TRY { std::snprintf(name, sizeof(name), "%s", cls ? cls : "?"); }
        __except (EXCEPTION_EXECUTE_HANDLER) { name[0] = 0; }
        Game::logMsg("Pickup by pointing (%s hand): entity %d %s %s%s", left ? "off" : "gun", index, name,
            !called ? "touch faulted" : taken ? "taken" : "left lying (not needed)",
            eflagsOff <= 0 ? " [no m_iEFlags field]" : "");
    }
}

bool VR::ServerUseCaps(void* serverEnt, int& caps)
{
    caps = 0;
    if (!serverEnt || !BMVR_OFFSET_OK(kServerEntity_ObjectCapsVtOff))
        return false;
    using Fn = int(__thiscall*)(void*);
    bool ok = false;
    BMVR_TRY
    {
        const uintptr_t* vt = *static_cast<uintptr_t* const*>(serverEnt);
        caps = reinterpret_cast<Fn>(vt[Offsets::kServerEntity_ObjectCapsVtOff / 4])(serverEnt);
        ok = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { caps = 0; ok = false; }
    return ok;
}

void* VR::PointedCarryBegin(void* player, int& pressedOff, int& pressed)
{
    pressedOff = -1;
    pressed = 0;
    const uint32_t seq = m_CarryRequestSeq.load(std::memory_order_acquire);
    if (!player || !m_Game || seq == m_CarryDoneSeq)
        return nullptr;
    // The request waits for the press to reach the server (a tick or two),
    // not longer.
    static int s_logs;
    auto skip = [&](const char* why) -> void* {
        m_CarryDoneSeq = seq;
        if (s_logs++ < 40)
            Game::logMsg("Pickup by pointing: Use on the lit prop (entity %d) skipped: %s",
                m_CarryRequestIndex.load(std::memory_order_relaxed), why);
        return nullptr;
    };
    if (GetTickCount() - m_CarryRequestMs.load(std::memory_order_relaxed) > 300)
        return skip("no Use press reached PlayerUse within 300 ms");
    const void* map = DataMapOf(player);
    static const void* s_map = nullptr;
    static int s_pressedOff = -1, s_useOff = -1;
    if (map && map != s_map)
    {
        s_map = map;
        s_pressedOff = FindField(map, "m_afButtonPressed", kFieldInteger);
        s_useOff = FindField(map, "m_hUseEntity", kFieldEHandle);
    }
    int now = 0;
    if (!map || s_pressedOff <= 0 || !ReadAt(player, s_pressedOff, now) || !(now & kInUse))
        return nullptr;   // not the press tick yet
    // Something held already: the press is the game's (it lets go).
    uint32_t useH = 0xFFFFFFFFu;
    if (s_useOff > 0 && ReadAt(player, s_useOff, useH) && useH != 0 && useH != 0xFFFFFFFFu)
        return skip("something held");
    const int index = m_CarryRequestIndex.load(std::memory_order_relaxed);
    void* prop = index > 0 ? m_Game->ServerEntityByIndex(index) : nullptr;
    int caps = 0;
    if (!prop || prop == player || !ServerUseCaps(prop, caps) || !(caps & kUseCapsCarry) || (caps & 0x40))
        return skip("prop gone or no longer usable");
    if (!WriteAt(player, s_pressedOff, now & ~kInUse))
        return skip("press not writable");
    m_CarryDoneSeq = seq;
    pressedOff = s_pressedOff;
    pressed = now;
    return prop;
}

void VR::PointedCarryEnd(void* player, int pressedOff, int pressed, void* prop, bool used)
{
    // Used: the press stays spent, as the game's PlayerUse leaves it after a Use
    // (`and [edi+0xADC], ~0x20` at server+0x47939B), so nothing else this tick
    // takes it as a new press (a carry's own Use would drop the prop again).
    if (player && pressedOff > 0)
        WriteAt(player, pressedOff, used ? (pressed & ~kInUse) : pressed);
    static int s_logs;
    if (prop && s_logs++ < 40)
        Game::logMsg("Pickup by pointing: Use on the lit prop (entity %p) %s", prop, used ? "sent" : "faulted");
}
