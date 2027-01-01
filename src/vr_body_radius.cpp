// The player's body against loose props.
//
// The game moves the player as a box 32 u (82 cm) wide that never turns, and gives the physics
// engine a second one of that size (the "shadow", which shoves what it touches). On a screen
// that is only a distance; in VR every crate, can and mug within 40..58 cm of the head is pushed
// away before a hand gets to it.
//
// Here both boxes are PropBodyRadiusCm each way against movable physics props only:
//  - the shadow is made that size (it meets props; walls are the movement's business);
//  - the movement's traces leave movable props out, and a second trace with the slim box meets
//    just those. The nearer of the two counts, so walking into a prop, standing on it and
//    stepping onto it work as before, closer to its edge.
// The game's own function between the two (the player's VPhysicsShadowUpdate: "is he stuck, then
// put him where the shadow is") uses the full box too and gets the same treatment; without it
// every prop inside the old box would hold the player back.
//
// The same function gives the player the shadow's height too: a prop that tips or rolls against the shadow lifts it, and
// with it the view, a few units up and down (user 2026-12-26). On his feet he keeps his own, on a loose
// prop too unless that goes up or down.
//
// Developer row "Slim body against props" (PropBodySlim), on. A door swung by hand or with a tool meets the player at
// the same size (vr_valves.cpp DoorHitsSlimBody). Walls, desks and frozen props: the game's box ("Stand closer").
#include "bmvr_prof.h"
#include "vr_body_radius.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "game.h"
#include "hooks.h"
#include "offsets.h"
#include "sdk.h"
#include "sdk/trace.h"
#include "server_datamap.h"
#include "sigscanner.h"
#include "vr.h"
#include "vr_phys.h"
#include <algorithm>
#include <cmath>
#include <intrin.h>
#include <cstring>

namespace
{
    using namespace ServerDataMap;

