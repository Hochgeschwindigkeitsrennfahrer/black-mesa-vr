#pragma once
// Between the physical carry (vr_carry.cpp) and the weight / two-hand code (vr_heavy_props.cpp).
#include "vr_prop_weight.h"
#include "vector.h"

namespace HeavyProps
{
    using FingerFit::M34;
    using FingerFit::V3;

    // The prop the game carries for the player now (any thread).
    struct Carried
    {
        int index = 0;       // 0 = none
        bool left = false;   // the hand it is in (the first one of two)
        bool flare = false;
        PropWeight::What weight;
        M34 hold;            // prop -> hand frame, now
        V3 centre, size;     // its box, in its own frame
    };
    Carried CarriedNow();
    // What the other hand or its weapon does to the prop (vr_held_touch.cpp), a blow once. VR::m_ControllerMutex held.
    PropWeight::Touch TakeTouch();
    M34 Pose(const Vector& origin, const QAngle& angles);
    void Unpose(const M34& m, Vector& origin, QAngle& angles);
}
