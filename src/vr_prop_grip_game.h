#pragma once
// The game's side of the prop grips (vr_prop_grip.h): takes the glove as it is drawn and the carried prop's model with its
// bones, fits the hand on a worker thread, and closes the glove's fingers. The prop's place comes back to vr_carry.cpp, the
// one place that decides where a carried prop is held (server prop and drawn prop alike).
#include "vr_prop_grip.h"

#include <memory>
#include <vector>

class Game;
struct VrHandMeshAsset;
struct VrHandMatrixRows3x4;

namespace PropTouch { struct Solid; }

namespace PropGrip
{
    // Glove pass: a free hand's glove and where it sits against its controller. mirrored: drawn reflected (left-handed mode).
    void NoteGlove(bool physLeft, bool mirrored, bool rightGlove, const VrHandMeshAsset& asset, const int fingerJoint[5][3], const M34& gloveToHand,
        const std::function<bool(MagGrip&)>& mag);   // mag: asked when the glove or its place changed
    // Glove pass: the fingers round the prop in that hand (carrying: one is held there), eased in and out over the palette.
    // True when the palette was changed.
    bool CloseGlove(bool physLeft, bool carrying, const VrHandMeshAsset& asset, float seconds, std::vector<VrHandMatrixRows3x4>& palette);

    // Carry (server tick): a prop was taken, or went to the other hand. grab: prop -> hand frame there and then; lo, hi: its box.
    // One hold per hand (a heavy prop is in both). Returns the request's number.
    unsigned Ask(bool left, const M34& grab, const V3& lo, const V3& hi);
    // The hold asked for last for that hand: where the prop goes. True once for the first guess and once for the final one.
    // request: only that one's (a heavy prop's lift asks again for the same hand); 0 = whichever is the latest.
    bool Answer(bool left, M34& prop, unsigned request = 0);
    bool Waiting(bool left);   // asked for, no answer yet
    // Game thread, client side: hands the prop's model and bones to the worker while one is asked for. invalidate: called
    // before a model's bones are read, so that they go with where the entity is now. parts: its children (a plug on its box).
    void Collect(Game* game, bool left, int index, const int* parts, int partCount, void (*invalidate)(void* clientEnt),
        bool (*poseOfBones)(const void* boneToWorld, M34& out) = nullptr);   // for one whose entity is not where its model is; held only by what is in its box
    bool Collecting(bool left);
    // The ragdoll whose end is fixed in an unseen box (a loose cable's plug), 0 = none. prop: the box to world. Goes through all entities.
    int CableIn(Game* game, const M34& prop, const V3& lo, const V3& hi, void (*invalidate)(void* clientEnt));
    // The surface of the prop asked for last for that hand (vr_prop_touch.h), once the worker has it.
    std::shared_ptr<const PropTouch::Solid> SolidOf(bool left);
}
