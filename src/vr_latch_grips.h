#pragma once
// The hand on a locker's latch or a fridge's bar, for every way the arm can come from: as the door opens, the grip
// turns about the handle and the wrist stays where the player is. Each row is one hold, found offline with the left
// glove's mesh against the handle's outline (vr_finger_fit.h): thumb one side, fingers the other (with the arm from
// the back of the hand's side: the fingers along the latch), at most 6 mm into it, also on the way from one row to
// the next. The palm stays sideways, thumb up, all the way: beyond the first and the last row the wrist lags rather
// than turn the hand over. The right hand is the mirror image. Included by vr_finger_fit.h.
namespace FingerFit
{
    struct TurnGrip
    {
        float wrist;        // where the wrist is, degrees round the handle from straight out of the door, + = the palm's side
        float down, roll;   // the wrist lower than the knuckles; the hand turned over from thumb up (about 0) (radians)
        float x, y, z;      // middle of the knuckles in the handle's axes, units
        float curl[5][3];   // as Joints, thumb first
        float swing;
    };
    constexpr TurnGrip kFridgeGrips[] = {
        { -80.f, 0.256f, 0.001f, -1.315f, -1.440f, 1.010f, { { 0.603f, 0.075f, 0.158f }, { -0.151f, -0.023f, -0.095f }, { -0.193f, -0.064f, -0.090f }, { -0.163f, -0.134f, -0.092f }, { -0.186f, -0.157f, -0.122f } }, -8.5f },
        { -60.f, 0.189f, 0.038f, -1.120f, -2.159f, 1.516f, { { 0.638f, 0.045f, 0.179f }, { -0.002f, 0.070f, -0.033f }, { -0.096f, -0.001f, -0.030f }, { -0.147f, 0.075f, -0.004f }, { -0.121f, 0.051f, -0.004f } }, -2.3f },
        { -40.f, 0.135f, 0.032f, -0.071f, -2.429f, 1.311f, { { 0.787f, -0.126f, 0.117f }, { -0.094f, 0.066f, 0.044f }, { -0.200f, 0.033f, 0.005f }, { -0.128f, -0.051f, -0.013f }, { -0.153f, -0.116f, -0.059f } }, -10.6f },
        { -20.f, 0.012f, -0.019f, 0.543f, -2.596f, 1.330f, { { 0.817f, -0.002f, 0.140f }, { 0.075f, 0.024f, -0.021f }, { -0.065f, -0.016f, -0.035f }, { -0.094f, -0.018f, -0.047f }, { -0.137f, -0.121f, -0.085f } }, -5.2f },
        { 5.f, 0.080f, 0.015f, 1.296f, -2.146f, 0.847f, { { 0.682f, 0.121f, 0.163f }, { 0.053f, 0.089f, -0.025f }, { 0.019f, -0.011f, -0.088f }, { 0.009f, -0.067f, -0.102f }, { -0.104f, -0.056f, -0.086f } }, -6.4f },
        { 30.f, 0.199f, 0.004f, 1.801f, -1.815f, 1.128f, { { 0.582f, 0.369f, 0.159f }, { -0.032f, 0.514f, 0.192f }, { -0.123f, 0.284f, 0.253f }, { -0.062f, 0.227f, 0.235f }, { 0.171f, -0.093f, 0.100f } }, 1.1f },
        { 55.f, 0.017f, -0.057f, 1.865f, -1.275f, 1.365f, { { 0.892f, 0.411f, 0.663f }, { 0.117f, 0.561f, 0.446f }, { 0.012f, 0.373f, 0.318f }, { -0.037f, 0.382f, 0.332f }, { 0.210f, -0.017f, 0.015f } }, -1.0f },
        { 80.f, -0.008f, -0.054f, 1.853f, -0.919f, 0.613f, { { 0.786f, 0.303f, -0.151f }, { 0.329f, 0.548f, 0.581f }, { 0.165f, 0.441f, 0.393f }, { 0.229f, 0.319f, 0.216f }, { 0.387f, 0.103f, 0.057f } }, -5.6f },
        { 102.f, -0.045f, -0.071f, 1.838f, -0.697f, 1.071f, { { 0.855f, 0.624f, 0.238f }, { 0.647f, 0.462f, 0.263f }, { 0.293f, 0.580f, 0.304f }, { 0.452f, 0.380f, 0.199f }, { 0.597f, 0.160f, 0.083f } }, -5.4f },
    };
    constexpr TurnGrip kLatchGrips[] = {
        { -55.f, -0.164f, -0.015f, 0.359f, -1.174f, 2.329f, { { 0.721f, -0.147f, -0.137f }, { 0.167f, -0.034f, -0.030f }, { 0.174f, -0.102f, -0.039f }, { 0.038f, -0.037f, -0.029f }, { -0.165f, -0.023f, -0.022f } }, -31.0f },
        { -38.f, -0.104f, 0.015f, 0.439f, -1.306f, 2.330f, { { 0.879f, -0.131f, -0.154f }, { 0.391f, 0.036f, 0.017f }, { 0.364f, -0.059f, 0.015f }, { 0.206f, 0.120f, 0.054f }, { -0.059f, 0.126f, 0.064f } }, -27.4f },
        { -20.f, -0.280f, 0.012f, 0.617f, -1.566f, 2.873f, { { 0.977f, -0.107f, -0.076f }, { 0.345f, 0.122f, 0.087f }, { 0.371f, 0.282f, 0.085f }, { 0.143f, 0.088f, 0.028f }, { -0.119f, 0.018f, 0.018f } }, -17.1f },
        { -5.f, -0.268f, 0.064f, 0.802f, -2.087f, 3.071f, { { 1.019f, -0.174f, -0.172f }, { 0.250f, 0.443f, 0.132f }, { 0.091f, 0.382f, 0.064f }, { 0.233f, 0.059f, 0.006f }, { 0.002f, -0.014f, -0.031f } }, 1.1f },
        { 10.f, -0.085f, 0.039f, 1.349f, -1.896f, 2.557f, { { 0.869f, -0.106f, -0.127f }, { 0.336f, 0.355f, 0.314f }, { 0.103f, 0.283f, 0.399f }, { 0.062f, 0.255f, 0.222f }, { -0.053f, 0.145f, 0.122f } }, 1.7f },
        { 30.f, 0.115f, 0.021f, 1.730f, -1.442f, 2.644f, { { 0.856f, -0.013f, -0.024f }, { 0.405f, 0.405f, 0.353f }, { -0.075f, 0.590f, 0.414f }, { -0.063f, 0.532f, 0.369f }, { -0.107f, 0.377f, 0.272f } }, 9.4f },
        { 55.f, 0.253f, 0.006f, 1.798f, -0.911f, 2.522f, { { 0.670f, 0.205f, 0.156f }, { 0.236f, 0.549f, 0.376f }, { 0.123f, 0.477f, 0.304f }, { -0.113f, 0.441f, 0.266f }, { 0.044f, 0.446f, 0.271f } }, 8.0f },
        { 80.f, 0.256f, 0.002f, 2.019f, -0.371f, 2.485f, { { 0.840f, 0.372f, -0.144f }, { 0.199f, 0.603f, 0.340f }, { 0.252f, 0.531f, 0.299f }, { 0.124f, 0.340f, 0.241f }, { 0.251f, 0.361f, 0.231f } }, 5.0f },
    };
    constexpr TurnGrip kPlateGrips[] = {
        { -55.f, -0.004f, -0.047f, 0.171f, -1.970f, 2.099f, { { 0.850f, -0.162f, -0.151f }, { 0.320f, -0.106f, -0.027f }, { 0.215f, 0.020f, 0.008f }, { 0.116f, 0.076f, 0.034f }, { -0.053f, 0.120f, 0.052f } }, -32.2f },
        { -38.f, 0.007f, -0.034f, 0.177f, -1.974f, 2.168f, { { 0.848f, -0.022f, 0.148f }, { 0.529f, 0.043f, 0.049f }, { 0.416f, 0.118f, 0.059f }, { 0.341f, 0.155f, 0.089f }, { 0.218f, 0.217f, 0.110f } }, -25.3f },
        { -20.f, 0.208f, 0.017f, 0.312f, -2.085f, 2.057f, { { 1.023f, -0.074f, -0.111f }, { 0.539f, 0.373f, 0.215f }, { 0.475f, 0.380f, 0.267f }, { 0.543f, 0.264f, 0.179f }, { 0.437f, 0.192f, 0.140f } }, -11.2f },
        { -5.f, 0.551f, 0.059f, 0.706f, -2.054f, 2.082f, { { 1.129f, -0.020f, -0.156f }, { 0.259f, 0.473f, 0.291f }, { 0.400f, 0.334f, 0.339f }, { 0.436f, 0.171f, 0.076f }, { 0.676f, -0.019f, 0.018f } }, 6.7f },
        { 10.f, 0.616f, 0.036f, 1.153f, -2.172f, 2.087f, { { 1.056f, -0.061f, -0.125f }, { 0.254f, 0.425f, 0.131f }, { 0.044f, 0.575f, 0.057f }, { 0.285f, 0.454f, 0.150f }, { 0.248f, 0.401f, 0.174f } }, 15.1f },
        { 30.f, 0.487f, -0.017f, 1.543f, -1.900f, 1.703f, { { 0.705f, -0.037f, 0.361f }, { 0.273f, 0.508f, 0.332f }, { 0.219f, 0.439f, 0.311f }, { 0.305f, 0.409f, 0.273f }, { 0.241f, 0.373f, 0.249f } }, 11.7f },
        { 55.f, 0.460f, -0.010f, 2.062f, -1.048f, 2.050f, { { 0.448f, 0.333f, 0.503f }, { 0.268f, 0.574f, 0.334f }, { 0.239f, 0.453f, 0.270f }, { 0.256f, 0.389f, 0.229f }, { 0.202f, 0.313f, 0.201f } }, 13.2f },
        { 80.f, 0.254f, -0.015f, 2.152f, -0.385f, 2.873f, { { 0.595f, 0.656f, 0.643f }, { 0.386f, 0.638f, 0.406f }, { 0.342f, 0.494f, 0.328f }, { 0.370f, 0.394f, 0.284f }, { 0.287f, 0.256f, 0.189f } }, 14.8f },
    };
    // Gordon's locker: one hold, fixed on the door, whichever way the hand comes (user 2026-12-25: turning about the knob it
    // twisted oddly and pinched its face). Thumb and fingers go round the knob, behind its face, in the recess. Fitted
    // against the knob as it is, round and wider toward the door (locker_door.mdl), at most 2 mm into it.
    constexpr TurnGrip kDialGrips[] = {
        { 13.08f, 0.477f, 0.773f, 1.030f, -1.678f, 1.774f, { { 0.515f, -0.060f, -0.138f }, { 0.250f, 0.341f, 0.239f }, { -0.105f, 0.406f, 0.284f }, { 0.056f, 0.279f, 0.195f }, { 0.244f, 0.203f, 0.142f } }, 44.7f },
    };
    // door_locked_01's flat knob: held like a jar's lid, the palm over its face, the fingertips on its rim and the thumb
    // on the rim opposite. Found the same way against the round knob itself (r 2.17 at its face, 2.68 at the door 1.22
    // behind it): the tips within 0.02 u of the rim, nothing more than 3 mm in it. One row: the hand stays as it is on
    // the knob, whichever way the door swings.
    constexpr TurnGrip kFlatKnobGrips[] = {
        { -51.65f, 1.068f, 2.629f, 1.546f, 0.666f, 1.989f, { { -0.163f, -0.099f, 0.735f }, { 0.131f, 0.229f, 0.149f }, { -0.003f, 0.152f, 0.125f }, { 0.020f, 0.180f, 0.117f }, { 0.083f, 0.202f, 0.129f } }, -2.3f },
    };
    // Calhoun's locker (insecurity_lockers_001_door): its small round dial, r 0.62, 0.63 out of its plate, between thumb
    // (below), index and middle fingertip. Found the same way, the locker's handle beside it on either side (both hands):
    // the tips within 0.01 u of the dial, nothing more than 1 mm in it.
    constexpr TurnGrip kLockerKnobGrips[] = {
        { -11.26f, 0.589f, 1.570f, 1.586f, -1.133f, 1.901f, { { 0.525f, -0.055f, -0.054f }, { 0.147f, 0.330f, 0.216f }, { 0.172f, 0.311f, 0.206f }, { 0.202f, 0.315f, 0.206f }, { 0.227f, 0.321f, 0.208f } }, 30.1f },
    };
}
