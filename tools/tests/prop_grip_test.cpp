// Host test for src/vr_prop_grip.cpp (no game):
//   g++ -std=c++17 -O2 -Isrc tools/tests/prop_grip_test.cpp src/vr_prop_grip.cpp -o /tmp/pgt && /tmp/pgt HAND_GLOVE.txt
// Holds a can, balls, boxes, a plate, a rod, a bucket's open wall and a single-sided sheet, grabbed from the side, top,
// front and out of reach, and checks: skin at most 3 mm inside, fingers on it, never bent backwards, no wild turn.
//   ... HAND_GLOVE.txt --props MESHES.bin OUT.bin [name part] [threads]
// The same over real models (MESHES.bin: count, then name length, vertices, triangles, name, floats, ints); one line per
// prop and grab, and the posed gloves in OUT.bin.
//   ... HAND_GLOVE.txt --upright MESHES.bin OUT.bin
// Flares (Grab::up = the models' z): grabbed any way up, 40 times each, held with z at the thumb's side.
#include "hand_glove.h"
#include "vr_prop_grip.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <random>
#include <thread>

using namespace PropGrip;
using FingerFit::Cross; using FingerFit::Dot; using FingerFit::Len; using FingerFit::Unit; using FingerFit::Mul;

namespace
{
    constexpr float kMm = 0.03937f;
    struct Model { std::string name; std::vector<V3> v; std::vector<int> t; };

    // ---- shapes ----
    Model Lathe(const char* name, std::vector<std::array<float, 2>> profile, int n)   // (radius, height), closed when it starts and ends at 0
    {
        Model m;
        m.name = name;
        for (const auto& p : profile)
            for (int i = 0; i < n; ++i)
                m.v.push_back({ p[0] * std::cos(6.2831853f * i / n), p[0] * std::sin(6.2831853f * i / n), p[1] });
        for (int r = 0; r + 1 < static_cast<int>(profile.size()); ++r)
            for (int i = 0; i < n; ++i)
            {
                const int a = r * n + i, b = r * n + (i + 1) % n, c = a + n, d = b + n;
                m.t.insert(m.t.end(), { a, b, d, a, d, c });
            }
        return m;
    }
    Model Box(const char* name, float x, float y, float z)
    {
        Model m;
        m.name = name;
        for (int i = 0; i < 8; ++i)
            m.v.push_back({ (i & 1 ? 0.5f : -0.5f) * x, (i & 2 ? 0.5f : -0.5f) * y, (i & 4 ? 0.5f : -0.5f) * z });
        m.t = { 0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5 };
        return m;
    }
    std::vector<Model> Shapes()
    {
        std::vector<Model> o;
        o.push_back(Lathe("can", { { 0.f, -3.4f }, { 1.8f, -3.4f }, { 1.8f, 3.4f }, { 0.f, 3.4f } }, 20));
        o.push_back(Lathe("ball 3", { { 0.f, -1.5f }, { 1.06f, -1.06f }, { 1.5f, 0.f }, { 1.06f, 1.06f }, { 0.f, 1.5f } }, 16));
        o.push_back(Lathe("ball 9", { { 0.f, -4.5f }, { 3.18f, -3.18f }, { 4.5f, 0.f }, { 3.18f, 3.18f }, { 0.f, 4.5f } }, 20));
        o.push_back(Lathe("rod", { { 0.f, -14.f }, { 0.5f, -14.f }, { 0.5f, 14.f }, { 0.f, 14.f } }, 10));
        o.push_back(Lathe("barrel", { { 0.f, -23.f }, { 14.f, -23.f }, { 15.f, 0.f }, { 14.f, 23.f }, { 0.f, 23.f } }, 24));
        o.push_back(Lathe("open bucket", { { 0.f, -8.f }, { 6.f, -8.f }, { 7.5f, 8.f } }, 20));
        o.push_back(Box("box", 24.f, 17.f, 12.f));
        o.push_back(Box("crate", 48.f, 48.f, 48.f));
        o.push_back(Box("book", 12.f, 15.f, 1.6f));
        o.push_back(Box("plank", 65.f, 9.f, 1.5f));
        Model sheet = Box("sheet", 20.f, 26.f, 0.f);
        sheet.t.resize(6);   // one side only
        o.push_back(sheet);
        return o;
    }

