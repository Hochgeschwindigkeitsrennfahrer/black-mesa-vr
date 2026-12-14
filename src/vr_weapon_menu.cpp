#include "vr.h"
#include "bmvr_pubtrace.h"   // TEMP pubtrace
#include "game.h"
#include "in_buttons.h"
#include "bmvr_flags.h"
#include "bmvr_gamefiles.h"
#include "vr_hud_icons.h"
#include "vr_mag_reload.h"
#include "hooks.h"
#include "openxr_helper_bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <d3d9.h>
#include <d3dcompiler.h>
#include "bmvr_seh.h"

namespace
{
    constexpr int kMaxMenuSlots = 20;
    constexpr DWORD kMenuHoldMs = 180;
    // HL2VR OpenWeaponSelection: PrimaryHandOrigin() + yaw-forward * 4, then a
    // 20 HU VGUI screen (hlvr_weapon_select_size). We draw the same plane in
    // D3D instead of a vgui_screen entity.
    constexpr float kMenuHandForwardHu = 4.f;
    constexpr float kSelectSizeHu = 20.f;
    constexpr int kPanelPx = 1024;
    constexpr int kRadiusPx = 100;
    constexpr int kGapPx = 0;
    constexpr int kCursorPx = 10;
    // Source shareddefs.h MAX_WEAPON_SLOTS. Black Mesa HUD buckets are 0-4.
    constexpr int kMaxWeaponSlots = 6;
    constexpr int kMaxWeaponPositions = 20;
    constexpr float kPi = 3.14159265f;
    constexpr float kRadiusHu = kSelectSizeHu * (static_cast<float>(kRadiusPx) / kPanelPx);
    constexpr float kGapHu = kSelectSizeHu * (static_cast<float>(kGapPx) / kPanelPx);
    constexpr float kCursorRadiusHu = kSelectSizeHu * (static_cast<float>(kCursorPx) / kPanelPx);
    constexpr float kSqrt3 = 1.73205080757f;
    // Same-column centers 2R apart. The flat-top hex in the 2R quad is only
    // ~1.64R tall, which leaves a gutter like the sketch (close, not touching).
    constexpr float kHexSize = (2.f * kRadiusHu) / kSqrt3;

    void YawAroundZ(Vector& v, float yawDeg)
    {
        const float rad = yawDeg * (3.14159265f / 180.f);
        const float s = sinf(rad);
        const float c = cosf(rad);
        const float nx = v.x * c - v.y * s;
        const float ny = v.x * s + v.y * c;
        v.x = nx;
        v.y = ny;
    }

    void KickWheelShaderCompile();

    Vector MenuPlayerBody(const VR* vr)
    {
        // Pre-HMD engine camera origin (same value stereo copies from). Not
        // GetViewOrigin — that includes HMD pitch and made the wheel nod.
        return vr->BodyOrigin();
    }

    int ReadMuzzleFlashParity(void* vm)
    {
        if (!vm)
            return -1;
        int parity = -1;
        BMVR_TRY
        {
            parity = *reinterpret_cast<const unsigned char*>(
                reinterpret_cast<uintptr_t>(vm) + 0x9F8);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            parity = -1;
        }
        return parity;
    }

    enum WeaponKind
    {
        KindUnknown = 0,
        KindCrowbar,
        KindGlock,
        KindRevolver,
        KindMp5,
        KindShotgun,
        KindCrossbow,
        KindRpg,
        KindGauss,
        KindGluon,
        KindHivehand,
        KindGrenade,
        KindSatchel,
        KindTripmine,
        KindSnark,
        KindHeadcrab,
        KindCount
    };

    struct MenuVert
    {
        float x, y, z, rhw;
        D3DCOLOR color;
    };

    struct MenuVertTex
    {
        float x, y, z, rhw;
        D3DCOLOR color;
        float u, v;
    };

    void LowerCopy(char* dst, size_t dstSize, const char* src)
    {
        if (!dst || dstSize == 0)
            return;
        size_t n = 0;
        if (src)
        {
            for (; n + 1 < dstSize && src[n]; ++n)
                dst[n] = static_cast<char>(tolower(static_cast<unsigned char>(src[n])));
        }
        dst[n] = 0;
    }

    bool NameHas(const char* lower, const char* token)
    {
        return lower && token && std::strstr(lower, token) != nullptr;
    }

    WeaponKind KindFromNames(const char* model, const char* net)
    {
        char m[128]{};
        char n[80]{};
        LowerCopy(m, sizeof(m), model);
        LowerCopy(n, sizeof(n), net);
        auto has = [&](const char* t) { return NameHas(m, t) || NameHas(n, t); };
        if (has("crowbar") || has("wrench"))
            return KindCrowbar;
        if (has("glock") || has("pistol") || has("9mm") || has("beretta"))
            return KindGlock;
        if (has("357") || has("python") || has("revolver"))
            return KindRevolver;
        if (has("mp5") || has("smg") || has("mp5k"))
            return KindMp5;
        if (has("shotgun") || has("spas") || has("pump"))
            return KindShotgun;
        if (has("crossbow"))
            return KindCrossbow;
        if (has("rpg") || has("rocket"))
            return KindRpg;
        if (has("gauss") || has("tau"))
            return KindGauss;
        if (has("egon") || has("gluon"))
            return KindGluon;
        if (has("hgun") || has("hive") || has("hornet"))
            return KindHivehand;
        if (has("grenade") || has("frag"))
            return KindGrenade;
        if (has("satchel"))
            return KindSatchel;
        if (has("tripmine") || has("trip"))
            return KindTripmine;
        if (has("squeak") || has("snark"))
            return KindSnark;
        if (has("headcrab"))
            return KindHeadcrab;
        return KindUnknown;
    }

    const char* LabelForKind(WeaponKind kind)
    {
        switch (kind)
        {
        case KindCrowbar: return "CROWBAR";
        case KindGlock: return "GLOCK";
        case KindRevolver: return "357";
        case KindMp5: return "MP5";
        case KindShotgun: return "SHOTGUN";
        case KindCrossbow: return "XBOW";
        case KindRpg: return "RPG";
        case KindGauss: return "TAU";
        case KindGluon: return "GLUON";
        case KindHivehand: return "HIVE";
        case KindGrenade: return "FRAG";
        case KindSatchel: return "SATCHEL";
        case KindTripmine: return "TRIP";
        case KindSnark: return "SNARK";
        case KindHeadcrab: return "CRAB";
        default: return "WEAPON";
        }
    }

    const char* DrawSoundForKind(WeaponKind kind)
    {
        // scripts/game_sounds from bms_misc_000.vpk. Missing names fall back
        // to 2D common/wpn_select.wav in FlushPendingWeaponSounds.
        switch (kind)
        {
        case KindGlock: return "weapon_glock.Draw";
        case KindRevolver: return "weapon_357.draw";
        case KindMp5: return "weapon_mp5.Draw";
        case KindShotgun: return "weapon_shotgun.draw";
        case KindCrossbow: return "weapon_crossbow.Draw";
        case KindRpg: return "weapon_rpg.Draw";
        case KindGauss: return "weapon_tau.Draw";
        case KindGrenade: return "weapon_frag.Draw";
        case KindSnark: return "weapon_snark.draw";
        default: return nullptr;
        }
    }

    const char* HudVtfNameForKind(WeaponKind kind)
    {
        switch (kind)
        {
        case KindCrowbar: return "weapon_crowbar.vtf";
        case KindGlock: return "weapon_glock.vtf";
        case KindRevolver: return "weapon_357.vtf";
        case KindMp5: return "weapon_mp5.vtf";
        case KindShotgun: return "weapon_shotgun.vtf";
        case KindCrossbow: return "weapon_crossbow.vtf";
        case KindRpg: return "weapon_rpg.vtf";
        case KindGauss: return "weapon_tau.vtf";
        case KindGluon: return "weapon_gluon.vtf";
        case KindHivehand: return "weapon_hivehand.vtf";
        case KindGrenade: return "weapon_frag.vtf";
        case KindSatchel: return "weapon_satchel.vtf";
        case KindTripmine: return "weapon_tripmine.vtf";
        case KindSnark: return "weapon_snark.vtf";
        default: return nullptr;
        }
    }

    bool KindIsThrowable(WeaponKind kind)
    {
        return kind == KindGrenade || kind == KindSatchel
            || kind == KindTripmine || kind == KindSnark;
    }

    bool OffsetForKind(WeaponKind kind, int& col, int& row)
    {
        switch (kind)
        {
        case KindCrowbar:  col =  0; row = -1; return true;
        case KindShotgun:  col =  0; row =  1; return true;
        case KindGlock:    col =  1; row =  0; return true;
        case KindRevolver: col = -1; row =  0; return true;
        case KindMp5:      col = -1; row =  1; return true;
        case KindGrenade:  col =  1; row =  1; return true;
        case KindCrossbow: col =  1; row = -1; return true;
        case KindHivehand: col = -1; row = -1; return true;
        case KindSatchel:  col =  2; row =  1; return true;
        case KindTripmine: col =  2; row =  0; return true;
        case KindSnark:    col =  2; row = -1; return true;
        case KindRpg:      col = -2; row =  1; return true;
        case KindGauss:    col = -2; row =  0; return true;
        case KindGluon:    col = -2; row = -1; return true;
        default: return false;
        }
    }

    // even-q 5x3 brick (15 cells). Inner columns have 3 hexes, same as the
    // sketch — not 2. Holster is (0,0); the other 14 take weapons.
    constexpr int kWeaponHex[][2] = {
        {  0, -1 }, {  0,  1 },
        { -1, -1 }, { -1,  0 }, { -1,  1 },
        {  1, -1 }, {  1,  0 }, {  1,  1 },
        { -2, -1 }, { -2,  0 }, { -2,  1 },
        {  2, -1 }, {  2,  0 }, {  2,  1 },
    };

    void OffsetToPlane(int col, int row, float& x, float& y)
    {
        x = kHexSize * 1.5f * static_cast<float>(col);
        const float shove = (col & 1) ? -0.5f : 0.f;
        y = kHexSize * kSqrt3 * (static_cast<float>(row) + shove);
    }

    Vector CirclePlanePoint(const Vector& center, const Vector& planeRight, const Vector& planeUp,
        float radiusHu, float angleDeg)
    {
        const float a = angleDeg * (kPi / 180.f);
        return center + planeRight * (cosf(a) * radiusHu) + planeUp * (sinf(a) * radiusHu);
    }

