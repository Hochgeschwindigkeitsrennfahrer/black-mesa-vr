#pragma once
// The game's side of the fingers at surfaces (vr_finger_touch.h): the glove pass tells how the player holds the fingers and
// draws them as they lie, the hands' collision step (VR::UpdateFreeHandsSolid) finds how that is.
#include "vr_finger_touch.h"

namespace FingerTouch
{
    // Glove pass: another glove on that hand. mirrored: drawn reflected (left-handed mode).
    void NoteGlove(bool physLeft, const PropGrip::Hand& hand, bool mirrored);
    // Glove pass: the fingers' curls, changed to how they lie. plain: nothing but the controller moves them now (else
    // whatever is left of it goes away). True when a curl was changed.
    bool Show(bool physLeft, bool plain, float* curls, float seconds);
    // Glove pass: the resting pose of the glove on that hand (Rest) and how much of it shows: all for a plain hand, eased.
    float RestShare(bool physLeft, bool plain, float seconds, Rest& out);
}
