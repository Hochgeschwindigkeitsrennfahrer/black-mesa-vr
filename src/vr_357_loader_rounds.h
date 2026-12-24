#pragma once

// The six rounds in the .357's speed loader: each round's bone in the bone speed_loader (3x4 rows, model units), read
// from the stock reload clip at cycle 0.63 (tools/mdl_anim.py). They sit still in it from 0.50 to 0.63 (0.013 units in
// Black Mesa, 0.062 in Blue Shift) and have left it by 0.65.
namespace LoaderRounds
{
    // Black Mesa models/weapons/v_357.mdl, gun_reload1, Bullet1..6.
    inline constexpr unsigned kBlackMesaChecksum = 0xc7c181f6u;
    inline constexpr float kBlackMesa[6][12] = {
        { -1.0000f, -0.0000f, -0.0000f, -0.5880f, -0.0000f, 1.0000f, -0.0001f, 0.3058f, 0.0000f, -0.0001f, -1.0000f, -1.0139f },
        { -1.0000f, -0.0000f, -0.0000f, -0.0128f, -0.0000f, 1.0000f, -0.0001f, 0.6742f, 0.0000f, -0.0001f, -1.0000f, -1.0150f },
        { -1.0000f, -0.0000f, -0.0000f, 0.5939f, -0.0000f, 1.0000f, -0.0001f, 0.3251f, 0.0000f, -0.0001f, -1.0000f, -1.0195f },
        { -1.0000f, -0.0000f, -0.0000f, 0.5909f, -0.0000f, 1.0000f, -0.0001f, -0.3368f, 0.0000f, -0.0001f, -1.0000f, -1.0222f },
        { -1.0000f, 0.0000f, 0.0000f, 0.0052f, 0.0000f, 1.0000f, 0.0000f, -0.6990f, -0.0000f, 0.0000f, -1.0000f, -1.0254f },
        { -1.0000f, -0.0000f, -0.0000f, -0.5839f, -0.0000f, 1.0000f, -0.0001f, -0.3682f, 0.0000f, -0.0001f, -1.0000f, -1.0178f },
    };

    // Blue Shift models/weapons/v_357.mdl, gun_reload_empty1, Shell1..6 (the bullet follows its casing).
    inline constexpr unsigned kBlueShiftChecksum = 0x7edd3b4bu;
    inline constexpr float kBlueShift[6][12] = {
        { -0.9990f, 0.0382f, -0.0248f, -0.5829f, 0.0389f, 0.9989f, -0.0262f, 0.2934f, 0.0238f, -0.0272f, -0.9993f, -1.1956f },
        { -0.9990f, 0.0382f, -0.0248f, 0.0083f, 0.0389f, 0.9989f, -0.0262f, 0.6377f, 0.0238f, -0.0271f, -0.9993f, -1.2214f },
        { -0.9990f, 0.0382f, -0.0248f, 0.5999f, 0.0389f, 0.9989f, -0.0262f, 0.2639f, 0.0238f, -0.0271f, -0.9993f, -1.2327f },
        { -0.9990f, 0.0383f, -0.0248f, 0.5767f, 0.0389f, 0.9989f, -0.0261f, -0.3979f, 0.0238f, -0.0271f, -0.9994f, -1.2178f },
        { -0.9990f, 0.0383f, -0.0248f, -0.0238f, 0.0389f, 0.9989f, -0.0262f, -0.7362f, 0.0237f, -0.0271f, -0.9994f, -1.1948f },
        { -0.9990f, 0.0382f, -0.0248f, -0.6019f, 0.0389f, 0.9989f, -0.0262f, -0.3802f, 0.0237f, -0.0271f, -0.9993f, -1.1866f },
    };
}