    void MenuQuad(IDirect3DDevice9* device, float x, float y, float w, float h, D3DCOLOR color)
    {
        MenuVert v[4] = {
            { x, y, 0.f, 1.f, color },
            { x + w, y, 0.f, 1.f, color },
            { x, y + h, 0.f, 1.f, color },
            { x + w, y + h, 0.f, 1.f, color }
        };
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(MenuVert));
    }

    constexpr int kCircleSegs = 32;

    void DrawCircleFanPts(IDirect3DDevice9* device, float cx, float cy,
        const float* xs, const float* ys, D3DCOLOR color)
    {
        MenuVert v[kCircleSegs + 2]{};
        v[0] = { cx, cy, 0.f, 1.f, color };
        for (int i = 0; i <= kCircleSegs; ++i)
            v[i + 1] = { xs[i], ys[i], 0.f, 1.f, color };
        device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, kCircleSegs, v, sizeof(MenuVert));
    }

    void DrawCircleRingPts(IDirect3DDevice9* device, const float* xo, const float* yo,
        const float* rhwO, const float* xi, const float* yi, const float* rhwI, D3DCOLOR color)
    {
        MenuVert v[(kCircleSegs + 1) * 2]{};
        for (int i = 0; i <= kCircleSegs; ++i)
        {
            v[i * 2] = { xo[i], yo[i], 0.f, rhwO[i], color };
            v[i * 2 + 1] = { xi[i], yi[i], 0.f, rhwI[i], color };
        }
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, kCircleSegs * 2, v, sizeof(MenuVert));
    }

    bool ReadFileBytes(const wchar_t* path, std::vector<unsigned char>& out)
    {
        HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 8 * 1024 * 1024)
        {
            CloseHandle(h);
            return false;
        }
        out.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        const BOOL ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
        CloseHandle(h);
        return ok && got == out.size();
    }

    bool ExtractVpkFile(const wchar_t* dirVpk, const char* rel, std::vector<unsigned char>& out)
    {
        std::vector<unsigned char> raw;
        if (!ReadFileBytes(dirVpk, raw) || raw.size() < 32)
            return false;
        unsigned sig = 0, ver = 0, treeSize = 0;
        memcpy(&sig, raw.data(), 4);
        memcpy(&ver, raw.data() + 4, 4);
        memcpy(&treeSize, raw.data() + 8, 4);
        if (sig != 0x55AA1234)
            return false;
        size_t header = (ver == 2) ? 28u : 12u;
        if (header + treeSize > raw.size())
            return false;
        const unsigned char* tree = raw.data() + header;
        size_t i = 0;
        auto readZ = [&]() -> std::string {
            std::string s;
            while (i < treeSize && tree[i])
            {
                s.push_back(static_cast<char>(tree[i]));
                ++i;
            }
            if (i < treeSize)
                ++i;
            return s;
        };
        std::string want = rel;
        for (char& c : want)
        {
            if (c == '\\')
                c = '/';
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        }
        unsigned archive = 0x7FFF, offset = 0, length = 0, preload = 0;
        bool found = false;
        std::vector<unsigned char> preloadBytes;
        while (i < treeSize)
        {
            const std::string ext = readZ();
            if (ext.empty())
                break;
            while (i < treeSize)
            {
                const std::string path = readZ();
                if (path.empty())
                    break;
                while (i < treeSize)
                {
                    const std::string name = readZ();
                    if (name.empty())
                        break;
                    if (i + 18 > treeSize)
                        return false;
                    unsigned crc = 0;
                    unsigned short pre = 0, arch = 0, term = 0;
                    unsigned off = 0, len = 0;
                    memcpy(&crc, tree + i, 4);
                    memcpy(&pre, tree + i + 4, 2);
                    memcpy(&arch, tree + i + 6, 2);
                    memcpy(&off, tree + i + 8, 4);
                    memcpy(&len, tree + i + 12, 4);
                    memcpy(&term, tree + i + 16, 2);
                    i += 18;
                    const unsigned char* prePtr = tree + i;
                    i += pre;
                    std::string key = path + "/" + name + "." + ext;
                    for (char& c : key)
                    {
                        if (c == '\\')
                            c = '/';
                        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                    }
                    if (!found && key == want)
                    {
                        found = true;
                        archive = arch;
                        offset = off;
                        length = len;
                        preload = pre;
                        preloadBytes.assign(prePtr, prePtr + pre);
                    }
                    (void)crc;
                    (void)term;
                }
            }
        }
        if (!found || length == 0)
            return false;
        if (archive == 0x7FFF)
        {
            out.assign(preloadBytes.begin(), preloadBytes.begin() + (std::min)(preloadBytes.size(), static_cast<size_t>(length)));
            return !out.empty();
        }
        std::wstring dataPath(dirVpk);
        const size_t under = dataPath.rfind(L"_dir.vpk");
        if (under == std::wstring::npos)
            return false;
        wchar_t num[16]{};
        swprintf_s(num, L"_%03u.vpk", archive);
        dataPath.replace(under, wcslen(L"_dir.vpk"), num);
        HANDLE h = CreateFileW(dataPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        LARGE_INTEGER pos{};
        pos.QuadPart = offset;
        if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN))
        {
            CloseHandle(h);
            return false;
        }
        out.resize(length);
        if (preload > 0 && preload <= length)
            memcpy(out.data(), preloadBytes.data(), preload);
        DWORD got = 0;
        const DWORD need = length - preload;
        const BOOL ok = need == 0 || ReadFile(h, out.data() + preload, need, &got, nullptr);
        CloseHandle(h);
        return ok && (need == 0 || got == need);
    }

    using bmvr::gamefiles::DecodeDxt5Alpha;
    using bmvr::gamefiles::DecodeDxtColors;

    size_t MipByteSize(unsigned format, int w, int h)
    {
        w = (std::max)(1, w);
        h = (std::max)(1, h);
        if (format == 13)
            return static_cast<size_t>(((w + 3) / 4) * ((h + 3) / 4) * 8);
        if (format == 14 || format == 15)
            return static_cast<size_t>(((w + 3) / 4) * ((h + 3) / 4) * 16);
        if (format == 3)
            return static_cast<size_t>(w) * static_cast<size_t>(h) * 3u;
        return static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    }

    bool DecodeVtfToBgra(const std::vector<unsigned char>& vtf, int& w, int& h,
        std::vector<unsigned char>& bgra, unsigned* formatOut)
    {
        if (vtf.size() < 80 || memcmp(vtf.data(), "VTF\0", 4) != 0)
            return false;
        unsigned headerSize = 0, format = 0;
        unsigned short vw = 0, vh = 0, frames = 1;
        memcpy(&headerSize, vtf.data() + 12, 4);
        memcpy(&vw, vtf.data() + 16, 2);
        memcpy(&vh, vtf.data() + 18, 2);
        memcpy(&frames, vtf.data() + 24, 2);
        memcpy(&format, vtf.data() + 52, 4);
        const unsigned char mipCount = vtf.size() > 56 ? vtf[56] : 1;
        if (formatOut)
            *formatOut = format;
        w = vw;
        h = vh;
        if (w <= 0 || h <= 0 || w > 2048 || h > 2048)
            return false;
        if (format != 0 && format != 3 && format != 11 && format != 12 && format != 13 && format != 15)
            return false;
        unsigned verMinor = 0;
        memcpy(&verMinor, vtf.data() + 8, 4);
        unsigned imageOff = headerSize;
        // v7.2 and older have no resource list: the low-res thumbnail (DXT1,
        // usually 16x16) sits between the header and the mips. Not skipping it
        // shifted ammo_grenade_satchel (v7.2) by 32 px, wrapped and clipped.
        if (verMinor < 3)
        {
            int lowFmt = -1;
            memcpy(&lowFmt, vtf.data() + 57, 4);
            const int lw = vtf[61], lh = vtf[62];
            if (lowFmt >= 0 && lw > 0 && lh > 0)
                imageOff += static_cast<unsigned>(MipByteSize(static_cast<unsigned>(lowFmt), lw, lh));
        }
        else if (headerSize >= 80 && vtf.size() >= headerSize)
        {
            unsigned numRes = 0;
            memcpy(&numRes, vtf.data() + 68, 4);
            if (numRes > 0 && numRes < 16)
            {
                const size_t resBase = headerSize - static_cast<size_t>(numRes) * 8u;
                for (unsigned r = 0; r < numRes; ++r)
                {
                    const size_t e = resBase + r * 8u;
                    if (e + 8 > vtf.size())
                        break;
                    if (vtf[e] == 0x30)
                    {
                        memcpy(&imageOff, vtf.data() + e + 4, 4);
                        break;
                    }
                }
            }
        }
        size_t skip = 0;
        for (int m = mipCount - 1; m >= 1; --m)
        {
            const int mw = (std::max)(1, w >> m);
            const int mh = (std::max)(1, h >> m);
            skip += MipByteSize(format, mw, mh) * (std::max)(1, static_cast<int>(frames));
        }
        const size_t bytes = MipByteSize(format, w, h);
        if (imageOff + skip + bytes > vtf.size())
            return false;
        const unsigned char* src = vtf.data() + imageOff + skip;
        bgra.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
        if (format == 12)
        {
            memcpy(bgra.data(), src, bytes);
            return true;
        }
        if (format == 0)
        {
            for (int i = 0; i < w * h; ++i)
            {
                bgra[i * 4 + 0] = src[i * 4 + 2];
                bgra[i * 4 + 1] = src[i * 4 + 1];
                bgra[i * 4 + 2] = src[i * 4 + 0];
                bgra[i * 4 + 3] = src[i * 4 + 3];
            }
            return true;
        }
        if (format == 11)
        {
            for (int i = 0; i < w * h; ++i)
            {
                bgra[i * 4 + 0] = src[i * 4 + 3];
                bgra[i * 4 + 1] = src[i * 4 + 2];
                bgra[i * 4 + 2] = src[i * 4 + 1];
                bgra[i * 4 + 3] = src[i * 4 + 0];
            }
            return true;
        }
        if (format == 3)
        {
            for (int i = 0; i < w * h; ++i)
            {
                bgra[i * 4 + 0] = src[i * 3 + 0];
                bgra[i * 4 + 1] = src[i * 3 + 1];
                bgra[i * 4 + 2] = src[i * 3 + 2];
                bgra[i * 4 + 3] = 255;
            }
            return true;
        }
        const bool dxt1 = (format == 13);
        const int bw = (w + 3) / 4;
        const int bh = (h + 3) / 4;
        const int blockBytes = dxt1 ? 8 : 16;
        for (int by = 0; by < bh; ++by)
        {
            for (int bx = 0; bx < bw; ++bx)
            {
                const unsigned char* block = src + (static_cast<size_t>(by) * bw + bx) * blockBytes;
                unsigned char px[16][4]{};
                unsigned char alpha[16];
                if (dxt1)
                {
                    DecodeDxtColors(block, px, true);
                }
                else
                {
                    DecodeDxt5Alpha(block, alpha);
                    DecodeDxtColors(block + 8, px, false);
                    for (int i = 0; i < 16; ++i)
                        px[i][3] = alpha[i];
                }
                for (int py = 0; py < 4; ++py)
                {
                    const int y = by * 4 + py;
                    if (y >= h)
                        break;
                    for (int px_ = 0; px_ < 4; ++px_)
                    {
                        const int x = bx * 4 + px_;
                        if (x >= w)
                            break;
                        memcpy(bgra.data() + (static_cast<size_t>(y) * w + x) * 4, px[py * 4 + px_], 4);
                    }
                }
            }
        }
        return true;
    }

    void CropBgraToAlpha(int& w, int& h, std::vector<unsigned char>& bgra)
    {
        if (w <= 0 || h <= 0 || bgra.size() < static_cast<size_t>(w) * h * 4u)
            return;
        int minx = w, miny = h, maxx = -1, maxy = -1;
        for (int y = 0; y < h; ++y)
        {
            const unsigned char* row = bgra.data() + static_cast<size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x)
            {
                if (row[x * 4 + 3] <= 24)
                    continue;
                if (x < minx) minx = x;
                if (y < miny) miny = y;
                if (x > maxx) maxx = x;
                if (y > maxy) maxy = y;
            }
        }
        if (maxx < minx || maxy < miny)
            return;
        minx = (std::max)(0, minx - 2);
        miny = (std::max)(0, miny - 2);
        maxx = (std::min)(w - 1, maxx + 2);
        maxy = (std::min)(h - 1, maxy + 2);
        const int nw = maxx - minx + 1;
        const int nh = maxy - miny + 1;
        if (nw >= w && nh >= h)
            return;
        std::vector<unsigned char> cropped(static_cast<size_t>(nw) * nh * 4u);
        for (int y = 0; y < nh; ++y)
        {
            memcpy(cropped.data() + static_cast<size_t>(y) * nw * 4,
                bgra.data() + (static_cast<size_t>(miny + y) * w + minx) * 4,
                static_cast<size_t>(nw) * 4u);
        }
        bgra.swap(cropped);
        w = nw;
        h = nh;
    }

    // HUD VTFs are authored for a 1080p 2D overlay. The wheel bilinear-upscales
    // until the long edge is at least 512 (cap 1024). Wrist icons sit on the
    // hand, so they need the short edge at 768 (cap 2048) and a sharper kernel.
    void UpscaleBgraForVr(int& w, int& h, std::vector<unsigned char>& bgra, bool wrist = false)
    {
        if (w <= 0 || h <= 0 || bgra.size() < static_cast<size_t>(w) * h * 4u)
            return;
        int scale = 1;
        if (wrist)
        {
            constexpr int kMinShort = 768;
            constexpr int kMaxLong = 2048;
            while ((std::min)(w, h) * scale < kMinShort
                && (std::max)(w, h) * scale * 2 <= kMaxLong)
                scale *= 2;
        }
        else
        {
            constexpr int kMinLong = 512;
            constexpr int kMaxLong = 1024;
            while ((std::max)(w, h) * scale < kMinLong
                && (std::max)(w, h) * scale * 2 <= kMaxLong)
                scale *= 2;
        }
        if (scale <= 1)
            return;
        const int nw = w * scale;
        const int nh = h * scale;
        std::vector<unsigned char> dst(static_cast<size_t>(nw) * nh * 4u);
        const float sx = static_cast<float>(w) / static_cast<float>(nw);
        const float sy = static_cast<float>(h) / static_cast<float>(nh);
        auto at = [&](int x, int y, int c) -> float {
            if (x < 0) x = 0;
            if (y < 0) y = 0;
            if (x >= w) x = w - 1;
            if (y >= h) y = h - 1;
            return static_cast<float>(bgra[(static_cast<size_t>(y) * w + x) * 4 + c]);
        };
        auto catmull = [](float t, float p0, float p1, float p2, float p3) {
            const float t2 = t * t;
            const float t3 = t2 * t;
            return 0.5f * ((2.f * p1) + (-p0 + p2) * t
                + (2.f * p0 - 5.f * p1 + 4.f * p2 - p3) * t2
                + (-p0 + 3.f * p1 - 3.f * p2 + p3) * t3);
        };
        for (int y = 0; y < nh; ++y)
        {
            const float fy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
            const int y1 = static_cast<int>(floorf(fy));
            const float ty = fy - static_cast<float>(y1);
            for (int x = 0; x < nw; ++x)
            {
                const float fx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
                const int x1 = static_cast<int>(floorf(fx));
                const float tx = fx - static_cast<float>(x1);
                unsigned char* out = dst.data() + (static_cast<size_t>(y) * nw + x) * 4;
                for (int c = 0; c < 4; ++c)
                {
                    float v;
                    if (wrist)
                    {
                        float col[4];
                        for (int ky = 0; ky < 4; ++ky)
                        {
                            col[ky] = catmull(tx,
                                at(x1 - 1, y1 - 1 + ky, c),
                                at(x1,     y1 - 1 + ky, c),
                                at(x1 + 1, y1 - 1 + ky, c),
                                at(x1 + 2, y1 - 1 + ky, c));
                        }
                        v = catmull(ty, col[0], col[1], col[2], col[3]);
                    }
                    else
                    {
                        const float v0 = at(x1, y1, c) + (at(x1 + 1, y1, c) - at(x1, y1, c)) * tx;
                        const float v1 = at(x1, y1 + 1, c) + (at(x1 + 1, y1 + 1, c) - at(x1, y1 + 1, c)) * tx;
                        v = v0 + (v1 - v0) * ty;
                    }
                    const int iv = static_cast<int>(v + 0.5f);
                    out[c] = static_cast<unsigned char>(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
                }
            }
        }
        Game::logMsg("HUD icon upscale %dx%d -> %dx%d wrist=%d", w, h, nw, nh, wrist ? 1 : 0);
        bgra.swap(dst);
        w = nw;
        h = nh;
    }

    // White-on-alpha heater shield matching Blue Shift's CHudArmor icon, used
    // when the bshift VPK is missing. Same 128px canvas as their overlay.
    void RasterizeHeaterShield(int w, int h, std::vector<unsigned char>& bgra)
    {
        bgra.assign(static_cast<size_t>(w) * h * 4u, 0);
        const float cx = (w - 1) * 0.5f;
        const float top = h * 0.08f;
        const float bot = h * 0.92f;
        const float mid = top + (bot - top) * 0.38f;
        const float hwTop = w * 0.32f;
        for (int y = 0; y < h; ++y)
        {
            for (int x = 0; x < w; ++x)
            {
                float cover = 0.f;
                for (int sy = 0; sy < 2; ++sy)
                {
                    for (int sx = 0; sx < 2; ++sx)
                    {
                        const float px = static_cast<float>(x) + (sx + 0.5f) * 0.5f;
                        const float py = static_cast<float>(y) + (sy + 0.5f) * 0.5f;
                        if (py < top || py > bot)
                            continue;
                        float hw = hwTop;
                        if (py > mid)
                        {
                            const float t = (py - mid) / (bot - mid);
                            hw = hwTop * (1.f - t * t);
                        }
                        if (fabsf(px - cx) <= hw)
                            cover += 0.25f;
                    }
                }
                if (cover <= 0.f)
                    continue;
                const int o = (y * w + x) * 4;
                bgra[o + 0] = 255;
                bgra[o + 1] = 255;
                bgra[o + 2] = 255;
                bgra[o + 3] = static_cast<unsigned char>(cover * 255.f + 0.5f);
            }
        }
    }

    bool UploadBgraTexture(IDirect3DDevice9* device, int w, int h,
        const std::vector<unsigned char>& bgra, IDirect3DTexture9** out)
    {
        *out = nullptr;
        if (!device || w <= 0 || h <= 0)
            return false;
        IDirect3DTexture9* sys = nullptr;
        IDirect3DTexture9* gpu = nullptr;
        if (FAILED(device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)) || !sys)
            return false;
        D3DLOCKED_RECT lr{};
        if (FAILED(sys->LockRect(0, &lr, nullptr, 0)))
        {
            sys->Release();
            return false;
        }
        auto* dst = static_cast<unsigned char*>(lr.pBits);
        for (int y = 0; y < h; ++y)
            memcpy(dst + y * lr.Pitch, bgra.data() + static_cast<size_t>(y) * w * 4, static_cast<size_t>(w) * 4u);
        sys->UnlockRect(0);
        if (FAILED(device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gpu, nullptr)) || !gpu)
        {
            sys->Release();
            return false;
        }
        const HRESULT hr = device->UpdateTexture(sys, gpu);
        sys->Release();
        if (FAILED(hr))
        {
            gpu->Release();
            return false;
        }
        *out = gpu;
        return true;
    }

    IDirect3DTexture9* g_WeaponIconTex[KindCount]{};
    IDirect3DDevice9* g_WeaponIconDevice = nullptr;
    bool g_WeaponIconTried = false;
    bool g_WeaponIconBlueShift = false;

    void RemapHevAmberToCalhoun(std::vector<unsigned char>& bgra);


    // HEV HUD silhouettes are orange. Blue Shift / Azure Sheep use Calhoun
    // blue (same RGB as the pause-menu cursor). R↔B swap maps (255,176,0) to
    // (0,176,255), next to Calhoun (64,168,255). Skip if the atlas is
    // already blue-dominant so a native bshift VTF is left alone.
    void RemapHevAmberToCalhoun(std::vector<unsigned char>& bgra)
    {
        unsigned long long sumR = 0, sumB = 0, n = 0;
        for (size_t i = 0; i + 3 < bgra.size(); i += 4)
        {
            if (bgra[i + 3] < 16)
                continue;
            sumB += bgra[i];
            sumR += bgra[i + 2];
            ++n;
        }
        if (n == 0 || sumB >= sumR)
            return;
        for (size_t i = 0; i + 3 < bgra.size(); i += 4)
            std::swap(bgra[i], bgra[i + 2]);
    }

    struct WheelPalette
    {
        D3DCOLOR fillHover;
        D3DCOLOR fillIdle;
        D3DCOLOR fillDryHover;
        D3DCOLOR fillDryIdle;
        D3DCOLOR frameHover;
        D3DCOLOR frameEquipped;
        D3DCOLOR frameIdle;
        D3DCOLOR frameDryHover;
        D3DCOLOR frameDryIdle;
        D3DCOLOR glow;
        D3DCOLOR glowDry;
        D3DCOLOR tintHover;
        D3DCOLOR tintIdle;
        D3DCOLOR tintDryHover;
        D3DCOLOR tintDryIdle;
        D3DCOLOR glyphHover;
        D3DCOLOR glyphIdle;
        D3DCOLOR glyphDryHover;
        D3DCOLOR glyphDryIdle;
    };

    WheelPalette MakeWheelPalette()
    {
        WheelPalette p{};
        // Empty-clip warning stays red in both campaigns.
        p.fillDryHover = D3DCOLOR_ARGB(220, 72, 16, 12);
        p.fillDryIdle = D3DCOLOR_ARGB(190, 42, 10, 8);
        p.frameDryHover = D3DCOLOR_XRGB(255, 120, 90);
        p.frameDryIdle = D3DCOLOR_XRGB(255, 56, 40);
        p.glowDry = D3DCOLOR_ARGB(170, 255, 90, 70);
        p.tintDryHover = D3DCOLOR_XRGB(255, 170, 150);
        p.tintDryIdle = D3DCOLOR_XRGB(255, 72, 56);
        p.glyphDryHover = D3DCOLOR_XRGB(255, 160, 140);
        p.glyphDryIdle = D3DCOLOR_XRGB(255, 72, 56);
        if (bmvr::UseBlueHud())
        {
            p.fillHover = D3DCOLOR_ARGB(210, 10, 28, 52);
            p.fillIdle = D3DCOLOR_ARGB(170, 6, 14, 28);
            p.frameHover = D3DCOLOR_XRGB(64, 168, 255);
            p.frameEquipped = D3DCOLOR_XRGB(64, 168, 255);
            p.frameIdle = D3DCOLOR_ARGB(255, 64, 168, 255);
            p.glow = D3DCOLOR_ARGB(255, 90, 190, 255);
            p.tintHover = D3DCOLOR_XRGB(255, 255, 255);
            // HL2VR scheme FgColor analog: Calhoun blue at the same 180 alpha.
            p.tintIdle = D3DCOLOR_ARGB(180, 64, 168, 255);
            // Icons are already Calhoun-blue; a red multiply would go purple.
            p.tintDryHover = D3DCOLOR_XRGB(210, 180, 190);
            p.tintDryIdle = D3DCOLOR_XRGB(140, 110, 130);
            p.glyphHover = D3DCOLOR_XRGB(200, 230, 255);
            p.glyphIdle = D3DCOLOR_XRGB(64, 168, 255);
        }
        else
        {
            p.fillHover = D3DCOLOR_ARGB(210, 48, 36, 10);
            p.fillIdle = D3DCOLOR_ARGB(170, 14, 12, 8);
            p.frameHover = D3DCOLOR_XRGB(255, 196, 32);
            p.frameEquipped = D3DCOLOR_XRGB(255, 184, 16);
            p.frameIdle = D3DCOLOR_ARGB(255, 255, 184, 16);
            p.glow = D3DCOLOR_ARGB(255, 255, 200, 56);
            p.tintHover = D3DCOLOR_XRGB(255, 255, 255);
            p.tintIdle = D3DCOLOR_XRGB(255, 255, 255);
            p.glyphHover = D3DCOLOR_XRGB(255, 255, 200);
            p.glyphIdle = D3DCOLOR_XRGB(255, 176, 0);
        }
        return p;
    }

    void ReleaseHudIconCache();
    void InvalidateIconPreload();
    void KickIconPreload();

    void ReleaseWeaponIcons()
    {
        InvalidateIconPreload();
        for (int i = 0; i < KindCount; ++i)
        {
            if (g_WeaponIconTex[i])
            {
                g_WeaponIconTex[i]->Release();
                g_WeaponIconTex[i] = nullptr;
            }
        }
        g_WeaponIconDevice = nullptr;
        g_WeaponIconTried = false;
        g_WeaponIconBlueShift = false;
        ReleaseHudIconCache();
    }

    std::vector<std::wstring> HudVpkPaths()
    {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dir.resize(slash);
        const wchar_t* names[] = {
            L"\\bms\\bms_textures_dir.vpk",
            L"\\bms\\bms_misc_dir.vpk",
            L"\\bms\\bms_materials_dir.vpk",
            L"\\bms_textures_dir.vpk",
            L"\\bms_misc_dir.vpk"
        };
        std::vector<std::wstring> out;
        for (const wchar_t* n : names)
        {
            std::wstring p = dir + n;
            if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES)
                out.push_back(std::move(p));
        }
        return out;
    }

    std::vector<std::wstring> BlueShiftHudVpkPaths()
    {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dir.resize(slash);
        const wchar_t* names[] = {
            L"\\bshift\\bshift_materials_dir.vpk",
            L"\\bshift\\bshift_misc_dir.vpk",
            L"\\bshift_materials_dir.vpk"
        };
        std::vector<std::wstring> out;
        for (const wchar_t* n : names)
        {
            std::wstring p = dir + n;
            if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES)
                out.push_back(std::move(p));
        }
        return out;
    }

    bool ExtractHudVtfByName(const std::vector<std::wstring>& vpks, const char* name,
        std::vector<unsigned char>& vtf)
    {
        if (!name || !*name)
            return false;
        char rels[4][96]{};
        sprintf_s(rels[0], "materials/vgui/hud/%s", name);
        sprintf_s(rels[1], "materials/vgui/hud/weapons/%s", name);
        sprintf_s(rels[2], "materials/hud/%s", name);
        const char* bare = name;
        if (strncmp(name, "weapon_", 7) == 0)
            bare = name + 7;
        sprintf_s(rels[3], "materials/vgui/hud/%s", bare);
        auto search = [&](const std::vector<std::wstring>& list) -> bool {
            for (const auto& vpk : list)
            {
                for (const auto& rel : rels)
                {
                    if (rel[0] && ExtractVpkFile(vpk.c_str(), rel, vtf))
                        return true;
                }
            }
            return false;
        };
        // Blue Shift replaces the HEV figure with a heater shield at the same
        // overlay path (scripts/hudlayout.res SuitTexture). Search bshift VPKs
        // first so the wrist HUD does not keep the base-game suit icon.
        if (bmvr::IsBlueShift() && _stricmp(name, "hud_hev_overlay.vtf") == 0)
        {
            if (search(BlueShiftHudVpkPaths()))
                return true;
        }
        return search(vpks);
    }

    bool ExtractHudVtf(const std::vector<std::wstring>& vpks, WeaponKind kind,
        std::vector<unsigned char>& vtf)
    {
        return ExtractHudVtfByName(vpks, HudVtfNameForKind(kind), vtf);
    }

    enum class PrepKind { Weapon, Hud };

    struct PrepBlob
    {
        PrepKind kind = PrepKind::Hud;
        int weaponKind = 0;
        char name[64]{};
        int w = 0;
        int h = 0;
        int generation = 0;
        std::vector<unsigned char> bgra;
    };

    std::mutex g_prepMu;
    std::vector<PrepBlob> g_prepQueue;
    std::atomic<int> g_prepGen{ 0 };
    int g_prepSignaledGen = -1;
    bool g_prepBlue = false;
    HANDLE g_prepEvent = nullptr;
    std::atomic<bool> g_prepThreadUp{ false };

    void InvalidateIconPreload()
    {
        g_prepGen.fetch_add(1, std::memory_order_acq_rel);
        std::lock_guard<std::mutex> lock(g_prepMu);
        g_prepQueue.clear();
        g_prepSignaledGen = -1;
    }

    bool PrepareHudBgra(const std::vector<std::wstring>& vpks, const char* name, bool wantBlue,
        bool wrist, int& w, int& h, std::vector<unsigned char>& bgra)
    {
        std::vector<unsigned char> vtf;
        if (!ExtractHudVtfByName(vpks, name, vtf))
        {
            if (bmvr::IsBlueShift() && name && _stricmp(name, "hud_hev_overlay.vtf") == 0)
            {
                w = 128;
                h = 128;
                RasterizeHeaterShield(w, h, bgra);
                CropBgraToAlpha(w, h, bgra);
                UpscaleBgraForVr(w, h, bgra, true);
                return true;
            }
            Game::logMsg("HUD icon preload missing %s", name ? name : "");
            return false;
        }
        unsigned format = 0;
        if (!DecodeVtfToBgra(vtf, w, h, bgra, &format))
        {
            Game::logMsg("HUD icon preload decode fail %s fmt=%u", name, format);
            return false;
        }
        CropBgraToAlpha(w, h, bgra);
        if (wantBlue)
            RemapHevAmberToCalhoun(bgra);
        UpscaleBgraForVr(w, h, bgra, wrist);
        return w > 0 && h > 0 && !bgra.empty();
    }

    bool PrepStillCurrent(int gen)
    {
        return gen == g_prepGen.load(std::memory_order_acquire);
    }

    void EnqueuePrep(PrepBlob&& blob)
    {
        std::lock_guard<std::mutex> lock(g_prepMu);
        if (blob.generation != g_prepGen.load(std::memory_order_acquire))
            return;
        g_prepQueue.push_back(std::move(blob));
    }

    void PreloadIconsJob(int gen, bool wantBlue)
    {
        const auto vpks = HudVpkPaths();
        if (vpks.empty())
            Game::logMsg("HUD icon preload: no bms_*_dir.vpk next to bms.exe");
        int weapons = 0;
        for (int k = 1; k < KindCount && PrepStillCurrent(gen); ++k)
        {
            const char* name = HudVtfNameForKind(static_cast<WeaponKind>(k));
            if (!name)
                continue;
            PrepBlob blob;
            blob.kind = PrepKind::Weapon;
            blob.weaponKind = k;
            blob.generation = gen;
            if (!PrepareHudBgra(vpks, name, wantBlue, false, blob.w, blob.h, blob.bgra))
                continue;
            EnqueuePrep(std::move(blob));
            ++weapons;
        }
        const char* hudNames[] = {
            "hud_health_overlay.vtf",
            "hud_hev_overlay.vtf",
            "damage_drown.vtf",
            "ammo_357.vtf",
            "ammo_buckshot.vtf",
            "ammo_bolt.vtf",
            "ammo_energy.vtf",
            "ammo_grenade_rpg.vtf",
            "ammo_grenade_hornet.vtf",
            "ammo_grenade_frag.vtf",
            "ammo_grenade_satchel.vtf",
            "ammo_grenade_tripmine.vtf",
            "ammo_snark.vtf",
            "ammo_9mm.vtf",
            "ammo_grenade_mp5.vtf"
        };
        int hud = 0;
        for (const char* name : hudNames)
        {
            if (!PrepStillCurrent(gen))
                break;
            PrepBlob blob;
            blob.kind = PrepKind::Hud;
            blob.generation = gen;
            strncpy_s(blob.name, name, _TRUNCATE);
            if (!PrepareHudBgra(vpks, name, wantBlue, true, blob.w, blob.h, blob.bgra))
                continue;
            EnqueuePrep(std::move(blob));
            ++hud;
        }
        if (PrepStillCurrent(gen))
            Game::logMsg("HUD icon preload ready weapons=%d hud=%d", weapons, hud);
    }

    DWORD WINAPI IconPreloadThread(void*)
    {
        for (;;)
        {
            WaitForSingleObject(g_prepEvent, INFINITE);
            int gen = 0;
            bool blue = false;
            {
                std::lock_guard<std::mutex> lock(g_prepMu);
                gen = g_prepGen.load(std::memory_order_acquire);
                blue = g_prepBlue;
            }
            PreloadIconsJob(gen, blue);
        }
    }

    void KickIconPreload()
    {
        std::lock_guard<std::mutex> lock(g_prepMu);
        if (!g_prepEvent)
            g_prepEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!g_prepEvent)
            return;
        if (!g_prepThreadUp.load(std::memory_order_relaxed))
        {
            HANDLE thread = CreateThread(nullptr, 0, IconPreloadThread, nullptr, 0, nullptr);
            if (!thread)
                return;
            CloseHandle(thread);
            g_prepThreadUp.store(true, std::memory_order_relaxed);
        }
        g_prepBlue = bmvr::UseBlueHud();
        const int gen = g_prepGen.load(std::memory_order_acquire);
        if (g_prepSignaledGen == gen)
            return;
        g_prepSignaledGen = gen;
        SetEvent(g_prepEvent);
    }

    // Name-keyed cache for HUD icons the wrist HUD asks for by filename
    // (health cross, HEV figure, ammo types). Separate from the weapon-kind
    // array above because those are indexed by WeaponKind.
    struct HudIconEntry
    {
        char name[64]{};
        IDirect3DTexture9* tex = nullptr;
    };
    constexpr int kHudIconCacheMax = 32;
    HudIconEntry g_HudIconCache[kHudIconCacheMax]{};
    int g_HudIconCount = 0;
    IDirect3DDevice9* g_HudIconDevice = nullptr;
    bool g_HudIconBlueShift = false;

    void StoreHudTexture(const char* name, IDirect3DTexture9* tex, bool wantBlue)
    {
        if (!name || !tex)
            return;
        for (int i = 0; i < g_HudIconCount; ++i)
        {
            if (_stricmp(g_HudIconCache[i].name, name) == 0)
            {
                if (g_HudIconCache[i].tex)
                    g_HudIconCache[i].tex->Release();
                g_HudIconCache[i].tex = tex;
                return;
            }
        }
        if (g_HudIconCount >= kHudIconCacheMax)
        {
            tex->Release();
            return;
        }
        HudIconEntry& entry = g_HudIconCache[g_HudIconCount++];
        strncpy_s(entry.name, name, _TRUNCATE);
        entry.tex = tex;
        g_HudIconBlueShift = wantBlue;
    }

    void DrainOneHudIconUpload(IDirect3DDevice9* device)
    {
        if (!device)
            return;
        const bool wantBlue = bmvr::UseBlueHud();
        if ((g_WeaponIconDevice && g_WeaponIconDevice != device)
            || ((g_WeaponIconDevice || g_HudIconCount > 0) && g_WeaponIconBlueShift != wantBlue))
            ReleaseWeaponIcons();
        g_WeaponIconDevice = device;
        g_HudIconDevice = device;
        g_WeaponIconBlueShift = wantBlue;
        g_HudIconBlueShift = wantBlue;
        KickIconPreload();

        PrepBlob blob;
        {
            std::lock_guard<std::mutex> lock(g_prepMu);
            const int gen = g_prepGen.load(std::memory_order_acquire);
            while (!g_prepQueue.empty() && g_prepQueue.front().generation != gen)
                g_prepQueue.erase(g_prepQueue.begin());
            if (g_prepQueue.empty())
                return;
            blob = std::move(g_prepQueue.front());
            g_prepQueue.erase(g_prepQueue.begin());
        }
        IDirect3DTexture9* tex = nullptr;
        if (!UploadBgraTexture(device, blob.w, blob.h, blob.bgra, &tex) || !tex)
        {
            Game::logMsg("HUD icon upload fail kind=%d %s %dx%d",
                static_cast<int>(blob.kind), blob.name, blob.w, blob.h);
            return;
        }
        switch (blob.kind)
        {
        case PrepKind::Weapon:
            if (blob.weaponKind > 0 && blob.weaponKind < KindCount)
            {
                if (g_WeaponIconTex[blob.weaponKind])
                    g_WeaponIconTex[blob.weaponKind]->Release();
                g_WeaponIconTex[blob.weaponKind] = tex;
                Game::logMsg("Weapon icon uploaded kind=%d %dx%d", blob.weaponKind, blob.w, blob.h);
            }
            else
                tex->Release();
            break;
        case PrepKind::Hud:
            StoreHudTexture(blob.name, tex, wantBlue);
            Game::logMsg("Wrist HUD icon uploaded %s %dx%d", blob.name, blob.w, blob.h);
            break;
        }
    }

    void EnsureWeaponIcons(IDirect3DDevice9* device)
    {
        if (!device)
            return;
        const bool wantBlue = bmvr::UseBlueHud();
        if (g_WeaponIconDevice && g_WeaponIconDevice != device)
            ReleaseWeaponIcons();
        if (g_WeaponIconDevice && g_WeaponIconBlueShift != wantBlue)
            ReleaseWeaponIcons();
        g_WeaponIconDevice = device;
        g_WeaponIconBlueShift = wantBlue;
        KickIconPreload();
    }

    void ReleaseHudIconCache()
    {
        for (int i = 0; i < g_HudIconCount; ++i)
        {
            if (g_HudIconCache[i].tex)
                g_HudIconCache[i].tex->Release();
            g_HudIconCache[i] = HudIconEntry{};
        }
        g_HudIconCount = 0;
        g_HudIconDevice = nullptr;
        g_HudIconBlueShift = false;
    }

    void DrawKindIcon(IDirect3DDevice9* device, float x, float y, float s, WeaponKind kind, D3DCOLOR color)
    {
        switch (kind)
        {
        case KindCrowbar:
            MenuQuad(device, x - s * 1.6f, y - s * 0.18f, s * 3.2f, s * 0.36f, color);
            MenuQuad(device, x + s * 1.1f, y - s * 0.55f, s * 0.7f, s * 0.9f, color);
            break;
        case KindGlock:
            MenuQuad(device, x - s * 1.1f, y - s * 0.22f, s * 2.4f, s * 0.44f, color);
            MenuQuad(device, x - s * 0.55f, y - s * 0.22f, s * 0.4f, s * 1.15f, color);
            break;
        case KindRevolver:
            MenuQuad(device, x - s * 1.2f, y - s * 0.28f, s * 2.6f, s * 0.55f, color);
            MenuQuad(device, x + s * 0.7f, y - s * 0.55f, s * 0.7f, s * 0.7f, color);
            break;
        case KindMp5:
            MenuQuad(device, x - s * 1.6f, y - s * 0.22f, s * 3.1f, s * 0.44f, color);
            MenuQuad(device, x - s * 0.2f, y - s * 0.22f, s * 0.4f, s * 1.05f, color);
            MenuQuad(device, x - s * 1.5f, y + s * 0.15f, s * 0.9f, s * 0.28f, color);
            break;
        case KindShotgun:
            MenuQuad(device, x - s * 1.8f, y - s * 0.18f, s * 3.6f, s * 0.36f, color);
            MenuQuad(device, x - s * 0.4f, y - s * 0.18f, s * 0.45f, s * 0.95f, color);
            break;
        case KindCrossbow:
            MenuQuad(device, x - s * 1.5f, y - s * 0.12f, s * 3.0f, s * 0.24f, color);
            MenuQuad(device, x - s * 0.15f, y - s * 0.85f, s * 0.3f, s * 1.7f, color);
            break;
        case KindRpg:
            MenuQuad(device, x - s * 1.8f, y - s * 0.28f, s * 3.6f, s * 0.55f, color);
            break;
        case KindGauss:
        case KindGluon:
            MenuQuad(device, x - s * 1.3f, y - s * 0.22f, s * 2.6f, s * 0.44f, color);
            MenuQuad(device, x + s * 0.6f, y - s * 0.7f, s * 0.5f, s * 1.4f, color);
            break;
        case KindHivehand:
            MenuQuad(device, x - s * 0.9f, y - s * 0.7f, s * 1.8f, s * 1.4f, color);
            MenuQuad(device, x - s * 0.25f, y - s * 1.1f, s * 0.5f, s * 0.5f, color);
            break;
        case KindGrenade:
            MenuQuad(device, x - s * 0.55f, y - s * 0.55f, s * 1.1f, s * 1.1f, color);
            MenuQuad(device, x - s * 0.18f, y - s * 0.95f, s * 0.36f, s * 0.45f, color);
            break;
        case KindSatchel:
        case KindTripmine:
            MenuQuad(device, x - s * 0.9f, y - s * 0.45f, s * 1.8f, s * 0.9f, color);
            break;
        case KindSnark:
            MenuQuad(device, x - s * 0.7f, y - s * 0.45f, s * 1.4f, s * 0.9f, color);
            MenuQuad(device, x - s * 0.2f, y - s * 0.85f, s * 0.4f, s * 0.45f, color);
            break;
        case KindHeadcrab:
            MenuQuad(device, x - s * 0.8f, y - s * 0.45f, s * 1.6f, s * 0.9f, color);
            MenuQuad(device, x - s * 0.35f, y - s * 0.85f, s * 0.7f, s * 0.45f, color);
            break;
        default:
            MenuQuad(device, x - s * 0.7f, y - s * 0.7f, s * 1.4f, s * 1.4f, color);
            break;
        }
    }
}

