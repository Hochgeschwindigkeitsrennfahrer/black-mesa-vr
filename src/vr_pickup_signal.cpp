// Maps listen to what the game tells a prop in the player's hands: OnPhysGunPickup / OnPhysGunDrop switch the power plugs
// (bm_c4a1a1), the crank (bm_c1a2c), the oxygen wheel (bm_c1a4c) and the gas valve (bm_c2a5h) on and off, OnPlayerPickup
// some 340 props. A prop the mod holds itself has to get the same calls, each once.
//
// The game (server.dll, disassembled 2026-12-27): CPlayerPickupController's Init and Shutdown dynamic_cast the entity to
// IPlayerPickupVPhysics and call OnPhysGunPickup(player, 2 = by the player) and OnPhysGunDrop(player, 0 = dropped, 1 = thrown),
// the Source SDK's player_pickup.h. The cast is done here by the object's own type information: no address of the game's.
//
// The other way round the game asks the player about what is held, and knows only its own pickup: "let go of this" (scripts,
// a prop pinned or taken by something else, death; CBlackMesaPlayer's ForceDropOfCarriedPhysObjects) and "what does it
// weigh" (GetHeldObjectMass, for the harm it does to what it hits). Both get the mod's answer. Found by class name and slot,
// used only with the code seen there.
#include "bmvr_prof.h"
#include "vr_pickup_signal.h"
#include "vr.h"
#include "vr_carry_weapon.h"
#include "vr_phys.h"
#include "hooks.h"
#include "offset_checks.h"
#include "game.h"
#include "bmvr_seh.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <windows.h>

namespace
{
    constexpr int kOnPickup = 2, kOnDrop = 3;                              // slots of IPlayerPickupVPhysics
    constexpr int kPickedUpByPlayer = 2, kDroppedByPlayer = 0, kThrownByPlayer = 1;
    constexpr char kInterface[] = ".?AVIPlayerPickupVPhysics@@";

    // MSVC's 32-bit type information.
    struct TypeDescriptor { const void* vtable; void* spare; char name[1]; };
    struct BaseClass { const TypeDescriptor* type; uint32_t contained; int mdisp, pdisp, vdisp; uint32_t attributes; };
    struct Hierarchy { uint32_t signature, attributes, count; const BaseClass* const* bases; };
    struct Locator { uint32_t signature; int offset, cdOffset; const TypeDescriptor* type; const Hierarchy* classes; };

    void* InterfaceOf(void* ent)
    {
        void* found = nullptr;
        BMVR_TRY
        {
            const Locator* l = ent ? (*reinterpret_cast<const Locator* const* const*>(ent))[-1] : nullptr;
            if (l && l->signature == 0 && l->classes->count < 64)
                for (uint32_t i = 0; i < l->classes->count && !found; ++i)
                {
                    const BaseClass* b = l->classes->bases[i];
                    if (b->pdisp == -1 && std::strcmp(b->type->name, kInterface) == 0)
                        found = static_cast<char*>(ent) - l->offset + b->mdisp;
                }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { found = nullptr; }
        return found;
    }

    bool Call(void* ent, void* player, int slot, int reason, const char* what)
    {
        void* to = player ? InterfaceOf(ent) : nullptr;
        if (!to)
            return false;
        using Fn = void(__thiscall*)(void*, void*, int);
        bool ok = false;
        BMVR_TRY
        {
            reinterpret_cast<Fn>((*reinterpret_cast<void***>(to))[slot])(to, player, reason);
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        static int s_logs = 0;
        if (!ok && s_logs++ < 10)
            Game::logMsg("Pickup signal: %s faulted", what);
        return ok;
    }
}

bool PickupSignal::Taken(void* ent, void* player) { return Call(ent, player, kOnPickup, kPickedUpByPlayer, "picked up"); }
bool PickupSignal::LetGo(void* ent, void* player, bool thrown)
{
    return Call(ent, player, kOnDrop, thrown ? kThrownByPlayer : kDroppedByPlayer, "let go");
}

namespace
{
    constexpr int kForceDropSlot = 0x6C8, kHeldMassSlot = 0x6CC;
    Hook<void(__thiscall*)(void*, void*)> hkForceDrop;
    Hook<float(__thiscall*)(void*, void*)> hkHeldMass;
    // Asked during a physics step as well: seen to at the next tick. The entity, or kAll.
    std::atomic<void*> g_Drop{ nullptr };
    void* const kAll = reinterpret_cast<void*>(~uintptr_t(0));

    void __fastcall dForceDrop(void* player, void*, void* only)
    {
        BMVR_PROF("hook dForceDrop");
        void* none = nullptr;
        if (!g_Drop.compare_exchange_strong(none, only ? only : kAll) && none != only)
            g_Drop.store(kAll);   // two in one tick
        hkForceDrop.fOriginal(player, only);
    }

    float __fastcall dHeldMass(void* player, void*, void* phys)
    {
        BMVR_PROF("hook dHeldMass");
        const float kg = phys && Hooks::m_VR ? Hooks::m_VR->HeldPropMass(phys) : 0.f;
        return kg > 0.f ? kg : hkHeldMass.fOriginal(player, phys);
    }
}

bool PickupSignal::DropAsked(const void* ent, void* asked) { return asked == kAll || (asked && asked == ent); }
void* PickupSignal::TakeDropAsked() { return g_Drop.exchange(nullptr); }

void PickupSignal::Install(HMODULE server)
{
    static bool s_done = false;
    if (!server || s_done)
        return;
    s_done = true;
    auto** player = static_cast<unsigned char**>(bmvr::FindClassVtable(server, ".?AVCBlackMesaPlayer@@"));
    unsigned char* drop = player ? player[kForceDropSlot / 4] : nullptr;
    unsigned char* mass = player ? player[kHeldMassSlot / 4] : nullptr;
    const bool dropOk = drop && bmvr::CodeMatches(drop, "558BEC83EC14568BF1E8????????84C074??D905") && !hkForceDrop.createHook(drop, &dForceDrop)
        && !hkForceDrop.enableHook();
    const bool massOk = mass && bmvr::CodeMatches(mass, "558BEC8B89480B000083F9FF74??8B15????????8BC125FF1F0000C1E90D03C0394CC20875??FF7508")
        && !hkHeldMass.createHook(mass, &dHeldMass) && !hkHeldMass.enableHook();
    if (!dropOk)
        Game::noteMissingOffset("scripts taking a prop out of the hands");
    if (!massOk)
        Game::noteMissingOffset("weight of a prop in the hands");
    Game::logMsg("Held props: the game's drop request %s, held weight %s", dropOk ? "hooked" : "NOT FOUND", massOk ? "hooked" : "NOT FOUND");
}
