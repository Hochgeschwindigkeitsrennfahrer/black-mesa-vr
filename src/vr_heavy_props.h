#pragma once
// Between the physical carry (vr_carry.cpp) and the weight / two-hand code (vr_heavy_props.cpp).
#include "vr_prop_touch.h"
#include "vr_prop_weight.h"
#include "vector.h"

namespace HeavyProps
{
    using FingerFit::M34;
    using FingerFit::V3;

    // The game's pickup limits (CBasePlayer::CanPickupObject).
    constexpr float kMaxCarryKg = 35.f, kMaxCarrySize = 128.f;
    // How far from its box a hand takes something (units). Different on purpose:
    constexpr float kGripReach = 6.f;        // the grip: what the hand is at, 15 cm (user 2026-12-26: 20 was too far)
    constexpr float kTouch = 5.f;            // a prop for both hands: at it ...
    constexpr float kHeavyReach = 11.f;      // ... also when it is pointed at, or the other hand has it
    constexpr float kPointReach = 60.f;      // a second prop, pointed at with the trigger
    // (Lit from afar: kCarryReach 48 for props and the reach row for items, vr_pickup.cpp, from the middle of the thing.)

    // What a hand holds now (any thread).
    struct Carried
    {
        int index = 0;       // 0 = none
        bool left = false;   // the hand it is in
        PropWeight::What weight;
        M34 hold;            // prop -> hand frame, now
        V3 centre, size;     // its box, in its own frame
    };
    Carried HeldIn(int h);   // 0 left, 1 right
    bool HeldBlocked(int h, M34& at);   // something is in the way of what that hand holds; at: where the server has it
    Carried CarriedNow();    // the one taken first
    Carried SecondNow();     // the one in the other hand
    float Gap(const V3& p, const VR::PropBox& b);   // from its box, 0 = in it
    // What the other hand or its weapon does to the prop (vr_held_touch.cpp), a blow once. VR::m_ControllerMutex held.
    PropWeight::Touch TakeTouch();
    // The prop in one hand (0 = left) after its arm's step: what vr_held_touch.cpp puts right when it runs into the other's.
    struct InHand
    {
        int index = 0;           // 0 = none there
        PropTouch::Body body;    // solid: filled in there
        V3 centre, size;
        V3 want;                 // where the hand would have it
    };
    M34 Pose(const Vector& origin, const QAngle& angles);
    void Unpose(const M34& m, Vector& origin, QAngle& angles);
}
