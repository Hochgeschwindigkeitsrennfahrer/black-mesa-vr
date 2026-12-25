#pragma once
#include "vector.h"
#include <array>

struct IDirect3DDevice9;
struct IDirect3DSurface9;

// The gun, the gloves and the player body under a water surface, seen from above it (user 2026-12-25).
// The surface writes depth and those three are drawn after it, so everything below it was cut off. The surface has to
// keep its depth while the world is drawn (scenery standing in the water needs it), so it is taken out only for them:
//   Lift, before the gun:  copies the eye (the water as it looks), marks the pixels that show the surface in the
//                          stencil (the bits the game's viewmodel pass leaves alone) and sets their depth to the far end.
//   Finish, after the gloves and the body: blends the copied water back over what was drawn below the surface, more of
//                          it the deeper, and puts the surface's depth back.
// Nothing runs unless something held is below a surface and the eye is above it.
namespace HeldWater
{
    struct View
    {
        std::array<float, 16> rows{};   // world -> clip, row by row
        Vector eye{};
        float z = 0.f;                  // the surface
    };
    // Render thread; the eye's colour and depth are bound.
    void Lift(IDirect3DDevice9* device, int eye, const View& view);
    void Finish(IDirect3DDevice9* device, int eye);
    void DeviceLost();
}
