#pragma once
// The game's side of the prop grips (vr_prop_grip.h): takes the glove as it is drawn and the carried prop's model with its
// bones, fits the hand on a worker thread, and closes the glove's fingers. The prop's place comes back to vr_carry.cpp, the
// one place that decides where a carried prop is held (server prop and drawn prop alike).
#include "vr_prop_grip.h"

#include <vector>

class Game;
struct VrHandMeshAsset;
struct VrHandMatrixRows3x4;

namespace PropGrip
{
    // Glove pass: a free hand's glove and where it sits against its controller. mirrored: drawn reflected (left-handed mode).
    void NoteGlove(bool physLeft, bool mirrored, bool rightGlove, const VrHandMeshAsset& asset, const int fingerJoint[5][3], const M34& gloveToHand);
    // Glove pass: the fingers round the prop in that hand (carrying: one is held there), eased in and out over the palette.
    // True when the palette was changed.
    bool CloseGlove(bool physLeft, bool carrying, const VrHandMeshAsset& asset, float seconds, std::vector<VrHandMatrixRows3x4>& palette);

    // Carry (server tick): a prop was taken, or went to the other hand. grab: prop -> hand frame there and then; lo, hi: its box.
    void Ask(bool left, const M34& grab, const V3& lo, const V3& hi);
    // The hold asked for last, once: where the prop goes.
    bool Answer(M34& prop);
    // Game thread, client side: hands the prop's model and bones to the worker while one is asked for. invalidate: called
    // before a model's bones are read, so that they go with where the entity is now. parts: its children (a plug on its box).
    void Collect(Game* game, int index, const int* parts, int partCount, void (*invalidate)(void* clientEnt));
    bool Collecting();
}
