#pragma once
// Shells out of a dropped shotgun in the hand. The item is the ammo box w_shotbox, up to three shells are drawn at its middle
// (vr_pulled_mag_draw.h): held by the box they floated beside the hand (user 2026-12-27). The hand is fitted to the shells as
// drawn, lying across the palm; a single one is held as one from the pouch (BakedHold, vr_prop_grip_game.cpp). No game types:
// tools/tests/shell_bundle_test.cpp.
#include "vr_prop_grip.h"
#include "vr_pulled_mag_fit.h"

namespace ShellBundle
{
    using FingerFit::M34;
    using FingerFit::V3;

    struct Shape
    {
        std::vector<V3> verts;
        std::vector<int> tris;
        M34 first;           // the first shell's bone, turn only -> the entity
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
            if (i == 0)
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        s.first.m[r][c] = b.m[r][c] / (c < 3 ? gun : 1.f);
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

    // The hand is fitted to the shells lying one fixed way, not as the item lies: the same hold every time.
    inline Shape Own(float gun, int count) { return Make(M34{}, gun, count); }
    // A hold of Own(gun, count) -> of those shells in the item. mirrored: the item's entity as Mirror sees it.
    inline M34 OnItem(const M34& prop, const Shape& own, const Shape& item, float gun, int count, bool mirrored)
    {
        if (!mirrored)
            return FingerFit::Mul(FingerFit::Mul(prop, own.first), FingerFit::Hand::Inverse(item.first));
        M34 entity, shells;   // the shells are the same on both sides
        entity.m[1][1] = shells.m[1][1] = -1.f;
        shells.m[1][3] = count == 1 ? 0.f : 1.6f * gun;   // seen from the first one: the middle between the lower two
        return FingerFit::Mul(FingerFit::Mul(FingerFit::Mul(prop, own.first), shells), FingerFit::Mul(FingerFit::Hand::Inverse(item.first), entity));
    }

    // As seen in the mirror of the entity's vertical plane (PropGrip fits a mirrored glove so).
    inline void Mirror(Shape& s)
    {
        for (V3& v : s.verts)
            v.y = -v.y;
        for (V3* v : { &s.along, &s.up, &s.mid })
            v->y = -v->y;
    }

    struct Lay { float roll, forward, out; };   // round the shells' length (degrees); the lower ones' middle off the palm's (game units)
    // Where the fit starts, for two and three: of 144 ways to lie across the palm some the hand closes tight on.
    inline constexpr Lay kLays[2][4] = { { { 90.f, 0.f, 1.2f }, { 90.f, 0.6f, 1.2f }, { 60.f, -0.6f, 1.2f }, { 60.f, 0.f, 1.2f } },
        { { 150.f, -0.6f, 0.6f }, { 150.f, 0.6f, 1.2f }, { 270.f, 1.2f, 0.6f }, { 240.f, -0.6f, 1.2f } } };

    inline PropGrip::Grab InPalm(const PropGrip::Hand& hand, const Shape& s, const Lay& lay)
    {
        const float a = lay.roll / 57.29578f;
        const V3 up = hand.n * std::cos(a) + FingerFit::Cross(hand.k, hand.n) * std::sin(a);
        const V3 to[3] = { hand.k, up, FingerFit::Cross(hand.k, up) }, from[3] = { s.along, s.up, FingerFit::Cross(s.along, s.up) };
        PropGrip::Grab g;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
            {
                g.prop.m[r][c] = 0.f;
                for (int a = 0; a < 3; ++a)
                    g.prop.m[r][c] += (&to[a].x)[r] * (&from[a].x)[c];
            }
        g.prop.m[0][3] = g.prop.m[1][3] = g.prop.m[2][3] = 0.f;
        g.prop.Move(hand.c + hand.f * lay.forward + hand.n * lay.out - g.prop.Point(s.mid));
        return g;
    }

    // How loosely a hold wraps them, 0.3 = tight: finger parts off the surface, fingertips not round them, the thumb not over them.
    inline float Loose(const PropGrip::Hand& hand, const PropGrip::Mesh& mesh, const Shape& own, const PropGrip::Hold& hold)
    {
        using FingerFit::Dot;
        const M34 to = FingerFit::Hand::Inverse(hold.prop);
        const V3 mid = hold.prop.Point(own.mid + own.up * 0.3f);
        float loose = 0.f;
        for (int f = 0; f < 5; ++f)
        {
            M34 joint[3];
            hand.Pose(f, M34{}, hold.bend[f], f ? 0.f : hold.swing, joint);
            for (int g = 0; g < 3; ++g)
            {
                float gap = 3.f;
                for (const V3& p : hand.skin[f][g])
                {
                    const V3 q = to.Point(joint[g].Point(p));
                    const float d = mesh.Distance(q, 3.f);
                    if (d > 0.12f && mesh.Inside(q))
                        loose += 0.2f;   // skin in a shell
                    gap = std::min(gap, d);
                }
                loose += gap / 15.f;
            }
            const V3 tip = joint[2].Point(hand.pad[f]) - mid;
            if (f)
                loose += std::max(0.f, Dot(tip, hand.f)) * 0.09f;
            else
                loose += std::max(0.f, std::fabs(Dot(tip, hand.k)) - 0.9f) * 0.35f + std::max(0.f, 0.6f - Dot(tip, hand.n)) * 0.35f;
        }
        return loose;
    }

    // The tightest hold on Own(gun, count): the fingers round the pile, the thumb over it (user 2026-12-27).
    inline bool Fit(const PropGrip::Hand& hand, const PropGrip::Mesh& mesh, const Shape& own, int count, PropGrip::Hold& out, float* looseness = nullptr)
    {
        float best = 1e9f;
        for (const Lay& lay : kLays[count > 2 ? 1 : 0])
        {
            PropGrip::Hold h;
            if (!PropGrip::Fit(hand, mesh, InPalm(hand, own, lay), h))
                continue;
            const float loose = Loose(hand, mesh, own, h) + 0.3f * h.cost;   // cost: also a finger off their end
            if (loose < best)
            {
                best = loose;
                out = h;
            }
        }
        if (looseness)
            *looseness = best;
        return best < 1e8f;
    }
}