IDirect3DTexture9* bmvr::AcquireHudIcon(IDirect3DDevice9* device, const char* vtfName)
{
    if (!device || !vtfName || !*vtfName)
        return nullptr;
    g_HudIconDevice = device;
    for (int i = 0; i < g_HudIconCount; ++i)
    {
        if (_stricmp(g_HudIconCache[i].name, vtfName) == 0)
            return g_HudIconCache[i].tex;
    }
    return nullptr;
}

void bmvr::KickHudIconPreload()
{
    KickIconPreload();
}

void bmvr::PumpHudIconUploads(IDirect3DDevice9* device)
{
    DrainOneHudIconUpload(device);
}

const char* bmvr::PrimaryAmmoIconVtf(const char* model, const char* net)
{
    switch (KindFromNames(model, net))
    {
    case KindRevolver: return "ammo_357.vtf";
    case KindShotgun: return "ammo_buckshot.vtf";
    case KindCrossbow: return "ammo_bolt.vtf";
    case KindGauss:
    case KindGluon: return "ammo_energy.vtf";
    case KindRpg: return "ammo_grenade_rpg.vtf";
    // Black Mesa ships no hornet .vtf, only the .vmt. The lookup fails once,
    // logs, and the counter then draws without an icon.
    case KindHivehand: return "ammo_grenade_hornet.vtf";
    case KindGrenade: return "ammo_grenade_frag.vtf";
    case KindSatchel: return "ammo_grenade_satchel.vtf";
    case KindTripmine: return "ammo_grenade_tripmine.vtf";
    case KindSnark: return "ammo_snark.vtf";
    default: return "ammo_9mm.vtf";
    }
}

