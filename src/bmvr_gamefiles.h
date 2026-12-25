// Game files read straight from the installed game: VPK archives and DXT
// blocks. Shared by the glove builder (vr_bm_hands.cpp), the weapon wheel
// icons (vr_weapon_menu.cpp) and the wet blood textures (vr_wet_blood.cpp).
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bmvr::gamefiles
{
    using Bytes = std::vector<std::uint8_t>;

    template <typename T>
    inline bool Rd(const Bytes& d, size_t off, T& out)
    {
        if (off > d.size() || d.size() - off < sizeof(T))
            return false;
        std::memcpy(&out, d.data() + off, sizeof(T));
        return true;
    }

    // ---- VPK (v1/v2 directory + numbered archives) ----
    struct VpkEntry
    {
        std::uint16_t archive = 0;
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        Bytes preload;
    };

    struct Vpk
    {
        std::filesystem::path dirPath;
        Bytes dir;
        size_t dataStart = 0;
        std::unordered_map<std::string, VpkEntry> entries;

        bool Open(const std::filesystem::path& path)
        {
            dirPath = path;
            // Only the header + directory tree is read: a single-file VPK
            // (no _dir/_NNN split, e.g. Black Mesa: Military's 208 MB
            // bmmilitary01.vpk) keeps its data in the same file, read per
            // entry in Get.
            std::uint32_t sig = 0, ver = 0, tree = 0;
            {
                std::ifstream f(path, std::ios::binary);
                if (!f)
                    return false;
                dir.assign(12, 0);
                f.read(reinterpret_cast<char*>(dir.data()), 12);
                if (f.gcount() != 12 || !Rd(dir, 0, sig) || !Rd(dir, 4, ver) || !Rd(dir, 8, tree) || sig != 0x55aa1234u)
                    return false;
                const size_t want = ((ver == 2) ? 28 : 12) + static_cast<size_t>(tree);
                if (tree > (256u << 20))
                    return false;
                dir.resize(want);
                f.read(reinterpret_cast<char*>(dir.data() + 12), static_cast<std::streamsize>(want - 12));
                if (static_cast<size_t>(f.gcount()) != want - 12)
                    return false;
            }
            const size_t hdr = (ver == 2) ? 28 : 12;
            dataStart = hdr + tree;
            size_t p = hdr;
            auto cs = [&](std::string& s) -> bool {
                s.clear();
                while (p < dir.size() && dir[p])
                    s.push_back(static_cast<char>(dir[p++]));
                if (p >= dir.size())
                    return false;
                ++p;
                return true;
            };
            std::string ext, path_, name;
            for (;;)
            {
                if (!cs(ext))
                    return false;
                if (ext.empty())
                    break;
                for (;;)
                {
                    if (!cs(path_))
                        return false;
                    if (path_.empty())
                        break;
                    for (;;)
                    {
                        if (!cs(name))
                            return false;
                        if (name.empty())
                            break;
                        VpkEntry e;
                        std::uint32_t crc = 0;
                        std::uint16_t pre = 0, term = 0;
                        if (!Rd(dir, p, crc) || !Rd(dir, p + 4, pre) || !Rd(dir, p + 6, e.archive)
                            || !Rd(dir, p + 8, e.offset) || !Rd(dir, p + 12, e.length) || !Rd(dir, p + 16, term))
                            return false;
                        p += 18;
                        if (p + pre > dir.size())
                            return false;
                        e.preload.assign(dir.begin() + p, dir.begin() + p + pre);
                        p += pre;
                        std::string full = (path_ == " " ? std::string() : path_ + "/") + name + "." + ext;
                        std::transform(full.begin(), full.end(), full.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        entries.emplace(std::move(full), std::move(e));
                    }
                }
            }
            return true;
        }

        bool Get(const std::string& name, Bytes& out) const
        {
            const auto it = entries.find(name);
            if (it == entries.end())
                return false;
            const VpkEntry& e = it->second;
            out = e.preload;
            if (e.length == 0)
                return true;
            std::string base = dirPath.string();
            size_t fileOffset = e.offset;
            if (e.archive == 0x7fff)
                fileOffset = dataStart + e.offset;   // data in this file, after the tree
            else
            {
                const size_t at = base.rfind("_dir.vpk");
                if (at == std::string::npos)
                    return false;
                char num[16];
                std::snprintf(num, sizeof(num), "_%03u.vpk", e.archive);
                base = base.substr(0, at) + num;
            }
            std::ifstream f(base, std::ios::binary);
            if (!f)
                return false;
            f.seekg(static_cast<std::streamoff>(fileOffset));
            const size_t start = out.size();
            out.resize(start + e.length);
            f.read(reinterpret_cast<char*>(out.data() + start), e.length);
            return static_cast<size_t>(f.gcount()) == e.length;
        }
    };

    inline void Unpack565(unsigned short c, unsigned char* rgb)
    {
        rgb[0] = static_cast<unsigned char>(((c >> 11) & 31) * 255 / 31);
        rgb[1] = static_cast<unsigned char>(((c >> 5) & 63) * 255 / 63);
        rgb[2] = static_cast<unsigned char>((c & 31) * 255 / 31);
    }

    inline void DecodeDxtColors(const unsigned char* block, unsigned char px[16][4], bool dxt1)
    {
        const unsigned short c0 = static_cast<unsigned short>(block[0] | (block[1] << 8));
        const unsigned short c1 = static_cast<unsigned short>(block[2] | (block[3] << 8));
        unsigned char rgb[4][3]{};
        Unpack565(c0, rgb[0]);
        Unpack565(c1, rgb[1]);
        if (c0 > c1 || !dxt1)
        {
            for (int i = 0; i < 3; ++i)
            {
                rgb[2][i] = static_cast<unsigned char>((2 * rgb[0][i] + rgb[1][i]) / 3);
                rgb[3][i] = static_cast<unsigned char>((rgb[0][i] + 2 * rgb[1][i]) / 3);
            }
        }
        else
        {
            for (int i = 0; i < 3; ++i)
                rgb[2][i] = static_cast<unsigned char>((rgb[0][i] + rgb[1][i]) / 2);
            rgb[3][0] = rgb[3][1] = rgb[3][2] = 0;
        }
        const unsigned bits = block[4] | (block[5] << 8) | (block[6] << 16) | (block[7] << 24);
        for (int i = 0; i < 16; ++i)
        {
            const int idx = static_cast<int>((bits >> (2 * i)) & 3u);
            px[i][0] = rgb[idx][2];
            px[i][1] = rgb[idx][1];
            px[i][2] = rgb[idx][0];
            px[i][3] = (dxt1 && c0 <= c1 && idx == 3) ? 0 : 255;
        }
    }

    inline void DecodeDxt5Alpha(const unsigned char* block, unsigned char a[16])
    {
        const unsigned a0 = block[0];
        const unsigned a1 = block[1];
        unsigned tbl[8] = { a0, a1 };
        if (a0 > a1)
        {
            for (int i = 1; i <= 6; ++i)
                tbl[i + 1] = (a0 * (7 - i) + a1 * i) / 7;
        }
        else
        {
            for (int i = 1; i <= 4; ++i)
                tbl[i + 1] = (a0 * (5 - i) + a1 * i) / 5;
            tbl[6] = 0;
            tbl[7] = 255;
        }
        unsigned long long bits = 0;
        memcpy(&bits, block + 2, 6);
        for (int i = 0; i < 16; ++i)
            a[i] = static_cast<unsigned char>(tbl[(bits >> (3 * i)) & 7u]);
    }

}
