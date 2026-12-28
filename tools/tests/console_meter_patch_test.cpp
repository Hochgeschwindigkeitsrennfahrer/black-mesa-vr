// Host test for src/vr_console_meter_patch.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -Isrc tools/tests/console_meter_patch_test.cpp src/vr_console_meter_patch.cpp -o /tmp/cmp
//   /tmp/cmp <dir with console01{a,b,c}, post_board .mdl + .vvd from bms_models_dir.vpk (tools/vpk.py)>
#include "vr_console_meter_patch.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static int g_Fail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_Fail; } } while (0)

static std::vector<uint8_t> Read(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: %s <dir>\n", argv[0]); return 2; }
    for (const char* n : { "console01a", "console01b", "console01c" })
    {
        auto mdl = Read(std::string(argv[1]) + "/" + n + ".mdl"), vvd = Read(std::string(argv[1]) + "/" + n + ".vvd");
        if (mdl.size() < 256 || vvd.size() < 64) { std::printf("FAIL: cannot read %s\n", n); return 1; }
        CHECK(bmvr::IsStockLabConsole(mdl.data()));
        uint8_t* x[bmvr::kConsoleMeterVerts]{};
        const char* why = nullptr;
        CHECK(bmvr::LocateConsoleMeters(mdl.data(), vvd.data(), x, &why));
        const auto stock = vvd;
        const float nx = bmvr::ConsoleMeterX();
        for (uint8_t* p : x) { CHECK(p); if (p) std::memcpy(p, &nx, 4); }
        int changed = 0;
        for (size_t i = 0; i < vvd.size(); i += 4) changed += std::memcmp(&vvd[i], &stock[i], 4) != 0;
        CHECK(changed == bmvr::kConsoleMeterVerts);
        CHECK(!bmvr::LocateConsoleMeters(mdl.data(), vvd.data(), x, &why) && why);   // moved already: refused
        auto other = mdl; other[8] ^= 1;
        CHECK(!bmvr::IsStockLabConsole(other.data()));
        auto bad = stock; bad[8] ^= 1;
        CHECK(!bmvr::LocateConsoleMeters(mdl.data(), bad.data(), x, &why));
    }
    {
        auto mdl = Read(std::string(argv[1]) + "/post_board.mdl"), vvd = Read(std::string(argv[1]) + "/post_board.vvd");
        if (mdl.size() < 256 || vvd.size() < 64) { std::printf("FAIL: cannot read post_board\n"); return 1; }
        CHECK(bmvr::IsStockPinBoard(mdl.data()) && !bmvr::IsStockLabConsole(mdl.data()));
        uint8_t* x[bmvr::kPinBoardVerts]{};
        const char* why = nullptr;
        const int n = bmvr::LocatePinBoard(mdl.data(), vvd.data(), x, &why);
        CHECK(n > 200 && n < bmvr::kPinBoardVerts);   // the back edge stays
        std::printf("pin board: %d of %d vertices move\n", n, bmvr::kPinBoardVerts);
        for (int i = 0; i < n; ++i) { float v; std::memcpy(&v, x[i], 4); v = bmvr::PinBoardX(v); std::memcpy(x[i], &v, 4); }
        const auto to = [](float v) { return bmvr::PinBoardX(v); };
        CHECK(fabsf(to(-0.25f) - 0.05f) < 1e-4f && fabsf(to(0.75f) - 1.05f) < 1e-4f);
        // The loose notes' backs (-0.15): under 0.5 the cork shows through them at 45 m; their fronts keep their depth.
        CHECK(to(-0.15f) - to(-0.25f) > 0.5f && fabsf(to(0.35f) - to(-0.15f) - 0.5f) < 1e-4f && fabsf(to(0.35f) - 1.13f) < 1e-4f);
        why = nullptr;
        CHECK(bmvr::LocatePinBoard(mdl.data(), vvd.data(), x, &why) == 0 && why);   // moved already: refused
    }
    CHECK(!bmvr::IsStockLabConsole(nullptr));
    CHECK(!bmvr::IsStockPinBoard(nullptr));
    std::puts(g_Fail ? "FAILED" : "ok");
    return g_Fail != 0;
}
