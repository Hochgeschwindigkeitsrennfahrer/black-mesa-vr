// ShellBundle on a real glove (VR\hand_glove.txt): one to three shells, either hand's mirror, the box lying any way.
//   clang++ -std=c++17 -O2 -Isrc tools/tests/shell_bundle_test.cpp src/vr_prop_grip.cpp -o t && ./t HAND_GLOVE.txt [OUT.obj]
#include "hand_glove.h"
#include "vr_shell_bundle.h"
#include <cstdio>

using namespace FingerFit;

int main(int argc, char** argv)
{
    GloveFile gl;
    if (argc < 2 || !gl.Read(argv[1]))
        return std::fprintf(stderr, "usage: %s HAND_GLOVE.txt [OUT.obj]\n", argv[0]), 2;
    PropGrip::Hand h;
    h.Build(gl.right != 0, gl.fj, gl.parents, gl.bind, gl.world, static_cast<int>(gl.v.size()), [&](int i, V3& p, int& j) { p = gl.v[i]; j = gl.joint[i]; },
        [&](int i, int* j, float* w) { for (int q = 0; q < 4; ++q) { j[q] = gl.joints[i][q]; w[q] = gl.weights[i][q]; } });
    if (!h.ok)
        return std::fprintf(stderr, "no hand\n"), 2;
    bool bad = false;
    constexpr float kGun = 0.68f, kItem = 0.536f;
    for (int count = 1; count <= 3; ++count)
        for (int way = 0; way < 4; ++way)
        {
            const float a = 0.9f * way, c = std::cos(a) * kItem, s = std::sin(a) * kItem;
            M34 item;
            const float rows[3][4] = { { c, -s, 0.f, 1.f }, { 0.f, 0.f, -kItem, 2.f }, { s, c, 0.f, way * 1.f } };
            std::copy(&rows[0][0], &rows[0][0] + 12, &item.m[0][0]);
            ShellBundle::Shape b = ShellBundle::Make(item, kGun, count);
            if (way & 1)
                ShellBundle::Mirror(b);
            PropGrip::Mesh m;
            m.Build(b.verts, b.tris);
            const PropGrip::Grab g = ShellBundle::InPalm(h, b, kGun);
            const V3 x = g.prop.Dir({ 1.f, 0.f, 0.f }), y = g.prop.Dir({ 0.f, 1.f, 0.f }), z = g.prop.Dir({ 0.f, 0.f, 1.f });
            PropGrip::Hold o;
            const bool made = PropGrip::Fit(h, m, g, o);
            // Every vertex of the posed glove against the shells.
            std::vector<M34> pal;
            for (const M34& q : gl.bind) pal.push_back(Mul(h.world, q));
            for (int f = 0; f < 5; ++f)
            {
                M34 j[3];
                h.Pose(f, M34{}, o.bend[f], f ? 0.f : o.swing, j);
                for (int q = 0; q < 3; ++q) pal[gl.fj[f][q]] = j[q];
            }
            for (size_t i = 0; i < pal.size(); ++i) pal[i] = Mul(pal[i], Hand::Inverse(gl.bind[i]));
            const M34 to = Hand::Inverse(o.prop);
            float in = 0.f, near_ = 9.f;
            std::vector<V3> posed;
            for (size_t i = 0; i < gl.v.size(); ++i)
            {
                V3 p;
                float w = 0.f;
                for (int q = 0; q < 4; ++q) { p = p + pal[gl.joints[i][q]].Point(gl.v[i]) * gl.weights[i][q]; w += gl.weights[i][q]; }
                p = p * (1.f / w);
                posed.push_back(p);
                const float d = m.Distance(to.Point(p), 9.f);
                if (m.Inside(to.Point(p))) in = std::max(in, d); else near_ = std::min(near_, d);
            }
            const V3 mid = o.prop.Point(b.mid) - h.c;
            int fingers = 0;
            for (int f = 0; f < 5; ++f) fingers += o.touch >> f & 1;
            const bool ok = made && Dot(Cross(x, y), z) > 0.99f && fingers >= 3 && in < 0.15f && near_ < 0.1f && Dot(mid, h.n) < 1.6f;
            bad |= !ok;
            std::printf("%s %d shells, way %d: %s, touching %02x, %.1f out of the palm, %.1f forward, %.1f along, moved %.1f turned %.0f, skin %.2f in, cost %.2f\n", ok ? "ok  " : "FAIL",
                count, way, PropGrip::KindName(o.kind), o.touch, Dot(mid, h.n), Dot(mid, h.f), Dot(mid, h.k), o.moved, o.turned, in, o.cost);
            if (argc > 2 && way == 0)
            {
                std::ofstream out(argv[2] + std::to_string(count) + ".obj");
                out << "# n " << h.n.x << ' ' << h.n.y << ' ' << h.n.z << " f " << h.f.x << ' ' << h.f.y << ' ' << h.f.z << " k " << h.k.x << ' ' << h.k.y << ' ' << h.k.z << '\n';
                for (const V3& p : posed) out << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
                for (const V3& p : b.verts) { const V3 q = o.prop.Point(p); out << "v " << q.x << ' ' << q.y << ' ' << q.z << '\n'; }
                out << "g hand\n";
                for (const auto& t : gl.tris) out << "f " << t[0] + 1 << ' ' << t[1] + 1 << ' ' << t[2] + 1 << '\n';
                out << "g shells\n";
                for (size_t i = 0; i < b.tris.size(); i += 3) out << "f " << b.tris[i] + 1 + posed.size() << ' ' << b.tris[i + 1] + 1 + posed.size() << ' ' << b.tris[i + 2] + 1 + posed.size() << '\n';
            }
        }
    return bad;
}
