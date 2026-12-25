// Host test for src/vr_shotgun_bolt_patch.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -Isrc tools/tests/shotgun_bolt_patch_test.cpp src/vr_shotgun_bolt_patch.cpp -o /tmp/sbp
//   /tmp/sbp DIR/v_shotgun.mdl DIR/v_shotgun.dx90.vtx [--write OUT.vtx]
// Files: the stock Black Mesa models (tools/vpk.py from bms_models_dir.vpk; game data, never committed).
// Checks the model is recognised, the patch moves exactly the listed vertices (one byte each, nothing
// else), a second pass reports "already patched", and a damaged copy is refused.
#include "vr_shotgun_bolt_patch.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static std::vector<uint8_t> ReadAll(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s v_shotgun.mdl v_shotgun.dx90.vtx [--write OUT]\n", argv[0]);
        return 2;
    }
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };
    const std::vector<uint8_t> mdl = ReadAll(argv[1]);
    const std::vector<uint8_t> vtx0 = ReadAll(argv[2]);
    expect(mdl.size() > 0x200 && vtx0.size() > 0x200, "files read");
    if (failures)
        return 1;
    expect(bmvr::IsStockBmShotgun(mdl.data()), "stock v_shotgun recognised");

    std::vector<uint8_t> vtx = vtx0;
    bmvr::ShotgunBoltVtx loc = bmvr::LocateShotgunBoltVtx(vtx.data());
    if (loc.why)
        std::printf("     why: %s\n", loc.why);
    expect(loc.verts && !loc.alreadyPatched, "layout accepted");
    const int n = bmvr::ApplyShotgunBoltVtx(loc);
    expect(n == bmvr::kShotgunBoltVertCount, "305 vertices moved");
    int changed = 0;
    for (size_t i = 0; i < vtx.size(); ++i)
        changed += vtx[i] != vtx0[i];
    expect(changed == bmvr::kShotgunBoltVertCount, "exactly 305 bytes changed");

    const bmvr::ShotgunBoltVtx again = bmvr::LocateShotgunBoltVtx(vtx.data());
    expect(again.verts && again.alreadyPatched && bmvr::ApplyShotgunBoltVtx(again) == 0, "second pass: already patched");

    std::vector<uint8_t> bad = vtx0;
    bad[16] ^= 1;   // checksum
    expect(!bmvr::LocateShotgunBoltVtx(bad.data()).verts, "wrong checksum refused");
    std::vector<uint8_t> mdlBad = mdl;
    mdlBad[12] = 'x';
    expect(!bmvr::IsStockBmShotgun(mdlBad.data()), "other model name refused");

    for (int i = 3; i + 1 < argc; ++i)
    {
        if (std::strcmp(argv[i], "--write") == 0)
        {
            std::ofstream o(argv[i + 1], std::ios::binary);
            o.write(reinterpret_cast<const char*>(vtx.data()), static_cast<std::streamsize>(vtx.size()));
        }
    }
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
