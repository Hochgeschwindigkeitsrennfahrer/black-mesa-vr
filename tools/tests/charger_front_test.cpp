// ChargerFront: where a hand is held at the health and HEV chargers' visible front.
// clang++ -std=c++17 -fms-extensions -Isrc -Isrc/sdk tools/tests/charger_front_test.cpp -o charger_front_test && ./charger_front_test
#include "vr_charger_front.h"
#include <cstdio>

static int g_bad = 0;
static void Check(const char* what, float got, float want)
{
    const bool ok = std::fabs(got - want) < 0.06f;
    g_bad += !ok;
    std::printf("%s %-58s %.2f (%.2f)\n", ok ? "ok  " : "FAIL", what, got, want);
}

int main()
{
    using namespace ChargerFront;
    // Facing world -x, as the one in bm_c1a1b at (640, 1173, 514): out of the wall = -r.
    Frame c{ Vector(640.f, 1173.f, 514.f), Vector(0.f, 1.f, 0.f), Vector(1.f, 0.f, 0.f), Vector(0.f, 0.f, 1.f), false };
    const auto at = [&](float x, float y, float z) { return c.origin + c.f * x - c.r * y + c.u * z; };
    Check("health: a point on the wall, lower half", Behind(c, at(0, 0, -5), 0), 4.2f);
    Check("health: just on the panel", Behind(c, at(0, 4.2f, -5), 0), 0.f);
    Check("health: a ball on the panel is its radius in", Behind(c, at(0, 4.2f, -5), 0.7f), 0.7f);
    Check("health: moved out by that, free", Behind(c, at(0, 4.9f, -5), 0.7f), 0.f);
    Check("health: in front of it: not in it", std::min(0.f, Behind(c, at(0, 9, 0), 0)) < 0 ? 1.f : 0.f, 1.f);
    Check("beside the panel: nothing", Behind(c, at(14, 0, 0), 0) < -1000 ? 1.f : 0.f, 1.f);
    Check("above the panel: nothing", Behind(c, at(0, 0, 20), 0) < -1000 ? 1.f : 0.f, 1.f);
    c.hev = true;
    // The arm and tubes stand out on the side of +x, the other half is low (mesh y < 0 = entity x > 0).
    Check("HEV: the tubes stand out", Behind(c, at(5, 0, 1), 0), 8.3f);
    Check("HEV: the other half is low", Behind(c, at(-5, 0, 6), 0), 3.4f);
    std::printf(g_bad ? "%d FAILED\n" : "all ok\n", g_bad);
    return g_bad != 0;
}
