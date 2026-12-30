// g++ -std=c++17 -Isrc tools/tests/near_clip_test.cpp && ./a.out [v_gun.mdl v_gun.vvd]
#include "vr_near_clip.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static std::vector<uint8_t> Load(const char* p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}
int main(int argc, char** argv)
{
    using namespace NearClip;
    // In the picture: its depth. Beside the eye: how far beside. No jump at the edge of the picture.
    CHECK(ViewDepth(10, 3, -2, 1.2f, 1.2f) == 10);
    CHECK(ViewDepth(-5, 12, 0, 1.2f, 1.2f) == 10);
    CHECK(std::fabs(ViewDepth(10, 12.01f, 0, 1.2f, 1.2f) - ViewDepth(10, 11.99f, 0, 1.2f, 1.2f)) < 0.05f);
    // Far = max, near = min, only ever down on the way in, never past the thing (above the minimum), also with odd settings.
    for (float full : { 0.f, 4.f, 12.f, 30.f })
        for (float start : { 2.f, 14.f, 39.f })
        {
            float last = 1e9f;
            for (float d = 60; d > -5; d -= 0.05f)
            {
                const float n = Target(d, start, full, 1, 7);
                CHECK(n >= 1 && n <= 7 && n <= last + 1e-4f && n <= (std::max)(1.f, d) + 1e-4f);
                last = n;
            }
            CHECK(Target(60, start, full, 1, 7) == 7 && Target(-5, start, full, 1, 7) == 1);
        }
    CHECK(Target(60, 14, 4, 5, 3) == 5);   // min above max
    // Down at once, up in time, both ends reached, steps never above what is wanted.
    for (float step : { 0.f, 0.25f, 0.4f, 2.f })
    {
        CHECK(Follow(7, 1, 0.01f, 0.3f, step, 1, 7) == 1);
        float n = 1;
        for (int i = 0; i < 20; ++i)
            n = Follow(n, 7, 0.01f, 0.3f, step, 1, 7);
        CHECK(n > 4.5f && n < 5.5f);
        for (int i = 0; i < 20; ++i)
            n = Follow(n, 7, 0.01f, 0.3f, step, 1, 7);
        CHECK(n == 7);
        for (float t = 1; t <= 7; t += 0.03f)
            CHECK(Follow(7, t, 0.01f, 0.f, step, 1, 7) <= t + 0.002f);
    }
    CHECK(ArmBoneName("HEV_Forearm_R") && ArmBoneName("gman_arms_r") && !ArmBoneName("R_Wrist") && !ArmBoneName("bone_mag"));
    if (argc > 2)
    {
        const auto mdl = Load(argv[1]), vvd = Load(argv[2]);
        std::vector<Point> pts;
        CHECK(SamplePoints(mdl.data(), vvd.data(), 0, 1500, pts));
        std::printf("%s: %zu points\n", argv[1], pts.size());
    }
    std::puts("OK");
}
