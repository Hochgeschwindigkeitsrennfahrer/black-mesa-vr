#pragma once

// A prop in the hand is solid to clutter (vr_held_clutter.cpp).
namespace HeldClutter
{
    // Game thread. Before its collision group is set, at the grab and at the let-go: that is when vphysics asks again.
    void Begin(void* ent);
    void End(void* ent);

    // CCollisionEvent::ShouldCollide (vphysics' question about two objects) and the game rules' answer by group.
    using tPairShouldCollide = int(__thiscall*)(void*, void*, void*, void*, void*);
    using tGroupsShouldCollide = bool(__thiscall*)(void*, int, int);
    int __fastcall dPairShouldCollide(void* self, void*, void* phys0, void* phys1, void* ent0, void* ent1);
    bool __fastcall dGroupsShouldCollide(void* rules, void*, int group0, int group1);
}