    // Traced in stable 26768221 (bms\\bin\\server.dll, 2026-12-22). The addresses are in offsets.h (checked at startup in
    // every supported build); in a build where one moved, the function is taken at the one other place its bytes are found,
    // else the feature is off and reported.
    struct ServerSig { const char* name; const int* rva; const char* bytes; };
    // CBasePlayer::InitVCollision(origin, velocity), ret 8: VPhysicsDestroyObject, returns under
    // sv_turbophysics, then PhysCreateBbox twice (standing, crouched hull from the view vectors) into
    // SetupVPhysicsShadow (0x235030, "player_stand" / "player_crouch"), whose only caller it is.
    static const ServerSig kSigInitVCollision{ "InitVCollision", &Offsets::kCBasePlayer_InitVCollision_Server,
        "55 8B EC 83 EC 34 57 8B F9 8B 07 FF 90 ? ? ? ? A1 ? ? ? ? B9 ? ? ? ? FF 50 2C 85 C0 0F 85 58 01 00 00" };
    // PhysCreateBbox(mins, maxs), cdecl: copies both, IPhysicsCollision +0x74 (BBoxToCollide).
    static const ServerSig kSigPhysCreateBbox{ "PhysCreateBbox", &Offsets::kPhysCreateBbox_Server,
        "55 8B EC 83 EC 18 8B 4D 08 8D 55 F4 56 52 8D 55 E8 8B 01 89 45 E8 8B 41 04 89 45 EC 8B 41 08 8B 4D 0C 89 45 F0 52 8B 01 89 45 F4" };
    // CGameMovement (CBlackMesaGameMovement vtable 0x6ACC60, vtable_slots.py). LockTraceFilter(group),
    // slot 74: the next of 8 static filters, set to skip the player; UnlockTraceFilter (slot 75,
    // 0x1A9710) only counts down and clears the caller's pointer. Only the next two and
    // CategorizePosition (0x1A1080, its quadrant test) lock one.
    static const ServerSig kSigLockTraceFilter{ "LockTraceFilter", &Offsets::kCGameMovement_LockTraceFilter_Server,
        "55 8B EC 8B 15 ? ? ? ? 83 FA 08 7C 06 33 C0 5D C2 04 00 8D 04 92 42 56 8D 34 85 ? ? ? ? 89 15 ? ? ? ? 8B 41 08 8B 50 04" };
    // TracePlayerBBox(start, end, mask, group, trace_t*), slot 15, ret 0x14: a box ray from
    // GetPlayerMins / GetPlayerMaxs (slots 13, 14, called through the vtable) and a locked filter.
    static const ServerSig kSigTracePlayerBBox{ "TracePlayerBBox", &Offsets::kCGameMovement_TracePlayerBBox_Server,
        "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 83 EC 7C 56 8B F1 C7 45 D0 00 00 00 00 8D 4D F0 51 8B CE 8B 06 FF 86 ? ? ? ? 8B 40 38 FF D0 50 8B 06 8D 4D E4 51 8B CE 8B 40 34 FF D0 50 FF 73 0C 8D 4D 90 FF 73 08" };
    // TestPlayerPosition(CBaseHandle* ret, pos, group, trace_t*), slot 71, ret 0x10: the same box in
    // place; contents (+0x30) & PlayerSolidMask (slot 16) and m_pEnt (+0x4C): its GetRefEHandle
    // (vtable +8), else -1.
    static const ServerSig kSigTestPlayerPosition{ "TestPlayerPosition", &Offsets::kCGameMovement_TestPlayerPosition_Server,
        "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 83 EC 78 56 57 8B F9 C7 45 D0 00 00 00 00 8D 4D F0 51 8B CF 8B 07 FF 87 ? ? ? ? 8B 40 38 FF D0 50 8B 07 8D 4D E4 51 8B CF 8B 40 34 FF D0 50 8B 43 0C" };
    // GetPlayerMins / GetPlayerMaxs(Vector* ret): player at this+4, crouched or not, view vectors
    // (+0x48 / +0x54 crouched) x the model scale.
    static const ServerSig kSigGetPlayerMins{ "GetPlayerMins", &Offsets::kCGameMovement_GetPlayerMins_Server,
        "55 8B EC 83 EC 10 8B 49 04 8B 81 ? ? ? ? F3 0F 10 81 ? ? ? ? C1 E8 03 F3 0F 11 45 FC A8 01 74 44 8B 0D ? ? ? ? 8B 01 FF 50 7C F3 0F 10 4D FC 8B C8 8B 45 08 F3 0F 10 41 48" };
    static const ServerSig kSigGetPlayerMaxs{ "GetPlayerMaxs", &Offsets::kCGameMovement_GetPlayerMaxs_Server,
        "55 8B EC 83 EC 10 8B 49 04 8B 81 ? ? ? ? F3 0F 10 81 ? ? ? ? C1 E8 03 F3 0F 11 45 FC A8 01 74 44 8B 0D ? ? ? ? 8B 01 FF 50 7C F3 0F 10 4D FC 8B C8 8B 45 08 F3 0F 10 41 54" };
    // UTIL_TraceEntity(entity, start, end, mask, ignore, group, trace_t*), cdecl: a CTraceFilterEntity
    // (vtable 0x67478C) and enginetrace +0x24 (SweepCollideable). The player's VPhysicsShadowUpdate
    // (0x2373E0) calls it five times with group 8 and puts the player at the shadow when it starts solid.
    static const ServerSig kSigTraceEntity{ "UTIL_TraceEntity", &Offsets::kUtilTraceEntity_Server,
        "55 8B EC 83 EC 20 56 8B 75 08 8B CE 57 8B 06 FF 50 0C 8B 4D 1C 8B F8 89 4D E8 8B CE 89 75 E4 C7 45 EC 00 00 00 00 C7 45 E0" };
    // CTraceFilterEntity::ShouldHitEntity(IHandleEntity*, mask), slot 0 of 0x67478C.
    static const ServerSig kSigEntityFilterHit{ "CTraceFilterEntity::ShouldHitEntity", &Offsets::kCTraceFilterEntity_ShouldHitEntity_Server,
        "55 8B EC 53 8B 5D 08 56 8B F1 8B 0D ? ? ? ? 57 53 8B 01 8B 40 0C FF D0 84 C0 75 6A 8B 03 8B CB FF 50 14 8B F8 85 FF" };


    // The server's trace_t (kSigTestPlayerPosition reads contents +0x30, m_pEnt +0x4C).
    static_assert(sizeof(CGameTrace) == 0x54 && offsetof(CBaseTrace, fraction) == 0x2C && offsetof(CBaseTrace, contents) == 0x30,
        "trace_t layout");

