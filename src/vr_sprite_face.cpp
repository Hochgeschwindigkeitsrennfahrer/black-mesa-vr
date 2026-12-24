#include "vr_sprite_face.h"

#include "bmvr_flags.h"

#include <mutex>

namespace bmvr
{
    namespace
    {
        constexpr int kPairs = 6;
        struct Pair
        {
            float eye[2][3];
            float mid[3];
        };
        std::mutex g_Lock;
        Pair g_Pairs[kPairs];
        int g_Count = 0, g_Next = 0;
    }

    void NoteEyePair(const float left[3], const float right[3])
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        Pair& p = g_Pairs[g_Next];
        for (int k = 0; k < 3; ++k)
        {
            p.eye[0][k] = left[k];
            p.eye[1][k] = right[k];
            p.mid[k] = (left[k] + right[k]) * 0.5f;
        }
        g_Next = (g_Next + 1) % kPairs;
        if (g_Count < kPairs)
            ++g_Count;
    }

    bool NewestEyePairMid(float out[3])
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        if (g_Count == 0)
            return false;
        const Pair& p = g_Pairs[(g_Next + kPairs - 1) % kPairs];
        for (int k = 0; k < 3; ++k)
            out[k] = p.mid[k];
        return true;
    }

    bool PlayerPointForEye(const float eye[3], float out[3])
    {
        // The matrix -> eye position round trip loses about 0.01 units far
        // from the map origin; the eyes are 2.5 units apart.
        float best = 0.25f * 0.25f;
        bool found = false;
        for (int k = 0; k < 3; ++k)
            out[k] = eye[k];
        std::lock_guard<std::mutex> lock(g_Lock);
        for (int n = 1; n <= g_Count; ++n)   // newest first
        {
            const Pair& p = g_Pairs[(g_Next - n + kPairs) % kPairs];
            for (const auto& e : p.eye)
            {
                const float dx = e[0] - eye[0], dy = e[1] - eye[1], dz = e[2] - eye[2];
                const float d = dx * dx + dy * dy + dz * dz;
                if (d < best)
                {
                    best = d;
                    found = true;
                    for (int k = 0; k < 3; ++k)
                        out[k] = p.mid[k];
                }
            }
        }
        return found;
    }

    SpriteFaceView SpriteFaceViewFor(const float* view, bool* eyeFound)
    {
        float eye[3], player[3];
        ViewEyeOrigin(view, eye);
        const bool found = PlayerPointForEye(eye, player);
        if (eyeFound)
            *eyeFound = found;
        return MakeSpriteFaceView(view, player, g_SpriteFaceFrom < 1.f ? 1.f : g_SpriteFaceFrom);
    }
}
