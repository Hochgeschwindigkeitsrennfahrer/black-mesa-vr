#pragma once
#include "vr_mag_palm.h"
#include "vr_clip_hand_poses.h"

// The left hand on the Glock's slide taken from any side, anywhere along it (user 2026-12-24: only the rear part could be
// held). Same layout as vr_clip_hand_poses.h. Fitted 2026-12-24 with the skinned hand meshes of both games to the gun's profile,
// which is the same along the whole slide (v_glock Bone01: x -0.4..10.0 to the muzzle, y up -1.27..0.87, z right -0.63..0.71;
// the frame below it z -0.87..0.91): skin at most 0.1 units into it. Blue Shift's v_glock has the same slide (same extents).
namespace GlockSlideGrip
{
    inline constexpr float kAngle[3] = { -30.0f, 10.0f, 55.0f };
    inline constexpr ClipHandPose::Pose kKeys[3] = {
        // low: back of the hand -30 deg from up toward the right.
        { "glock slide", "low", 0.f, "Bone01",
          { -0.1345f, 0.4981f, 0.8566f, 5.1321f, 0.9906f, 0.0469f, 0.1283f, -1.7236f, 0.0238f, 0.8658f, -0.4997f, -2.0120f },
          {
            { 0.5266f, 0.7328f, 0.4307f, 1.7720f, -0.8447f, 0.5081f, 0.1684f, -1.1680f, -0.0955f, -0.4526f, 0.8866f, -1.1980f }, // L_Thumb1
            { 0.5228f, 0.7356f, 0.4307f, 3.2836f, -0.8473f, 0.5037f, 0.1684f, -3.5926f, -0.0932f, -0.4531f, 0.8866f, -1.4722f }, // L_Thumb2
            { 0.5191f, 0.7382f, 0.4307f, 4.0961f, -0.8499f, 0.4995f, 0.1684f, -4.9094f, -0.0909f, -0.4535f, 0.8866f, -1.6170f }, // L_Thumb3
            { 0.5103f, -0.0620f, 0.8578f, 5.8350f, 0.0317f, 0.9981f, 0.0533f, -1.9450f, -0.8594f, 0.0000f, 0.5113f, 0.1940f }, // L_Index1
            { -0.2462f, -0.0620f, 0.9672f, 6.7114f, -0.0153f, 0.9981f, 0.0601f, -1.8906f, -0.9691f, 0.0000f, -0.2466f, -1.2820f }, // L_Index2
            { -0.6512f, -0.0620f, 0.7564f, 6.4289f, -0.0405f, 0.9981f, 0.0470f, -1.9081f, -0.7578f, 0.0000f, -0.6524f, -2.3940f }, // L_Index3
            { 0.5898f, 0.0440f, 0.8063f, 5.8420f, -0.0260f, 0.9990f, -0.0355f, -0.7530f, -0.8071f, 0.0000f, 0.5904f, 0.2140f }, // L_Middle1
            { -0.1705f, 0.0440f, 0.9844f, 6.6994f, 0.0075f, 0.9990f, -0.0434f, -0.7908f, -0.9853f, 0.0000f, -0.1706f, -0.9593f }, // L_Middle2
            { -0.4941f, 0.0440f, 0.8683f, 6.4921f, 0.0218f, 0.9990f, -0.0383f, -0.7816f, -0.8691f, 0.0000f, -0.4946f, -2.1575f }, // L_Middle3
            { 0.3988f, 0.0054f, 0.9170f, 5.8530f, -0.0021f, 1.0000f, -0.0049f, 0.4150f, -0.9170f, 0.0000f, 0.3988f, 0.2560f }, // L_Ring1
            { -0.2692f, 0.0054f, 0.9631f, 6.4994f, 0.0014f, 1.0000f, -0.0052f, 0.4115f, -0.9631f, 0.0000f, -0.2693f, -1.2304f }, // L_Ring2
            { -0.5975f, 0.0054f, 0.8018f, 6.1655f, 0.0032f, 1.0000f, -0.0043f, 0.4133f, -0.8018f, 0.0000f, -0.5975f, -2.4246f }, // L_Ring3
            { 0.3840f, -0.0136f, 0.9232f, 5.9300f, 0.0052f, 0.9999f, 0.0126f, 1.4600f, -0.9233f, 0.0000f, 0.3841f, 0.0000f }, // L_Pinky1
            { -0.4885f, -0.0136f, 0.8724f, 6.5163f, -0.0067f, 0.9999f, 0.0119f, 1.4680f, -0.8725f, 0.0000f, -0.4886f, -1.4094f }, // L_Pinky2
            { -0.8681f, -0.0136f, 0.4963f, 5.9927f, -0.0118f, 0.9999f, 0.0068f, 1.4609f, -0.4963f, 0.0000f, -0.8681f, -2.3444f }, // L_Pinky3
          } },
        // side: back of the hand 10 deg from up toward the right.
        { "glock slide", "side", 0.f, "Bone01",
          { -0.1363f, -0.1557f, 0.9783f, 6.5743f, 0.9906f, -0.0259f, 0.1339f, -1.5698f, 0.0045f, 0.9874f, 0.1578f, -1.9743f },
          {
            { 0.7598f, 0.6306f, 0.1581f, 1.7720f, -0.6143f, 0.7761f, -0.1429f, -1.1680f, -0.2129f, 0.0114f, 0.9770f, -1.1980f }, // L_Thumb1
            { 0.7556f, 0.6356f, 0.1581f, 3.9528f, -0.6195f, 0.7720f, -0.1429f, -2.9314f, -0.2129f, 0.0100f, 0.9770f, -1.8090f }, // L_Thumb2
            { 0.7476f, 0.6450f, 0.1581f, 5.1270f, -0.6290f, 0.7642f, -0.1429f, -3.8940f, -0.2130f, 0.0074f, 0.9770f, -2.1398f }, // L_Thumb3
            { 0.9059f, -0.0687f, 0.4179f, 5.8350f, 0.0624f, 0.9976f, 0.0288f, -1.9450f, -0.4189f, 0.0000f, 0.9080f, 0.1940f }, // L_Index1
            { 0.3963f, -0.0687f, 0.9155f, 7.3908f, 0.0273f, 0.9976f, 0.0630f, -1.8379f, -0.9177f, 0.0000f, 0.3972f, -0.5255f }, // L_Index2
            { -0.0228f, -0.0687f, 0.9974f, 7.8455f, -0.0016f, 0.9976f, 0.0687f, -1.8066f, -0.9997f, 0.0000f, -0.0229f, -1.5785f }, // L_Index3
            { 0.9554f, 0.0625f, 0.2885f, 5.8420f, -0.0598f, 0.9980f, -0.0181f, -0.7530f, -0.2891f, 0.0000f, 0.9573f, 0.2140f }, // L_Middle1
            { 0.4368f, 0.0625f, 0.8974f, 7.2308f, -0.0273f, 0.9980f, -0.0562f, -0.8399f, -0.8991f, 0.0000f, 0.4376f, -0.2062f }, // L_Middle2
            { 0.1810f, 0.0625f, 0.9815f, 7.7620f, -0.0113f, 0.9980f, -0.0614f, -0.8732f, -0.9834f, 0.0000f, 0.1813f, -1.2996f }, // L_Middle3
            { 0.8665f, 0.0376f, 0.4978f, 5.8530f, -0.0326f, 0.9993f, -0.0187f, 0.4150f, -0.4981f, 0.0000f, 0.8671f, 0.2560f }, // L_Ring1
            { 0.3704f, 0.0376f, 0.9281f, 7.2575f, -0.0139f, 0.9993f, -0.0349f, 0.3621f, -0.9288f, 0.0000f, 0.3707f, -0.5513f }, // L_Ring2
            { -0.0144f, 0.0376f, 0.9992f, 7.7168f, 0.0005f, 0.9993f, -0.0376f, 0.3449f, -0.9999f, 0.0000f, -0.0144f, -1.7030f }, // L_Ring3
            { 0.9142f, -0.0157f, 0.4050f, 5.9300f, 0.0143f, 0.9999f, 0.0063f, 1.4600f, -0.4050f, 0.0000f, 0.9143f, 0.0000f }, // L_Pinky1
            { 0.1605f, -0.0157f, 0.9869f, 7.3255f, 0.0025f, 0.9999f, 0.0155f, 1.4819f, -0.9870f, 0.0000f, 0.1605f, -0.6183f }, // L_Pinky2
            { -0.4215f, -0.0157f, 0.9067f, 7.4975f, -0.0066f, 0.9999f, 0.0142f, 1.4846f, -0.9068f, 0.0000f, -0.4215f, -1.6760f }, // L_Pinky3
          } },
        // top: back of the hand 55 deg from up toward the right.
        { "glock slide", "top", 0.f, "Bone01",
          { -0.0656f, -0.7804f, 0.6218f, 7.7487f, 0.9977f, -0.0429f, 0.0515f, -1.5572f, -0.0135f, 0.6238f, 0.7814f, -0.4297f },
          {
            { 0.9569f, 0.2867f, -0.0458f, 1.7720f, -0.2903f, 0.9483f, -0.1285f, -1.1680f, 0.0064f, 0.1362f, 0.9906f, -1.1980f }, // L_Thumb1
            { 0.9538f, 0.2970f, -0.0458f, 4.5186f, -0.3004f, 0.9452f, -0.1285f, -2.0011f, 0.0050f, 0.1363f, 0.9906f, -1.1795f }, // L_Thumb2
            { 0.9465f, 0.3194f, -0.0458f, 6.0007f, -0.3227f, 0.9378f, -0.1285f, -2.4680f, 0.0018f, 0.1364f, 0.9906f, -1.1717f }, // L_Thumb3
            { 0.8301f, -0.0382f, -0.5563f, 5.8350f, 0.0317f, 0.9993f, -0.0212f, -1.9450f, 0.5567f, 0.0000f, 0.8307f, 0.1940f }, // L_Index1
            { 0.9403f, -0.0382f, 0.3381f, 7.2607f, 0.0359f, 0.9993f, 0.0129f, -1.8906f, -0.3383f, 0.0000f, 0.9410f, 1.1500f }, // L_Index2
            { 0.6496f, -0.0382f, 0.7593f, 8.3397f, 0.0248f, 0.9993f, 0.0290f, -1.8494f, -0.7599f, 0.0000f, 0.6501f, 0.7618f }, // L_Index3
            { 0.7174f, -0.0874f, -0.6912f, 5.8420f, 0.0629f, 0.9962f, -0.0606f, -0.7530f, 0.6938f, 0.0000f, 0.7201f, 0.2140f }, // L_Middle1
            { 0.9776f, -0.0874f, 0.1917f, 6.8848f, 0.0857f, 0.9962f, 0.0168f, -0.6616f, -0.1924f, 0.0000f, 0.9813f, 1.2226f }, // L_Middle2
            { 0.7922f, -0.0874f, 0.6040f, 8.0736f, 0.0695f, 0.9962f, 0.0530f, -0.5573f, -0.6063f, 0.0000f, 0.7952f, 0.9886f }, // L_Middle3
            { 0.8038f, -0.0306f, -0.5940f, 5.8530f, 0.0246f, 0.9995f, -0.0182f, 0.4150f, 0.5943f, 0.0000f, 0.8042f, 0.2560f }, // L_Ring1
            { 0.9408f, -0.0306f, 0.3377f, 7.1559f, 0.0288f, 0.9995f, 0.0103f, 0.4548f, -0.3378f, 0.0000f, 0.9412f, 1.2193f }, // L_Ring2
            { 0.6691f, -0.0306f, 0.7426f, 8.3224f, 0.0205f, 0.9995f, 0.0227f, 0.4905f, -0.7429f, 0.0000f, 0.6694f, 0.8004f }, // L_Ring3
            { 0.5683f, -0.0034f, -0.8228f, 5.9300f, 0.0019f, 1.0000f, -0.0028f, 1.4600f, 0.8228f, 0.0000f, 0.5683f, 0.0000f }, // L_Pinky1
            { 0.9515f, -0.0034f, 0.3078f, 6.7975f, 0.0033f, 1.0000f, 0.0011f, 1.4630f, -0.3078f, 0.0000f, 0.9515f, 1.2561f }, // L_Pinky2
            { 0.4560f, -0.0034f, 0.8900f, 7.8170f, 0.0016f, 1.0000f, 0.0031f, 1.4665f, -0.8900f, 0.0000f, 0.4560f, 0.9263f }, // L_Pinky3
          } },
    };
    // The knuckles' middle along the slide at shift 0, and how far the hand may sit forward of that (model units): the thumb
    // still on the slide's rear, the little finger behind the front sight.
    inline constexpr float kCentre = 1.46f;
    inline constexpr float kShiftMin = 2.0f, kShiftMax = 5.2f;
    // Middle knuckle in L_Wrist: what the wrist turns about between the fitted grips.
    inline constexpr float kKnuckle[3] = { 5.84f, -0.75f, 0.21f };

