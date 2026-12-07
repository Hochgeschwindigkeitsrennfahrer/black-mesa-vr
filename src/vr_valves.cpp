// Physical valves (bmvr::g_PhysicalValves): grip a valve wheel
// (momentary_rot_button) with either hand and turn it by hand instead of
// holding Use. The glove stays on the rim and turns with the wheel (as on
// ladder rungs). Wheels that spin back on their own (returnspeed) keep their
// position only while a hand holds them: re-gripping hand over hand needs
// the other hand on the wheel meanwhile.
//
// Client (VR::PhysicalValveStep, CreateMove): grab / release per hand and
// the angle each holding hand turned round the wheel's axis since the last
// tick. Server half (VR::PhysicalValveServerTick, also from CreateMove): the
// valve list near the player, and the wheel driven through its own
// SetPosition input, so its Position / OnFullyOpen / OnFullyClosed outputs
// fire as with Use. Approach after HL2VR (CMomentaryRotButton::StartHandGrab /
// HandMoveThink / GetGrabDirection, server buttons.cpp); BM's class is not
// changed, so its fields are read by name from its datamap.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "offsets.h"

#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace
{
    constexpr int kSfToggle = 32;            // SF_BUTTON_TOGGLE: stays where left
    constexpr int kSfUseActivates = 1024;    // SF_BUTTON_USE_ACTIVATES: the player can turn it
    constexpr int kSfRotateRoll = 64;        // SF_DOOR_ROTATE_ROLL
    constexpr int kSfRotatePitch = 128;      // SF_DOOR_ROTATE_PITCH
    constexpr int kFieldFloat = 1, kFieldVector = 3, kFieldInteger = 5, kFieldBoolean = 6, kFieldEmbedded = 10, kFieldPositionVector = 15;
    constexpr float kNearHu = 192.f;         // valves published to the client within this of the player
    constexpr float kReleaseHu = 24.f;       // controller this far off its pin lets go

    // Server -> client: valves near the player, this tick.
    struct ValveInfo
    {
        int index = 0;
        Vector origin{};
        Vector axis{};       // world axis the wheel turns round (unit)
        float axisDeg = 0.f; // its angle about that axis
        float pos = 0.f;     // 0..1 along its travel
        float radius = 0.f;  // rim radius (collision bounds, in the wheel's plane)
        float depth = 0.f;   // half thickness along the axis
        bool locked = false;
    };
    // Client -> server: what each hand holds and the turn not yet applied.
    struct Shared
    {
        std::mutex lock;
        std::vector<ValveInfo> infos;
        int held[2] = { 0, 0 };
        int pendingIndex = 0;     // one valve turns per tick (both hands on it = averaged)
        float pendingDeg = 0.f;
        int buzz = 0;             // locked / disabled wheel turned: buzz the hands on it
    } g_Shared;

    // Field offsets of the CMomentaryRotButton datamap chain (by name).
    struct Fields
    {
        const void* map = nullptr;
        bool ok = false;
        int moveAng = -1, moveDist = -1, start = -1, returnSpeed = -1, speed = -1;
        int locked = -1, disabled = -1, spawnflags = -1, angRotation = -1, absOrigin = -1, lastUsed = -1;
        int mins = -1, maxs = -1;   // CCollisionProperty m_vecMins / m_vecMaxs (entity offset)
    } g_Fields;

    void* Vfn(void* ent, int off) { return *reinterpret_cast<void**>(*reinterpret_cast<char**>(ent) + off); }

    // GetDataDescMap through vtable +0x34, only when that slot is the
    // one-instruction getter (offsets.h).
    const void* DataMapOf(void* ent)
    {
        const void* map = nullptr;
        BMVR_TRY
        {
            const unsigned char* fn = static_cast<const unsigned char*>(Vfn(ent, Offsets::kServerEntity_GetDataDescMapVtOff));
            if (fn[0] == 0xB8 && fn[5] == 0xC3)
                map = *reinterpret_cast<const void* const*>(fn + 1);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { map = nullptr; }
        return map;
    }

    const char* DataMapClass(const void* map)
    {
        const char* n = nullptr;
        BMVR_TRY { n = *reinterpret_cast<const char* const*>(static_cast<const char*>(map) + 8); }
        __except (EXCEPTION_EXECUTE_HANDLER) { n = nullptr; }
        return n;
    }

    bool IsValveClass(const void* map)
    {
        bool is = false;
        BMVR_TRY
        {
            const char* n = DataMapClass(map);
            is = n && std::strcmp(n, "CMomentaryRotButton") == 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
        return is;
    }

    // datamap_t { typedescription_t* desc; int num; const char* cls; datamap_t* base; ... }
    int FindField(const void* map, const char* name, int type)
    {
        int found = -1;
        BMVR_TRY
        {
            for (int depth = 0; map && depth < 16 && found < 0; ++depth)
            {
                const char* desc = *reinterpret_cast<const char* const*>(map);
                const int num = *reinterpret_cast<const int*>(static_cast<const char*>(map) + 4);
                for (int i = 0; desc && i < num && i < 512; ++i)
                {
                    const char* td = desc + i * Offsets::kServerTypeDescriptionSize;
                    const char* fn = *reinterpret_cast<const char* const*>(td + 4);
                    if (fn && std::strcmp(fn, name) == 0 && *reinterpret_cast<const int*>(td) == type)
                    {
                        found = *reinterpret_cast<const int*>(td + 8);
                        break;
                    }
                }
                map = *reinterpret_cast<const void* const*>(static_cast<const char*>(map) + 12);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { found = -1; }
        return found;
    }

    // An embedded field (FIELD_EMBEDDED): its offset and its own datamap
    // (typedescription_t +0x20).
    int FindEmbedded(const void* map, const char* name, const void*& inner)
    {
        int found = -1;
        inner = nullptr;
        BMVR_TRY
        {
            for (int depth = 0; map && depth < 16 && found < 0; ++depth)
            {
                const char* desc = *reinterpret_cast<const char* const*>(map);
                const int num = *reinterpret_cast<const int*>(static_cast<const char*>(map) + 4);
                for (int i = 0; desc && i < num && i < 512; ++i)
                {
                    const char* td = desc + i * Offsets::kServerTypeDescriptionSize;
                    const char* fn = *reinterpret_cast<const char* const*>(td + 4);
                    if (fn && std::strcmp(fn, name) == 0 && *reinterpret_cast<const int*>(td) == kFieldEmbedded)
                    {
                        found = *reinterpret_cast<const int*>(td + 8);
                        inner = *reinterpret_cast<const void* const*>(td + 0x20);
                        break;
                    }
                }
                map = *reinterpret_cast<const void* const*>(static_cast<const char*>(map) + 12);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { found = -1; inner = nullptr; }
        return found;
    }

    void ResolveFields(const void* map)
    {
        if (g_Fields.map == map)
            return;
        Fields f;
        f.map = map;
        f.moveAng = FindField(map, "m_vecMoveAng", kFieldVector);
        f.moveDist = FindField(map, "m_flMoveDistance", kFieldFloat);
        f.start = FindField(map, "m_start", kFieldVector);
        f.returnSpeed = FindField(map, "m_returnSpeed", kFieldFloat);
        f.speed = FindField(map, "m_flSpeed", kFieldFloat);
        f.locked = FindField(map, "m_bLocked", kFieldBoolean);
        f.disabled = FindField(map, "m_bDisabled", kFieldBoolean);   // optional
        f.spawnflags = FindField(map, "m_spawnflags", kFieldInteger);
        f.angRotation = FindField(map, "m_angRotation", kFieldVector);
        f.absOrigin = FindField(map, "m_vecAbsOrigin", kFieldPositionVector);
        f.lastUsed = FindField(map, "m_lastUsed", kFieldInteger);
        {
            const void* coll = nullptr;
            const int base = FindEmbedded(map, "m_Collision", coll);
            const char* cls = coll ? DataMapClass(coll) : nullptr;
            bool isColl = false;
            BMVR_TRY { isColl = cls && std::strcmp(cls, "CCollisionProperty") == 0; }
            __except (EXCEPTION_EXECUTE_HANDLER) { isColl = false; }
            const int mn = isColl ? FindField(coll, "m_vecMins", kFieldVector) : -1;
            const int mx = isColl ? FindField(coll, "m_vecMaxs", kFieldVector) : -1;
            if (base > 0 && mn >= 0 && mx >= 0)
            {
                f.mins = base + mn;
                f.maxs = base + mx;
            }
        }
        f.ok = f.moveAng > 0 && f.moveDist > 0 && f.start > 0 && f.returnSpeed > 0 && f.speed > 0 && f.locked > 0
            && f.spawnflags > 0 && f.angRotation > 0 && f.absOrigin > 0 && f.lastUsed > 0 && f.mins > 0 && f.maxs > 0;
        g_Fields = f;
        Game::logMsg("Physical valves: CMomentaryRotButton fields %s (moveAng 0x%X moveDist 0x%X start 0x%X returnSpeed 0x%X speed 0x%X "
            "locked 0x%X disabled 0x%X spawnflags 0x%X angRotation 0x%X absOrigin 0x%X lastUsed 0x%X mins 0x%X maxs 0x%X)",
            f.ok ? "ok" : "MISSING: physical valves off", f.moveAng, f.moveDist, f.start, f.returnSpeed, f.speed,
            f.locked, f.disabled, f.spawnflags, f.angRotation, f.absOrigin, f.lastUsed, f.mins, f.maxs);
    }

    // One wheel's state as the server sees it.
    struct WheelState
    {
        bool ok = false;
        int spawnflags = 0;
        int axis = 1;          // angle component: 0 pitch, 1 yaw, 2 roll
        float scale = 1.f;     // GetPos sign (-1 when the move angle is negative)
        float moveDist = 0.f;
        float returnSpeed = 0.f;
        float startDeg = 0.f;
        float deg = 0.f;
        bool locked = false, disabled = false;
        Vector origin{};
        float radius = 0.f, depth = 0.f, planeOff = 0.f;
    };

    WheelState ReadWheel(void* ent)
    {
        WheelState w;
        const Fields& f = g_Fields;
        BMVR_TRY
        {
            const char* e = static_cast<const char*>(ent);
            w.spawnflags = *reinterpret_cast<const int*>(e + f.spawnflags);
            w.axis = (w.spawnflags & kSfRotateRoll) ? 2 : (w.spawnflags & kSfRotatePitch) ? 0 : 1;
            const float* mv = reinterpret_cast<const float*>(e + f.moveAng);
            w.scale = (mv[0] < 0.f || mv[1] < 0.f || mv[2] < 0.f) ? -1.f : 1.f;
            w.moveDist = *reinterpret_cast<const float*>(e + f.moveDist);
            w.returnSpeed = *reinterpret_cast<const float*>(e + f.returnSpeed);
            w.startDeg = reinterpret_cast<const float*>(e + f.start)[w.axis];
            w.deg = reinterpret_cast<const float*>(e + f.angRotation)[w.axis];
            w.locked = *reinterpret_cast<const bool*>(e + f.locked);
            w.disabled = f.disabled > 0 && *reinterpret_cast<const bool*>(e + f.disabled);
            w.origin = *reinterpret_cast<const Vector*>(e + f.absOrigin);
            // Bounds round the origin: the largest in-plane extent is the
            // rim (the wheel turns about the axis, so any angle gives it).
            const float* mn = reinterpret_cast<const float*>(e + f.mins);
            const float* mx = reinterpret_cast<const float*>(e + f.maxs);
            const int ax = w.axis == 2 ? 0 : w.axis == 0 ? 1 : 2;   // world axis index (roll X, pitch Y, yaw Z)
            for (int k = 0; k < 3; ++k)
            {
                if (k == ax)
                {
                    // The wheel's disc need not sit on its origin (the
                    // origin brush can be behind it): its middle along the axis.
                    w.planeOff = 0.5f * (mn[k] + mx[k]);
                    w.depth = 0.5f * (mx[k] - mn[k]);
                }
                else
                    w.radius = std::max(w.radius, std::max(fabsf(mn[k]), fabsf(mx[k])));
            }
            w.ok = std::isfinite(w.deg) && std::isfinite(w.moveDist) && w.moveDist > 0.5f && std::isfinite(w.origin.x) && std::isfinite(w.origin.y) && std::isfinite(w.origin.z);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { w.ok = false; }
        return w;
    }

    float WheelPos(const WheelState& w)
    {
        const float p = w.scale * (w.deg - w.startDeg) / w.moveDist;
        return p < 0.f ? 0.f : (p > 1.f ? 1.f : p);
    }

    struct Variant { uint32_t v[3]; uint32_t ehandle; int fieldType; };
    using tAcceptInput = bool(__thiscall*)(void*, const char*, void*, void*, Variant, int);

    void SendUse(void* ent, void* player)
    {
        BMVR_TRY
        {
            const Variant empty{ { 0, 0, 0 }, 0xFFFFFFFFu, 0 };
            reinterpret_cast<tAcceptInput>(Vfn(ent, Offsets::kServerEntity_AcceptInputVtOff))(ent, "Use", player, player, empty, 3);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // SetPosition moves at the wheel's own speed (m_flSpeed) and lands
    // within a tick when that is fast enough. The hand sets the pace, so the
    // speed is raised for the call only (InputSetPosition reads it there; the
    // move then ends within the tick) and put back at once, so saves and the
    // old hold-Use keep the map's value.
    void SendSetPosition(void* ent, void* player, float pos)
    {
        BMVR_TRY
        {
            float* speed = reinterpret_cast<float*>(static_cast<char*>(ent) + g_Fields.speed);
            const float keep = *speed;
            *speed = 100000.f;
            Variant v{ { 0, 0, 0 }, 0xFFFFFFFFu, kFieldFloat };
            std::memcpy(&v.v[0], &pos, sizeof(float));
            reinterpret_cast<tAcceptInput>(Vfn(ent, Offsets::kServerEntity_AcceptInputVtOff))(ent, "SetPosition", player, player, v, 0);
            *speed = keep;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    void ClearLastUsed(void* ent)
    {
        BMVR_TRY { *reinterpret_cast<int*>(static_cast<char*>(ent) + g_Fields.lastUsed) = 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    Vector AxisVector(int axis)
    {
        return axis == 2 ? Vector(1.f, 0.f, 0.f) : axis == 0 ? Vector(0.f, 1.f, 0.f) : Vector(0.f, 0.f, 1.f);
    }

    // Rodrigues: v turned by deg about the unit axis k (right-handed, as
    // Source's angles turn about their world axes).
    Vector RotateAbout(const Vector& v, const Vector& k, float deg)
    {
        const float r = deg * 3.14159265f / 180.f;
        const float c = cosf(r), s = sinf(r);
        return v * c + CrossProduct(k, v) * s + k * (k.Dot(v) * (1.f - c));
    }

    float WrapDeg(float d)
    {
        while (d > 180.f) d -= 360.f;
        while (d < -180.f) d += 360.f;
        return d;
    }
}

// ---------------------------------------------------------------------------
// Server half, from CreateMove (main thread, between server ticks).
void VR::PhysicalValveServerTick(void* player)
{
    struct Driven
    {
        int index = 0;
        bool held = false;
        bool returning = false;
        bool stuck = false;        // locked / disabled while held: does not turn
        float tryDeg = 0.f;        // turn tried on a stuck wheel since the last locked sound
        ULONGLONG lastTryMs = 0;
        float target = 0.f;
    };
    static std::vector<int> s_valves;     // usable valve indices on this map
    static ULONGLONG s_scanMs = 0;
    static size_t s_loggedCount = static_cast<size_t>(-1);
    static std::vector<Driven> s_driven;
    static ULONGLONG s_lastTickMs = 0;
    static int s_logs = 0;

    const ULONGLONG now = GetTickCount64();
    const float dt = s_lastTickMs && now > s_lastTickMs ? std::min(0.1f, (now - s_lastTickMs) / 1000.f) : 0.015f;
    s_lastTickMs = now;

    static bool s_ranLog = false;
    if (bmvr::g_PhysicalValves && !s_ranLog)
    {
        s_ranLog = true;
        Game::logMsg("Physical valves: on (server tick)");
    }
    if (!bmvr::g_PhysicalValves || !m_Game || !player)
    {
        if (!s_driven.empty() || !s_valves.empty())
        {
            for (const Driven& d : s_driven)
                if (void* ent = m_Game ? m_Game->ServerEntityByIndex(d.index) : nullptr)
                    if (d.held && g_Fields.ok && IsValveClass(DataMapOf(ent)))
                        ClearLastUsed(ent);
            s_driven.clear();
            s_valves.clear();
            s_loggedCount = static_cast<size_t>(-1);
            std::lock_guard<std::mutex> lock(g_Shared.lock);
            g_Shared.infos.clear();
        }
        return;
    }

    // Usable valves on the map, once a second.
    if (now - s_scanMs > 1000)
    {
        s_scanMs = now;
        s_valves.clear();
        for (int i = 1; i < 2048; ++i)
        {
            void* ent = m_Game->ServerEntityByIndex(i);
            if (!ent)
                continue;
            const void* map = DataMapOf(ent);
            if (!map || !IsValveClass(map))
                continue;
            ResolveFields(map);
            if (!g_Fields.ok)
                break;
            const WheelState w = ReadWheel(ent);
            if (w.ok && (w.spawnflags & kSfUseActivates))
                s_valves.push_back(i);
        }
        if (s_valves.size() != s_loggedCount)
        {
            s_loggedCount = s_valves.size();
            Game::logMsg("Physical valves: %d usable valve wheel(s) on this map", static_cast<int>(s_valves.size()));
        }
    }

    Vector playerPos{};
    m_Game->LocalPlayerAbsOrigin(playerPos);
    int held[2];
    int pendingIndex;
    float pendingDeg;
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        held[0] = g_Shared.held[0];
        held[1] = g_Shared.held[1];
        pendingIndex = g_Shared.pendingIndex;
        pendingDeg = g_Shared.pendingDeg;
        g_Shared.pendingIndex = 0;
        g_Shared.pendingDeg = 0.f;
    }

    std::vector<ValveInfo> infos;
    int buzz = 0;
    for (int index : s_valves)
    {
        void* ent = m_Game->ServerEntityByIndex(index);
        if (!ent || !IsValveClass(DataMapOf(ent)))
            continue;
        WheelState w = ReadWheel(ent);
        if (!w.ok)
            continue;
        const bool nowHeld = held[0] == index || held[1] == index;
        Driven* d = nullptr;
        for (Driven& x : s_driven)
            if (x.index == index)
                d = &x;
        if (nowHeld && (!d || !d->held))
        {
            // New grab. A locked / disabled wheel is held too (the glove on
            // it), it just does not turn: trying gives the game's locked
            // sound and a buzz (below). Otherwise the game's Use once
            // (OnPressed, the wheel's sound), then hold it where it is.
            if (!d)
            {
                s_driven.push_back(Driven{});
                d = &s_driven.back();
                d->index = index;
            }
            d->held = true;
            d->returning = false;
            d->tryDeg = 0.f;
            d->stuck = w.locked || w.disabled;
            if (!d->stuck)
            {
                SendUse(ent, player);
                w = ReadWheel(ent);
                d->stuck = w.locked || w.disabled;
            }
            if (!d->stuck)
            {
                d->target = WheelPos(w);
                SendSetPosition(ent, player, d->target);
            }
            if (s_logs++ < 40)
                Game::logMsg("Valve grab: entity %d pos %.3f axis %s travel %.0f deg return %.0f deg/s%s%s origin (%.0f,%.0f,%.0f) rim %.1f disc %+.1f +-%.1f",
                    index, WheelPos(w), w.axis == 2 ? "roll" : w.axis == 0 ? "pitch" : "yaw", w.moveDist, w.returnSpeed,
                    (w.spawnflags & kSfToggle) ? " toggle" : "", w.locked ? " LOCKED" : w.disabled ? " DISABLED" : "",
                    w.origin.x, w.origin.y, w.origin.z, w.radius, w.planeOff, w.depth);
        }
        else if (nowHeld && d && d->held)
        {
            if (w.locked || w.disabled)
            {
                // Held but stuck: every ~8 degrees tried (at most every
                // 0.7 s) the game's Use = locked sound (+ jiggle on wheels
                // that have it), and the hands buzz.
                d->stuck = true;
                if (pendingIndex == index)
                    d->tryDeg += fabsf(pendingDeg);
                if (d->tryDeg >= 8.f && now - d->lastTryMs > 700)
                {
                    if (w.locked)
                        SendUse(ent, player);
                    buzz = index;
                    d->tryDeg = 0.f;
                    d->lastTryMs = now;
                    if (s_logs++ < 40)
                        Game::logMsg("Valve: entity %d is %s, turn refused", index, w.locked ? "locked" : "disabled");
                }
            }
            else
            {
                if (d->stuck)
                {
                    // Unlocked while held (a script): turns from here.
                    d->stuck = false;
                    d->target = WheelPos(w);
                }
                if (pendingIndex == index && pendingDeg != 0.f)
                {
                    float t = d->target + w.scale * pendingDeg / w.moveDist;
                    t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
                    if (t != d->target)
                    {
                        d->target = t;
                        SendSetPosition(ent, player, t);
                    }
                }
            }
        }
        else if (!nowHeld && d && d->held)
        {
            // Let go: the wheel is the game's again. Wheels with a return
            // speed (not toggles) spin back to the start, as after Use.
            d->held = false;
            if (d->stuck)
                d->returning = false;   // never moved it
            else
            {
                ClearLastUsed(ent);
                d->returning = w.returnSpeed > 0.f && !(w.spawnflags & kSfToggle) && d->target > 0.f;
            }
            d->stuck = false;
            if (s_logs++ < 40)
                Game::logMsg("Valve release: entity %d pos %.3f%s", index, d->target, d->returning ? " (spins back)" : "");
        }
        if (d && d->returning && !d->held)
        {
            d->target -= w.returnSpeed * dt / w.moveDist;
            if (d->target <= 0.f)
            {
                d->target = 0.f;
                d->returning = false;
            }
            SendSetPosition(ent, player, d->target);
        }
        if (d && !d->held && !d->returning)
            d->index = 0;   // dropped below
        if ((w.origin - playerPos).LengthSqr() < kNearHu * kNearHu)
        {
            ValveInfo vi;
            vi.index = index;
            vi.origin = w.origin + AxisVector(w.axis) * w.planeOff;
            vi.axis = AxisVector(w.axis);
            vi.axisDeg = w.deg;
            vi.pos = WheelPos(w);
            vi.locked = w.locked || w.disabled;
            vi.radius = w.radius;
            vi.depth = w.depth;
            infos.push_back(vi);
        }
    }
    // Driven wheels gone (map change, removed) or idle again.
    for (size_t i = 0; i < s_driven.size();)
    {
        bool listed = false;
        for (int index : s_valves)
            listed |= index == s_driven[i].index;
        if (!s_driven[i].index || !listed)
            s_driven.erase(s_driven.begin() + static_cast<ptrdiff_t>(i));
        else
            ++i;
    }
    std::lock_guard<std::mutex> lock(g_Shared.lock);
    g_Shared.infos.swap(infos);
    if (buzz)
        g_Shared.buzz = buzz;
}

// ---------------------------------------------------------------------------
// Client tick (CreateMove).
void VR::PhysicalValveStep()
{
    static bool s_prevGrip[2] = {};
    static bool s_autoHolstered = false;
    static ULONGLONG s_freeSince = 0;
    static int s_logs = 0;
    auto releaseAll = [&]() {
        m_ValvePin[0].valid = m_ValvePin[1].valid = false;
        m_ValveTouch[0].store(false, std::memory_order_release);
        m_ValveTouch[1].store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        g_Shared.held[0] = g_Shared.held[1] = 0;
        g_Shared.pendingIndex = 0;
        g_Shared.pendingDeg = 0.f;
    };
    if (!bmvr::g_PhysicalValves || !m_Game)
    {
        if (m_ValvePin[0].valid || m_ValvePin[1].valid || m_ValveTouch[0].load() || m_ValveTouch[1].load())
            releaseAll();
        s_prevGrip[0] = s_prevGrip[1] = false;
        return;
    }
    std::vector<ValveInfo> infos;
    int buzz = 0;
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        infos = g_Shared.infos;
        buzz = g_Shared.buzz;
        g_Shared.buzz = 0;
    }

    const Vector body = BodyOrigin();
    bool valid[2]{};
    Vector world[2]{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        valid[0] = m_LeftControllerTrackingValid;
        valid[1] = m_PhysicalRightTrackingValid;
        if (valid[0])
            world[0] = ControllerTrackingToWorld(body, m_LeftControllerPosAbs);
        if (valid[1])
            world[1] = ControllerTrackingToWorld(body, m_PhysicalRightPosAbs);
    }
    auto findInfo = [&](int index) -> const ValveInfo* {
        for (const ValveInfo& v : infos)
            if (v.index == index)
                return &v;
        return nullptr;
    };
    auto role = [](int h) {
        return h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
    };
    // In-plane direction from the wheel's centre to p (unit), and the radius.
    auto planeDir = [](const ValveInfo& v, const Vector& p, float& radius, float& along) {
        Vector d = p - v.origin;
        along = d.Dot(v.axis);
        d -= v.axis * along;
        radius = VectorNormalize(d);
        return d;
    };

    // Hand at a wheel: within its disc (rim radius + a little, the wheel's
    // thickness + a little). The client does not collide these brushes
    // (a trace from the hand to the hub hit the world behind), so this goes
    // by the server's bounds.
    auto touching = [&](const ValveInfo& v, const Vector& hand) {
        float radius = 0.f, along = 0.f;
        planeDir(v, hand, radius, along);
        // Not at the hub: no leverage there (and its direction is noisy).
        return v.radius > 2.f && radius > std::max(3.f, 0.35f * v.radius) && radius < v.radius + 4.f
            && fabsf(along) < v.depth + 5.f;
    };

    // Gun hand: as on ladders (LadderGunHand): 0 = holstered for the turn
    // and drawn again after, 1 = only an empty hand grabs, 2 = holstered.
    const int gunHand = bmvr::g_LeftHanded ? 0 : 1;
    const bool gunOut = m_HasHeldWeapon && !m_EmptyHands;
    const int gunHandMode = static_cast<int>(bmvr::g_LadderGunHand + 0.5f);

    float turn[2] = { 0.f, 0.f };
    for (int h = 0; h < 2; ++h)
    {
        ValvePin& pin = m_ValvePin[h];
        const bool grip = m_LadderGrip[h].load(std::memory_order_acquire) && valid[h];
        const bool ladder = m_LadderPin[h].valid && bmvr::g_PhysicalLadders;
        const bool blocked = !pin.valid && gunOut
            && ((h == gunHand && gunHandMode == 1) || (h != gunHand && m_SupportNearGun.load(std::memory_order_acquire)));
        // Holding: follow the hand round the axis.
        if (pin.valid)
        {
            const ValveInfo* v = findInfo(pin.index);
            const char* why = !grip ? "grip released" : !v ? "valve gone" : nullptr;
            if (!why)
            {
                // Rim point turned with the wheel; the controller is drawn
                // LadderHandBack in front of it (the player's side), as on rungs.
                pin.rim = v->origin + RotateAbout(pin.offset, v->axis, WrapDeg(v->axisDeg - pin.grabDeg));
                const Vector front = (body - v->origin).Dot(v->axis) >= 0.f ? v->axis : v->axis * -1.f;
                pin.world = pin.rim + front * bmvr::g_LadderHandBack;
                const float off = (world[h] - pin.world).Length();
                pin.maxOff = std::max(pin.maxOff, off);
                if (off > kReleaseHu)
                    why = "hand pulled off";
            }
            if (why)
            {
                pin.valid = false;
                if (s_logs++ < 60)
                    Game::logMsg("Valve: %s hand lets go of entity %d (%s; hand at most %.1f units off the rim point)",
                        h == 0 ? "left" : "right", pin.index, why, pin.maxOff);
            }
            else
            {
                if (buzz == pin.index)
                    PulseHandHaptic(role(h), 3000, 0.8f);   // locked: it does not give
                float radius = 0.f, along = 0.f;
                const Vector cur = planeDir(*v, world[h], radius, along);
                if (radius > 1.f)
                {
                    // Adapted from HL2VR (server/buttons.cpp, CMomentaryRotButton::HandMoveThink)
                    const float det = v->axis.Dot(CrossProduct(pin.prevDir, cur));
                    const float dot = pin.prevDir.Dot(cur);
                    turn[h] = atan2f(det, dot) * 180.f / 3.14159265f;
                    pin.prevDir = cur;
                }
                // Glove along the rim: thumb toward the body's middle.
                Vector radial = pin.rim - v->origin;
                radial -= v->axis * radial.Dot(v->axis);
                VectorNormalize(radial);
                Vector t = CrossProduct(v->axis, radial);
                const Vector toBody = body - pin.rim;
                const float side = t.Dot(toBody);
                pin.tangent = (h == 0) == (side > 0.f) ? t : t * -1.f;
                // A light tick every 12 degrees of wheel turn.
                if (fabsf(WrapDeg(v->axisDeg - pin.hapticDeg)) >= 12.f)
                {
                    pin.hapticDeg = v->axisDeg;
                    PulseHandHaptic(role(h), 600, 0.25f);
                }
            }
        }
        // Touch / grab.
        bool touch = false;
        const ValveInfo* at = nullptr;
        if (!pin.valid && valid[h] && !ladder && !blocked)
        {
            for (const ValveInfo& v : infos)
                if (touching(v, world[h]))
                {
                    at = &v;
                    touch = true;
                    break;
                }
        }
        if (!at && !pin.valid && grip && !s_prevGrip[h] && valid[h] && s_logs < 60)
        {
            // Grip with no wheel in reach: the nearest one, for the log.
            for (const ValveInfo& v : infos)
            {
                float radius = 0.f, along = 0.f;
                planeDir(v, world[h], radius, along);
                if (radius < 96.f && fabsf(along) < 48.f)
                {
                    ++s_logs;
                    Game::logMsg("Valve: %s grip not at entity %d (radius %.1f of %.1f, %.1f off the plane of %.1f%s%s)",
                        h == 0 ? "left" : "right", v.index, radius, v.radius, along, v.depth,
                        ladder ? ", hand on a ladder" : "", blocked ? ", gun hand blocked" : "");
                }
            }
        }
        if (at && grip && !s_prevGrip[h])
        {
            float radius = 0.f, along = 0.f;
            pin.prevDir = planeDir(*at, world[h], radius, along);
            if (radius > 2.f)
            {
                pin.valid = true;
                pin.index = at->index;
                // On the rim's centre line, in the wheel's plane (bounds
                // radius less the rim's own half thickness).
                const float rim = at->radius - 2.f > 3.f ? at->radius - 2.f : radius;
                pin.offset = pin.prevDir * rim;
                pin.grabDeg = at->axisDeg;
                pin.hapticDeg = at->axisDeg;
                pin.maxOff = 0.f;
                pin.rim = at->origin + pin.offset;
                pin.world = world[h];
                pin.tangent = Vector(0.f, 0.f, 1.f);
                PulseHandHaptic(role(h), 1500, 0.4f);
                if (h == gunHand && gunOut)
                {
                    m_EmptyHands = true;
                    s_autoHolstered = gunHandMode == 0;
                    Game::logMsg("Valve grab: weapon holstered%s", gunHandMode == 0 ? "" : " (stays holstered)");
                }
                if (s_logs++ < 60)
                    Game::logMsg("Valve: %s hand grabs entity %d (radius %.1f of %.1f, %.1f off the plane, pos %.3f%s)",
                        h == 0 ? "left" : "right", at->index, radius, at->radius, along, at->pos, at->locked ? ", locked" : "");
            }
        }
        m_ValveTouch[h].store(touch || pin.valid, std::memory_order_release);
        s_prevGrip[h] = grip;
    }

    // One turn per valve and tick; both hands on it = their average.
    int index = 0;
    float deg = 0.f;
    if (m_ValvePin[0].valid && m_ValvePin[1].valid && m_ValvePin[0].index == m_ValvePin[1].index)
    {
        index = m_ValvePin[0].index;
        deg = 0.5f * (turn[0] + turn[1]);
    }
    else
    {
        for (int h = 0; h < 2 && !index; ++h)
            if (m_ValvePin[h].valid && turn[h] != 0.f)
            {
                index = m_ValvePin[h].index;
                deg = turn[h];
            }
    }
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        g_Shared.held[0] = m_ValvePin[0].valid ? m_ValvePin[0].index : 0;
        g_Shared.held[1] = m_ValvePin[1].valid ? m_ValvePin[1].index : 0;
        if (index)
        {
            if (g_Shared.pendingIndex != index)
                g_Shared.pendingDeg = 0.f;
            g_Shared.pendingIndex = index;
            g_Shared.pendingDeg += deg;
        }
    }

    // Holstered for the turn: the weapon comes back 300 ms after the gun
    // hand lets go, unless the player changed weapons meanwhile.
    if (s_autoHolstered)
    {
        const ULONGLONG now = GetTickCount64();
        if (!m_EmptyHands)
            s_autoHolstered = false;
        else if (!m_ValvePin[gunHand].valid)
        {
            if (!s_freeSince)
                s_freeSince = now;
            else if (now - s_freeSince > 300)
            {
                m_EmptyHands = false;
                s_autoHolstered = false;
                s_freeSince = 0;
                Game::logMsg("Valve: let go, weapon back");
            }
        }
        else
            s_freeSince = 0;
    }
}