const char* bmvr::SecondaryAmmoIconVtf(const char* model, const char* net)
{
    switch (KindFromNames(model, net))
    {
    case KindMp5: return "ammo_grenade_mp5.vtf";
    case KindShotgun: return "ammo_buckshot.vtf";
    default: return "ammo_grenade_frag.vtf";
    }
}

bool VR::WeaponMenuStickHeld() const
{
    if (PressedDigitalAction(m_ActionWeaponMenu))
        return true;
    if (PressedDigitalAction(m_ActionInventoryQuickSwitch))
        return true;
    return PressedDigitalAction(m_ActionResetPosition);
}

void VR::Recenter(const char* why)
{
    m_HmdOriginLatched = false;
    m_CrouchView.carryZero = false;   // explicit: the head here is the new standing height
    m_MenuPanelPoseValid = false;
    ++m_MenuOverlayEpoch;
    Game::logMsg("Recenter (%s)", why);
}

void VR::MarkLog(const char* why, const char* verdict)
{
    static int s_mark;
    ++s_mark;
    if (verdict)
    {
        Game::logMsg("========== LOG MARK #%d %s (%s) ==========", s_mark, verdict, why);
        LogThrowVerdict(verdict);
    }
    else
        Game::logMsg("========== LOG MARK #%d (%s) ==========", s_mark, why);
    bmvr::pubtrace::Dump(10.0, "log mark");   // TEMP pubtrace
    L4D2VR_RequestOpenXrHelperDebugMark(static_cast<uint32_t>(s_mark));   // helper log gets the same mark
    char text[32];
    if (verdict)
        std::snprintf(text, sizeof(text), "MARK %d: %s", s_mark, verdict);
    else
        std::snprintf(text, sizeof(text), "LOG MARK %d", s_mark);
    ShowToast(text, 1500);
}

void VR::RecenterPosition(const char* why)
{
    // The next tracking update re-latches the HMD origin (position only;
    // the latched angles are never applied), so the eye lands back on the
    // body. Stick-turn yaw and the menu panel stay as they are; a physical
    // crouch keeps its standing height.
    ReleaseHmdOriginKeepCrouch();
    Game::logMsg("Recenter position (%s)", why);
}

// Right-stick tap (HL2VR style): bare hands <-> the weapon held before.
// Holstering never changes the game's active weapon, so going back only
// re-selects when that weapon changed meanwhile (e.g. a pickup).
C_BaseEntity* VR::CarriedRpgEntity()
{
    if (!m_Game)
        return nullptr;
    Game::InventoryWeapon inv[kMaxMenuSlots]{};
    const int n = m_Game->CollectInventoryWeapons(inv, kMaxMenuSlots);
    for (int i = 0; i < n; ++i)
        if (KindFromNames(inv[i].modelName, inv[i].networkName) == KindRpg)
            return m_Game->GetClientEntity(inv[i].entityIndex);
    return nullptr;
}

void VR::EnterEmptyHands(const char* why)
{
    if (m_EmptyHands || !m_Game)
        return;
    Game::InventoryWeapon inv[kMaxMenuSlots]{};
    const int n = m_Game->CollectInventoryWeapons(inv, kMaxMenuSlots);
    if (n <= 0)
        return;
    C_BaseEntity* active = m_Game->GetActiveWeaponEntity();
    for (int i = 0; i < n; ++i)
    {
        if (m_Game->GetClientEntity(inv[i].entityIndex) != active)
            continue;
        m_WeaponMenuPrevEntity = inv[i].entityIndex;
        m_WeaponMenuPrevKind = KindFromNames(inv[i].modelName, inv[i].networkName);
        break;
    }
    m_EmptyHands = true;
    Game::logMsg("%s: hands", why);
}

void VR::UpdateEmptyAutoSwitch()
{
    if (!m_GameplayEligible || !m_Game)
        return;
    // RPG: the game counts it empty (and refuses-to-switch from then on) as soon as the last
    // rocket left the reserve, with that rocket still to fire. "Ammo depleted" waits for the shot
    // that empties the tube with nothing left behind it, like the guns' last round.
    {
        static C_BaseEntity* s_rpg = nullptr;
        static int s_lastNeed = -1, s_lastRounds = -1;
        C_BaseEntity* active = ViewmodelIsRpg() ? m_Game->GetActiveWeaponEntity() : nullptr;
        if (active != s_rpg)
        {
            s_rpg = active;
            s_lastNeed = -1;
            s_lastRounds = -1;
        }
        if (active && !bmvr::g_AutoSwitchEmpty)
        {
            int need = -1, inRel = -1;
            m_Game->ReadWeaponReloadFlags(active, need, inRel);
            const int clip = m_Game->ReadWeaponClip(active);
            const int reserve = m_Game->ReadWeaponReserve(active);
            const int rounds = reserve < 0 ? -1 : reserve + (clip > 0 ? clip : 0);
            const bool fired = (need == 1 && s_lastNeed == 0)
                || (rounds >= 0 && s_lastRounds >= 0 && rounds < s_lastRounds);
            if (fired && s_lastRounds == 0)
            {
                Hooks::s_RpgLastRocketFiredTick.store(GetTickCount() | 1u, std::memory_order_release);
                Game::logMsg("Empty auto-switch: RPG last rocket fired");
            }
            s_lastNeed = need;
            s_lastRounds = rounds;
        }
    }
    const unsigned long t = Hooks::s_EmptySwitchRefusedTick.load(std::memory_order_acquire);
    // The game asks every frame while the weapon stays empty; a recent refusal = still empty.
    // Throwables only (the hook leaves the RPG and the shotgun out).
    if (t == 0 || GetTickCount() - t > 250 || m_EmptyHands)
        return;
    // Only for the weapon in the hand now: a refusal for the weapon before must not empty the
    // hands for the next one (harness 2026-12-11).
    void* refused = Hooks::s_EmptySwitchRefusedWeapon.load(std::memory_order_relaxed);
    if (!refused || refused != m_Game->ServerActiveWeapon())
        return;
    EnterEmptyHands("Empty throwable (Switch away when empty off)");
}

void VR::ToggleEmptyHands()
{
    if (!m_EmptyHands)
    {
        EnterEmptyHands("Right-stick tap");
        if (!m_EmptyHands)
            return;
    }
    else
    {
        m_EmptyHands = false;
        const int prev = m_WeaponMenuPrevEntity;
        if (prev > 0 && m_Game->GetClientEntity(prev) != m_Game->GetActiveWeaponEntity())
            m_PendingWeaponSelect.store(prev, std::memory_order_release);
        Game::logMsg("Right-stick tap: weapon entity=%d", prev);
    }
    // No menu sound: the quick swap never opens the weapon menu.
    PulseHandHaptic(WeaponMenuHandRole(), 900, 0.35f);
}

