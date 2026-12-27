// HandGlide: a hand that slides, stops or moves freely shows at once; a shaking or jumping one is eased.
// clang++ -std=c++17 -Isrc -Isrc/sdk tools/tests/hand_glide_test.cpp -o hand_glide_test && ./hand_glide_test
#include "vr_hand_glide.h"
#include <cstdio>
#include <functional>

static int g_bad = 0;
static void Check(const char* what, float got, float least, float most)
{
    const bool ok = got >= least && got <= most;
    g_bad += !ok;
    std::printf("%s %-62s %.3f (%.3f to %.3f)\n", ok ? "ok  " : "FAIL", what, got, least, most);
}

int main()
{
    constexpr float kDt = 1.f / 90.f, kScale = 39.37f;
    using Path = std::function<Vector(int)>;
    // Largest distance drawn / colliding hand, and largest step of the drawn hand, frames 10 to n.
    const auto run = [&](const Path& hand, const Path& ctrl, int n, float& off, float& step) {
        HandGlide g;
        Vector was{};
        off = step = 0.f;
        for (int i = 0; i < n; ++i)
        {
            const Vector d = g.Step(hand(i), ctrl(i), kDt, kScale);
            if (i >= 10)
            {
                off = std::max(off, (d - hand(i)).Length());
                step = std::max(step, (d - was).Length());
            }
            was = d;
        }
        return (was - hand(n - 1)).Length();
    };
    float off, step;
    const Path free = [](int i) { return Vector(i * 0.9f, std::sin(i * 0.2f) * 8.f, i * 0.3f); };
    run(free, free, 200, off, step);
    Check("free, fast: behind", off, 0.f, 0.01f);
    // Down into a table and along it.
    const Path into = [](int i) { return Vector(i * 0.4f, 0.f, 10.f - i * 0.2f); };
    const Path onTable = [&](int i) { Vector v = into(i); v.z = std::max(v.z, 0.f); return v; };
    run(onTable, into, 150, off, step);
    Check("into a table and along it: behind", off, 0.f, 0.02f);
    // Round a body (a ball), pushing in.
    const Path round = [](int i) { return Vector(-12.f + i * 0.2f, 0.f, 3.f); };
    const Path onBall = [&](int i) { Vector v = round(i); const float l = v.Length(); return l < 8.f ? v * (8.f / l) : v; };
    run(onBall, round, 120, off, step);
    Check("over a round body: behind", off, 0.f, 1.5f);
    // Between two places every other frame, the controller at rest / moving.
    const Path rest = [](int) { return Vector(0.f, 0.f, 0.f); };
    run([](int i) { return Vector(i & 1 ? 2.f : 0.f, 0.f, 5.f); }, rest, 200, off, step);
    Check("shaking 2 u, controller at rest: step", step, 0.f, 0.4f);
    const Path slow = [](int i) { return Vector(0.f, i * 0.2f, 0.f); };
    run([&](int i) { return slow(i) + Vector(i & 1 ? 2.f : 0.f, 0.f, 5.f); }, slow, 200, off, step);
    Check("shaking 2 u, sliding 0.2 u a frame: step", step, 0.f, 0.6f);
    // A jump of 15 u back to the controller.
    const float left = run([](int i) { return Vector(0.f, 0.f, i < 20 ? 15.f : 0.f); }, rest, 80, off, step);
    Check("jump of 15 u: step", step, 0.5f, 1.2f);
    Check("jump of 15 u: left after 0.65 s", left, 0.f, 0.1f);
    // At rest, the other hand's gun pushes it along at 60 u/s: with the gun at once, without it eased (it sank in 3 u).
    const auto pushed = [&](bool told) {
        HandGlide g;
        float most = 0.f;
        for (int i = 0; i < 40; ++i)
        {
            const float x = std::max(0, i - 10) / 1.5f;
            const Vector d = g.Step(Vector(x, 0.f, 0.f), Vector{}, kDt, kScale, told && i > 10 ? Vector(1.f / 1.5f, 0.f, 0.f) : Vector{});
            most = std::max(most, (d - Vector(x, 0.f, 0.f)).Length());
        }
        return most;
    };
    Check("pushed by the gun: behind", pushed(true), 0.f, 0.01f);
    Check("pushed by something else: behind", pushed(false), 1.f, 4.f);
    // The gun goes by, the hand jumps the other way: still eased.
    {
        HandGlide g;
        g.Step(Vector{}, Vector{}, kDt, kScale);
        Check("jump against the gun's way: step", g.Step(Vector(-15.f, 0.f, 0.f), Vector{}, kDt, kScale, Vector(1.f, 0.f, 0.f)).Length(), 0.5f, 1.2f);
    }
    // Teleport.
    const Path tele = [](int i) { return Vector(i < 20 ? 0.f : 5000.f, 0.f, 0.f); };
    run(tele, tele, 40, off, step);
    Check("teleport: behind", off, 0.f, 0.01f);
    std::printf(g_bad ? "%d FAILED\n" : "all ok\n", g_bad);
    return g_bad != 0;
}