    constexpr float kGameHalfWidth = 16.f;
    constexpr unsigned char kMoveTypeVPhysics = 6;
    constexpr int kGroupPlayerMovement = 8;   // COLLISION_GROUP_PLAYER_MOVEMENT
    constexpr DWORD kFrozenGraceMs = 1000;

    using tInitVCollision = void(__thiscall*)(void*, const Vector*, const Vector*);
    using tPhysCreateBbox = void*(__cdecl*)(const Vector*, const Vector*);
    using tLockTraceFilter = ITraceFilter*(__thiscall*)(void*, int);
    using tTracePlayerBBox = void(__thiscall*)(void*, const Vector*, const Vector*, unsigned int, int, CGameTrace*);
    using tTestPlayerPosition = unsigned int*(__thiscall*)(void*, unsigned int*, const Vector*, int, CGameTrace*);
    using tPlayerHull = Vector*(__thiscall*)(void*, Vector*);
    using tTraceEntity = void(__cdecl*)(void*, const Vector*, const Vector*, unsigned int, const void*, int, CGameTrace*);
    using tShouldHitEntity = bool(__thiscall*)(void*, IHandleEntity*, int);

    Hook<tInitVCollision> hkInitVCollision;
    Hook<tPhysCreateBbox> hkPhysCreateBbox;
    Hook<tLockTraceFilter> hkLockTraceFilter;
    Hook<tTracePlayerBBox> hkTracePlayerBBox;
    Hook<tTestPlayerPosition> hkTestPlayerPosition;
    Hook<tTraceEntity> hkTraceEntity;
    Hook<tShouldHitEntity> hkEntityFilterHit;
    tPlayerHull g_PlayerMins = nullptr, g_PlayerMaxs = nullptr;

    bool g_Ready = false;                    // every function found and hooked
    uintptr_t g_ServerLo = 0, g_ServerHi = 0;
    void* g_Player = nullptr;                // the player whose shadow is slim (compared, never read)
    float g_Radius = 0.f;                    // its half width, units
    float g_BoxRadius = 0.f;                 // > 0 while InitVCollision makes the shadow's boxes
    int g_BoxesMade = 0;

    // The props a movement trace left out, and what the game asked of them.
    bool g_Collect = false;
    IHandleEntity* g_Left[32];
    int g_LeftCount = 0;
    unsigned int g_LeftMask = 0;

    struct ClassFields { const void* map; int moveType, phys; };
    const ClassFields& FieldsOf(const void* map)
    {
        static ClassFields s_f[16] = {};
        static int s_next = 0;
        for (const ClassFields& f : s_f)
            if (f.map == map)
                return f;
        ClassFields& f = s_f[s_next];
        s_next = (s_next + 1) % 16;
        f = { map, FindField(map, "m_MoveType", kFieldCharacter), FindField(map, "m_pPhysicsObject", kFieldCustom) };
        return f;
    }

    // A physics prop that moves. One that froze while the player stood close stays slim until he
    // has been away from it for a second: the full box would find itself inside it.
    bool IsLooseProp(IHandleEntity* ent)
    {
        uintptr_t vtbl = 0;
        BMVR_TRY { vtbl = *reinterpret_cast<const uintptr_t*>(ent); }
        __except (EXCEPTION_EXECUTE_HANDLER) { vtbl = 0; }
        if (vtbl < g_ServerLo || vtbl >= g_ServerHi)
            return false;   // a static prop (the engine's object)
        const void* map = DataMapOf(ent);
        if (!map)
            return false;
        const ClassFields& f = FieldsOf(map);
        unsigned char moveType = 0;
        void* phys = nullptr;
        if (!ReadAt(ent, f.moveType, moveType) || moveType != kMoveTypeVPhysics || !ReadAt(ent, f.phys, phys) || !phys)
            return false;
        struct Near { const void* ent; const void* phys; DWORD ms; };
        static Near s_near[32] = {};
        static int s_next = 0;
        const DWORD now = GetTickCount();
        Near* seen = nullptr;
        for (Near& n : s_near)
            if (n.ent == ent && n.phys == phys)
                seen = &n;
        const bool loose = VrPhys::IsMoveable(phys) || (seen && now - seen->ms < kFrozenGraceMs);
        if (!loose)
            return false;
        if (!seen)
        {
            seen = &s_near[s_next];
            s_next = (s_next + 1) % 32;
            seen->ent = ent;
            seen->phys = phys;
        }
        seen->ms = now;
        return true;
    }