void VR::UpdateWeaponMenu(bool stickClickHeld, float deltaMs)
{
    (void)deltaMs;
    const DWORD now = GetTickCount();
    if (!m_GameplayEligible || !m_Game || PauseUiActive() || m_SettingsOpen)
    {
        m_WeaponMenuOpen = false;
        m_WeaponMenuClickHeld = false;
        m_WeaponMenuOpenedThisHold = false;
        m_WeaponMenuLatched = false;
        m_WeaponMenuHover = -1;
        return;
    }
    // The wheel's hologram shaders: built once on a worker thread, so the
    // first open does not wait for them.
    KickWheelShaderCompile();

    if (stickClickHeld && !m_WeaponMenuClickHeld)
    {
        m_WeaponMenuClickStartMs = now;
        m_WeaponMenuOpenedThisHold = false;
    }

    if (stickClickHeld)
    {
        m_WeaponMenuClickHeld = true;
        // No wheel with 0 weapons (user 2026-11-23): nothing to pick, so no
        // menu and no buzz either.
        Game::InventoryWeapon anyWeapon{};
        // Button mapping: the mapper already waited for the hold (or the
        // action sits on a plain press): open at once.
        const DWORD openMs = m_ButtonMapActive ? 0 : kMenuHoldMs;
        if (!m_WeaponMenuOpen && (now - m_WeaponMenuClickStartMs) >= openMs
            && m_Game->CollectInventoryWeapons(&anyWeapon, 1) > 0)
        {
            m_WeaponMenuOpen = true;
            m_WeaponMenuOpenedThisHold = true;
            m_WeaponMenuLatched = false;
            m_WeaponMenuHover = -1;
            PulseHandHaptic(WeaponMenuHandRole(), 900, 0.35f);
            Game::logMsg("Weapon menu opened (right stick hold)");
        }
    }

    if (m_WeaponMenuOpen)
    {
        if (m_HmdPoseValid)
        {
            if (!m_WeaponMenuLatched)
            {
                Vector viewFwd, viewRight, viewUp;
                GetViewBasis(&viewFwd, &viewRight, &viewUp);
                Vector yawFwd = viewFwd;
                yawFwd.z = 0.f;
                if (VectorNormalize(yawFwd) <= 0.01f)
                    yawFwd = Vector(1.f, 0.f, 0.f);
                const Vector worldUp(0.f, 0.f, 1.f);
                Vector yawRight = CrossProduct(worldUp, yawFwd);
                if (yawRight.LengthSqr() < 1e-4f)
                    yawRight = viewRight;
                VectorNormalize(yawRight);

                const Vector body = MenuPlayerBody(this);
                Vector hand{};
                Vector eye{};
                {
                    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
                    hand = ControllerTrackingToWorld(body, WeaponMenuHandPosAbs());
                    eye = ControllerTrackingToWorld(body, m_HmdPosAbs);
                }

                // HL2VR OpenWeaponSelection: screen centre at
                // PrimaryHandOrigin() + yaw-forward * 4, vertical plane.
                // Opened low (hand down by the hip), an upright plane is seen
                // edge-on: tilt it back about its horizontal axis to face the
                // eye, by the angle the eye looks down at it (max 60 degrees).
                Vector menuFwd = yawFwd;
                Vector menuUp = worldUp;
                {
                    const Vector toCenter = hand + yawFwd * kMenuHandForwardHu - eye;
                    const float flat = sqrtf(toCenter.x * toCenter.x + toCenter.y * toCenter.y);
                    constexpr float kMaxTiltRad = 60.f * 3.14159265f / 180.f;
                    float tilt = (bmvr::g_WeaponMenuTilt && flat > 1.f) ? atan2f(-toCenter.z, flat) : 0.f;
                    if (tilt > kMaxTiltRad)
                        tilt = kMaxTiltRad;
                    if (tilt > 0.f)
                    {
                        const float c = cosf(tilt), sn = sinf(tilt);
                        menuFwd = yawFwd * c - worldUp * sn;   // normal along the line of sight
                        menuUp = worldUp * c + yawFwd * sn;    // top leans away
                    }
                }
                // Centre on the hand's line along the (tilted) normal: hover
                // projects the hand along it, so an offset centre put the hand
                // on the slot below (the crowbar) at open.
                const Vector center = hand + menuFwd * kMenuHandForwardHu;
                m_WeaponMenuLatchBody = body;
                m_WeaponMenuLatchWorld = center;
                m_WeaponMenuLatchDelta = m_WeaponMenuLatchWorld - body;
                m_WeaponMenuLatchHandDelta = hand - body;
                m_WeaponMenuLatchFwd = menuFwd;
                m_WeaponMenuLatchRight = yawRight;
                m_WeaponMenuLatchUp = menuUp;
                m_WeaponMenuLatchYaw = m_RotationOffsetY.load(std::memory_order_acquire);
                m_WeaponMenuLatched = true;
            }
        }

        Game::InventoryWeapon inv[kMaxMenuSlots]{};
        const int n = m_Game->CollectInventoryWeapons(inv, kMaxMenuSlots);
        C_BaseEntity* active = m_Game->GetActiveWeaponEntity();

        bool prevStillHeld = false;
        for (int i = 0; i < n; ++i)
        {
            if (inv[i].entityIndex == m_WeaponMenuPrevEntity)
            {
                prevStillHeld = true;
                break;
            }
        }
        if (!prevStillHeld)
        {
            m_WeaponMenuPrevEntity = 0;
            m_WeaponMenuPrevKind = 0;
        }
        if (!m_EmptyHands && active)
        {
            for (int i = 0; i < n; ++i)
            {
                C_BaseEntity* ent = m_Game->GetClientEntity(inv[i].entityIndex);
                if (ent != active)
                    continue;
                m_WeaponMenuPrevEntity = inv[i].entityIndex;
                m_WeaponMenuPrevKind = KindFromNames(inv[i].modelName, inv[i].networkName);
                break;
            }
        }

        for (int i = 0; i < kMaxMenuSlots; ++i)
            m_WeaponMenuSlots[i] = {};

        // Holster at origin, then only hexes for weapons you own.
        m_WeaponMenuSlots[0].planeX = 0.f;
        m_WeaponMenuSlots[0].planeY = 0.f;
        m_WeaponMenuSlots[0].hudSlot = 0;
        m_WeaponMenuSlots[0].hudPos = 0;
        m_WeaponMenuSlots[0].emptyHand = true;
        if (m_EmptyHands && m_WeaponMenuPrevEntity > 0)
        {
            m_WeaponMenuSlots[0].entityIndex = m_WeaponMenuPrevEntity;
            m_WeaponMenuSlots[0].kind = m_WeaponMenuPrevKind;
            m_WeaponMenuSlots[0].equipped = false;
            strncpy_s(m_WeaponMenuSlots[0].label, LabelForKind(
                static_cast<WeaponKind>(m_WeaponMenuPrevKind)), _TRUNCATE);
        }
        else
        {
            m_WeaponMenuSlots[0].equipped = m_EmptyHands;
            strncpy_s(m_WeaponMenuSlots[0].label, "HAND", _TRUNCATE);
        }

        bool used[11][11]{};
        auto take = [&](int col, int row) -> bool {
            if (col < -5 || col > 5 || row < -5 || row > 5)
                return false;
            bool& cell = used[col + 5][row + 5];
            if (cell)
                return false;
            cell = true;
            return true;
        };
        take(0, 0);

        int placed = 1;
        auto placeAt = [&](int col, int row, const Game::InventoryWeapon& wpn, WeaponKind kind) -> bool {
            if (placed >= kMaxMenuSlots)
                return false;
            if (!take(col, row))
                return false;
            float ox = 0.f, oy = 0.f;
            OffsetToPlane(col, row, ox, oy);
            C_BaseEntity* ent = m_Game->GetClientEntity(wpn.entityIndex);
            m_WeaponMenuSlots[placed].entityIndex = wpn.entityIndex;
            m_WeaponMenuSlots[placed].kind = kind;
            m_WeaponMenuSlots[placed].hudSlot = col;
            m_WeaponMenuSlots[placed].hudPos = row;
            m_WeaponMenuSlots[placed].planeX = ox;
            m_WeaponMenuSlots[placed].planeY = oy;
            m_WeaponMenuSlots[placed].equipped = !m_EmptyHands && (ent == active);
            m_WeaponMenuSlots[placed].throwable = KindIsThrowable(kind);
            m_WeaponMenuSlots[placed].dry = (kind != KindCrowbar)
                && m_Game->WeaponHasNoAmmo(ent);
            strncpy_s(m_WeaponMenuSlots[placed].label, LabelForKind(kind), _TRUNCATE);
            ++placed;
            return true;
        };

        bool packed[64]{};
        const int invN = (n < 64) ? n : 64;
        for (int i = 0; i < invN; ++i)
        {
            const WeaponKind kind = KindFromNames(inv[i].modelName, inv[i].networkName);
            int col = 0, row = 0;
            if (!OffsetForKind(kind, col, row))
                continue;
            if (placeAt(col, row, inv[i], kind))
                packed[i] = true;
        }
        auto packInto = [&](const int cells[][2], int cellCount) {
            int cell = 0;
            for (int i = 0; i < invN; ++i)
            {
                if (packed[i])
                    continue;
                const WeaponKind kind = KindFromNames(inv[i].modelName, inv[i].networkName);
                while (cell < cellCount && !placeAt(cells[cell][0], cells[cell][1], inv[i], kind))
                    ++cell;
                if (cell >= cellCount)
                    break;
                packed[i] = true;
                ++cell;
            }
        };
        packInto(kWeaponHex, static_cast<int>(sizeof(kWeaponHex) / sizeof(kWeaponHex[0])));
        // VR settings: one cell below the crowbar, outside the weapon brick.
        // Hidden only while some button still opens the panel (with mapping:
        // VR settings mapped anywhere; fixed layout: the Triangle/Y hold).
        const bool panelButton = m_ButtonMapActive ? bmvr::VrSettingsMapped(m_ControllerFamily)
                                                   : bmvr::g_SettingsTriangleHold;
        const bool showGear = bmvr::g_WeaponMenuSettingsGear || !panelButton;
        if (showGear && placed < kMaxMenuSlots && take(0, -2))
        {
            WeaponMenuSlot& gear = m_WeaponMenuSlots[placed];
            OffsetToPlane(0, -2, gear.planeX, gear.planeY);
            gear.hudSlot = 0;
            gear.hudPos = -2;
            gear.settingsGear = true;
            strncpy_s(gear.label, "VR", _TRUNCATE);
            ++placed;
        }
        m_WeaponMenuCount = placed;
        ApplyWeaponMenuWorldPose();

        // HL2VR HandleWeaponSelection: project the hand along menu-forward,
        // not the controller aim ray.
        Vector hand{};
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            const Vector trackingBody = MenuPlayerBody(this);
            hand = ControllerTrackingToWorld(trackingBody, WeaponMenuHandPosAbs());
        }
        WeaponMenuPlaneXY(hand, MenuPlayerBody(this), m_RotationOffsetY.load(std::memory_order_acquire),
            m_WeaponMenuHandX, m_WeaponMenuHandY);

        // Hover = the hex the cursor is in: the nearest slot centre, up to
        // the hex's corner radius (the hexes tile the plane). Before: only
        // inside each hex's inner circle, so in the gaps between circles the
        // hover stayed on the last slot while the cursor was elsewhere (user
        // 2026-12-12: not accurate to the hand). A new slot takes over only
        // once it is clearly nearer (kHoverHysteresisHu): a hover selects the
        // weapon, so a cursor resting on a border must not flip between two.
        constexpr float kHoverHysteresisHu = 0.4f;   // ~1 cm
        const float reach2 = (kHexSize * 1.05f) * (kHexSize * 1.05f);
        const int prevHover = m_WeaponMenuHover;
        int hover = prevHover;
        const float hx = m_WeaponMenuHandX;
        const float hy = m_WeaponMenuHandY;
        auto dist2 = [&](int i) {
            const float dx = hx - m_WeaponMenuSlots[i].planeX;
            const float dy = hy - m_WeaponMenuSlots[i].planeY;
            return dx * dx + dy * dy;
        };
        int nearest = -1;
        float best = reach2;
        for (int i = 0; i < m_WeaponMenuCount; ++i)
        {
            const float d2 = dist2(i);
            if (d2 <= best)
            {
                best = d2;
                nearest = i;
            }
        }
        bool hitCircle = false;
        if (nearest >= 0)
        {
            const bool prevValid = prevHover >= 0 && prevHover < m_WeaponMenuCount;
            const float prevD2 = prevValid ? dist2(prevHover) : 0.f;
            if (!prevValid || nearest == prevHover || prevD2 > reach2
                || sqrtf(prevD2) - sqrtf(best) > kHoverHysteresisHu)
            {
                hover = nearest;
                hitCircle = true;
            }
        }
        if (!hitCircle && (hover < 0 || hover >= m_WeaponMenuCount))
            hover = 0;
        m_WeaponMenuHover = hover;

        if (hitCircle && hover != prevHover && hover >= 0 && hover < m_WeaponMenuCount)
        {
            const WeaponMenuSlot& slot = m_WeaponMenuSlots[hover];
            // A weapon with no ammo at all (red): the game refuses the switch
            // and keeps the old weapon, which then came back out of the
            // holster as if the wheel picked a random gun (user 2026-12-10,
            // empty Glock). Don't select it; a "nope" pulse instead. With any
            // ammo picked up it is no longer dry and selects as normal.
            // An empty satchel is still the detonator for the charges out
            // (user 2026-12-02: after the last throw it could not be taken
            // back); the game itself switches away if there is nothing to set off.
            const bool skipDry = slot.dry && slot.entityIndex > 0
                && !slot.emptyHand && slot.kind != KindSatchel;
            if (skipDry)
            {
                StartDenyHaptic();
                Game::logMsg("Weapon menu hover on empty entity=%d %s: not selected",
                    slot.entityIndex, slot.label);
            }
            else
            {
                if (slot.emptyHand && slot.entityIndex <= 0)
                {
                    m_EmptyHands = true;
                    Game::logMsg("Weapon menu holster");
                }
                else if (slot.entityIndex > 0)
                {
                    m_EmptyHands = false;
                    m_PendingWeaponSelect.store(slot.entityIndex, std::memory_order_release);
                    m_WeaponMenuPrevEntity = slot.entityIndex;
                    m_WeaponMenuPrevKind = slot.kind;
                    Game::logMsg("Weapon menu hover-select entity=%d %s",
                        slot.entityIndex, slot.label);
                }
                QueueWeaponMenuSound(kWeaponSoundHover);
            }
        }
    }

    if (!stickClickHeld && m_WeaponMenuClickHeld)
    {
        const bool openSettings = m_WeaponMenuOpen && m_WeaponMenuHover >= 0
            && m_WeaponMenuHover < m_WeaponMenuCount && m_WeaponMenuSlots[m_WeaponMenuHover].settingsGear;
        if (openSettings)
            OpenSettingsPanel();
        else if (m_WeaponMenuOpenedThisHold)
            QueueWeaponMenuSound(kWeaponSoundSelect, 0, 0);
        // Fixed layout: a short click toggles the hands (mapping: its own
        // HandsToggle action).
        else if (!m_ButtonMapActive && (now - m_WeaponMenuClickStartMs) < kMenuHoldMs)
            ToggleEmptyHands();
        m_WeaponMenuOpen = false;
        m_WeaponMenuClickHeld = false;
        m_WeaponMenuOpenedThisHold = false;
        m_WeaponMenuLatched = false;
        m_WeaponMenuHover = -1;
    }
}

// Hand travel since the menu opened, mapped 1:1 onto the menu's own right
// and world up. Projecting along the tilted normal mixed in forward/back
// travel: an arm raised from straight ahead also comes back towards the body,
// which the tilted plane read as down, so up took longer than down.
void VR::WeaponMenuPlaneXY(const Vector& hand, const Vector& body, float rotationOffsetY, float& x, float& y) const
{
    const float yawDelta = rotationOffsetY - m_WeaponMenuLatchYaw;
    Vector handDelta = m_WeaponMenuLatchHandDelta;
    YawAroundZ(handDelta, yawDelta);
    Vector right = m_WeaponMenuLatchRight;
    YawAroundZ(right, yawDelta);
    const Vector d = hand - (body + handDelta);
    x = d.Dot(right);
    y = d.z;
}

void VR::ApplyWeaponMenuWorldPose()
{
    if (!m_WeaponMenuLatched)
        return;
    Vector body;
    float rotY = 0.f;
    MenuDrawBody(body, rotY);
    const float yawDelta = rotY - m_WeaponMenuLatchYaw;
    Vector delta = m_WeaponMenuLatchDelta;
    YawAroundZ(delta, yawDelta);
    m_WeaponMenuOrigin = body + delta;
    m_WeaponMenuFwd = m_WeaponMenuLatchFwd;
    m_WeaponMenuRight = m_WeaponMenuLatchRight;
    m_WeaponMenuUp = m_WeaponMenuLatchUp;
    YawAroundZ(m_WeaponMenuFwd, yawDelta);
    YawAroundZ(m_WeaponMenuRight, yawDelta);
    YawAroundZ(m_WeaponMenuUp, yawDelta);
    for (int i = 0; i < m_WeaponMenuCount; ++i)
    {
        m_WeaponMenuSlots[i].center = m_WeaponMenuOrigin
            + m_WeaponMenuRight * m_WeaponMenuSlots[i].planeX
            + m_WeaponMenuUp * m_WeaponMenuSlots[i].planeY;
    }
}

namespace
{
    // Weapon wheel hologram (user 2026-12-12: no HL2VR files; the weapon
    // holograms' animated VHS look, alive on the slot pointed at; no cost to
    // the game). Everything but the game's own HUD icons is drawn from
    // numbers by one small shader pair: the same flat-top hexes in the same
    // places as before, the icons, the cursor ring. Eye-space vertices (as
    // the gesture-zone holograms), so fwidth keeps every edge sharp and the
    // scanlines fade to their average where finer than ~2 pixels (no
    // shimmer). One time per frame, so both eyes match. The shaders compile
    // on a worker thread at the first gameplay frame (no hitch at the first
    // open); until then, or without d3dcompiler, the wheel is drawn flat.
    // Hex apothem in slot radii: HL2VR's hex as the old wheel drew it (user
    // 2026-12-12: keep its sizes). RadialMenu_Background_Default.vtf: the hex
    // fills 450 x 376 of its 512 px, drawn in a 0.9 R half-size quad, so its
    // outer edge sat 0.9 * 188 / 256 = 0.66 R from the centre; too small
    // in the headset, 0.92 too big (user 2026-12-13): between. Spacing as
    // before (OffsetToPlane, centres 2 R apart in a column).
    constexpr float kHexApothemR = 0.8f;
    const char kWheelVs[] = R"HLSL(
float4 gProj : register(c0);   // x, y = scale (right, up); z, w = off-center offset (x, y)
struct VS_IN { float3 pos : POSITION0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
struct VS_OUT { float4 pos : POSITION0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
VS_OUT main(VS_IN i)
{
    VS_OUT o;
    float z = i.pos.z;
    o.pos = float4(i.pos.x * gProj.x + gProj.z * z, i.pos.y * gProj.y + gProj.w * z, z - 1.0, z);
    o.a = i.a;
    o.b = i.b;
    o.c = i.c;
    return o;
}
)HLSL";

