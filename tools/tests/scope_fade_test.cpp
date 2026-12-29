// g++ -std=c++17 -Isrc tools/tests/scope_fade_test.cpp && ./a.out
#include "vr_scope_fade.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace ScopeFade;
static float At(float deg) { return Angle(std::cos(deg / 57.29578f)); }
static int Drawn(float shown, unsigned setting, int frames)
{
    unsigned since = 0; int n = 0;
    for (int i = 0; i < frames; ++i) n += Due(since, Every(shown, setting));
    return n;
}
int main()
{
    CHECK(At(0.f) == 1.f && At(19.9f) == 1.f);
    CHECK(At(35.1f) == 0.f && At(90.f) == 0.f && At(180.f) == 0.f);
    CHECK(Angle(1.0001f) == 1.f && Angle(-1.0001f) == 0.f);   // rounding
    for (float d = 0.f; d < 60.f; d += 0.5f) { CHECK(At(d + 0.5f) <= At(d)); CHECK(At(d) - At(d + 0.5f) < 0.06f); }   // no pop
    CHECK(Drawn(1.f, 1, 90) == 90 && Drawn(0.3f, 1, 90) == 90);
    CHECK(Drawn(0.2f, 1, 90) == 45 && Drawn(0.05f, 1, 90) == 30);
    CHECK(Drawn(1.f, 4, 90) == 23 && Drawn(0.05f, 4, 90) == 23);   // the row asks for fewer: that counts
    unsigned since = 0; CHECK(Due(since, 3)); CHECK(!Due(since, 3)); CHECK(Due(since, 1));   // brought up to the eye: at once
    std::printf("scope fade: ok\n");
}
