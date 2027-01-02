// Picking items up by hand (player row "Picking up items", asked by the setup wizard; user 2026-12-13, after HL2VR's
// hand item pickup, items only): a hand that can press Use (the off hand; the gun hand with empty hands) points at an
// ammo box, health kit, battery, grenade or weapon lying in reach; that item glows as the reload guides do (stylised
// hologram outline, vr_hands.cpp), and Use makes it fly to that hand (user 2026-12-23), where it is taken. The take is
// the item's own touch, the one walking over it runs (CBasePickup::PickupTouch, offsets.h; for a gun or grenade a soldier
// drops CBaseCombatWeapon::DefaultTouch; the health kit an NPC
// drops: its ragdoll's touch), so the game decides as always. What it would leave lying (full health, full ammo)
// does not glow. With "By hand" walking over an item does not take it (BlockWalkOverPickup).
// Which entities are items: vr_prop_push.cpp's nearby scan (FindPickupTaker;
// the suit is left to the game's own pickup scene).
#include "bmvr_prof.h"
#include "vr_ammo_item.h"
#include "vr_dropped_gun.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vr_heavy_props.h"
#include "vr_ladder_rungs.h"
#include "vr_prop_grip_game.h"
#include "vr_phys.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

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
    constexpr float kInsideSlack = 1.f;     // an item's centre this far out of a prop's box still lies in it
    constexpr float kAimedItemFirst = 10.f; // off the score of an item the aim line hits: before everything the hand only is near
    constexpr float kAimedKeep = 1.5f;      // ... once lit: this much further beside it (~4 cm)
    constexpr float kAimedKeepTan = 0.035f; // + this per unit along the aim (~2 degrees)
    constexpr float kKeepLit = 1.1f;        // the lit item: this much more reach and cone before it goes off
    constexpr DWORD kRelightMs = 180;       // back within this of going off: no fade-in again
    constexpr DWORD kDroppedMs = 1000;      // a prop let go: no glow for this long, and none until it lies still
    constexpr DWORD kStillMs = 250;         // lies still: for this long
    constexpr float kStillSpeed = 8.f;      // ... slower than this (units/s)
    constexpr DWORD kSuppressMs = 600;      // taken with Use: not lit again for this long
    constexpr int kEFL_KILLME = 1;          // m_iEFlags: removed at the end of the frame

    // The flight to the hand.
    constexpr double kFlyMinMs = 130.0, kFlyMsPerMetre = 90.0, kFlyMaxMs = 340.0;
    constexpr double kFlyWaitMs = 400.0;    // at the hand: for the server's answer
    constexpr float kFlyArc = 0.14f;        // rises by this much of the way
    constexpr float kFlyTurnDeg = 200.f;
    constexpr float kFlyEndScale = 0.3f;    // in the palm

    std::atomic<int> g_LastLit[2]{};        // per role: what it had lit last, and when
    std::atomic<DWORD> g_LastLitMs[2]{};
    std::atomic<bool> g_LastLitCarry[2]{};
    constexpr DWORD kLitGraceMs = 250;      // a prop lit until just before the press: the squeeze moved the aim

    // A door made of a model: a room door (prop_door_rotating), or a model that hangs on a brush door (Gordon's locker:
    // the battery behind it lit with the door shut, user 2026-12-28).
    bool IsModelDoor(Game* game, const void* handleEntity)
    {
        std::uint32_t h = 0xFFFFFFFFu;
        BMVR_TRY
        {
            using tGetRefEHandle = const std::uint32_t*(__thiscall*)(const void*);
            if (const std::uint32_t* p = reinterpret_cast<tGetRefEHandle>((*static_cast<void** const*>(handleEntity))[2])(handleEntity))   // IHandleEntity
                h = *p;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        if ((h & 0xFFFFE000u) == 0x40000000u)   // a static prop: the rest is its place in the map's lump, no entity
            return false;
        const int index = static_cast<int>(h & Offsets::kEHandleEntryMask);
        void* server = h != 0xFFFFFFFFu && index > 0 ? game->ServerEntityByIndex(index) : nullptr;
        if (!server)
            return false;
        static struct { int index = 0; const void* server = nullptr; DWORD ms = 0; bool door = false; } s_known[16];   // game thread
        auto& k = s_known[index % 16];
        const DWORD now = GetTickCount();
        if (k.index == index && k.server == server && now - k.ms < 1000)
            return k.door;
        bool door = false;
        const void* ent = server;
        for (int up = 0; ent && up < 4 && !door; ++up)   // itself, then what it hangs on
        {
            const void* map = DataMapOf(const_cast<void*>(ent));
            door = map && (DataMapChainHas(map, "CBasePropDoor") || DataMapChainHas(map, "CBaseDoor"));
            std::uint32_t parent = 0xFFFFFFFFu;
            if (door || !map || !ReadAt(const_cast<void*>(ent), FindField(map, "m_hMoveParent", kFieldEHandle), parent) || parent == 0xFFFFFFFFu || !parent)
                break;
            ent = game->ServerEntityByIndex(static_cast<int>(parent & Offsets::kEHandleEntryMask));
        }
        k.index = index;
        k.server = server;
        k.ms = now;
        k.door = door;
        return door;
    }

    // The static props whose collision a thing lies in. Open racks, trunks, crates and rocks often have one closed shape,
    // and it hid their own guns and ammo (user 2026-12-30, .357 rack on bm_c2a5g). 220 pickups in the stock maps lie in
    // one, and the drawn model hides none of them (tools/blocked_pickups.py).
    struct PropsAround
    {
        int props[8]; int n = 0;
        bool Has(int prop) const { return std::find(props, props + n, prop) != props + n; }

        PropsAround(Game* game, const Vector& at)
        {
            // Asked about every prop near the point (only = -1: takes none, notes them), then each by itself.
            class Near : public CTraceFilter
            {
            public:
                Near() : CTraceFilter(nullptr, 0) {}
                TraceType GetTraceType() const override { return TraceType::TRACE_EVERYTHING_FILTER_PROPS; }
                bool ShouldHitEntity(IHandleEntity* e, int) override
                {
                    const int prop = bmvr::staticprops::IndexOf(e);
                    if (only < 0 && prop >= 0 && n < 8 && std::find(seen, seen + n, prop) == seen + n)
                        seen[n++] = prop;
                    return prop >= 0 && prop == only;
                }
                int seen[8]; int n = 0, only = -1;
            } filter;
            Ray_t ray;
            ray.Init(at, at + Vector(0.f, 0.f, 0.1f));
            CGameTrace tr{};
            game->m_EngineTrace->TraceRay(ray, MASK_SHOT_HULL, &filter, &tr);
            if (tr.startsolid)   // in the world itself
                return;
            for (int i = 0; i < filter.n; ++i)
            {
                filter.only = filter.seen[i];
                CGameTrace in{};
                in.fraction = 1.f;
                game->m_EngineTrace->TraceRay(ray, MASK_SHOT_HULL, &filter, &in);
                if (in.startsolid)
                    props[n++] = filter.only;
            }
        }
    };

    // Line of sight: the world and its brush entities (doors, glass, crates of brushes; user 2026-12-23: items glowed
    // behind them). Other props and items do not hide it.
    class SightFilter : public CTraceFilter
    {
    public:
        explicit SightFilter(Game* game, const PropsAround* open = nullptr) : CTraceFilter(nullptr, 0), m_Game(game), m_Open(open) {}
        // The engine asks about static props only with this type; without it they all hide what is behind them.
        TraceType GetTraceType() const override { return TraceType::TRACE_EVERYTHING_FILTER_PROPS; }
        bool ShouldHitEntity(IHandleEntity* e, int) override
        {
            if (const int prop = bmvr::staticprops::IndexOf(e); prop >= 0)
                return !bmvr::staticprops::IsMisplaced(e) && !(m_Open && m_Open->Has(prop));
            const char* m = e ? m_Game->GetEntityModelName(reinterpret_cast<C_BaseEntity*>(e)) : nullptr;
            return m && m[0] == '*';
        }
    private:
        Game* m_Game;
        const PropsAround* m_Open;
    };

    // Doors made of a model, asked of the server: with the client's trace the locker still did not hide its battery
    // (headset, 2026-12-28), while the server held the battery back at the door.
    class ModelDoorFilter : public CTraceFilter
    {
    public:
        explicit ModelDoorFilter(Game* game) : CTraceFilter(nullptr, 0), m_Game(game) {}
        TraceType GetTraceType() const override { return TraceType::TRACE_ENTITIES_ONLY; }
        bool ShouldHitEntity(IHandleEntity* e, int) override { return e && IsModelDoor(m_Game, e); }
    private:
        Game* m_Game;
    };

    // What the server has between a hand and the item it lights: a door named here is one the sight check misses.
    void LogBetween(Game* game, const Vector& from, int item)
    {
        class AllBut : public CTraceFilter
        {
        public:
            AllBut(const void* a, const void* b) : CTraceFilter(nullptr, 0), m_A(a), m_B(b) {}
            bool ShouldHitEntity(IHandleEntity* e, int) override { return e && static_cast<const void*>(e) != m_A && static_cast<const void*>(e) != m_B; }
        private:
            const void* m_A; const void* m_B;
        };
        void* ent = game->ServerEntityByIndex(item);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        Vector at{};
        if (!game->m_EngineTraceServer || !map || !ReadAt(ent, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), at))
            return;
        AllBut filter(ent, game->ServerEntityByIndex(1));
        Ray_t ray;
        ray.Init(from, at + Vector(0.f, 0.f, 4.f));
        CGameTrace tr{};
        tr.fraction = 1.f;
        game->m_EngineTraceServer->TraceRay(ray, MASK_SHOT_HULL, &filter, &tr);
        if (tr.startsolid || tr.fraction < 1.f)
            Game::logMsg("Pickup target %d: the server has something between at %.0f%% of the way (start solid %d, model door %d), hand at (%.0f,%.0f,%.0f)", item,
                tr.fraction * 100.f, tr.startsolid ? 1 : 0, tr.m_pEnt && IsModelDoor(game, tr.m_pEnt) ? 1 : 0, from.x, from.y, from.z);
    }

    void TraceSight(Game* game, const Vector& from, const Vector& to, CGameTrace& tr, const PropsAround* open = nullptr)
    {
        SightFilter world(game, open);
        Ray_t ray;
        ray.Init(from, to);
        tr.fraction = 1.f;
        game->m_EngineTrace->TraceRay(ray, MASK_SHOT_HULL, &world, &tr);
        if (tr.startsolid || !game->m_EngineTraceServer)
            return;
        ModelDoorFilter doors(game);
        CGameTrace door{};
        door.fraction = 1.f;
        game->m_EngineTraceServer->TraceRay(ray, MASK_SHOT_HULL, &doors, &door);
        if (!door.startsolid && door.fraction < tr.fraction)
            tr = door;
    }

    // Where the hand looks from. A controller pushed through a wall or a shut vent is past it, though the glove is drawn
    // in front: it lit and took the items behind (player report 2026-12-25, battery in a duct of bm_c1a2a). So: as far as
    // the hand gets from the head. The real head, not the game's eye, which stays up when the player crouches for real;
    // that one only when the head is inside something (the ceiling of a duct).
    Vector SightStart(Game* game, const Vector& head, const Vector& hand)
    {
        Vector eye = head;
        for (int i = 0; i < 2; ++i)
        {
            CGameTrace tr{};
            TraceSight(game, eye, hand, tr);
            if (!tr.startsolid)
            {
                if (tr.fraction >= 1.f)
                    return hand;
                const Vector way = hand - eye;
                const float len = way.Length();
                return eye + way * std::max(tr.fraction - 1.f / std::max(len, 1.f), 0.f);   // 1 u short of it
            }
            if (i == 0 && !game->LocalPlayerEyePosition(eye))
                break;
        }
        return hand;
    }

    // A model door between the two points, or its frame: a locker's is one static prop, which hides nothing, and the line to
    // Gordon's battery went past the door's edge through it (headset, 2026-12-28). So the leaf counts a little wider.
    bool BehindModelDoor(Game* game, const Vector& from, const Vector& to)
    {
        constexpr float kFrame = 8.f;   // the frame beside the leaf, units
        if (!game->m_EngineTraceServer)
            return false;
        ModelDoorFilter doors(game);
        Ray_t ray;
        ray.Init(from, to, Vector(-kFrame, -kFrame, -kFrame), Vector(kFrame, kFrame, kFrame));
        CGameTrace tr{};
        tr.fraction = 1.f;
        game->m_EngineTraceServer->TraceRay(ray, MASK_SHOT_HULL, &doors, &tr);
        void* door = tr.startsolid || tr.fraction < 1.f ? static_cast<void*>(tr.m_pEnt) : nullptr;
        const void* map = door ? DataMapOf(door) : nullptr;
        int mins = -1, maxs = -1;
        if (map)
            ServerDataMap::FindCollisionBounds(map, mins, maxs);
        Vector origin{}, lo{}, hi{};
        QAngle ang{};
        if (!map || !ReadAt(door, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), origin)
            || !ReadAt(door, FindField(map, "m_angAbsRotation", kFieldVector), ang)
            || !ReadAt(door, mins, lo)
            || !ReadAt(door, maxs, hi))
            return false;
        const FingerFit::M34 in = PropWeight::Inverse(HeavyProps::Pose(origin, ang));
        const FingerFit::V3 a = in.Point({ from.x, from.y, from.z }), b = in.Point({ to.x, to.y, to.z });
        // Through the leaf, its thin way (level): from one side to the other, within the leaf and its frame.
        const bool thinX = hi.x - lo.x < hi.y - lo.y;
        const float mid = thinX ? 0.5f * (lo.x + hi.x) : 0.5f * (lo.y + hi.y);
        const float da = (thinX ? a.x : a.y) - mid, db = (thinX ? b.x : b.y) - mid;
        if (da * db >= 0.f)
            return false;
        const float t = da / (da - db);
        const float side = thinX ? a.y + (b.y - a.y) * t : a.x + (b.x - a.x) * t, up = a.z + (b.z - a.z) * t;
        return side > (thinX ? lo.y : lo.x) - kFrame && side < (thinX ? hi.y : hi.x) + kFrame && up > lo.z - kFrame && up < hi.z + kFrame;
    }

    // Whether the way from the hand to `to` is free up to the thing's own box (`box`), else to its ball of radius r. Not
    // the ball for a thing with a box: half a chair's diagonal reaches through the wall it stands at, and it lit on the
    // other side (user 2026-12-26, bm_c2a5a).
    bool Sees(Game* game, const Vector& from, const Vector& to, const VR::PropBox* box, const Vector& centre, float r)
    {
        CGameTrace tr{};
        TraceSight(game, from, to, tr);
        if (BehindModelDoor(game, from, to))
            return false;
        if (tr.startsolid || tr.fraction >= 1.f)
            return true;
        auto reached = [&] {
            const Vector hit = from + (to - from) * tr.fraction;
            return tr.fraction >= 1.f || (box ? HeavyProps::Gap({ hit.x, hit.y, hit.z }, *box) <= 1.f : (hit - centre).Length() <= r + 1.f);
        };
        if (reached())
            return true;
        if (!tr.hitbox)   // not a static prop
            return false;
        const PropsAround open(game, centre);
        if (!open.n)
            return false;
        tr = {};
        TraceSight(game, from, to, tr, &open);
        const bool seen = reached();
        static int s_prop = -1, s_logs = 0;
        if (seen && open.props[0] != s_prop && s_logs < 40)
        {
            s_prop = open.props[0];
            ++s_logs;
            Game::logMsg("Pickup sight: thing at (%.0f,%.0f,%.0f) lies inside prop %d's collision, which does not hide it", centre.x, centre.y, centre.z, s_prop);
        }
        return seen;
    }

    // The point of the box the hand points at: the nearest one to its aim line, beside the centre.
    Vector AimedPoint(const VR::PropBox& box, const Vector& hand, const Vector& aim, const Vector& centre)
    {
        const Vector at = hand + aim * std::max((centre - hand).Dot(aim), 0.f);
        const FingerFit::M34 m = HeavyProps::Pose(box.origin, box.angles);
        const FingerFit::V3 l = PropWeight::Inverse(m).Point({ at.x, at.y, at.z });
        const FingerFit::V3 q = m.Point({ std::clamp(l.x, box.mins.x, box.maxs.x), std::clamp(l.y, box.mins.y, box.maxs.y),
            std::clamp(l.z, box.mins.z, box.maxs.z) });
        return Vector(q.x, q.y, q.z);
    }

    // How far the aim line passes beside the box, 0 = it hits. The gap has one lowest point along a straight line.
    float AimGap(const VR::PropBox& box, const Vector& hand, const Vector& aim, float length)
    {
        auto gap = [&](float t) {
            const Vector p = hand + aim * t;
            return HeavyProps::Gap({ p.x, p.y, p.z }, box);
        };
        float a = 0.f, b = length;
        for (int i = 0; i < 16; ++i)
        {
            const float l = a + (b - a) / 3.f, r = b - (b - a) / 3.f;
            if (gap(l) <= gap(r))
                b = r;
            else
                a = l;
        }
        return gap((a + b) * 0.5f);
    }

    // How far along the aim line the box begins, 0 = the hand is in it, -1 = missed.
    float AimEntry(const VR::PropBox& box, const Vector& hand, const Vector& aim)
    {
        const FingerFit::M34 in = PropWeight::Inverse(HeavyProps::Pose(box.origin, box.angles));
        const Vector ahead = hand + aim;
        const FingerFit::V3 a = in.Point({ hand.x, hand.y, hand.z }), b = in.Point({ ahead.x, ahead.y, ahead.z });
        const float from[3] = { a.x, a.y, a.z }, way[3] = { b.x - a.x, b.y - a.y, b.z - a.z };
        const float lo[3] = { box.mins.x, box.mins.y, box.mins.z }, hi[3] = { box.maxs.x, box.maxs.y, box.maxs.z };
        float t0 = 0.f, t1 = 1e6f;
        for (int k = 0; k < 3; ++k)
        {
            if (std::fabs(way[k]) < 1e-6f)
            {
                if (from[k] < lo[k] || from[k] > hi[k])
                    return -1.f;
                continue;
            }
            const float u = (lo[k] - from[k]) / way[k], v = (hi[k] - from[k]) / way[k];
            t0 = std::max(t0, std::min(u, v));
            t1 = std::min(t1, std::max(u, v));
        }
        return t0 <= t1 ? t0 : -1.f;
    }

    int IntField(void* ent, const void* map, const char* name, int fallback)
    {
        int v = 0;
        return ReadAt(ent, map ? FindField(map, name, kFieldInteger) : -1, v) ? v : fallback;
    }

    // What a prop is seen as: itself, or for an unseen box of the map's own (model "*N") the model that hangs on it. A power
    // plug is a func_physbox with the plug as its child: it could be taken and never lit (user 2026-12-27, bm_c4a1a1).
    const void* SeenAs(Game* game, void* server, const void* client)
    {
        const char* own = game->GetEntityModelName(static_cast<C_BaseEntity*>(const_cast<void*>(client)));
        if (!own || own[0] != '*')
            return client;
        const void* map = DataMapOf(server);
        std::uint32_t h = 0xFFFFFFFFu;
        if (!map || !ReadAt(server, FindField(map, "m_hMoveChild", kFieldEHandle), h))
            return client;
        for (int n = 0; n < 16 && h != 0xFFFFFFFFu && h != 0; ++n)
        {
            const int index = static_cast<int>(h & Offsets::kEHandleEntryMask);
            void* child = game->ServerEntityByIndex(index);
            C_BaseEntity* drawn = child ? game->GetClientEntity(index) : nullptr;
            const char* mdl = drawn ? game->GetEntityModelName(drawn) : nullptr;
            const void* cm = child ? DataMapOf(child) : nullptr;
            if (mdl && std::strstr(mdl, ".mdl") && !(IntField(child, cm, "m_fEffects", 0) & Offsets::kEF_NODRAW))
                return drawn;
            if (!cm || !ReadAt(child, FindField(cm, "m_hMovePeer", kFieldEHandle), h))
                break;
        }
        return client;
    }

    // The cable an unseen box is the end of (0 = none), looked up again only now and then: it goes through all entities.
    int CableOf(Game* game, int index, void* server, const PropGrip::M34& prop, const PropGrip::V3& lo, const PropGrip::V3& hi)
    {
        static struct { int index = 0, cable = 0; void *server = nullptr, *cableServer = nullptr; DWORD ms = 0; } s_known[4];   // game thread
        static int s_next = 0;
        const DWORD now = GetTickCount();
        for (auto& k : s_known)
            if (k.index == index && k.server == server && now - k.ms < (k.cable ? 5000u : 1000u)
                && (!k.cable || game->ServerEntityByIndex(k.cable) == k.cableServer))
                return k.cable;
        auto* k = &s_known[s_next];
        for (auto& known : s_known)
            if (known.index == index)
                k = &known;
        if (k == &s_known[s_next])
            s_next = (s_next + 1) % 4;
        k->index = index;
        k->server = server;
        k->cable = PropGrip::CableIn(game, prop, lo, hi, nullptr);
        k->cableServer = k->cable ? game->ServerEntityByIndex(k->cable) : nullptr;
        k->ms = now;
        return k->cable;
    }

    double NowMs()
    {
        LARGE_INTEGER t{}, f{};
        QueryPerformanceCounter(&t);
        QueryPerformanceFrequency(&f);
        return f.QuadPart ? 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart) : 0.0;
    }

    // Where the call or jump at p goes, 0 when it is no E8 call.
    uintptr_t CallTarget(const unsigned char* p)
    {
        std::int32_t rel = 0;
        std::memcpy(&rel, p + 1, sizeof(rel));
        return p[0] == 0xE8 ? reinterpret_cast<uintptr_t>(p) + 5 + rel : 0;
    }

    // The player's room for ammo type `type`, as CBaseCombatCharacter::GiveAmmo works it out (player vtable +0x440,
    // offsets.h kServerPlayer_Ammo; stable 26768221 0xF9C10): the game rules' CanHaveAmmo(player, type) (`8B 0D
    // <g_pGameRules>` at +0x13, `mov eax,[eax+1A0h] / call eax` at +0x21), then GetAmmoDef() (call at +0x34) ->
    // MaxCarry(type) (call at +0x3B) minus [player + type * 4 + 0x708]. Its addresses are read out of that code, after
    // checking the bytes. -1 = not known.
    // most: MaxCarry(type) alone, 0 = not known.
    int AmmoRoom(void* player, int type, int* most = nullptr)
    {
        int room = -1;
        if (most)
            *most = 0;
        BMVR_TRY
        {
            const auto* fn = (*reinterpret_cast<const unsigned char* const* const*>(player))[0x440 / 4];
            static const unsigned char kRules[] = { 0x8B, 0x80, 0xA0, 0x01, 0x00, 0x00, 0xFF, 0xD0 };
            static const unsigned char kHave[] = { 0x2B, 0x9C, 0xB7, 0x08, 0x07, 0x00, 0x00 };   // sub ebx,[edi+esi*4+708h]
            const uintptr_t def = CallTarget(fn + 0x34), max = CallTarget(fn + 0x3B);
            if (type >= 0 && type < 32 && fn[0x13] == 0x8B && fn[0x14] == 0x0D && !std::memcmp(fn + 0x21, kRules, sizeof(kRules))
                && !std::memcmp(fn + 0x42, kHave, sizeof(kHave)) && def && max)
            {
                void* rules = **reinterpret_cast<void** const*>(fn + 0x15);
                using CanFn = bool(__thiscall*)(void*, void*, int);
                using DefFn = void*(__cdecl*)();
                using MaxFn = int(__thiscall*)(void*, int);
                if (most)
                    *most = reinterpret_cast<MaxFn>(max)(reinterpret_cast<DefFn>(def)(), type);
                if (rules && !reinterpret_cast<CanFn>((*static_cast<uintptr_t**>(rules))[0x1A0 / 4])(rules, player, type))
                    room = 0;
                else if (rules)
                    room = std::max(0, reinterpret_cast<MaxFn>(max)(reinterpret_cast<DefFn>(def)(), type)
                        - *reinterpret_cast<const int*>(static_cast<const char*>(player) + Offsets::kServerPlayer_Ammo + type * 4));
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { room = -1; }
        return room;
    }

    // Its class name ("" when unread). Not the datamap's: the items have none of their own, all say CBasePickup.
    const char* ClassName(void* ent, char (&out)[64])
    {
        out[0] = 0;
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const char* name = nullptr;
        if (map && ReadAt(ent, FindField(map, "m_iClassname", kFieldString), name) && name)
        {
            BMVR_TRY { std::snprintf(out, sizeof(out), "%s", name); }
            __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
        }
        return out;
    }

    bool OwnsWeapon(void* player, const char* cls, Game* game)
    {
        const void* map = DataMapOf(player);
        const int off = map ? FindField(map, "m_hMyWeapons", kFieldEHandle) : -1;
        for (int i = 0; off > 0 && i < 48; ++i)
        {
            std::uint32_t h = 0xFFFFFFFFu;
            if (!ReadAt(player, off + i * 4, h) || h == 0xFFFFFFFFu || h == 0)
                continue;
            void* w = game->ServerEntityByIndex(static_cast<int>(h & Offsets::kEHandleEntryMask));
            char name[64];
            if (w && std::strcmp(ClassName(w, name), cls) == 0)
                return true;
        }
        return off <= 0;
    }

    // The room for the ammo an item gives, read as its class's give does (vtable +0x3B0; server.dll 26768221,
    // vtable_slots.py). -1 = not one of these two, or not known; 1 = a weapon the player does not have.
    //  CItem_ammo_* / CItem_grenade_* (0x327770): `mov eax,[esi] / mov ecx,esi / call [eax+3C0h] / push eax / call
    //   <type to name>` at +0x1F, and at +0x62 the call to GiveAmmo by name (0xF9BC0), which calls GetAmmoDef() at +9
    //   and Index(name) at +0x10.
    //  CItem_weapon_* (0x32D330): `mov eax,[edi] / mov ecx,edi / push esi / call [eax+3C4h]` at +0x29 = the ammo type;
    //   `call [edx+3BCh] / push eax / call <weapon to class name>` at +0x3B.
    //   `mov eax,[edi] / mov ecx,edi / call [eax+3C0h]` at +0xA7 = the rounds it gives (`rounds`: -1 = not one of these).
    int ItemAmmoRoom(void* item, void* player, Game* game, int* ammoType = nullptr, int* rounds = nullptr)
    {
        if (rounds)
            *rounds = -1;
        const char* weapon = nullptr;
        int type = -1;
        BMVR_TRY
        {
            uintptr_t* vt = *static_cast<uintptr_t**>(item);
            const auto* give = reinterpret_cast<const unsigned char*>(vt[0x3B0 / 4]);
            using GetFn = int(__thiscall*)(void*);
            using NameFn = const char*(__cdecl*)(int);
            static const unsigned char kAmmo[] = { 0x8B, 0x06, 0x8B, 0xCE, 0xFF, 0x90, 0xC0, 0x03, 0x00, 0x00, 0x50, 0xE8 };
            static const unsigned char kGun[] = { 0x8B, 0x07, 0x8B, 0xCF, 0x56, 0xFF, 0x90, 0xC4, 0x03, 0x00, 0x00 };
            static const unsigned char kGunName[] = { 0xFF, 0x92, 0xBC, 0x03, 0x00, 0x00, 0x50, 0xE8 };
            if (!std::memcmp(give + 0x1F, kAmmo, sizeof(kAmmo)))
            {
                const auto* byName = reinterpret_cast<const unsigned char*>(CallTarget(give + 0x62));
                const uintptr_t def = byName ? CallTarget(byName + 9) : 0, index = byName ? CallTarget(byName + 0x10) : 0;
                if (def && index)
                {
                    const char* name = reinterpret_cast<NameFn>(CallTarget(give + 0x2A))(reinterpret_cast<GetFn>(vt[0x3C0 / 4])(item));
                    using DefFn = void*(__cdecl*)();
                    using IndexFn = int(__thiscall*)(void*, const char*);
                    type = reinterpret_cast<IndexFn>(index)(reinterpret_cast<DefFn>(def)(), name);
                }
            }
            else if (!std::memcmp(give + 0x29, kGun, sizeof(kGun)) && !std::memcmp(give + 0x3B, kGunName, sizeof(kGunName)))
            {
                type = reinterpret_cast<GetFn>(vt[0x3C4 / 4])(item);
                weapon = reinterpret_cast<NameFn>(CallTarget(give + 0x42))(reinterpret_cast<GetFn>(vt[0x3BC / 4])(item));
                if (!weapon)
                    type = -1;
                else if (type <= 0)
                    type = -2;   // no ammo of its own: the crowbar
                static const unsigned char kGives[] = { 0x8B, 0x07, 0x8B, 0xCF, 0xFF, 0x90, 0xC0, 0x03, 0x00, 0x00 };
                if (rounds && type > 0 && !std::memcmp(give + 0xA7, kGives, sizeof(kGives)))
                    *rounds = reinterpret_cast<GetFn>(vt[0x3C0 / 4])(item);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { type = -1; weapon = nullptr; }
        if (ammoType)
            *ammoType = type;
        if (weapon && !OwnsWeapon(player, weapon, game))
            return 1;
        return type == -2 ? 0 : type < 0 ? -1 : AmmoRoom(player, type);
    }

    // Health, armour and ammo of the player: what decides whether an item is taken.
    uint32_t PlayerNeeds(void* player)
    {
        const void* map = DataMapOf(player);
        uint32_t h = 2166136261u;
        auto add = [&](int v) { h = (h ^ static_cast<uint32_t>(v)) * 16777619u; };
        add(IntField(player, map, "m_iHealth", 0));
        add(IntField(player, map, "m_ArmorValue", 0));
        int ammo[32]{};
        ReadAt(player, Offsets::kServerPlayer_Ammo, ammo);
        for (int a : ammo)
            add(a);
        return h;
    }

    void* ServerPlayer(Game* game)
    {
        return game && game->m_EngineClient ? game->ServerEntityByIndex(game->m_EngineClient->GetLocalPlayer()) : nullptr;
    }

    thread_local bool t_TakingPickup = false;   // this touch is the hand's
    thread_local bool t_SpawningMag = false;    // GiveNamedItem's touch: the magazine is for the hand
    // The rounds of a magazine that came out of a gun, in the item itself (m_iHealth, which items do not use and saves keep):
    // the game's item always gives a full one.
    constexpr int kMagMark = 0x424D5600;
    constexpr int kStandInBit = 0x100;          // the rounds are still in a gun the map placed (VR::StandIn)
    // m_fEffects. server.dll CBaseEntity::KeyValue "disableshadows" (0x12089E in 27526170, disassembled 2026-12-28): AddEffects(0x10).
    constexpr int kEfNoShadow = 0x10;
    int MarkedRounds(void* item)   // 0 = an empty magazine, -1 = none of ours
    {
        const int v = item ? IntField(item, DataMapOf(item), "m_iHealth", 0) : 0;
        return (v & ~(0xFF | kStandInBit)) == kMagMark ? v & 0xFF : -1;
    }
    bool MarkedStandIn(void* item)
    {
        return item && (IntField(item, DataMapOf(item), "m_iHealth", 0) & ~0xFF) == (kMagMark | kStandInBit);
    }

    constexpr double kLetGoSec = 1.0;           // so long after it was let go the player's own touch still does nothing

    uintptr_t ServerBase()
    {
        static uintptr_t s_server = 0;
        if (!s_server)
            s_server = reinterpret_cast<uintptr_t>(GetModuleHandleA("server.dll"));
        return s_server;
    }

    // A weapon entity lying around whose touch gives it to the player (offsets.h kCBaseCombatWeapon_DefaultTouch_Server).
    bool IsLyingWeapon(void* server, uintptr_t touch)
    {
        if (!touch || !BMVR_OFFSET_OK(kCBaseCombatWeapon_DefaultTouch_Server))
            return false;
        bool match = false;
        BMVR_TRY
        {
            static const unsigned char kStub[] = { 0x8B, 0x01, 0xFF, 0xA0, 0xDC, 0x03, 0x00, 0x00 };
            static_assert(Offsets::kServerWeapon_DefaultTouchVt == 0x3DC, "the slot in the stub");
            match = !std::memcmp(reinterpret_cast<const void*>(touch), kStub, sizeof(kStub))
                && (*static_cast<uintptr_t* const*>(server))[Offsets::kServerWeapon_DefaultTouchVt / 4]
                    == ServerBase() + Offsets::kCBaseCombatWeapon_DefaultTouch_Server;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
        if (!match)
            return false;
        const void* map = DataMapOf(server);
        std::uint32_t owner = 0xFFFFFFFFu;
        ReadAt(server, map ? FindField(map, "m_hOwnerEntity", kFieldEHandle) : -1, owner);
        return owner == 0xFFFFFFFFu && !(IntField(server, map, "m_spawnflags", 0) & 2);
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
    if (IsLyingWeapon(server, touch))
    {
        out.fn = base + Offsets::kCBaseCombatWeapon_DefaultTouch_Server;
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

const char* ServerItemClass(void* server, char (&out)[64]) { return ClassName(server, out); }

int VR::MagOutRounds(int type) const
{
    const uint32_t gun = m_MagOutGun.load(std::memory_order_acquire);
    void* weapon = gun && m_Game && m_Game->ActiveWeaponHandle() == gun ? m_Game->ServerActiveWeapon() : nullptr;
    int its = -1, clip = 0;
    if (!weapon || type < 0 || !ReadAt(weapon, Offsets::kServerWeapon_PrimaryAmmoType, its) || its != type
        || !ReadAt(weapon, Offsets::kServerWeapon_Clip1, clip) || clip < 0)
        return 0;
    return std::max(0, m_MagOutMax.load(std::memory_order_relaxed) - clip);
}

int VR::AmmoRoomNow(void* player, int type) const
{
    int most = 0, have = 0;
    const int room = AmmoRoom(player, type, &most), out = room < 0 ? 0 : MagOutRounds(type);
    if (out <= 0 || most <= 0 || !ReadAt(player, Offsets::kServerPlayer_Ammo + type * 4, have))
        return room;
    return std::max(room, most + out - have);   // less when some of it was picked up already
}

bool VR::PickupWouldTake(void* server, int touchOff) const
{
    if (CounterGunButton(server))
        return true;
    PickupTaker taker;
    void* player = ServerPlayer(m_Game);
    const void* map = nullptr;
    if (!player || !FindPickupTaker(server, touchOff, taker) || !(map = DataMapOf(taker.item)))
        return false;
    if (MarkedRounds(taker.item) == 0)
        return false;   // an empty magazine
    if (GunHasStandIn(taker.item) || (MarkedStandIn(taker.item) && !StandInOf(taker.item)))
        return false;   // its rounds are in a hand; or a stand-in out of a save
    // Switched off by the map: the touch returns at once (offsets.h).
    unsigned char on = 1;
    if (ReadAt(taker.item, FindField(map, "m_bEnabled", kFieldBoolean), on) && !on)
        return false;
    char cls[64];
    ClassName(taker.item, cls);
    const void* pm = DataMapOf(player);
    if (!std::strcmp(cls, "item_healthkit") || !std::strcmp(cls, "item_healthvial") || !std::strcmp(cls, "item_syringe")
        || !std::strcmp(cls, "prop_soda"))
        return IntField(player, pm, "m_iHealth", 0) < IntField(player, pm, "m_iMaxHealth", 100);
    if (!std::strcmp(cls, "item_battery"))   // 0x4734F0: armour below the maximum (100), suit on
        return IntField(player, pm, "m_ArmorValue", 0) < 100;
    if (taker.fn == ServerBase() + Offsets::kCBaseCombatWeapon_DefaultTouch_Server)
    {
        int type = -1;
        if (bmvr::StashOn() && DroppedGun::Of(cls) && OwnsWeapon(player, cls, m_Game) && IntField(taker.item, map, "m_iClip1", 0) <= 0)
            return false;   // its magazine is gone
        return !OwnsWeapon(player, cls, m_Game)
            || (ReadAt(taker.item, Offsets::kServerWeapon_PrimaryAmmoType, type) && type >= 0 && AmmoRoomNow(player, type) != 0);
    }
    int type = -1;
    const int room = ItemAmmoRoom(taker.item, player, m_Game, &type);
    return room != 0 || (type >= 0 && AmmoRoomNow(player, type) > 0);
}

bool VR::CandLives(const PickupCand& c) const
{
    return c.server && m_Game && m_Game->ServerEntityByIndex(c.index) == c.server;
}

bool VR::BlockWalkOverPickup(void* item, void* other) const
{
    if (t_SpawningMag || (!t_TakingPickup && m_Game && other && other == ServerPlayer(m_Game) && IsStashItem(item)))
        return true;
    if (!t_TakingPickup && m_Game && other && other == ServerPlayer(m_Game) && (GunHasStandIn(item) || MarkedStandIn(item)))
        return true;
    if (m_Game && other && other == ServerPlayer(m_Game))
        if (const int rounds = MarkedRounds(item); rounds == 0 || (rounds > 0 && !t_TakingPickup && DroppedMagWaits(item)))
            return true;   // the touch gives a full magazine: never for an empty one
    // Until the player has walked off from where a load or the map put them, what lies there is the game's to give: that,
    // not all within the first steps (a health kit 93 units off was taken, headset 2026-12-28).
    auto liesAtStart = [&] {
        constexpr float kReach = 40.f;   // the player's box and the item's, per side
        const void* im = DataMapOf(item);
        Vector at{};
        return !im || !ReadAt(item, FindField(im, "m_vecAbsOrigin", kFieldPositionVector), at)
            || (std::fabs(at.x - m_PickupStart.x) < kReach && std::fabs(at.y - m_PickupStart.y) < kReach);
    };
    if (t_TakingPickup || bmvr::g_PickupMode >= 0.5f || !item || (!m_PickupWalked && liesAtStart()) || !m_IsVREnabled || !m_ControllerPoseValid || !m_Game || !item
        || !other || other != ServerPlayer(m_Game))
        return false;
    const void* map = DataMapOf(item);
    char cls[64];
    if (!map || std::strcmp(ClassName(item, cls), "item_suit") == 0)
        return false;
    static int s_letLogs;
    static const void* s_letLast;
    auto let = [&](const char* why) {
        if (item != s_letLast && s_letLogs < 20)
        {
            ++s_letLogs;
            s_letLast = item;
            Game::logMsg("Pickup: %s touched, left to the game (%s)", cls, why);
        }
        return false;
    };
    // Known to the nearby scan: itself, or the ragdoll that lies there for a health kit (the kit behind it is hidden).
    const bool seen = std::any_of(m_PickupCands.begin(), m_PickupCands.end(), [&](const PickupCand& c) {
        if (c.server == item)
            return true;
        const void* cm = c.carry || !CandLives(c) ? nullptr : DataMapOf(c.server);
        PickupTaker taker;
        return cm && FindPickupTaker(c.server, FindField(cm, "m_pfnTouch", kFieldFunction), taker) && taker.item == item;
    });
    // One that cannot be seen cannot be pointed at: the map means it to be walked into. A health kit's own entity is
    // hidden too, but its ragdoll can be pointed at.
    uintptr_t touch = 0;
    if (!seen && (IntField(item, map, "m_fEffects", 0) & Offsets::kEF_NODRAW)
        && ReadAt(item, FindField(map, "m_pfnTouch", kFieldFunction), touch) && touch)
        return let("it cannot be seen");
    // Given by the map or the console: CBasePlayer::GiveNamedItem (player vtable +0x698, 0x22E100) makes it at the
    // player's origin with SF_NORESPAWN (`or edx,40000000h` at 0x22E1AB) and touches it at once, so the nearby scan has
    // not seen it. Dropped items have that flag too.
    constexpr int kNoRespawn = 0x40000000;
    if (IntField(item, map, "m_spawnflags", 0) & kNoRespawn)
    {
        Vector at{}, me{};
        const void* pm = DataMapOf(other);
        if (!seen && pm && ReadAt(item, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), at)
            && ReadAt(other, FindField(pm, "m_vecAbsOrigin", kFieldPositionVector), me)
            && std::fabs(at.x - me.x) < 1.f && std::fabs(at.y - me.y) < 1.f)
            return let("given");
    }
    static int s_logs;
    static const void* s_last;
    if (item != s_last && s_logs < 20)
    {
        ++s_logs;
        s_last = item;
        Game::logMsg("Pickup: walked over %s, left lying (items are grabbed)", cls);
    }
    return true;
}

void VR::NotePickupWalk(const Vector& body)
{
    const float clock = m_Game ? m_Game->ClientCurTime() : 0.f;
    if (clock < 0.f)
        return;   // not known just now
    const float dx = body.x - m_PickupStart.x, dy = body.y - m_PickupStart.y;
    // A load or a new map. Not every step back of the clock: a pause can make a small one, and after the VR menu closed the
    // game then gave the player the batteries at their feet (user 2026-12-26).
    if (clock < m_PickupClock - 1.f || (body - m_PickupBody).Length() > 128.f)
    {
        static int s_logs;
        if (m_PickupWalked && s_logs++ < 40)
            Game::logMsg("Pickup: new start spot, items there are left to the game (clock %.3f -> %.3f, moved %.0f u)", m_PickupClock, clock,
                (body - m_PickupBody).Length());
        m_PickupStart = body;
        m_PickupWalked = false;
    }
    else if (dx * dx + dy * dy > 40.f * 40.f)   // past anything the player's box still touches there
        m_PickupWalked = true;
    if (static int s_back; clock < m_PickupClock && s_back++ < 20)
        Game::logMsg("Pickup: clock stepped back %.3f s", m_PickupClock - clock);
    m_PickupClock = clock;
    m_PickupBody = body;
}

bool VR::PickupFlightMove(int entityIndex, float out[12]) const
{
    for (int s = 0; s < 2; ++s)
        if (m_PickupFlightEnt[s].load(std::memory_order_acquire) == entityIndex)
        {
            std::lock_guard<std::mutex> lock(m_PickupMutex);
            std::memcpy(out, m_PickupFlight[s].move, sizeof(m_PickupFlight[s].move));
            return m_PickupFlight[s].state != PickupFlight::kNone;
        }
    return false;
}

void VR::UpdatePickupFlight(int s, bool handValid, const Vector& palm)
{
    PickupFlight f = m_PickupFlight[s];
    if (f.state == PickupFlight::kNone)
        return;
    const double now = NowMs();
    if (handValid)
        f.to = palm;
    double u = std::clamp((now - f.startMs) / std::max(f.durMs, 1.0), 0.0, 1.0);
    auto enter = [&](int state, double dur) {
        f.state = state;
        f.startMs = now;
        f.durMs = dur;
        u = 0.0;
    };
    if (now - f.startMs > f.durMs + 1000.0)   // a pause or a load in between
        f.state = PickupFlight::kNone;
    else if (f.state == PickupFlight::kOut && u >= 1.0)
    {
        m_PickupResult[s].store(0, std::memory_order_relaxed);
        m_PickupRequest[s].store(f.index, std::memory_order_release);
        enter(PickupFlight::kArrived, kFlyWaitMs);
    }
    else if (f.state == PickupFlight::kArrived)
    {
        if (m_PickupResult[s].load(std::memory_order_acquire) == 2)
            enter(PickupFlight::kBack, 220.0);   // the game left it after all
        else if (u >= 1.0)
        {
            m_PickupRequest[s].store(0, std::memory_order_relaxed);
            f.state = PickupFlight::kNone;
        }
    }
    else if (f.state == PickupFlight::kBack && u >= 1.0)
        f.state = PickupFlight::kNone;
    if (f.state != PickupFlight::kNone)
    {
        // k: how far along. Out it starts gently and speeds up into the palm; gone from sight once there.
        const float t = static_cast<float>(u);
        const float k = f.state == PickupFlight::kOut ? 0.25f * t + 0.75f * t * t * t : f.state == PickupFlight::kArrived ? 1.f : 1.f - t * t * (3.f - 2.f * t);
        const Vector way = f.to - f.from;
        Vector at = f.from + way * k;
        at.z += std::sin(3.14159265f * k) * kFlyArc * way.Length();
        const float near1 = std::clamp((k - 0.45f) / 0.55f, 0.f, 1.f);
        const float scale = f.state == PickupFlight::kArrived ? 0.001f : 1.f + (kFlyEndScale - 1.f) * near1 * near1;
        const float a = kFlyTurnDeg * 0.0174532925f * k, c = std::cos(a) * scale, n = std::sin(a) * scale;
        const float m[12] = { c, -n, 0.f, at.x - (c * f.from.x - n * f.from.y),
                              n, c, 0.f, at.y - (n * f.from.x + c * f.from.y),
                              0.f, 0.f, scale, at.z - scale * f.from.z };
        std::memcpy(f.move, m, sizeof(m));
    }
    std::lock_guard<std::mutex> lock(m_PickupMutex);
    m_PickupFlight[s] = f;
    m_PickupFlightEnt[s].store(f.state != PickupFlight::kNone ? f.index : 0, std::memory_order_release);
}

// Dead hands take nothing: items and props still lit up, and the gun just dropped could be picked up (user 2026-12-28).
bool VR::PlayerDead() const
{
    void* player = ServerPlayer(m_Game);
    return player && IntField(player, DataMapOf(player), "m_iHealth", 1) <= 0;
}

bool VR::BarInSight(const Vector& from, const Vector& to) const
{
    return Sees(m_Game, from, to, nullptr, to, 3.f);
}

void VR::UpdatePickupTargets(const Vector& body)
{
    BMVR_PROF("vr UpdatePickupTargets");
    NotePickupWalk(body);
    const float reach = PickupReach();
    const DWORD now = GetTickCount() ? GetTickCount() : 1;
    const int suppressIndex = m_PickupSuppressIndex.load(std::memory_order_relaxed);
    const DWORD suppressMs = m_PickupSuppressMs.load(std::memory_order_relaxed);
    Vector pos[2]{};
    QAngle ang[2]{};
    bool valid[2]{};
    bool eligible[2]{};
    const InHands hands = HandsNow();
    bool carryFor[2]{};
    bool carryOk = !CarriedPropClientEntity();   // nothing carried: a prop may be lit
    const bool playing = bmvr::PickupGrabOn() && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && !m_LadderActive.load(std::memory_order_relaxed) && body.LengthSqr() > 1.f && !PlayerDead();
    const bool base = playing && !m_PickupCands.empty();
    const bool satchel = SatchelHandsActive();
    Vector head{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        // [0] the off hand (Use on its trigger), [1] the gun hand (Use only
        // with empty hands).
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
        head = GetViewOrigin(body);
        const bool holding = m_GrabLatched;
        carryOk = (carryOk && !holding && !m_GrabUseEntityHeld);
        for (int s = 0; s < 2; ++s)
            carryFor[s] = carryOk || HandMayTakeSecond((s == 0) != bmvr::g_LeftHanded ? 0 : 1);   // or one in the other hand only
        eligible[0] = playing && valid[0] && !FreeBarInHand(bmvr::g_LeftHanded ? 1 : 0) && !TwoHandGripSqueezed() && !satchel && !(holding && m_GrabHandLeft != bmvr::g_LeftHanded);
        eligible[1] = playing && valid[1] && GunHandBare() && !(holding && m_GrabHandLeft == bmvr::g_LeftHanded);
    }
    for (int s = 0; s < 2; ++s)
    {
        Vector f{};
        QAngle::AngleVectors(ang[s], &f, nullptr, nullptr);
        UpdatePickupFlight(s, valid[s], pos[s] + f * 1.5f);
    }
    const int flying[2] = { m_PickupFlightEnt[0].load(std::memory_order_relaxed), m_PickupFlightEnt[1].load(std::memory_order_relaxed) };
    void* player = base ? ServerPlayer(m_Game) : nullptr;
    const uint32_t needs = player && m_PickupLeftIndex ? PlayerNeeds(player) + m_MagOutGun.load(std::memory_order_relaxed) : 0;
    if (player && m_PickupLeftIndex && needs != m_PickupLeftPlayer)
        m_PickupLeftIndex = 0;
    int target[2]{}, refused[2]{}, tooFar[2]{};
    bool carry[2]{};
    float nearness[2]{}, farBy[2]{};
    bool barLit[2]{}, barNear[2]{}, itemAt[2]{};
    char passed[2][96]{};   // for the log: items that were better and why not
    for (int s = 0; s < 2; ++s)
    {
        const int hand = (s == 0) != bmvr::g_LeftHanded ? 0 : 1;
        if (!eligible[s] || flying[s] || hands.by[hand] == InHands::By::Held || hands.by[hand] == InHands::By::Gun)
            continue;
        Vector f{};
        QAngle::AngleVectors(ang[s], &f, nullptr, nullptr);
        if (VectorNormalize(f) < 0.01f)
            continue;
        const int prev = m_PickupTarget[s].load(std::memory_order_relaxed);
        // Touching what the other hand carries: that one is meant, to join in or take it over. Any further off, what is lit
        // is what comes (user 2026-12-27: a hand 25 cm away, pointed at another prop, took hold of the carried one).
        if (HandOnHeldProp(hand, prev ? 2.5f : 3.5f))
        {
            itemAt[s] = true;
            continue;
        }
        struct Scored
        {
            const PickupCand* c;
            float score, dist;
            bool boxed, hit;   // hit: a prop the aim line goes through
            PropBox box;
        };
        static std::vector<Scored> best;   // game thread
        best.clear();
        for (const PickupCand& c : m_PickupCands)
        {
            if ((c.carry && !carryFor[s]) || c.index == hands.IndexOf(InHands::By::Gun))
                continue;
            if (c.index == suppressIndex && now - suppressMs < kSuppressMs)
                continue;   // just taken with Use
            if (c.index == flying[0] || c.index == flying[1])
                continue;
            // The one already lit stays lit a little past the edge of the reach
            // and the cone (user 2026-12-13: at the edge it went off and on,
            // fading in each time: it pulsed).
            const bool lit = c.index == prev || (!prev && (c.index == m_PickupRefused[s] || c.index == m_PickupTooFar[s].load(std::memory_order_relaxed)));
            const Vector d = c.centre - pos[s];
            const float dist = d.Length();
            if (dist > ((c.carry ? kCarryReach : reach) + c.radius) * (lit ? kKeepLit : 1.f))
                continue;
            const float along = d.Dot(f);
            const float perp = (d - f * along).Length();
            // At its box, not its ball: a supply crate's ball is 70 cm round, so a hand over an open one counted as touching it
            // and what lay in it came second (player report 2027-01-01).
            PropBox itemBox;
            const bool boxed = ServerPropBox(c.server, itemBox);
            const bool touch = dist < c.radius + kTouchReach
                && (!boxed || HeavyProps::Gap({ pos[s].x, pos[s].y, pos[s].z }, itemBox) < kTouchReach);
            const float allowed = (c.radius + kRayRadius + std::max(along, 0.f) * kConeTan) * (lit ? kKeepLit : 1.f);
            if (!touch && (along < 0.f || perp > allowed))
                continue;
            float score = touch ? dist * 0.01f : perp / allowed + dist / reach * 0.5f;
            // Props the aim line hits: the first one. By their middles the biggest won, the crate under the lid pointed at.
            const float at = c.carry && boxed ? AimEntry(itemBox, pos[s], f) : -1.f;
            if (at >= 0.f && !touch)
                score = std::min(score, at / reach * 0.5f);
            if (c.index == prev || (!prev && c.index == m_PickupTooFar[s].load(std::memory_order_relaxed)))
                score *= 0.7f;   // keep the item already lit against a neighbour
            // Aimed at an item (health, ammo, a weapon): that one, also with props around the hand, which count as touched and
            // came first whatever the aim (user 2026-12-28: a smashed crate's boards before what was in it).
            // Once lit it stays so until the aim is clearly off it, also with the hand on top of it: no flicker at the edge.
            const float slack = kRayRadius + (lit ? kAimedKeep + std::max(along, 0.f) * kAimedKeepTan : 0.f);
            if (!c.carry && !IsEmptyMagazine(c.index)   // by its box, not its ball: a health kit is 17 x 16 x 4
                && (boxed ? AimGap(itemBox, pos[s], f, dist + c.radius) <= slack : along > 0.f && perp <= c.radius + slack))
                score -= kAimedItemFirst;
            best.push_back({ &c, score, dist, boxed, at >= 0.f, itemBox });
        }
        // An open crate is pointed into, not at. What lies in a prop goes before that prop: another prop (the crate's lid, half
        // in it) where it is pointed at, an item wherever in the cone, also before the other props in there.
        auto liesIn = [](const Scored& a, const Scored& b) {
            return b.c->carry && b.boxed && a.c != b.c && (!a.c->carry || a.c->radius < b.c->radius)
                && HeavyProps::Gap({ a.c->centre.x, a.c->centre.y, a.c->centre.z }, b.box) <= kInsideSlack;
        };
        for (Scored& prop : best)
            if (prop.hit)
                for (const Scored& crate : best)
                    if (crate.score <= prop.score && liesIn(prop, crate))
                        prop.score = crate.score - 0.001f;
        for (Scored& item : best)
            if (!item.c->carry && !IsEmptyMagazine(item.c->index))
                for (const Scored& crate : best)
                    if (liesIn(item, crate))
                        for (const Scored& prop : best)
                            if (prop.score <= item.score && (&prop == &crate || (prop.c->carry && liesIn(prop, crate))))
                                item.score = prop.score - 0.001f;
        const int nb = std::min(static_cast<int>(best.size()), 8);
        std::partial_sort(best.begin(), best.begin() + nb, best.end(), [](const Scored& a, const Scored& b) { return a.score < b.score; });
        // The best one the hand can see (no wall between): at most eight traces, and one or two for the hand itself.
        const Vector sight = nb || FreeBarActive() ? SightStart(m_Game, head, pos[s]) : pos[s];
        float chosen = 1e9f, chosenGap = 1e9f;
        auto pass = [&](int index, const char* why) {
            const size_t n = std::strlen(passed[s]);
            std::snprintf(passed[s] + n, sizeof(passed[s]) - n, "%s%d %s", n ? ", " : "; before it: ", index, why);
        };
        for (int i = 0, seen = 0; i < nb && seen < 4; ++i)
        {
            const PickupCand& c = *best[i].c;
            // Only what a press takes from here: a barrel for both hands lit from afar and was refused (user 2026-12-26).
            // ... but shown, with red in the orange, when nothing else can be taken there: the press seemed to do nothing (user 2026-12-27).
            PropBox box;
            const bool far_ = c.carry && !HandTakesProp(hand, c.index, c.index == prev ? PropAsk::StaysLit : PropAsk::Lit);
            if (far_ && (tooFar[s] || HeavyProps::CarriedNow().index || (c.index == HeavyPropGripped() && HeavyPropInHand(hand == 0))
                || PropHandsFor(c.index, box) != PropHands::Both))
                continue;
            ++seen;
            const bool boxed = ServerPropBox(c.server, box);
            if (!Sees(m_Game, sight, c.centre, boxed ? &box : nullptr, c.centre, c.radius)
                && !(boxed && Sees(m_Game, sight, AimedPoint(box, pos[s], f, c.centre), &box, c.centre, c.radius)))
            {
                if (!c.carry)
                    pass(c.index, "not in sight");
                continue;
            }
            if (far_)
            {
                tooFar[s] = c.index;
                farBy[s] = HeavyPropTooFar(hand, c.index, kCarryReach);
                if (!refused[s])
                    nearness[s] = std::clamp(1.f - std::max(best[i].dist - c.radius, 0.f) / kCarryReach, 0.f, 1.f);
                continue;
            }
            if (!c.carry)
            {
                const void* map = DataMapOf(c.server);
                // Nothing to get from it any more: not in red either, the outline showed a magazine (user 2026-12-27).
                char cls[64];
                const DroppedGun::Def* gun = map && bmvr::StashOn() && DroppedGunEmptied(c.index) ? DroppedGun::Of(ClassName(c.server, cls)) : nullptr;
                if (gun && OwnsWeapon(player, gun->weapon, m_Game))
                    continue;
                // An empty magazine can be taken in the hand, red all the same (user 2026-12-28).
                if (!(bmvr::StashOn() && IsEmptyMagazine(c.index))
                    && (!map || c.index == m_PickupLeftIndex || !PickupWouldTake(c.server, FindField(map, "m_pfnTouch", kFieldFunction))))
                {
                    pass(c.index, "no use for it");
                    if (!refused[s] && map && !hands.Has(c.index))
                    {
                        refused[s] = c.index;
                        nearness[s] = std::clamp(1.f - std::max(best[i].dist - c.radius, 0.f) / reach, 0.f, 1.f);
                    }
                    continue;
                }
            }
            target[s] = c.index;
            chosen = best[i].score;
            chosenGap = std::max(best[i].dist - c.radius, 0.f);
            carry[s] = c.carry;
            nearness[s] = std::clamp(1.f - std::max(best[i].dist - c.radius, 0.f) / (c.carry ? kCarryReach : reach), 0.f, 1.f);
            break;
        }
        // The crowbar that was let go of is one more thing here, and a press takes one thing: this or that, never both.
        float barGap = 1e9f, barShown = 0.f;
        const bool barWins = BarWins(hand, pos[s], f, sight, chosen, target[s] && carry[s], barLit[s], barShown, barGap);
        itemAt[s] = target[s] && chosenGap < barGap && chosenGap <= HeavyProps::kGripReach;
        barNear[s] = barGap <= 5.5f && !itemAt[s];
        if (barWins)
        {
            target[s] = refused[s] = tooFar[s] = 0;
            carry[s] = false;
            nearness[s] = barShown;
        }
    }
    for (int s = 0; s < 2; ++s)
    {
        m_ItemAtHand[s].store(itemAt[s]);
        m_BarNear[(s == 0) != bmvr::g_LeftHanded ? 0 : 1].store(barNear[s]);
        if (barLit[s] && !m_BarLit[s].load())
            if (static int s_logs = 0; s_logs++ < 20)
                Game::logMsg("Free crowbar: lit for the %s hand", s == 0 ? "off" : "gun");
        m_BarLit[s].store(barLit[s]);
        if (barLit[s])
            m_BarLitMs[s].store(now);
    }
    // Both hands on one: either can take it, it is only drawn once. (It was the off hand's alone: the other hand's press
    // did nothing on a prop that was lit, user 2026-12-27.)
    const bool same = target[0] && target[0] == target[1];
    // Shown in red, only where nothing can be taken.
    for (int s = 0; s < 2; ++s)
        m_PickupRefusedAt[s].store(target[s] ? 0 : refused[s], std::memory_order_release);
    for (int s = 0; s < 2; ++s)
        if (target[s] || refused[s] == target[1 - s])
            refused[s] = 0;
    if (refused[0] == refused[1])
        refused[1] = 0;
    for (int s = 0; s < 2; ++s)
    {
        if (target[s] || refused[s])
            tooFar[s] = 0;
        m_PickupTooFar[s].store(tooFar[s], std::memory_order_relaxed);
    }
    // Drawn once, at full when the other hand is at it; both on their way: the nearer one counts.
    if (tooFar[0] && tooFar[0] == tooFar[1])
    {
        farBy[0] = std::min(farBy[0], farBy[1]);
        nearness[0] = std::max(nearness[0], nearness[1]);
    }
    for (int s = 0; s < 2; ++s)
        if (tooFar[s] == target[1 - s] || (s == 1 && tooFar[1] == tooFar[0]))
            tooFar[s] = 0;
    for (int s = 0; s < 2; ++s)
        if (static int s_logs = 0; refused[s] != std::exchange(m_PickupRefused[s], refused[s]) && refused[s] && s_logs++ < 40)
        {
            int caps = 0;
            ServerUseCaps(m_Game->ServerEntityByIndex(refused[s]), caps);
            Game::logMsg("Pickup refused now (%s hand): entity %d, red (use caps 0x%X, in the hands %d %d)", s == 0 ? "off" : "gun", refused[s],
                caps, HeavyProps::HeldIn(0).index, HeavyProps::HeldIn(1).index);
        }

    // The glow trails a prop or an item that moves, seen at every drop (user 2026-12-26): none on one just let go or still
    // moving. It stays the target, so it can be caught.
    static int s_held[4] = {};
    static DWORD s_heldMs[4] = {};
    const int holds[4] = { HeavyProps::HeldIn(0).index, HeavyProps::HeldIn(1).index, HeavyPropGripped(), hands.IndexOf(InHands::By::Gun) };
    for (int i = 0; i < 4; ++i)
        if (holds[i])
        {
            s_held[i] = holds[i];
            s_heldMs[i] = now;
        }
    static int s_moving[2] = {};
    static DWORD s_movingMs[2] = {};
    auto trails = [&](int s, int index) {
        for (int i = 0; i < 4; ++i)
            if (s_held[i] == index && now - s_heldMs[i] < kDroppedMs)
                return true;
        PropBox box;
        Vector v{};
        if (ServerPropBox(m_Game->ServerEntityByIndex(index), box) && VrPhys::GetVelocity(box.phys, v) && v.Length() > kStillSpeed)
        {
            s_moving[s] = index;
            s_movingMs[s] = now;
        }
        return s_moving[s] == index && now - s_movingMs[s] < kStillMs;
    };

    PickupGlow glow[2];
    bool hide[2]{};
    for (int s = 0; s < 2; ++s)
    {
        m_PickupTargetCarry[s].store(target[s] && carry[s], std::memory_order_relaxed);
        m_PickupTarget[s].store(target[s], std::memory_order_release);
        if (target[s])
        {
            g_LastLit[s].store(target[s], std::memory_order_relaxed);
            g_LastLitMs[s].store(now, std::memory_order_relaxed);
            g_LastLitCarry[s].store(carry[s], std::memory_order_relaxed);
        }
        if (s == 1 && same)
            continue;
        const int shown = target[s] ? target[s] : flying[s] ? flying[s] : refused[s] ? refused[s] : tooFar[s];
        if (!shown || (!target[s] && shown != refused[s] && shown != tooFar[s] && m_PickupFlight[s].state != PickupFlight::kOut))
            continue;
        hide[s] = shown != flying[s] && trails(s, shown);
        if (hide[s])
            continue;
        const PickupCand* c = nullptr;
        for (const PickupCand& k : m_PickupCands)
            if (k.index == shown && CandLives(k))
                c = &k;
        if (!c)
            continue;
        PickupGlow& g = glow[s];
        const void* seenAs = SeenAs(m_Game, c->server, c->client);
        const char* mdl = m_Game->GetEntityModelName(static_cast<C_BaseEntity*>(const_cast<void*>(seenAs)));
        if (PropBox end; mdl && mdl[0] == '*' && seenAs == c->client && ServerPropBox(c->server, end))
        {
            const PropGrip::M34 prop = HeavyProps::Pose(end.origin, end.angles);
            const PropGrip::V3 lo{ end.mins.x, end.mins.y, end.mins.z }, hi{ end.maxs.x, end.maxs.y, end.maxs.z };
            const int cable = CableOf(m_Game, shown, c->server, prop, lo, hi);
            if (C_BaseEntity* ent = cable ? m_Game->GetClientEntity(cable) : nullptr)
            {
                seenAs = ent;
                mdl = m_Game->GetEntityModelName(ent);
                const PropGrip::M34 back = FingerFit::Hand::Inverse(prop);
                std::memcpy(g.toBox, back.m, sizeof(g.toBox));
                std::memcpy(g.boxLo, &lo, sizeof(g.boxLo));
                std::memcpy(g.boxHi, &hi, sizeof(g.boxHi));
                g.end = true;
            }
        }
        Vector o{};
        QAngle a{};
        float scale = 1.f;
        if (!mdl || !mdl[0] || std::strlen(mdl) >= sizeof(g.model)
            || !ReadAt(seenAs, Offsets::kCBaseEntity_AbsOrigin, o) || !ReadAt(seenAs, Offsets::kCBaseEntity_AbsAngles, a))
            continue;
        if (!ReadAt(seenAs, Offsets::kC_BaseAnimating_ModelScale, scale) || !(scale > 0.05f && scale < 20.f))
            scale = 1.f;
        Vector fw, rt, up;
        QAngle::AngleVectors(a, &fw, &rt, &up);
        // Model to world, rows: columns forward, left, up (AngleMatrix), origin.
        const float m[12] = { fw.x * scale, -rt.x * scale, up.x * scale, o.x,
                              fw.y * scale, -rt.y * scale, up.y * scale, o.y,
                              fw.z * scale, -rt.z * scale, up.z * scale, o.z };
        std::memcpy(g.world, m, sizeof(m));
        // A dropped one is drawn smaller than its scale says (SpawnAmmoItem: the game applies it twice; user 2026-12-28, the
        // Glock's and the crossbow's outlines were too large): as it was drawn.
        PulledItemDrawn(shown, g.world);
        // The bones as the game draws it (user 2026-12-13: the grenade's
        // outline was off; a dropped health kit is a limp ragdoll).
        static float s_bones[Offsets::kMaxStudioBones][12];
        static_assert(PickupGlow::kBones <= Offsets::kMaxStudioBones, "glow bones");
        if (m_Game->ClientSetupBones(const_cast<void*>(seenAs), s_bones))
        {
            std::memcpy(g.bone, s_bones, sizeof(g.bone));
            g.bones = PickupGlow::kBones;
        }
        if (!target[s] && shown != refused[s] && shown != tooFar[s])
        {
            // On its way: the glow goes with it.
            const float* mv = m_PickupFlight[s].move;
            auto move = [&](float* b) {
                float out[12];
                for (int r = 0; r < 3; ++r)
                    for (int k = 0; k < 4; ++k)
                        out[r * 4 + k] = mv[r * 4] * b[k] + mv[r * 4 + 1] * b[4 + k] + mv[r * 4 + 2] * b[8 + k]
                            + (k == 3 ? mv[r * 4 + 3] : 0.f);
                std::memcpy(b, out, sizeof(out));
            };
            move(g.world);
            for (int b = 0; b < g.bones; ++b)
                move(g.bone[b]);
            nearness[s] = 1.f;
        }
        std::snprintf(g.model, sizeof(g.model), "%s", mdl);
        g.active = true;
        g.index = shown;
        g.nearness = nearness[s];
        const bool far_ = !target[s] && shown == tooFar[s];
        g.tooFar = far_ ? farBy[s] : 0.f;
        g.carry = carry[s] || far_;
        g.refused = !target[s] && (shown == refused[s] || (shown == flying[s] && m_PickupFlight[s].refused)) || IsEmptyMagazine(shown);
        PropBox box;
        g.bothHands = g.carry && PropHandsFor(shown, box) == PropHands::Both;
        if (static int s_logged = 0, s_logs = 0; g.bothHands && shown != s_logged && s_logs < 40)
        {
            s_logged = shown;
            ++s_logs;
            Game::logMsg("Prop highlight: entity %d wants both hands, orange", shown);
        }
    }
    // The crowbar jammed in the door handles (JammedCrowbarStep) is scenery to the game, so no candidate above. Drawn once,
    // for the nearer hand; what a hand can take where it points goes first.
    if (playing && bmvr::g_PickupCarryGlow)
    {
        int s = -1;
        float far_ = 0.f;
        for (int i = 0; i < 2; ++i)
        {
            const int h = (i == 0) != bmvr::g_LeftHanded ? 0 : 1;
            const float f = m_BarGlowFar[h].load(std::memory_order_relaxed);
            if (m_BarGlow[h].load(std::memory_order_acquire) && valid[i] && !target[i] && !flying[i] && (s < 0 || f < far_))
            {
                s = i;
                far_ = f;
            }
        }
        const int bar = s < 0 ? 0 : m_BarGlow[(s == 0) != bmvr::g_LeftHanded ? 0 : 1].load(std::memory_order_acquire);
        C_BaseEntity* const ent = bar ? m_Game->GetClientEntity(bar) : nullptr;
        const char* mdl = ent ? m_Game->GetEntityModelName(ent) : nullptr;
        static float s_bones[Offsets::kMaxStudioBones][12];
        // Only with its bones: its pose is a quarter turn from the mesh.
        if (mdl && std::strstr(mdl, "w_crowbar.mdl") && std::strlen(mdl) < sizeof(glow[s].model) && m_Game->ClientSetupBones(ent, s_bones))
        {
            PickupGlow& g = glow[s];
            g = PickupGlow{};
            std::memcpy(g.bone, s_bones, sizeof(g.bone));
            std::memcpy(g.world, s_bones[0], sizeof(g.world));
            g.bones = PickupGlow::kBones;
            std::snprintf(g.model, sizeof(g.model), "%s", mdl);
            g.active = g.carry = true;
            g.index = bar;
            g.tooFar = far_;
            g.nearness = 1.f - far_;
            if (static int s_logged = 0; std::exchange(s_logged, bar) != bar)
                Game::logMsg("Jammed crowbar: lit (entity %d)", bar);
        }
    }
    // The crowbar lying about: its own model where it is drawn, without the arms. Not while it still falls.
    constexpr int kBarGlow = -7;   // no entity
    bool barGone = true;
    if (const int s = barLit[1] && (!barLit[0] || nearness[1] > nearness[0]) ? 1 : 0; FreeBarActive())
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        const FreeBar& b = m_FreeBar;
        barGone = !b.active || b.held[0] || b.held[1] || b.fly >= 0;
        PickupGlow& g = glow[s];
        if (barLit[s] && !barGone && now - b.movedMs > 150 && b.bone >= 0 && b.bone < PickupGlow::kBones
            && !m_LastViewmodelModel.empty() && m_LastViewmodelModel.size() < sizeof(g.model))
        {
            g = PickupGlow{};
            BarBone(g.bone[b.bone]);
            std::memcpy(g.world, g.bone[b.bone], sizeof(g.world));
            g.bones = PickupGlow::kBones;
            g.onlyBone = b.bone;
            std::snprintf(g.model, sizeof(g.model), "%s", m_LastViewmodelModel.c_str());
            g.active = true;
            g.index = kBarGlow;
            g.nearness = nearness[s];
        }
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
            // go at once (no fade, user 2026-12-18), and what a hand has now: one there was no need for, lit red, comes by the
            // game's Use and left its glow on the floor (user 2026-12-27).
            const bool inHand = hands.Has(cur.index) || std::find(std::begin(holds), std::end(holds), cur.index) != std::end(holds);
            cur.active = false;
            cur.offMs = cur.carry || inHand || (cur.index == kBarGlow && barGone) || hide[s] || m_PickupFlight[s].state != PickupFlight::kNone ? 0 : now;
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
                Game::logMsg("Pickup target (%s hand): entity %d %s%s, nearness %.2f%s", s == 0 ? "off" : "gun", target[s],
                    glow[s].model, carry[s] ? " (carry)" : "", nearness[s], passed[s]);
                if (!carry[s])
                    LogBetween(m_Game, pos[s], target[s]);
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

// The game's Use finds a prop by its own, wider aim: one that was not lit came to the hand too (user 2026-12-27). True: lit
// for the press, or not one that can be lit (the game's then), or the hand is at it.
bool VR::PropMayBeUsed(int h, int index) const
{
    if (!bmvr::PickupGrabOn() || !bmvr::g_PickupCarryGlow || index == HeavyPropGripped())
        return true;
    if (m_CarryRequestIndex.load(std::memory_order_relaxed) == index
        && GetTickCount() - m_CarryRequestMs.load(std::memory_order_relaxed) < 1000)
        return true;
    const bool canBeLit = std::any_of(m_PickupCands.begin(), m_PickupCands.end(), [&](const PickupCand& c) { return c.carry && c.index == index; });
    return !canBeLit || HandTakesProp(h, index, PropAsk::Grip);
}

// A red item, with nothing there that can be taken: it comes to the hand all the same (user 2027-01-02: only what the game's own
// Use happened to reach did, which felt broken). Not when the hand points at a button, a door or the like: Use is for that.
int VR::RefusedForPress(int h)
{
    const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
    const int index = m_PickupRefusedAt[s].load(std::memory_order_acquire);
    if (!index || m_PickupTarget[s].load(std::memory_order_acquire))
        return 0;
    if (g_LastLit[s].load(std::memory_order_relaxed) && GetTickCount() - g_LastLitMs[s].load(std::memory_order_relaxed) <= kLitGraceMs)
        return 0;   // the squeeze moved the aim off something that can be taken
    if (const DWORD lit = m_BarLitMs[s].load(); lit && GetTickCount() - lit <= kLitGraceMs)
        return 0;   // the crowbar takes this press (StepFreeBar)
    const int aim = HandAimEntityIndex(h == 0, nullptr);
    int caps = 0;
    if (aim && aim != index && ServerUseCaps(m_Game->ServerEntityByIndex(aim), caps) && (caps & 0x70)   // any kind of Use
        && std::none_of(m_PickupCands.begin(), m_PickupCands.end(), [&](const PickupCand& c) { return c.index == aim; }))
        return 0;
    return index;
}

bool VR::PickupOnUsePress(bool left)
{
    if (!bmvr::PickupGrabOn() || PlayerDead())
        return false;
    const bool off = left != bmvr::g_LeftHanded;   // the targets are by role: [0] off, [1] gun hand
    int s = off ? 0 : 1;
    int index = m_PickupTarget[s].load(std::memory_order_acquire);
    const int red = index ? 0 : RefusedForPress(left ? 0 : 1);
    if (red)
        index = red;
    // Use pressed on the hand that points at nothing: the item the other one lit (what glows can be taken).
    if (!index && !m_PickupTargetCarry[1 - s].load(std::memory_order_relaxed))
    {
        s = 1 - s;
        index = m_PickupTarget[s].load(std::memory_order_acquire);
    }
    bool carry = !red && m_PickupTargetCarry[s].load(std::memory_order_relaxed);
    if (const int own = off ? 0 : 1, last = g_LastLit[own].load(std::memory_order_relaxed); !index && last
        && GetTickCount() - g_LastLitMs[own].load(std::memory_order_relaxed) <= kLitGraceMs)
    {
        // An item too: missed, the game's Use took it in the hand as a prop (user 2026-12-29, 34-134 ms after it was lit).
        // By hand it belongs in the hand, so there the game's Use may have it.
        const bool prop = g_LastLitCarry[own].load(std::memory_order_relaxed);
        if (prop ? HandTakesProp(left ? 0 : 1, last, PropAsk::Lit) : !bmvr::StashOn() && ItemWanted(last))
        {
            s = own;
            index = last;
            carry = prop;
        }
    }
    if (!index)
    {
        // "It was lit and did not come" (user 2026-12-27): what this hand had lit last, and how long ago.
        static int s_missLogs;
        if (const int own = off ? 0 : 1; s_missLogs < 80 && g_LastLit[own].load(std::memory_order_relaxed))
        {
            ++s_missLogs;
            Game::logMsg("Pickup by pointing: press with nothing lit (%s hand): last lit entity %d, %lu ms ago; other hand's %d",
                off ? "off" : "gun", g_LastLit[own].load(std::memory_order_relaxed),
                static_cast<unsigned long>(GetTickCount() - g_LastLitMs[own].load(std::memory_order_relaxed)),
                m_PickupTarget[1 - own].load(std::memory_order_relaxed));
        }
        return false;
    }
    // The other hand had it lit too: this one has it now.
    if (m_PickupTarget[1 - s].load(std::memory_order_acquire) == index)
    {
        m_PickupTarget[1 - s].store(0, std::memory_order_release);
        EndPickupGlowNow(1 - s);
    }
    m_PickupSuppressIndex.store(index, std::memory_order_relaxed);
    m_PickupSuppressMs.store(GetTickCount(), std::memory_order_relaxed);
    if (carry)
    {
        EndPickupGlowNow(s);
        // A prop: the press stays the game's Use (its carry, its latch and
        // release); the server Uses this prop on it (PointedCarryBegin).
        m_CarryRequestIndex.store(index, std::memory_order_relaxed);
        m_CarryRequestMs.store(GetTickCount(), std::memory_order_relaxed);
        m_CarryRequestSeq.fetch_add(1, std::memory_order_acq_rel);
        static int s_logs;
        if (s_logs++ < 40)
            Game::logMsg("Pickup by pointing: Use pressed on the lit prop (entity %d, %s hand)", index, off ? "off" : "gun");
        return false;
    }
    PickupFlight f;
    char cls[64]{};
    for (const PickupCand& c : m_PickupCands)
        if (c.index == index && CandLives(c))
        {
            f.index = index;
            f.refused = red != 0;
            f.from = c.centre;
            ClassName(c.server, cls);
        }
    if (!f.index)
        return false;
    if (!std::strcmp(cls, "item_ammo_box"))   // a box of ammo stays where it is
    {
        m_PickupRequest[s].store(index, std::memory_order_release);
        return true;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        const bool physLeft = (s == 0) != bmvr::g_LeftHanded;
        f.to = ControllerTrackingToWorld(BodyOrigin(), physLeft ? m_LeftControllerPosAbs : m_PhysicalRightPosAbs);
        Buzz(bmvr::haptics::Ev::Hover, physLeft ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
    }
    f.state = PickupFlight::kOut;
    f.startMs = NowMs();
    f.durMs = std::min(kFlyMaxMs, kFlyMinMs + kFlyMsPerMetre * (f.to - f.from).Length() / (m_VRScale > 1.f ? m_VRScale : 39.37f));
    f.move[0] = f.move[5] = f.move[10] = 1.f;
    static int s_logs;
    if (s_logs++ < 40)
        Game::logMsg("Pickup: entity %d (%s) flies to the %s hand, %.0f u in %.0f ms%s%s", index, cls, s == 0 ? "off" : "gun",
            (f.to - f.from).Length(), f.durMs, (s == 0) == off ? "" : ", Use pressed on the other hand", red ? ", red" : "");
    std::lock_guard<std::mutex> lock(m_PickupMutex);
    m_PickupFlight[s] = f;
    m_PickupFlightEnt[s].store(index, std::memory_order_release);
    return true;
}

// ---- Items put away by hand ("Picking up items: By hand") ----

VR::StashPlace VR::ItemStashPlace(int index) const
{
    void* ent = index > 0 && m_Game ? m_Game->ServerEntityByIndex(index) : nullptr;
    const void* map = ent ? DataMapOf(ent) : nullptr;
    PickupTaker taker;
    if (!map || !FindPickupTaker(ent, FindField(map, "m_pfnTouch", kFieldFunction), taker))
        return StashPlace::None;
    char cls[64];
    ClassName(taker.item, cls);
    if (!std::strcmp(cls, "item_healthkit") || !std::strcmp(cls, "item_healthvial") || !std::strcmp(cls, "item_syringe")
        || !std::strcmp(cls, "item_battery"))
        return StashPlace::Chest;
    // The big ammo box stays on its wall. No pouch in the gesture settings: ammo is taken at once.
    const bool ammo = (!std::strncmp(cls, "item_ammo_", 10) && std::strcmp(cls, "item_ammo_box") != 0) || !std::strncmp(cls, "item_grenade_", 13);
    return ammo && AmmoZoneName() ? StashPlace::Pouch : StashPlace::None;
}

bool VR::ItemWanted(int index) const
{
    void* ent = index > 0 && m_Game ? m_Game->ServerEntityByIndex(index) : nullptr;
    const void* map = ent ? DataMapOf(ent) : nullptr;
    return map && PickupWouldTake(ent, FindField(map, "m_pfnTouch", kFieldFunction));
}

bool VR::HandAtStashPlace(int h, StashPlace place, bool well) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const Vector& at = h == 0 ? m_LeftControllerPosAbs : m_PhysicalRightPosAbs;
    if (place == StashPlace::Pouch)
    {
        // The gun hand reaches across for it: also the box it draws a weapon from at that hip, higher and further in than the
        // off hand's (user 2026-12-29: let go there, ammo dropped). Left-handed: the zones are mirrored (ZoneCoords).
        const bool gunHand = (h == 0) == bmvr::g_LeftHanded;
        const float grow = well ? 0.f : 0.04f;
        for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
            if (std::lround(bmvr::g_GestureLeft[z]) == bmvr::kGestureAmmo
                && (PointInSlotZone(at, z, true, grow) || (gunHand && z == bmvr::kGestureHipLeft && PointInSlotZone(at, z, false, grow))))
                return true;
        return false;
    }
    if (place != StashPlace::Chest || !m_BodyFrameValid)
        return false;
    // The breast plate, from the eyes (ZoneCoords): the hand has a kit up to 35 cm long in front of it.
    float along = 0.f, lateral = 0.f, height = 0.f;
    ZoneCoords(at, along, lateral, height);
    const float in = well ? 0.04f : 0.f;
    return along > -0.20f && along < 0.24f - in && std::fabs(lateral) < 0.22f - in && height > -0.58f + in && height < -0.16f - in;
}

bool VR::IsStashItem(void* server) const
{
    if (server && server == m_StashGun && NowMs() - m_StashGunT < kLetGoSec * 1000.0)
        return true;
    for (int h = 0; h < 2; ++h)
        if (server && (server == m_StashHeld[h][0] || server == m_StashHeld[h][1]) && NowMs() - m_StashHeldT[h] < kLetGoSec * 1000.0)
            return true;
    return false;
}

void VR::NoteEmptiedGun(int index, void* server)
{
    for (EmptiedGun& g : m_EmptiedGuns)
        if (g.index.load(std::memory_order_relaxed) == index)
        {
            g.server = server;
            return;
        }
    EmptiedGun& g = m_EmptiedGuns[m_EmptiedNext++ % 16];
    g.server = server;
    g.index.store(index, std::memory_order_release);
}

void VR::NotePulledMag(int index, void* server, int rounds)
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    // The game gives a gone item's index to the next one: its slot starts anew.
    PulledMagItem* slot = nullptr;
    for (PulledMagItem& k : m_PulledMags)
        if (k.index.load(std::memory_order_relaxed) == index)
            slot = &k;
    if (slot && slot->server == server && (rounds < 0 || slot->rounds == rounds))
        return;
    PulledMagItem& m = slot ? *slot : m_PulledMags[m_PulledMagNext++ % std::size(m_PulledMags)];
    m.server = server;
    m.seen = m.itemSeen = false;
    m.rounds = rounds;
    m.lying = 0.f;
    m.lyingT = 0.f;
    m.index.store(index, std::memory_order_relaxed);
}

int VR::PulledRounds(int index) const
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (const PulledMagItem& m : m_PulledMags)
        if (index > 0 && m.index.load(std::memory_order_relaxed) == index)
            return m.rounds;
    return 0;
}

void VR::NotePulledMagDrawn(int index, const float bone[12], int shells, float itemSize, int part)
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (PulledMagItem& m : m_PulledMags)
        if (index > 0 && m.index.load(std::memory_order_relaxed) == index)
        {
            std::memcpy(m.drawn, bone, sizeof(m.drawn));
            m.shells = shells;
            m.part = part;
            m.itemSize = itemSize;
            m.seen = true;
        }
}

bool VR::PulledMagDrawn(int index, float bone[12], int& shells, float* itemSize, int* part) const
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (const PulledMagItem& m : m_PulledMags)
        if (index > 0 && m.seen && m.index.load(std::memory_order_relaxed) == index)
        {
            std::memcpy(bone, m.drawn, sizeof(m.drawn));
            shells = m.shells;
            if (part)
                *part = m.part;
            if (itemSize)
                *itemSize = m.itemSize;
            return true;
        }
    return false;
}

bool VR::MagazineWentInGun(int entityIndex) const
{
    return entityIndex > 0 && m_MagInGun.load(std::memory_order_acquire) == entityIndex
        && GetTickCount() - m_MagInGunMs.load(std::memory_order_relaxed) < 1000;
}

unsigned VR::HeldMagTaken(unsigned seen, float bone[12]) const
{
    const unsigned n = m_MagTaken.load(std::memory_order_acquire);
    if (n == seen || GetTickCount() - m_MagInGunMs.load(std::memory_order_relaxed) > 150)
        return 0;
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    std::memcpy(bone, m_MagTakenAt, sizeof(m_MagTakenAt));
    return n;
}

bool VR::DroppedGunEmptied(int entityIndex) const
{
    for (const EmptiedGun& g : m_EmptiedGuns)
        if (entityIndex > 0 && g.index.load(std::memory_order_acquire) == entityIndex)
            return true;
    for (const StandIn& s : m_StandIns)
        if (entityIndex > 0 && s.gun.load(std::memory_order_acquire) == entityIndex)
            return true;
    return false;
}

const VR::StandIn* VR::StandInOf(const void* item) const
{
    for (const StandIn& s : m_StandIns)
        if (item && s.gun.load(std::memory_order_relaxed) && s.itemEnt == item && m_StandInEpoch == m_LoadEpoch)
            return &s;
    return nullptr;
}

bool VR::GunHasStandIn(const void* gun) const
{
    for (const StandIn& s : m_StandIns)
        if (gun && s.gun.load(std::memory_order_relaxed) && s.gunEnt == gun && m_StandInEpoch == m_LoadEpoch)
            return true;
    return false;
}

void VR::EndStandIn(StandIn& s, void* player, const char* why)
{
    Game::logMsg("Put away: magazine %d out of the map's gun %d: %s", s.item, s.gun.load(std::memory_order_relaxed), why);
    if (m_Game->ServerEntityByIndex(s.item) == s.itemEnt)
        SendEntityInput(s.itemEnt, "Kill", player);
    s.gun.store(0, std::memory_order_release);
    s.item = 0;
    s.gunEnt = s.itemEnt = nullptr;
    s.spent = false;
}

void VR::StandInServerTick(void* player, double now)
{
    if (m_StandInEpoch != m_LoadEpoch)
    {
        m_StandInEpoch = m_LoadEpoch;
        for (StandIn& s : m_StandIns)   // entities of another world now; one that was saved: AmmoDropServerTick
        {
            s.gun.store(0, std::memory_order_release);
            s.item = 0;
            s.gunEnt = s.itemEnt = nullptr;
            s.spent = false;
        }
    }
    for (StandIn& s : m_StandIns)
    {
        const int gun = s.gun.load(std::memory_order_relaxed);
        if (!gun)
            continue;
        const bool gunThere = m_Game->ServerEntityByIndex(gun) == s.gunEnt;
        if (s.spent)
        {
            // It went straight into the gun in the hand, its rounds are in the reserve already (CreditDroppedMagazine). The map's
            // gun goes by its own touch, with an empty reserve (it stays when the player has no room) that is put back.
            int type = -1, have = 0;
            const int off = gunThere ? (ItemAmmoRoom(s.gunEnt, player, m_Game, &type), Offsets::kServerPlayer_Ammo + type * 4) : 0;
            if (gunThere && type >= 0 && type < 32 && ReadAt(player, off, have) && m_Game->WriteServerReserve(type, 0))
            {
                const uintptr_t touch = ServerBase() + Offsets::kCBasePickup_PickupTouch_Server;
                t_TakingPickup = true;
                BMVR_TRY { reinterpret_cast<void(__thiscall*)(void*, void*)>(touch)(s.gunEnt, player); }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
                t_TakingPickup = false;
                m_Game->WriteServerReserve(type, have);
            }
            // Still there: never its rounds twice.
            if (gunThere && m_Game->ServerEntityByIndex(gun) == s.gunEnt && !(IntField(s.gunEnt, DataMapOf(s.gunEnt), "m_iEFlags", 0) & kEFL_KILLME))
                SendEntityInput(s.gunEnt, "Kill", player);
            int now = -1;
            ReadAt(player, off, now);
            Game::logMsg("Put away: the map's gun %d is spent, reserve %d -> %d (its rounds are in already)", gun, have, now);
            EndStandIn(s, player, "went into the gun in the hand");
            continue;
        }
        if (HeavyProps::HeldIn(0).index == s.item || HeavyProps::HeldIn(1).index == s.item)
            s.heldT = now;
        constexpr double kGoneMs = 750.0;   // also from hand to hand, and until the new one is in the hand
        if (m_Game->ServerEntityByIndex(s.item) != s.itemEnt)
            EndStandIn(s, player, "gone, the rounds stay in the gun");
        else if (!gunThere)
            EndStandIn(s, player, "the gun is gone");
        else if (now - s.heldT > kGoneMs)
            EndStandIn(s, player, "let go, back in the gun");
    }
}

// Use pressed with an item lit for that hand: into the hand with it. False = not one of these, taken at once as before.
// A red one too, also with "Both": it can be held and let go, its place for putting away says no.
bool VR::StashOnUsePress(int h)
{
    int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
    if (FreeBarInHand(h))
        return false;
    int index = m_PickupTarget[s].load(std::memory_order_acquire);
    const int red = index ? 0 : RefusedForPress(h);
    if (red)
        index = red;
    else if (!bmvr::StashOn())
        return false;
    // Lit for the other hand only: the hand that presses gets it (user 2026-12-26: it flew to the other one and was used).
    if (!index && (s == 0 || GunHandBare()) && !HandsNow().Full(h))
    {
        s = 1 - s;
        index = m_PickupTarget[s].load(std::memory_order_acquire);
    }
    if (!index || (!red && m_PickupTargetCarry[s].load(std::memory_order_relaxed)) || m_StashPull || m_StashWait)
        return false;
    void* ent = m_Game->ServerEntityByIndex(index);
    void* player = ServerPlayer(m_Game);
    if (!ent || !player)
        return false;
    char cls[64];
    ClassName(ent, cls);
    const StashPlace place = ItemStashPlace(index);
    const DroppedGun::Def* dropped = DroppedGun::Of(cls);
    if (dropped && !(bmvr::StashOn() && OwnsWeapon(player, dropped->weapon, m_Game) && AmmoZoneName()))
        dropped = nullptr;
    // Its magazine or shells come straight out of the lying gun.
    if (dropped)
    {
        m_StashPull = index;
        m_StashPullHand = h;
        m_StashPullT = NowMs();
    }
    else if (place == StashPlace::None || !TakeItemInHand(h, index))
    {
        static int s_logs;
        if (place != StashPlace::None && s_logs++ < 10)
            Game::logMsg("Put away: entity %d (%s) cannot be held, taken at once", index, cls);
        return false;
    }
    else
    {
        // The same magazine, whether out of a gun or off the floor.
        if (!std::strcmp(cls, "item_ammo_mp5") || !std::strcmp(cls, "item_ammo_glock") || !std::strcmp(cls, "item_ammo_crossbow"))
            NotePulledMag(index, ent);
        Game::logMsg("Put away: entity %d (%s) into the %s hand, goes to the %s%s", index, cls, h == 0 ? "left" : "right",
            place == StashPlace::Pouch ? "ammo pouch" : "chest", red ? " (red: no use for it now)" : "");
    }
    m_PickupSuppressIndex.store(index, std::memory_order_relaxed);
    m_PickupSuppressMs.store(GetTickCount(), std::memory_order_relaxed);
    if (m_PickupTarget[1 - s].load(std::memory_order_acquire) == index)
    {
        m_PickupTarget[1 - s].store(0, std::memory_order_release);
        EndPickupGlowNow(1 - s);
    }
    EndPickupGlowNow(s);
    if (red)
        return true;   // no hint where to put it
    if (place == StashPlace::Chest)
        ShowUsageHint(UsageHint::StashHealth, "PUT AWAY AT YOUR CHEST");
    else if (place == StashPlace::Pouch && !IsEmptyMagazine(index))
        ShowAmmoZoneHint(UsageHint::StashAmmo, "PUT AWAY");
    return true;
}

void VR::StashPutAway(int h, int index)
{
    m_StashPut[h] = index;
}

void VR::StashServerTick(void* player)
{
    if (!player || !m_Game)
        return;
    const double now = NowMs();
    for (EmptiedGun& g : m_EmptiedGuns)
        if (const int i = g.index.load(std::memory_order_relaxed); i && m_Game->ServerEntityByIndex(i) != g.server)
            g.index.store(0, std::memory_order_release);
    for (PulledMagItem& m : m_PulledMags)
        if (const int i = m.index.load(std::memory_order_relaxed); i && m_Game->ServerEntityByIndex(i) != m.server)
            m.index.store(0, std::memory_order_relaxed);
    StandInServerTick(player, now);
    if (!bmvr::StashOn())
        m_StashPull = m_StashWait = 0;
    if (!bmvr::HeldItemsOn())
        return;
    // Lying guns with nothing in them (also after a load).
    for (const PickupCand& c : m_PickupCands)
    {
        char cls[64];
        if (!c.carry && CandLives(c) && DroppedGun::Of(ClassName(c.server, cls))
            && IntField(c.server, DataMapOf(c.server), "m_iClip1", 1) == 0)
            NoteEmptiedGun(c.index, c.server);
        else
            for (EmptiedGun& g : m_EmptiedGuns)   // a new one has no rounds for a moment
                if (g.index.load(std::memory_order_relaxed) == c.index)
                    g.index.store(0, std::memory_order_release);
    }
    // Held: the player's body touching it does not take it.
    auto noteHeld = [&](int index, void* (&held)[2], double& t) {
        void* ent = index > 0 ? m_Game->ServerEntityByIndex(index) : nullptr;
        const void* map = ent ? DataMapOf(ent) : nullptr;
        PickupTaker taker;
        if (map && FindPickupTaker(ent, FindField(map, "m_pfnTouch", kFieldFunction), taker))
        {
            held[0] = ent;
            held[1] = taker.item;
            t = now;
        }
    };
    for (int h = 0; h < 2; ++h)
        noteHeld(HeavyProps::HeldIn(h).index, m_StashHeld[h], m_StashHeldT[h]);
    bool gunLeft = false;
    if (const int gun = HeldGun(gunLeft))
    {
        m_StashGun = m_Game->ServerEntityByIndex(gun);
        m_StashGunT = now;
    }
    // Let go at its place.
    for (int h = 0; h < 2; ++h)
        if (const int index = std::exchange(m_StashPut[h], 0))
        {
            const int s = (h == 0) != bmvr::g_LeftHanded ? 0 : 1;
            TakePickup(player, index, s);
            const bool taken = m_PickupResult[s].load(std::memory_order_relaxed) == 1;
            Game::logMsg("Put away: entity %d %s", index, taken ? "taken" : "not needed, it drops");
        }
    // A magazine asked for: a real ammo item, put where the gun lies.
    if (const int gun = std::exchange(m_StashPull, 0))
    {
        void* ent = m_Game->ServerEntityByIndex(gun);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        char cls[64];
        const int clipOff = map ? FindField(map, "m_iClip1", kFieldInteger) : -1;
        int rounds = 0, type = -1;
        Vector at{};
        QAngle ang{};
        void* mag = nullptr;
        const char* why = nullptr;
        const DroppedGun::Def* def = map ? DroppedGun::Of(ClassName(ent, cls)) : nullptr;
        const bool placed = def && DroppedGun::Placed(cls);
        StandIn* stand = nullptr;
        for (StandIn& s : m_StandIns)
            if (placed && !stand && !s.gun.load(std::memory_order_relaxed))
                stand = &s;
        if (placed)
            ItemAmmoRoom(ent, player, m_Game, &type, &rounds);
        if (!def)
            why = "the gun is gone";
        else if (placed && (!stand || GunHasStandIn(ent)))
            why = "its rounds are in a hand";
        else if ((!placed && !ReadAt(ent, clipOff, rounds)) || rounds <= 0)
            why = "no rounds in it";
        else if (!ReadAt(ent, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), at) || !ReadAt(ent, FindField(map, "m_angAbsRotation", kFieldVector), ang))
            why = "no place";
        for (const PickupCand& c : m_PickupCands)
            if (c.index == gun)
                at = c.centre;
        bool left = false;
        if (HeldGun(left) == gun)
            GunMagazineAt(gun, at);
        int index = 0;
        if (!why && (mag = SpawnAmmoItem(player, def->ammo, def->drawn, OnBlueShiftMap() ? def->lengthShift : def->length, rounds, at, ang,
                Vector(0.f, 0.f, 0.f), index, why)) != nullptr)
        {
            m_StashWait = index;
            m_StashPullT = now;
            if (stand)
            {
                WriteAt(mag, FindField(DataMapOf(mag), "m_iHealth", kFieldInteger), kMagMark | kStandInBit | std::clamp(rounds, 0, 255));
                stand->item = index;
                stand->gunEnt = ent;
                stand->itemEnt = mag;
                stand->heldT = now;
                stand->spent = false;
                stand->gun.store(gun, std::memory_order_release);
            }
            else
            {
                WriteAt(ent, clipOff, 0);
                NoteEmptiedGun(gun, ent);
            }
            m_StashHeld[m_StashPullHand][0] = m_StashHeld[m_StashPullHand][1] = mag;
            m_StashHeldT[m_StashPullHand] = now;
            Game::logMsg("Put away: %s with %d rounds out of gun %d (%s) = entity %d", def->ammo, rounds, gun, cls, m_StashWait);
        }
        if (why)
            Game::logMsg("Put away: no magazine out of entity %d: %s", gun, why);
    }
    else if (m_StashWait && now - m_StashPullT > 30.0)
    {
        // There on the client too, and moved by the physics once.
        if (m_Game->GetClientEntity(m_StashWait) && TakeItemInHand(m_StashPullHand, m_StashWait))
        {
            m_StashWait = 0;
            ShowAmmoZoneHint(UsageHint::StashAmmo, "PUT AWAY");
        }
        else if (now - m_StashPullT > 500.0)
        {
            Game::logMsg("Put away: magazine %d did not get to the hand", m_StashWait);
            m_StashWait = 0;
        }
    }
}

// A real ammo item with `rounds` in it, at a place and with a speed; drawn as the gun's own magazine (vr_pulled_mag_draw.h).
void* VR::SpawnAmmoItem(void* player, const char* cls, float drawn, float length, int rounds, const Vector& at, const QAngle& ang,
    const Vector& vel, int& index, const char*& why)
{
    const uintptr_t give = ServerBase() + Offsets::kCBasePlayer_GiveNamedItem_Server;
    void* mag = nullptr;
    if (!BMVR_OFFSET_OK(kCBasePlayer_GiveNamedItem_Server)
        || reinterpret_cast<uintptr_t>(Vfn(player, Offsets::kServerPlayer_GiveNamedItemVt)) != give)
    {
        why = "GiveNamedItem is not where it was";
        return nullptr;
    }
    t_SpawningMag = true;
    BMVR_TRY
    {
        using Fn = void*(__thiscall*)(void*, const char*, int, int, int, int);
        mag = reinterpret_cast<Fn>(give)(player, cls, 0, -1, -1, 0);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { mag = nullptr; }
    t_SpawningMag = false;
    const void* mm = mag ? DataMapOf(mag) : nullptr;
    std::uint32_t handle = 0;
    if (!mm || !ReadAt(mag, Offsets::kServerEntity_RefEHandle, handle)
        || m_Game->ServerEntityByIndex(static_cast<int>(handle & Offsets::kEHandleEntryMask)) != mag)
    {
        why = "no magazine made";
        return nullptr;
    }
    index = static_cast<int>(handle & Offsets::kEHandleEntryMask);
    // The size of what the hand holds, and of the item where the gun's own magazine cannot be drawn. As long as the one pulled out of
    // the gun in hand (user 2026-12-26: it was tiny): that one is 8.52 units in v_mp5 and drawn at the guns' scale, this model
    // 14.89 (Blue Shift's 10.89). The game applies the scale twice to it (0.5 drew with bones of length 0.25), so the square root.
    WriteAt(mag, FindField(mm, "m_flModelScale", kFieldFloat), std::sqrt(bmvr::g_ViewmodelScale * drawn / length));
    WriteAt(mag, FindField(mm, "m_iHealth", kFieldInteger), kMagMark | std::clamp(rounds, 0, 255));
    // The game's shadow is a blob as large as the whole item (user 2026-12-28).
    if (const int fx = FindField(mm, "m_fEffects", kFieldInteger); fx > 0)
        WriteAt(mag, fx, IntField(mag, mm, "m_fEffects", 0) | kEfNoShadow);
    void* phys = nullptr;
    ReadAt(mag, FindField(mm, "m_pPhysicsObject", kFieldCustom), phys);
    // Its impact is that of a 5 kg box: StepDroppedMags plays a light one.
    VrPhys::SetImpactCalls(phys, false);
    if (!phys || !VrPhys::SetPosition(phys, at, ang) || !VrPhys::SetVelocity(phys, vel))
        Game::logMsg("Magazine item: %s starts at the player (physics object %p)", cls, phys);
    NotePulledMag(index, mag, rounds);
    return mag;
}

VR::MagTouch VR::BeginMagTouch(void* item, void* other) const
{
    MagTouch t;
    if (!m_Game || !item || !other || other != ServerPlayer(m_Game) || (t.rounds = MarkedRounds(item)) <= 0)
        return t;
    ItemAmmoRoom(item, other, m_Game, &t.type);
    if (t.type < 0 || t.type >= 32 || AmmoRoom(other, t.type, &t.most) < 0
        || !ReadAt(other, Offsets::kServerPlayer_Ammo + t.type * 4, t.before))
        return MagTouch{};
    t.player = other;
    return t;
}

void VR::EndMagTouch(const MagTouch& t) const
{
    const int off = Offsets::kServerPlayer_Ammo + t.type * 4;
    int after = t.before;
    if (!t.player || !ReadAt(t.player, off, after) || after <= t.before)
        return;
    const int want = std::min(t.before + t.rounds, std::max(t.most, t.before));
    if (want != after)
        m_Game->WriteServerReserve(t.type, want);
    Game::logMsg("Magazine item: %d rounds in it, reserve %d -> %d (the item alone: %d)", t.rounds, t.before, want, after);
}

int VR::CreditDroppedMagazine(void* player, void* item)
{
    const int rounds = MarkedRounds(item);
    void* gun = m_Game ? m_Game->ServerActiveWeapon() : nullptr;
    int type = -1, have = 0;
    if (MarkedStandIn(item) && !StandInOf(item))
        return 0;
    if (rounds <= 0 || !player || !gun || !ReadAt(gun, Offsets::kServerWeapon_PrimaryAmmoType, type) || type < 0 || type >= 32
        || !ReadAt(player, Offsets::kServerPlayer_Ammo + type * 4, have) || have < 0)
        return 0;
    // Past a full reserve only by what the gun still takes out of it. All of it left 166 of 150 behind: the rounds of the
    // magazine before are still in the gun's count, so the reload took 15 for a magazine of 30 (user's log 2026-12-30).
    int most = 0, clip = -1, want = have + rounds;
    if (AmmoRoom(player, type, &most) >= 0 && most > 0)
    {
        const int out = ReadAt(gun, Offsets::kServerWeapon_Clip1, clip) && clip >= 0 ? std::max(0, m_MagOutMax.load(std::memory_order_relaxed) - clip) : 0;
        want = std::max(have, std::min(want, most + out));
    }
    if (!m_Game->WriteServerReserve(type, want))
        return 0;
    WriteAt(item, FindField(DataMapOf(item), "m_iHealth", kFieldInteger), kMagMark);   // empty until it is gone
    for (StandIn& s : m_StandIns)
        if (&s == StandInOf(item))
            s.spent = true;
    Game::logMsg("Magazine item: %d rounds in it, reserve %d -> %d (gun %d, most %d)", rounds, have, want, clip, most);
    return rounds;
}

bool VR::IsEmptyMagazine(int index) const
{
    return index > 0 && m_Game && MarkedRounds(m_Game->ServerEntityByIndex(index)) == 0;
}

bool VR::DroppedMagWaits(void* item) const
{
    if (bmvr::g_PickupMode < 0.5f)
        return true;   // the hands take it
    // Not at once: it would be back before it lay on the floor.
    for (const DroppedMag& d : m_DroppedMags)
        if (d.server == item && d.index && m_DroppedMagEpoch == m_LoadEpoch)
            return !d.away;
    return false;
}

bool VR::DropsAmmoItems(int weapon) const
{
    AmmoItem::Def def;
    return bmvr::MagDropItems() && m_Game && AmmoItem::Of(weapon, def) && BMVR_OFFSET_OK(kCBasePlayer_GiveNamedItem_Server);
}

bool VR::DropAmmoItem(int weapon, int rounds, int fromReserve, unsigned dropTick, bool fromHand, bool orEmpty)
{
    void* player = ServerPlayer(m_Game);
    void* gun = m_Game ? m_Game->ServerActiveWeapon() : nullptr;
    AmmoDrop d;
    if (!player || !gun || !ReadAt(gun, Offsets::kServerWeapon_PrimaryAmmoType, d.type) || d.type < 0 || d.type >= 32)
        d.type = -1;
    int have = 0;
    const int off = Offsets::kServerPlayer_Ammo + d.type * 4;
    if (d.type >= 0 && fromReserve > 0 && ReadAt(player, off, have) && have > 0)
        if (const int take = std::min(have, fromReserve); m_Game->WriteServerReserve(d.type, have - take))
            rounds += take;
    if (rounds <= 0 && !orEmpty)
        return false;
    d.weapon = weapon;
    d.rounds = rounds;
    d.tick = dropTick;
    d.epoch = m_LoadEpoch;
    d.asked = NowMs();
    QAngle none{};
    if (!fromHand || !CarryHandPose(!bmvr::g_LeftHanded, d.at, none))
        d.at = GetRecommendedViewmodelAbsPos(BodyOrigin());
    m_AmmoDrops.push_back(d);
    return rounds > 0;
}

void VR::NoteMagFree(unsigned dropTick, const float bone[12], const Vector& vel, const Vector& body)
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (const MagFree& f : m_MagFree)
        if (f.tick == dropTick)
            return;
    MagFree& f = m_MagFree[m_MagFreeNext++ % std::size(m_MagFree)];
    f.tick = dropTick;
    std::memcpy(f.bone, bone, sizeof(f.bone));
    f.vel = vel;
    f.body = body;
    f.t = NowMs();
}

void VR::NoteMagFallDrawn(unsigned dropTick)
{
    m_FallDrawnMs.store(GetTickCount(), std::memory_order_relaxed);
    m_FallDrawnTick.store(dropTick, std::memory_order_release);
}

// The falling drawing keeps the gun's or hand's speed and its angle; the item, new at the player and moved there, turned and
// swung into place where it took over at once (user 2026-12-28).
bool VR::EjectedMagOnItsWay() const
{
    constexpr unsigned kLongest = 450;   // out of view its item is never drawn
    const unsigned tick = MagReload::g_DropTick.load(std::memory_order_relaxed);
    if (!tick || MagReload::g_DropFrom.load(std::memory_order_relaxed) != 0 || GetTickCount() - tick >= kLongest
        || m_DropSeenTick.load(std::memory_order_acquire) == tick)
        return false;
    for (const AmmoDrop& d : m_AmmoDrops)
        if (d.tick == tick)
            return true;
    return DropHasItem(tick);
}

bool VR::DroppedMagStillFalls(int entityIndex)
{
    if (entityIndex <= 0 || m_DropItemIndex.load(std::memory_order_acquire) != entityIndex)
        return false;
    const unsigned tick = m_DropItemTick.load(std::memory_order_acquire);
    m_DropSeenTick.store(tick, std::memory_order_release);
    if (m_DropDrawnTick.load(std::memory_order_relaxed) == tick)
        return false;
    // The next one is in the hand already: the reload's drawing is that one now.
    const bool taken = MagReload::g_State.load(std::memory_order_relaxed) == MagReload::kInHand;
    constexpr unsigned kShownLateMs = 100, kDrawnMs = 60;
    const unsigned now = GetTickCount(), land = m_DropLandMs.load(std::memory_order_relaxed);
    if (!taken && m_FallDrawnTick.load(std::memory_order_acquire) == tick && now - m_FallDrawnMs.load(std::memory_order_relaxed) < kDrawnMs
        && !(land && now - land >= kShownLateMs))
        return true;
    m_DropDrawnTick.store(tick, std::memory_order_release);
    return false;
}

void VR::NotePulledItemDrawn(int index, const float bone[12])
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (PulledMagItem& m : m_PulledMags)
        if (index > 0 && m.index.load(std::memory_order_relaxed) == index)
        {
            m.itemSeen = bmvr::seh::CopyGuarded(m.item, bone, sizeof(m.item));
        }
}

bool VR::PulledItemDrawn(int index, float bone[12]) const
{
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (const PulledMagItem& m : m_PulledMags)
        if (index > 0 && m.itemSeen && m.index.load(std::memory_order_relaxed) == index)
        {
            std::memcpy(bone, m.item, sizeof(m.item));
            return true;
        }
    return false;
}

namespace
{
    // The falling drawing's path (hooks.cpp, `fall`): t seconds after it went free.
    constexpr float kFallGravity = MagReload::kItemFallGravity, kFallTau = 0.25f;
    float WalkFades() { return 1.f - std::clamp(bmvr::g_DroppedMagWalkCarry, 0.f, 1.f); }
    Vector FallSpeed(const Vector& v, const Vector& body, float t)
    {
        return v - body * (WalkFades() * (1.f - std::exp(-t / kFallTau))) - Vector(0.f, 0.f, kFallGravity * t);
    }
    Vector FallWay(const Vector& v, const Vector& body, float t)
    {
        return v * t - body * (WalkFades() * (t - kFallTau * (1.f - std::exp(-t / kFallTau)))) - Vector(0.f, 0.f, 0.5f * kFallGravity * t * t);
    }
    constexpr double kShownLate = 0.1;   // s: the client shows the item so much later
}

float VR::PulledMagLying(int index)
{
    const bool held = HeavyProps::HeldIn(0).index == index || HeavyProps::HeldIn(1).index == index;
    const float t = OverlaySeconds();
    std::lock_guard<std::mutex> lock(m_GunMagLock);
    for (PulledMagItem& m : m_PulledMags)
        if (index > 0 && m.index.load(std::memory_order_relaxed) == index)
        {
            const float step = std::clamp(t - m.lyingT, 0.f, 0.1f) * 4.f;
            m.lyingT = t;
            return m.lying = std::clamp(m.lying + (held ? -step : step), 0.f, 1.f);
        }
    return 0.f;
}

// The game's props fall with 600 u/s^2, half again as fast as real things (and as the magazine falling off the gun is drawn):
// these fall slower (MagReload::kItemFallGravity) until they hit something: they bounced as if they were light after that
// (user 2026-12-28). There, a light sound.
void VR::StepDroppedMags(double now)
{
    const float dt = static_cast<float>((now - std::exchange(m_MagFallT, now)) * 0.001);
    const bool step = dt > 0.f && dt < 0.1f;
    float gravity = 600.f;
    bool asked = false;
    // No more on the falling drawing's path; caught: that drawing ends at once.
    const auto landed = [&](DroppedMag& d, bool caught) {
        if (const unsigned tick = std::exchange(d.tick, 0u); tick && m_DropItemTick.load(std::memory_order_relaxed) == tick)
        {
            m_DropLandMs.store(std::max(GetTickCount(), 1ul), std::memory_order_relaxed);
            if (caught)
                m_DropDrawnTick.store(tick, std::memory_order_release);
        }
    };
    for (DroppedMag& d : m_DroppedMags)
    {
        if (!d.index || m_Game->ServerEntityByIndex(d.index) != d.server)
            continue;
        if (HeavyProps::HeldIn(0).index == d.index || HeavyProps::HeldIn(1).index == d.index)
        {
            d.moving = d.hit = false;
            d.heldT = now;
            landed(d, true);
            continue;
        }
        void* phys = nullptr;
        Vector v{};
        if (!ReadAt(d.server, FindField(DataMapOf(d.server), "m_pPhysicsObject", kFieldCustom), phys) || !phys || !VrPhys::GetVelocity(phys, v))
        {
            d.moving = false;
            continue;
        }
        if (!asked && (asked = true))
            m_Game->GetConVarFloat("sv_gravity", gravity);
        const float hit = d.moving && step ? (v - d.v + Vector(0.f, 0.f, gravity * dt)).Length() : 0.f;
        constexpr float kHit = 35.f;
        d.hit = d.hit || hit > kHit;
        if (constexpr float kHeard = 60.f; hit > kHeard && now - d.heldT > 150.0 && now - d.soundT > 120.0)
        {
            d.soundT = now;
            static const char* const kShell[3] = { "weapons/fx/tink/shotgun_shell1.wav", "weapons/fx/tink/shotgun_shell2.wav",
                "weapons/fx/tink/shotgun_shell3.wav" };
            static const char* const kMag[3] = { "physics/metal/weapon_impact_soft1.wav", "physics/metal/weapon_impact_soft2.wav",
                "physics/metal/weapon_impact_soft3.wav" };
            char cls[64];
            const char* name = ClassName(d.server, cls);
            const bool shell = name && std::strcmp(name, "item_ammo_shotgun") == 0;
            Vector at{};
            QAngle ang{};
            const float away = VrPhys::GetPosition(phys, at, ang) ? (at - BodyOrigin()).Length() : 0.f;
            const float volume = std::clamp(hit / 250.f, 0.25f, 1.f) * (shell ? 0.6f : 0.35f) * std::clamp(1.f - (away - 80.f) / 500.f, 0.f, 1.f);
            if (volume > 0.02f)
                m_Game->PlayUiSound((shell ? kShell : kMag)[static_cast<unsigned>(now) % 3], volume);
        }
        const float t = static_cast<float>((now - d.freeT) * 0.001 + kShownLate);
        if (constexpr float kLongest = 3.f; d.tick && (hit > kHit || t > kLongest))
            landed(d, false);
        // Not one that lies: it would never come to rest.
        if (d.tick && step)
        {
            const Vector still(0.f, 0.f, 0.f);
            v = FallSpeed(d.v0, d.body, t + 0.5f * dt) + Vector(0.f, 0.f, gravity * dt);   // the step takes that off first
            VrPhys::SetVelocity(phys, v, &still);
        }
        else if (step && !d.hit && std::fabs(v.z) > 25.f)
        {
            v.z += gravity * (1.f - kFallGravity / 600.f) * dt;
            VrPhys::SetVelocity(phys, v);
        }
        d.v = v;
        d.moving = true;
    }
}

void VR::AmmoDropServerTick(void* player)
{
    if (!player || !m_Game)
        return;
    const double now = NowMs();
    if (m_DroppedMagEpoch != m_LoadEpoch)
    {
        m_DroppedMagEpoch = m_LoadEpoch;
        for (DroppedMag& d : m_DroppedMags)
            d = DroppedMag{};
        m_AmmoDrops.clear();   // the loaded game has its rounds
    }
    StepDroppedMags(now);
    if (now - m_MagMarkT > 250.0)
    {
        m_MagMarkT = now;
        // Gone: its index may be another thing's soon.
        for (PulledMagItem& m : m_PulledMags)
            if (const int i = m.index.load(std::memory_order_relaxed); i && m_Game->ServerEntityByIndex(i) != m.server)
                m.index.store(0, std::memory_order_relaxed);
        // Lying since before a load: known again.
        for (const PickupCand& c : m_PickupCands)
            if (!c.carry && !IsPulledMagazine(c.index) && CandLives(c))
                if (MarkedStandIn(c.server))
                {
                    // Out of a save or another map: its rounds are in the gun it came from.
                    Game::logMsg("Put away: magazine %d out of a map's gun, from before a load: cleared away", c.index);
                    SendEntityInput(c.server, "Kill", player);
                }
                else if (const int rounds = MarkedRounds(c.server); rounds >= 0)
                {
                    NotePulledMag(c.index, c.server, rounds);
                    for (DroppedMag& d : m_DroppedMags)
                        if (!d.index)
                        {
                            d = { c.index, c.server, true, now };
                            break;
                        }
                }
        Vector me{}, at{};
        const void* pm = DataMapOf(player);
        const bool here = pm && ReadAt(player, FindField(pm, "m_vecAbsOrigin", kFieldPositionVector), me);
        for (DroppedMag& d : m_DroppedMags)
        {
            if (d.index && m_Game->ServerEntityByIndex(d.index) != d.server)
                d = DroppedMag{};
            // An empty one is cleared away (user 2026-12-28): a minute after it was last in a hand, once the player is some 5 m
            // off; after three in any case.
            const bool empty = d.index && MarkedRounds(d.server) == 0;
            if (empty && (HeavyProps::HeldIn(0).index == d.index || HeavyProps::HeldIn(1).index == d.index))
                d.t = now;
            else if (const void* em = empty && here && now - d.t > 60000.0 ? DataMapOf(d.server) : nullptr;
                em && (now - d.t > 180000.0 || (ReadAt(d.server, FindField(em, "m_vecAbsOrigin", kFieldPositionVector), at) && (at - me).Length() > 200.f)))
            {
                SendEntityInput(d.server, "Kill", player);
                Game::logMsg("Magazine item: empty one, entity %d, cleared away", d.index);
                d = DroppedMag{};
            }
            if (const void* dm = d.index && !d.away && here ? DataMapOf(d.server) : nullptr;
                dm && ReadAt(d.server, FindField(dm, "m_vecAbsOrigin", kFieldPositionVector), at))
                d.away = std::hypot(at.x - me.x, at.y - me.y) > 60.f;
        }
    }
    for (size_t i = 0; i < m_AmmoDrops.size();)
    {
        const AmmoDrop d = m_AmmoDrops[i];
        MagFree f;
        {
            std::lock_guard<std::mutex> lock(m_GunMagLock);
            for (const MagFree& m : m_MagFree)
                if (m.tick == d.tick)
                    f = m;
        }
        // Out of the gun it slides along the well first (0.16 s); not drawn: from the hand.
        if (!f.tick && now - d.asked < 400.0)
        {
            ++i;
            continue;
        }
        m_AmmoDrops.erase(m_AmmoDrops.begin() + static_cast<ptrdiff_t>(i));
        AmmoItem::Def def;
        const char* why = nullptr;
        void* mag = nullptr;
        int index = 0;
        Vector centre = d.at, v(0.f, 0.f, 0.f);
        FingerFit::M34 pose;   // the item's axes in the world
        const bool known = AmmoItem::Of(d.weapon, def);
        if (known && f.tick)
        {
            const float* b = f.bone;
            const float* g = def.gunMid;
            float axis[3][3]{};
            bool ok = true;
            for (int c = 0; c < 3; ++c)
            {
                const float len = std::sqrt(b[c] * b[c] + b[4 + c] * b[4 + c] + b[8 + c] * b[8 + c]);
                ok = ok && len > 1e-4f;
                for (int r = 0; r < 3; ++r)
                    axis[r][c] = ok ? b[r * 4 + c] / len : 0.f;
            }
            if (ok)
            {
                for (int r = 0; r < 3; ++r)
                    for (int k = 0; k < 3; ++k)
                        pose.m[r][k] = axis[r][0] * def.rot[k][0] + axis[r][1] * def.rot[k][1] + axis[r][2] * def.rot[k][2];
                centre = Vector(b[0] * g[0] + b[1] * g[1] + b[2] * g[2] + b[3], b[4] * g[0] + b[5] * g[1] + b[6] * g[2] + b[7],
                    b[8] * g[0] + b[9] * g[1] + b[10] * g[2] + b[11]);
                v = f.vel;
            }
        }
        // Never behind a wall the hand or gun went through; then on to where the falling drawing will be when the player sees
        // the item (the client shows it ~0.1 s late).
        const Vector from = SightStart(m_Game, GetViewOrigin(BodyOrigin()), centre);
        const float ahead = f.tick ? std::clamp(static_cast<float>((now - f.t) * 0.001 + kShownLate), 0.f, 0.4f) : 0.f;
        const Vector to = from + FallWay(v, f.body, ahead);
        Vector at = to;
        Vector speed = FallSpeed(v, f.body, ahead);
        bool falls = f.tick && (from - centre).Length() < 0.5f;   // as it is drawn; else the item is shown at once
        CGameTrace tr{};
        const float way = (to - from).Length();
        if (way > 0.1f)
            TraceSight(m_Game, from, to, tr);
        if (way > 0.1f && !tr.startsolid && tr.fraction < 1.f)
        {
            at = from + (to - from) * std::max(tr.fraction - 4.f / way, 0.f);
            speed = speed * 0.3f;
            falls = false;
        }
        else if (way > 0.1f && tr.startsolid)
        {
            at = from;
            falls = false;
        }
        if (known)
        {
            const float size = bmvr::g_ViewmodelScale * def.drawn / (OnBlueShiftMap() ? def.lengthShift : def.length);
            float o[3];
            for (int r = 0; r < 3; ++r)
                o[r] = (pose.m[r][0] * def.itemMid[0] + pose.m[r][1] * def.itemMid[1] + pose.m[r][2] * def.itemMid[2]) * size;
            pose.m[0][3] = at.x - o[0];
            pose.m[1][3] = at.y - o[1];
            pose.m[2][3] = at.z - o[2];
            // Its collision model is larger than what is drawn: not partly in the floor from the start, it fell through.
            if (def.fit && def.fit->physCount)
            {
                const float up[3] = { pose.m[2][0], pose.m[2][1], pose.m[2][2] };
                const float low = pose.m[2][3] + PulledMag::PhysLow(*def.fit, up);
                CGameTrace floor{};
                TraceSight(m_Game, at, at - Vector(0.f, 0.f, 16.f), floor);
                if (const float z = at.z - 16.f * floor.fraction; !floor.startsolid && floor.fraction < 1.f && low < z + 0.5f)
                    pose.m[2][3] += z + 0.5f - low;
            }
            Vector origin{};
            QAngle ang{};
            HeavyProps::Unpose(pose, origin, ang);
            mag = SpawnAmmoItem(player, def.cls, def.drawn, OnBlueShiftMap() ? def.lengthShift : def.length, d.rounds, origin, ang, speed, index, why);
        }
        if (!mag)
        {
            int have = 0;
            const int off = Offsets::kServerPlayer_Ammo + d.type * 4;
            const bool back = d.type >= 0 && ReadAt(player, off, have) && m_Game->WriteServerReserve(d.type, have + d.rounds);
            Game::logMsg("Magazine item: none made (%s), %d rounds %s", why ? why : "no such gun", d.rounds, back ? "back to the reserve" : "lost");
            continue;
        }
        m_DropLandMs.store(falls ? 0 : std::max(GetTickCount(), 1ul), std::memory_order_relaxed);
        // The last one's index first: it may be in the hand, and hid with the new one's tick. A gone one's index can be the
        // new one's, which then is to be seen.
        m_DropItemIndex.store(0, std::memory_order_release);
        if (m_MagInGun.load(std::memory_order_relaxed) == index)
            m_MagInGun.store(0, std::memory_order_release);
        m_DropItemTick.store(d.tick, std::memory_order_release);
        m_DropItemIndex.store(index, std::memory_order_release);
        // Full: the oldest one lying goes, an empty one first, not one in the hand.
        DroppedMag* slot = nullptr;
        bool slotEmpty = false;
        for (DroppedMag& s : m_DroppedMags)
        {
            if (!s.index || m_Game->ServerEntityByIndex(s.index) != s.server)
            {
                slot = &s;
                s = DroppedMag{};
                break;
            }
            if (HeavyProps::HeldIn(0).index == s.index || HeavyProps::HeldIn(1).index == s.index)
                continue;
            const bool empty = MarkedRounds(s.server) == 0;
            if (!slot || (empty && !slotEmpty) || (empty == slotEmpty && s.t < slot->t))
            {
                slot = &s;
                slotEmpty = empty;
            }
        }
        if (slot && slot->index && MarkedRounds(slot->server) >= 0)
            SendEntityInput(slot->server, "Kill", player);
        if (slot)
        {
            *slot = { index, mag, false, now };
            slot->v = speed;
            slot->moving = true;
            if (falls)
            {
                slot->tick = d.tick;
                slot->v0 = v;
                slot->body = f.body;
                slot->freeT = f.t;
            }
        }
        Game::logMsg("Magazine item: %s with %d rounds = entity %d at %.0f %.0f %.0f, %.0f u/s (%s)", def.cls, d.rounds, index, at.x, at.y, at.z,
            speed.Length(), f.tick ? "as it fell" : "not drawn, at the hand");
    }
}

bool VR::GunHandFree() const
{
    const int hand = bmvr::g_LeftHanded ? 0 : 1;
    if (!(m_EmptyHands || !m_HasHeldWeapon) || m_OnGun || m_LadderActive.load(std::memory_order_relaxed) || PlayerDead())
        return false;
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    return !FreeBarInHand(hand) && !HandsNow().Full(hand) && !m_ValvePin[hand].valid && !m_BarPin[hand].valid
        && !(m_GrabUseEntityHeld && m_GrabHandLeft == bmvr::g_LeftHanded);
}

void VR::BeginWeaponTouch(WeaponTouch& t, void* item, void* other) const
{
    if (bmvr::g_AutoSwitchPickup < 0.5f || !m_IsVREnabled || t_SpawningMag || !m_Game || !item || !other || other != ServerPlayer(m_Game))
        return;
    const void* pm = DataMapOf(other);
    if (!t_TakingPickup)
    {
        // Only what the player picks up: not what is left to the game while the hands do that, nor what the map or the
        // console gives (made at the player's origin, see BlockWalkOverPickup).
        const void* map = DataMapOf(item);
        Vector at{}, me{};
        if (bmvr::g_PickupMode < 0.5f || !map || !pm
            || !ReadAt(item, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), at)
            || !ReadAt(other, FindField(pm, "m_vecAbsOrigin", kFieldPositionVector), me)
            || (std::fabs(at.x - me.x) < 1.f && std::fabs(at.y - me.y) < 1.f && (IntField(item, map, "m_spawnflags", 0) & 0x40000000)))
            return;
    }
    const int off = pm ? FindField(pm, "m_hMyWeapons", kFieldEHandle) : -1;
    if (off <= 0 || !GunHandFree())
        return;
    for (int i = 0; i < 48; ++i)
        if (!ReadAt(other, off + i * 4, t.had[i]))
            return;
    t.watch = true;
}

