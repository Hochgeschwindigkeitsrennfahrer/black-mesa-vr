#pragma once
#include "vr_clip_hand_poses.h"

// The left hand round the MP5's magazine, same layout as vr_clip_hand_poses.h. Fitted to the magazine's own mesh (Black
// Mesa v_mp5 Clip_New) with the hands' skinned meshes (HEV glove and Blue Shift's hand): finger pads within 0.05 units
// of it. Held 1.4 units lower than in the reload clip, by the magazine's lower half: from the clip's place the index
// finger went through the grenade launcher's trigger guard and the thumb into the well while the magazine went in
// (user 2026-12-26). Seated the hand is now 0.65 units clear of both games' guns; a magazine brought in up to 20 deg
// askew touches the guard by 0.07 at most.
namespace Mp5MagPose
{
    inline constexpr ClipHandPose::Pose kGrip =
        { "mp5 magazine", "fitted grip", 0.f, "Clip_New",
          { 0.0116f, -0.9315f, 0.3637f, 0.9285f, 0.0046f, -0.3637f, -0.9315f, -16.0058f, 0.9999f, 0.0125f, 0.0000f, -1.5978f },
          {
            { 0.5284f, 0.7734f, 0.3501f, 1.7720f, -0.8393f, 0.5381f, 0.0783f, -1.1680f, -0.1279f, -0.3352f, 0.9334f, -1.1980f }, // L_Thumb1
            { 0.5018f, 0.7909f, 0.3501f, 3.2886f, -0.8571f, 0.5092f, 0.0783f, -3.5771f, -0.1165f, -0.3394f, 0.9334f, -1.5652f }, // L_Thumb2
            { 0.5358f, 0.7683f, 0.3501f, 4.0685f, -0.8342f, 0.5461f, 0.0783f, -4.9090f, -0.1311f, -0.3339f, 0.9334f, -1.7462f }, // L_Thumb3
            { 0.6367f, 0.0453f, 0.7698f, 5.8350f, -0.0307f, 0.9990f, -0.0333f, -1.9450f, -0.7705f, -0.0024f, 0.6374f, 0.1940f }, // L_Index1
            { -0.3028f, 0.0453f, 0.9520f, 6.9284f, 0.0115f, 0.9990f, -0.0439f, -1.9978f, -0.9530f, -0.0024f, -0.3031f, -1.1293f }, // L_Index2
            { -0.7493f, 0.0453f, 0.6607f, 6.5809f, 0.0324f, 0.9990f, -0.0318f, -1.9847f, -0.6615f, -0.0024f, -0.7499f, -2.2229f }, // L_Index3
            { 0.8222f, 0.0368f, 0.5681f, 5.8420f, -0.0267f, 0.9993f, -0.0260f, -0.7530f, -0.5686f, 0.0063f, 0.8226f, 0.2140f }, // L_Middle1
            { 0.1129f, 0.0368f, 0.9930f, 7.0371f, 0.0021f, 0.9993f, -0.0372f, -0.7917f, -0.9936f, 0.0063f, 0.1127f, -0.6125f }, // L_Middle2
            { -0.6676f, 0.0368f, 0.7436f, 7.1745f, 0.0292f, 0.9993f, -0.0231f, -0.7892f, -0.7439f, 0.0063f, -0.6682f, -1.8208f }, // L_Middle3
            { 0.7353f, -0.0506f, 0.6758f, 5.8530f, 0.0216f, 0.9984f, 0.0512f, 0.4150f, -0.6773f, -0.0230f, 0.7353f, 0.2560f }, // L_Ring1
            { -0.1753f, -0.0506f, 0.9832f, 7.0449f, -0.0315f, 0.9984f, 0.0457f, 0.4501f, -0.9840f, -0.0230f, -0.1766f, -0.8418f }, // L_Ring2
            { -0.7735f, -0.0506f, 0.6318f, 6.8275f, -0.0537f, 0.9984f, 0.0142f, 0.4110f, -0.6315f, -0.0230f, -0.7750f, -2.0620f }, // L_Ring3
            { 0.4988f, -0.0578f, 0.8648f, 5.9300f, -0.2410f, 0.9491f, 0.2025f, 1.4600f, -0.8325f, -0.3095f, 0.4594f, 0.0000f }, // L_Pinky1
            { -0.6497f, -0.0578f, 0.7580f, 6.6914f, -0.2711f, 0.9491f, -0.1600f, 1.0920f, -0.7102f, -0.3095f, -0.6323f, -1.2708f }, // L_Pinky2
            { -0.9652f, -0.0578f, 0.2550f, 5.9952f, -0.1323f, 0.9491f, -0.2856f, 0.8014f, -0.2256f, -0.3095f, -0.9238f, -2.0318f }, // L_Pinky3
          } };
}