    // Asked for what the game's own filter hits: true = not with the full box.
    bool LeaveOut(IHandleEntity* ent, int mask)
    {
        if (!IsLooseProp(ent))
            return false;
        if (g_Collect && std::find(g_Left, g_Left + g_LeftCount, ent) == g_Left + g_LeftCount)
        {
            if (g_LeftCount >= 32)
                return false;   // a heap of them: the rest as the game does it
            g_Left[g_LeftCount++] = ent;
        }
        g_LeftMask = static_cast<unsigned int>(mask);
        return true;
    }

    // Around the filter the game locks for a movement trace (at most 8 at a time, a stack).
    class MoveFilter : public ITraceFilter
    {
    public:
        ITraceFilter* inner = nullptr;
        bool ShouldHitEntity(IHandleEntity* ent, int mask) override
        {
            return inner->ShouldHitEntity(ent, mask) && !LeaveOut(ent, mask);
        }
        TraceType GetTraceType() const override { return inner->GetTraceType(); }
    };
    MoveFilter g_MoveFilters[8];
    int g_MoveFilterNext = 0;

    class LeftOutFilter : public CTraceFilter
    {
    public:
        LeftOutFilter() : CTraceFilter(nullptr, kGroupPlayerMovement) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override
        {
            return std::find(g_Left, g_Left + g_LeftCount, ent) != g_Left + g_LeftCount;
        }
        TraceType GetTraceType() const override { return TraceType::TRACE_ENTITIES_ONLY; }
    };

    // The props left out, met with the slim box; into tr when they are nearer than what the full
    // box met. Returns true when tr is theirs.
    bool MeetLeftOut(const Vector& start, const Vector& end, Vector mins, Vector maxs, CGameTrace* tr)
    {
        if (!g_LeftCount || tr->startsolid || tr->allsolid)
            return false;
        mins.x = (std::max)(mins.x, -g_Radius);
        mins.y = (std::max)(mins.y, -g_Radius);
        maxs.x = (std::min)(maxs.x, g_Radius);
        maxs.y = (std::min)(maxs.y, g_Radius);
        Ray_t ray;
        ray.Init(start, end, mins, maxs);
        LeftOutFilter filter;
        CGameTrace prop;
        std::memset(static_cast<void*>(&prop), 0, sizeof(prop));
        prop.fraction = 1.f;
        g_Game->m_EngineTraceServer->TraceRay(ray, g_LeftMask, &filter, &prop);
        if (!prop.startsolid && !prop.allsolid && !(prop.fraction < tr->fraction))
            return false;
        std::memcpy(static_cast<void*>(tr), static_cast<const void*>(&prop), sizeof(prop));
        return true;
    }

    struct Collecting
    {
        Collecting() { g_Collect = true; g_LeftCount = 0; }
        ~Collecting() { g_Collect = false; }
    };

    bool IsSlimPlayerMove(void* movement)
    {
        // CGameMovement: vtable, then player (kSigGetPlayerMins reads it at +4).
        return g_Player && *reinterpret_cast<void**>(static_cast<char*>(movement) + 4) == g_Player;
    }

    ITraceFilter* __fastcall dLockTraceFilter(void* movement, void*, int group)
    {
        BMVR_PROF("hook dLockTraceFilter");
        ITraceFilter* inner = hkLockTraceFilter.fOriginal(movement, group);
        if (!inner || !IsSlimPlayerMove(movement))
            return inner;
        // The game's unlock only counts down and clears the caller's pointer.
        MoveFilter& f = g_MoveFilters[g_MoveFilterNext];
        g_MoveFilterNext = (g_MoveFilterNext + 1) % 8;
        f.inner = inner;
        return &f;
    }

