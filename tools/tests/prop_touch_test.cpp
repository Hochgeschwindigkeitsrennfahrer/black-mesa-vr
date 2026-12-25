// Two held props against each other, by itself (no game): src/vr_prop_touch.cpp on the arms of src/vr_prop_weight.cpp.
//   g++ -std=c++17 -O2 -Isrc tools/tests/prop_touch_test.cpp src/vr_prop_touch.cpp src/vr_prop_weight.cpp src/vr_prop_grip.cpp -o /tmp/ptt && /tmp/ptt [MESHES.bin]
// MESHES.bin (as tools/tests/prop_grip_test.cpp --props reads it): real props as well.
#include "vr_prop_touch.h"
#include "vr_prop_weight.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>

using namespace FingerFit;
using namespace PropTouch;

static int g_Bad = 0;
static void Check(bool ok, const std::string& what, float v)
{
    std::printf("%-78s %8.2f %s\n", what.c_str(), v, ok ? "ok" : "BAD");
    g_Bad += ok ? 0 : 1;
}
using One = std::shared_ptr<const Solid>;
static M34 Place(V3 p) { M34 m; m.Move(p); return m; }

struct Arm
{
    One solid;
    M34 hold;
    PropWeight::Load load;
    PropWeight::Swing swing;
    M34 at;
    Arm(One s, float kg, V3 where) : solid(s)
    {
        hold = Place(s->mid * -1.f);   // held at its middle
        load.kg = kg;
        load.size = s->mirrored ? s->mesh->hi - s->mesh->lo : s->mesh->hi - s->mesh->lo;
        at = Place(where);
        swing.Reset(at);
    }
    Body Step(const M34& want, float dt)
    {
        Body b;
        b.solid = solid.get();
        b.hold = hold;
        b.kg = load.kg;
        b.inertia = PropWeight::Inertia(load);
        b.from = swing.Now();
        b.to = swing.Step(want, load, dt);
        return b;
    }
};
struct Seen { float off[2]{}, jitter = 0.f, worstMs = 0.f, meanMs = 0.f; bool met = false, in = false, through = false; };

// The left one stays at 0, the right one comes from `start` along x to `end` at `speed` u/s and stays there for a second.
static Seen Run(One l, float lkg, One r, float rkg, float start, float end, float speed, float dt, V3 aside = {})
{
    Arm a(l, lkg, {}), b(r, rkg, V3{ start, 0.f, 0.f } + aside);
    Seen s;
    float x = start;
    double sum = 0.0;
    int n = 0;
    V3 last[2];
    for (float t = 0.f; t < std::fabs(end - start) / speed + 1.f; t += dt)
    {
        const float left = end - x;
        x += std::clamp(left, -speed * dt, speed * dt);
        Body p = a.Step(Place({}), dt), q = b.Step(Place(V3{ x, 0.f, 0.f } + aside), dt);
        const auto t0 = std::chrono::steady_clock::now();
        const Met m = Meet(p, q);
        const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
        s.worstMs = std::max(s.worstMs, ms);
        sum += ms;
        ++n;
        s.met |= m.on;
        s.in |= m.in;
        if (m.on)
        {
            a.swing.Pushed(p.to, dt);
            b.swing.Pushed(q.to, dt);
        }
        const V3 now[2] = { p.to.Origin(), q.to.Origin() };
        if (std::fabs(left) < 1e-3f && t > std::fabs(end - start) / speed + 0.7f)
            s.jitter = std::max(s.jitter, std::max(Len(now[0] - last[0]), Len(now[1] - last[1])));
        last[0] = now[0];
        last[1] = now[1];
        s.off[0] = now[0].x;
        s.off[1] = now[1].x - x;
        s.through |= Dot(now[1] - now[0], V3{ start, 0.f, 0.f }) < 0.f;
    }
    s.meanMs = static_cast<float>(sum / n);
    return s;
}

