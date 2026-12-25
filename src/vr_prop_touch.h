#pragma once
// Two held props against each other, one in each hand (user 2026-12-25): their own meshes meet and both give way.
// The arms have moved both already (PropWeight::Swing). That way is gone again in steps shorter than what is thin in a
// prop, and where the two meet they are put apart, each by how light it is. The arms' springs do the rest: what is pushed
// back presses on, so held against each other the two share the way.
// No game types here: tools/tests/prop_touch_test.cpp runs it by itself. The game's side is VR::HeldPropsMeet
// (vr_held_touch.cpp).
#include "vr_prop_grip.h"

#include <memory>

namespace PropTouch
{
    using FingerFit::M34;
    using FingerFit::V3;

    // A prop's surface, and points spread over it. Points are in the prop's own frame.
    struct Solid
    {
        std::shared_ptr<const PropGrip::Mesh> mesh;
        bool mirrored = false;     // the mesh is the prop's mirror image (left-handed mode, vr_prop_grip_game.cpp)
        std::vector<V3> points;
        V3 mid;                    // of its box, and how far it reaches from there
        float radius = 0.f;
    };
    std::shared_ptr<const Solid> MakeSolid(std::shared_ptr<const PropGrip::Mesh> mesh, bool mirrored);
    std::shared_ptr<const Solid> MakeBox(const V3& centre, const V3& size);

    struct Body
    {
        const Solid* solid = nullptr;
        M34 hold;                  // prop -> hand
        float kg = 1.f, inertia = 1.f;   // as it hangs on the hand (PropWeight::Inertia)
        M34 from, to;              // the hand with it, before and after this frame
    };
    struct Met
    {
        bool on = false;           // they touch
        bool in = false;           // ... and are still in each other
        V3 at, into;               // where, and the way it pushes the first one
    };
    // Moves both `to` so that they do not go through each other. They have to be apart at `from`.
    Met Meet(Body& a, Body& b);
    // They are in each other where the hands are `to`.
    bool Inside(const Body& a, const Body& b);
}
