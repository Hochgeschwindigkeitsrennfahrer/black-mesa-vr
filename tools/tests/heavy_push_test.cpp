// HeavyPush: a hand at a prop for both hands. Touching does nothing, leaning on it moves it slowly, a shove knocks it.
// clang++ -std=c++17 -Isrc tools/tests/heavy_push_test.cpp -o heavy_push_test && ./heavy_push_test
#include "vr_heavy_push.h"
#include <cstdio>

static int g_bad = 0;
static void Check(const char* what, float got, float least, float most)
{
    const bool ok = got >= least && got <= most;
    g_bad += !ok;
    std::printf("%s %-56s %.1f (%.1f to %.1f)\n", ok ? "ok  " : "FAIL", what, got, least, most);
}

// The hand moves at `speed` for `sec` from the surface into a box on a floor that slows it by 0.6 g: how far it went (u).
static float Way(float kg, float speed, float sec, float most, float& top)
{
    constexpr float kDt = 1.f / 90.f;
    float hand = 0.f, box = 0.f, v = 0.f;
    top = 0.f;
    for (int i = 0; i < 270; ++i)
    {
        const bool moving = i * kDt < sec && hand < most;
        hand += moving ? speed * kDt : 0.f;
        bool knock = false;
        const float depth = std::max(0.f, hand - box);
        if (hand >= box)
            v += HeavyPush::Gain(kg, depth, moving ? speed : 0.f, v, i == 0, kDt, knock);
        v = std::max(0.f, v - 0.6f * 386.f * kDt);
        box += v * kDt;
        top = std::max(top, v);
    }
    return box;
}

int main()
{
    float top;
    for (float kg : { 3.f, 25.f })
    {
        std::printf("a box of %.0f kg in the map\n", kg);
        Check("hand resting 2.5 u in: moved", Way(kg, 25.f, 0.1f, 2.5f, top), 0.f, 0.f);
        Check("brushed at 25 u/s, 2.9 u in: moved", Way(kg, 25.f, 1.f, 2.9f, top), 0.f, 0.1f);
        // It trails the hand by kFirmDepth, then slides on by v^2 / (2 * 0.6 g) at most.
        Check("pushed 12 u at 30 u/s: moved", Way(kg, 30.f, 3.f, 12.f, top), 6.f, 12.f - 3.f + 2.f);
        Check("... fastest", top, 1.f, 60.f);
        Check("pushed 30 u at 60 u/s: moved", Way(kg, 60.f, 3.f, 30.f, top), 20.f, 30.f - 3.f + 8.f);
        Check("shoved at 200 u/s for 0.1 s: fastest", (Way(kg, 200.f, 0.1f, 20.f, top), top), 20.f, 100.f);
    }
    std::printf(g_bad ? "%d FAILED\n" : "all ok\n", g_bad);
    return g_bad != 0;
}