void VR::EndWeaponTouch(const WeaponTouch& t, void* player)
{
    if (!t.watch)
        return;
    const void* pm = DataMapOf(player);
    const int off = pm ? FindField(pm, "m_hMyWeapons", kFieldEHandle) : -1;
    for (int i = 0; off > 0 && i < 48; ++i)
    {
        std::uint32_t h = 0;
        if (!ReadAt(player, off + i * 4, h) || h == 0 || h == 0xFFFFFFFFu || std::find(std::begin(t.had), std::end(t.had), h) != std::end(t.had))
            continue;
        m_NewWeapon = static_cast<int>(h & Offsets::kEHandleEntryMask);
        m_NewWeaponMs = GetTickCount();
        return;
    }
}

void VR::NewWeaponStep()
{
    if (!m_NewWeapon || !m_Game)
        return;
    const int weapon = m_NewWeapon;
    const unsigned long ms = GetTickCount() - m_NewWeaponMs;
    if (ms > 1000 || !GunHandFree())
    {
        Game::logMsg("New weapon %d stays in the inventory: %s", weapon, ms > 1000 ? "the client never had it" : "the hand is no longer free");
        m_NewWeapon = 0;
        return;
    }
    Game::InventoryWeapon inv[48]{};
    const int n = m_Game->CollectInventoryWeapons(inv, 48);
    if (std::none_of(inv, inv + n, [&](const Game::InventoryWeapon& w) { return w.entityIndex == weapon; }))
        return;
    m_NewWeapon = 0;
    m_OffTriggerSpent = true;
    DrawWeapon(weapon);
    Game::logMsg("New weapon %d picked up with an empty hand: into the hand, %lu ms later", weapon, ms);
}