    // ---- grabs ----
    enum { kFar, kSide, kTop, kCorner, kFront, kTilted, kGrabs };
    const char* const kGrabName[kGrabs] = { "far", "side", "top", "corner", "front", "tilted" };

    // The prop stands at the origin; the hand comes to it. Returns prop -> hand frame.
    bool MakeGrab(const Hand& h, const Mesh& m, int how, unsigned seed, Grab& g)
    {
        std::mt19937 rng(seed);
        auto rnd = [&](float a, float b) { return a + (b - a) * (rng() % 10000) / 10000.f; };
        const float yaw = rnd(0.f, 6.283f);
        const V3 mid = (m.lo + m.hi) * 0.5f, ext = (m.hi - m.lo) * 0.5f;
        V3 fwd, palm;   // where the fingers and the palm point (world)
        const V3 level{ std::cos(yaw), std::sin(yaw), 0.f }, across{ -std::sin(yaw), std::cos(yaw), 0.f }, up{ 0.f, 0.f, 1.f };
        const float palmSide = h.n.y > 0.f ? 1.f : -1.f;
        const V3 spot = mid + V3{ rnd(-0.6f, 0.6f) * ext.x, rnd(-0.6f, 0.6f) * ext.y, rnd(-0.6f, 0.6f) * ext.z };
        V3 from;
        float gap = rnd(0.2f, 1.5f);
        switch (how)
        {
        case kFar:
        {
            from = mid - level * (60.f + Len(ext)) + up * 25.f;
            fwd = Unit(spot - from);
            palm = Unit(Cross(up, fwd)) * palmSide;
            break;
        }
        case kSide: palm = level; fwd = across * -palmSide; break;
        case kTop: palm = up * -1.f; fwd = level; break;
        case kCorner: palm = Unit(level * 0.8f - up * 0.6f); fwd = Unit(across * -palmSide + up * 0.2f); break;
        case kFront: fwd = level; palm = across * palmSide; gap = 0.f; break;
        default: palm = Unit(level + across * rnd(-0.6f, 0.6f) + up * rnd(-0.6f, 0.6f)); fwd = across * -palmSide; break;
        }
        fwd = Unit(fwd - palm * Dot(fwd, palm));
        // Hand frame axes in the world: x forward, y = left (the palm looks along +-y).
        const V3 x = fwd, y = palm * palmSide, z = Cross(x, y);
        M34 hand;
        for (int r = 0; r < 3; ++r)
        {
            hand.m[r][0] = (&x.x)[r];
            hand.m[r][1] = (&y.x)[r];
            hand.m[r][2] = (&z.x)[r];
        }
        if (how == kFar)
            hand.Move(from);
        else
        {
            const V3 way = how == kFront ? fwd : palm;
            V3 at = spot;
            if (how == kCorner)
                at = mid + V3{ level.x > 0.f ? -0.9f * ext.x : 0.9f * ext.x, level.y > 0.f ? -0.9f * ext.y : 0.9f * ext.y, 0.85f * ext.z };
            Mesh::Hit hit;
            const float back = Len(ext) * 2.f + 20.f;
            if (!m.Ray(at - way * back, way, back * 2.f, hit))
            {
                if (!m.Nearest(at - way * (Len(ext) + 2.f), 1e4f, hit))
                    return false;
            }
            const V3 lead = how == kFront ? h.f * 3.8f : h.c;
            hand.Move(hit.at - way * gap - hand.Dir(lead));
        }
        g.prop = FingerFit::Hand::Inverse(hand);
        g.aim = { 1.f, 0.f, 0.f };
        return true;
    }

