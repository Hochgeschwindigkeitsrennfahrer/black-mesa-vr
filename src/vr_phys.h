#pragma once
// IPhysicsObject calls on server props (single player: vphysics.dll is in this
// process). Each call goes through the object's vtable slot only when that slot
// holds the vphysics.dll function traced in offsets.h (AGENTS.md rule 3); a slot
// that does not logs once (per slot) and the call reports false. Physical carry
// (vr_carry.cpp) and hands pushing props (vr_prop_push.cpp) share them.
#include "offsets.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vector.h"
#include <cstring>
#include <windows.h>

namespace VrPhys
{
    void LogSlotMismatch(int vt, void* fn, int rva);

    // The slot's function when it is the traced one, else nullptr.
    inline void* Slot(void* phys, int vt, int rva)
    {
        static uintptr_t s_vphysics = 0;
        if (!s_vphysics)
            s_vphysics = reinterpret_cast<uintptr_t>(GetModuleHandleA("vphysics.dll"));
        if (!phys || !s_vphysics)
            return nullptr;
        void* fn = nullptr;
        BMVR_TRY { fn = ServerDataMap::Vfn(phys, vt); }
        __except (EXCEPTION_EXECUTE_HANDLER) { fn = nullptr; }
        if (reinterpret_cast<uintptr_t>(fn) != s_vphysics + static_cast<uintptr_t>(rva))
        {
            LogSlotMismatch(vt, fn, rva);
            return nullptr;
        }
        return fn;
    }

