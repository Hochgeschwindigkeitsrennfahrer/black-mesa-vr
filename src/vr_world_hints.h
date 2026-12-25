#pragma once
// In-world usage hints (row "Usage hints") in Half-Life: Alyx's style (user 2026-12-24 / 25): a hologram panel with
// sharp corners floats above the hand it is about, one straight line runs from it to the button to press, lit on a
// hologram of the player's own controller. Steps that move a hand somewhere (slide, magazine well, ammo pouch) also
// get a path of chevrons from the controller to that place, which sits between four corner marks. A hint stays until
// its step is done. Colours and effects are the weapon wheel's (vr_holo_look.h).
//
// Shown and ended on the game thread (VR::ShowUsageHint / UpdateWorldHint), drawn over both eyes with the hands
// (VR::DrawWorldHint) from one Frame per stereo frame.
#include "vector.h"
#include <cstdint>

namespace WorldHints
{
    // A controller the hint is about.
    struct Target
    {
        bool on = false;
        int hand = 0;     // physical controller, 0 = left
        int part = -1;    // bmvr::ctlmodel::Part to press, -1 = the controller itself
    };
    // Where that hand has to go.
    enum class Goal : uint8_t { None, AmmoZone, GunBolt, GunMag };

    // All one stereo frame needs to draw the hint (MulticoreMode: part of VR::HandDrawSnap).
    struct Frame
    {
        bool on = false;
        uint32_t frame = 0;       // another number for every capture
        float seconds = 0.f;      // clock, both eyes the same (wraps at 600)
        float age = 0.f;          // s since it came up
        float fade = 1.f;         // to 0 once its step is done
        char text[64]{};
        char detail[64]{};
        Target target[2];
        Goal goal = Goal::None;
        bool goalOk = false;
        Vector goalPos{};         // AmmoZone: tracking space; gun parts: world, as drawn in this frame
        // Per physical hand: the grip pose's axes (OpenXR x, y, z) in the frame of the drawn hand angles
        // (forward, right, up), which come from the aim pose on some controllers.
        Vector gripAxes[2][3]{};
    };

    // Gun part positions, world, from the code that places the drawn gun's bones. Wanted: a hint points at one now.
    bool GunPartWanted();
    void PublishGunPart(Goal part, const Vector& at);
}