    const char kWheelPs[] = R"HLSL(
sampler2D gTex : register(s0);
float4 gTime : register(c0);   // x = time (s), y = tape flicker, z = open 0..1, w = glitch 0..1
float4 gBase : register(c1);   // rgb = glow colour (amber / Calhoun blue)
float4 gHot : register(c2);    // rgb = hot core
float4 gDry : register(c3);    // rgb = empty-weapon red
float4 gShape : register(c4);  // x = hex apothem, y = cursor radius (slot radii)
float4 gNoise : register(c5);  // x = glitch seed, y = tracking band row (wheel R), z = frame noise seed, w = tape effects 0 / 1
// a.xy = shape coords (slot radii) or icon uv, a.z = icon uv per slot radius;
// b = hover 0..1, equipped, dry, seconds since hovered; c.xy = place on the
// wheel (slot radii), c.z = mode.
struct PS_IN { float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };

float Hash(float n) { return frac(sin(n) * 43758.5453); }
// Thin dark lines, faded to their average where finer than ~2 pixels.
float Lines(float x, float width)
{
    float w = max(fwidth(x), 1e-4);
    float d = abs(frac(x) - 0.5) * 2.0;
    float l = smoothstep(1.0 - width - w, 1.0 - width + w, d);
    return lerp(width, l, saturate(1.0 - w * 1.5));
}
// Flat-top hexagon, r = apothem; < 0 inside.
float HexSd(float2 p, float r)
{
    const float3 k = float3(-0.866025404, 0.5, 0.577350269);
    p = abs(p);
    p -= 2.0 * min(dot(k.xy, p), 0.0) * k.xy;
    p -= float2(clamp(p.x, -k.z * r, k.z * r), r);
    return length(p) * sign(p.y);
}
float Band(float d, float halfW, float px)
{
    return 1.0 - smoothstep(halfW - px, halfW + px, abs(d));
}
// Sideways shift of a tape row at wheel height y (slot radii): a faint
// line wobble always (time-base error), the rows in the tracking band
// more, and in a glitch the whole wheel tears in blocks of rows.
float RowShift(float y, float g, float inBand)
{
    float row = floor(y * 24.0);
    float wobble = (Hash(row * 1.31 + gNoise.z) - 0.5) * 0.008 * gNoise.w;
    float track = (Hash(row * 2.17 + gNoise.z * 1.7) - 0.5) * 0.035 * inBand * gNoise.w;
    float block = floor(y * 2.2 + Hash(gNoise.x) * 4.0);
    float tear = (Hash(block * 7.31 + gNoise.x) - 0.5) * 0.28 * g;
    float fine = (Hash(row * 0.73 + gNoise.x * 3.1) - 0.5) * 0.04 * g;
    return wobble + track + tear + fine;
}

float4 main(PS_IN i) : COLOR0
{
    float t = gTime.x;
    float flicker = gTime.y;
    float g = gTime.w;
    float mode = i.c.z;
    float hover = saturate(i.b.x);
    float equipped = i.b.y;
    float dry = i.b.z;
    float age = i.b.w;
    float pulse = 0.5 + 0.5 * sin(t * 4.4);
    float3 base = lerp(gBase.rgb, gDry.rgb, dry);
    float3 hot = lerp(gHot.rgb, float3(1.0, 0.74, 0.68), dry);
    // Opening: rows light from the middle out over 0.15 s.
    float reveal = saturate(gTime.z * 2.4 - length(i.c.xy) * 0.2);
    // Tape: the tracking band drifting up the wheel, this row's shift.
    float inBand = exp(-abs(i.c.y - gNoise.y) * 5.0);
    float shift = RowShift(i.c.y, g, inBand);
    float2 w = float2(i.c.x + shift, i.c.y);
    // Fine static interlace lines (dark); a small jump in level in a glitch.
    float scanDark = Lines(w.y * 30.0, 0.4);
    float level = (1.0 - 0.22 * scanDark) * flicker * (1.0 + 0.2 * g * Hash(floor(w.y * 2.2) + gNoise.x));
    // Colour bleed: faint on the slot pointed at, a little more in a glitch (user 2026-12-12: toned down).
    float bleed = 0.006 * hover + 0.025 * g;

    if (mode > 1.5)
    {
        // Cursor: a crisp ring with a soft halo, near white; tears with the wheel.
        float2 q = i.a.xy + float2(shift, 0.0);
        float d = length(q) - gShape.y;
        float px = max(fwidth(d), 1e-4);
        float ring = Band(d, 0.022, px);
        float halo = exp(-abs(d) * 26.0) * 0.45;
        float3 c = lerp(hot, float3(1.0, 1.0, 1.0), 0.65) * (ring * 1.15 + halo) * (0.92 + 0.08 * flicker);
        float dr = length(q + float2(bleed * 1.5, 0.0)) - gShape.y;
        c += float3(1.0, 0.18, 0.06) * Band(dr, 0.022, px) * 0.3 * g;
        return float4(c * reveal, 0.0);
    }
    if (mode > 0.5)
    {
        // Icon: the game's HUD art, bright, on the tape.
        float2 uv = i.a.xy + float2(shift * i.a.z, 0.0);
        float4 tex = tex2D(gTex, uv);
        float ca = bleed * abs(i.a.z);
        float aR = tex2D(gTex, uv + float2(ca, 0.0)).a;
        float aB = tex2D(gTex, uv - float2(ca, 0.0)).a;
        float lum = dot(tex.rgb, float3(0.3, 0.59, 0.11));
        float3 col = lerp(tex.rgb, gDry.rgb * (0.6 + lum), dry);
        col = lerp(col, lerp(col, float3(1.0, 1.0, 1.0), 0.4), hover);
        float k = (1.15 + 0.45 * hover + 0.15 * hover * pulse) * level;
        float3 c = col * tex.a * k;
        c += float3(1.0, 0.18, 0.06) * max(aR - tex.a, 0.0) * 0.4;
        c += float3(0.12, 0.55, 1.0) * max(aB - tex.a, 0.0) * 0.4;
        c += base * tex.a * 0.25;   // a little of the wheel's glow on the art
        return float4(c * reveal, tex.a * 0.55 * reveal);
    }

    // Hex.
    float2 p = i.a.xy + float2(shift, 0.0);
    float apo = gShape.x;
    float d = HexSd(p, apo);
    float px = max(fwidth(d), 1e-4);
    float inside = 1.0 - smoothstep(-px, px, d);
    // Outline just inside the edge: thin idle, thicker and hot pointed at,
    // with the tape's red / blue fringe either side.
    float ow = 0.018 + 0.022 * hover;
    float edge = Band(d + ow, ow, px);
    float edgeR = Band(HexSd(p + float2(bleed, 0.0), apo) + ow, ow, px);
    float edgeB = Band(HexSd(p - float2(bleed, 0.0), apo) + ow, ow, px);
    // Glow up the inside walls, a halo outside.
    float inner = inside * exp(d * (9.0 - 3.0 * hover));
    float outer = (1.0 - inside) * exp(-max(d, 0.0) * (16.0 - 8.0 * hover));
    // The body.
    float body = inside * (0.06 + 0.07 * hover) + inner * (0.22 + 0.30 * hover + 0.10 * hover * pulse);
    // Pointed at: a flash as it lights, then a bright band sweeping up
    // through it about once a second.
    float boot = hover * exp(-age * 9.0);
    float sweepY = frac(age * 0.85) * 2.4 - 1.2;
    float sweep = inside * exp(-abs(p.y - sweepY) * 9.0) * hover * gNoise.w;   // tape effects only (user 2026-12-13)
    // Equipped: an inner frame.
    float eq = Band(d + 0.13, 0.009, px) * equipped;
    float3 edgeCol = lerp(base, hot, 0.25 + 0.75 * hover);
    float3 c = base * body;
    c += edgeCol * edge * (0.85 + 0.45 * hover + 0.25 * hover * pulse);
    c += float3(1.0, 0.18, 0.06) * max(edgeR - edge, 0.0) * 0.35;
    c += float3(0.12, 0.55, 1.0) * max(edgeB - edge, 0.0) * 0.35;
    c += lerp(base, hot, 0.4 * hover) * outer * (0.16 + 0.55 * hover + 0.25 * hover * pulse);
    c += hot * (sweep * 0.32 + boot * inside * 0.55);
    c += edgeCol * eq * (0.7 - 0.3 * hover);
    c *= level;
    float a = inside * (0.6 + 0.12 * hover);
    return float4(c * reveal, a * reveal);
}
)HLSL";

    struct WheelVert
    {
        float x, y, z;   // eye space (right, up, forward)
        float a[4];
        float b[4];
        float c[4];
    };
    constexpr DWORD kWheelFvf = D3DFVF_XYZ | D3DFVF_TEX3 | D3DFVF_TEXCOORDSIZE4(0)
        | D3DFVF_TEXCOORDSIZE4(1) | D3DFVF_TEXCOORDSIZE4(2);

    struct WheelShaderCode
    {
        std::atomic<int> state{ 0 };   // 0 not started, 1 compiling, 2 ready, 3 failed
        std::vector<DWORD> vs, ps;
    };
    WheelShaderCode g_WheelCode;

    struct WheelShaders
    {
        IDirect3DDevice9* device = nullptr;
        IDirect3DVertexShader9* vs = nullptr;
        IDirect3DPixelShader9* ps = nullptr;
    };
    WheelShaders g_WheelShaders;

    void KickWheelShaderCompile()
    {
        int expect = 0;
        if (!g_WheelCode.state.compare_exchange_strong(expect, 1, std::memory_order_acq_rel))
            return;
        std::thread([] {
            HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");
            if (!dll)
                dll = LoadLibraryA("d3dcompiler_43.dll");
            using Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
                ID3DBlob**, ID3DBlob**);
            auto compile = dll ? reinterpret_cast<Compile>(GetProcAddress(dll, "D3DCompile")) : nullptr;
            auto build = [&](const char* src, size_t len, const char* target, std::vector<DWORD>& out) -> bool {
                ID3DBlob* code = nullptr;
                ID3DBlob* err = nullptr;
                const HRESULT hr = compile(src, len, "weapon_wheel.hlsl", nullptr, nullptr, "main", target, 0, 0, &code, &err);
                const bool ok = SUCCEEDED(hr) && code && code->GetBufferSize() >= 4;
                if (ok)
                {
                    out.resize((code->GetBufferSize() + 3) / 4);
                    std::memcpy(out.data(), code->GetBufferPointer(), code->GetBufferSize());
                }
                else
                    Game::logMsg("Weapon wheel hologram: %s compile failed: %s", target,
                        err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                if (code)
                    code->Release();
                if (err)
                    err->Release();
                return ok;
            };
            if (!compile)
                Game::logMsg("Weapon wheel hologram: D3DCompile missing, the wheel is drawn flat");
            const bool ok = compile && build(kWheelVs, sizeof(kWheelVs) - 1, "vs_3_0", g_WheelCode.vs)
                && build(kWheelPs, sizeof(kWheelPs) - 1, "ps_3_0", g_WheelCode.ps);
            g_WheelCode.state.store(ok ? 2 : 3, std::memory_order_release);
        }).detach();
    }

    // Render thread. False = draw the flat wheel.
    bool WheelShadersFor(IDirect3DDevice9* device)
    {
        if (g_WheelCode.state.load(std::memory_order_acquire) != 2)
            return false;
        if (g_WheelShaders.device == device)
            return g_WheelShaders.vs && g_WheelShaders.ps;
        // A new device: the old shaders went with the old one.
        g_WheelShaders = WheelShaders{};
        g_WheelShaders.device = device;
        const bool ok = SUCCEEDED(device->CreateVertexShader(g_WheelCode.vs.data(), &g_WheelShaders.vs)) && g_WheelShaders.vs
            && SUCCEEDED(device->CreatePixelShader(g_WheelCode.ps.data(), &g_WheelShaders.ps)) && g_WheelShaders.ps;
        Game::logMsg("Weapon wheel hologram: shaders %s", ok ? "ready" : "unavailable, the wheel is drawn flat");
        return ok;
    }
}

namespace
{
    // Old look (developer A/B row WeaponMenuOldLook, user 2026-12-13): the
    // textured hexes from before the hologram wheel (02917b9). The files are
    // no longer shipped; loaded once from the game's VR\weapon_wheel if an
    // older install left them there.
    struct OldWheelTextures
    {
        IDirect3DDevice9* device = nullptr;
        bool tried = false;
        bool blue = false;
        IDirect3DTexture9* normal = nullptr;
        IDirect3DTexture9* selected = nullptr;
    };
    OldWheelTextures g_OldWheel;

    bool OldWheelTexturesFor(IDirect3DDevice9* device)
    {
        const bool blue = g_WeaponIconBlueShift;
        if (g_OldWheel.device != device || g_OldWheel.blue != blue)
        {
            if (g_OldWheel.device == device)
            {
                if (g_OldWheel.normal)
                    g_OldWheel.normal->Release();
                if (g_OldWheel.selected)
                    g_OldWheel.selected->Release();
            }
            g_OldWheel = OldWheelTextures{};
            g_OldWheel.device = device;
            g_OldWheel.blue = blue;
        }
        if (!g_OldWheel.tried)
        {
            g_OldWheel.tried = true;
            wchar_t exe[MAX_PATH]{};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::wstring dir(exe);
            const size_t slash = dir.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                dir.resize(slash);
            dir += L"\\VR\\weapon_wheel\\";
            auto load = [&](const wchar_t* name, bool stretchAlpha, IDirect3DTexture9** out) {
                const std::wstring path = dir + name;
                std::vector<unsigned char> vtf, bgra;
                int w = 0, h = 0;
                if (!ReadFileBytes(path.c_str(), vtf) || !DecodeVtfToBgra(vtf, w, h, bgra, nullptr))
                    return false;
                if (blue)
                    RemapHevAmberToCalhoun(bgra);
                if (stretchAlpha)
                    for (size_t i = 3; i < bgra.size(); i += 4)
                        bgra[i] = static_cast<unsigned char>((std::min)(255u, bgra[i] * 2u));
                return UploadBgraTexture(device, w, h, bgra, out) && *out;
            };
            const bool ok = load(L"RadialMenu_Background_Default.vtf", true, &g_OldWheel.normal)
                && load(L"RadialMenu_Background_Selected.vtf", false, &g_OldWheel.selected);
            Game::logMsg("Weapon menu old look: %s", ok ? "textures loaded"
                : "VR\\weapon_wheel\\RadialMenu_Background_*.vtf missing or unreadable, flat wheel");
        }
        return g_OldWheel.normal && g_OldWheel.selected;
    }
}

