// Host test: c++ -std=c++17 -I src tools/tests/screen_flicker_test.cpp -o /tmp/t && /tmp/t
#include "vr_screen_flicker.h"
#include <cmath>
#include <cstdio>

static int fails = 0;
static void Check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}
static bmvr::SineProxy Make(float period, float lo, float hi)
{
    bmvr::SineProxy p{};
    p.period.value = period;
    p.min.value = lo;
    p.max.value = hi;
    return p;
}
static bool Near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

int main()
{
    int var = 0;
    auto p = Make(0.01f, 0.85f, 1.f);
    Check(bmvr::SoftenSineProxy(p, 0.2f) && Near(p.min.value, 0.91f) && Near(p.max.value, 0.94f), "100 Hz: a fifth of the swing, same middle");
    p = Make(0.05f, 0.85f, 1.f);
    Check(bmvr::SoftenSineProxy(p, 0.f) && Near(p.min.value, 0.925f) && Near(p.max.value, 0.925f), "20 Hz at 0: steady");
    p = Make(0.01f, 0.85f, 1.f);
    Check(!bmvr::SoftenSineProxy(p, 1.f) && p.min.value == 0.85f && p.max.value == 1.f, "strength 1 = the game's own");
    p = Make(0.11f, 0.2f, 0.85f);
    Check(!bmvr::SoftenSineProxy(p, 0.2f) && p.min.value == 0.2f, "slow pulse untouched");
    p = Make(0.f, 0.f, 1.f);
    Check(!bmvr::SoftenSineProxy(p, 0.2f), "period 0 (the game uses 1 s) untouched");
    p = Make(0.05f, 0.f, 1.f);
    p.min.var = &var;
    Check(!bmvr::SoftenSineProxy(p, 0.2f), "swing driven by a material variable untouched");
    return fails != 0;
}