    // From behind: the wrist toward the player, the slide pinched between thumb (right side) and index finger (left side), the
    // other fingers folded (user 2026-12-25: a hand that points along the gun was turned across it, its wrist to the left;
    // the whole hand laid over it from behind did not look like holding it). Fitted 2026-12-25 like the others.
    inline constexpr ClipHandPose::Pose kBehind =
        { "glock slide", "behind", 0.f, "Bone01",
          { 0.9951f, -0.0157f, -0.0973f, 5.7115f, -0.0946f, 0.1268f, -0.9874f, -3.0291f, 0.0278f, 0.9918f, 0.1247f, -2.8589f },
          {
            { 0.4952f, 0.6533f, 0.5726f, 1.7720f, -0.8642f, 0.4378f, 0.2480f, -1.1680f, -0.0887f, -0.6177f, 0.7814f, -1.1980f }, // L_Thumb1
            { 0.8013f, 0.1732f, 0.5726f, 3.1935f, -0.3707f, 0.8951f, 0.2480f, -3.6486f, -0.4696f, -0.4110f, 0.7814f, -1.4525f }, // L_Thumb2
            { 0.8094f, -0.1304f, 0.5726f, 4.4387f, -0.0194f, 0.9686f, 0.2480f, -4.2247f, -0.5870f, -0.2118f, 0.7814f, -2.1822f }, // L_Thumb3
            { 0.1673f, -0.3045f, 0.9377f, 5.8350f, 0.0535f, 0.9525f, 0.2998f, -1.9450f, -0.9844f, 0.0000f, 0.1757f, 0.1940f }, // L_Index1
            { -0.2909f, -0.3045f, 0.9070f, 6.1224f, -0.0930f, 0.9525f, 0.2899f, -1.8531f, -0.9522f, 0.0000f, -0.3054f, -1.4967f }, // L_Index2
            { -0.4530f, -0.3045f, 0.8379f, 5.7885f, -0.1448f, 0.9525f, 0.2679f, -1.9599f, -0.8796f, 0.0000f, -0.4756f, -2.5894f }, // L_Index3
            { 0.5403f, 0.0000f, 0.8415f, 5.8420f, -0.0000f, 1.0000f, -0.0000f, -0.7530f, -0.8415f, 0.0000f, 0.5403f, 0.2140f }, // L_Middle1
            { -0.6204f, 0.0000f, 0.7843f, 6.6274f, 0.0000f, 1.0000f, -0.0000f, -0.7530f, -0.7843f, 0.0000f, -0.6204f, -1.0092f }, // L_Middle2
            { -0.9829f, 0.0000f, 0.1839f, 5.8730f, 0.0000f, 1.0000f, -0.0000f, -0.7530f, -0.1839f, 0.0000f, -0.9829f, -1.9629f }, // L_Middle3
            { 0.4536f, 0.0000f, 0.8912f, 5.8530f, 0.0000f, 1.0000f, 0.0000f, 0.4150f, -0.8912f, 0.0000f, 0.4536f, 0.2560f }, // L_Ring1
            { -0.7626f, 0.0000f, 0.6469f, 6.5882f, 0.0000f, 1.0000f, 0.0000f, 0.4150f, -0.6469f, 0.0000f, -0.7626f, -1.1885f }, // L_Ring2
            { -0.9978f, 0.0000f, -0.0663f, 5.6427f, 0.0000f, 1.0000f, 0.0000f, 0.4150f, 0.0663f, 0.0000f, -0.9978f, -1.9907f }, // L_Ring3
            { 0.4085f, 0.0000f, 0.9128f, 5.9300f, 0.0000f, 1.0000f, 0.0000f, 1.4600f, -0.9128f, 0.0000f, 0.4085f, 0.0000f }, // L_Pinky1
            { -0.8256f, 0.0000f, 0.5643f, 6.5536f, 0.0000f, 1.0000f, 0.0000f, 1.4600f, -0.5643f, 0.0000f, -0.8256f, -1.3934f }, // L_Pinky2
            { -0.9772f, 0.0000f, -0.2121f, 5.6689f, 0.0000f, 1.0000f, 0.0000f, 1.4600f, 0.2121f, 0.0000f, -0.9772f, -1.9980f }, // L_Pinky3
          } };
    // As kCentre, kShiftMin and kShiftMax: the fist's middle; from the finger pads on the slide's rear serrations to behind the front sight.
    inline constexpr float kBehindCentre = 0.67f;
    inline constexpr float kBehindMin = 1.57f, kBehindMax = 8.62f;
    // From behind at the slide's rear: the index finger flat along its top, the thumb on its right side, the other fingers
    // folded (user 2026-12-25, picked from pictures over the pinch). Fitted 2026-12-25 to the slide's real rear end: the palm
    // is behind it, so further forward it would go into the gun and the pinch (kBehind) stays.
    inline constexpr ClipHandPose::Pose kOnTop =
        { "glock slide", "on top", 0.f, "Bone01",
          { 0.9999f, -0.0130f, 0.0063f, 5.8718f, 0.0056f, -0.0527f, -0.9986f, -1.8959f, 0.0133f, 0.9985f, -0.0526f, -1.5426f },
          {
            { 0.8005f, 0.5992f, 0.0045f, 1.7720f, -0.5800f, 0.7769f, -0.2452f, -1.1680f, -0.1506f, 0.1937f, 0.9694f, -1.1980f }, // L_Thumb1
            { 0.9609f, 0.2767f, 0.0045f, 4.0698f, -0.2672f, 0.9320f, -0.2452f, -2.8329f, -0.0722f, 0.2344f, 0.9694f, -1.6302f }, // L_Thumb2
            { 0.9897f, -0.1427f, 0.0045f, 5.5630f, 0.1395f, 0.9594f, -0.2452f, -3.2481f, 0.0306f, 0.2434f, 0.9694f, -1.7423f }, // L_Thumb3
            { 0.9879f, -0.0019f, 0.1548f, 5.8350f, 0.0019f, 1.0000f, 0.0003f, -1.9450f, -0.1548f, 0.0000f, 0.9879f, 0.1940f }, // L_Index1
            { 0.9884f, -0.0019f, 0.1521f, 7.5317f, 0.0019f, 1.0000f, 0.0003f, -1.9418f, -0.1521f, 0.0000f, 0.9884f, -0.0719f }, // L_Index2
            { 0.9879f, -0.0019f, 0.1549f, 8.6658f, 0.0019f, 1.0000f, 0.0003f, -1.9396f, -0.1549f, 0.0000f, 0.9879f, -0.2464f }, // L_Index3
            { 0.1472f, 0.1983f, 0.9690f, 5.8420f, -0.0298f, 0.9801f, -0.1961f, -0.7530f, -0.9887f, 0.0000f, 0.1502f, 0.2140f }, // L_Middle1
            { -0.7358f, 0.1983f, 0.6475f, 6.0560f, 0.1489f, 0.9801f, -0.1310f, -0.7963f, -0.6606f, 0.0000f, -0.7508f, -1.2231f }, // L_Middle2
            { -0.9729f, 0.1983f, 0.1189f, 5.1612f, 0.1969f, 0.9801f, -0.0241f, -0.6152f, -0.1213f, 0.0000f, -0.9926f, -2.0264f }, // L_Middle3
            { 0.1502f, 0.0130f, 0.9886f, 5.8530f, -0.0020f, 0.9999f, -0.0129f, 0.4150f, -0.9887f, 0.0000f, 0.1502f, 0.2560f }, // L_Ring1
            { -0.7828f, 0.0130f, 0.6222f, 6.0965f, 0.0102f, 0.9999f, -0.0081f, 0.4118f, -0.6222f, 0.0000f, -0.7828f, -1.3464f }, // L_Ring2
            { -0.9986f, 0.0130f, 0.0516f, 5.1259f, 0.0130f, 0.9999f, -0.0007f, 0.4245f, -0.0516f, 0.0000f, -0.9987f, -2.1180f }, // L_Ring3
            { 0.2482f, 0.0000f, 0.9687f, 5.9300f, 0.0000f, 1.0000f, 0.0000f, 1.4600f, -0.9687f, 0.0000f, 0.2482f, 0.0000f }, // L_Pinky1
            { -0.7508f, 0.0000f, 0.6606f, 6.3088f, 0.0000f, 1.0000f, 0.0000f, 1.4600f, -0.6606f, 0.0000f, -0.7508f, -1.4788f }, // L_Pinky2
            { -0.9974f, 0.0000f, 0.0715f, 5.5044f, 0.0000f, 1.0000f, 0.0000f, 1.4600f, -0.0715f, 0.0000f, -0.9974f, -2.1866f }, // L_Pinky3
          } };
    // Where along the slide it sits (model units), and how far forward (Bone01 x) a hand that took the slide still gets it.
    inline constexpr float kOnTopShift = 0.35f;
    inline constexpr float kOnTopReach = 3.2f;
    // How far the fingers point along the gun (cosine) for either: within 63 degrees (hands from behind came in at 0.52 to 0.95, across the gun at about 0).
    inline constexpr float kBehindAlong = 0.45f;

    // The grip for a hand whose back points angleDeg from up toward the right.
    inline bool At(float angleDeg, ClipHandPose::Pose& out)
    {
        const float a = (std::clamp)(angleDeg, kAngle[0], kAngle[2]);
        const int i = a < kAngle[1] ? 0 : 1;
        const float k = (a - kAngle[i]) / (kAngle[i + 1] - kAngle[i]);
        MagPalm::Xf p, q;
        if (!MagPalm::FromRows(kKeys[i].object, p) || !MagPalm::FromRows(kKeys[i + 1].object, q))
            return false;
        out = kKeys[i];
        MagPalm::ToRows(MagPalm::Inverse(MagPalm::Mix(MagPalm::Inverse(p), MagPalm::Inverse(q), k, kKnuckle)), out.object);
        MagPalm::OpenFingers(out.fingers, kKeys[i + 1].fingers, k);
        return true;
    }
}
