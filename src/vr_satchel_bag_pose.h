#pragma once
#include "vr_clip_hand_poses.h"

// The left hand on the satchel charge: Black Mesa's own hold (v_satchel's idle), round the bag's side with the fingers on its
// flat back and the thumb on the flap, the antenna up. Same layout as vr_clip_hand_poses.h. The bag is 0.56 units further off
// the palm than in the clip and the three outer fingers close 2..9 degrees more a joint: against the bag that is drawn
// (w_satchel, WholeItem in hooks.cpp) the palm was 0.5 units in it. Now skin is at most 0.15 in it, with either game's hand.
// (A hold fitted from scratch round its top edge had it upside down and the thumb stretched, user 2026-12-26.)
namespace SatchelBagPose
{
    inline constexpr ClipHandPose::Pose kHold = { "satchel bag", "idle", 0.f, "SatchelSpawn",
        { 0.4042f, -0.8931f, 0.1975f, 5.1385f, -0.9107f, -0.3729f, 0.1775f, 1.1366f, -0.0849f, -0.2516f, -0.9641f, -7.1279f },
        {
            { 0.1704f, 0.7695f, 0.6155f, 1.7722f, -0.7178f, 0.5248f, -0.4574f, -1.1680f, -0.6750f, -0.3639f, 0.6418f, -1.1978f }, // L_Thumb1
            { 0.3323f, 0.7504f, 0.5714f, 2.2611f, -0.7015f, 0.6016f, -0.3821f, -3.2282f, -0.6305f, -0.2739f, 0.7262f, -3.1351f }, // L_Thumb2
            { 0.5472f, 0.6475f, 0.5304f, 2.7774f, -0.5066f, 0.7607f, -0.4059f, -4.3180f, -0.6663f, -0.0466f, 0.7442f, -4.1148f }, // L_Thumb3
            { 0.9149f, 0.0112f, 0.4035f, 5.8353f, -0.0148f, 0.9999f, 0.0057f, -1.9446f, -0.4034f, -0.0112f, 0.9150f, 0.1939f }, // L_Index1
            { 0.4420f, 0.0469f, 0.8958f, 7.4058f, -0.0713f, 0.9973f, -0.0170f, -1.9699f, -0.8942f, -0.0563f, 0.4441f, -0.4986f }, // L_Index2
            { 0.4075f, 0.0250f, 0.9129f, 7.9132f, -0.0016f, 0.9996f, -0.0267f, -2.0517f, -0.9132f, 0.0094f, 0.4074f, -1.5250f }, // L_Index3
            { 0.8739f, 0.0006f, 0.4862f, 5.8422f, -0.0040f, 1.0000f, 0.0059f, -0.7527f, -0.4862f, -0.0071f, 0.8738f, 0.2141f }, // L_Middle1
            { 0.7001f, -0.0137f, 0.7139f, 7.1128f, 0.0103f, 0.9999f, 0.0092f, -0.7585f, -0.7140f, 0.0009f, 0.7001f, -0.4927f }, // L_Middle2
            { 0.4280f, -0.0137f, 0.9037f, 7.9637f, 0.0067f, 0.9999f, 0.0121f, -0.7460f, -0.9038f, 0.0009f, 0.4280f, -1.3606f }, // L_Middle3
            { 0.8514f, -0.0142f, 0.5243f, 5.8534f, 0.0121f, 0.9999f, 0.0074f, 0.4154f, -0.5244f, 0.0000f, 0.8515f, 0.2559f }, // L_Ring1
            { 0.4533f, 0.0049f, 0.8913f, 7.2332f, -0.0320f, 0.9994f, 0.0107f, 0.4350f, -0.8908f, -0.0333f, 0.4532f, -0.5939f }, // L_Ring2
            { 0.2953f, -0.0067f, 0.9554f, 7.7954f, -0.0133f, 0.9998f, 0.0111f, 0.3953f, -0.9553f, -0.0160f, 0.2951f, -1.6987f }, // L_Ring3
            { 0.8065f, 0.0259f, 0.5907f, 5.9299f, -0.0352f, 0.9994f, 0.0042f, 1.4601f, -0.5902f, -0.0242f, 0.8069f, 0.0000f }, // L_Pinky1
            { 0.0670f, -0.0119f, 0.9977f, 7.1614f, 0.0043f, 0.9999f, 0.0116f, 1.4064f, -0.9977f, 0.0035f, 0.0670f, -0.9012f }, // L_Pinky2
            { -0.3719f, -0.0082f, 0.9283f, 7.2332f, 0.0117f, 0.9998f, 0.0135f, 1.4110f, -0.9282f, 0.0158f, -0.3717f, -1.9713f }, // L_Pinky3
        } };
}
