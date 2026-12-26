// The fingers at surfaces (src/vr_finger_touch.h) with the game's left glove against boxes.
//   finger_touch_test <hand_glove.txt>
#include "hand_glove.h"
#include "vr_finger_touch.h"

#include <chrono>
#include <cstdio>

using namespace FingerTouch;
using FingerFit::Cross;
using FingerFit::Unit;

namespace
{
    struct Box { M34 m; V3 half; };   // turned any way
    struct World
    {
        std::vector<Box> b;
        float fold = kFoldMost;
        // As the engine sweeps a box through a brush: its planes moved out by the box.
        bool Sweep(const V3& a, const V3& c, float h, Hit& out) const
        {
            float best = 2.f;
            for (const Box& x : b)
            {
                float in = -1.f, end = 1.f;
                V3 n;
                bool miss = false, start = true;
                auto plane = [&](const V3& pn, float pd) {
                    pd += h * (std::fabs(pn.x) + std::fabs(pn.y) + std::fabs(pn.z));
                    const float d0 = Dot(pn, a) - pd, d1 = Dot(pn, c) - pd;
                    if (d0 > 0.f)
                        start = false;
                    if (d0 > 0.f && d1 >= d0) { miss = true; return; }
                    if (d0 <= 0.f && d1 <= 0.f) return;
                    const float t = d0 / (d0 - d1);
                    if (d0 > d1) { if (t > in) { in = t; n = pn; } }
                    else end = std::min(end, t);
                };
                for (int k = 0; k < 3; ++k)
                    for (const float s : { -1.f, 1.f })
                    {
                        const V3 ax = V3{ x.m.m[0][k], x.m.m[1][k], x.m.m[2][k] } * s;
                        plane(ax, Dot(ax, x.m.Origin()) + (k == 0 ? x.half.x : k == 1 ? x.half.y : x.half.z));
                        const V3 w{ k == 0 ? s : 0.f, k == 1 ? s : 0.f, k == 2 ? s : 0.f };   // the brush's own bounds
                        float reach = 0.f;
                        for (int q = 0; q < 3; ++q)
                            reach += std::fabs(x.m.m[k][q]) * (q == 0 ? x.half.x : q == 1 ? x.half.y : x.half.z);
                        plane(w, Dot(w, x.m.Origin()) + reach);
                    }
                if (miss)
                    continue;
                if (start) { out.inside = true; return true; }
                if (in >= 0.f && in <= end && in < best) { best = in; out.n = n; out.at = a + (c - a) * std::max(0.f, in - 0.03125f / std::max(Len(c - a), 0.04f)); }
            }
            out.fold = fold;
            return best <= 1.f;
        }
        bool Meets(const V3& lo, const V3& hi) const
        {
            for (const Box& x : b)
            {
                bool apart = false;
                for (int k = 0; k < 3 && !apart; ++k)
                {
                    float r = 0.f;
                    for (int q = 0; q < 3; ++q) r += std::fabs(x.m.m[k][q]) * (q == 0 ? x.half.x : q == 1 ? x.half.y : x.half.z);
                    const float c = k == 0 ? x.m.Origin().x : k == 1 ? x.m.Origin().y : x.m.Origin().z;
                    apart = c + r < (k == 0 ? lo.x : k == 1 ? lo.y : lo.z) || c - r > (k == 0 ? hi.x : k == 1 ? hi.y : hi.z);
                }
                if (!apart) return true;
            }
            return false;
        }
    };
    M34 Frame(const V3& x, const V3& y, const V3& z, const V3& o)
    {
        M34 m;
        const V3 c[4] = { x, y, z, o };
        for (int k = 0; k < 4; ++k) { m.m[0][k] = c[k].x; m.m[1][k] = c[k].y; m.m[2][k] = c[k].z; }
        return m;
    }
    int g_bad = 0;
    void Check(bool ok, const char* what) { if (!ok) { ++g_bad; printf("  BAD: %s\n", what); } }
}

