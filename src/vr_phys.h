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
