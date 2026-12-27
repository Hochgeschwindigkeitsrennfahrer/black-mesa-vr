// MenuPointerClock: an even sweep stays even when frames find an old pose or two new ones.
// clang++ -std=c++17 -Isrc tools/tests/menu_pointer_test.cpp -o menu_pointer_test && ./menu_pointer_test
#include "vr_menu_pointer.h"
#include <cstdio>
#include <random>

int main()
{
    bool bad = false;
    for (int fps : { 90, 45, 280 })
    {
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> late(-0.45f, 0.45f);
        MenuPointerClock c;
        const double period = 1.0 / 90;
        double was = 0.0;
        float x0 = 0.f, raw0 = 0.f, most = 0.f, least = 1e9f, rawMost = 0.f, rawLeast = 1e9f;
        for (int i = 0; i < fps * 10; ++i)
        {
            const double now = 1.0 + (i + late(rng)) / fps;
            const double t = std::floor(now / period) * period;
            float x = static_cast<float>(t * 900.0), y = 0.f;   // 10 px a headset frame
            const float raw = x;
            c.Step(static_cast<int64_t>(t * 1e9), x, y, i ? static_cast<float>(now - was) : 0.f, 90.f);
            was = now;
            if (i > fps)
            {
                most = std::max(most, x - x0); least = std::min(least, x - x0);
                rawMost = std::max(rawMost, raw - raw0); rawLeast = std::min(rawLeast, raw - raw0);
            }
            x0 = x;
            raw0 = raw;
        }
        const float even = 900.f / fps;
        const bool ok = fps == 280 ? least >= 0.f && most < 3.f * even : least > 0.6f * even && most < 1.4f * even;
        bad |= !ok;
        std::printf("%s %3d fps: %.1f px a frame is even; before %.1f to %.1f, now %.1f to %.1f\n", ok ? "ok  " : "FAIL", fps, even,
            rawLeast, rawMost, least, most);
    }
    return bad;
}
