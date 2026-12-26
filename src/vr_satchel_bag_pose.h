#pragma once
#include "vr_clip_hand_poses.h"

// The left hand on the satchel charge: round the thin front edge of the bag, the fingers on its flat back, the thumb on the
// flap, the bag in front of the knuckles (user 2026-12-26: the open hand went into the bag). Same layout as
// vr_clip_hand_poses.h. Fitted with the skinned hand meshes of both games to w_satchel's cross-section (the bag that is
// drawn, WholeItem in hooks.cpp; Blue Shift's has the same shape): finger and thumb pads within 0.1 units of it, skin at
// most 0.11 into it.
namespace SatchelBagPose
{
    inline constexpr ClipHandPose::Pose kHold = { "satchel bag", "fitted grip", 0.f, "SatchelSpawn",
        { -0.6011f, -0.7971f, -0.0579f, 8.2577f, 0.0350f, 0.0461f, -0.9983f, -0.8760f, 0.7984f, -0.6021f, 0.0002f, -8.6274f },
        {
            { 0.1376f, 0.6052f, 0.7841f, 1.7720f, -0.3203f, 0.7764f, -0.5429f, -1.1680f, -0.9373f, -0.1764f, 0.3006f, -1.1980f }, // L_Thumb1
            { 0.1671f, 0.5977f, 0.7841f, 2.1670f, -0.2819f, 0.7911f, -0.5429f, -2.0873f, -0.9448f, -0.1303f, 0.3006f, -3.8883f }, // L_Thumb2
            { 0.1964f, 0.5887f, 0.7841f, 2.4267f, -0.2425f, 0.8041f, -0.5429f, -2.5254f, -0.9501f, -0.0835f, 0.3006f, -5.3565f }, // L_Thumb3
            { 0.7583f, -0.0250f, 0.6515f, 5.8350f, 0.0190f, 0.9997f, 0.0163f, -1.9450f, -0.6517f, 0.0000f, 0.7585f, 0.1940f }, // L_Index1
            { 0.5654f, -0.0250f, 0.8244f, 7.1372f, 0.0141f, 0.9997f, 0.0206f, -1.9124f, -0.8247f, 0.0000f, 0.5656f, -0.9252f }, // L_Index2
            { 0.4600f, -0.0250f, 0.8876f, 7.7860f, 0.0115f, 0.9997f, 0.0222f, -1.8962f, -0.8879f, 0.0000f, 0.4601f, -1.8715f }, // L_Index3
            { 0.8377f, -0.1398f, 0.5280f, 5.8420f, 0.1182f, 0.9902f, 0.0745f, -0.7530f, -0.5332f, 0.0000f, 0.8460f, 0.2140f }, // L_Middle1
            { 0.6297f, -0.1398f, 0.7642f, 7.0597f, 0.0889f, 0.9902f, 0.1079f, -0.5811f, -0.7718f, 0.0000f, 0.6359f, -0.5611f }, // L_Middle2
            { 0.5527f, -0.1398f, 0.8216f, 7.8254f, 0.0780f, 0.9902f, 0.1160f, -0.4731f, -0.8297f, 0.0000f, 0.5582f, -1.4996f }, // L_Middle3
            { 0.8215f, -0.0333f, 0.5692f, 5.8530f, 0.0273f, 0.9994f, 0.0189f, 0.4150f, -0.5696f, 0.0000f, 0.8220f, 0.2560f }, // L_Ring1
            { 0.5872f, -0.0333f, 0.8088f, 7.1845f, 0.0195f, 0.9994f, 0.0269f, 0.4593f, -0.8092f, 0.0000f, 0.5875f, -0.6672f }, // L_Ring2
            { 0.5066f, -0.0333f, 0.8616f, 7.9126f, 0.0169f, 0.9994f, 0.0287f, 0.4835f, -0.8620f, 0.0000f, 0.5069f, -1.6706f }, // L_Ring3
            { 0.9055f, 0.0117f, 0.4241f, 5.9300f, -0.0106f, 0.9999f, -0.0050f, 1.4600f, -0.4241f, 0.0000f, 0.9056f, 0.0000f }, // L_Pinky1
            { 0.4709f, 0.0117f, 0.8821f, 7.3123f, -0.0055f, 0.9999f, -0.0103f, 1.4438f, -0.8822f, 0.0000f, 0.4709f, -0.6475f }, // L_Pinky2
            { 0.1412f, 0.0117f, 0.9899f, 7.8169f, -0.0017f, 0.9999f, -0.0116f, 1.4379f, -0.9900f, 0.0000f, 0.1412f, -1.5928f }, // L_Pinky3
        } };
}
