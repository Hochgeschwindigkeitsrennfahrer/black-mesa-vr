// A prop in the hand against clutter (user 2026-12-28: a telephone in the hand went through a binder on the desk but not
// through the monitor). To the game phones, folders, cans, keyboards and crate boards are debris, and debris meets only what
// is not: never each other. In the hand a prop is interactive debris (it must not block the player), the same rule.
// So: while it is in the hand it is solid to debris that can move. Let go, the game's rule again.
//  - Only the answer about the groups changes. Owner, parent, constraint, not solid, contents: the game's, before and after.
//  - The game's guards against jitter stay (user): debris half a second in something, or under something heavy that does not
//    come to rest, passes it until the two are apart. So a prop pressed onto clutter for long can go into it.
//  - Two props in the hands: their own contact (vr_held_touch.cpp), not this one.
#include "bmvr_prof.h"
#include "vr_held_clutter.h"
#include "game.h"
#include "hooks.h"
#include "vr_phys.h"

namespace
{
    constexpr int kDebris = 1, kInteractiveDebris = 3;   // COLLISION_GROUP_*; 2 = debris that sets off triggers

    // The physics step runs in the server's tick: all of this is the game thread.
    void* g_Held[2] = {};
    bool g_Pair = false;   // the pair vphysics asks about now has one of them

    bool Is(const void* ent) { return ent && (ent == g_Held[0] || ent == g_Held[1]); }
    bool IsClutter(int group) { return group >= kDebris && group <= kInteractiveDebris; }
}

void HeldClutter::Begin(void* ent)
{
    if (ent && !Is(ent))
        g_Held[g_Held[0] ? 1 : 0] = ent;
}

void HeldClutter::End(void* ent)
{
    for (void*& h : g_Held)
        if (h == ent)
            h = nullptr;
}

int __fastcall HeldClutter::dPairShouldCollide(void* self, void*, void* phys0, void* phys1, void* ent0, void* ent1)
{
    g_Pair = ent0 && ent1 && Is(ent0) != Is(ent1) && VrPhys::IsMoveable(phys0) && VrPhys::IsMoveable(phys1);
    const int hit = Hooks::hkPairShouldCollide.fOriginal(self, phys0, phys1, ent0, ent1);
    g_Pair = false;
    return hit;
}

bool __fastcall HeldClutter::dGroupsShouldCollide(void* rules, void*, int group0, int group1)
{
    if (g_Pair && IsClutter(group0) && IsClutter(group1))
    {
        static bool s_logged = false;
        if (!s_logged)
            Game::logMsg("Held props: solid to clutter (first pair: groups %d and %d)", group0, group1);
        s_logged = true;
        return true;
    }
    return Hooks::hkGroupsShouldCollide.fOriginal(rules, group0, group1);
}
