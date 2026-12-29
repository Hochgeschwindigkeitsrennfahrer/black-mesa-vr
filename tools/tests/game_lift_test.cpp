// Which classes the game lifts at any weight, read from its own server.dll (src/vr_game_lift.cpp).
//   g++ -std=c++17 -O2 -Isrc tools/tests/game_lift_test.cpp src/vr_game_lift.cpp -o /tmp/glt && /tmp/glt "<game>/bms/bin/server.dll"
#include "vr_game_lift.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
    std::vector<unsigned char> g_Image;   // as loaded, 16-byte aligned from g_Base on
    unsigned char* g_Base = nullptr;
    uint32_t g_Size = 0, g_Pref = 0;
    uint32_t U32(uint32_t rva) { uint32_t v = 0; if (rva + 4 <= g_Size) std::memcpy(&v, g_Base + rva, 4); return v; }

    // The class's main vtable, by its type information.
    uint32_t VtableOf(const char* cls)
    {
        const std::string name = std::string(".?AV") + cls + "@@";
        for (uint32_t t = 8; t + name.size() < g_Size; ++t)
            if (!std::memcmp(g_Base + t, name.c_str(), name.size() + 1))
                for (uint32_t c = 12; c + 8 < g_Size; c += 4)
                    if (U32(c) == g_Pref + t - 8 && U32(c - 12) == 0 && U32(c - 8) == 0)
                        for (uint32_t v = 0; v + 8 < g_Size; v += 4)
                            if (U32(v) == g_Pref + c - 12)
                                return v + 4;
        return 0;
    }
}

int main(int argc, char** argv)
{
    std::ifstream f(argc > 1 ? argv[1] : "", std::ios::binary);
    const std::vector<char> d((std::istreambuf_iterator<char>(f)), {});
    if (d.size() < 1024)
        return std::printf("server.dll?\n"), 2;
    auto at = [&](size_t o) { uint32_t v; std::memcpy(&v, d.data() + o, 4); return v; };
    const uint32_t pe = at(0x3C), sections = at(pe + 6) & 0xFFFF, opt = at(pe + 20) & 0xFFFF;
    g_Pref = at(pe + 52);
    g_Size = at(pe + 80);
    g_Image.resize(g_Size + 16);
    g_Base = g_Image.data() + ((16 - (reinterpret_cast<uintptr_t>(g_Image.data()) & 15)) & 15);
    for (uint32_t s = 0, o = pe + 24 + opt; s < sections; ++s, o += 40)
        std::memcpy(g_Base + at(o + 12), d.data() + at(o + 20), std::min(at(o + 16), g_Size - at(o + 12)));
    using GameLift::Limit;
    const struct { const char* cls; Limit want; } kCases[] = {
        { "CNPC_Sentry_Ground", Limit::Any }, { "CGrenade_Satchel", Limit::Any }, { "CGrenade_Frag", Limit::Any },
        { "CPhysicsProp", Limit::Limited }, { "CPhysBox", Limit::Limited }, { "CItem_Crate", Limit::Limited }, { "CItemTowMissile", Limit::Limited },
        { "CSimplePhysicsProp", Limit::Limited }, { "CGib", Limit::Limited }, { "CItem_HealthKitRagdoll", Limit::Limited },
        { "CItem_Battery", Limit::Limited }, { "CWeapon_MP5", Limit::Limited }, { "CPropBreakableRagdoll", Limit::Limited },
        { "CNPC_Sentry_Ceiling", Limit::None }, { "CBaseButton", Limit::None }, { "CNPC_Human_Scientist", Limit::None },
    };
    int bad = 0;
    for (const auto& c : kCases)
    {
        const uint32_t vt = VtableOf(c.cls), use = vt ? U32(vt + 0x1A8) - g_Pref : 0;
        const Limit got = use && use + 512 < g_Size ? GameLift::InCode(g_Base + use, 512) : Limit::None;
        const bool ok = vt && got == c.want;
        bad += !ok;
        std::printf("%-26s vtable %06X Use %06X %-8s %s\n", c.cls, vt, use, got == Limit::Any ? "any" : got == Limit::Limited ? "35 kg" : "none", ok ? "ok" : "BAD");
    }
    return bad ? 1 : 0;
}
