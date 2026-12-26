#pragma once
#include "vr_mag_palm.h"

// The right hand on the tripmine: v_tripmine's own idle hold (palm on the mine's end, fingers on its back, thumb on its front
// edge), eased out of the mine: against the mine that is drawn (w_tripmine, WholeItem in hooks.cpp) palm and thumb were 0.5
// units in it (user 2026-12-26: glitched into the model). The mine goes 0.64 units off the palm; the thumb is lifted at its
// base and its tip bent back onto the edge. Now the palm and fingers are at most 0.15 in it, only the ball of the HEV
// glove's thumb is 0.35 in it, under the edge. Right for both games' hands. Maths only (no game types).
namespace TripmineHold
{
    // The clip's hold the numbers are for: the mine's bone (world.spawn) in R_Wrist, model units.
    inline constexpr float kClip[12] = { 0.4021f, 0.1780f, 0.8981f, 5.9510f, 0.1680f, 0.9499f, -0.2635f, 2.5105f, -0.9001f, 0.2568f, 0.3521f, -4.3634f };
    inline constexpr float kMine[3] = { 0.20f, 0.10f, -0.60f };        // moved so much, R_Wrist's axes
    inline constexpr float kThumb[3] = { 0.25f, -0.45f, -0.10f };      // each thumb joint turned so much about its own y (rad)

    // Bones (3x4 rows, scale 1): wrist, the three thumb joints, the mine. False, nothing changed: another hold than the clip's.
    inline bool Ease(const float (*wrist)[4], float (*const thumb[3])[4], float (*mine)[4])
    {
        using namespace MagPalm;
        Xf w, m, clip, j[3];
        if (!FromRows(&wrist[0][0], w) || !FromRows(&mine[0][0], m) || !FromRows(kClip, clip))
            return false;
        for (int i = 0; i < 3; ++i)
            if (!FromRows(&thumb[i][0][0], j[i]))
                return false;
        const Xf rel = Mul(Inverse(w), m);
        float turn = 0.f, off = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            off += (rel.t[i] - clip.t[i]) * (rel.t[i] - clip.t[i]);
            for (int c = 0; c < 3; ++c)
                turn += rel.r[i][c] * clip.r[i][c];
        }
        if (off > 0.4f * 0.4f || turn < 2.99f)   // 6 degrees
            return false;
        for (int i = 0; i < 3; ++i)
            mine[i][3] += w.r[i][0] * kMine[0] + w.r[i][1] * kMine[1] + w.r[i][2] * kMine[2];
        const float y[3] = { 0.f, 1.f, 0.f };
        Xf at = w, was = w;
        for (int i = 0; i < 3; ++i)
        {
            Xf own;
            Turn(y, kThumb[i], own.r);
            at = Mul(Mul(at, Mul(Inverse(was), j[i])), own);
            was = j[i];
            ToRows(at, &thumb[i][0][0]);
        }
        return true;
    }
}