void VR::PickupServerTick(void* player)
{
    StashServerTick(player);
    AmmoDropServerTick(player);
    for (int s = 0; s < 2; ++s)
        if (const int index = m_PickupRequest[s].exchange(0, std::memory_order_acq_rel))
            TakePickup(player, index, s);
    NewWeaponStep();
    if (!bmvr::g_VrWristHud || !m_Game || !player)
        return;
    int type = -1, most = 0;
    if (void* gun = m_Game->ServerActiveWeapon(); gun && ReadAt(gun, Offsets::kServerWeapon_PrimaryAmmoType, type) && type >= 0)
        AmmoRoom(player, type, &most);
    m_AmmoMost.store(most, std::memory_order_relaxed);
}

// The item at hand s ([0] off, [1] gun hand): its own touch, with the player.
void VR::TakePickup(void* player, int index, int s)
{
    m_PickupResult[s].store(2, std::memory_order_release);
    if (!player || !m_Game || PlayerDead())   // died while it flew to the hand: it goes back
        return;
    const bool left = s == 0;
    void* ent = m_Game->ServerEntityByIndex(index);
    // Out of a gun the map placed: that gun is what is taken.
    StandIn* stand = nullptr;
    for (StandIn& s : m_StandIns)
        if (&s == StandInOf(ent))
            stand = &s;
    if (stand)
    {
        index = stand->gun.load(std::memory_order_relaxed);
        ent = m_Game->ServerEntityByIndex(index) == stand->gunEnt ? stand->gunEnt : nullptr;
    }
    else if (MarkedStandIn(ent))
        return;
    if (TakeCounterGun(ent, player))
    {
        m_PickupResult[s].store(1, std::memory_order_release);
        Buzz(bmvr::haptics::Ev::Pickup, left != bmvr::g_LeftHanded ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
        Game::logMsg("Pickup by pointing (%s hand): the gun on the counter (entity %d) taken, its button pressed", left ? "off" : "gun", index);
        return;
    }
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
    const uint32_t needs = PlayerNeeds(player);
    // The game only looks at the reserve: what the gun's next magazine takes from it is out of it during the touch.
    char cls[64];
    ClassName(item, cls);
    int type = -1, have = 0, aside = 0;
    if (taker.fn == ServerBase() + Offsets::kCBaseCombatWeapon_DefaultTouch_Server)
        ReadAt(item, Offsets::kServerWeapon_PrimaryAmmoType, type);
    else if (!std::strncmp(cls, "item_ammo_", 10) || !std::strncmp(cls, "item_weapon_", 12))
        ItemAmmoRoom(item, player, m_Game, &type);
    const int ammoOff = Offsets::kServerPlayer_Ammo + type * 4;
    if (type >= 0 && type < 32 && AmmoRoom(player, type) >= 0 && ReadAt(player, ammoOff, have))
        aside = std::clamp(MagOutRounds(type), 0, std::max(have, 0));
    if (aside > 0 && !m_Game->WriteServerReserve(type, have - aside))
        aside = 0;
    t_TakingPickup = true;
    BMVR_TRY
    {
        reinterpret_cast<Fn>(taker.fn)(taker.self, player);
        called = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { called = false; }
    t_TakingPickup = false;
    if (int now = 0; aside > 0)
    {
        now = ReadAt(player, ammoOff, now) ? now + aside : have;
        m_Game->WriteServerReserve(type, now);
        Game::logMsg("Pickup: magazine out, %d rounds of the reserve are for the next one: reserve %d -> %d", aside, have, now);
    }
    // Taken: removed (single player), or hidden for a respawn (touch cleared).
    int eflags = 0, effects = 0;
    uintptr_t after = 0;
    const bool removed = eflagsOff > 0 && ReadAt(item, eflagsOff, eflags) && (eflags & kEFL_KILLME);
    const bool hidden = (touch && itemTouchOff > 0 && ReadAt(item, itemTouchOff, after) && after != touch)
        || (effectsOff > 0 && ReadAt(item, effectsOff, effects) && (effects & Offsets::kEF_NODRAW));
    const bool taken = called && (removed || hidden);
    const bool physLeft = left != bmvr::g_LeftHanded;
    const vr::ETrackedControllerRole role = physLeft ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
    if (taken && stand)
    {
        int now = -1;
        ReadAt(player, ammoOff, now);
        Game::logMsg("Put away: the map's %s gave its rounds, reserve %d -> %d", cls, have, now);
        EndStandIn(*stand, player, "put away");
    }
    if (taken)
        m_PickupResult[s].store(1, std::memory_order_release);
    else
    {
        m_PickupLeftIndex = index;
        m_PickupLeftPlayer = PlayerNeeds(player) + m_MagOutGun.load(std::memory_order_relaxed);
    }
    if (taken || (called && PlayerNeeds(player) != needs))   // an ammo box gives and stays
        Buzz(bmvr::haptics::Ev::Pickup, role);
    else
        RefuseHaptic(role);
    static int s_logs;
    if (s_logs++ < 80)
    {
        char name[64];
        ClassName(item, name);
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
