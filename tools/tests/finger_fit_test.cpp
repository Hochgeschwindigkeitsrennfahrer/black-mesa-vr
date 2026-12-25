// Host test for src/vr_finger_fit.h (no game):
//   g++ -std=c++17 -O2 -Isrc tools/tests/finger_fit_test.cpp -o /tmp/fft && /tmp/fft HAND_GLOVE.txt [--dump]
// HAND_GLOVE.txt: the left glove as the mod writes it (VR\hand_glove.txt, once a flare was held).
// Closes the hand round every handle from 12 sides, both ways round; prints how deep the fingers end up in the
// outline and how long one hold takes. --dump: every pose, for a check against the handle's real mesh.
#include "vr_finger_fit.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace FingerFit;

int main(int argc, char** argv)
{
    if (argc < 2)
        return std::fprintf(stderr, "usage: %s HAND_GLOVE.txt [--dump]\n", argv[0]), 2;
    const bool dump = argc > 2;
    std::ifstream in(argv[1]);
    std::string line, key;
    int fj[5][3]{}, right = 0;
    M34 world;
    std::vector<int> parents, vj;
    std::vector<M34> bind;
    std::vector<V3> v;
    while (std::getline(in, line))
    {
        std::istringstream s(line);
        s >> key;
        if (key == "glove") { std::string q; int n; s >> q >> n >> q >> right; }
        else if (key == "world") for (auto& r : world.m) for (float& x : r) s >> x;
        else if (key == "finger") { int f, g; s >> f >> g; s >> fj[f][g]; }
        else if (key == "joint")
        {
            int i, p; std::string n; float x; M34 ib;
            s >> i >> p >> n;
            for (int k = 0; k < 16; ++k) s >> x;
            for (auto& r : ib.m) for (float& y : r) s >> y;
            parents.push_back(p);
            bind.push_back(Hand::Inverse(ib));
        }
        else if (key == "v")
        {
            V3 p; float uv; int j[4]; float w[4]; int b = 0;
            s >> p.x >> p.y >> p.z >> uv >> uv >> j[0] >> j[1] >> j[2] >> j[3] >> w[0] >> w[1] >> w[2] >> w[3];
            for (int k = 1; k < 4; ++k) if (w[k] > w[b]) b = k;
            v.push_back(p);
            vj.push_back(j[b]);
        }
    }
    Hand h;
    h.Build(right != 0, fj, parents, bind, static_cast<int>(v.size()), [&](int i, V3& p, int& j) { p = v[i]; j = vj[i]; });
    if (!h.ok)
        return std::fprintf(stderr, "no hand in %s\n", argv[1]), 2;
    const float scale = Len(world.Dir({ 1, 0, 0 }));
    int bad = 0;
    for (int s = 0; s < kSectionCount; ++s)
    {
        if (const TurnGrips grips = TurnGripsOf(s); grips.n)
        {
            // The hand turning about it, and what it does past the ends.
            Handle hd;
            hd.section = s;
            hd.ex = { 1, 0, 0 }; hd.ey = { 0, 1, 0 }; hd.ez = { 0, 0, 1 };
            AddStand(hd, 1.f);
            float worst = 0.f, step = 0.f, off = 0.f;
            // Gordon's locker: its outline is a bar, the knob is round (r 0.78 at its face, 0.86 at 0.75 and 1.5 at 1.25 behind it).
            auto distance = [&](const V3& p) {
                if (s != kLockerDial)
                    return hd.Distance(p);
                const float in = std::clamp(-p.x, 0.f, 1.25f), r = in < 0.75f ? 0.78f + in * 0.107f : 0.86f + (in - 0.75f) * 1.28f;
                const float knob = std::max(p.x, std::sqrt(p.y * p.y + p.z * p.z) - r);
                const float side = std::min({ 2.5f - std::fabs(p.y), 4.f - p.z, p.z + 3.f });
                return std::min(knob, std::max(p.x - 0.25f, std::min(side, p.x + 1.25f)));
            };
            V3 was{};
            for (int a = -100; a <= 120; ++a)
            {
                M34 w;
                for (int k = 0; k < 3; ++k) w.m[k][k] = scale;
                const Joints j = Turned(h, hd, static_cast<float>(a), w);
                const float held = std::clamp(static_cast<float>(a), grips.row[0].wrist, grips.row[grips.n - 1].wrist);
                off = std::max(off, std::fabs(WristRound(h, hd, w) - held));
                const V3 wrist = w.Point({});
                if (a > -100) step = std::max(step, Len(wrist - was));
                was = wrist;
                for (const V3& p : h.palm) worst = std::max(worst, -distance(w.Point(p)));
                for (int f = 0; f < 5; ++f)
                {
                    M34 m[3];
                    h.Pose(f, Mul(w, h.bind[h.parent0[f]]), j.curl[f], f ? 0.f : j.swing, m);
                    for (int g = 0; g < 3; ++g)
                        for (const V3& p : h.skin[f][g])
                            worst = std::max(worst, -distance(m[g].Point(p)));
                }
            }
            std::printf("section %d: turned round it: at most %.2f u inside, wrist %.2f deg off, %.2f u a degree\n", s, worst, off, step);
            bad += worst > 0.3f || off > 0.1f || step > 0.4f;
            continue;
        }
        Handle hd;
        hd.section = s;
        hd.ex = { 1, 0, 0 }; hd.ey = { 0, 1, 0 }; hd.ez = { 0, 0, 1 };
        hd.ring = s == kWheelRim ? 12.f : 0.f;
        AddStand(hd, 1.f);
        float worst = 0.f, ms = 0.f;
        const int turns = Pinched(s) ? 1 : 12;
        for (int way = 1; way >= -1; way -= 2)
            for (int t = 0; t < turns; ++t)
            {
                // Knuckles along the bar, the back of the hand turned t/turns round it.
                const float a = 6.2831853f * t / turns;
                if (hd.wall > 0.f && std::cos(a) * hd.wallX + std::sin(a) * hd.wallY < 0.4f)
                    continue;   // no hand comes from behind the wall
                const V3 kn = hd.ez * static_cast<float>(way), palm = (hd.ex * std::cos(a) + hd.ey * std::sin(a)) * -1.f;
                V3 fd = Cross(palm, kn);
                if (Dot(Cross(h.knuckles, h.fingers), h.out) < 0.f) fd = fd * -1.f;
                const V3 to[3] = { kn, fd, palm }, from[3] = { h.knuckles, h.fingers, h.out };
                M34 w;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                    {
                        w.m[r][c] = 0.f;
                        for (int k = 0; k < 3; ++k)
                            w.m[r][c] += scale * (&to[k].x)[r] * (&from[k].x)[c];
                    }
                Joints j;
                const auto t0 = std::chrono::steady_clock::now();
                if (Pinched(s)) j = Dial(h, hd, static_cast<float>(way), w);
                else { Place(h, hd, w); j = Close(h, hd, w); }
                ms += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
                for (int f = 0; f < 5; ++f)
                {
                    M34 m[3];
                    h.Pose(f, Mul(w, h.bind[h.parent0[f]]), j.curl[f], f ? 0.f : j.swing, m);
                    for (int g = 0; g < 3; ++g)
                        for (const V3& p : h.skin[f][g])
                            worst = std::max(worst, -hd.Distance(m[g].Point(p)));
                }
                if (dump)
                {
                    std::printf("pose %d %d %d", s, way, 360 * t / turns);
                    for (const auto& r : w.m) for (float x : r) std::printf(" %.5f", x);
                    for (const auto& r : j.curl) for (float x : r) std::printf(" %.4f", x);
                    std::printf(" %.1f\n", j.swing);
                }
            }
        if (!dump)
            std::printf("section %d: fingers at most %.2f u inside, %.3f ms a hold\n", s, worst, ms / (2 * turns));
        bad += worst > 0.3f;
    }
    return bad ? 1 : 0;
}
