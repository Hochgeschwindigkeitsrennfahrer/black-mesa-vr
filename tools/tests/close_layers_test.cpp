// Host test for src/vr_close_layers.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -Isrc tools/tests/close_layers_test.cpp src/vr_close_layers.cpp -o /tmp/clt
//   /tmp/clt <dir with the models' .mdl + .vvd from bms_models_dir.vpk (tools/vpk.py)>
#include "vr_close_layers.h"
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
static int I(const std::vector<uint8_t>& v, size_t o) { int x; std::memcpy(&x, &v[o], 4); return x; }

// What the game may hold instead of the file: the fixups applied.
static std::vector<uint8_t> Applied(const std::vector<uint8_t>& v)
{
    auto r = v;
    size_t to = I(v, 56);
    for (int k = 0, f = I(v, 52); k < I(v, 48); ++k, f += 12)
    {
        std::memcpy(&r[to], &v[I(v, 56) + I(v, f + 4) * 48], I(v, f + 8) * 48);
        to += I(v, f + 8) * 48;
    }
    return r;
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: %s <dir>\n", argv[0]); return 2; }
    for (const char* n : { "cylinder_store", "securitystation", "fuel_truck", "fuel_truck_destroyed" })
    {
        auto mdl = Read(std::string(argv[1]) + "/" + n + ".mdl"), file = Read(std::string(argv[1]) + "/" + n + ".vvd");
        if (mdl.size() < 256 || file.size() < 64) { std::printf("FAIL: cannot read %s\n", n); return 1; }
        const bmvr::LayerModel* m = bmvr::FindLayerModel(mdl.data());
        CHECK(m);
        if (!m) continue;
        for (const auto& stock : { file, Applied(file) })
        {
            auto vvd = stock;
            std::vector<float> old(m->moved * 3);
            const char* why = nullptr;
            CHECK(bmvr::MoveLayers(*m, vvd.data(), old.data(), &why));
            int changed = 0;
            for (size_t i = I(stock, 56); i + 48 <= stock.size(); i += 48)
                changed += std::memcmp(&vvd[i], &stock[i], 48) != 0;
            CHECK(changed >= m->moved);
            std::printf("%s: %d vertices moved%s\n", n, changed, I(stock, 48) ? " (LOD fixups)" : "");
            auto again = vvd;
            std::vector<float> dummy(m->moved * 3);
            CHECK(!bmvr::MoveLayers(*m, again.data(), dummy.data(), &why) && why && again == vvd);   // moved already: refused
            bmvr::RestoreLayers(*m, vvd.data(), old.data());
            CHECK(vvd == stock);
        }
        auto other = mdl; other[8] ^= 1;
        CHECK(!bmvr::FindLayerModel(other.data()));
        auto bad = file; bad[8] ^= 1;
        std::vector<float> old(m->moved * 3);
        const char* why = nullptr;
        CHECK(!bmvr::MoveLayers(*m, bad.data(), old.data(), &why));
    }
    CHECK(!bmvr::FindLayerModel(nullptr));
    CHECK(bmvr::IsBareOverlayMaterial("decals/stain_oil_01"));
    CHECK(bmvr::IsBareOverlayMaterial("maps/bm_c2a5g/decals/stain_oil_02_1760_-4864_-80"));
    CHECK(bmvr::IsBareOverlayMaterial("Signs\\do_not_stack"));
    CHECK(!bmvr::IsBareOverlayMaterial("decals/stain_oil_01b") && !bmvr::IsBareOverlayMaterial("decals/stain_oil_01_2"));
    CHECK(!bmvr::IsBareOverlayMaterial("metal/metalwall061f") && !bmvr::IsBareOverlayMaterial("maps/bm_c2a5g") && !bmvr::IsBareOverlayMaterial(nullptr));
    std::puts(g_Fail ? "FAILED" : "ok");
    return g_Fail != 0;
}
