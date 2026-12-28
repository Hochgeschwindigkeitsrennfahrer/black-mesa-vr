#pragma once
#include <algorithm>
#include <cmath>

// The magazine item (w_9mmarclip, a block of 28 triangles) against the gun's own magazine (v_mp5, bone Clip_New), which is
// drawn in its place (vr_pulled_mag_draw.h) and held as one from the pouch is (vr_held_mag_grip.h).
namespace PulledMag
{
    struct Fit
    {
        unsigned item, gun;      // checksums: w_9mmarclip.mdl, v_mp5.mdl
        float rot[3][3];         // Clip_New -> the item's model
        float gunMid[3], itemMid[3];
        const char* model = "models/weapons/v_mp5.mdl";
        const char* bone = "Clip_New";
        int body = 0;
        int outline = 2;         // ReloadGhost::Part of its shape when pointed at (kMp5Mag), -1 = the item's own
        // Black Mesa's: half the size of what is drawn along the gun bone's axes, and the corners of the item's collision model (.phy). The game
        // does not scale the item's physics with its model, so the small magazine in the big box hung in the air (0 = left so).
        float half[3] = {};
        const float (*phys)[3] = nullptr;
        int physCount = 0;
    };
    // In the item's bone: w_9mmarclip's is turned 90 degrees from its entity.
    inline constexpr float kPhysMp5[10][3] = { { 7.18f, 1.32f, 2.31f }, { -2.74f, -1.87f, 2.27f }, { 7.72f, -1.66f, 2.31f }, { -6.33f, 2.12f, 2.26f },
        { -7.15f, -0.87f, 2.25f }, { -6.32f, 2.12f, 0.46f }, { 7.19f, 1.32f, 0.51f }, { -7.14f, -0.86f, 0.45f }, { 7.73f, -1.66f, 0.51f }, { -2.73f, -1.86f, 0.47f } };
    inline constexpr float kPhysShells[10][3] = { { 3.93f, 3.51f, 5.68f }, { -4.66f, 3.51f, -0.01f }, { -4.66f, 3.51f, 5.73f }, { 3.93f, 3.51f, -0.01f },
        { 3.93f, -3.5f, -0.01f }, { -4.66f, -3.5f, -0.01f }, { -4.66f, -3.5f, 5.73f }, { -4.66f, 0.f, 11.46f }, { 3.93f, 0.01f, 11.41f }, { 3.93f, -3.5f, 5.68f } };
    inline constexpr float kPhysRocket[16][3] = { { 2.65f, -2.65f, 10.5f }, { 0.f, -3.75f, 10.5f }, { 3.75f, 0.f, 10.5f }, { 2.65f, 2.65f, 10.5f },
        { 0.f, 3.75f, 10.5f }, { -2.65f, 2.65f, 10.5f }, { -3.75f, 0.f, 10.5f }, { -2.65f, -2.65f, 10.5f }, { 2.65f, -2.65f, -9.5f }, { 0.f, -3.75f, -9.5f },
        { 3.75f, 0.f, -9.5f }, { 2.65f, 2.65f, -9.5f }, { 0.f, 3.75f, -9.5f }, { -2.65f, 2.65f, -9.5f }, { -3.75f, 0.f, -9.5f }, { -2.65f, -2.65f, -9.5f } };
    inline constexpr float kPhysXbow[17][3] = { { 3.47f, 3.49f, 2.62f }, { 3.47f, 3.49f, 1.46f }, { -1.02f, 3.7f, 2.62f }, { -1.02f, 3.7f, 1.46f },
        { -2.38f, 2.21f, 2.95f }, { 3.08f, -0.6f, 2.95f }, { -0.82f, -2.06f, 2.95f }, { 3.55f, -1.99f, 2.95f }, { -2.38f, 2.21f, 1.13f }, { 3.08f, -0.6f, 1.13f },
        { -0.82f, -2.06f, 1.13f }, { 3.55f, -1.99f, 1.13f }, { 7.26f, 1.01f, 2.61f }, { 7.26f, 1.01f, 1.47f }, { -7.44f, 0.96f, 2.53f }, { -7.44f, 0.96f, 1.55f },
        { 3.55f, -2.74f, 2.04f } };
    // The lowest of them along `up` (the item's axes' share of upwards).
    inline float PhysLow(const Fit& fit, const float up[3])
    {
        float low = 1e9f;
        for (int i = 0; i < fit.physCount; ++i)
            low = std::min(low, up[0] * fit.phys[i][0] + up[1] * fit.phys[i][1] + up[2] * fit.phys[i][2]);
        return low;
    }
    // Black Mesa, Blue Shift. The two meshes laid over each other: 0.28 / 0.20 units apart, the item 1.75 / 1.29 times as large.
    inline constexpr Fit kFits[2] = {
        { 0xf5ba4269u, 0xca752aaeu, { { 0.f, -0.2504f, -0.9681f }, { 0.f, -0.9681f, 0.2504f }, { -1.f, 0.f, 0.f } },
            { 0.f, -9.166f, -9.669f }, { 0.513f, 0.168f, 1.363f },
            "models/weapons/v_mp5.mdl", "Clip_New", 0, 2, { 0.5f, 1.67f, 4.16f }, kPhysMp5, 10 },
        { 0x730722d1u, 0x7eb0362bu, { { 0.f, 0.1925f, -0.9813f }, { 0.f, -0.9813f, -0.1925f }, { -1.f, 0.f, 0.f } },
            { -0.011f, -0.25f, -0.467f }, { 0.12f, -0.024f, 0.662f } },
    };
    // Shells out of a shotgun (user 2026-12-27) in place of the box w_shotbox: v_shotgun's bone_shell, 4.27 long (x) and 1.56 thick.
    inline constexpr unsigned kShellBox = 0x0b09b61fu;
    inline constexpr int kShellsMost = 3;
    // The middle of the bundle at the middle of the box, the shells along its longest side (z).
    inline constexpr Fit kShell = { kShellBox, 0x65ddbf10u, { { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f } },
        { 2.08f, 0.f, 0.45f }, { 0.f, 0.f, 5.79f },
        "models/weapons/v_shotgun.mdl", "bone_shell", 0, 4, { 2.13f, 0.77f, 0.77f }, kPhysShells, 10 };
    // A rocket let go of in place of the canister w_rpgammo: v_rpg's RPG_Projectile, long axis x (body part "rocket", its second model).
    inline constexpr Fit kRocket = { 0x74062e71u, 0x95982a11u, { { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f } },
        { -1.46f, 0.f, 0.f }, { 0.033f, 0.f, 0.438f },
        "models/weapons/v_rpg.mdl", "RPG_Projectile", 7, 11, { 14.14f, 2.11f, 2.11f }, kPhysRocket, 16 };
    // A crossbow magazine. v_crossbow's own has no bolts in it: they are other bones (kXbowBolts), drawn for the rounds it has.
    inline constexpr Fit kXbow = { 0x8f185052u, 0x6e616dc4u, { { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f } },
        { 0.f, 0.f, 0.f }, { 0.041f, 1.599f, 2.041f },
        "models/weapons/v_crossbow.mdl", "clip_export_bone", 0, 6, { 0.86f, 6.53f, 3.77f }, kPhysXbow, 17 };
    struct Bolt
    {
        const char* bone;
        float cos, sin, y, z;    // turned in the magazine's bone, and where (tools/mdl_anim.py, idle1 = the bind pose)
    };
    // From the top one down: the spring pushes them up.
    inline constexpr Bolt kXbowBolts[4] = { { "Bolt02_Cntl", 0.9962f, 0.0872f, 2.230f, 2.208f }, { "Bolt03_Cntl", 0.9659f, 0.2588f, 0.548f, 1.895f },
        { "Bolt04_Cntl", 0.9397f, 0.3420f, -1.287f, 1.234f }, { "Bolt05_Cntl", 0.8660f, 0.5f, -2.816f, 0.487f } };
    // Bone to world of a bolt from the magazine's.
    inline void BoltAt(const float mag[3][4], const Bolt& b, float out[3][4])
    {
        for (int r = 0; r < 3; ++r)
        {
            out[r][0] = mag[r][1] * b.cos + mag[r][2] * b.sin;
            out[r][1] = mag[r][2] * b.cos - mag[r][1] * b.sin;
            out[r][2] = mag[r][0];
            out[r][3] = mag[r][1] * b.y + mag[r][2] * b.z + mag[r][3];
        }
    }
    // Black Mesa's Glock magazine: the two meshes laid over each other, 0.14 units apart (user 2026-12-28: the item's own
    // outline was larger than the magazine).
    inline constexpr float kPhysGlock[11][3] = { { -1.11f, -2.88f, 1.68f }, { 0.38f, -3.52f, 1.3f }, { 0.91f, -2.69f, 1.86f }, { -1.11f, -2.88f, 0.91f },
        { -1.28f, 3.41f, 2.02f }, { 0.98f, 3.02f, 2.02f }, { -1.28f, 3.66f, 1.3f }, { 1.17f, 2.97f, 1.3f }, { 0.92f, 2.79f, 0.58f }, { 0.91f, -2.69f, 0.73f },
        { -1.26f, 3.66f, 0.58f } };
    inline constexpr Fit kGlock = { 0x76364331u, 0xa188fd7cu, { { 0.f, -1.f, 0.f }, { -1.f, 0.f, 0.f }, { 0.f, 0.f, -1.f } },
        { 3.331f, -0.129f, 0.038f }, { -0.075f, 0.118f, 1.32f },
        "models/weapons/v_glock.mdl", "bone_clip", 0, 0, { 3.84f, 1.32f, 0.82f }, kPhysGlock, 11 };
    inline constexpr float kShellAt[kShellsMost][2] = { { -0.8f, 0.f }, { 0.8f, 0.f }, { 0.f, 1.39f } };
    // Bone to world of shell i from the first one's: two side by side, the third on top.
    inline void ShellAt(const float first[12], int i, float out[12])
    {
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
                out[r * 4 + c] = first[r * 4 + c];
            out[r * 4 + 3] = first[r * 4 + 3] + first[r * 4 + 1] * kShellAt[i][0] + first[r * 4 + 2] * kShellAt[i][1];
        }
    }
    // How far what is drawn reaches down from the point laid on the item, in the gun model's units; up: the gun bone's axes'
    // share of upwards.
    inline float DrawnBelow(const Fit& fit, const float up[3], int shells)
    {
        const bool round = fit.half[1] == fit.half[2];
        const float half = std::fabs(up[0]) * fit.half[0]
            + (round ? std::hypot(up[1], up[2]) * fit.half[1] : std::fabs(up[1]) * fit.half[1] + std::fabs(up[2]) * fit.half[2]);
        float below = half;
        for (int i = 0; i < shells; ++i)
        {
            const float b = half - up[1] * (kShellAt[i][0] - fit.gunMid[1]) - up[2] * (kShellAt[i][1] - fit.gunMid[2]);
            below = i ? std::max(below, b) : b;
        }
        return below;
    }
}
