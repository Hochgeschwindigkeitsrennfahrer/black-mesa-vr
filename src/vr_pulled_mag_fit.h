#pragma once

// The magazine item (w_9mmarclip, a block of 28 triangles) against the gun's own magazine (v_mp5, bone Clip_New), which is
// drawn in its place (vr_pulled_mag_draw.h) and held as one from the pouch is (vr_held_mag_grip.h).
namespace PulledMag
{
    struct Fit
    {
        unsigned item, gun;      // checksums: w_9mmarclip.mdl, v_mp5.mdl
        float rot[3][3];         // Clip_New -> the item's model
        float gunMid[3], itemMid[3];
    };
    // Black Mesa, Blue Shift. The two meshes laid over each other: 0.28 / 0.20 units apart, the item 1.75 / 1.29 times as large.
    inline constexpr Fit kFits[2] = {
        { 0xf5ba4269u, 0xca752aaeu, { { 0.f, -0.2504f, -0.9681f }, { 0.f, -0.9681f, 0.2504f }, { -1.f, 0.f, 0.f } },
            { 0.f, -9.166f, -9.669f }, { 0.513f, 0.168f, 1.363f } },
        { 0x730722d1u, 0x7eb0362bu, { { 0.f, 0.1925f, -0.9813f }, { 0.f, -0.9813f, -0.1925f }, { -1.f, 0.f, 0.f } },
            { -0.011f, -0.25f, -0.467f }, { 0.12f, -0.024f, 0.662f } },
    };
}
