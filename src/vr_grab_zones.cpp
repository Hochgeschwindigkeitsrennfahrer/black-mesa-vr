#include "vr_grab_zones.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "bmvr_flags.h"
#include "game.h"
#include "vr_mag_reload.h"

namespace bmvr::grabzones
{
    float g_EditZone = 0.f, g_Fwd = 0.f, g_Right = 0.f, g_Up = 0.f, g_Size = 1.f;

    namespace
    {
        std::mutex g_Lock;
        std::map<std::string, Tune[kZoneCount]> g_Tunes;
        bool g_Loaded = false;
        const char* kZoneNames[kZoneCount] = { "bolt", "magin", "seatedmag", "support", "support2" };

        // Built-in tuning (user, headset 2026-12-02). The crossbow's draw zone
        // is on its cocking handle now (was the string + an offset to reach
        // the handle), so only its size carried over.
        struct Builtin { const char* key; int zone; Tune t; };
        const Builtin kBuiltin[] = {
            { "357", kMagIn, { -4.5f, -2.0f, 0.0f, 0.45f } },
            { "crossbow", kBolt, { 0.0f, 0.0f, 0.0f, 0.50f } },
            { "crossbow", kSupport, { -1.0f, 0.0f, 0.0f, 0.80f } },
            { "glock", kBolt, { 0.0f, 0.0f, 0.0f, 0.45f } },
            { "glock", kSupport, { -10.0f, 1.5f, -2.5f, 0.65f } },
            { "glock", kSupport2, { -10.0f, 1.5f, -2.5f, 0.65f } },
            { "shotgun", kBolt, { 0.0f, 0.0f, 0.0f, 0.70f } },
            { "shotgun", kMagIn, { 0.0f, 0.0f, 0.0f, 0.80f } },
            { "shotgun", kSupport, { -5.0f, 0.0f, 0.0f, 1.00f } },
        };

        std::string Path() { return bmvr::VrFilePath("grab_zones.txt"); }

        // "<weapon> <zone> <fwd cm> <right cm> <up cm> <size>" per line.
        void LoadLocked()
        {
            if (g_Loaded)
                return;
            g_Loaded = true;
            for (const Builtin& b : kBuiltin)
                g_Tunes[b.key][b.zone] = b.t;
            std::ifstream in(Path());
            std::string line;
            int n = 0;
            while (std::getline(in, line))
            {
                if (line.empty() || line[0] == '#')
                    continue;
                std::istringstream ss(line);
                std::string key, zone;
                Tune t;
                if (!(ss >> key >> zone >> t.fwd >> t.right >> t.up >> t.size))
                    continue;
                for (int z = 0; z < kZoneCount; ++z)
                    if (zone == kZoneNames[z])
                    {
                        g_Tunes[key][z] = t;
                        ++n;
                    }
                if (zone == "support")
                    g_Tunes[key][kSupport2] = t;
            }
            if (n)
                Game::logMsg("Grab zones: %d tuned zone(s) from VR/grab_zones.txt", n);
        }

        void SaveLocked()
        {
            std::ofstream out(Path(), std::ios::trunc);
            out << "# Grab zone tuning (VR panel Debug tab). weapon zone fwd_cm right_cm up_cm size\n";
            for (const auto& kv : g_Tunes)
                for (int z = 0; z < kZoneCount; ++z)
                {
                    const Tune& t = kv.second[z];
                    Tune def{};
                    for (const Builtin& b : kBuiltin)
                        if (kv.first == b.key && z == b.zone)
                            def = b.t;
                    if (t.fwd == def.fwd && t.right == def.right && t.up == def.up && t.size == def.size)
                        continue;
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), "%s %s %.1f %.1f %.1f %.2f\n", kv.first.c_str(), kZoneNames[z],
                        t.fwd, t.right, t.up, t.size);
                    out << buf;
                }
        }

        std::mutex g_BoxLock;
        Box g_Boxes[4];
        int g_BoxCount = 0;
        DWORD g_BoxMs = 0;
    }

    Tune Get(const char* weaponKey, int zone)
    {
        if (!weaponKey || zone < 0 || zone >= kZoneCount)
            return Tune{};
        std::lock_guard<std::mutex> lk(g_Lock);
        LoadLocked();
        auto it = g_Tunes.find(weaponKey);
        if (it == g_Tunes.end())
            return Tune{};
        Tune t = it->second[zone];
        if (!(t.size > 0.05f))
            t.size = 0.05f;
        return t;
    }

    const char* KeyOfMagWeapon(int weapon)
    {
        switch (weapon)
        {
        case MagReload::kWeaponGlock: return "glock";
        case MagReload::kWeaponMp5: return "mp5";
        case MagReload::kWeaponShotgun: return "shotgun";
        case MagReload::kWeaponCrossbow: return "crossbow";
        case MagReload::kWeapon357: return "357";
        case MagReload::kWeaponRpg: return "rpg";
        default: return nullptr;
        }
    }

    void SyncRows(const std::string& weaponKey)
    {
        static std::string s_key;
        static int s_zone = -1;
        static float s_f = 0.f, s_r = 0.f, s_u = 0.f, s_s = 1.f;
        const int zone = static_cast<int>(std::lround(g_EditZone));
        if (zone < 0 || zone >= kZoneCount)
            return;
        std::lock_guard<std::mutex> lk(g_Lock);
        LoadLocked();
        if (weaponKey != s_key || zone != s_zone)
        {
            s_key = weaponKey;
            s_zone = zone;
            Tune t{};
            auto it = g_Tunes.find(weaponKey);
            if (it != g_Tunes.end())
                t = it->second[zone];
            s_f = g_Fwd = t.fwd;
            s_r = g_Right = t.right;
            s_u = g_Up = t.up;
            s_s = g_Size = t.size;
            return;
        }
        if (weaponKey.empty() || (g_Fwd == s_f && g_Right == s_r && g_Up == s_u && g_Size == s_s))
            return;
        s_f = g_Fwd;
        s_r = g_Right;
        s_u = g_Up;
        s_s = g_Size;
        Tune& t = g_Tunes[weaponKey][zone];
        t.fwd = g_Fwd;
        t.right = g_Right;
        t.up = g_Up;
        t.size = g_Size;
        SaveLocked();
        Game::logMsg("Grab zones: %s %s -> %.1f fwd %.1f right %.1f up cm, size %.2f", weaponKey.c_str(), kZoneNames[zone],
            t.fwd, t.right, t.up, t.size);
    }

    void PublishBoxes(const Box* boxes, int count)
    {
        std::lock_guard<std::mutex> lk(g_BoxLock);
        g_BoxCount = count < 0 ? 0 : (count > 4 ? 4 : count);
        for (int i = 0; i < g_BoxCount; ++i)
            g_Boxes[i] = boxes[i];
        g_BoxMs = GetTickCount();
    }

    int CopyBoxes(Box* out, int max)
    {
        std::lock_guard<std::mutex> lk(g_BoxLock);
        if (GetTickCount() - g_BoxMs > 200)
            return 0;
        const int n = g_BoxCount < max ? g_BoxCount : max;
        for (int i = 0; i < n; ++i)
            out[i] = g_Boxes[i];
        return n;
    }
}