int main(int argc, char** argv)
{
    GloveFile g;
    if (argc < 2 || !g.Read(argv[1])) { printf("no glove\n"); return 2; }
    PropGrip::Hand hand;
    hand.Build(g.right != 0, g.fj, g.parents, g.bind, g.world, static_cast<int>(g.v.size()), [&](int i, V3& p, int& j) { p = g.v[i]; j = g.joint[i]; },
        [&](int i, int* j, float* w) { for (int q = 0; q < 4; ++q) { j[q] = g.joints[i][q]; w[q] = g.weights[i][q]; } });
    Reach r;
    r.Build(hand, false);
    Check(r.ok, "the glove's table");
    // The hand's own directions: fingers, out of the palm, toward the thumb.
    const V3 n = hand.n, f = hand.f, k = hand.k;
    const V3 kn = r.At(2, 0, 0.f);
    printf("finger thickness %.2f u; middle tip from its knuckle: straight %.1f, open %.1f, half %.1f, fist %.1f u along the fingers\n", 2 * r.half[2],
        Dot(r.At(2, 3, kOpen) - kn, f), Dot(r.At(2, 3, 0.f) - kn, f), Dot(r.At(2, 3, 0.5f) - kn, f), Dot(r.At(2, 3, 1.f) - kn, f));
    // At rest each part points where Alyx's does.
    for (int q = 0; q < 5; ++q)
    {
        const V3 w = r.At(2, 0, kRest) - r.wrist, along = Unit(w), side = Unit(r.At(1, 0, kRest) - r.At(4, 0, kRest)
            - along * Dot(r.At(1, 0, kRest) - r.At(4, 0, kRest), along));
        V3 out = Cross(along, side);
        if (Dot(out, n) < 0.f) out = out * -1.f;
        float worst = 1.f;
        for (int g = 0; g < 3; ++g)
        {
            const V3 d = Unit(r.At(q, g + 1, kRest) - r.At(q, g, kRest));
            const float* t = kRestDir[q][g ? 1 : 0];
            worst = std::min(worst, Dot(d, Unit(along * t[0] + side * t[1] + out * t[2])));
        }
        const V3 a0 = Unit(r.At(q, 1, kRest) - r.At(q, 0, kRest)), was = Unit(hand.world.Dir(Mul(Mul(hand.base.bind[size_t(hand.base.parent0[q])],
            Mul(hand.base.local[q][0], FingerFit::RotZ((q ? -1.f : 1.f) * kRest * FingerFit::kMaxCurl[q][0]))), hand.base.local[q][1]).Origin()
            - Mul(hand.base.bind[size_t(hand.base.parent0[q])], hand.base.local[q][0]).Origin()));
        printf("finger %d at rest: %.1f deg off Alyx's; its first part was %.0f deg away\n", q, std::acos(std::min(worst, 1.f)) * 57.3f, std::acos(std::clamp(Dot(a0, was), -1.f, 1.f)) * 57.3f);
        Check(worst > 0.999f, "the resting pose");
    }
    // Pressed on a surface or curling, the fingers never spread wider than at rest (the tester's wish, 2026-12-26).
    {
        const auto spread = [&](float c) {
            const V3 al = Unit(r.At(2, 0, c) - r.wrist), row = r.At(1, 0, c) - r.At(4, 0, c), sd = Unit(row - al * Dot(row, al));
            const auto to = [&](int q) { const V3 d = r.At(q, 3, c) - r.At(q, 0, c); return std::atan2(Dot(d, sd), Dot(d, al)) * 57.3f; };
            return to(1) - to(4);
        };
        const float rest = spread(kRest);
        printf("index to pinky: %.0f deg apart at rest;", rest);
        for (float c : { kOpen, -0.05f, 0.f, 0.05f, 0.2f, 0.3f, 0.4f, 0.5f })
        {
            printf(" %.2f: %.0f", c, spread(c));
            Check(spread(c) < rest + 3.f, "no more spread than at rest");
        }
        printf("\n");
    }
    double sumUs = 0.;
    int sumTraces = 0, mostTraces = 0, runs = 0;
    // The hand moves from..to along dir, the rest stays; curls at a few spots and what must hold on the way.
    auto run = [&](const char* name, const World& w, const float want[5], const V3& dir, float from, float to, float maxJump, bool foldsIn = false) {
        printf("%s\n", name);
        float last[5]{}, side[5]{}, jump = 0.f, deep = 0.f, still = 0.f;
        bool first = true, bentBack = false;
        std::copy(want, want + 5, side);
        const int kN = 400;
        const float fromWas = std::max(0.f, r.half[2] * 1.4f);
        for (int i = 0; i <= kN; ++i)
        {
            const float at = from + (to - from) * i / kN;
            M34 m;
            m.Move(dir * at);
            auto sweep = [&](const V3& a, const V3& b, float h, Hit& o) { return w.Sweep(a, b, h, o); };
            auto meets = [&](const V3& a, const V3& b) { return w.Meets(a, b); };
            // The hand's own check stops it with its knuckles (VR::StepHandProxy).
            bool stopped = false;
            for (int q = 0; q < 5; ++q)
            {
                Hit h;
                const V3 a = m.Point(r.At(q, 0, 0.f));
                stopped |= w.Sweep(a, a, fromWas, h);
            }
            if (stopped) { printf("   %5.2f u: the knuckles are at it\n", at); break; }
            const auto t0 = std::chrono::steady_clock::now();
            const Pose p = Settle(r, want, side, 0u, m, sweep, meets);
            sumUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            sumTraces += p.traces; mostTraces = std::max(mostTraces, p.traces); ++runs;
            for (int q = 0; q < 5; ++q)
            {
                if (!first) jump = std::max(jump, std::fabs(p.curl[q] - last[q]));
                last[q] = p.curl[q];
                side[q] = p.side[q];
                bentBack |= foldsIn && q && p.curl[q] < want[q] - 0.001f;
                // How deep the finger is still in something once the hand is moved out as asked.
                V3 a = m.Point(r.At(q, 0, p.curl[q])) + p.push;
                for (int s = 1; s < 4; ++s)
                {
                    const V3 b = m.Point(r.At(q, s, p.curl[q])) + p.push;
                    Hit h;
                    if (w.Sweep(a, b, r.half[q] * 0.8f, h) && !h.inside) deep = std::max(deep, Dot(h.at - b, h.n));
                    a = b;
                }
            }
            still = std::max(still, Len(p.push));
            first = false;
            if (i % (kN / 8) == 0)
                printf("   %5.2f u: curls %5.2f %5.2f %5.2f %5.2f %5.2f  touch %02x  hand held off %.2f u  %d traces\n", at, p.curl[0], p.curl[1], p.curl[2], p.curl[3], p.curl[4], p.touch, Len(p.push), p.traces);
        }
        printf("   biggest step %.3f a %.3f u move, deepest left in %.2f u\n", jump, std::fabs(to - from) / kN, deep);
        Check(jump < maxJump, "a finger jumps");
        Check(!bentBack, "a finger bends back at a wall, against the others");
        Check(deep < (maxJump > 0.3f ? 0.35f : 0.12f), "a finger stays in the surface");
    };
    const float relaxed[5] = { 0.2f, 0.25f, 0.25f, 0.25f, 0.25f }, open[5]{}, fist[5] = { 1.f, 1.f, 1.f, 1.f, 1.f };
    const M34 turn = Frame(f, k, n, {});
    auto slab = [&](const V3& mid, const V3& half) { Box b; b.m = turn; b.m.m[0][3] = mid.x; b.m.m[1][3] = mid.y; b.m.m[2][3] = mid.z; b.half = half; return b; };
    const float skin = r.half[2] * 1.7f;
    {   // The palm comes down on a table.
        World w; w.b.push_back(slab(kn + n * 24.f, { 60.f, 60.f, 20.f }));
        run("palm onto a table, relaxed", w, relaxed, n, 0.f, 4.f - skin, 0.27f);
        run("palm onto a table, open", w, open, n, 0.f, 4.f - skin, 0.2f);
        run("fist closing on it", w, fist, n, 0.f, 4.f - skin, 0.2f);
    }
    {   // Fingertips straight into a wall.
        World w; w.b.push_back(slab(kn + f * 26.f, { 20.f, 60.f, 60.f }));
        run("fingertips into a wall, open", w, open, f, 0.f, 5.5f, 0.2f, true);
        w.fold = 0.15f;
        run("fingertips into a light prop, open", w, open, f, 0.f, 5.5f, 0.2f, true);
    }
    {   // Along a table, over its edge.
        World w; w.b.push_back(slab(kn + n * 21.9f + f * -20.f, { 20.f, 60.f, 20.f }));
        run("sliding back off a table's edge", w, relaxed, f, -4.f, 2.f, 0.45f);   // it drops off the edge
    }
    {   // A pipe under the fingers, one finger beside a post.
        World w; w.b.push_back(slab(kn + n * 1.8f + f * 1.6f, { 0.5f, 30.f, 0.5f }));
        run("a bar across under the fingers", w, open, n, -1.5f, 0.6f, 0.35f);
    }
    {   // Closing the hand on a table it lies on: the fingers stop on it; opened again they go flat.
        World w; w.b.push_back(slab(kn + n * 21.6f, { 60.f, 60.f, 20.f }));
        float side[5]{}, most = 0.f, last = 0.f, jump = 0.f;
        for (int i = 0; i <= 80; ++i)
        {
            const float c = i <= 40 ? i / 40.f : (80 - i) / 40.f, want[5] = { c, c, c, c, c };
            const Pose p = Settle(r, want, side, 0u, M34{}, [&](const V3& a, const V3& b, float h, Hit& o) { return w.Sweep(a, b, h, o); },
                [&](const V3& a, const V3& b) { return w.Meets(a, b); });
            std::copy(p.side, p.side + 5, side);
            most = std::max(most, p.curl[2]);
            jump = std::max(jump, i ? std::fabs(p.curl[2] - last) : 0.f);
            last = p.curl[2];
        }
        printf("closing on a table: the middle finger gets to %.2f, back to %.2f, biggest step %.2f\n", most, last, jump);
        Check(most < 0.5f && last < 0.1f && jump < 0.2f, "closes through the table");
    }
    {   World w;
        run("nothing near", w, open, n, 0.f, 1.f, 0.001f); }
    {   // What the glove shows: into a surface fast, back gently, still when nothing changes.
        Ease e;
        float to[5]{ 0.f, 0.5f, 0.5f, 0.5f, 0.5f };
        e.Step(open, nullptr, 1.f);
        for (int i = 1; i <= 6; ++i) e.Step(open, to, 1.f + i / 90.f);
        printf("eased: 67 ms after the touch %.2f of 0.50\n", e.off[2]);
        Check(e.off[2] > 0.42f, "too slow onto a surface");
        for (int i = 7; i <= 60; ++i) e.Step(open, nullptr, 1.f + i / 90.f);
        Check(e.off[2] == 0.f, "does not come back");
    }
    printf("%.1f traces a hand on average, at most %d; the arithmetic with these toy traces %.1f us a hand\n", double(sumTraces) / runs, mostTraces, sumUs / runs);
    printf(g_bad ? "%d BAD\n" : "all ok\n", g_bad);
    return g_bad != 0;
}
