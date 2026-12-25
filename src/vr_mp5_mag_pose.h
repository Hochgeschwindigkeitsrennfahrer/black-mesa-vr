#pragma once
#include "vr_clip_hand_poses.h"

// The left hand round the MP5's magazine, same layout as vr_clip_hand_poses.h. The reload clip's own frame has the
// thumb, ring and little finger up to 0.46 units (8 mm) inside the magazine (user 2026-12-24). The magazine sits in the
// hand as in that frame (0.1 units off the palm); the fingers are fitted to the magazine's own mesh (Black Mesa v_mp5
// Clip_New) with the hands' skinned meshes (HEV glove and Blue Shift's hand): finger pads within 0.05 units of it.
namespace Mp5MagPose
{
    inline constexpr ClipHandPose::Pose kGrip =
        { "mp5 magazine", "fitted grip", 0.f, "Clip_New",
          { 0.0128f, -0.9315f, 0.3636f, 0.7530f, -0.0068f, -0.3637f, -0.9315f, -14.7200f, 0.9999f, 0.0095f, -0.0110f, -1.6674f },
          {
            { 0.5511f, 0.7647f, 0.3338f, 1.7720f, -0.8278f, 0.5513f, 0.1041f, -1.1680f, -0.1045f, -0.3337f, 0.9368f, -1.1980f }, // L_Thumb1
            { 0.5433f, 0.7703f, 0.3338f, 3.3539f, -0.8334f, 0.5428f, 0.1041f, -3.5442f, -0.1011f, -0.3348f, 0.9368f, -1.4980f }, // L_Thumb2
            { 0.5383f, 0.7738f, 0.3338f, 4.1983f, -0.8370f, 0.5374f, 0.1041f, -4.8393f, -0.0989f, -0.3354f, 0.9368f, -1.6552f }, // L_Thumb3
            { 0.6260f, 0.0369f, 0.7790f, 5.8350f, -0.0231f, 0.9993f, -0.0287f, -1.9450f, -0.7795f, 0.0000f, 0.6264f, 0.1940f }, // L_Index1
            { -0.3944f, 0.0369f, 0.9182f, 6.9100f, 0.0146f, 0.9993f, -0.0339f, -1.9847f, -0.9188f, 0.0000f, -0.3947f, -1.1447f }, // L_Index2
            { -0.8427f, 0.0369f, 0.5372f, 6.4575f, 0.0311f, 0.9993f, -0.0198f, -1.9680f, -0.5376f, 0.0000f, -0.8432f, -2.1991f }, // L_Index3
            { 0.7423f, 0.0370f, 0.6691f, 5.8420f, -0.0275f, 0.9993f, -0.0247f, -0.7530f, -0.6695f, 0.0000f, 0.7428f, 0.2140f }, // L_Middle1
            { -0.1115f, 0.0370f, 0.9931f, 6.9210f, 0.0041f, 0.9993f, -0.0367f, -0.7929f, -0.9938f, 0.0000f, -0.1116f, -0.7592f }, // L_Middle2
            { -0.6520f, 0.0370f, 0.7573f, 6.7854f, 0.0241f, 0.9993f, -0.0280f, -0.7879f, -0.7578f, 0.0000f, -0.6525f, -1.9677f }, // L_Middle3
            { 0.6733f, -0.0231f, 0.7390f, 5.8530f, 0.0155f, 0.9997f, 0.0171f, 0.4150f, -0.7392f, 0.0000f, 0.6735f, 0.2560f }, // L_Ring1
            { -0.2947f, -0.0231f, 0.9553f, 6.9443f, -0.0068f, 0.9997f, 0.0220f, 0.4402f, -0.9556f, 0.0000f, -0.2948f, -0.9421f }, // L_Ring2
            { -0.7811f, -0.0231f, 0.6240f, 6.5789f, -0.0180f, 0.9997f, 0.0144f, 0.4317f, -0.6242f, 0.0000f, -0.7813f, -2.1270f }, // L_Ring3
            { 0.6146f, -0.0134f, 0.7887f, 5.9300f, 0.0083f, 0.9999f, 0.0106f, 1.4600f, -0.7888f, 0.0000f, 0.6146f, 0.0000f }, // L_Pinky1
            { -0.4277f, -0.0134f, 0.9038f, 6.8682f, -0.0057f, 0.9999f, 0.0121f, 1.4726f, -0.9039f, 0.0000f, -0.4277f, -1.2041f }, // L_Pinky2
            { -0.8965f, -0.0134f, 0.4428f, 6.4099f, -0.0120f, 0.9999f, 0.0060f, 1.4664f, -0.4429f, 0.0000f, -0.8966f, -2.1727f }, // L_Pinky3
          } };
}
