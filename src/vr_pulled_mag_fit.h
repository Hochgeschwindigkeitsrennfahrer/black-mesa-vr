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
    // Shells out of a shotgun (user 2026-12-27) in place of the box w_shotbox: v_shotgun's bone_shell, 4.27 long (x) and 1.56 thick.
    inline constexpr unsigned kShellBox = 0x0b09b61fu;
    inline constexpr int kShellsMost = 3;
    // The middle of the bundle at the middle of the box, the shells along its longest side (z).
    inline constexpr Fit kShell = { kShellBox, 0x65ddbf10u, { { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f } },
        { 2.08f, 0.f, 0.45f }, { 0.f, 0.f, 5.79f } };
    // Bone to world of shell i from the first one's: two side by side, the third on top.
    inline void ShellAt(const float first[12], int i, float out[12])
    {
        constexpr float kAt[kShellsMost][2] = { { -0.8f, 0.f }, { 0.8f, 0.f }, { 0.f, 1.39f } };
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
                out[r * 4 + c] = first[r * 4 + c];
            out[r * 4 + 3] = first[r * 4 + 3] + first[r * 4 + 1] * kAt[i][0] + first[r * 4 + 2] * kAt[i][1];
        }
    }
}
