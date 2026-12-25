// Host test for src/vr_yellow_tram_model.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -fsanitize=address,undefined -Isrc tools/tests/yellow_tram_model_test.cpp src/vr_yellow_tram_model.cpp -o /tmp/ytm
//   /tmp/ytm <dir with oar_tram.mdl, .vvd, .dx90.vtx from bms_models_dir.vpk (tools/vpk.py)>
#include "vr_yellow_tram_model.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

static int g_Fail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_Fail; } } while (0)
using Bytes = std::vector<uint8_t>;
static Bytes Read(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}
static int I(const uint8_t* p) { int v; std::memcpy(&v, p, 4); return v; }

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: %s <dir>\n", argv[0]); return 2; }
    const std::string base = std::string(argv[1]) + "/oar_tram";
    const Bytes mdl = Read(base + ".mdl"), raw = Read(base + ".vvd");
    if (mdl.size() < 400 || raw.size() < 64) { std::puts("FAIL: cannot read the model"); return 1; }
    // As the game's cache holds it: fixups applied (LOD 0 order).
    Bytes vvd = raw;
    size_t to = I(&raw[56]);
    for (int i = 0; i < I(&raw[48]); ++i)
    {
        const uint8_t* f = &raw[I(&raw[52]) + i * 12];
        std::memcpy(&vvd[to], &raw[I(&raw[56]) + I(f + 4) * 48], I(f + 8) * 48);
        to += I(f + 8) * 48;
    }
    // Model detail medium (r_rootlod 1): without the vertices only LOD 0 has, mesh offsets to match.
    Bytes vvd1 = raw, mdl1 = mdl;
    to = I(&raw[56]);
    for (int i = 0; i < I(&raw[48]); ++i)
        if (const uint8_t* f = &raw[I(&raw[52]) + i * 12]; I(f) >= 1)
        {
            std::memcpy(&vvd1[to], &raw[I(&raw[56]) + I(f + 4) * 48], I(f + 8) * 48);
            to += I(f + 8) * 48;
        }
    std::memcpy(&vvd1[16], &raw[20], 4);
    const int part = I(&mdl[236]), model = part + I(&mdl[part + 12]), meshes = model + I(&mdl[model + 76]);
    for (int k = 0, sum = 0; k < 4; ++k)
    {
        uint8_t* mesh = &mdl1[meshes + k * 116];
        std::memcpy(mesh + 8, mesh + 56, 4);
        std::memcpy(mesh + 12, &sum, 4);
        sum += I(mesh + 56);
    }
    CHECK(bmvr::IsStockYellowTram(mdl.data()));
    CHECK(!bmvr::IsStockYellowTram(nullptr));
    for (const char* ext : { ".dx90.vtx", ".dx80.vtx", ".sw.vtx" })
    {
        const Bytes vtx = Read(base + ext);
        if (vtx.empty()) { std::printf("FAIL: no %s\n", ext); return 1; }
        CHECK(vtx.size() == static_cast<size_t>(bmvr::kYellowTramVtxBytes));
        uint8_t hdr[bmvr::kYellowTramCopyBytes];
        Bytes out;
        const char* why = nullptr;
        const bool ok = bmvr::BuildYellowTram(mdl.data(), vvd.data(), vtx.data(), hdr, out, &why);
        if (!ok) { std::printf("FAIL: %s: %s\n", ext, why ? why : "?"); return 1; }
        {
            uint8_t hdr1[bmvr::kYellowTramCopyBytes];
            CHECK(bmvr::BuildYellowTram(mdl1.data(), vvd1.data(), vtx.data(), hdr1, out, &why));
        }
        CHECK(I(hdr + 156) == 2 && !(I(hdr + 152) & 0x10));
        for (int b = 0; b < 2; ++b)
        {
            const uint8_t* bone = hdr + I(hdr + 160) + b * 216;
            CHECK(!std::strcmp(reinterpret_cast<const char*>(bone + I(bone)), "static_prop"));
            CHECK(I(bone + 4) == b - 1);
        }
        CHECK(!bmvr::IsStockYellowTram(hdr));   // the copy is never copied again
        Bytes bad = vtx;
        bad[16] ^= 1;
        CHECK(!bmvr::BuildYellowTram(mdl.data(), vvd.data(), bad.data(), hdr, out, &why) && why);
        // Not sorted by its fixups: the lever is somewhere else.
        CHECK(!bmvr::BuildYellowTram(mdl.data(), raw.data(), vtx.data(), hdr, out, &why) && why);
    }
    // Bones: at rest both the same; tipped, the pivot stays and the top goes to the front (-y).
    const float body[3][4] = { { 0, -1, 0, 100 }, { 1, 0, 0, 200 }, { 0, 0, 1, 300 } };
    float m[2][3][4];
    bmvr::YellowTramBones(body, 0.f, m);
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) CHECK(std::fabs(m[1][r][c] - body[r][c]) < 1e-4f);
    bmvr::YellowTramBones(body, 22.f, m);
    const auto pt = [](const float (&b)[3][4], float x, float y, float z, int r) { return b[r][0] * x + b[r][1] * y + b[r][2] * z + b[r][3]; };
    const float* pv = bmvr::kYellowLeverPivot;
    for (int r = 0; r < 3; ++r) CHECK(std::fabs(pt(m[1], pv[0], pv[1], pv[2], r) - pt(m[0], pv[0], pv[1], pv[2], r)) < 1e-3f);
    const float arm = 15.15f;
    CHECK(std::fabs(pt(m[1], pv[0], pv[1], pv[2] + arm, 0) - pt(m[0], pv[0], pv[1] - arm * std::sin(22.f / 57.29578f), pv[2], 0)) < 1e-3f);
    CHECK(pt(m[1], pv[0], pv[1], pv[2] + arm, 2) < pt(m[0], pv[0], pv[1], pv[2] + arm, 2));
    std::puts(g_Fail ? "FAILED" : "ok");
    return g_Fail != 0;
}
