#pragma once
#include "vr.h"

// HandShapeFromJoints: six boxes of the palm, then four per finger. One box around each of those groups, over the
// whole move, decides which parts are worth their own traces. before: where the parts were (null: as now).
template <class Touches>
unsigned VR::HandPartsNear(const HandShape& hand, const Vector* before, const Vector& from, const Vector& to, float margin,
    Touches&& touches)
{
    static_assert(HandShape::kMax <= 32);
    constexpr int kPalm = 6, kFinger = 4;
    if (hand.n <= kPalm)
        return ~0u;
    unsigned mask = 0;
    for (int first = 0; first < hand.n;)
    {
        const int end = std::min(hand.n, first + (first == 0 ? kPalm : kFinger));
        Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
        unsigned bits = 0;
        for (int i = first; i < end; ++i)
        {
            bits |= 1u << i;
            const Vector was = from + (before ? before[i] : hand.at[i]);
            const Vector pts[3] = { was, from + hand.at[i], to + hand.at[i] };
            for (const Vector& p : pts)
                for (int k = 0; k < 3; ++k)
                {
                    lo[k] = std::min(lo[k], p[k] - hand.half[i] - margin);
                    hi[k] = std::max(hi[k], p[k] + hand.half[i] + margin);
                }
        }
        if (touches(lo, hi))
            mask |= bits;
        first = end;
    }
    return mask;
}