    void __fastcall dTracePlayerBBox(void* movement, void*, const Vector* start, const Vector* end, unsigned int mask, int group, CGameTrace* tr)
    {
        BMVR_PROF("hook dTracePlayerBBox");
        if (!IsSlimPlayerMove(movement))
            return hkTracePlayerBBox.fOriginal(movement, start, end, mask, group, tr);
        const Vector s = *start, e = *end;   // either may point into tr
        {
            Collecting c;
            hkTracePlayerBBox.fOriginal(movement, start, end, mask, group, tr);
        }
        if (!g_LeftCount)
            return;
        Vector mins, maxs;
        g_PlayerMins(movement, &mins);
        g_PlayerMaxs(movement, &maxs);
        MeetLeftOut(s, e, mins, maxs, tr);
    }

    // The handle of what the player's box is stuck in at pos, or -1.
    unsigned int* __fastcall dTestPlayerPosition(void* movement, void*, unsigned int* handle, const Vector* pos, int group, CGameTrace* tr)
    {
        BMVR_PROF("hook dTestPlayerPosition");
        if (!IsSlimPlayerMove(movement))
            return hkTestPlayerPosition.fOriginal(movement, handle, pos, group, tr);
        const Vector p = *pos;
        unsigned int* ret = nullptr;
        {
            Collecting c;
            ret = hkTestPlayerPosition.fOriginal(movement, handle, pos, group, tr);
        }
        if (!g_LeftCount || *handle != 0xFFFFFFFFu)
            return ret;
        Vector mins, maxs;
        g_PlayerMins(movement, &mins);
        g_PlayerMaxs(movement, &maxs);
        if (MeetLeftOut(p, p, mins, maxs, tr) && (tr->contents & g_LeftMask) && tr->m_pEnt)
        {
            using tGetRefEHandle = const unsigned int*(__thiscall*)(const void*);
            void* fn = Vfn(tr->m_pEnt, 8);   // slot 2, as the game does here
            if (reinterpret_cast<uintptr_t>(fn) == g_ServerLo + static_cast<uintptr_t>(Offsets::kCBaseEntity_GetRefEHandle_Server))
                *handle = *reinterpret_cast<tGetRefEHandle>(fn)(tr->m_pEnt);
        }
        return ret;
    }

    // The player's VPhysicsShadowUpdate (0x2373E0, server.dll of build 26768221) at 0x237BD1: UTIL_TraceEntity(player, &shadowPos,
    // &shadowPos, ...), and not stuck there, SetAbsOrigin(&shadowPos), the same local. Known by the code after the call
    // (these bytes are in server.dll once); anywhere else: nothing is changed.
    bool IsShadowMove(const void* ret)
    {
        static const unsigned char kAfter[] = { 0x83, 0xC4, 0x1C, 0x80, 0x7D, 0xD6, 0x00, 0x75, 0x14, 0x80, 0x7D, 0xD7, 0x00, 0x75, 0x0E,
            0x8D, 0x85, 0x54, 0xFF, 0xFF, 0xFF, 0x8B, 0xCF, 0x50, 0xE8 };
        static const void* s_yes = nullptr;
        if (ret == s_yes)
            return true;
        const uintptr_t at = reinterpret_cast<uintptr_t>(ret);
        if (at < g_ServerLo || at + sizeof(kAfter) > g_ServerHi || std::memcmp(ret, kAfter, sizeof(kAfter)) != 0)
            return false;
        s_yes = ret;
        Game::logMsg("Body against loose props: the player keeps his own height at them");
        return true;
    }

    constexpr float kKeepOnPropU = 1.5f;     // u: further from the prop he stands on he goes with it
    constexpr float kPropLiftSpeed = 3.f;    // u/s up or down: it carries him

