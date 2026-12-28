// The hand going into its pose near push buttons (src/vr_handle_approach.h).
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
    return fails;
}