    // Linear velocity (u/s, pending pushes included); angular: local deg/s (the
    // same function, its second pointer; pending ones included too).
    inline bool GetVelocity(void* phys, Vector& v, Vector* angular = nullptr)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_GetVelocityVt, Offsets::kCPhysicsObject_GetVelocity_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, Vector*, void*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, &v, angular); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // angular: local deg/s, nullptr = leave it.
    inline bool SetVelocity(void* phys, const Vector& v, const Vector* angular = nullptr)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_SetVelocityVt, Offsets::kCPhysicsObject_SetVelocity_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, const Vector*, const void*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, &v, angular); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    inline bool GetPosition(void* phys, Vector& at, QAngle& ang)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_GetPositionVt, Offsets::kCPhysicsObject_GetPosition_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, Vector*, QAngle*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, &at, &ang); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // Puts it there at once (nothing in between is hit); the entity follows on the next physics step while it is awake.
    inline bool SetPosition(void* phys, const Vector& at, const QAngle& ang)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_SetPositionVt, Offsets::kCPhysicsObject_SetPosition_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, const Vector&, const QAngle&, bool);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, at, ang, true); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // Not static and motion enabled. False also when the slot is not the traced one.
    inline bool IsMoveable(void* phys)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_IsMoveableVt, Offsets::kCPhysicsObject_IsMoveable_VPhysics);
        if (!fn)
            return false;
        using Fn = bool(__thiscall*)(void*);
        bool r = false;
        BMVR_TRY { r = reinterpret_cast<Fn>(fn)(phys); }
        __except (EXCEPTION_EXECUTE_HANDLER) { r = false; }
        return r;
    }

    // Frees (or pins) it where a map spawned it with its motion disabled. False: the slot is not the traced one.
    inline bool EnableMotion(void* phys, bool on)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_EnableMotionVt, Offsets::kCPhysicsObject_EnableMotion_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, bool);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, on); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // vphysics asks again what it collides with.
    inline bool RecheckCollisions(void* phys)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_RecheckCollisionFilterVt, Offsets::kCPhysicsObject_RecheckCollisionFilter_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // kg; <= 0 when unknown.
    inline float GetMass(void* phys)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_GetMassVt, Offsets::kCPhysicsObject_GetMass_VPhysics);
        if (!fn)
            return -1.f;
        using Fn = float(__thiscall*)(void*);
        float m = -1.f;
        BMVR_TRY { m = reinterpret_cast<Fn>(fn)(phys); }
        __except (EXCEPTION_EXECUTE_HANDLER) { m = -1.f; }
        return m;
    }

    // The game hears of its impacts and scrapes (CALLBACK_GLOBAL_COLLISION 1, _FRICTION 2) or not: no impact sounds then.
    // Slots 22 / 23 (+0x58 / +0x5C) write and read the word at +0x34; vphysics.dll tells the game of a hit only when both
    // objects have bit 1 there (0x14330), of a scrape by bit 2 (0x4738) (disassembled 2026-12-28). Checked by their code.
    inline bool SetImpactCalls(void* phys, bool on)
    {
        constexpr int kSetVt = 0x58, kGetVt = 0x5C;
        static const unsigned char kSet[] = { 0x55, 0x8B, 0xEC, 0x66, 0x8B, 0x45, 0x08, 0x66, 0x89, 0x41, 0x34 };
        static const unsigned char kGet[] = { 0x66, 0x8B, 0x41, 0x34, 0xC3 };
        bool ok = false;
        BMVR_TRY
        {
            void* get = phys ? ServerDataMap::Vfn(phys, kGetVt) : nullptr;
            void* set = phys ? ServerDataMap::Vfn(phys, kSetVt) : nullptr;
            if (get && set && std::memcmp(get, kGet, sizeof kGet) == 0 && std::memcmp(set, kSet, sizeof kSet) == 0)
            {
                using Get = unsigned short(__thiscall*)(void*);
                using Set = void(__thiscall*)(void*, unsigned short);
                const unsigned short now = reinterpret_cast<Get>(get)(phys);
                reinterpret_cast<Set>(set)(phys, static_cast<unsigned short>(on ? now | 3 : now & ~3));
                ok = true;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // The game's "in the player's hands" (FVPHYSICS_PLAYER_HELD): some 35 places in the server ask for it, and scripts take a
    // prop out of the hands only with it. The two slots are checked by their code (a read and a write of the
    // same word), no address needed.
    inline bool SetPlayerHeld(void* phys, bool held, bool* was = nullptr)
    {
        constexpr int kSetFlagsVt = 0x48, kGetFlagsVt = 0x4C;
        constexpr unsigned short kPlayerHeld = 4;
        bool ok = false;
        BMVR_TRY
        {
            auto* get = phys ? static_cast<const unsigned char*>(ServerDataMap::Vfn(phys, kGetFlagsVt)) : nullptr;
            auto* set = phys ? static_cast<const unsigned char*>(ServerDataMap::Vfn(phys, kSetFlagsVt)) : nullptr;
            static const unsigned char kSet[] = { 0x55, 0x8B, 0xEC, 0x66, 0x8B, 0x45, 0x08, 0x66, 0x89, 0x41 };
            if (get && set && get[0] == 0x66 && get[1] == 0x8B && get[2] == 0x41 && get[4] == 0xC3
                && std::memcmp(set, kSet, sizeof kSet) == 0 && set[sizeof kSet] == get[3])
            {
                using Get = unsigned short(__thiscall*)(void*);
                using Set = void(__thiscall*)(void*, unsigned short);
                const unsigned short now = reinterpret_cast<Get>(const_cast<unsigned char*>(get))(phys);
                if (was)
                    *was = (now & kPlayerHeld) != 0;
                const unsigned short want = static_cast<unsigned short>(held ? now | kPlayerHeld : now & ~kPlayerHeld);
                if (want != now)
                    reinterpret_cast<Set>(const_cast<unsigned char*>(set))(phys, want);
                ok = true;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // impulse in kg u/s at a world point (spins the prop about its mass centre).
    inline bool ApplyForceOffset(void* phys, const Vector& impulse, const Vector& worldPos)
    {
        void* fn = Slot(phys, Offsets::kIPhysicsObject_ApplyForceOffsetVt, Offsets::kCPhysicsObject_ApplyForceOffset_VPhysics);
        if (!fn)
            return false;
        using Fn = void(__thiscall*)(void*, const Vector*, const Vector*);
        bool ok = false;
        BMVR_TRY { reinterpret_cast<Fn>(fn)(phys, &impulse, &worldPos); ok = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }
}