    void KeepHeight(void* player, Vector& shadow)
    {
        static const void* s_map = nullptr;
        static int s_flags = -1, s_ground = -1, s_origin = -1;
        const void* map = DataMapOf(player);
        if (map && map != s_map)
        {
            s_map = map;
            s_flags = FindField(map, "m_fFlags", kFieldInteger);
            s_ground = FindField(map, "m_hGroundEntity", kFieldEHandle);
            s_origin = FindField(map, "m_vecAbsOrigin", kFieldPositionVector);
        }
        int flags = 0;
        uint32_t ground = 0;
        Vector own;
        if (!map || !ReadAt(player, s_flags, flags) || !(flags & 1) || !ReadAt(player, s_ground, ground) || !ReadAt(player, s_origin, own))
            return;   // 1 = FL_ONGROUND
        if (ground != 0xFFFFFFFFu)
            if (void* on = g_Game->ServerEntityByIndex(static_cast<int>(ground & Offsets::kEHandleEntryMask)); on && IsLooseProp(static_cast<IHandleEntity*>(on)))
            {
                void* phys = nullptr;
                Vector v{};
                if (std::fabs(shadow.z - own.z) > kKeepOnPropU || !ReadAt(on, FieldsOf(DataMapOf(on)).phys, phys)
                    || !VrPhys::GetVelocity(phys, v) || std::fabs(v.z) > kPropLiftSpeed)
                    return;   // it carries him
            }
        if (std::isfinite(own.z))
            shadow.z = own.z;
    }

    // UTIL_TraceEntity: the player's own "am I stuck" after the physics step.
    void __cdecl dTraceEntity(void* ent, const Vector* start, const Vector* end, unsigned int mask, const void* ignore, int group, CGameTrace* tr)
    {
        BMVR_PROF("hook dTraceEntity");
        if (!g_Player || ent != g_Player || group != kGroupPlayerMovement)
            return hkTraceEntity.fOriginal(ent, start, end, mask, ignore, group, tr);
        if (start == end && IsShadowMove(_ReturnAddress()))
            KeepHeight(ent, *const_cast<Vector*>(start));
        const Vector s = *start, e = *end;
        {
            Collecting c;
            hkTraceEntity.fOriginal(ent, start, end, mask, ignore, group, tr);
        }
        if (!g_LeftCount)
            return;
        static const void* s_map = nullptr;
        static int s_mins = -1, s_maxs = -1;
        const void* map = DataMapOf(ent);
        if (map && map != s_map)
        {
            s_map = map;
            const void* coll = nullptr;
            const int base = FindEmbedded(map, "m_Collision", coll);
            const int mn = coll ? FindField(coll, "m_vecMins", kFieldVector) : -1;
            const int mx = coll ? FindField(coll, "m_vecMaxs", kFieldVector) : -1;
            s_mins = base > 0 && mn >= 0 ? base + mn : -1;
            s_maxs = base > 0 && mx >= 0 ? base + mx : -1;
        }
        Vector mins, maxs;
        if (ReadAt(ent, s_mins, mins) && ReadAt(ent, s_maxs, maxs))
            MeetLeftOut(s, e, mins, maxs, tr);
    }

    // The filter UTIL_TraceEntity makes (CTraceFilterEntity).
    bool __fastcall dEntityFilterHit(void* filter, void*, IHandleEntity* ent, int mask)
    {
        BMVR_PROF("hook dEntityFilterHit");
        const bool hit = hkEntityFilterHit.fOriginal(filter, ent, mask);
        return hit && !(g_Collect && LeaveOut(ent, mask));
    }

    void* __cdecl dPhysCreateBbox(const Vector* mins, const Vector* maxs)
    {
        BMVR_PROF("hook dPhysCreateBbox");
        if (!(g_BoxRadius > 0.f))
            return hkPhysCreateBbox.fOriginal(mins, maxs);
        Vector lo = *mins, hi = *maxs;
        lo.x = (std::max)(lo.x, -g_BoxRadius);
        lo.y = (std::max)(lo.y, -g_BoxRadius);
        hi.x = (std::min)(hi.x, g_BoxRadius);
        hi.y = (std::min)(hi.y, g_BoxRadius);
        ++g_BoxesMade;
        return hkPhysCreateBbox.fOriginal(&lo, &hi);
    }

