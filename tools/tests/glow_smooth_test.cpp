// Host test: g++ -std=c++17 -I src tools/tests/glow_smooth_test.cpp -o /tmp/t && /tmp/t
#include "vr_glow_smooth.h"
#include <cstdio>
static int bad = 0;
static void check(bool ok, const char* what, double v) { std::printf("%s %s (%.3f)\n", ok ? "ok  " : "FAIL", what, v); bad += !ok; }
int main()
{
    using namespace bmvr;
    const double tau = 150.0, hide = 20.0, frame = 9.0;
    for (int seer = 0; seer < 2; ++seer)
    {
        GlowSmoothState st; bool fresh = true; double t = 1000.0; float shown = 0.f, blind = 0.f;
        auto run = [&](double ms, float r0, float r1) {
            for (const double end = t + ms; t < end; t += frame) {
                const float a = GlowSmoothStep(st, fresh, 0, r0, t, tau, hide); fresh = false;
                const float b = GlowSmoothStep(st, fresh, 1, r1, t + 0.5, tau, hide);
                shown = seer ? b : a; blind = seer ? a : b;
            } };
        const float r0 = seer ? 0.f : 1.f, r1 = seer ? 1.f : 0.f;
        run(300, 0.f, 0.f); check(shown == 0.f, "hidden in both: dark", shown);
        run(600, r0, r1); check(shown > 0.95f, "one eye sees it: lit within 0.6 s", shown);
        check(blind == 0.f, "other eye stays dark", blind);
        t += 250.0; run(frame, r0, r1); check(shown > 0.95f, "250 ms hitch: stays lit", shown);
        t += 900.0; run(frame, r0, r1); check(shown > 0.95f, "900 ms hitch: stays lit", shown);
        check(blind == 0.f, "900 ms hitch: no flash in the other eye", blind);
        run(300, 1.f, 1.f); check(shown > 0.95f && blind > 0.95f, "both see it: both lit", blind);
        t += 250.0; run(frame, 1.f, 1.f); check(shown > 0.95f && blind > 0.95f, "hitch, both: lit", blind);
        t += 900.0; run(frame, 1.f, 1.f); check(shown > 0.95f && blind > 0.95f, "900 ms hitch, both: lit", blind);
        run(100, 0.f, 0.f); check(shown == 0.f && blind == 0.f, "behind a wall: dark within 0.1 s", shown);
        run(150, 1.f, 1.f); check(shown > 0.4f && shown < 0.9f, "back again: fades in, no pop", shown);
        run(600, 0.4f, 0.8f); check(std::fabs(shown - blind) < 0.01f && std::fabs(shown - 0.6f) < 0.03f, "eyes averaged", shown);
    }
    // The old step (GlowFadeMode 0) still shows what the new one fixed.
    {
        GlowSmoothState st; bool fresh = true; double t = 1000.0; float shown = 0.f;
        auto run = [&](double ms, float r0, float r1) {
            for (const double end = t + ms; t < end; t += frame) {
                GlowSmoothStepOld(st, fresh, 0, r0, t, tau, hide); fresh = false;
                shown = GlowSmoothStepOld(st, fresh, 1, r1, t + 0.5, tau, hide);
            } };
        run(300, 0.f, 0.f); run(600, 0.f, 1.f); check(shown < 0.5f, "old: one eye sees it, still dim after 0.6 s", shown);
        run(600, 1.f, 1.f); check(shown > 0.95f, "old: both see it, lit", shown);
        run(300, 0.f, 1.f); t += 250.0; run(300, 0.f, 1.f); check(shown < 0.5f, "old: one eye, dim after a 250 ms hitch", shown);
    }
    std::printf(bad ? "%d FAILED\n" : "all ok\n", bad); return bad != 0;
}
