#pragma once
// Shells out of a dropped shotgun in the hand. The item is the ammo box w_shotbox, up to three shells are drawn at its middle
// (vr_pulled_mag_draw.h): held by the box they floated beside the hand (user 2026-12-27). The hand is fitted to the shells as
// drawn, lying across the palm. No game types: tools/tests/shell_bundle_test.cpp.
#include "vr_prop_grip.h"
#include "vr_pulled_mag_fit.h"

namespace ShellBundle
{
    using FingerFit::M34;
    using FingerFit::V3;

    inline constexpr float kForward = 0.8f;   // from the palm's middle toward the fingers, game units

    struct Shape
    {
        std::vector<V3> verts;
        std::vector<int> tris;
        V3 along, up, mid;   // the shells' length, the way the third one lies on the other two, the lower ones' middle
    };

    // item: w_shotbox's model space in its entity, with its scale; gun: how large the shells are drawn.
    inline Shape Make(const M34& item, float gun, int count)
    {
        constexpr float kFrom = -0.055f, kTo = 4.215f, kRadius = 0.78f;   // bone_shell's x, and round it
        constexpr int kSides = 14;
        const PulledMag::Fit& fit = PulledMag::kShell;
        const float len = FingerFit::Len({ item.m[0][0], item.m[1][0], item.m[2][0] });
        float first[12];
        const V3 at = item.Point({ fit.itemMid[0], fit.itemMid[1], fit.itemMid[2] });
        for (int r = 0; r < 3; ++r)
        {
            float mid = 0.f;
            for (int c = 0; c < 3; ++c)
            {
                first[r * 4 + c] = (item.m[r][0] * fit.rot[0][c] + item.m[r][1] * fit.rot[1][c] + item.m[r][2] * fit.rot[2][c]) * gun / len;
                mid += first[r * 4 + c] * fit.gunMid[c];
            }
            first[r * 4 + 3] = (&at.x)[r] - mid;
        }
        Shape s;
        for (int i = 0; i < count; ++i)
        {
            M34 b;
            PulledMag::ShellAt(first, i, &b.m[0][0]);
            const int v = static_cast<int>(s.verts.size());
            for (const float x : { kFrom, kTo })
                for (int k = 0; k < kSides; ++k)
                    s.verts.push_back(b.Point({ x, kRadius * std::cos(6.2831853f * k / kSides), kRadius * std::sin(6.2831853f * k / kSides) }));
            s.verts.push_back(b.Point({ kFrom, 0.f, 0.f }));
            s.verts.push_back(b.Point({ kTo, 0.f, 0.f }));
            for (int k = 0; k < kSides; ++k)
            {
                const int a = v + k, c = v + (k + 1) % kSides, e = v + 2 * kSides;
                s.tris.insert(s.tris.end(), { a, c, c + kSides, a, c + kSides, a + kSides, e, c, a, e + 1, a + kSides, c + kSides });
            }
            if (i < 2)
                s.mid = s.mid + b.Point({ (kFrom + kTo) * 0.5f, 0.f, 0.f }) * (count > 1 ? 0.5f : 1.f);
            s.along = FingerFit::Unit(b.Dir({ 1.f, 0.f, 0.f }));
            s.up = FingerFit::Unit(b.Dir({ 0.f, 0.f, 1.f }));
        }
        return s;
    }

    // As seen in the mirror of the entity's vertical plane (PropGrip fits a mirrored glove so).
    inline void Mirror(Shape& s)
    {
        for (V3& v : s.verts)
            v.y = -v.y;
        for (V3* v : { &s.along, &s.up, &s.mid })
            v->y = -v->y;
    }

    // Where the fit starts: across the palm where the fingers close, the lower shells on its skin, the third on top.
    inline PropGrip::Grab InPalm(const PropGrip::Hand& hand, const Shape& s, float gun)
    {
        const V3 to[3] = { hand.k, hand.n, FingerFit::Cross(hand.k, hand.n) }, from[3] = { s.along, s.up, FingerFit::Cross(s.along, s.up) };
        PropGrip::Grab g;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
            {
                g.prop.m[r][c] = 0.f;
                for (int a = 0; a < 3; ++a)
                    g.prop.m[r][c] += (&to[a].x)[r] * (&from[a].x)[c];
            }
        g.prop.m[0][3] = g.prop.m[1][3] = g.prop.m[2][3] = 0.f;
        g.prop.Move(hand.c + hand.f * kForward + hand.n * (0.8f * gun) - g.prop.Point(s.mid));
        return g;
    }
}