    // The player's physics shadow, standing and crouched: on every spawn and load.
    void __fastcall dInitVCollision(void* player, void*, const Vector* origin, const Vector* velocity)
    {
        BMVR_PROF("hook dInitVCollision");
        float r = 0.f;
        if (g_Ready && bmvr::g_PropBodySlim && bmvr::g_PropBodyRadiusCm > 0.f && g_Game && g_Game->m_VR && g_Game->m_VR->m_IsVREnabled
            && g_Game->m_EngineTraceServer)
            r = (std::max)(4.f, bmvr::g_PropBodyRadiusCm * 0.01f * g_Game->m_VR->m_VRScale);
        if (r >= kGameHalfWidth)
            r = 0.f;
        g_BoxesMade = 0;
        g_BoxRadius = r;
        hkInitVCollision.fOriginal(player, origin, velocity);
        g_BoxRadius = 0.f;
        const bool on = r > 0.f && g_BoxesMade == 2;
        g_Player = on ? player : nullptr;
        g_Radius = on ? r : 0.f;
        static float s_logged = -1.f;
        if (g_Radius != s_logged)
        {
            s_logged = g_Radius;
            Game::logMsg("Body against loose props: %.1f u each way (the game's is %.0f; PropBodyRadiusCm %.0f, %d of 2 shadow boxes)",
                on ? r : kGameHalfWidth, kGameHalfWidth, bmvr::g_PropBodyRadiusCm, g_BoxesMade);
        }
    }

    // The function's address when its bytes are at the RVA they were traced at, or at exactly one
    // other place in server.dll (another build).
    unsigned char* Find(HMODULE server, const ServerSig& sig)
    {
        const int moved = SigScanner::VerifyOffset("server.dll", *sig.rva, sig.bytes);
        if (moved < 0 || (moved > 0 && SigScanner::s_LastScanHits != 1))
        {
            Game::logMsg("Body against loose props: %s %s in this server.dll", sig.name,
                moved < 0 ? "not found" : "found more than once");
            return nullptr;
        }
        return reinterpret_cast<unsigned char*>(server) + (moved > 0 ? moved : *sig.rva);
    }
}

void BodyRadius::Install(HMODULE server)
{
    static bool s_done = false;
    if (s_done || !server || !bmvr::g_PropBodySlim)
        return;   // off at the game's start: no hook at all in the player movement
    s_done = true;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(server);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(server) + dos->e_lfanew);
    g_ServerLo = reinterpret_cast<uintptr_t>(server);
    g_ServerHi = g_ServerLo + nt->OptionalHeader.SizeOfImage;

    unsigned char* init = Find(server, kSigInitVCollision);
    unsigned char* bbox = Find(server, kSigPhysCreateBbox);
    unsigned char* lock = Find(server, kSigLockTraceFilter);
    unsigned char* trace = Find(server, kSigTracePlayerBBox);
    unsigned char* test = Find(server, kSigTestPlayerPosition);
    unsigned char* mins = Find(server, kSigGetPlayerMins);
    unsigned char* maxs = Find(server, kSigGetPlayerMaxs);
    unsigned char* entity = Find(server, kSigTraceEntity);
    unsigned char* filter = Find(server, kSigEntityFilterHit);
    bool ok = init && bbox && lock && trace && test && mins && maxs && entity && filter;
    if (ok)
    {
        g_PlayerMins = reinterpret_cast<tPlayerHull>(mins);
        g_PlayerMaxs = reinterpret_cast<tPlayerHull>(maxs);
        ok = hkInitVCollision.createHook(init, &dInitVCollision) == 0
            && hkPhysCreateBbox.createHook(bbox, &dPhysCreateBbox) == 0
            && hkLockTraceFilter.createHook(lock, &dLockTraceFilter) == 0
            && hkTracePlayerBBox.createHook(trace, &dTracePlayerBBox) == 0
            && hkTestPlayerPosition.createHook(test, &dTestPlayerPosition) == 0
            && hkTraceEntity.createHook(entity, &dTraceEntity) == 0
            && hkEntityFilterHit.createHook(filter, &dEntityFilterHit) == 0
            && hkPhysCreateBbox.enableHook() == 0
            && hkLockTraceFilter.enableHook() == 0
            && hkTracePlayerBBox.enableHook() == 0
            && hkTestPlayerPosition.enableHook() == 0
            && hkTraceEntity.enableHook() == 0
            && hkEntityFilterHit.enableHook() == 0
            && hkInitVCollision.enableHook() == 0;   // last: it turns the rest on
    }
    g_Ready = ok;
    Game::logMsg(ok ? "Body against loose props: server functions hooked"
        : "Body against loose props: off, the game's own box (a server function is missing)");
    if (!ok)
        Game::noteMissingOffset("body against loose props");
}
