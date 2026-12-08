// Wet blood textures from the game's splats (see vr_wet_blood_tex.h). Port of
// the test script used while tuning the look (headset, 2026-12-08); the noise
// is its own random pattern, the same kind.

#include "vr_wet_blood_tex.h"

#include "bmvr_gamefiles.h"
#include "game.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using bmvr::gamefiles::Bytes;

    // Bump when the output changes: the files are made again.
    constexpr const char* kGeneratorVersion = "wet blood textures v1";
    constexpr const char* kOutDir = "bms/materials/bmvr";
    constexpr const char* kStampFile = "bms/materials/bmvr/wet_blood_textures.txt";

    struct Source
    {
        const char* name;   // file names: wet_blood_<name>_c / _n
        const char* vtf;    // the game's splat in bms_textures
        float sat, gain;    // colour grade: the alien blood fuller and darker
    };
    constexpr Source kSources[] = {
        { "red", "materials/decals/bms_modelfx_red.vtf", 1.15f, 1.0f },
        { "yellow", "materials/decals/bms_modelfx_yellow.vtf", 2.2f, 0.8f },
        { "slime", "materials/decals/slime_splat_02.vtf", 1.8f, 0.8f },
    };

    std::atomic<int> g_State{ 0 };   // 0 not started, 1 working, 2 ready, 3 failed

    struct Img
    {
        int w = 0, h = 0;
        std::vector<float> p;
        Img() = default;
        Img(int w_, int h_, float v = 0.f) : w(w_), h(h_), p(static_cast<size_t>(w_) * h_, v) {}
        float& at(int x, int y) { return p[static_cast<size_t>(y) * w + x]; }
        float at(int x, int y) const { return p[static_cast<size_t>(y) * w + x]; }
    };

    // Gaussian (sigma r, 6r+1 taps), wrapping round the edges, rows then columns.
    Img Blur(const Img& a, int r)
    {
        const int n = 3 * r;
        std::vector<float> k(2 * n + 1);
        float sum = 0.f;
        for (int i = -n; i <= n; ++i)
            sum += k[i + n] = std::exp(-0.5f * (static_cast<float>(i) / r) * (static_cast<float>(i) / r));
        for (float& v : k)
            v /= sum;
        auto wrap = [](int i, int m) { i %= m; return i < 0 ? i + m : i; };
        Img t(a.w, a.h), o(a.w, a.h);
        std::vector<float> line;
        for (int y = 0; y < a.h; ++y)
        {
            line.resize(a.w + 2 * n);
            for (int i = 0; i < a.w + 2 * n; ++i)
                line[i] = a.at(wrap(i - n, a.w), y);
            for (int x = 0; x < a.w; ++x)
            {
                float s = 0.f;
                const float* l = &line[x];
                for (int i = 0; i <= 2 * n; ++i)
                    s += l[i] * k[i];
                t.at(x, y) = s;
            }
        }
        for (int x = 0; x < a.w; ++x)
        {
            line.resize(a.h + 2 * n);
            for (int i = 0; i < a.h + 2 * n; ++i)
                line[i] = t.at(x, wrap(i - n, a.h));
            for (int y = 0; y < a.h; ++y)
            {
                float s = 0.f;
                const float* l = &line[y];
                for (int i = 0; i <= 2 * n; ++i)
                    s += l[i] * k[i];
                o.at(x, y) = s;
            }
        }
        return o;
    }

    // Smooth random field in -1..1.
    Img Noise(int w, int h, int r, unsigned seed)
    {
        std::mt19937 rng(seed);
        std::normal_distribution<float> nd(0.f, 1.f);
        Img g(w, h);
        for (float& v : g.p)
            v = nd(rng);
        g = Blur(g, r);
        float m = 1e-6f;
        for (float v : g.p)
            m = (std::max)(m, std::fabs(v));
        for (float& v : g.p)
            v /= m;
        return g;
    }

    float Clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

    // BGRA8888 VTF 7.2 with a full mip chain (box filtered), smallest first.
    bool WriteVtf(const std::string& path, int w, int h, const std::vector<float>& rgba, uint32_t flags)
    {
        std::vector<std::vector<float>> mips{ rgba };
        std::vector<std::pair<int, int>> dims{ { w, h } };
        while (dims.back().first > 1 && dims.back().second > 1)
        {
            const int pw = dims.back().first, ph = dims.back().second, nw = pw / 2, nh = ph / 2;
            const std::vector<float>& s = mips.back();
            std::vector<float> d(static_cast<size_t>(nw) * nh * 4);
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x)
                    for (int c = 0; c < 4; ++c)
                    {
                        auto px = [&](int xx, int yy) { return s[(static_cast<size_t>(yy) * pw + xx) * 4 + c]; };
                        d[(static_cast<size_t>(y) * nw + x) * 4 + c] =
                            (px(2 * x, 2 * y) + px(2 * x + 1, 2 * y) + px(2 * x, 2 * y + 1) + px(2 * x + 1, 2 * y + 1)) * 0.25f;
                    }
            mips.push_back(std::move(d));
            dims.push_back({ nw, nh });
        }
        unsigned char hdr[80]{};
        auto put = [&](int off, const void* v, size_t n) { std::memcpy(hdr + off, v, n); };
        const uint32_t ver[3] = { 7, 2, 80 };
        std::memcpy(hdr, "VTF\0", 4);
        put(4, ver, sizeof(ver));
        const uint16_t w16 = static_cast<uint16_t>(w), h16 = static_cast<uint16_t>(h), frames = 1, first = 0;
        put(16, &w16, 2);
        put(18, &h16, 2);
        put(20, &flags, 4);
        put(24, &frames, 2);
        put(26, &first, 2);
        const float refl[3] = { 0.5f, 0.5f, 0.5f }, bump = 1.f;
        put(32, refl, sizeof(refl));
        put(48, &bump, 4);
        const int32_t fmt = 12, lowFmt = -1;   // BGRA8888, no low-res image
        const uint8_t mipCount = static_cast<uint8_t>(mips.size()), zero = 0;
        const uint16_t depth = 1;
        put(52, &fmt, 4);
        put(56, &mipCount, 1);
        put(57, &lowFmt, 4);
        put(61, &zero, 1);
        put(62, &zero, 1);
        put(63, &depth, 2);
        const std::string tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f)
                return false;
            f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
            for (size_t i = mips.size(); i-- > 0;)
            {
                const std::vector<float>& m = mips[i];
                std::vector<unsigned char> out(m.size());
                for (size_t p = 0; p < m.size(); p += 4)
                {
                    const int order[4] = { 2, 1, 0, 3 };   // RGBA -> BGRA
                    for (int c = 0; c < 4; ++c)
                    {
                        const float v = std::round(m[p + order[c]]);
                        out[p + c] = static_cast<unsigned char>(v < 0.f ? 0.f : (v > 255.f ? 255.f : v));
                    }
                }
                f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
            }
            if (!f)
                return false;
        }
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        return !ec;
    }

    bool Make(const bmvr::gamefiles::Vpk& vpk, const Source& src, std::string& why)
    {
        Bytes blob;
        if (!vpk.Get(src.vtf, blob) || blob.size() < 80)
        {
            why = std::string(src.vtf) + " not in bms_textures";
            return false;
        }
        uint16_t sw = 0, sh = 0;
        int32_t fmt = 0;
        bmvr::gamefiles::Rd(blob, 16, sw);
        bmvr::gamefiles::Rd(blob, 18, sh);
        bmvr::gamefiles::Rd(blob, 52, fmt);
        const size_t top = static_cast<size_t>(sw) * sh;   // DXT5: one byte per pixel
        if (fmt != 15 || sw < 16 || sh < 16 || (sw & 3) || (sh & 3) || blob.size() < 80 + top)
        {
            char b[160];
            std::snprintf(b, sizeof(b), "%s is format %d %ux%u, not DXT5 (game update?)", src.vtf, fmt, sw, sh);
            why = b;
            return false;
        }
        // The largest mip is stored last.
        const unsigned char* data = blob.data() + blob.size() - top;
        Img alpha(sw, sh), col[3] = { Img(sw, sh), Img(sw, sh), Img(sw, sh) };
        for (int by = 0; by < sh / 4; ++by)
            for (int bx = 0; bx < sw / 4; ++bx)
            {
                const unsigned char* block = data + (static_cast<size_t>(by) * (sw / 4) + bx) * 16;
                unsigned char a[16], px[16][4];
                bmvr::gamefiles::DecodeDxt5Alpha(block, a);
                bmvr::gamefiles::DecodeDxtColors(block + 8, px, false);   // BGRA
                for (int i = 0; i < 16; ++i)
                {
                    const int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                    alpha.at(x, y) = a[i] / 255.f;
                    for (int c = 0; c < 3; ++c)
                        col[c].at(x, y) = px[i][2 - c];
                }
            }
        // Twice the game's size, smoothed: no DXT blocks, room for finer grain
        // ("looks really low resolution", headset 2026-12-08).
        const int w = sw * 2, h = sh * 2;
        auto up = [&](const Img& s) {
            Img o(w, h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    o.at(x, y) = s.at(x / 2, y / 2);
            return Blur(o, 1);
        };
        alpha = up(alpha);
        for (float& v : alpha.p)
            v = Clamp01(v);
        for (Img& c : col)
            c = up(c);
        const int r = (std::max)(1, w / 128);
        const size_t n = alpha.p.size();
        const Img thick = Blur(alpha, r);
        const Img wide3 = Blur(alpha, r * 3);
        const Img wide4 = Blur(alpha, r * 4);
        const Img clotN = Noise(w, h, r * 2, 4), toneN = Noise(w, h, r * 6, 1), grainN = Noise(w, h, 1, 2);
        // Colour: darker where the blood is thick, darker rims where blobs
        // end (as drying blood rings), clotted dark spots, uneven tone and
        // fine grain; graded per type. The whole splat is wet, thin parts too
        // (user, 2026-12-08), the thin parts fainter.
        std::vector<float> c4(n * 4);
        Img lum(w, h);
        for (size_t i = 0; i < n; ++i)
        {
            const float t = thick.p[i];
            const float ring = Clamp01(t * (1.f - wide3.p[i]) * 2.f);
            const float clots = Clamp01((clotN.p[i] - 0.45f) * 4.f) * Clamp01(t * 2.f - 1.f);
            const float tone = 1.f - 0.3f * t - 0.35f * ring - 0.3f * clots + 0.12f * toneN.p[i] + 0.08f * grainN.p[i];
            const float l = (col[0].p[i] + col[1].p[i] + col[2].p[i]) / 3.f;
            lum.p[i] = l / 255.f;
            for (int c = 0; c < 3; ++c)
            {
                const float g = (l + (col[c].p[i] - l) * src.sat) * src.gain * tone;
                c4[i * 4 + c] = g < 0.f ? 0.f : (g > 255.f ? 255.f : g);
            }
            c4[i * 4 + 3] = std::pow(Clamp01(alpha.p[i] * 1.15f), 1.3f) * 255.f;
        }
        const std::string base = std::string(kOutDir) + "/wet_blood_" + src.name;
        if (!WriteVtf(base + "_c.vtf", w, h, c4, 0x2012))
        {
            why = base + "_c.vtf could not be written";
            return false;
        }
        // Height: drops and rims, plus fine grain where there is blood. Inside
        // a big blob the alpha is flat: the splat's own streaks (its
        // brightness, high-passed) give it relief there.
        const Img lumh = Blur(lum, 1);
        const Img lumLow = Blur(lumh, r * 2);
        const Img g1 = Noise(w, h, 1, 3), g2 = Noise(w, h, 2, 5);
        Img height(w, h);
        for (size_t i = 0; i < n; ++i)
        {
            const float t = thick.p[i];
            const float detail = (lumh.p[i] - lumLow.p[i]) * t;
            height.p[i] = std::pow(t, 1.5f) + 0.5f * wide4.p[i] + 1.5f * detail + 0.025f * g1.p[i] * t + 0.03f * g2.p[i] * t;
        }
        const float strength = w / 64.f;
        std::vector<float> n4(n * 4);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                // Central differences, one-sided at the edges.
                const float gx = x == 0 ? height.at(1, y) - height.at(0, y)
                    : x == w - 1 ? height.at(x, y) - height.at(x - 1, y)
                    : (height.at(x + 1, y) - height.at(x - 1, y)) * 0.5f;
                const float gy = y == 0 ? height.at(x, 1) - height.at(x, 0)
                    : y == h - 1 ? height.at(x, y) - height.at(x, y - 1)
                    : (height.at(x, y + 1) - height.at(x, y - 1)) * 0.5f;
                float v[3] = { -gx * strength, gy * strength, 1.f };
                const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                const size_t i = static_cast<size_t>(y) * w + x;
                for (int c = 0; c < 3; ++c)
                    n4[i * 4 + c] = (v[c] / l * 0.5f + 0.5f) * 255.f;
                n4[i * 4 + 3] = Clamp01(thick.p[i] * 1.3f) * 255.f;   // reflections where the blood is thick
            }
        if (!WriteVtf(base + "_n.vtf", w, h, n4, 0x2012 | 0x80))
        {
            why = base + "_n.vtf could not be written";
            return false;
        }
        return true;
    }

    std::string ReadText(const char* path)
    {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream ss;
        if (in)
            ss << in.rdbuf();
        return ss.str();
    }

    void Work()
    {
        const DWORD t0 = GetTickCount();
        bmvr::gamefiles::Vpk vpk;
        if (!vpk.Open("bms/bms_textures_dir.vpk"))
        {
            Game::logMsg("Wet blood: bms/bms_textures_dir.vpk could not be read: no wet blood. Please report this.");
            g_State.store(3);
            return;
        }
        // The stamp names this generator and the game's splats (their size in
        // the archive): either changes, the files are made again.
        std::string stamp = std::string(kGeneratorVersion) + "\n";
        bool have = true;
        for (const Source& s : kSources)
        {
            const auto it = vpk.entries.find(s.vtf);
            char line[200];
            std::snprintf(line, sizeof(line), "%s %u\n", s.vtf,
                it == vpk.entries.end() ? 0u : static_cast<unsigned>(it->second.length + it->second.preload.size()));
            stamp += line;
            const std::string base = std::string(kOutDir) + "/wet_blood_" + s.name;
            std::error_code ec;
            have = have && std::filesystem::exists(base + "_c.vtf", ec) && std::filesystem::exists(base + "_n.vtf", ec);
        }
        if (have && ReadText(kStampFile) == stamp)
        {
            g_State.store(2);
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(kOutDir, ec);
        for (const Source& s : kSources)
        {
            std::string why;
            if (!Make(vpk, s, why))
            {
                Game::logMsg("Wet blood: textures not made (%s): no wet blood. Please report this.", why.c_str());
                g_State.store(3);
                return;
            }
        }
        {
            std::ofstream out(kStampFile, std::ios::binary | std::ios::trunc);
            out << stamp;
        }
        Game::logMsg("Wet blood: textures made from the game's blood splats in %lu ms", GetTickCount() - t0);
        g_State.store(2);
    }
}

namespace WetBloodTex
{
    bool Ready()
    {
        int expected = 0;
        if (g_State.compare_exchange_strong(expected, 1))
        {
            try
            {
                std::thread(Work).detach();
            }
            catch (...)
            {
                Game::logMsg("Wet blood: could not start the texture worker: no wet blood.");
                g_State.store(3);
            }
        }
        return g_State.load() == 2;
    }

    bool Failed()
    {
        return g_State.load() == 3;
    }
}
