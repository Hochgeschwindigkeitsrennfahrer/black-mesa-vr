#pragma once
// Hands at living characters: they stop at the body's own hitboxes, not at the upright box the game moves it with
// (user 2026-12-27: "behind an invisible glass").
#include "sdk.h"
#include "trace.h"
#include <utility>
#include <vector>

namespace NpcTouch
{
    // A box that is turned: middle, axes (unit), half sizes.
    struct Box
    {
        Vector c, ax[3];
        float h[3];
    };
    // Shortens an engine trace to this box if it is met first; true then. ent, hitbox: what the trace says it met.
    bool ClipToBox(const Box& box, const Ray_t& ray, CGameTrace& tr, const void* ent, int hitbox);
    // The characters near the player this frame (entity index, client entity).
    void SetNear(const std::vector<std::pair<int, const void*>>& npcs);
    // Model draw: the skeleton the game made for one of them (hdr: its studiohdr_t, bones: one matrix3x4 each).
    bool IsNear(int index);
    void NoteDrawn(int index, const unsigned char* hdr, const float (*bones)[3][4], int numBones, int hitboxSet);
    // Its hitboxes are known: the game's own box is no part of the hand traces.
    bool Has(const void* client);
    // Shortens an engine trace to the first hitbox on the way.
    void Clip(const Ray_t& ray, CGameTrace& tr);
    // How far parts (centre, half size) that sit a little in a body have to move to be out of it again.
    Vector PushOut(const Vector& at, const Vector* parts, const float* half, int n);
}