void VR::DrawWeaponMenu(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
    const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up)
{
    if (!m_WeaponMenuOpen || !device || m_WeaponMenuCount <= 0)
        return;
    ApplyWeaponMenuWorldPose();
    EnsureWeaponIcons(device);
    const float pixelAspect = (h > 0) ? (static_cast<float>(w) / static_cast<float>(h)) : m_Aspect;
    const float aspect = m_OffCenterActive ? m_OffCenterAspect
        : (bmvr::UseGbMatchViewLock() && m_Aspect > 0.1f) ? m_Aspect : pixelAspect;
    const float projFov = m_OffCenterActive ? WorldRenderFov() : HorizontalFovForAspect(aspect);
    const float tanHalf = tanf(projFov * 0.5f * kPi / 180.f);
    if (!(tanHalf > 0.01f))
        return;
    float ocSx = 1.f, ocOx = 0.f, ocSy = 1.f, ocOy = 0.f;
    OffCenterNdc(stereoEye, ocSx, ocOx, ocSy, ocOy);

    auto project = [&](const Vector& world, float& sx, float& sy, float& rhw) -> bool {
        const Vector delta = world - eyeOrig;
        const float z = delta.Dot(fwd);
        if (z < 0.5f)
            return false;
        rhw = 1.f / z;
        const float x = delta.Dot(right);
        const float y = delta.Dot(up);
        const float ndcX = (x * rhw) / tanHalf * ocSx + ocOx;
        const float ndcY = ((y * rhw) * aspect) / tanHalf * ocSy + ocOy;
        sx = (ndcX * 0.5f + 0.5f) * static_cast<float>(w);
        sy = (-ndcY * 0.5f + 0.5f) * static_cast<float>(h);
        return true;
    };

    auto drawTexturedQuad = [&](IDirect3DTexture9* tex, const Vector& center,
        float halfW, float halfH, D3DCOLOR tint, bool mirrorU = false) {
        if (!tex)
            return;
        const Vector tl = center - m_WeaponMenuRight * halfW + m_WeaponMenuUp * halfH;
        const Vector tr = center + m_WeaponMenuRight * halfW + m_WeaponMenuUp * halfH;
        const Vector bl = center - m_WeaponMenuRight * halfW - m_WeaponMenuUp * halfH;
        const Vector br = center + m_WeaponMenuRight * halfW - m_WeaponMenuUp * halfH;
        float x0 = 0.f, y0 = 0.f, r0 = 1.f;
        float x1 = 0.f, y1 = 0.f, r1 = 1.f;
        float x2 = 0.f, y2 = 0.f, r2 = 1.f;
        float x3 = 0.f, y3 = 0.f, r3 = 1.f;
        if (!project(tl, x0, y0, r0) || !project(tr, x1, y1, r1)
            || !project(bl, x2, y2, r2) || !project(br, x3, y3, r3))
            return;
        device->SetTexture(0, tex);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        MenuVertTex tv[4] = {
            { x0, y0, 0.f, r0, tint, mirrorU ? 1.f : 0.f, 0.f },
            { x1, y1, 0.f, r1, tint, mirrorU ? 0.f : 1.f, 0.f },
            { x2, y2, 0.f, r2, tint, mirrorU ? 1.f : 0.f, 1.f },
            { x3, y3, 0.f, r3, tint, mirrorU ? 0.f : 1.f, 1.f }
        };
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, tv, sizeof(MenuVertTex));
        device->SetTexture(0, nullptr);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    };

    // The icon quad of a slot: the game's HUD art at its own aspect.
    auto iconHalf = [&](IDirect3DTexture9* icon, float& halfW, float& halfH) {
        halfW = kRadiusHu * 0.62f;
        halfH = kRadiusHu * 0.38f;
        D3DSURFACE_DESC desc{};
        if (icon && SUCCEEDED(icon->GetLevelDesc(0, &desc)) && desc.Width > 0 && desc.Height > 0)
        {
            const float srcAspect = static_cast<float>(desc.Width) / static_cast<float>(desc.Height);
            halfW = kRadiusHu * 0.58f;
            halfH = halfW / srcAspect;
            if (halfH > kRadiusHu * 0.42f)
            {
                halfH = kRadiusHu * 0.42f;
                halfW = halfH * srcAspect;
            }
        }
    };

    // The cursor: from the hand of the frame being drawn
    // (WeaponMenuCursorForDraw), like the wheel and the hand around it.
    float cx = m_WeaponMenuHandX, cy = m_WeaponMenuHandY;
    WeaponMenuCursorForDraw(cx, cy);

    // One time per frame (the present tick), so both eyes match: the clock,
    // the tape flicker, the glitch, the noise seeds, each slot's hover level.
    static uint32_t s_tick = ~0u;
    static float s_t = 0.f, s_openT = 0.f, s_flicker = 1.f, s_glitch = 0.f;
    static float s_glitchAt = -10.f, s_glitchLen = 0.f, s_glitchAmp = 0.f, s_nextGlitch = 0.f;
    static float s_noise[4]{};
    static float s_hoverLvl[kMaxMenuSlots]{}, s_hoverAt[kMaxMenuSlots]{};
    static int s_prevHover = -1;
    if (m_PresentTick != s_tick)
    {
        const bool fresh = s_tick == ~0u || m_PresentTick - s_tick > 3;   // not drawn last frames: just opened
        s_tick = m_PresentTick;
        LARGE_INTEGER f{}, c{};
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&c);
        const float t = f.QuadPart ? static_cast<float>(std::fmod(static_cast<double>(c.QuadPart) / f.QuadPart, 600.0)) : 0.f;
        float dt = t - s_t;
        if (dt < 0.f || dt > 0.1f)
            dt = 0.011f;
        s_t = t;
        auto hash = [](float n) { const float x = std::sin(n) * 43758.5453f; return x - std::floor(x); };
        // Milder than the reload guides: the wheel is read at a glance.
        s_flicker = 0.88f + 0.12f * hash(std::floor(t * 14.f));
        // Tape effects off (row "Weapon menu tape effects", default; user 2026-12-13,
        // a tester: too cluttered and animated): no flicker, wobble, sweeping band or
        // glitches, only the tape catching as the wheel opens. The still scanlines stay.
        const bool tape = bmvr::g_WeaponMenuTapeFx;
        if (!tape)
            s_flicker = 1.f;
        if (fresh)
        {
            s_openT = t;
            s_prevHover = -1;
            for (int i = 0; i < kMaxMenuSlots; ++i)
                s_hoverLvl[i] = 0.f;
            // The tape catching as the wheel comes up.
            s_glitchAt = t;
            s_glitchLen = 0.12f;
            s_glitchAmp = 0.5f;
            s_nextGlitch = t + 1.5f + 1.5f * hash(t * 3.1f);
        }
        // Glitch bursts tearing the whole wheel (user 2026-12-12: all of
        // it; then: a middle ground between a rare single row and bursts
        // every 0.5-1.8 s): every 1.5-3.5 s, 60-140 ms long, stuttering on
        // and off inside the burst; rarely a second hit right after.
        if (t >= s_nextGlitch && tape)
        {
            s_glitchAt = t;
            s_glitchLen = 0.06f + 0.08f * hash(t * 1.7f);
            s_glitchAmp = 0.35f + 0.4f * hash(t * 2.3f);
            s_nextGlitch = t + (hash(t * 5.9f) < 0.1f ? 0.3f : 1.5f + 2.f * hash(t * 4.1f));
        }
        const float since = t - s_glitchAt;
        s_glitch = (since >= 0.f && since < s_glitchLen)
            ? s_glitchAmp * (hash(std::floor(t * 30.f) * 0.71f) > 0.3f ? 1.f : 0.35f) : 0.f;
        // Shader seeds kept small (GPU sin loses precision on big numbers):
        // glitch rows change 24 times a second, the row wobble 30, the
        // tracking band drifts up through the wheel every ~14 s.
        s_noise[0] = std::fmod(std::floor(t * 24.f), 89.f) * 2.11f + 0.5f;
        s_noise[1] = (t * 0.07f - std::floor(t * 0.07f)) * 12.f - 6.f;
        s_noise[2] = std::fmod(std::floor(t * 30.f), 97.f) * 1.37f;
        s_noise[3] = tape ? 1.f : 0.f;
        if (m_WeaponMenuHover != s_prevHover && m_WeaponMenuHover >= 0 && m_WeaponMenuHover < kMaxMenuSlots)
            s_hoverAt[m_WeaponMenuHover] = t;
        s_prevHover = m_WeaponMenuHover;
        // In fast (45 ms), out a little slower (90 ms): the pointed slot
        // lights at once, the one left fades rather than blinks.
        for (int i = 0; i < kMaxMenuSlots; ++i)
        {
            const float target = i == m_WeaponMenuHover ? 1.f : 0.f;
            const float tau = target > s_hoverLvl[i] ? 0.045f : 0.09f;
            s_hoverLvl[i] += (target - s_hoverLvl[i]) * (1.f - expf(-dt / tau));
        }
    }

    const bool blue = bmvr::UseBlueHud();
    const bool oldLook = bmvr::g_WeaponMenuOldLook && OldWheelTexturesFor(device);
    if (!oldLook && WheelShadersFor(device))
    {
        // Eye-space quads; the shader draws each shape from its own
        // coordinates in slot radii (R), so edges stay sharp at any size.
        auto eyeSpace = [&](const Vector& world, float* out) {
            const Vector d = world - eyeOrig;
            out[0] = d.Dot(right);
            out[1] = d.Dot(up);
            out[2] = d.Dot(fwd);
        };
        auto quad = [&](std::vector<WheelVert>& v, const Vector& center, float halfW, float halfH,
                        float mode, const float* b, float wheelX, float wheelY, bool texUv, bool mirrorU) {
            const float sx[4] = { -1.f, 1.f, -1.f, 1.f };
            const float sy[4] = { 1.f, 1.f, -1.f, -1.f };
            WheelVert c[4];
            for (int k = 0; k < 4; ++k)
            {
                eyeSpace(center + m_WeaponMenuRight * (sx[k] * halfW) + m_WeaponMenuUp * (sy[k] * halfH), &c[k].x);
                const float lx = sx[k] * halfW / kRadiusHu, ly = sy[k] * halfH / kRadiusHu;
                if (texUv)
                {
                    const bool left = sx[k] < 0.f;
                    c[k].a[0] = (left != mirrorU) ? 0.f : 1.f;
                    c[k].a[1] = sy[k] > 0.f ? 0.f : 1.f;
                }
                else
                {
                    c[k].a[0] = lx;
                    c[k].a[1] = ly;
                }
                // Icons: texture u per slot radius along +right (the tape shifts rows in slot radii).
                c[k].a[2] = texUv ? (mirrorU ? -1.f : 1.f) * kRadiusHu / (2.f * halfW) : 0.f;
                c[k].a[3] = 0.f;
                for (int j = 0; j < 4; ++j)
                    c[k].b[j] = b[j];
                c[k].c[0] = wheelX + lx;
                c[k].c[1] = wheelY + ly;
                c[k].c[2] = mode;
                c[k].c[3] = 0.f;
            }
            v.push_back(c[0]); v.push_back(c[1]); v.push_back(c[2]);
            v.push_back(c[2]); v.push_back(c[1]); v.push_back(c[3]);
        };

        std::vector<WheelVert> hexes;
        hexes.reserve(static_cast<size_t>(m_WeaponMenuCount) * 6);
        const float hexQuad = kRadiusHu * kHexApothemR / (kSqrt3 * 0.5f) + kRadiusHu * 0.45f;  // circumradius + halo
        for (int i = 0; i < m_WeaponMenuCount; ++i)
        {
            const WeaponMenuSlot& slot = m_WeaponMenuSlots[i];
            const float b[4] = { s_hoverLvl[i], slot.equipped ? 1.f : 0.f,
                (slot.dry && !slot.emptyHand) ? 1.f : 0.f, s_t - s_hoverAt[i] };
            quad(hexes, slot.center, hexQuad, hexQuad, 0.f, b,
                slot.planeX / kRadiusHu, slot.planeY / kRadiusHu, false, false);
        }

        const float open = std::clamp((s_t - s_openT) / 0.15f, 0.f, 1.f);
        const float time[4] = { s_t, s_flicker, open, s_glitch };
        const float base[4] = { blue ? 0.18f : 1.f, blue ? 0.60f : 0.58f, blue ? 1.f : 0.07f, 1.f };
        const float hot[4] = { blue ? 0.72f : 1.f, blue ? 0.92f : 0.88f, blue ? 1.f : 0.50f, 1.f };
        const float dryCol[4] = { 1.f, 0.20f, 0.14f, 1.f };
        const float shape[4] = { kHexApothemR, kCursorRadiusHu / kRadiusHu, 0.f, 0.f };
        const float proj[4] = { ocSx / tanHalf, ocSy * aspect / tanHalf, ocOx, ocOy };

        IDirect3DVertexShader9* oldVs = nullptr;
        IDirect3DPixelShader9* oldPs = nullptr;
        device->GetVertexShader(&oldVs);
        device->GetPixelShader(&oldPs);
        DWORD oldZ = 0, oldCull = 0;
        device->GetRenderState(D3DRS_ZENABLE, &oldZ);
        device->GetRenderState(D3DRS_CULLMODE, &oldCull);
        device->SetVertexShader(g_WheelShaders.vs);
        device->SetPixelShader(g_WheelShaders.ps);
        device->SetVertexShaderConstantF(0, proj, 1);
        device->SetPixelShaderConstantF(0, time, 1);
        device->SetPixelShaderConstantF(1, base, 1);
        device->SetPixelShaderConstantF(2, hot, 1);
        device->SetPixelShaderConstantF(3, dryCol, 1);
        device->SetPixelShaderConstantF(4, shape, 1);
        device->SetPixelShaderConstantF(5, s_noise, 1);
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        // Premultiplied: rgb adds light, alpha darkens what is behind a hex.
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        device->SetTexture(0, nullptr);
        device->SetFVF(kWheelFvf);
        if (!hexes.empty())
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(hexes.size() / 3), hexes.data(), sizeof(WheelVert));

        // Icons (the game's HUD art, the VR gear), one texture each.
        int glyphSlots[kMaxMenuSlots];
        int glyphCount = 0;
        for (int i = 0; i < m_WeaponMenuCount; ++i)
        {
            const WeaponMenuSlot& slot = m_WeaponMenuSlots[i];
            IDirect3DTexture9* tex = nullptr;
            float halfW = 0.f, halfH = 0.f;
            bool mirror = false;
            if (slot.settingsGear)
            {
                tex = SettingsGearTexture(device);
                halfW = kRadiusHu * 0.62f;
                halfH = kRadiusHu * 0.31f;
                // m_WeaponMenuRight = up x fwd points left in Source; text
                // must not come out mirrored.
                mirror = true;
            }
            else
            {
                const bool showIcon = slot.entityIndex > 0 || (!slot.emptyHand && slot.kind > 0);
                if (!showIcon)
                    continue;
                tex = (slot.kind > 0 && slot.kind < KindCount) ? g_WeaponIconTex[slot.kind] : nullptr;
                if (!tex)
                {
                    glyphSlots[glyphCount++] = i;   // not loaded yet: the flat glyph, below
                    continue;
                }
                iconHalf(tex, halfW, halfH);
            }
            if (!tex)
                continue;
            std::vector<WheelVert> iv;
            iv.reserve(6);
            const float b[4] = { s_hoverLvl[i], slot.equipped ? 1.f : 0.f,
                (slot.dry && !slot.emptyHand) ? 1.f : 0.f, s_t - s_hoverAt[i] };
            quad(iv, slot.center, halfW, halfH, 1.f, b, slot.planeX / kRadiusHu, slot.planeY / kRadiusHu, true, mirror);
            device->SetTexture(0, tex);
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, iv.data(), sizeof(WheelVert));
        }
        device->SetTexture(0, nullptr);

        {
            std::vector<WheelVert> cv;
            cv.reserve(6);
            const float b[4] = { 1.f, 0.f, 0.f, 10.f };
            const Vector cursor = m_WeaponMenuOrigin + m_WeaponMenuRight * cx + m_WeaponMenuUp * cy;
            const float half = kCursorRadiusHu + kRadiusHu * 0.25f;
            quad(cv, cursor, half, half, 2.f, b, cx / kRadiusHu, cy / kRadiusHu, false, false);
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, cv.data(), sizeof(WheelVert));
        }

        device->SetVertexShader(oldVs);
        device->SetPixelShader(oldPs);
        if (oldVs)
            oldVs->Release();
        if (oldPs)
            oldPs->Release();
        device->SetRenderState(D3DRS_ZENABLE, oldZ);
        device->SetRenderState(D3DRS_CULLMODE, oldCull);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        // Icons still loading: their flat glyphs.
        const WheelPalette pal = MakeWheelPalette();
        for (int g = 0; g < glyphCount; ++g)
        {
            const WeaponMenuSlot& slot = m_WeaponMenuSlots[glyphSlots[g]];
            const bool hover = glyphSlots[g] == m_WeaponMenuHover;
            const bool dry = slot.dry && !slot.emptyHand;
            const D3DCOLOR tint = dry ? D3DCOLOR_ARGB(180, 255, 0, 0) : (hover ? pal.glyphHover : pal.glyphIdle);
            float gsx = 0.f, gsy = 0.f, rhw0 = 1.f, rx = 0.f, ry = 0.f, rhw1 = 1.f;
            if (project(slot.center, gsx, gsy, rhw0) && project(slot.center + m_WeaponMenuRight * kRadiusHu, rx, ry, rhw1))
            {
                const float glyph = sqrtf((rx - gsx) * (rx - gsx) + (ry - gsy) * (ry - gsy)) * 0.28f;
                DrawKindIcon(device, gsx, gsy, glyph, static_cast<WeaponKind>(slot.kind), tint);
            }
        }
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        return;
    }

    // Flat wheel: before the hologram shaders are ready (they compile on a
    // worker thread at the first gameplay frame) or without d3dcompiler.
    // Same shapes, plain fills and outlines.
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    const WheelPalette pal = MakeWheelPalette();
    const float circum = kRadiusHu * kHexApothemR / (kSqrt3 * 0.5f);
    if (oldLook)
    {
        // The pre-02917b9 wheel: textured hexes (0.9 R), an additive outline
        // pass and the hovered slot's glow.
        constexpr float kOldHexHu = kRadiusHu * 0.90f;
        for (int i = 0; i < m_WeaponMenuCount; ++i)
        {
            const bool hover = i == m_WeaponMenuHover;
            drawTexturedQuad(hover ? g_OldWheel.selected : g_OldWheel.normal, m_WeaponMenuSlots[i].center,
                kOldHexHu, kOldHexHu, hover ? pal.frameHover : pal.frameEquipped);
        }
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
        for (int i = 0; i < m_WeaponMenuCount; ++i)
            drawTexturedQuad(g_OldWheel.normal, m_WeaponMenuSlots[i].center, kOldHexHu, kOldHexHu,
                (pal.frameEquipped & 0x00FFFFFF) | 0x64000000);
        if (m_WeaponMenuHover >= 0 && m_WeaponMenuHover < m_WeaponMenuCount)
            drawTexturedQuad(g_OldWheel.selected, m_WeaponMenuSlots[m_WeaponMenuHover].center, kOldHexHu, kOldHexHu, pal.glow);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    }
    for (int i = 0; i < m_WeaponMenuCount && !oldLook; ++i)
    {
        const WeaponMenuSlot& slot = m_WeaponMenuSlots[i];
        const bool hover = i == m_WeaponMenuHover;
        const bool dry = slot.dry && !slot.emptyHand;
        const D3DCOLOR fill = dry ? (hover ? pal.fillDryHover : pal.fillDryIdle) : (hover ? pal.fillHover : pal.fillIdle);
        const D3DCOLOR frame = dry ? (hover ? pal.frameDryHover : pal.frameDryIdle)
                                   : (hover ? pal.frameHover : (slot.equipped ? pal.frameEquipped : pal.frameIdle));
        MenuVert fan[8]{};
        MenuVert edge[14]{};
        bool ok = project(slot.center, fan[0].x, fan[0].y, fan[0].rhw);
        fan[0].color = fill;
        const float inner = circum - kRadiusHu * (hover ? 0.07f : 0.04f);
        for (int k = 0; k <= 6 && ok; ++k)
        {
            const float ang = static_cast<float>(k % 6) * 60.f;
            MenuVert& v = fan[k + 1];
            ok = project(CirclePlanePoint(slot.center, m_WeaponMenuRight, m_WeaponMenuUp, circum, ang), v.x, v.y, v.rhw);
            v.color = fill;
            edge[k * 2] = v;
            edge[k * 2].color = frame;
            MenuVert& vi = edge[k * 2 + 1];
            ok = ok && project(CirclePlanePoint(slot.center, m_WeaponMenuRight, m_WeaponMenuUp, inner, ang), vi.x, vi.y, vi.rhw);
            vi.color = frame;
        }
        if (!ok)
            continue;
        device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 6, fan, sizeof(MenuVert));
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 12, edge, sizeof(MenuVert));
    }
    for (int i = 0; i < m_WeaponMenuCount; ++i)
    {
        const WeaponMenuSlot& slot = m_WeaponMenuSlots[i];
        const bool hover = i == m_WeaponMenuHover;
        const bool dry = slot.dry && !slot.emptyHand;
        if (slot.settingsGear)
        {
            if (IDirect3DTexture9* gear = SettingsGearTexture(device))
                drawTexturedQuad(gear, slot.center, kRadiusHu * 0.62f, kRadiusHu * 0.31f,
                    hover ? D3DCOLOR_XRGB(255, 255, 255) : pal.tintIdle, true);
            continue;
        }
        const bool showIcon = slot.entityIndex > 0 || (!slot.emptyHand && slot.kind > 0);
        if (!showIcon)
            continue;
        IDirect3DTexture9* icon = (slot.kind > 0 && slot.kind < KindCount) ? g_WeaponIconTex[slot.kind] : nullptr;
        const D3DCOLOR tint = dry ? D3DCOLOR_ARGB(180, 255, 0, 0) : (hover ? D3DCOLOR_XRGB(255, 255, 255) : pal.tintIdle);
        if (icon)
        {
            float halfW = 0.f, halfH = 0.f;
            iconHalf(icon, halfW, halfH);
            drawTexturedQuad(icon, slot.center, halfW, halfH, tint);
        }
        else
        {
            float gsx = 0.f, gsy = 0.f, rhw0 = 1.f, rx = 0.f, ry = 0.f, rhw1 = 1.f;
            if (project(slot.center, gsx, gsy, rhw0) && project(slot.center + m_WeaponMenuRight * kRadiusHu, rx, ry, rhw1))
            {
                const float glyph = sqrtf((rx - gsx) * (rx - gsx) + (ry - gsy) * (ry - gsy)) * 0.28f;
                DrawKindIcon(device, gsx, gsy, glyph, static_cast<WeaponKind>(slot.kind), tint);
            }
        }
    }
    {
        // HL2VR-sized ring: one VGUI pixel on the 1024 px / 20 HU panel.
        constexpr int kCursorSegs = 16;
        constexpr float kCursorStrokeHu = kSelectSizeHu / static_cast<float>(kPanelPx);
        const Vector cursor = m_WeaponMenuOrigin + m_WeaponMenuRight * cx + m_WeaponMenuUp * cy;
        const float rOut = kCursorRadiusHu + 0.5f * kCursorStrokeHu;
        const float rIn = kCursorRadiusHu - 0.5f * kCursorStrokeHu;
        MenuVert ring[(kCursorSegs + 1) * 2]{};
        bool ok = true;
        for (int k = 0; k <= kCursorSegs && ok; ++k)
        {
            const float ang = static_cast<float>(k) * (360.f / kCursorSegs);
            float xo = 0.f, yo = 0.f, ro = 1.f, xi = 0.f, yi = 0.f, ri = 1.f;
            ok = project(CirclePlanePoint(cursor, m_WeaponMenuRight, m_WeaponMenuUp, rOut, ang), xo, yo, ro)
                && project(CirclePlanePoint(cursor, m_WeaponMenuRight, m_WeaponMenuUp, rIn, ang), xi, yi, ri);
            ring[k * 2] = { xo, yo, 0.f, ro, D3DCOLOR_XRGB(255, 255, 255) };
            ring[k * 2 + 1] = { xi, yi, 0.f, ri, D3DCOLOR_XRGB(255, 255, 255) };
        }
        if (ok)
            device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, kCursorSegs * 2, ring, sizeof(MenuVert));
    }
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
}