int main(int argc, char** argv)
{
    const One can = MakeBox({}, { 2.6f, 2.6f, 4.8f }), box = MakeBox({ 1.f, 2.f, 6.f }, { 16.f, 12.f, 12.f }), board = MakeBox({}, { 0.4f, 9.f, 12.f });
    for (const float hz : { 72.f, 90.f, 120.f })
    {
        const std::string at = " @" + std::to_string(static_cast<int>(hz));
        const float dt = 1.f / hz;
        Seen s = Run(can, 0.4f, can, 0.4f, 12.f, 6.f, 60.f, dt);
        Check(!s.met && std::fabs(s.off[0]) < 0.05f, "two cans apart: nothing happens" + at, s.off[0]);
        s = Run(can, 0.4f, can, 0.4f, 12.f, 0.6f, 60.f, dt);   // 2 u into each other (and 0.1 between)
        Check(s.met && !s.through && std::fabs(s.off[0] + s.off[1]) < 0.15f && std::fabs(s.off[1] - s.off[0] - 2.1f) < 0.2f, "two cans held 2 u into each other: both give way alike" + at, s.off[1]);
        Check(s.jitter < 0.03f, "  and lie still (u a frame)" + at, s.jitter);
        s = Run(can, 0.4f, can, 0.4f, 14.f, 1.f, 400.f, dt);
        Check(s.met && !s.through, "a can swung at a can at 10 m/s does not go through" + at, s.off[1]);
        s = Run(board, 0.3f, board, 0.3f, 14.f, -0.5f, 300.f, dt);
        Check(s.met && !s.through, "thin board against thin board at 7.5 m/s" + at, s.off[1]);
        s = Run(box, 6.f, can, 0.3f, 24.f, 8.f, 80.f, dt);
        Check(s.met && !s.through && s.off[1] > 0.3f, "a can pushed into a 6 kg box" + at, s.off[1]);
        Check(s.jitter < 0.05f, "  and lies still" + at, s.jitter);
        s = Run(can, 0.4f, box, 6.f, 20.f, 9.f, 150.f, dt);
        Check(s.met && std::fabs(s.off[0]) < 9.f && s.jitter < 0.05f, "a 6 kg box swung into a can" + at, s.off[0]);
    }
    if (argc > 1)
    {
        struct M { std::string name; One s; };
        std::vector<M> all;
        std::ifstream in(argv[1], std::ios::binary);
        int n = 0;
        in.read(reinterpret_cast<char*>(&n), 4);
        for (int i = 0; i < n && in; ++i)
        {
            int s[3];
            in.read(reinterpret_cast<char*>(s), 12);
            std::string name(s[0], 0);
            std::vector<V3> v(s[1]);
            std::vector<int> t(s[2] * 3);
            in.read(&name[0], s[0]);
            in.read(reinterpret_cast<char*>(v.data()), s[1] * 12);
            in.read(reinterpret_cast<char*>(t.data()), s[2] * 12);
            for (const char* want : { "coffeemug01a", "popcan01a", "flare.mdl", "clipboard", "cardboardbox06", "trafficcone", "chair" })
                if (name.find(want) != std::string::npos)
                {
                    auto m = std::make_shared<PropGrip::Mesh>();
                    m->Build(v, t);
                    const auto t0 = std::chrono::steady_clock::now();
                    const One o = MakeSolid(m, all.size() % 2 == 1);
                    if (o && all.size() < 14 && o->radius < 40.f)
                    {
                        std::printf("%s: %zu triangles, %zu points, radius %.1f, made in %.1f ms\n", name.c_str(), m->Triangles(), o->points.size(), o->radius,
                            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count());
                        all.push_back({ name.substr(name.rfind('/') + 1), o });
                    }
                    break;
                }
        }
        for (size_t i = 0; i < all.size(); ++i)
            for (size_t j = i; j < all.size(); ++j)
            {
                const float r = all[i].s->radius + all[j].s->radius;
                const Seen s = Run(all[i].s, 1.f, all[j].s, 1.f, r + 4.f, std::max(r * 0.35f, 1.f), 100.f, 1.f / 90.f);
                Check(!s.in && s.jitter < 0.08f && s.meanMs < 2.f, all[i].name + " + " + all[j].name + (s.met ? "" : " (did not meet)") + " jitter " + std::to_string(s.jitter).substr(0, 5)
                    + " mean ms " + std::to_string(s.meanMs).substr(0, 5) + " worst", s.worstMs);
            }
    }
    std::printf(g_Bad ? "%d BAD\n" : "all ok\n", g_Bad);
    return g_Bad ? 1 : 0;
}