    // ---- what came out, on the whole glove ----
    struct Seen
    {
        float in[6]{};       // deepest skin inside: thumb..pinky, palm (units)
        float gap[6];        // and nearest to the surface
        float cross = 0.f;   // fingers through each other
        float back = 0.f;    // bent past straight (radians)
        std::vector<V3> posed;   // hand frame
    };

    Seen Measure(const GloveFile& gl, const Hand& h, const Mesh& m, const Hold& hold)
    {
        Seen s;
        for (float& g : s.gap) g = 9.f;
        std::vector<M34> model(gl.bind);
        for (M34& b : model) b = Mul(h.world, b);
        M34 j[5][3];
        for (int f = 0; f < 5; ++f)
        {
            h.Pose(f, M34{}, hold.bend[f], f ? 0.f : hold.swing, j[f]);
            for (int g = 0; g < 3; ++g)
            {
                model[gl.fj[f][g]] = j[f][g];
                s.back = std::max(s.back, -hold.bend[f][g] - h.stretchBy[f][g]);
            }
        }
        std::vector<M34> pal(model.size());
        for (size_t i = 0; i < model.size(); ++i)
            pal[i] = Mul(model[i], FingerFit::Hand::Inverse(gl.bind[i]));
        std::vector<int> part(gl.bind.size(), 5);
        for (int f = 0; f < 5; ++f) for (int g = 0; g < 3; ++g) part[gl.fj[f][g]] = f;
        const M34 to = FingerFit::Hand::Inverse(hold.prop);
        for (size_t i = 0; i < gl.v.size(); ++i)
        {
            V3 p;
            float w = 0.f;
            for (int k = 0; k < 4; ++k)
            {
                p = p + pal[gl.joints[i][k]].Point(gl.v[i]) * gl.weights[i][k];
                w += gl.weights[i][k];
            }
            p = p * (1.f / w);
            s.posed.push_back(p);
            const V3 q = to.Point(p);
            const int f = part[gl.joint[i]];
            const float d = m.Distance(q, 9.f);
            if (m.Inside(q)) { s.in[f] = std::max(s.in[f], d); s.gap[f] = 0.f; }
            else s.gap[f] = std::min(s.gap[f], d);
        }
        // The fingers' middle lines closer than two thin fingers.
        auto pts = [&](int f, int i) { const V3 a = j[f][0].Origin(), b = j[f][1].Origin(), c = j[f][2].Origin(); return i == 0 ? a : i == 1 ? b : i == 2 ? c : c + (c - b) * 0.7f; };
        for (int a = 0; a < 5; ++a)
            for (int b = a + 1; b < 5; ++b)
                for (int i = a ? 1 : 2; i < 3; ++i)
                    for (int q = 1; q < 3; ++q)
                        for (int k = 0; k <= 8; ++k)
                        {
                            const V3 p = pts(a, i) + (pts(a, i + 1) - pts(a, i)) * (k / 8.f), u = pts(b, q), e = pts(b, q + 1) - u;
                            const float t = std::clamp(Dot(p - u, e) / Dot(e, e), 0.f, 1.f);
                            s.cross = std::max(s.cross, 0.46f - Len(p - u - e * t));
                        }
        return s;
    }
}

