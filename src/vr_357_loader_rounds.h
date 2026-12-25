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

    // Juniez's Classic Weapons Pack v_357_classic.mdl, gun_reload1 at 0.62 (still from 0.50 to 0.64), Bullet1..6: learnt
    // at the first insert, the first loader taken before it was empty (user 2026-12-25).
    inline constexpr unsigned kClassicPackChecksum = 0xf9b77036u;
    inline constexpr float kClassicPack[6][12] = {
        { -1.00000f, -0.00030f, 0.00013f, -0.59208f, -0.00030f, 1.00000f, 0.00026f, 0.30124f, -0.00013f, 0.00026f, -1.00000f, -1.02551f },
        { -1.00000f, -0.00028f, 0.00014f, -0.01112f, -0.00028f, 1.00000f, 0.00021f, 0.67256f, -0.00014f, 0.00021f, -1.00000f, -1.02109f },
        { -1.00000f, -0.00023f, 0.00009f, 0.59518f, -0.00023f, 1.00000f, 0.00013f, 0.32202f, -0.00009f, 0.00013f, -1.00000f, -1.02579f },
        { -1.00000f, -0.00024f, 0.00014f, 0.60026f, -0.00024f, 1.00000f, 0.00015f, -0.34052f, -0.00014f, 0.00015f, -1.00000f, -1.03037f },
        { -1.00000f, -0.00028f, 0.00016f, 0.01431f, -0.00028f, 1.00000f, 0.00015f, -0.70607f, -0.00016f, 0.00015f, -1.00000f, -1.03552f },
        { -1.00000f, -0.00028f, 0.00010f, -0.58348f, -0.00028f, 1.00000f, 0.00018f, -0.37013f, -0.00010f, 0.00018f, -1.00000f, -1.02975f },
    };
}
