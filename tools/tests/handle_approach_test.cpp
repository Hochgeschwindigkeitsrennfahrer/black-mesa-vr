// The hand going into its pose near buttons, handles and rungs (src/vr_handle_approach.h).
// clang-cl /std:c++17 /DNOMINMAX /Isrc tools/tests/handle_approach_test.cpp
#include "vr_handle_approach.h"
#include <cstdio>

using namespace HandleApproach;
static int fails = 0;
static void Check(bool ok, const char* what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}

int main()
{
    Check(Share(10.f, kButton) == 1.f && Share(0.f, kButton) == 1.f && Share(18.f, kButton) == 0.f && Share(1e9f, kButton) == 0.f, "button: whole where it was before, none from the start");
    float step = 0.f, last = 0.f;
    bool rises = true;
    for (float d = 20.f; d >= 0.f; d -= 0.1f)
    {
        const float s = Share(d, kButton);
        step = std::max(step, s - last);
        rises = rises && s >= last;
        last = s;
    }
    Check(rises && step < 0.02f, "button: grows evenly as the hand comes nearer");
    // A hand reaching a lever at 1 m/s and leaving again, 90 fps, drawn twice per frame.
    float t = 1.f, was = 0.f, most = 0.f, top = 0.f;
    bool eyes = true;
    for (int f = 0; f < 180; ++f, t += 1.f / 90.f)
    {
        const float d = std::fabs(f - 60) * 39.37f / 90.f;
        g_Handle[0] = f < 90 ? Share(d, kHandle) : 0.f;
        const float l = Bend(0, t), r = Bend(0, t);
        eyes = eyes && l == r;
        most = std::max(most, std::fabs(l - was));
        top = std::max(top, l);
        was = l;
    }
    printf("     bend at most %.2f, %.3f a frame\n", top, most);
    Check(eyes, "both eyes the same");
    Check(top > 0.3f && top <= kBend, "handle: bends, never past the part");
    Check(most < 0.06f, "handle: no jump between frames");
    Check(was == 0.f, "handle: open again");
    Check(Bend(1, t) == 0.f, "the other hand is left alone");
    Check(Bent(0.9f, 0.7f, kBend) == 0.9f && Bent(0.f, 0.7f, kBend) > 0.3f, "a closed hand is never opened");
    return fails;
}
