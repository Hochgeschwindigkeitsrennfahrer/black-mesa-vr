// The dropped MP5's magazine on its own bone (src/vr_w_mp5_mag.h). Needs w_mp5.mdl and its .vtx files out of bms_models:
//   g++ -std=c++17 -O1 -fsanitize=address,undefined -Isrc tools/tests/w_mp5_mag_test.cpp -o /tmp/wmp5
//   /tmp/wmp5 w_mp5.mdl w_mp5.dx90.vtx w_mp5.dx80.vtx
#include "vr_w_mp5_mag.h"
#include <cmath>
#include <cstdio>
#include <fstream>
using namespace bmvr::wmp5;
static std::vector<uint8_t> Read(const char* p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}
int main(int argc, char** argv)
{
    int bad = argc < 3;
    auto check = [&](bool ok, const char* what) { std::printf("%s %s\n", ok ? "ok  " : "BAD ", what); bad += !ok; };
    auto mdl = Read(argv[1]);
    const auto was = mdl;
    MarkMagBone(mdl.data());
    int changed = 0;
    for (size_t i = 0; i < mdl.size(); ++i)
        changed += mdl[i] != was[i];
    check(changed == 2, "marked in both bone tables");
    check(IsStock(mdl.data()), "stock model");
    for (int a = 2; a < argc; ++a)
    {
        const auto vtx = Read(argv[a]);
        std::vector<uint8_t> out;
        check(Split(vtx.data(), out), argv[a]);
        if (out.empty())
            continue;
        const int m = I32(out.data() + 24), list = 98 + I32(out.data() + 98 + 23);
        check(m + 8 <= static_cast<int>(out.size()) && std::memcmp(out.data() + m, vtx.data() + m, 8) == 0, "material list kept");
        check(list >= m + 8 && list + 16 == static_cast<int>(out.size()) && I32(out.data() + 98 + 19) == 2
            && I32(out.data() + list + 4) == kGunBone && I32(out.data() + list + 12) == kMagBone, "bone list");
    }
    // Turning point and size of a vertex of the magazine: the same place through either bone.
    Mat fix, own, game[kBones] = {}, o[kBones];
    check(MagInGun(mdl.data(), fix, own), "poseToBone");
    const float c = std::cos(.7f), s = std::sin(.7f);
    const Mat g = { { c, -s, 0, 100 }, { s, c, 0, -50 }, { 0, 0, 1, 20 } };
    std::memcpy(game[kGunBone], g, sizeof(g));
    Bones(game, fix, false, o);
    Mat p1, p3, w1, w3;
    const int at = I32(mdl.data() + 160);
    std::memcpy(p1, mdl.data() + at + 216 + 96, 48);
    std::memcpy(p3, mdl.data() + at + 3 * 216 + 96, 48);
    Mul(o[kGunBone], p1, w1);
    Mul(o[kMagBone], p3, w3);
    float d = 0.f;
    for (int i = 0; i < 12; ++i)
        d = std::fmax(d, std::fabs(w1[i / 4][i % 4] - w3[i / 4][i % 4]));
    std::printf("off by %.5f\n", d);
    check(d < 0.01f, "in the gun as stock");
    return bad != 0;
}