int main(int argc, char** argv)
{
    if (argc < 2)
        return std::fprintf(stderr, "usage: %s HAND_GLOVE.txt [--props MESHES.bin OUT.bin [name part]]\n", argv[0]), 2;
    GloveFile gl;
    if (!gl.Read(argv[1]))
        return std::fprintf(stderr, "cannot read %s\n", argv[1]), 2;
    Hand h;
    h.Build(gl.right != 0, gl.fj, gl.parents, gl.bind, gl.world, static_cast<int>(gl.v.size()), [&](int i, V3& p, int& j) { p = gl.v[i]; j = gl.joint[i]; },
        [&](int i, int* j, float* w) { for (int q = 0; q < 4; ++q) { j[q] = gl.joints[i][q]; w[q] = gl.weights[i][q]; } });
    if (!h.ok)
        return std::fprintf(stderr, "no hand in %s\n", argv[1]), 2;

    const bool upright = argc > 4 && std::string(argv[2]) == "--upright";
    const bool props = upright || (argc > 4 && std::string(argv[2]) == "--props");
    std::vector<Model> models;
    if (props)
    {
        std::ifstream in(argv[3], std::ios::binary);
        int n = 0;
        in.read(reinterpret_cast<char*>(&n), 4);
        for (int i = 0; i < n && in; ++i)
        {
            int s[3];
            in.read(reinterpret_cast<char*>(s), 12);
            Model m;
            m.name.resize(s[0]);
            m.v.resize(s[1]);
            m.t.resize(s[2] * 3);
            in.read(&m.name[0], s[0]);
            in.read(reinterpret_cast<char*>(m.v.data()), s[1] * 12);
            in.read(reinterpret_cast<char*>(m.t.data()), s[2] * 12);
            if (argc <= 5 || m.name.find(argv[5]) != std::string::npos)
                models.push_back(std::move(m));
        }
    }
    else
        models = Shapes();

    if (upright)
    {
        std::atomic<size_t> next{ 0 };
        std::vector<std::string> said(models.size());
        std::atomic<int> bad{ 0 };
        std::vector<std::thread> pool;
        for (size_t t = 0; t < std::min<size_t>(models.size(), 6); ++t)
            pool.emplace_back([&] {
                for (size_t i; (i = next++) < models.size();)
                {
                    Mesh m;
                    m.Build(models[i].v, models[i].t);
                    std::mt19937 rng(11);
                    std::normal_distribution<float> u;
                    float lo = 1e9f, hi = -1e9f, worst = 0.f, sum = 0.f, in = 0.f, least = 9.f;
                    for (const V3& v : models[i].v) { lo = std::min(lo, v.z); hi = std::max(hi, v.z); }
                    int made = 0, tilted = 0, thin = 0, flipped = 0;
                    constexpr int kN = 40;
                    for (int n = 0; n < kN; ++n)
                    {
                        Grab g;
                        V3 x = Unit({ u(rng), u(rng), u(rng) }), z = Unit({ u(rng), u(rng), u(rng) });
                        if (n == 0) { x = h.f; z = h.k * -1.f; }   // exactly upside down
                        z = Unit(z - x * Dot(x, z));
                        const V3 y = Cross(z, x);
                        for (int r = 0; r < 3; ++r) { g.prop.m[r][0] = (&x.x)[r]; g.prop.m[r][1] = (&y.x)[r]; g.prop.m[r][2] = (&z.x)[r]; }
                        g.up = { 0.f, 0.f, 1.f };
                        g.at = { 0.f, 0.f, lo + (hi - lo) * 0.38f };
                        g.prop.Move(h.c + h.n * (n % 4 * 6.f) - g.prop.Point(g.at));   // in the hand .. out of reach
                        flipped += Dot(z, h.k) < 0.f;
                        Hold o;
                        if (!Fit(h, m, g, o)) continue;
                        ++made;
                        const Seen s = Measure(gl, h, m, o);
                        const float tilt = std::acos(std::clamp(Dot(Unit(o.prop.Dir(g.up)), h.k), -1.f, 1.f)) * 57.29578f;
                        worst = std::max(worst, tilt); sum += tilt; tilted += tilt > 30.f;
                        for (const float d : s.in) in = std::max(in, d);
                        int touch = 0;
                        for (int f = 0; f < 5; ++f) touch += s.gap[f] < 0.15f;
                        thin += touch < 3;
                        least = std::min(least, static_cast<float>(touch));
                    }
                    char b[256];
                    std::snprintf(b, sizeof b, "%s: held %d of %d (%d lay upside down), tilt mean %.0f worst %.0f deg, over 30 deg %d, deepest skin %.1f mm, under 3 fingers on it %d (least %.0f)",
                        models[i].name.c_str(), made, kN, flipped, sum / std::max(made, 1), worst, tilted, in / kMm, thin, least);
                    said[i] = b;
                    if (made < kN || tilted || in > 3.f * kMm) { said[i] += "  ^ BAD"; ++bad; }
                }
            });
        for (std::thread& t : pool) t.join();
        for (const std::string& l : said) std::puts(l.c_str());
        return bad ? 1 : 0;
    }

    struct Row { bool made = false; Hold hold; Seen seen; M34 grab; float ms = 0.f; };
    std::vector<std::array<Row, kGrabs>> rows(models.size());
    std::vector<float> build(models.size());
    std::atomic<size_t> next{ 0 };
    auto work = [&] {
        for (size_t i; (i = next++) < models.size();)
        {
            Mesh m;
            const auto b0 = std::chrono::steady_clock::now();
            m.Build(models[i].v, models[i].t);
            build[i] = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - b0).count();
            for (int how = 0; how < kGrabs && !m.Empty(); ++how)
            {
                Row& r = rows[i][how];
                Grab g;
                unsigned seed = 7u + how;
                for (const char c : models[i].name) seed = seed * 31u + static_cast<unsigned char>(c);
                if (!MakeGrab(h, m, how, seed, g))
                    continue;
                r.grab = g.prop;
                const auto t0 = std::chrono::steady_clock::now();
                r.made = Fit(h, m, g, r.hold);
                r.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (r.made)
                    r.seen = Measure(gl, h, m, r.hold);
            }
        }
    };
    std::vector<std::thread> pool;
    const unsigned lanes = argc > 6 ? std::max(1, std::atoi(argv[6])) : 6;
    for (unsigned i = 0; i < lanes; ++i) pool.emplace_back(work);
    for (std::thread& t : pool) t.join();

    std::ofstream dump;
    if (props) dump.open(argv[4], std::ios::binary);
    int bad = 0;
    for (size_t i = 0; i < models.size(); ++i)
        for (int how = 0; how < kGrabs; ++how)
        {
            const Row& r = rows[i][how];
            float in = 0.f;
            int deep = 0;
            for (int f = 0; f < 6; ++f)
                if (r.seen.in[f] > in)
                {
                    in = r.seen.in[f];
                    deep = f;
                }
            static const char* const kPart[6] = { "thumb", "index", "middle", "ring", "pinky", "palm" };
            int touch = 0;
            for (int f = 1; f < 5; ++f) touch += r.made && r.seen.gap[f] < 0.15f;
            const bool thumb = r.made && r.seen.gap[0] < 0.15f;
            std::printf("%s|%s|%s|in %.1f mm %s|thumb %d|fingers %d|palm gap %.1f mm|cross %.2f|moved %.1f|turned %.0f|cost %.2f|tries %d|%.1f ms|build %.1f ms|bend",
                models[i].name.c_str(), kGrabName[how], KindName(r.hold.kind), in / kMm, kPart[deep], thumb, touch, r.seen.gap[5] / kMm, r.seen.cross, r.hold.moved, r.hold.turned,
                r.hold.cost, r.hold.tries, r.ms, build[i]);
            for (const auto& f : r.hold.bend) std::printf(" %.2f,%.2f,%.2f", f[0], f[1], f[2]);
            std::printf("|swing %.0f\n", r.hold.swing);
            if (props)
            {
                const int nv = static_cast<int>(r.seen.posed.size());
                dump.write(reinterpret_cast<const char*>(&nv), 4);
                dump.write(reinterpret_cast<const char*>(&r.hold.prop), sizeof(M34));
                dump.write(reinterpret_cast<const char*>(&r.grab), sizeof(M34));
                dump.write(reinterpret_cast<const char*>(r.seen.posed.data()), nv * 12);
            }
            else if (!r.made || in > 3.f * kMm || touch < 1 || r.seen.back > 0.01f || r.hold.turned > 75.f)
            {
                std::printf("  ^ BAD\n");
                ++bad;
            }
        }
    return bad ? 1 : 0;
}
