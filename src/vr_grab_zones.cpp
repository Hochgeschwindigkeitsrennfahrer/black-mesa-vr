#include "vr_grab_zones.h"

#include <windows.h>

#include <algorithm>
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
    float g_Ext[6] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
    bool g_HandEdit = false;
    float g_EditTrigger = 0.f;
    float g_DrawEditBest = 99.f, g_SupportEditBest = 99.f;

    namespace
    {
        std::mutex g_Lock;
        unsigned g_Revision = 0;   // bumped by Set (hand editing): the rows reload
        std::map<std::string, Tune[kZoneCount]> g_Tunes;
        bool g_Loaded = false;
        const char* kZoneNames[kZoneCount] = { "bolt", "magin", "seatedmag", "support", "support2" };

        // Built-in tuning (user, headset 2026-12-02). The crossbow's draw zone
        // is on its cocking handle now (was the string + an offset to reach
        // the handle), so only its size carried over.
        struct Builtin { const char* key; int zone; Tune t; };
        bool Same(const Tune& a, const Tune& b)
        {
            for (int i = 0; i < 6; ++i)
                if (a.ext[i] != b.ext[i])
                    return false;
            return a.fwd == b.fwd && a.right == b.right && a.up == b.up && a.size == b.size;
        }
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
                for (float& e : t.ext)
                    if (!(ss >> e))
                    {
                        e = 0.f;
                        break;
                    }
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
                    if (Same(t, def))
                        continue;
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "%s %s %.1f %.1f %.1f %.2f %.1f %.1f %.1f %.1f %.1f %.1f\n",
                        kv.first.c_str(), kZoneNames[z], t.fwd, t.right, t.up, t.size,
                        t.ext[0], t.ext[1], t.ext[2], t.ext[3], t.ext[4], t.ext[5]);
                    out << buf;
                }
        }

        std::mutex g_BoxLock;
        Box g_Boxes[8];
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

    void BoxHalves(float hf, float hr, float hu, const Tune& t, float cm, float out[6])
    {
        const float base[6] = { hf, hf, hr, hr, hu, hu };
        for (int i = 0; i < 6; ++i)
            out[i] = (std::max)(base[i] * t.size + t.ext[i] * cm, 0.2f * cm);
    }

    float BoxScore(float a, float b, float e, float hf, float hr, float hu, const Tune& t, float cm)
    {
        float h[6];
        BoxHalves(hf, hr, hu, t, cm, h);
        const float sa = std::fabs(a) / (a < 0.f ? h[0] : h[1]);
        const float sb = std::fabs(b) / (b < 0.f ? h[2] : h[3]);
        const float se = std::fabs(e) / (e < 0.f ? h[4] : h[5]);
        return (std::max)(sa, (std::max)(sb, se));
    }

    void Set(const char* weaponKey, int zone, const Tune& t)
    {
        if (!weaponKey || zone < 0 || zone >= kZoneCount)
            return;
        std::lock_guard<std::mutex> lk(g_Lock);
        LoadLocked();
        g_Tunes[weaponKey][zone] = t;
        ++g_Revision;
        SaveLocked();
        Game::logMsg("Grab zones: %s %s set by hand -> %.1f fwd %.1f right %.1f up cm, size %.2f, sides %.1f %.1f %.1f %.1f %.1f %.1f",
            weaponKey, kZoneNames[zone], t.fwd, t.right, t.up, t.size, t.ext[0], t.ext[1], t.ext[2], t.ext[3], t.ext[4], t.ext[5]);
    }

    float EditScore(const float hand[3], const float centre[3], const float half[6])
    {
        float s = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            const float d = hand[i] - centre[i];
            const float h = d < 0.f ? half[i * 2] : half[i * 2 + 1];
            s = (std::max)(s, std::fabs(d) / (h > 0.05f ? h : 0.05f));
        }
        return s;
    }

    int EditModeAt(const float hand[3], const float centre[3], const float half[6])
    {
        float n[3];
        for (int i = 0; i < 3; ++i)
        {
            const float d = hand[i] - centre[i];
            const float h = d < 0.f ? half[i * 2] : half[i * 2 + 1];
            n[i] = d / (h > 0.05f ? h : 0.05f);
        }
        const float big = (std::max)(std::fabs(n[0]), (std::max)(std::fabs(n[1]), std::fabs(n[2])));
        if (big <= 0.5f)
            return 6;
        int ax = 0;
        for (int i = 1; i < 3; ++i)
            if (std::fabs(n[i]) > std::fabs(n[ax]))
                ax = i;
        return ax * 2 + (n[ax] < 0.f ? 0 : 1);
    }

    void HandEditStep(HandEditState& s, const char* key, int zone, const float hand[3], const float centre[3],
        const float half[6], bool trig, bool pressEdge, bool claim)
    {
        if (!key)
            return;
        if (pressEdge && claim)
        {
            s.mode = EditModeAt(hand, centre, half);
            for (int i = 0; i < 3; ++i)
                s.h0[i] = hand[i];
            s.t0 = Get(key, zone);
            Game::logMsg("Grab zones: %s %s, hand edit %s", key, kZoneNames[zone], s.mode == 6 ? "move" : "side");
        }
        if (!trig)
        {
            s.mode = -1;
            return;
        }
        if (s.mode < 0)
            return;
        Tune t = s.t0;
        const float dl[3] = { hand[0] - s.h0[0], hand[1] - s.h0[1], hand[2] - s.h0[2] };
        if (s.mode == 6)
        {
            t.fwd += dl[0];
            t.right += dl[1];
            t.up += dl[2];
        }
        else
        {
            const float along = dl[s.mode / 2];
            t.ext[s.mode] += (s.mode % 2 == 0) ? -along : along;
        }
        const unsigned nowMs = GetTickCount();
        if (nowMs - s.setMs > 100)
        {
            s.setMs = nowMs;
            Set(key, zone, t);
        }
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
        static float s_f = 0.f, s_r = 0.f, s_u = 0.f, s_s = 1.f, s_e[6]{};
        static unsigned s_rev = 0;
        const int zone = static_cast<int>(std::lround(g_EditZone));
        if (zone < 0 || zone >= kZoneCount)
            return;
        std::lock_guard<std::mutex> lk(g_Lock);
        LoadLocked();
        if (weaponKey != s_key || zone != s_zone || s_rev != g_Revision)
        {
            s_key = weaponKey;
            s_zone = zone;
            s_rev = g_Revision;
            Tune t{};
            auto it = g_Tunes.find(weaponKey);
            if (it != g_Tunes.end())
                t = it->second[zone];
            s_f = g_Fwd = t.fwd;
            s_r = g_Right = t.right;
            s_u = g_Up = t.up;
            s_s = g_Size = t.size;
            for (int i = 0; i < 6; ++i)
                s_e[i] = g_Ext[i] = t.ext[i];
            return;
        }
        bool extSame = true;
        for (int i = 0; i < 6; ++i)
            extSame = extSame && g_Ext[i] == s_e[i];
        if (weaponKey.empty() || (g_Fwd == s_f && g_Right == s_r && g_Up == s_u && g_Size == s_s && extSame))
            return;
        s_f = g_Fwd;
        s_r = g_Right;
        s_u = g_Up;
        s_s = g_Size;
        for (int i = 0; i < 6; ++i)
            s_e[i] = g_Ext[i];
        Tune& t = g_Tunes[weaponKey][zone];
        t.fwd = g_Fwd;
        t.right = g_Right;
        t.up = g_Up;
        t.size = g_Size;
        for (int i = 0; i < 6; ++i)
            t.ext[i] = g_Ext[i];
        SaveLocked();
        Game::logMsg("Grab zones: %s %s -> %.1f fwd %.1f right %.1f up cm, size %.2f", weaponKey.c_str(), kZoneNames[zone],
            t.fwd, t.right, t.up, t.size);
    }

    void PublishBoxes(const Box* boxes, int count)
    {
        std::lock_guard<std::mutex> lk(g_BoxLock);
        g_BoxCount = count < 0 ? 0 : (count > 8 ? 8 : count);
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
