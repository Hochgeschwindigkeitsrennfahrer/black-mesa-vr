// Host test for src/vr_arm_clip.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -Isrc tools/tests/arm_clip_test.cpp src/vr_arm_clip.cpp -o /tmp/act
//   /tmp/act BASE [CUFF] [--write OUTBASE]     (BASE.mdl, BASE.vvd, BASE.dx90.vtx: game data, never committed)
// Checks: every cut arm is closed, a refused model is untouched, Restore() gives the original bytes.
#include "vr_arm_clip.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

static std::vector<uint8_t> ReadAll(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static bool Dark(const char*, float uv[2]) { uv[0] = uv[1] = 0.f; return true; }

int main(int argc, char** argv)
{
    if (argc < 2)
        return std::fprintf(stderr, "usage: %s BASE [CUFF] [--write OUTBASE]\n", argv[0]), 2;
    const std::string base = argv[1];
    const float cuff = argc > 2 ? static_cast<float>(std::atof(argv[2])) : 1.7f;
    const auto mdl = ReadAll(base + ".mdl"), vvd0 = ReadAll(base + ".vvd"), vtx0 = ReadAll(base + ".dx90.vtx");
    if (mdl.size() < 500 || vvd0.size() < 64 || vtx0.size() < 36)
        return std::fprintf(stderr, "cannot read %s\n", base.c_str()), 2;
    auto vvd = vvd0, vtx = vtx0;
    bmvr::ArmClipUndo undo;
    const bmvr::ArmClipResult r = bmvr::ClipViewmodelArms(mdl.data(), vvd.data(), vtx.data(), cuff, undo, &Dark);
    std::printf("%s: arms %d dropped %d split %d unsplit %d uncapped %d %s\n    %s\n", base.c_str(), r.arms, r.dropped, r.split,
        r.unsplit, r.uncapped, r.why ? r.why : "", r.info.c_str());
    if (argc > 4 && !std::strcmp(argv[3], "--write"))
    {
        const std::string o = argv[4];
        std::ofstream(o + ".mdl", std::ios::binary).write(reinterpret_cast<const char*>(mdl.data()), static_cast<std::streamsize>(mdl.size()));
        std::ofstream(o + ".vvd", std::ios::binary).write(reinterpret_cast<const char*>(vvd.data()), static_cast<std::streamsize>(vvd.size()));
        std::ofstream(o + ".dx90.vtx", std::ios::binary).write(reinterpret_cast<const char*>(vtx.data()), static_cast<std::streamsize>(vtx.size()));
    }
    int failures = r.uncapped;
    if (r.arms ? vvd == vvd0 || vtx == vtx0 : vvd != vvd0 || vtx != vtx0)
        std::printf("FAIL buffers do not match the result\n"), ++failures;
    undo.Restore();
    if (vvd != vvd0 || vtx != vtx0)
        std::printf("FAIL Restore() differs\n"), ++failures;
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
