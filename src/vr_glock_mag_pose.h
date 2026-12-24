#pragma once
#include "vr_clip_hand_poses.h"

// The left hand on the Glock's magazine (vr_mag_palm.h), same layout as vr_clip_hand_poses.h: the magazine's bone and
// the 15 finger joints relative to L_Wrist. Not from a reload clip: the clips show little of that hand. Fitted
// 2026-12-24 to the magazine's own mesh (v_glock bone_clip: x -0.5..7.2 bottom to top, front -y, 1.6 wide) with the
// hands' skinned meshes from the viewmodels (HEV glove and Blue Shift's hand): the
// skin of the thumb, index and middle finger at most 0.07 units (1 mm of the drawn hand) into it on both. Black Mesa's and
// Blue Shift's magazine are the same mesh in the same bone frame, and so are the hands' finger bones: one pose for both.
// The magazine leans in the hand as tuned in the headset 2026-11-20 (0.50 forward, 0.17 right, 0.85 up of the controller).
namespace GlockMagPose
{
    // Carried: thumb on the magazine's back (+y, the face toward the player), index finger round the front, the
    // tips on the right side (user 2026-12-24, drawn: not on the left side), all on the lowest third; the other two curled below.
    inline constexpr ClipHandPose::Pose kPinch =
        { "glock magazine", "pinch on the base", 0.f, "bone_clip",
          { 0.3912f, -0.7763f, 0.4943f, 5.8762f, -0.8815f, -0.1616f, 0.4437f, -1.4784f, -0.2646f, -0.6093f, -0.7475f, -2.2189f },
          {
            { 0.6574f, 0.7530f, -0.0257f, 1.7720f, -0.5115f, 0.4211f, -0.7491f, -1.1680f, -0.5534f, 0.5056f, 0.6619f, -1.1980f }, // L_Thumb1
            { 0.7688f, 0.6389f, -0.0257f, 3.6591f, -0.4380f, 0.4971f, -0.7491f, -2.6361f, -0.4659f, 0.5871f, 0.6619f, -2.7864f }, // L_Thumb2
            { 0.7684f, 0.6395f, -0.0257f, 4.8538f, -0.4383f, 0.4967f, -0.7491f, -3.3167f, -0.4664f, 0.5868f, 0.6619f, -3.5104f }, // L_Thumb3
            { 0.8599f, 0.1407f, 0.4907f, 5.8350f, -0.1222f, 0.9900f, -0.0697f, -1.9450f, -0.4956f, 0.0000f, 0.8685f, 0.1940f }, // L_Index1
            { 0.4834f, 0.1407f, 0.8640f, 7.3118f, -0.0687f, 0.9900f, -0.1228f, -2.1549f, -0.8727f, 0.0000f, 0.4882f, -0.6572f }, // L_Index2
            { 0.0308f, 0.1407f, 0.9896f, 7.8665f, -0.0044f, 0.9900f, -0.1407f, -2.2338f, -0.9995f, 0.0000f, 0.0311f, -1.6586f }, // L_Index3
            { 0.4428f, -0.3527f, 0.8243f, 5.8420f, 0.1669f, 0.9357f, 0.3107f, -0.7530f, -0.8810f, 0.0000f, 0.4732f, 0.2140f }, // L_Middle1
            { -0.0068f, -0.3527f, 0.9357f, 6.4856f, -0.0026f, 0.9357f, 0.3527f, -0.5104f, -1.0000f, 0.0000f, -0.0073f, -1.0666f }, // L_Middle2
            { -0.2524f, -0.3527f, 0.9010f, 6.4773f, -0.0951f, 0.9357f, 0.3396f, -0.5135f, -0.9629f, 0.0000f, -0.2697f, -2.2826f }, // L_Middle3
            { 0.3153f, 0.0000f, 0.9490f, 5.8530f, 0.0000f, 1.0000f, 0.0000f, 0.4150f, -0.9490f, 0.0000f, 0.3153f, 0.2560f }, // L_Ring1
            { -0.9041f, 0.0000f, 0.4274f, 6.3641f, 0.0000f, 1.0000f, 0.0000f, 0.4150f, -0.4274f, 0.0000f, -0.9041f, -1.2821f }, // L_Ring2
            { -0.9365f, 0.0000f, -0.3508f, 5.2431f, 0.0000f, 1.0000f, 0.0000f, 0.4150f, 0.3508f, 0.0000f, -0.9365f, -1.8121f }, // L_Ring3
            { 0.2187f, -0.0500f, 0.9745f, 5.9300f, 0.0109f, 0.9988f, 0.0488f, 1.4600f, -0.9757f, 0.0000f, 0.2190f, 0.0000f }, // L_Pinky1
            { -0.9566f, -0.0500f, 0.2871f, 6.2639f, -0.0479f, 0.9988f, 0.0144f, 1.4767f, -0.2875f, 0.0000f, -0.9578f, -1.4895f }, // L_Pinky2
            { -0.8470f, -0.0500f, -0.5292f, 5.2389f, -0.0424f, 0.9988f, -0.0265f, 1.4254f, 0.5298f, 0.0000f, -0.8481f, -1.7975f }, // L_Pinky3
          } };