bool VR::UpdateWeaponFireHaptics()
{
    if (!m_Game || !m_GameplayEligible || PauseUiActive())
    {
        m_HapticFollowUpMs = 0;
        return false;
    }
    PumpHapticFollowUp();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    C_BaseEntity* weapon = m_Game->GetActiveWeaponEntity();
    if (weapon != m_LastFireWeapon)
    {
        m_LastFireWeapon = weapon;
        m_LastMuzzleFlashParity = -1;
        m_LastFireClip = -1;
    }

    bool fired = false;
    bool lastShot = false;
    if (vm)
    {
        const int parity = ReadMuzzleFlashParity(vm);
        if (parity >= 0)
        {
            if (m_LastMuzzleFlashParity >= 0 && parity != m_LastMuzzleFlashParity)
                fired = true;
            m_LastMuzzleFlashParity = parity;
        }
    }

    if (weapon)
    {
        const int clip = m_Game->ReadWeaponClip(weapon);
        if (clip >= 0)
        {
            if (m_LastFireClip >= 0 && clip < m_LastFireClip)
            {
                fired = true;
                // The round that emptied the gun (not a weapon without a clip: those read -1).
                lastShot = clip == 0;
            }
            m_LastFireClip = clip;
        }
    }

    if (!fired)
        return false;

    bool melee = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        melee = m_LastViewmodelModel.find("crowbar") != std::string::npos
            || m_LastViewmodelModel.find("wrench") != std::string::npos;
    }
    if (melee)
        return false;
    const DWORD now = GetTickCount();
    if (lastShot && bmvr::g_LastShotHaptic >= 0.5f)
    {
        StartLastShotHaptic();
        m_LastShotHapticMs = now;
        return true;
    }
    // The muzzle-flash flip of that same round can land a frame after the clip
    // drop: it must not cut the pattern short.
    if (m_LastShotHapticMs != 0 && now - m_LastShotHapticMs < 300 && m_LastFireClip == 0)
        return true;
    PulseHandHaptic(GunHandRole(), 2500, 0.85f);
    // Support hand on the gun (user 2026-12-13): the shot through it too, a little weaker.
    if (const auto support = SupportHandRole(); support != vr::TrackedControllerRole_Invalid)
        PulseHandHaptic(support, 2500, 0.6f);
    return true;
}

void VR::StartLastShotHaptic()
{
    const auto hand = GunHandRole();
    const float amp = std::clamp(bmvr::g_LastShotHapticStrength, 0.05f, 1.f);
    const int mode = static_cast<int>(bmvr::g_LastShotHaptic + 0.5f);
    static int s_log;
    if (s_log < 20)
    {
        Game::logMsg("Last shot haptic mode=%d amp=%.2f bridge=%d", mode, amp, m_OpenXrHelperBridgeActive ? 1 : 0);
        ++s_log;
    }
    if (mode == 2)
    {
        // One longer buzz.
        m_HapticFollowUpMs = 0;
        PulseHandHapticSeconds(hand, 0.22f, amp);
        return;
    }
    // The support hand on the gun feels the shot itself (as UpdateWeaponFireHaptics); the
    // empty-gun pattern stays on the trigger hand.
    if (const auto support = SupportHandRole(); support != vr::TrackedControllerRole_Invalid)
        PulseHandHapticSeconds(support, 0.06f, amp * 0.7f);
    // Double: the shot buzz, then a second one right after it.
    PulseHandHapticSeconds(hand, 0.06f, amp);
    m_HapticFollowUpMs = GetTickCount() + 120;
    m_HapticFollowUpSec = 0.06f;
    m_HapticFollowUpAmp = amp;
    m_HapticFollowUpRole = vr::TrackedControllerRole_Invalid;
}

void VR::StartDryFireHaptic()
{
    const auto hand = GunHandRole();
    const float amp = std::clamp(bmvr::g_DryFireHapticStrength, 0.05f, 1.f);
    const int mode = static_cast<int>(bmvr::g_DryFireHaptic + 0.5f);
    static int s_log;
    if (s_log < 20 && mode != 0)
    {
        Game::logMsg("Dry fire haptic mode=%d amp=%.2f bridge=%d", mode, amp, m_OpenXrHelperBridgeActive ? 1 : 0);
        ++s_log;
    }
    if (mode == 1)
    {
        m_HapticFollowUpMs = 0;
        PulseHandHapticSeconds(hand, 0.045f, amp);
    }
    else if (mode == 2)
    {
        // "Nope": the use-deny click (0.045 s), shorter and twice in quick succession.
        PulseHandHapticSeconds(hand, 0.035f, amp);
        m_HapticFollowUpMs = GetTickCount() + 85;
        m_HapticFollowUpSec = 0.035f;
        m_HapticFollowUpAmp = amp;
        m_HapticFollowUpRole = vr::TrackedControllerRole_Invalid;
    }
}

void VR::PumpHapticFollowUp()
{
    if (m_HapticFollowUpMs == 0)
        return;
    if (static_cast<long>(GetTickCount() - m_HapticFollowUpMs) < 0)
        return;
    m_HapticFollowUpMs = 0;
    const auto role = m_HapticFollowUpRole != vr::TrackedControllerRole_Invalid
        ? m_HapticFollowUpRole : GunHandRole();
    m_HapticFollowUpRole = vr::TrackedControllerRole_Invalid;
    PulseHandHapticSeconds(role, m_HapticFollowUpSec, m_HapticFollowUpAmp);
}

void VR::StartDenyHaptic()
{
    // Same "nope" as dry-fire mode 2, but always on and on the wheel hand.
    const auto hand = WeaponMenuHandRole();
    const float amp = 0.5f;
    PulseHandHapticSeconds(hand, 0.035f, amp);
    m_HapticFollowUpMs = GetTickCount() + 85;
    m_HapticFollowUpSec = 0.035f;
    m_HapticFollowUpAmp = amp;
    m_HapticFollowUpRole = hand;
}

void VR::AfterCreateMoveFireHaptics()
{
    const uint32_t held = HeldButtons();
    const bool attackEdge = (held & IN_ATTACK) && !(m_PrevHeldButtons & IN_ATTACK);
    m_PrevHeldButtons = held;
    // Physical weapons drop IN_ATTACK on an empty gun (UpdateMagReload), so the
    // empty-trigger buzz takes the pull from before that filter.
    const bool rawTrigger = m_TriggerBeforeMagFilter.load(std::memory_order_acquire);
    const bool rawEdge = rawTrigger && !m_PrevTriggerBeforeMagFilter;
    m_PrevTriggerBeforeMagFilter = rawTrigger;
    // Do not consume clip/parity here — ProcessInput on the Present thread
    // is the path that used to rumble each shot. Only latch energy-weapon
    // trigger edges that never decrement clip.
    if ((!attackEdge && !rawEdge) || EmptyHands())
        return;
    bool melee = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        melee = m_LastViewmodelModel.find("crowbar") != std::string::npos
            || m_LastViewmodelModel.find("wrench") != std::string::npos;
    }
    if (melee)
        return;
    // Guns with a clip buzz from the clip drop / muzzle flash (UpdateWeaponFireHaptics);
    // a pull on an empty one gets the weak empty-trigger buzz instead of a shot's.
    // Manual magazines: what is really in the gun (no magazine = 0).
    int clip = m_Game ? m_Game->ReadWeaponClip(m_Game->GetActiveWeaponEntity()) : -1;
    if (clip >= 0)
    {
        if (const int shown = MagReload::g_DisplayClip.load(std::memory_order_relaxed); shown >= 0)
            clip = shown;
        if (clip == 0 && rawEdge)
            m_PendingFireHaptic.store(2, std::memory_order_release);
        return;
    }
    if (attackEdge)
        m_PendingFireHaptic.store(1, std::memory_order_release);
}

void VR::PulseHandHapticSeconds(vr::ETrackedControllerRole hand, float seconds, float amplitude)
{
    if (!bmvr::g_Haptics || IsMenuUp())
        return;
    if (m_OpenXrHelperBridgeActive)
    {
        const uint32_t openXrHand = (hand == vr::TrackedControllerRole_LeftHand)
            ? L4D2VR_OPENXR_HAND_LEFT : L4D2VR_OPENXR_HAND_RIGHT;
        // 45 ms floor: was the helper's, which now passes shorter pulses for the haptic test.
        L4D2VR_PublishOpenXrHapticRequest(openXrHand, std::clamp(seconds, 0.045f, 0.5f), 160.0f, amplitude);
        return;
    }
}

namespace
{
    struct HapticTestStep { float amp, hz, ms; };
    struct HapticTestRun
    {
        const char* name = nullptr;
        std::vector<HapticTestStep> steps;
        size_t next = 0;
        DWORD nextMs = 0;
        DWORD gapMs = 900;
        bool done = true;
        char status[96] = "idle";
    };
    HapticTestRun g_HapticTest;
}

const char* bmvr::HapticTestStatusText()
{
    return g_HapticTest.status;
}

void VR::StartHapticTest(int kind)
{
    const float amp = std::clamp(bmvr::g_HapticTestAmp, 0.05f, 1.f);
    const float hz = std::clamp(bmvr::g_HapticTestFreq, 0.f, 1000.f);
    const float ms = std::clamp(bmvr::g_HapticTestMs, 1.f, 500.f);
    HapticTestRun& t = g_HapticTest;
    t.steps.clear();
    t.next = 0;
    t.gapMs = 900;
    switch (kind)
    {
    case 0:
        t.name = "buzz";
        t.steps.push_back({ amp, hz, ms });
        break;
    case 1:
        // Yours, then what a shot sends today (PulseHandHaptic 2500 us @0.85).
        t.name = "yours, then a shot";
        t.steps.push_back({ amp, hz, ms });
        t.steps.push_back({ 0.85f, 160.f, 45.f });
        break;
    case 2:
        t.name = "strength ladder";
        for (int i = 1; i <= 10; ++i)
            t.steps.push_back({ i * 0.1f, hz, ms });
        break;
    case 3:
        t.name = "length ladder";
        for (float l : { 5.f, 10.f, 15.f, 20.f, 30.f, 45.f, 70.f, 100.f, 150.f, 200.f })
            t.steps.push_back({ amp, hz, l });
        break;
    case 4:
        t.name = "frequency sweep";
        for (float f : { 0.f, 40.f, 80.f, 120.f, 160.f, 200.f, 250.f, 320.f, 500.f, 1000.f })
            t.steps.push_back({ amp, f, ms });
        break;
    default:
        return;
    }
    // After the panel's own click tick (UpdateSettingsPanel) has played out.
    t.nextMs = GetTickCount() + 500;
    t.done = false;
    strcpy_s(t.status, "starting...");
    Game::logMsg("Haptic test: %s, %d step(s), hand %s, bridge=%d", t.name, static_cast<int>(t.steps.size()),
        bmvr::g_HapticTestHand >= 1.5f ? "both" : bmvr::g_HapticTestHand >= 0.5f ? "left" : "right",
        m_OpenXrHelperBridgeActive ? 1 : 0);
    m_SettingsDirty = true;
}

void VR::PumpHapticTest()
{
    HapticTestRun& t = g_HapticTest;
    if (t.done || static_cast<long>(GetTickCount() - t.nextMs) < 0)
        return;
    // One gap after the last step: the end is shown, so a step that is not felt
    // never looks like the end of the test.
    if (t.next >= t.steps.size())
    {
        t.done = true;
        _snprintf(t.status, sizeof(t.status) - 1, "DONE (%d of %d)",
            static_cast<int>(t.steps.size()), static_cast<int>(t.steps.size()));
        Game::logMsg("Haptic test: %s done", t.name);
        m_SettingsDirty = true;
        return;
    }
    const HapticTestStep s = t.steps[t.next++];
    t.nextMs = GetTickCount() + t.gapMs;
    const int hand = static_cast<int>(bmvr::g_HapticTestHand + 0.5f);
    if (m_OpenXrHelperBridgeActive)
    {
        if (hand != 1)
            L4D2VR_PublishOpenXrHapticRequest(L4D2VR_OPENXR_HAND_RIGHT, s.ms / 1000.f, s.hz, s.amp);
        if (hand != 0)
            L4D2VR_PublishOpenXrHapticRequest(L4D2VR_OPENXR_HAND_LEFT, s.ms / 1000.f, s.hz, s.amp);
    }
    char hz[16];
    if (s.hz > 0.f)
        _snprintf(hz, sizeof(hz) - 1, "%.0f Hz", s.hz);
    else
        strcpy_s(hz, "default");
    // The row fits ~28 characters: no test name (the button says which one).
    _snprintf(t.status, sizeof(t.status) - 1, "%d/%d: %.2f, %s, %.0f ms%s", static_cast<int>(t.next),
        static_cast<int>(t.steps.size()), s.amp, hz, s.ms, m_OpenXrHelperBridgeActive ? "" : " (no helper)");
    Game::logMsg("Haptic test: %s step %d/%d amp=%.2f freq=%s len=%.0f ms", t.name, static_cast<int>(t.next),
        static_cast<int>(t.steps.size()), s.amp, hz, s.ms);
    m_SettingsDirty = true;
}

void VR::PulseHandHaptic(vr::ETrackedControllerRole hand, unsigned short durationUs, float amplitude)
{
    if (!bmvr::g_Haptics)
        return;
    if (IsMenuUp())
        return;
    const uint32_t openXrHand = (hand == vr::TrackedControllerRole_LeftHand)
        ? L4D2VR_OPENXR_HAND_LEFT : L4D2VR_OPENXR_HAND_RIGHT;
    if (m_OpenXrHelperBridgeActive)
    {
        // durationUs <= 3999: a click length (the old OpenVR TriggerHapticPulse scale, 1-3999).
        // OpenXR duration is real vibration time; 2ms is below SteamVR's floor.
        float seconds = durationUs / 1000000.0f;
        if (durationUs <= 3999)
            seconds = std::clamp(durationUs / 3999.0f * 0.07f, 0.045f, 0.09f);
        L4D2VR_PublishOpenXrHapticRequest(openXrHand, seconds, 160.0f, amplitude);
        static int s_hapticLog;
        if (s_hapticLog < 8)
        {
            Game::logMsg("OpenXR haptic hand=%u dur=%.3fs amp=%.2f", openXrHand, seconds, amplitude);
            ++s_hapticLog;
        }
        return;
    }
}

const char* VR::WeaponMenuDrawSoundName(int kind) const
{
    return DrawSoundForKind(static_cast<WeaponKind>(kind));
}
