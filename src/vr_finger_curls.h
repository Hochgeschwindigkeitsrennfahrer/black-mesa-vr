// How far each finger is closed: from the hand joints a headset runtime reports for the controllers (helper), and that put
// together with the trigger and grip (game). Pure maths, shared by the helper and the DLL.
#pragma once
#include <algorithm>
#include <cmath>

namespace finger_curls
{
    constexpr int kJoints = 26;   // XR_HAND_JOINT_COUNT_EXT: palm, wrist, thumb 4, four fingers 5 each (knuckle side first)

    // The bends along a finger added up, radians. Thumb: two joints, fingers: three.
    inline float Bend(const float (*p)[3], int finger)
    {
        const int first = finger == 0 ? 2 : 6 + (finger - 1) * 5, count = finger == 0 ? 4 : 5;
        float sum = 0.f, last[3] = {}, lastLen = 0.f;
        for (int i = first + 1; i < first + count; ++i)
        {
            const float d[3] = { p[i][0] - p[i - 1][0], p[i][1] - p[i - 1][1], p[i][2] - p[i - 1][2] };
            const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (len * lastLen > 1e-9f)
                sum += std::acos(std::clamp((d[0] * last[0] + d[1] * last[1] + d[2] * last[2]) / (len * lastLen), -1.f, 1.f));
            for (int k = 0; k < 3; ++k)
                last[k] = d[k];
            lastLen = len;
        }
        return sum;
    }

    // 0 = the relaxed straight finger, 1 = in a fist. Measured on Steam Frame controllers in SteamVR (2027-01-01): open
    // 0.35..0.45 (thumb 0.57), a full fist 4.4..5.0 (thumb 2.07).
    inline float FromBend(float bend, int finger)
    {
        const float open = finger == 0 ? 0.57f : 0.45f, fist = finger == 0 ? 2.00f : 4.40f;
        return std::clamp((bend - open) / (fist - open), 0.f, 1.f);
    }

    // Tracked fingers with what the buttons know. A pulled trigger has the index finger on it. A squeeze closes middle, ring
    // and little finger together, unless they are held apart (pointing with two, a raised little finger): then each goes its own way.
    inline void WithButtons(float curl[5], float trigger, float grip)
    {
        curl[1] = std::max(curl[1], std::clamp(trigger, 0.f, 1.f));
        const float lo = std::min({ curl[2], curl[3], curl[4] }), hi = std::max({ curl[2], curl[3], curl[4] });
        const float together = 1.f - std::clamp((hi - lo - 0.20f) / 0.30f, 0.f, 1.f);
        for (int f = 2; f < 5; ++f)
            curl[f] = std::max(curl[f], std::clamp(grip, 0.f, 1.f) * together);
    }
}