    // Pushing: flat hand, the base plate on the middle of the palm.
    inline constexpr ClipHandPose::Pose kPush =
        { "glock magazine push", "flat palm under the base", 0.f, "bone_clip",
          { 0.1532f, -0.8047f, 0.5736f, 3.8437f, -0.1073f, 0.5635f, 0.8192f, -0.7472f, -0.9824f, -0.1870f, 0.0000f, -1.7339f },
          {
            { 0.8231f, 0.5455f, -0.1574f, 1.7720f, -0.4910f, 0.8232f, 0.2851f, -1.1680f, 0.2852f, -0.1573f, 0.9455f, -1.1980f }, // L_Thumb1
            { 0.8825f, 0.4431f, -0.1574f, 4.1347f, -0.3889f, 0.8760f, 0.2851f, -2.5773f, 0.2643f, -0.1903f, 0.9455f, -0.3795f }, // L_Thumb2
            { 0.9223f, 0.3527f, -0.1574f, 5.5061f, -0.2995f, 0.9105f, 0.2851f, -3.1816f, 0.2440f, -0.2158f, 0.9455f, 0.0312f }, // L_Thumb3
            { 0.9926f, 0.0699f, 0.0996f, 5.8350f, -0.0696f, 0.9976f, -0.0070f, -1.9450f, -0.0998f, 0.0000f, 0.9950f, 0.1940f }, // L_Index1
            { 0.9640f, 0.0699f, 0.2565f, 7.5397f, -0.0676f, 0.9976f, -0.0180f, -2.0645f, -0.2571f, 0.0000f, 0.9664f, 0.0225f }, // L_Index2
            { 0.9336f, 0.0699f, 0.3514f, 8.6459f, -0.0655f, 0.9976f, -0.0246f, -2.1421f, -0.3523f, 0.0000f, 0.9359f, -0.2725f }, // L_Index3
            { 0.9950f, 0.0000f, 0.0998f, 5.8420f, 0.0000f, 1.0000f, 0.0000f, -0.7530f, -0.0998f, 0.0000f, 0.9950f, 0.2140f }, // L_Middle1
            { 0.9713f, 0.0000f, 0.2377f, 7.2884f, 0.0000f, 1.0000f, 0.0000f, -0.7530f, -0.2377f, 0.0000f, 0.9713f, 0.0689f }, // L_Middle2
            { 0.9428f, 0.0000f, 0.3335f, 8.4696f, 0.0000f, 1.0000f, 0.0000f, -0.7530f, -0.3335f, 0.0000f, 0.9428f, -0.2202f }, // L_Middle3
            { 0.9910f, -0.0600f, 0.1195f, 5.8530f, 0.0595f, 0.9982f, 0.0072f, 0.4150f, -0.1197f, 0.0000f, 0.9928f, 0.2560f }, // L_Ring1
            { 0.9593f, -0.0600f, 0.2759f, 7.4593f, 0.0576f, 0.9982f, 0.0166f, 0.5115f, -0.2764f, 0.0000f, 0.9611f, 0.0620f }, // L_Ring2
            { 0.9270f, -0.0600f, 0.3703f, 8.6488f, 0.0557f, 0.9982f, 0.0222f, 0.5830f, -0.3709f, 0.0000f, 0.9287f, -0.2807f }, // L_Ring3
            { 0.9791f, -0.1395f, 0.1480f, 5.9300f, 0.1380f, 0.9902f, 0.0209f, 1.4600f, -0.1494f, 0.0000f, 0.9888f, 0.0000f }, // L_Pinky1
            { 0.9368f, -0.1395f, 0.3209f, 7.4246f, 0.1320f, 0.9902f, 0.0452f, 1.6706f, -0.3240f, 0.0000f, 0.9460f, -0.2281f }, // L_Pinky2
            { 0.8916f, -0.1395f, 0.4307f, 8.4284f, 0.1257f, 0.9902f, 0.0607f, 1.8121f, -0.4350f, 0.0000f, 0.9004f, -0.5754f }, // L_Pinky3
          } };

    // Middle of the base plate in the magazine bone's frame (model units).
    inline constexpr float kBase[3] = { -0.27f, -0.10f, 0.03f };
}
