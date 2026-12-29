// Black Mesa hands from the installed game files (see vr_bm_hands.h).
// Same approach as the old scripts/rip_hev_gloves.py (made VR/hands/*.glb), from the game files: VPK -> MDL/VVD/VTX arms body part ->
// wrist + finger subtree in the glove's model space, plus the v_hand texture.

#include "vr_bm_hands.h"
#include "vr_arm_clip.h"

#include "bmvr_flags.h"
#include "bmvr_gamefiles.h"
#include "game.h"
#include "vr_reload_ghost.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

namespace
{
    using bmvr::gamefiles::Bytes;
    using bmvr::gamefiles::Rd;
    using bmvr::gamefiles::Vpk;
    using bmvr::gamefiles::VpkEntry;
    constexpr float kUnitsPerMeter = 39.3700787f;

    std::string CStr(const Bytes& d, size_t off)
    {
        std::string s;
        while (off < d.size() && d[off])
            s.push_back(static_cast<char>(d[off++]));
        return s;
    }

    bool ReadFile(const std::filesystem::path& p, Bytes& out)
    {
        std::ifstream f(p, std::ios::binary);
        if (!f)
            return false;
        out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return true;
    }

    // ---- small column-major affine math (same layout as VrHandMatrix4) ----
    struct M4
    {
        float m[16]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    };
    struct V3
    {
        float x = 0, y = 0, z = 0;
    };
    V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
    float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    float Len(V3 a) { return std::sqrt(Dot(a, a)); }
    V3 Norm(V3 a)
    {
        const float l = Len(a);
        return l < 1e-8f ? V3{ 0, 0, 1 } : a * (1.f / l);
    }

    M4 Mul(const M4& a, const M4& b)
    {
        M4 o;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                o.m[c * 4 + r] = a.m[0 * 4 + r] * b.m[c * 4 + 0] + a.m[1 * 4 + r] * b.m[c * 4 + 1]
                    + a.m[2 * 4 + r] * b.m[c * 4 + 2] + a.m[3 * 4 + r] * b.m[c * 4 + 3];
        return o;
    }

    M4 FromPosQuat(V3 p, float qx, float qy, float qz, float qw)
    {
        float n = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (n <= 0.f)
            n = 1.f;
        qx /= n; qy /= n; qz /= n; qw /= n;
        const float xx = qx * qx, yy = qy * qy, zz = qz * qz, xy = qx * qy, xz = qx * qz, yz = qy * qz;
        const float wx = qw * qx, wy = qw * qy, wz = qw * qz;
        M4 o;
        const float v[16] = {
            1 - 2 * (yy + zz), 2 * (xy + wz), 2 * (xz - wy), 0,
            2 * (xy - wz), 1 - 2 * (xx + zz), 2 * (yz + wx), 0,
            2 * (xz + wy), 2 * (yz - wx), 1 - 2 * (xx + yy), 0,
            p.x, p.y, p.z, 1 };
        std::memcpy(o.m, v, sizeof(v));
        return o;
    }

    // Affine inverse (orthonormal rotation).
    M4 Inv(const M4& a)
    {
        const float* m = a.m;
        M4 o;
        const float v[16] = {
            m[0], m[4], m[8], 0,
            m[1], m[5], m[9], 0,
            m[2], m[6], m[10], 0,
            -(m[0] * m[12] + m[1] * m[13] + m[2] * m[14]),
            -(m[4] * m[12] + m[5] * m[13] + m[6] * m[14]),
            -(m[8] * m[12] + m[9] * m[13] + m[10] * m[14]),
            1 };
        std::memcpy(o.m, v, sizeof(v));
        return o;
    }

    V3 XformP(const M4& a, V3 p)
    {
        const float* m = a.m;
        return { m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                 m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                 m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14] };
    }
    V3 XformN(const M4& a, V3 p)
    {
        const float* m = a.m;
        return { m[0] * p.x + m[4] * p.y + m[8] * p.z,
                 m[1] * p.x + m[5] * p.y + m[9] * p.z,
                 m[2] * p.x + m[6] * p.y + m[10] * p.z };
    }
    V3 Col(const M4& a, int c) { return { a.m[c * 4], a.m[c * 4 + 1], a.m[c * 4 + 2] }; }
    void SetCol(M4& a, int c, V3 v) { a.m[c * 4] = v.x; a.m[c * 4 + 1] = v.y; a.m[c * 4 + 2] = v.z; }

    // Columns x, y, z = basis with z along zAxis, y toward yHint.
    M4 LookBasis(V3 zAxis, V3 yHint)
    {
        const V3 z = Norm(zAxis);
        V3 y = yHint;
        if (Len(y) < 1e-4f)
            y = { 0, 0, 1 };
        V3 x = Cross(y, z);
        if (Len(x) < 1e-4f)
            x = Cross({ 0, 1, 0 }, z);
        x = Norm(x);
        y = Cross(z, x);
        M4 o;
        SetCol(o, 0, x);
        SetCol(o, 1, y);
        SetCol(o, 2, z);
        return o;
    }

    // Roll of each finger joint around its bone, relative to the palm normal,
    // that the HEV glove rig uses (its finger code bends around local Z).
    // Right hand; the left hand is mirrored (negated). Order: thumb, index,
    // middle, ring, pinky; segments 0..2.
    constexpr float kJointRollRightDeg[15] = {
        104.8f, 103.0f, 98.8f,
        2.7f, 2.9f, 3.2f,
        17.5f, 20.6f, 24.6f,
        31.3f, 36.8f, 58.3f,
        47.2f, 66.0f, 82.3f,
    };

    // ---- Studio model parsing ----
    struct Bone
    {
        std::string name;
        int parent = -1;
        M4 world;
    };
    struct SrcVert
    {
        V3 pos, nrm;
        float u = 0, v = 0;
        float w[3]{};
        std::uint8_t b[3]{};
        std::uint8_t nb = 0;
    };

    struct Model
    {
        std::vector<Bone> bones;
        std::vector<SrcVert> verts;
        std::vector<std::array<int, 3>> tris; // hand-skin mesh only
        // Every mesh of the arms model (sleeves, armour, watch too), and
        // whether each triangle is the skin/glove material (arm caps).
        std::vector<std::array<int, 3>> allTris;
        std::vector<std::uint8_t> allTriSkin;
        std::vector<std::uint8_t> allTriMat;   // index into materials
        std::vector<std::string> materials;    // arms model mesh materials
        // Mean texture colour (RGB 0..255) per non-skin material, filled by
        // LoadSource (TintClothMaterials): the arm caps' cloth fill.
        std::map<std::string, std::array<float, 3>> clothRgb;
        std::map<std::string, Bytes> clothBmp;  // same materials, decoded (glove cuffs)
    };

    bool ParseModel(const Bytes& mdl, const Bytes& vvd, const Bytes& vtx, const char* variantSmd,
        const char* skinMaterial, Model& out, std::string& err, const char* bodyPartName = "arms",
        const char* extraMaterial = nullptr)
    {
        auto I = [&](const Bytes& d, size_t o) { std::int32_t v = 0; Rd(d, o, v); return v; };
        // bones
        const int nb = I(mdl, 156), bi = I(mdl, 160);
        if (nb <= 0 || nb > 256)
        {
            err = "bad bone count";
            return false;
        }
        out.bones.resize(nb);
        for (int i = 0; i < nb; ++i)
        {
            const size_t o = bi + static_cast<size_t>(i) * 216;
            Bone& b = out.bones[i];
            b.name = CStr(mdl, o + I(mdl, o));
            b.parent = I(mdl, o + 4);
            V3 p;
            float q[4]{};
            Rd(mdl, o + 32, p);
            Rd(mdl, o + 44, q);
            const M4 local = FromPosQuat(p, q[0], q[1], q[2], q[3]);
            b.world = (b.parent >= 0 && b.parent < i) ? Mul(out.bones[b.parent].world, local) : local;
        }
        // textures
        const int ntex = I(mdl, 204), ti = I(mdl, 208);
        std::vector<std::string> tex;
        for (int i = 0; i < ntex; ++i)
        {
            const size_t o = ti + static_cast<size_t>(i) * 64;
            tex.push_back(CStr(mdl, o + I(mdl, o)));
        }
        // vertices (LOD 0, with fixups)
        const int vds = I(vvd, 56), nfix = I(vvd, 48), fixs = I(vvd, 52), n0 = I(vvd, 16);
        std::vector<int> order;
        if (nfix > 0)
        {
            for (int k = 0; k < nfix; ++k)
            {
                const int lod = I(vvd, fixs + k * 12), src = I(vvd, fixs + k * 12 + 4), num = I(vvd, fixs + k * 12 + 8);
                if (lod >= 0)
                    for (int j = 0; j < num; ++j)
                        order.push_back(src + j);
            }
        }
        const int nverts = nfix > 0 ? static_cast<int>(order.size()) : n0;
        out.verts.resize(nverts);
        for (int i = 0; i < nverts; ++i)
        {
            const size_t o = vds + static_cast<size_t>(nfix > 0 ? order[i] : i) * 48;
            SrcVert& v = out.verts[i];
            if (!Rd(vvd, o, v.w) || !Rd(vvd, o + 12, v.b) || !Rd(vvd, o + 15, v.nb)
                || !Rd(vvd, o + 16, v.pos) || !Rd(vvd, o + 28, v.nrm) || !Rd(vvd, o + 40, v.u) || !Rd(vvd, o + 44, v.v))
            {
                err = "vvd truncated";
                return false;
            }
        }
        // body part ("arms" for the hands), model by smd name
        const int nbp = I(mdl, 232), bpi = I(mdl, 236);
        int armsBp = -1, variant = -1;
        size_t modelOff = 0;
        for (int p = 0; p < nbp && armsBp < 0; ++p)
        {
            const size_t o = bpi + static_cast<size_t>(p) * 16;
            if (CStr(mdl, o + I(mdl, o)) != bodyPartName)
                continue;
            armsBp = p;
            const int nm = I(mdl, o + 4), mi = I(mdl, o + 12);
            for (int m = 0; m < nm; ++m)
            {
                const size_t mo = o + mi + static_cast<size_t>(m) * 148;
                if (CStr(mdl, mo).find(variantSmd) != std::string::npos)
                {
                    variant = m;
                    modelOff = mo;
                    break;
                }
            }
        }
        if (armsBp < 0 || variant < 0)
        {
            err = std::string(bodyPartName) + " model not found: " + variantSmd;
            return false;
        }
        const int nmesh = I(mdl, modelOff + 72), meshi = I(mdl, modelOff + 76), vidx = I(mdl, modelOff + 84);
        std::vector<std::pair<std::string, int>> meshes;
        for (int k = 0; k < nmesh; ++k)
        {
            const size_t mmo = modelOff + meshi + static_cast<size_t>(k) * 116;
            const int mat = I(mdl, mmo);
            meshes.emplace_back(mat >= 0 && mat < ntex ? tex[mat] : std::string(), vidx / 48 + I(mdl, mmo + 12));
        }
        // VTX: same body part / model, LOD 0
        const size_t bp = I(vtx, 32) + static_cast<size_t>(armsBp) * 8;
        const size_t mh = bp + I(vtx, bp + 4) + static_cast<size_t>(variant) * 8;
        const size_t lh = mh + I(vtx, mh + 4);
        const int nm = I(vtx, lh);
        const size_t meshBase = lh + I(vtx, lh + 4);
        for (int mi = 0; mi < nm && mi < static_cast<int>(meshes.size()); ++mi)
        {
            const bool skinMesh = _stricmp(meshes[mi].first.c_str(), skinMaterial) == 0
                || (extraMaterial && _stricmp(meshes[mi].first.c_str(), extraMaterial) == 0);
            std::uint8_t matIdx = 0;
            {
                auto it = std::find(out.materials.begin(), out.materials.end(), meshes[mi].first);
                matIdx = static_cast<std::uint8_t>(it - out.materials.begin());
                if (it == out.materials.end() && out.materials.size() < 255)
                    out.materials.push_back(meshes[mi].first);
            }
            const int voff = meshes[mi].second;
            const size_t moff = meshBase + static_cast<size_t>(mi) * 9;
            const int nsg = I(vtx, moff);
            for (int si = 0; si < nsg; ++si)
            {
                const size_t sgo = moff + I(vtx, moff + 4) + static_cast<size_t>(si) * 25;
                const int nv = I(vtx, sgo), vrel = I(vtx, sgo + 4), ni = I(vtx, sgo + 8), irel = I(vtx, sgo + 12);
                std::vector<int> orig(nv);
                for (int k = 0; k < nv; ++k)
                {
                    std::uint16_t id = 0;
                    Rd(vtx, sgo + vrel + static_cast<size_t>(k) * 9 + 4, id);
                    orig[k] = voff + id;
                }
                for (int k = 0; k + 2 < ni; k += 3)
                {
                    std::uint16_t a = 0, b = 0, c = 0;
                    Rd(vtx, sgo + irel + 2 * static_cast<size_t>(k), a);
                    Rd(vtx, sgo + irel + 2 * static_cast<size_t>(k + 1), b);
                    Rd(vtx, sgo + irel + 2 * static_cast<size_t>(k + 2), c);
                    if (a >= nv || b >= nv || c >= nv || orig[a] >= nverts || orig[b] >= nverts || orig[c] >= nverts)
                        continue;
                    out.allTris.push_back({ orig[a], orig[b], orig[c] });
                    out.allTriSkin.push_back(skinMesh ? 1 : 0);
                    out.allTriMat.push_back(matIdx);
                    if (skinMesh)
                        out.tris.push_back({ orig[a], orig[b], orig[c] });
                }
            }
        }
        if (out.tris.size() < 100)
        {
            err = "too few triangles for material " + std::string(skinMaterial);
            return false;
        }
        return true;
    }

    // ---- VTF (DXT1/DXT5) -> 32-bit BMP in memory (WIC decodes it) ----
    void Rgb565(std::uint16_t c, std::uint8_t* o)
    {
        o[0] = static_cast<std::uint8_t>(((c >> 11) & 31) * 255 / 31);
        o[1] = static_cast<std::uint8_t>(((c >> 5) & 63) * 255 / 63);
        o[2] = static_cast<std::uint8_t>((c & 31) * 255 / 31);
    }

    bool VtfToBmp(const Bytes& d, Bytes& bmp, std::string& err)
    {
        std::uint16_t W = 0, H = 0;
        std::int32_t fmt = 0;
        std::uint32_t minor = 0, hdr = 0;
        Rd(d, 16, W);
        Rd(d, 18, H);
        Rd(d, 52, fmt);
        Rd(d, 8, minor);
        Rd(d, 12, hdr);
        const int mips = d.size() > 56 ? d[56] : 0;
        const bool dxt1 = fmt == 13, dxt5 = fmt == 15;
        if (!dxt1 && !dxt5)
        {
            err = "unsupported VTF format " + std::to_string(fmt);
            return false;
        }
        const int bs = dxt1 ? 8 : 16;
        size_t hi = 0;
        std::uint32_t nres = 0;
        if (minor >= 3 && hdr >= 96 && Rd(d, 68, nres) && nres > 0 && nres < 32)
        {
            for (std::uint32_t i = 0; i < nres; ++i)
            {
                const size_t o = 80 + i * 8;
                if (o + 8 <= d.size() && d[o] == 0x30)
                {
                    std::uint32_t off = 0;
                    Rd(d, o + 4, off);
                    hi = off;
                    break;
                }
            }
        }
        if (!hi)
        {
            const int lw = d.size() > 62 ? d[61] : 0, lh = d.size() > 62 ? d[62] : 0;
            hi = hdr + ((lw && lh) ? ((lw + 3) / 4) * ((lh + 3) / 4) * 8 : 0);
        }
        // Mip 1 when there is one (half size is plenty for a glove).
        const int level = mips > 1 ? 1 : 0;
        auto msize = [&](int w, int h) { return static_cast<size_t>(std::max(1, (w + 3) / 4)) * std::max(1, (h + 3) / 4) * bs; };
        size_t off = hi;
        for (int m = mips - 1; m > level; --m)
            off += msize(std::max(1, W >> m), std::max(1, H >> m));
        const int w = std::max(1, W >> level), h = std::max(1, H >> level);
        if (off + msize(w, h) > d.size())
        {
            err = "VTF truncated";
            return false;
        }
        const size_t rowBytes = static_cast<size_t>(w) * 4;
        const size_t pix = rowBytes * h;
        bmp.assign(54 + pix, 0);
        auto put32 = [&](size_t o, std::uint32_t v) { std::memcpy(bmp.data() + o, &v, 4); };
        auto put16 = [&](size_t o, std::uint16_t v) { std::memcpy(bmp.data() + o, &v, 2); };
        bmp[0] = 'B';
        bmp[1] = 'M';
        put32(2, static_cast<std::uint32_t>(bmp.size()));
        put32(10, 54);
        put32(14, 40);
        put32(18, static_cast<std::uint32_t>(w));
        put32(22, static_cast<std::uint32_t>(h)); // bottom-up
        put16(26, 1);
        put16(28, 32);
        put32(34, static_cast<std::uint32_t>(pix));
        const std::uint8_t* p = d.data() + off;
        for (int by = 0; by < h; by += 4)
        {
            for (int bx = 0; bx < w; bx += 4)
            {
                std::uint8_t alpha[16];
                std::fill(std::begin(alpha), std::end(alpha), 255);
                if (dxt5)
                {
                    const int a0 = p[0], a1 = p[1];
                    std::uint64_t bits = 0;
                    for (int k = 0; k < 6; ++k)
                        bits |= static_cast<std::uint64_t>(p[2 + k]) << (8 * k);
                    int pal[8] = { a0, a1 };
                    if (a0 > a1)
                        for (int k = 1; k < 7; ++k)
                            pal[k + 1] = ((7 - k) * a0 + k * a1) / 7;
                    else
                    {
                        for (int k = 1; k < 5; ++k)
                            pal[k + 1] = ((5 - k) * a0 + k * a1) / 5;
                        pal[6] = 0;
                        pal[7] = 255;
                    }
                    for (int k = 0; k < 16; ++k)
                        alpha[k] = static_cast<std::uint8_t>(pal[(bits >> (3 * k)) & 7]);
                    p += 8;
                }
                std::uint16_t c0 = 0, c1 = 0;
                std::uint32_t bits = 0;
                std::memcpy(&c0, p, 2);
                std::memcpy(&c1, p + 2, 2);
                std::memcpy(&bits, p + 4, 4);
                p += 8;
                std::uint8_t col[4][3];
                Rgb565(c0, col[0]);
                Rgb565(c1, col[1]);
                for (int k = 0; k < 3; ++k)
                {
                    if (c0 > c1 || dxt5)
                    {
                        col[2][k] = static_cast<std::uint8_t>((2 * col[0][k] + col[1][k]) / 3);
                        col[3][k] = static_cast<std::uint8_t>((col[0][k] + 2 * col[1][k]) / 3);
                    }
                    else
                    {
                        col[2][k] = static_cast<std::uint8_t>((col[0][k] + col[1][k]) / 2);
                        col[3][k] = 0;
                    }
                }
                for (int py = 0; py < 4; ++py)
                {
                    const int y = by + py;
                    if (y >= h)
                        continue;
                    for (int px = 0; px < 4; ++px)
                    {
                        const int x = bx + px;
                        if (x >= w)
                            continue;
                        const int ci = (bits >> (2 * (py * 4 + px))) & 3;
                        std::uint8_t* o = bmp.data() + 54 + static_cast<size_t>(h - 1 - y) * rowBytes + static_cast<size_t>(x) * 4;
                        o[0] = col[ci][2];
                        o[1] = col[ci][1];
                        o[2] = col[ci][0];
                        o[3] = alpha[py * 4 + px];
                    }
                }
            }
        }
        return true;
    }

    // Arm caps (BmHands::GunArmCaps): mean colour of every non-skin material
    // of the arms model (sleeves, armour), read from materials/models/
    // weapons/v_hand/<name>.vtf in the first VPK that has it.
    void TintClothMaterials(Model& m, const char* skin, std::initializer_list<Vpk*> vpks)
    {
        for (const std::string& mat : m.materials)
        {
            if (_stricmp(mat.c_str(), skin) == 0 || m.clothRgb.count(mat))
                continue;
            Bytes vtf, bmp;
            std::string e;
            bool got = false;
            for (Vpk* v : vpks)
                if (v && v->Get("materials/models/weapons/v_hand/" + mat + ".vtf", vtf))
                {
                    got = true;
                    break;
                }
            if (!got || !VtfToBmp(vtf, bmp, e) || bmp.size() <= 54)
                continue;
            double s[3]{}, n = 0;
            for (size_t o = 54; o + 3 < bmp.size(); o += 4)
            {
                if (bmp[o + 3] < 128)
                    continue;
                s[0] += bmp[o + 2];
                s[1] += bmp[o + 1];
                s[2] += bmp[o];
                n += 1;
            }
            if (n > 0)
            {
                m.clothRgb[mat] = { static_cast<float>(s[0] / n), static_cast<float>(s[1] / n), static_cast<float>(s[2] / n) };
                m.clothBmp[mat] = std::move(bmp);
            }
        }
    }

    // ---- cache of the parsed game files (both hands, both variants) ----
    struct Source
    {
        bool tried = false;
        bool ok = false;
        std::string error;
        Model model[2];  // per variant
        Model clipped[2];   // mods' arms cut behind the cuff (vr_arm_clip.h): the gloves' own copy
        bool hasClipped[2] = {};
        std::filesystem::path modMaterials;   // the mod's materials VPK, empty = Black Mesa's
        Bytes bmp[2];
        bool wantedPack = false;   // BmHands::g_PackGuns at the load
        bool pack = false;         // clipped[0] and bmp[0] are the weapon pack's (LoadPackGloves), model[0] stays Black Mesa's
    };
    std::mutex g_Mutex;
    // Cuff caps for the gun's own hands (BmHands::GunCuffCap), wrist-bone
    // local, per variant (0 HEV, 1 bare / the addon's hands) and hand.
    VrHandMeshAsset g_GunCap[2][2];
    bool g_GunCapValid[2][2] = {};
    // Sleeve cuffs of the VR gloves (BmHands::GloveCuff), per variant and hand.
    VrHandMeshAsset g_Cuff[2][2], g_CuffCap[2][2];
    bool g_CuffValid[2][2] = {};
    Source g_Src;

    const char* kVariantSmd[2] = { "_hev_standardrig", "_sci_standardrig" };
    const char* kSkin[2] = { "v_hand", "bare_hands_d" };

    std::filesystem::path GameDir()
    {
        wchar_t exeBuf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        return std::filesystem::path(exeBuf).parent_path() / "bms";
    }

    bool FindDarkTexel(const std::string& material, float uv[2]);
    bool FindDarkTexelLocked(const char* material, float uv[2]) { return FindDarkTexel(material, uv); }

    // `m`'s mesh onto the skeleton of `rig`, bones by name: the pose the game gives it when it draws `m` with `rig`'s bones.
    // The arm goes with its wrist, a fingertip nub with its finger.
    bool OntoSkeleton(Model& m, const Model& rig, std::string& err)
    {
        auto find = [](const Model& in, const std::string& n) {
            for (size_t b = 0; b < in.bones.size(); ++b)
                if (_stricmp(in.bones[b].name.c_str(), n.c_str()) == 0)
                    return static_cast<int>(b);
            return -1;
        };
        auto turn = [&](int b, int to) { return Mul(rig.bones[to].world, Inv(m.bones[b].world)); };
        M4 wrist[2];
        for (int s = 0; s < 2; ++s)
        {
            const char* n = s == 0 ? "L_Wrist" : "R_Wrist";
            const int a = find(m, n), b = find(rig, n);
            if (a < 0 || b < 0)
            {
                err = std::string("no ") + n;
                return false;
            }
            wrist[s] = turn(a, b);
        }
        std::vector<M4> by(m.bones.size());
        for (size_t b = 0; b < m.bones.size(); ++b)
        {
            const std::string& n = m.bones[b].name;
            const int p = m.bones[b].parent, side = _strnicmp(n.c_str(), "R_", 2) == 0 || _stricmp(n.c_str(), "HEV_Forearm_R") == 0 ? 1 : 0;
            const bool nub = n.size() > 3 && _stricmp(n.c_str() + n.size() - 3, "nub") == 0;
            const bool hand = !nub && (_strnicmp(n.c_str(), "L_", 2) == 0 || _strnicmp(n.c_str(), "R_", 2) == 0)
                && !std::strstr(n.c_str(), "Forearm") && !std::strstr(n.c_str(), "_Arm") && !std::strstr(n.c_str(), "Clavicle");
            const int to = hand ? find(rig, n) : -1;
            by[b] = to >= 0 ? turn(static_cast<int>(b), to) : nub && p >= 0 && p < static_cast<int>(b) ? by[p] : wrist[side];
        }
        for (SrcVert& v : m.verts)
        {
            V3 pos{}, nrm{};
            float sum = 0.f;
            for (int k = 0; k < std::min<int>(3, v.nb); ++k)
                if (v.b[k] < by.size())
                {
                    pos = pos + XformP(by[v.b[k]], v.pos) * v.w[k];
                    nrm = nrm + XformN(by[v.b[k]], v.nrm) * v.w[k];
                    sum += v.w[k];
                }
            if (sum > 1e-4f)
            {
                v.pos = pos * (1.f / sum);
                v.nrm = Norm(nrm);
            }
        }
        for (size_t b = 0; b < m.bones.size(); ++b)
            m.bones[b].world = Mul(by[b], m.bones[b].world);
        return true;
    }

    Vpk* PackVpk();   // below

    // The HEV gloves of Juniez's Classic Weapons Pack, cut behind the cuff as on its guns, for the hands the mod draws
    // (left-handed mode: every hand off the gun; user 2026-12-29: that one was Black Mesa's). Any failure keeps Black Mesa's.
    void LoadPackGloves()
    {
        Bytes mdl, vvd, vtx, vtf, bmp;
        Model m;
        std::string err;
        bmvr::ArmClipUndo undo;
        Vpk* pack = PackVpk();
        if (!pack || !pack->Get("models/weapons/v_glock_classic.mdl", mdl) || !pack->Get("models/weapons/v_glock_classic.vvd", vvd)
            || !pack->Get("models/weapons/v_glock_classic.dx90.vtx", vtx)
            || !pack->Get("materials/models/weapons/ld_hands/ld_hands_diffuse.vtf", vtf))
            err = "files missing";
        else if (!bmvr::g_ArmClip || bmvr::ClipViewmodelArms(mdl.data(), vvd.data(), vtx.data(), bmvr::g_ArmClipCuff, undo, &FindDarkTexelLocked).arms <= 0)
            err = "arms not cut";
        else if (ParseModel(mdl, vvd, vtx, "v_hands_hev_newrig", "ld_hands_mat", m, err, "arms", "ld_hands_metal")
            && OntoSkeleton(m, g_Src.model[0], err) && VtfToBmp(vtf, bmp, err))
        {
            g_Src.clipped[0] = std::move(m);
            g_Src.hasClipped[0] = g_Src.pack = true;
            g_Src.bmp[0] = std::move(bmp);
        }
        Game::logMsg("BM hands: weapon pack's gloves %s%s", g_Src.pack ? "loaded" : "NOT loaded, Black Mesa's: ", err.c_str());
    }

    bool LoadSource(std::string& err)
    {
        const bool packGuns = BmHands::g_PackGuns.load(std::memory_order_relaxed);
        if (g_Src.tried && g_Src.wantedPack == packGuns)
        {
            err = g_Src.error;
            return g_Src.ok;
        }
        g_Src = Source{};
        g_Src.tried = true;
        g_Src.wantedPack = packGuns;
        const auto dir = GameDir();
        Vpk models, textures;
        if (!models.Open(dir / "bms_models_dir.vpk") || !textures.Open(dir / "bms_textures_dir.vpk"))
        {
            g_Src.error = "cannot open Black Mesa VPKs in " + dir.string();
            err = g_Src.error;
            return false;
        }
        Bytes mdl, vvd, vtx;
        if (!models.Get("models/weapons/v_glock.mdl", mdl) || !models.Get("models/weapons/v_glock.vvd", vvd)
            || !models.Get("models/weapons/v_glock.dx90.vtx", vtx))
        {
            g_Src.error = "v_glock model files missing";
            err = g_Src.error;
            return false;
        }
        for (int v = 0; v < 2; ++v)
        {
            // HEV: the left glove's orange plates and fingertip pads are a second
            // material, v_hand_m (same v_hand base texture, metal shader).
            if (!ParseModel(mdl, vvd, vtx, kVariantSmd[v], kSkin[v], g_Src.model[v], g_Src.error, "arms",
                    v == 0 ? "v_hand_m" : nullptr))
            {
                err = g_Src.error;
                return false;
            }
            TintClothMaterials(g_Src.model[v], kSkin[v], { &textures });
            Bytes vtf;
            const std::string tn = std::string("materials/models/weapons/v_hand/") + kSkin[v] + ".vtf";
            if (!textures.Get(tn, vtf) || !VtfToBmp(vtf, g_Src.bmp[v], g_Src.error))
            {
                if (g_Src.error.empty())
                    g_Src.error = "texture missing: " + tn;
                err = g_Src.error;
                return false;
            }
        }
        g_Src.ok = true;
        // Black Mesa: Blue Shift (user, 2026-11-18): the gun's own right hand is
        // the guard's (v_glock "arms" = guard_newrig_rework, skin hand_diffuse_1),
        // so the bare VR hands next to it looked like a second person (Black Mesa's
        // scientist). Take the bare hands from Blue Shift's own files; any failure
        // keeps the scientist hands.
        // Same for Azure Sheep: Reborn (user, 2026-11-19): its v_glock, v_shotgun
        // and v_hands carry the guard's own arms ("as_fps_hands_ref", hands skin
        // as_v_hands, sleeves as_v_sleeves).
        struct ModHands
        {
            const char* name;
            const char* folder;
            const char* modelsVpk;
            const char* materialsVpk;
            const char* smd;
            const char* skin;
            // Texture tint: the game shades these with a skin light-warp
            // (Reborn: models/humans/skin_wrp) that our glove shader does not
            // have; without it Reborn's pale skin texture came out grey-white
            // next to the warm gun hand (headless 2026-11-19: VR hand mean
            // (39,30,22) vs gun hand (42,23,9)).
            float tint[3];
            // Texture from Black Mesa's own bms_textures (null = the mod's
            // materials VPK); both = the HEV variant too (the mod's player
            // is never the scientist / HEV Gordon).
            bool textureFromBms;
            bool both;
        };
        const ModHands* mod = nullptr;
        static const ModHands kBlueShift{ "Blue Shift", "bshift", "bshift_models_dir.vpk", "bshift_materials_dir.vpk",
            "guard_newrig_rework", "hand_diffuse_1", { 1.f, 1.f, 1.f }, false, false };
        static const ModHands kReborn{ "Azure Sheep: Reborn", "asheep_reborn", "asheep_reborn_models_dir.vpk",
            "asheep_reborn_materials_dir.vpk", "as_fps_hands_ref", "as_v_hands", { 1.f, 0.75f, 0.42f }, false, false };
        // Black Mesa: Military (user, 2026-11-19): a HECU marine; its v_glock
        // puts Black Mesa's own marine_d texture on the HEV rig, and the VR
        // hands were the orange HEV glove (suit on) or the scientist (intro).
        static const ModHands kMilitary{ "Black Mesa: Military", "bmmilitary", "bmmilitary01.vpk", nullptr,
            "_hev_standardrig", "marine_d", { 1.f, 1.f, 1.f }, true, true };
        if (bmvr::IsBlueShift())
            mod = &kBlueShift;
        else if (bmvr::IsAzureSheepReborn())
            mod = &kReborn;
        else if (bmvr::IsBmMilitary())
            mod = &kMilitary;
        if (mod)
        {
            const std::filesystem::path modDir(bmvr::GameDirPath());  // the addon may live in the workshop folder
            if (!mod->textureFromBms)
                g_Src.modMaterials = modDir / mod->materialsVpk;
            Vpk modModels, modMaterials;
            Bytes mMdl, mVvd, mVtx, mVtf, mBmp;
            Model mModel;
            std::string mErr;
            const std::string vtfName = std::string("materials/models/weapons/v_hand/") + mod->skin + ".vtf";
            if (!modModels.Open(modDir / mod->modelsVpk)
                || (!mod->textureFromBms && !modMaterials.Open(modDir / mod->materialsVpk)))
                mErr = std::string("cannot open ") + mod->name + " VPKs in " + modDir.string();
            else if (!modModels.Get("models/weapons/v_glock.mdl", mMdl) || !modModels.Get("models/weapons/v_glock.vvd", mVvd)
                || !modModels.Get("models/weapons/v_glock.dx90.vtx", mVtx))
                mErr = std::string(mod->name) + " v_glock model files missing";
            else if (!ParseModel(mMdl, mVvd, mVtx, mod->smd, mod->skin, mModel, mErr))
                ;
            else if (!(mod->textureFromBms ? textures : modMaterials).Get(vtfName, mVtf))
                mErr = std::string(mod->name) + " " + mod->skin + ".vtf missing";
            else if (!VtfToBmp(mVtf, mBmp, mErr))
                ;
            else
            {
                // 32-bit BMP, BGRA after the 54-byte header.
                for (size_t o = 54; o + 3 < mBmp.size(); o += 4)
                    for (int c = 0; c < 3; ++c)
                        mBmp[o + c] = static_cast<std::uint8_t>(mBmp[o + c] * mod->tint[2 - c] + 0.5f);
                if (mod->textureFromBms)
                    TintClothMaterials(mModel, mod->skin, { &textures });
                else
                    TintClothMaterials(mModel, mod->skin, { &modMaterials, &textures });
                // The gloves get the arms as the game's guns show them: cut
                // behind the cuff, watch and sleeve in their own shape.
                bmvr::ArmClipUndo undo;
                Model cut;
                std::string cutErr;
                if (bmvr::g_ArmClip && bmvr::ModArmRig()
                    && bmvr::ClipViewmodelArms(mMdl.data(), mVvd.data(), mVtx.data(), bmvr::g_ArmClipCuff, undo, &FindDarkTexelLocked).arms > 0
                    && ParseModel(mMdl, mVvd, mVtx, mod->smd, mod->skin, cut, cutErr))
                {
                    cut.clothRgb = mModel.clothRgb;
                    cut.clothBmp = mModel.clothBmp;
                    if (mod->both)
                    {
                        g_Src.clipped[0] = cut;
                        g_Src.hasClipped[0] = true;
                    }
                    g_Src.clipped[1] = std::move(cut);
                    g_Src.hasClipped[1] = true;
                }
                if (mod->both)
                {
                    g_Src.model[0] = mModel;
                    g_Src.bmp[0] = mBmp;
                }
                g_Src.model[1] = std::move(mModel);
                g_Src.bmp[1] = std::move(mBmp);
            }
            Game::logMsg("BM hands: %s player hands %s%s", mod->name, mErr.empty() ? "loaded" : "NOT loaded, scientist hands: ",
                mErr.c_str());
        }
        else if (packGuns)
            LoadPackGloves();
        return true;
    }

    int DominantBone(const SrcVert& v)
    {
        int best = v.b[0];
        float bw = -1.f;
        for (int k = 0; k < std::min<int>(3, v.nb); ++k)
        {
            if (v.w[k] > bw)
            {
                bw = v.w[k];
                best = v.b[k];
            }
        }
        return best;
    }

    // ---- reload guide meshes (BmHands::GhostPart) ----
    // Bones + vertices of a viewmodel, and the LOD 0 triangles of every body
    // part whose dominant bones all map to a palette entry (owner[bone] >= 0).
    // Per body part only its first model (bodygroup) that has any such
    // triangle, so alternative bodygroups are not drawn twice.
    bool ParseBoneTriangles(const Bytes& mdl, const Bytes& vvd, const Bytes& vtx,
        const std::vector<const char*>& wanted, bool withChildren, Model& out, std::vector<int>& owner,
        std::string& err)
    {
        auto I = [&](const Bytes& d, size_t o) { std::int32_t v = 0; Rd(d, o, v); return v; };
        const int nb = I(mdl, 156), bi = I(mdl, 160);
        if (nb <= 0 || nb > 256)
        {
            err = "bad bone count";
            return false;
        }
        out.bones.resize(nb);
        for (int i = 0; i < nb; ++i)
        {
            const size_t o = bi + static_cast<size_t>(i) * 216;
            Bone& b = out.bones[i];
            b.name = CStr(mdl, o + I(mdl, o));
            b.parent = I(mdl, o + 4);
            V3 p;
            float q[4]{};
            Rd(mdl, o + 32, p);
            Rd(mdl, o + 44, q);
            const M4 local = FromPosQuat(p, q[0], q[1], q[2], q[3]);
            b.world = (b.parent >= 0 && b.parent < i) ? Mul(out.bones[b.parent].world, local) : local;
        }
        // Palette entry per bone: a wanted bone, or (withChildren) the first
        // wanted ancestor. Never the arms/hands riding along (pump hand).
        owner.assign(nb, -1);
        int found = 0;
        for (int i = 0; i < nb; ++i)
            for (size_t w = 0; w < wanted.size(); ++w)
                if (wanted[w] && _stricmp(out.bones[i].name.c_str(), wanted[w]) == 0)
                {
                    owner[i] = static_cast<int>(w);
                    ++found;
                }
        if (found != static_cast<int>(wanted.size()))
        {
            err = "bones missing";
            return false;
        }
        if (withChildren)
        {
            auto handBone = [](const std::string& n) {
                std::string l = n;
                for (char& c : l)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return l.rfind("l_", 0) == 0 || l.rfind("r_", 0) == 0 || l.find("wrist") != std::string::npos
                    || l.find("arm") != std::string::npos || l.find("valvebiped") != std::string::npos;
            };
            for (int i = 0; i < nb; ++i)
            {
                if (owner[i] >= 0 || handBone(out.bones[i].name))
                    continue;
                int p = out.bones[i].parent, guard = 0;
                while (p >= 0 && p < nb && owner[p] < 0 && guard++ < 64)
                    p = out.bones[p].parent;
                if (p >= 0 && p < nb && owner[p] >= 0 && out.bones[p].name == wanted[owner[p]])
                    owner[i] = owner[p];
            }
        }
        // Vertices (LOD 0, with fixups), as ParseModel.
        const int vds = I(vvd, 56), nfix = I(vvd, 48), fixs = I(vvd, 52), n0 = I(vvd, 16);
        std::vector<int> order;
        if (nfix > 0)
            for (int k = 0; k < nfix; ++k)
            {
                const int lod = I(vvd, fixs + k * 12), src = I(vvd, fixs + k * 12 + 4), num = I(vvd, fixs + k * 12 + 8);
                if (lod >= 0)
                    for (int j = 0; j < num; ++j)
                        order.push_back(src + j);
            }
        const int nverts = nfix > 0 ? static_cast<int>(order.size()) : n0;
        if (nverts <= 0 || nverts > (1 << 20))
        {
            err = "bad vertex count";
            return false;
        }
        out.verts.resize(nverts);
        for (int i = 0; i < nverts; ++i)
        {
            const size_t o = vds + static_cast<size_t>(nfix > 0 ? order[i] : i) * 48;
            SrcVert& v = out.verts[i];
            if (!Rd(vvd, o, v.w) || !Rd(vvd, o + 12, v.b) || !Rd(vvd, o + 15, v.nb)
                || !Rd(vvd, o + 16, v.pos) || !Rd(vvd, o + 28, v.nrm) || !Rd(vvd, o + 40, v.u) || !Rd(vvd, o + 44, v.v))
            {
                err = "vvd truncated";
                return false;
            }
        }
        auto ours = [&](int vi) {
            const int b = DominantBone(out.verts[vi]);
            return b >= 0 && b < nb && owner[b] >= 0;
        };
        const int nbp = I(mdl, 232), bpi = I(mdl, 236);
        const size_t vtxBp = static_cast<size_t>(I(vtx, 32));
        for (int p = 0; p < nbp && p < 64; ++p)
        {
            const size_t o = bpi + static_cast<size_t>(p) * 16;
            const int nm = I(mdl, o + 4), mi = I(mdl, o + 12);
            const size_t bp = vtxBp + static_cast<size_t>(p) * 8;
            for (int m = 0; m < nm && m < 64; ++m)
            {
                const size_t modelOff = o + mi + static_cast<size_t>(m) * 148;
                const int nmesh = I(mdl, modelOff + 72), meshi = I(mdl, modelOff + 76), vidx = I(mdl, modelOff + 84);
                const size_t mh = bp + I(vtx, bp + 4) + static_cast<size_t>(m) * 8;
                const size_t lh = mh + I(vtx, mh + 4);
                const int nvm = I(vtx, lh);
                const size_t meshBase = lh + I(vtx, lh + 4);
                const size_t before = out.tris.size();
                for (int k = 0; k < nmesh && k < nvm && k < 256; ++k)
                {
                    const size_t mmo = modelOff + meshi + static_cast<size_t>(k) * 116;
                    const int voff = vidx / 48 + I(mdl, mmo + 12);
                    const size_t moff = meshBase + static_cast<size_t>(k) * 9;
                    const int nsg = I(vtx, moff);
                    for (int si = 0; si < nsg && si < 64; ++si)
                    {
                        const size_t sgo = moff + I(vtx, moff + 4) + static_cast<size_t>(si) * 25;
                        const int nv = I(vtx, sgo), vrel = I(vtx, sgo + 4), ni = I(vtx, sgo + 8), irel = I(vtx, sgo + 12);
                        if (nv <= 0 || ni <= 0 || nv > 65536 || ni > (1 << 22))
                            continue;
                        std::vector<int> orig(nv);
                        for (int q = 0; q < nv; ++q)
                        {
                            std::uint16_t id = 0;
                            Rd(vtx, sgo + vrel + static_cast<size_t>(q) * 9 + 4, id);
                            orig[q] = voff + id;
                        }
                        for (int q = 0; q + 2 < ni; q += 3)
                        {
                            std::uint16_t a = 0, b = 0, c = 0;
                            Rd(vtx, sgo + irel + 2 * static_cast<size_t>(q), a);
                            Rd(vtx, sgo + irel + 2 * static_cast<size_t>(q + 1), b);
                            Rd(vtx, sgo + irel + 2 * static_cast<size_t>(q + 2), c);
                            if (a >= nv || b >= nv || c >= nv || orig[a] < 0 || orig[b] < 0 || orig[c] < 0
                                || orig[a] >= nverts || orig[b] >= nverts || orig[c] >= nverts)
                                continue;
                            if (ours(orig[a]) && ours(orig[b]) && ours(orig[c]))
                                out.tris.push_back({ orig[a], orig[b], orig[c] });
                        }
                    }
                }
                if (out.tris.size() > before)
                    break; // this body part's first model with the part
            }
        }
        if (out.tris.empty())
        {
            err = "no triangles on the part's bones";
            return false;
        }
        return true;
    }

    // Outline direction: the normal averaged over every vertex at the same
    // spot (the game splits vertices at hard edges, and pushing those apart
    // along their own normals opens cracks in the outline). Stored in
    // weights[1..3]: the guide's vertex shader is rigid (joint 0 only).
    void WeldOutlineNormals(VrHandMeshAsset& a)
    {
        std::unordered_map<long long, V3> sum;
        auto key = [](const VrHandVertex& v, int joint) {
            auto q = [](float x) { return static_cast<long long>(std::llround(x * 200.f)) & 0xFFFFF; };
            return (static_cast<long long>(joint) << 60) | (q(v.position[0]) << 40) | (q(v.position[1]) << 20) | q(v.position[2]);
        };
        for (const auto& v : a.vertices)
        {
            V3& s = sum[key(v, v.joints[0])];
            s = s + V3{ v.normal[0], v.normal[1], v.normal[2] };
        }
        for (auto& v : a.vertices)
        {
            const V3 n = Norm(sum[key(v, v.joints[0])]);
            v.weights[1] = n.x;
            v.weights[2] = n.y;
            v.weights[3] = n.z;
        }
    }

    struct GhostCache
    {
        bool tried = false;
        bool ok = false;
        VrHandMeshAsset asset;
    };
    GhostCache g_Ghost[ReloadGhost::kMeshCount];
    Vpk g_GhostVpk;
    bool g_GhostVpkTried = false, g_GhostVpkOk = false;
    Vpk g_PackVpk;
    bool g_PackVpkTried = false, g_PackVpkOk = false;

    // The vpk of Juniez's Classic Weapons Pack: subscribed on the Workshop
    // (steamapps/workshop/content/362890/2332773947 beside common/), else put
    // into bms/custom by hand.
    bool OpenPackVpk()
    {
        if (g_PackVpkTried)
            return g_PackVpkOk;
        g_PackVpkTried = true;
        const std::filesystem::path places[] = {
            GameDir().parent_path().parent_path().parent_path() / "workshop" / "content" / "362890" / "2332773947",
            GameDir() / "custom" };
        for (const auto& place : places)
        {
            std::error_code ec;
            for (std::filesystem::directory_iterator it(place, ec), end; !ec && it != end; it.increment(ec))
            {
                if (_stricmp(it->path().extension().string().c_str(), ".vpk") != 0)
                    continue;
                Vpk v;
                if (v.Open(it->path()) && v.entries.count("models/weapons/v_glock_classic.mdl"))
                {
                    g_PackVpk = std::move(v);
                    return g_PackVpkOk = true;
                }
            }
        }
        return false;
    }
    Vpk* PackVpk() { return OpenPackVpk() ? &g_PackVpk : nullptr; }
}

bool BmHands::GhostPart(int part, VrHandMeshAsset& out, std::string& error)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (part < 0 || part >= ReloadGhost::kMeshCount)
    {
        error = "bad part";
        return false;
    }
    GhostCache& cache = g_Ghost[part];
    if (cache.tried)
    {
        if (cache.ok)
            out = cache.asset;
        else
            error = "failed earlier";
        return cache.ok;
    }
    cache.tried = true;
    const ReloadGhost::PartDef& def = ReloadGhost::Def(part);
    // No such part in the running game (Blue Shift: no crossbow handle, no
    // stand-in glock round). Its null model crashed Blue Shift on the first
    // glove load (strlen in std::string, 2026-12-02).
    if (!def.model)
    {
        error = "not in this game";
        return false;
    }
    // The running game's own guns: Blue Shift ships its own viewmodels under
    // the same names (no fallback to Black Mesa's: other meshes, other bones).
    // Its folder is the running game's (the Workshop copy is not Black
    // Mesa\bshift, and the two can be different versions).
    const bool blueShift = bmvr::IsBlueShift();
    const bool pack = part >= ReloadGhost::kCount;
    if (pack && !OpenPackVpk())
    {
        error = "weapon pack not installed";
        return false;
    }
    const std::filesystem::path vpkPath = blueShift
        ? std::filesystem::path(bmvr::GameDirPath()) / "bshift_models_dir.vpk"
        : GameDir() / "bms_models_dir.vpk";
    if (!pack && !g_GhostVpkTried)
    {
        g_GhostVpkTried = true;
        g_GhostVpkOk = g_GhostVpk.Open(vpkPath);
    }
    if (!pack && !g_GhostVpkOk)
    {
        error = blueShift ? "cannot open bshift_models_dir.vpk" : "cannot open bms_models_dir.vpk";
        Game::logMsg("Reload guide %s: %s", def.name, error.c_str());
        return false;
    }
    std::string base = def.model;
    const size_t dot = base.rfind(".mdl");
    if (dot != std::string::npos)
        base.resize(dot);
    const Vpk& vpk = pack ? g_PackVpk : g_GhostVpk;
    Bytes mdl, vvd, vtx;
    if (!vpk.Get(base + ".mdl", mdl) || !vpk.Get(base + ".vvd", vvd) || !vpk.Get(base + ".dx90.vtx", vtx))
    {
        error = "model files missing: " + base;
        Game::logMsg("Reload guide %s: %s", def.name, error.c_str());
        return false;
    }
    std::vector<const char*> wanted;
    for (const char* b : def.bones)
        if (b)
            wanted.push_back(b);
    Model model;
    std::vector<int> owner;
    if (!ParseBoneTriangles(mdl, vvd, vtx, wanted, def.withChildren, model, owner, error))
    {
        Game::logMsg("Reload guide %s (%s): %s", def.name, def.model, error.c_str());
        return false;
    }
    // Vertices in their palette bone's own frame (model units), the frame the
    // viewmodel's bone-to-world matrices place them from.
    std::vector<M4> toBone(wanted.size());
    std::vector<int> boneIndex(wanted.size(), -1);
    for (size_t i = 0; i < model.bones.size(); ++i)
        for (size_t w = 0; w < wanted.size(); ++w)
            if (_stricmp(model.bones[i].name.c_str(), wanted[w]) == 0)
                boneIndex[w] = static_cast<int>(i);
    for (size_t w = 0; w < wanted.size(); ++w)
        toBone[w] = Inv(model.bones[boneIndex[w]].world);
    VrHandMeshAsset& a = cache.asset;
    a = VrHandMeshAsset{};
    std::unordered_map<int, std::uint16_t> remap;
    V3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
    for (const auto& t : model.tris)
    {
        if (def.minX > -1e8f)
        {
            bool beyond = true;
            for (int k = 0; k < 3; ++k)
                beyond = beyond && XformP(toBone[0], model.verts[t[k]].pos).x > def.minX;
            if (!beyond)
                continue;
        }
        std::uint16_t idx[3];
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k)
        {
            const int src = t[k];
            auto it = remap.find(src);
            if (it != remap.end())
            {
                idx[k] = it->second;
                continue;
            }
            if (a.vertices.size() >= 65535)
            {
                ok = false;
                break;
            }
            const SrcVert& sv = model.verts[src];
            const int j = owner[DominantBone(sv)];
            VrHandVertex v{};
            const V3 p = XformP(toBone[j], sv.pos);
            const V3 n = Norm(XformN(toBone[j], sv.nrm));
            v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
            v.uv[0] = sv.u; v.uv[1] = sv.v;
            v.weights[0] = 1.f;
            v.joints[0] = static_cast<std::uint8_t>(j);
            lo = { (std::min)(lo.x, sv.pos.x), (std::min)(lo.y, sv.pos.y), (std::min)(lo.z, sv.pos.z) };
            hi = { (std::max)(hi.x, sv.pos.x), (std::max)(hi.y, sv.pos.y), (std::max)(hi.z, sv.pos.z) };
            idx[k] = static_cast<std::uint16_t>(a.vertices.size());
            remap.emplace(src, idx[k]);
            a.vertices.push_back(v);
        }
        if (!ok)
            break;
        a.indices.insert(a.indices.end(), { idx[0], idx[1], idx[2] });
    }
    WeldOutlineNormals(a);
    for (const char* w : wanted)
    {
        a.jointNames.push_back(w);
        a.jointParents.push_back(-1);
        VrHandMatrix4 id;
        for (int k = 0; k < 4; ++k)
            id.m[k * 5] = 1.f;
        a.bindMatrices.push_back(id);
        a.inverseBindMatrices.push_back(id);
    }
    a.fallbackColorArgb = 0xFFFFFFFFu;
    a.sourcePath = std::string("bmghost:") + def.name;
    cache.ok = a.IsValid();
    Game::logMsg("Reload guide %s: %zu triangles, %zu vertices from %s (model-space size %.1f x %.1f x %.1f)%s",
        def.name, a.indices.size() / 3, a.vertices.size(), def.model, hi.x - lo.x, hi.y - lo.y, hi.z - lo.z,
        cache.ok ? "" : " - INVALID");
    if (!cache.ok)
    {
        error = "built asset invalid";
        return false;
    }
    out = cache.asset;
    return true;
}

namespace
{
    struct PickupCache
    {
        bool ok = false;
        VrHandMeshAsset asset;
        float lo[3]{}, hi[3]{};
        std::string error;
    };
    std::unordered_map<std::string, PickupCache> g_Pickup;
    Vpk g_BmsVpk;   // Blue Shift: Black Mesa's own models, the fallback
    bool g_BmsVpkTried = false, g_BmsVpkOk = false;
    // HL2's props (props_junk, props_c17: pallets, buckets, chairs), which the game
    // mounts after its own (gameinfo.txt hl2/hl2_models.vpk; user 2026-12-13: a
    // pallet and a bucket never lit).
    Vpk g_Hl2Vpk;
    bool g_Hl2VpkTried = false, g_Hl2VpkOk = false;

    bool ReadLooseFile(const std::filesystem::path& p, Bytes& out)
    {
        std::ifstream f(p, std::ios::binary);
        if (!f)
            return false;
        f.seekg(0, std::ios::end);
        const std::streamoff n = f.tellg();
        if (n <= 0 || n > (64 << 20))
            return false;
        f.seekg(0, std::ios::beg);
        out.resize(static_cast<size_t>(n));
        f.read(reinterpret_cast<char*>(out.data()), n);
        return f.gcount() == n;
    }
}

namespace
{
    // g_Mutex held.
    void OpenPickupVpks()
    {
        // The running game's models (as the reload guides), then Black Mesa's
        // (Blue Shift), then a loose file in the game folder (custom maps).
        const bool blueShift = bmvr::IsBlueShift();
        if (!g_GhostVpkTried)
        {
            g_GhostVpkTried = true;
            g_GhostVpkOk = g_GhostVpk.Open(blueShift ? std::filesystem::path(bmvr::GameDirPath()) / "bshift_models_dir.vpk"
                                                     : GameDir() / "bms_models_dir.vpk");
        }
        if (blueShift && !g_BmsVpkTried)
        {
            g_BmsVpkTried = true;
            g_BmsVpkOk = g_BmsVpk.Open(GameDir() / "bms_models_dir.vpk");
        }
        if (!g_Hl2VpkTried)
        {
            g_Hl2VpkTried = true;
            g_Hl2VpkOk = g_Hl2Vpk.Open(GameDir().parent_path() / "hl2" / "hl2_models_dir.vpk");
            Game::logMsg("Pickup highlight: HL2 models %s", g_Hl2VpkOk ? "mounted" : "not found");
        }
    }
}

void BmHands::OpenPickupArchives()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    OpenPickupVpks();
}

bool BmHands::PickupMesh(const std::string& modelPath, VrHandMeshAsset& out, float lo[3], float hi[3], std::string& error)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    std::string key = modelPath;
    for (char& c : key)
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto found = g_Pickup.find(key);
    if (found != g_Pickup.end())
    {
        const PickupCache& c = found->second;
        if (!c.ok)
        {
            error = c.error;
            return false;
        }
        out = c.asset;
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = c.lo[k];
            hi[k] = c.hi[k];
        }
        return true;
    }
    PickupCache& cache = g_Pickup[key];
    auto fail = [&](const std::string& why) {
        cache.error = error = why;
        Game::logMsg("Pickup highlight %s: %s", key.c_str(), why.c_str());
        return false;
    };
    std::string base = key;
    const size_t dot = base.rfind(".mdl");
    if (dot == std::string::npos || base.empty())
        return fail("not a model");
    base.resize(dot);
    OpenPickupVpks();
    Bytes mdl, vvd, vtx;
    auto fromVpk = [&](const Vpk& v) {
        return v.Get(base + ".mdl", mdl) && v.Get(base + ".vvd", vvd) && v.Get(base + ".dx90.vtx", vtx);
    };
    bool have = (g_GhostVpkOk && fromVpk(g_GhostVpk)) || (g_BmsVpkOk && fromVpk(g_BmsVpk))
        || (g_Hl2VpkOk && fromVpk(g_Hl2Vpk));
    if (!have)
    {
        const std::filesystem::path dir = std::filesystem::path(bmvr::GameDirPath());
        have = ReadLooseFile(dir / (base + ".mdl"), mdl) && ReadLooseFile(dir / (base + ".vvd"), vvd)
            && ReadLooseFile(dir / (base + ".dx90.vtx"), vtx);
    }
    if (!have)
        return fail("model files not found");
    // Every bone is its own palette entry for the parse. The vertices stay in
    // model space, each on its dominant bone with that bone's poseToBone as
    // the inverse bind: the draw places them with the bones the game draws the
    // item with (SetupBones: a ragdoll, a model whose idle pose is not its
    // bind pose; user 2026-12-13: the grenade's outline was off). More bones
    // than the shader takes: one joint, the entity's model-to-world.
    std::vector<std::string> names;
    std::vector<int> parents;
    std::vector<VrHandMatrix4> poseToBone;
    {
        std::int32_t nb = 0, bi = 0;
        Rd(mdl, 156, nb);
        Rd(mdl, 160, bi);
        if (nb <= 0 || nb > 256)
            return fail("bad bone count");
        for (int i = 0; i < nb; ++i)
        {
            // mstudiobone_t (216 bytes): name +0, parent +4, poseToBone
            // (matrix3x4_t rows) +96.
            const size_t o = bi + static_cast<size_t>(i) * 216;
            std::int32_t rel = 0, parent = -1;
            Rd(mdl, o, rel);
            Rd(mdl, o + 4, parent);
            names.push_back(CStr(mdl, o + rel));
            parents.push_back(parent >= 0 && parent < i ? parent : -1);
            float rows[12]{};
            VrHandMatrix4 m;
            m.m[15] = 1.f;
            if (Rd(mdl, o + 96, rows))
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        m.m[c * 4 + r] = rows[r * 4 + c];
            poseToBone.push_back(m);
        }
    }
    const bool perBone = static_cast<int>(names.size()) <= kPickupMaxBones;
    std::vector<const char*> wanted;
    for (const std::string& n : names)
        wanted.push_back(n.c_str());
    Model model;
    std::vector<int> owner;
    std::string perr;
    if (!ParseBoneTriangles(mdl, vvd, vtx, wanted, false, model, owner, perr))
        return fail(perr);
    VrHandMeshAsset& a = cache.asset;
    a = VrHandMeshAsset{};
    std::unordered_map<int, std::uint16_t> remap;
    V3 mn{ 1e9f, 1e9f, 1e9f }, mx{ -1e9f, -1e9f, -1e9f };
    for (const auto& t : model.tris)
    {
        std::uint16_t idx[3];
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k)
        {
            const int src = t[k];
            auto it = remap.find(src);
            if (it != remap.end())
            {
                idx[k] = it->second;
                continue;
            }
            if (a.vertices.size() >= 65535)
            {
                ok = false;
                break;
            }
            const SrcVert& sv = model.verts[src];
            VrHandVertex v{};
            const V3 n = Norm(sv.nrm);
            v.position[0] = sv.pos.x; v.position[1] = sv.pos.y; v.position[2] = sv.pos.z;
            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
            v.uv[0] = sv.u; v.uv[1] = sv.v;
            v.weights[0] = 1.f;
            v.joints[0] = 0;
            if (perBone)
            {
                const int b = DominantBone(sv);
                v.joints[0] = static_cast<std::uint8_t>(b >= 0 && b < static_cast<int>(names.size()) ? b : 0);
            }
            mn = { (std::min)(mn.x, sv.pos.x), (std::min)(mn.y, sv.pos.y), (std::min)(mn.z, sv.pos.z) };
            mx = { (std::max)(mx.x, sv.pos.x), (std::max)(mx.y, sv.pos.y), (std::max)(mx.z, sv.pos.z) };
            idx[k] = static_cast<std::uint16_t>(a.vertices.size());
            remap.emplace(src, idx[k]);
            a.vertices.push_back(v);
        }
        if (!ok)
            break;
        a.indices.insert(a.indices.end(), { idx[0], idx[1], idx[2] });
    }
    WeldOutlineNormals(a);
    VrHandMatrix4 id;
    for (int k = 0; k < 4; ++k)
        id.m[k * 5] = 1.f;
    if (perBone)
    {
        for (size_t b = 0; b < names.size(); ++b)
        {
            a.jointNames.push_back(names[b]);
            a.jointParents.push_back(parents[b]);
            a.bindMatrices.push_back(id);
            a.inverseBindMatrices.push_back(poseToBone[b]);
        }
    }
    else
    {
        a.jointNames.push_back(kPickupModelJoint);
        a.jointParents.push_back(-1);
        a.bindMatrices.push_back(id);
        a.inverseBindMatrices.push_back(id);
    }
    a.fallbackColorArgb = 0xFFFFFFFFu;
    a.sourcePath = "bmpickup:" + key;
    cache.lo[0] = mn.x; cache.lo[1] = mn.y; cache.lo[2] = mn.z;
    cache.hi[0] = mx.x; cache.hi[1] = mx.y; cache.hi[2] = mx.z;
    cache.ok = a.IsValid();
    if (!cache.ok)
        return fail("built asset invalid");
    Game::logMsg("Pickup highlight %s: %zu triangles, %zu vertices (size %.1f x %.1f x %.1f)", key.c_str(),
        a.indices.size() / 3, a.vertices.size(), mx.x - mn.x, mx.y - mn.y, mx.z - mn.z);
    out = a;
    for (int k = 0; k < 3; ++k)
    {
        lo[k] = cache.lo[k];
        hi[k] = cache.hi[k];
    }
    return true;
}

bool BmHands::GloveCuff(Variant variant, int hand, VrHandMeshAsset& cuff, VrHandMeshAsset& cap)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    const int vi = variant == Variant::Hev ? 0 : 1;
    if (hand < 0 || hand > 1 || !g_CuffValid[vi][hand])
        return false;
    cuff = g_Cuff[vi][hand];
    cap = g_CuffCap[vi][hand];
    return true;
}

namespace
{
    // g_Mutex held, after LoadSource (it names the mod's materials VPK).
    bool FindDarkTexel(const std::string& material, float uv[2])
    {
        struct Entry { bool ok = false; float uv[2]{}; };
        static std::map<std::string, Entry> s_known;
        // Juniez's Classic Weapons Pack gloves (ld_hands_diffuse.vtf, both
        // materials): its darkest 32 px, found from the texture.
        if (_strnicmp(material.c_str(), "ld_hands", 8) == 0)
        {
            uv[0] = 0.8203f;
            uv[1] = 0.1406f;
            return true;
        }
        const auto it = s_known.find(material);
        if (it != s_known.end())
        {
            if (it->second.ok)
                std::copy(it->second.uv, it->second.uv + 2, uv);
            return it->second.ok;
        }
        Entry& e = s_known[material];
        const std::string name = "materials/models/weapons/v_hand/" + material + ".vtf";
        Bytes vtf, bmp;
        std::string err;
        Vpk mod, bms;
        if (!(!g_Src.modMaterials.empty() && mod.Open(g_Src.modMaterials) && mod.Get(name, vtf))
            && !(bms.Open(GameDir() / "bms_textures_dir.vpk") && bms.Get(name, vtf)))
            return false;
        if (!VtfToBmp(vtf, bmp, err))
            return false;
        std::int32_t w = 0, h = 0;
        std::memcpy(&w, bmp.data() + 18, 4);
        std::memcpy(&h, bmp.data() + 22, 4);
        constexpr int kBlock = 8;
        long best = -1;
        for (int y = 0; y + kBlock <= h; y += kBlock)
            for (int x = 0; x + kBlock <= w; x += kBlock)
            {
                long sum = 0;
                for (int j = 0; j < kBlock; ++j)
                    for (int i = 0; i < kBlock; ++i)
                    {
                        const std::uint8_t* t = bmp.data() + 54 + (static_cast<size_t>(y + j) * w + x + i) * 4;
                        sum += t[0] + t[1] + t[2];
                    }
                if (best < 0 || sum < best)
                {
                    best = sum;
                    e.uv[0] = (static_cast<float>(x) + kBlock * 0.5f) / static_cast<float>(w);
                    e.uv[1] = 1.f - (static_cast<float>(y) + kBlock * 0.5f) / static_cast<float>(h);   // rows bottom-up
                }
            }
        e.ok = best >= 0;
        Game::logMsg("BM hands: %s darkest spot %.3f %.3f (mean %ld of 255)", material.c_str(), e.uv[0], e.uv[1],
            best / (3L * kBlock * kBlock));
        std::copy(e.uv, e.uv + 2, uv);
        return e.ok;
    }
}

bool BmHands::DarkTexel(const char* material, float uv[2])
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    std::string err;
    return material && material[0] && LoadSource(err) && FindDarkTexel(material, uv);
}

bool BmHands::GunCuffCap(Variant variant, int hand, VrHandMeshAsset& out)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    const int vi = variant == Variant::Hev ? 0 : 1;
    if (hand < 0 || hand > 1 || !g_GunCapValid[vi][hand])
        return false;
    out = g_GunCap[vi][hand];
    return true;
}

const char* const BmHands::kArmCapBones[2][BmHands::kArmCapBoneCount] = {
    { "L_Wrist", "L_Forearm", "L_Arm", "SCI_Hand_Forearm_L", "gman_arms_l" },
    { "R_Wrist", "R_Forearm", "R_Arm", "SCI_Hand_Forearm_R", "gman_arms_r" } };

namespace
{
    // Gun-hand arm caps (BmHands::GunArmCaps), per variant, built once.
    BmHands::ArmCaps g_ArmCaps[2][2];     // [variant][side]
    int g_ArmCapsState[2][2] = {};        // 0 not built, 1 built, -1 failed

    bool IsArmBone(const std::string& n, int side)
    {
        return side == 0
            ? (_strnicmp(n.c_str(), "L_", 2) == 0 || _stricmp(n.c_str(), "SCI_Hand_Forearm_L") == 0
                || _stricmp(n.c_str(), "gman_arms_l") == 0)
            : (_strnicmp(n.c_str(), "R_", 2) == 0 || _stricmp(n.c_str(), "SCI_Hand_Forearm_R") == 0
                || _stricmp(n.c_str(), "gman_arms_r") == 0);
    }

    // 16 x 4 BMP, texel column i = colours[i] (cloth caps' per-loop colour).
    void PaletteBmp(Bytes& bmp, const std::vector<std::array<float, 3>>& colours)
    {
        const int w = 16, h = 4;
        const size_t pix = static_cast<size_t>(w) * h * 4;
        bmp.assign(54 + pix, 0);
        auto put32 = [&](size_t o, std::uint32_t v) { std::memcpy(bmp.data() + o, &v, 4); };
        auto put16 = [&](size_t o, std::uint16_t v) { std::memcpy(bmp.data() + o, &v, 2); };
        bmp[0] = 'B';
        bmp[1] = 'M';
        put32(2, static_cast<std::uint32_t>(bmp.size()));
        put32(10, 54);
        put32(14, 40);
        put32(18, w);
        put32(22, h);
        put16(26, 1);
        put16(28, 32);
        put32(34, static_cast<std::uint32_t>(pix));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const std::array<float, 3> c = x < static_cast<int>(colours.size()) ? colours[x]
                    : std::array<float, 3>{ 46.f, 44.f, 42.f };
                std::uint8_t* o = bmp.data() + 54 + (static_cast<size_t>(y) * w + x) * 4;
                o[0] = static_cast<std::uint8_t>((std::min)(255.f, c[2]));
                o[1] = static_cast<std::uint8_t>((std::min)(255.f, c[1]));
                o[2] = static_cast<std::uint8_t>((std::min)(255.f, c[0]));
                o[3] = 255;
            }
    }

    // Open edge loops of one arm (all materials), each fanned to its
    // centre; positions in model space (bind pose, model units), weights of
    // the loop's own vertices (the centre takes their mean).
    bool BuildArmCaps(const Model& mdl, const Bytes& skinBmp, int vi, int side, BmHands::ArmCaps& out)
    {
        using BmHands::kArmCapBoneCount;
        out = BmHands::ArmCaps{};
        int boneIdx[kArmCapBoneCount];
        for (int j = 0; j < kArmCapBoneCount; ++j)
        {
            boneIdx[j] = -1;
            for (size_t b = 0; b < mdl.bones.size(); ++b)
                if (_stricmp(mdl.bones[b].name.c_str(), BmHands::kArmCapBones[side][j]) == 0)
                    boneIdx[j] = static_cast<int>(b);
            const M4 inv = boneIdx[j] >= 0 ? Inv(mdl.bones[boneIdx[j]].world) : M4{};
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    out.invBind[j][r * 4 + c] = inv.m[c * 4 + r];
        }
        auto jointOf = [&](int bone) {
            for (int j = 0; j < kArmCapBoneCount; ++j)
                if (boneIdx[j] == bone)
                    return j;
            return -1;
        };
        auto dominant = [&](const SrcVert& v) {
            int best = v.b[0];
            float bw = -1.f;
            for (int k = 0; k < std::min<int>(3, v.nb); ++k)
                if (v.w[k] > bw)
                {
                    bw = v.w[k];
                    best = v.b[k];
                }
            return best;
        };
        std::vector<std::array<float, 3>> clothColors;   // cloth texture palette, 16 x 4 texels
        // Weld seam-split vertices by position (0.001 units).
        std::map<std::array<int, 3>, int> weld;
        std::vector<int> wid(mdl.verts.size(), -1);
        auto welded = [&](int v) {
            if (wid[v] >= 0)
                return wid[v];
            const V3& p = mdl.verts[v].pos;
            const std::array<int, 3> k = { static_cast<int>(std::lround(p.x * 1e3f)),
                static_cast<int>(std::lround(p.y * 1e3f)), static_cast<int>(std::lround(p.z * 1e3f)) };
            auto it = weld.find(k);
            if (it == weld.end())
                it = weld.emplace(k, v).first;
            return wid[v] = it->second;
        };
        struct E { int n = 0; int a = 0, b = 0; bool skin = false; int mat = 0; };
        std::map<std::pair<int, int>, E> edges;
        for (size_t t = 0; t < mdl.allTris.size(); ++t)
        {
            const auto& tri = mdl.allTris[t];
            bool right = true;
            for (int k = 0; k < 3 && right; ++k)
            {
                const int d = dominant(mdl.verts[tri[k]]);
                right = d >= 0 && d < static_cast<int>(mdl.bones.size()) && IsArmBone(mdl.bones[d].name, side);
            }
            if (!right)
                continue;
            for (int e = 0; e < 3; ++e)
            {
                const int a = tri[e], b = tri[(e + 1) % 3];
                int u = welded(a), w = welded(b);
                if (u == w)
                    continue;
                E& x = edges[{ std::min(u, w), std::max(u, w) }];
                ++x.n;
                x.a = a;
                x.b = b;
                x.skin = mdl.allTriSkin[t] != 0;
                x.mat = t < mdl.allTriMat.size() ? mdl.allTriMat[t] : 0;
            }
        }
        // Chain the open edges (a -> b in triangle order) into loops.
        std::multimap<int, const E*> from;
        for (const auto& kv : edges)
            if (kv.second.n == 1)
                from.emplace(welded(kv.second.a), &kv.second);
        std::set<const E*> used;
        for (const auto& start : from)
        {
            if (used.count(start.second))
                continue;
            std::vector<const E*> loop{ start.second };
            used.insert(start.second);
            const int first = welded(start.second->a);
            int at = welded(start.second->b);
            bool closed = false;
            while (loop.size() < 512)
            {
                if (at == first)
                {
                    closed = true;
                    break;
                }
                const E* next = nullptr;
                auto range = from.equal_range(at);
                for (auto it = range.first; it != range.second; ++it)
                    if (!used.count(it->second))
                    {
                        next = it->second;
                        break;
                    }
                if (!next)
                    break;
                used.insert(next);
                loop.push_back(next);
                at = welded(next->b);
            }
            if (!closed || loop.size() < 3)
            {
                ++out.rejected;
                continue;
            }
            int skinEdges = 0;
            for (const E* e : loop)
                skinEdges += e->skin ? 1 : 0;
            const bool skin = skinEdges * 2 >= static_cast<int>(loop.size());
            VrHandMeshAsset& cap = skin ? out.skin : out.cloth;
            // Cloth: the loop's own material colour, a little darker (the
            // inside of the sleeve; user 2026-12-01: "tinted same color").
            int clothTexel = -1;
            if (!skin)
            {
                std::map<int, int> votes;
                for (const E* e : loop)
                    ++votes[e->mat];
                int mat = loop[0]->mat, best = -1;
                for (const auto& kv : votes)
                    if (kv.second > best)
                    {
                        best = kv.second;
                        mat = kv.first;
                    }
                std::array<float, 3> rgb = { 46.f, 44.f, 42.f };
                if (mat >= 0 && mat < static_cast<int>(mdl.materials.size()))
                {
                    auto it = mdl.clothRgb.find(mdl.materials[mat]);
                    if (it != mdl.clothRgb.end())
                        rgb = { it->second[0] * 0.8f, it->second[1] * 0.8f, it->second[2] * 0.8f };
                }
                for (size_t i = 0; i < clothColors.size(); ++i)
                    if (clothColors[i] == rgb)
                        clothTexel = static_cast<int>(i);
                if (clothTexel < 0 && clothColors.size() < 16)
                {
                    clothColors.push_back(rgb);
                    clothTexel = static_cast<int>(clothColors.size()) - 1;
                }
                if (clothTexel < 0)
                    clothTexel = 0;
            }
            // Ring vertices -> cap vertices; reject loops on other bones.
            auto toCapVertex = [&](const SrcVert& s, VrHandVertex& o) {
                o.position[0] = s.pos.x; o.position[1] = s.pos.y; o.position[2] = s.pos.z;
                o.uv[0] = s.u; o.uv[1] = s.v;
                int n = 0;
                for (int k = 0; k < std::min<int>(3, s.nb); ++k)
                {
                    if (s.w[k] <= 0.f)
                        continue;
                    const int j = jointOf(s.b[k]);
                    if (j < 0)
                        return false;
                    o.joints[n] = static_cast<std::uint8_t>(j);
                    o.weights[n] = s.w[k];
                    ++n;
                }
                return n > 0;
            };
            std::vector<VrHandVertex> ring;
            bool ok = true;
            for (const E* e : loop)
            {
                VrHandVertex v{};
                ok = ok && toCapVertex(mdl.verts[e->a], v);
                if (clothTexel >= 0)
                {
                    v.uv[0] = (clothTexel + 0.5f) / 16.f;
                    v.uv[1] = 0.5f;
                }
                ring.push_back(v);
            }
            if (!ok || cap.vertices.size() + ring.size() + 1 >= 65535)
            {
                ++out.rejected;
                continue;
            }
            VrHandVertex c{};
            float jw[kArmCapBoneCount]{};
            for (const auto& v : ring)
            {
                for (int k = 0; k < 3; ++k)
                    c.position[k] += v.position[k] / static_cast<float>(ring.size());
                c.uv[0] += v.uv[0] / static_cast<float>(ring.size());
                c.uv[1] += v.uv[1] / static_cast<float>(ring.size());
                for (int k = 0; k < 4; ++k)
                    if (v.weights[k] > 0.f)
                        jw[v.joints[k]] += v.weights[k];
            }
            {
                int n = 0;
                float sum = 0.f;
                for (int j = 0; j < kArmCapBoneCount && n < 4; ++j)
                    if (jw[j] > 0.f)
                    {
                        c.joints[n] = static_cast<std::uint8_t>(j);
                        c.weights[n] = jw[j];
                        sum += jw[j];
                        ++n;
                    }
                for (int k = 0; k < n; ++k)
                    c.weights[k] /= sum;
            }
            // Fan winding continues the mesh's (edge b -> a, centre); one
            // normal for the whole cap.
            float nrm[3]{};
            for (size_t i = 0; i < ring.size(); ++i)
            {
                const float* a = ring[i].position;
                const float* b = ring[(i + 1) % ring.size()].position;
                const float u[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
                const float w[3] = { c.position[0] - b[0], c.position[1] - b[1], c.position[2] - b[2] };
                nrm[0] += u[1] * w[2] - u[2] * w[1];
                nrm[1] += u[2] * w[0] - u[0] * w[2];
                nrm[2] += u[0] * w[1] - u[1] * w[0];
            }
            const float nl = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
            if (nl < 1e-6f)
            {
                ++out.rejected;
                continue;
            }
            const std::uint16_t base = static_cast<std::uint16_t>(cap.vertices.size());
            for (auto& v : ring)
            {
                for (int k = 0; k < 3; ++k)
                    v.normal[k] = nrm[k] / nl;
                cap.vertices.push_back(v);
            }
            for (int k = 0; k < 3; ++k)
                c.normal[k] = nrm[k] / nl;
            const std::uint16_t ci = static_cast<std::uint16_t>(cap.vertices.size());
            cap.vertices.push_back(c);
            for (size_t i = 0; i < ring.size(); ++i)
            {
                cap.indices.push_back(static_cast<std::uint16_t>(base + (i + 1) % ring.size()));
                cap.indices.push_back(static_cast<std::uint16_t>(base + i));
                cap.indices.push_back(ci);
            }
            for (const auto& v : cap.vertices)
                for (int k = 0; k < 4; ++k)
                    if (v.weights[k] > 0.f)
                        out.usedMask |= 1u << v.joints[k];
            ++(skin ? out.skinLoops : out.clothLoops);
        }
        for (int s = 0; s < 2; ++s)
        {
            VrHandMeshAsset& cap = s == 0 ? out.skin : out.cloth;
            if (cap.vertices.empty())
                continue;
            cap.jointNames.assign(BmHands::kArmCapBones[side], BmHands::kArmCapBones[side] + kArmCapBoneCount);
            cap.jointParents.assign(kArmCapBoneCount, -1);
            cap.bindMatrices.resize(kArmCapBoneCount);
            cap.inverseBindMatrices.resize(kArmCapBoneCount);
            for (int j = 0; j < kArmCapBoneCount; ++j)
                for (int k = 0; k < 4; ++k)
                {
                    cap.bindMatrices[j].m[k * 5] = 1.f;
                    cap.inverseBindMatrices[j].m[k * 5] = 1.f;
                }
            if (s == 0)
                cap.baseColorTextureBytes = skinBmp;
            else
                PaletteBmp(cap.baseColorTextureBytes, clothColors);
            cap.sourcePath = std::string("bm:arm_caps_") + (vi == 0 ? "hev_" : "bare_") + (side == 0 ? "left_" : "right_")
                + (s == 0 ? "skin" : "cloth");
        }
        return out.skinLoops + out.clothLoops > 0;
    }
}

bool BmHands::GunArmCaps(Variant variant, int side, ArmCaps& out)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    const int vi = variant == Variant::Hev ? 0 : 1;
    if (side < 0 || side > 1)
        return false;
    if (g_ArmCapsState[vi][side] == 0)
    {
        std::string err;
        if (!LoadSource(err))
            g_ArmCapsState[vi][side] = -1;
        else
        {
            const BmHands::ArmCaps& ac = g_ArmCaps[vi][side];
            const bool ok = BuildArmCaps(g_Src.model[vi], g_Src.bmp[vi], vi, side, g_ArmCaps[vi][side]);
            g_ArmCapsState[vi][side] = ok ? 1 : -1;
            for (const auto& kv : side == 1 ? g_Src.model[vi].clothRgb : std::map<std::string, std::array<float, 3>>{})
                Game::logMsg("BM hands %s: arm material %s mean colour %.0f %.0f %.0f", vi == 0 ? "hev" : "bare",
                    kv.first.c_str(), kv.second[0], kv.second[1], kv.second[2]);
            Game::logMsg("BM hands %s %s: gun arm caps %d skin + %d cloth loops (%d rejected), %zu + %zu triangles, joints 0x%x",
                vi == 0 ? "hev" : "bare", side == 0 ? "left" : "right", ac.skinLoops, ac.clothLoops, ac.rejected,
                ac.skin.indices.size() / 3, ac.cloth.indices.size() / 3, ac.usedMask);
        }
    }
    if (g_ArmCapsState[vi][side] != 1)
        return false;
    out = g_ArmCaps[vi][side];
    return true;
}

bool BmHands::Build(Variant variant, int hand, float scale, VrHandMeshAsset& out, std::string& error)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (!LoadSource(error))
        return false;
    const int vi = variant == Variant::Hev ? 0 : 1;
    const Model& mdl = (g_Src.hasClipped[vi] ? g_Src.clipped[vi] : g_Src.model[vi]);
    const char side = hand == 0 ? 'L' : 'R';
    const char suf = hand == 0 ? 'l' : 'r';

    // Joint plan: wrist + 5 fingers x 3 (SteamVR glove names).
    static const char* kSteam[5] = { "thumb", "index", "middle", "ring", "pinky" };
    static const char* kBm[5] = { "Thumb", "Index", "Middle", "Ring", "Pinky" };
    std::vector<std::string> names{ std::string("wrist_") + suf };
    std::vector<int> parents{ -1 };
    std::vector<std::string> src{ std::string(1, side) + "_Wrist" };
    for (int f = 0; f < 5; ++f)
    {
        for (int s = 0; s < 3; ++s)
        {
            names.push_back(std::string("finger_") + kSteam[f] + "_" + static_cast<char>('0' + s) + "_" + suf);
            parents.push_back(s == 0 ? 0 : static_cast<int>(names.size()) - 2);
            src.push_back(std::string(1, side) + "_" + kBm[f] + static_cast<char>('1' + s));
        }
    }
    std::vector<int> srcIds;
    std::map<int, int> srcToJoint;
    for (const auto& n : src)
    {
        int id = -1;
        for (size_t b = 0; b < mdl.bones.size(); ++b)
            if (mdl.bones[b].name == n)
                id = static_cast<int>(b);
        if (id < 0)
        {
            error = "missing bone " + n;
            return false;
        }
        srcToJoint[id] = static_cast<int>(srcIds.size());
        srcIds.push_back(id);
    }

    // Fingertip "nub" bones (bare hands: L_/R_Middlenub carry the middle
    // fingertip) move with the finger's last joint; without them the tip
    // triangles were dropped.
    for (int f = 0; f < 5; ++f)
    {
        const std::string nub = std::string(1, side) + "_" + kBm[f] + "nub";
        for (size_t b = 0; b < mdl.bones.size(); ++b)
            if (_stricmp(mdl.bones[b].name.c_str(), nub.c_str()) == 0)
                srcToJoint[static_cast<int>(b)] = 1 + f * 3 + 2;
    }

    // Arms cut behind the cuff: what is left of the forearm rides the wrist.
    const bool clipped = g_Src.hasClipped[vi];
    if (clipped)
        for (size_t b = 0; b < mdl.bones.size(); ++b)
            for (const std::string& n : { std::string(1, side) + "_Forearm", std::string("SCI_Hand_Forearm_") + side,
                     std::string("gman_arms_") + side, std::string("HEV_Forearm_") + side })
                if (_stricmp(mdl.bones[b].name.c_str(), n.c_str()) == 0)
                {
                    srcToJoint[static_cast<int>(b)] = 0;
                }

    // Glove model space: fingers +Z, back of hand +Y, wrist at the origin.
    auto pos = [&](int joint) { return Col(mdl.bones[srcIds[joint]].world, 3); };
    const V3 wristP = pos(0);
    const V3 finger = pos(3 * 2 + 1 + 2) - wristP;  // finger_middle_2
    const V3 thumb = pos(0 * 3 + 1 + 2) - wristP;   // finger_thumb_2
    V3 palm = Cross(finger, thumb);
    if (Len(palm) < 1e-4f)
        palm = { 0, 0, 1 };
    if (Dot(palm, { 0, 0, 1 }) < 0.f)
        palm = palm * -1.f;
    {
        const V3 tip = pos(2 * 3 + 1 + 2) - wristP;   // finger_middle_2
        const V3 idx = pos(1 * 3 + 1 + 0) - wristP;   // finger_index_0
        const V3 pky = pos(4 * 3 + 1 + 0) - wristP;   // finger_pinky_0
        Game::logMsg("BM hands %s %c: wrist->middle tip joint %.2f, index-pinky knuckles %.2f units",
            vi == 0 ? "hev" : "bare", side, Len(tip), Len(idx - pky));
    }
    M4 align = LookBasis(finger, palm);
    SetCol(align, 3, wristP);
    const M4 toModel = Inv(align);

    std::vector<M4> bind(srcIds.size());
    for (size_t j = 0; j < srcIds.size(); ++j)
    {
        bind[j] = Mul(toModel, mdl.bones[srcIds[j]].world);
        SetCol(bind[j], 3, Col(bind[j], 3) * (1.f / kUnitsPerMeter));
    }

    std::set<int> used;
    for (const auto& t : mdl.tris)
    {
        if (srcToJoint.count(DominantBone(mdl.verts[t[0]])) || srcToJoint.count(DominantBone(mdl.verts[t[1]]))
            || srcToJoint.count(DominantBone(mdl.verts[t[2]])))
            used.insert(t.begin(), t.end());
    }
    if (used.empty() || used.size() > 65535)
    {
        error = "hand vertex count " + std::to_string(used.size());
        return false;
    }

    out = VrHandMeshAsset{};
    std::unordered_map<int, std::uint16_t> remap;
    float maxZ = -1e9f;
    for (const int vi2 : used)
    {
        const SrcVert& v = mdl.verts[vi2];
        VrHandVertex o{};
        const V3 p = XformP(toModel, v.pos) * (1.f / kUnitsPerMeter);
        const V3 n = Norm(XformN(toModel, v.nrm));
        o.position[0] = p.x; o.position[1] = p.y; o.position[2] = p.z;
        o.normal[0] = n.x; o.normal[1] = n.y; o.normal[2] = n.z;
        o.uv[0] = v.u;
        o.uv[1] = v.v;
        int cnt = 0;
        float sum = 0.f;
        for (int k = 0; k < std::min<int>(3, v.nb); ++k)
        {
            const auto it = srcToJoint.find(v.b[k]);
            if (it == srcToJoint.end())
                continue;
            o.joints[cnt] = static_cast<std::uint8_t>(it->second);
            o.weights[cnt] = v.w[k];
            sum += v.w[k];
            ++cnt;
        }
        if (cnt == 0 || sum <= 0.f)
        {
            o.joints[0] = 0;
            o.weights[0] = 1.f;
        }
        else
            for (int k = 0; k < cnt; ++k)
                o.weights[k] /= sum;
        maxZ = std::max(maxZ, p.z);
        remap[vi2] = static_cast<std::uint16_t>(out.vertices.size());
        out.vertices.push_back(o);
    }
    // The fingertips go to the controller. The pack's glove by Black Mesa's own: every pose was set with that one.
    const bool packGlove = vi == 0 && g_Src.pack;
    if (packGlove)
    {
        const Model& own = g_Src.model[0];
        maxZ = -1e9f;
        for (const auto& t : own.tris)
            for (const int v : t)
                if (_strnicmp(own.bones[DominantBone(own.verts[v])].name.c_str(), src[0].c_str(), 2) == 0)
                    maxZ = std::max(maxZ, XformP(toModel, own.verts[v].pos).z / kUnitsPerMeter);
    }
    for (const auto& t : mdl.tris)
    {
        const auto a = remap.find(t[0]), b = remap.find(t[1]), c = remap.find(t[2]);
        if (a == remap.end() || b == remap.end() || c == remap.end())
            continue;
        if (a->second == b->second || b->second == c->second || a->second == c->second)
            continue;
        out.indices.push_back(a->second);
        out.indices.push_back(b->second);
        out.indices.push_back(c->second);
    }

    // Close the cuff. The glove is cut out of the first-person arm at the
    // wrist, which leaves the HEV glove's cuff open (bare hands come out
    // closed): wherever the wrist faced the eye, the glove looked hollow
    // (user, 2026-11-18/19). Open edges = edges of one triangle after
    // welding the seam-split vertices by position; those near the wrist get
    // a fan to their centre, weighted like the ring, winding continuing the
    // mesh's own (back-face shading stays right).
    {
        std::map<std::array<int, 3>, int> weld;
        std::vector<int> wid(out.vertices.size());
        for (size_t v = 0; v < out.vertices.size(); ++v)
        {
            const std::array<int, 3> k = { static_cast<int>(std::lround(out.vertices[v].position[0] * 1e4f)),
                static_cast<int>(std::lround(out.vertices[v].position[1] * 1e4f)),
                static_cast<int>(std::lround(out.vertices[v].position[2] * 1e4f)) };
            auto it = weld.find(k);
            if (it == weld.end())
                it = weld.emplace(k, static_cast<int>(v)).first;
            wid[v] = it->second;
        }
        struct E { int n = 0; std::uint16_t a = 0, b = 0; };
        std::map<std::pair<int, int>, E> edges;
        for (size_t t = 0; t + 2 < out.indices.size(); t += 3)
            for (int e = 0; e < 3; ++e)
            {
                const std::uint16_t a = out.indices[t + e], b = out.indices[t + (e + 1) % 3];
                int u = wid[a], w = wid[b];
                if (u > w) std::swap(u, w);
                E& x = edges[{ u, w }];
                ++x.n;
                x.a = a;
                x.b = b;
            }
        std::vector<std::pair<std::uint16_t, std::uint16_t>> ring;
        int openElsewhere = 0;
        for (const auto& kv : edges)
        {
            if (kv.second.n != 1)
                continue;
            const float z = 0.5f * (out.vertices[kv.second.a].position[2] + out.vertices[kv.second.b].position[2]);
            if (maxZ > 1e-4f && z < 0.3f * maxZ)
                ring.push_back({ kv.second.a, kv.second.b });
            else
                ++openElsewhere;
        }
        if (!packGlove && ring.size() >= 3 && out.vertices.size() < 65535)
        {
            VrHandVertex c = out.vertices[ring[0].first];
            float sum[3] = {};
            for (const auto& r : ring)
                for (int k = 0; k < 3; ++k)
                    sum[k] += out.vertices[r.first].position[k] + out.vertices[r.second].position[k];
            for (int k = 0; k < 3; ++k)
                c.position[k] = sum[k] / (2.f * static_cast<float>(ring.size()));
            c.normal[0] = 0.f; c.normal[1] = 0.f; c.normal[2] = -1.f;   // out of the wrist
            const std::uint16_t ci = static_cast<std::uint16_t>(out.vertices.size());
            out.vertices.push_back(c);
            for (const auto& r : ring)
            {
                out.indices.push_back(r.second);
                out.indices.push_back(r.first);
                out.indices.push_back(ci);
            }
            // The same fan for the gun's own hand (viewmodel arms with the
            // forearm folded away show this open cuff too, user 2026-11-19):
            // positions in the wrist bone's frame, model units, one joint.
            // Every variant whose cuff is open (user 2026-12-01: Blue Shift's
            // guard hands too; the scientist's are closed and get none).
            {
                const M4 toWrist = Inv(mdl.bones[srcIds[0]].world);
                VrHandMeshAsset& cap = g_GunCap[vi][hand];
                cap = VrHandMeshAsset{};
                std::map<std::uint16_t, std::uint16_t> capIdx;
                auto addVert = [&](std::uint16_t src) -> std::uint16_t {
                    auto it = capIdx.find(src);
                    if (it != capIdx.end())
                        return it->second;
                    VrHandVertex v = out.vertices[src];
                    const V3 model = XformP(align, V3{ v.position[0], v.position[1], v.position[2] } * kUnitsPerMeter);
                    const V3 p = XformP(toWrist, model);
                    const V3 n = Norm(XformN(toWrist, XformN(align, V3{ v.normal[0], v.normal[1], v.normal[2] })));
                    v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                    v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                    v.joints[0] = 0; v.joints[1] = v.joints[2] = v.joints[3] = 0;
                    v.weights[0] = 1.f; v.weights[1] = v.weights[2] = v.weights[3] = 0.f;
                    const std::uint16_t ni = static_cast<std::uint16_t>(cap.vertices.size());
                    cap.vertices.push_back(v);
                    capIdx[src] = ni;
                    return ni;
                };
                for (const auto& r : ring)
                {
                    cap.indices.push_back(addVert(r.second));
                    cap.indices.push_back(addVert(r.first));
                    cap.indices.push_back(addVert(ci));
                }
                cap.jointNames = { "wrist_cap" };
                cap.jointParents = { -1 };
                cap.bindMatrices.resize(1);
                cap.inverseBindMatrices.resize(1);
                for (int k = 0; k < 4; ++k)
                {
                    cap.bindMatrices[0].m[k * 5] = 1.f;
                    cap.inverseBindMatrices[0].m[k * 5] = 1.f;
                }
                cap.baseColorTextureBytes = g_Src.bmp[vi];
                cap.sourcePath = std::string("bm:gun_cuff_cap_") + (vi == 0 ? "hev_" : "bare_") + (hand == 0 ? "left" : "right");
                g_GunCapValid[vi][hand] = cap.IsValid();
            }
        }
        Game::logMsg("BM hands %s %c: cuff %s (%zu open edges at the wrist, %d elsewhere)",
            variant == Variant::Hev ? "hev" : "bare", side, packGlove ? "closed by the cut" : ring.size() >= 3 ? "capped" : "closed already",
            ring.size(), openElsewhere);
    }

    // Fingertips at the origin (the controller tracking point), wrist at -Z.
    for (auto& v : out.vertices)
        v.position[2] -= maxZ;
    for (auto& m : bind)
        m.m[14] -= maxZ;

    // Source bone frames before the roll below: the stock viewmodel finger
    // pose (VrStockHandPose) maps through these.
    std::vector<M4> rawBind = bind;

    // Finger joints: same frame around the bone as the HEV glove rig, so its
    // curl code (local Z hinge, ValveBiped sign) bends them into the palm.
    const float mirror = hand == 0 ? -1.f : 1.f;
    for (size_t j = 1; j < bind.size(); ++j)
    {
        const V3 d = Norm(Col(bind[j], 0));
        V3 n = V3{ 0, 1, 0 } - d * Dot(V3{ 0, 1, 0 }, d);
        n = Norm(n);
        const V3 c = Cross(d, n);
        const float a = mirror * kJointRollRightDeg[j - 1] * 3.14159265f / 180.f;
        const float ca = std::cos(a), sa = std::sin(a);
        // basis(d, n, c) * RotX(a)
        SetCol(bind[j], 0, d);
        SetCol(bind[j], 1, n * ca + c * sa);
        SetCol(bind[j], 2, n * -sa + c * ca);
    }

    // Size.
    for (auto& v : out.vertices)
        for (float& p : v.position)
            p *= scale;
    for (auto& m : bind)
        for (int k = 12; k < 15; ++k)
            m.m[k] *= scale;
    for (auto& m : rawBind)
        for (int k = 12; k < 15; ++k)
            m.m[k] *= scale;

    out.jointNames = names;
    out.jointParents = parents;
    out.sourceUnitScale = scale / kUnitsPerMeter;
    for (const M4& m : bind)
    {
        VrHandMatrix4 b, ib;
        const M4 inv = Inv(m);
        std::copy(std::begin(m.m), std::end(m.m), b.m.begin());
        std::copy(std::begin(inv.m), std::end(inv.m), ib.m.begin());
        out.bindMatrices.push_back(b);
        out.inverseBindMatrices.push_back(ib);
    }
    for (const M4& m : rawBind)
    {
        VrHandMatrix4 b;
        std::copy(std::begin(m.m), std::end(m.m), b.m.begin());
        out.sourceBoneBind.push_back(b);
    }
    out.baseColorTextureBytes = g_Src.bmp[vi];

    // Sleeve cuff (user 2026-12-01: Blue Shift's off hand ended in a flat
    // block as wide as the palm). Where the hand's skin stops at the wrist
    // because a sleeve starts there (guard arms: Blue Shift, Reborn), the
    // glove gets that sleeve back as the same short stump as the gun hand:
    // the forearm's sleeve triangles squashed along the wrist -> elbow axis
    // to bmvr_gun_hand_cuff, bmvr_gun_hand_stump_width wide, rigid on the
    // glove's wrist joint, its open ends filled with the sleeve's tint.
    // Black Mesa's own hands keep their look: the scientist's skin runs on
    // past the wrist, HEV arms have no separate sleeve material.
    g_CuffValid[vi][hand] = false;
    g_Cuff[vi][hand] = VrHandMeshAsset{};
    g_CuffCap[vi][hand] = VrHandMeshAsset{};
    if (clipped)
    {
        // The two largest other materials as modelled (sleeve with its closed
        // end, watch), in the cuff's two slots.
        std::map<int, std::vector<size_t>> perMat;
        for (size_t t = 0; t < mdl.allTris.size(); ++t)
        {
            const auto& tri = mdl.allTris[t];
            if (mdl.allTriSkin[t] || tri[0] == tri[1] || tri[1] == tri[2] || tri[0] == tri[2])
                continue;
            bool mine = true;
            for (const int v : tri)
                mine = mine && srcToJoint.count(DominantBone(mdl.verts[v]));
            if (mine)
                perMat[mdl.allTriMat[t]].push_back(t);
        }
        std::vector<int> mats;
        for (const auto& kv : perMat)
            if (kv.first < static_cast<int>(mdl.materials.size()) && kv.second.size() >= 50
                && mdl.clothBmp.count(mdl.materials[kv.first]))
                mats.push_back(kv.first);
        std::sort(mats.begin(), mats.end(), [&](int a, int b) { return perMat[a].size() > perMat[b].size(); });
        for (size_t k = 0; k < mats.size() && k < 2; ++k)
        {
            VrHandMeshAsset& part = k == 0 ? g_Cuff[vi][hand] : g_CuffCap[vi][hand];
            std::map<int, std::uint16_t> idx;
            for (const size_t t : perMat[mats[k]])
            {
                if (part.vertices.size() > 65000)
                    break;
                for (const int src : mdl.allTris[t])
                {
                    auto it = idx.find(src);
                    if (it == idx.end())
                    {
                        const SrcVert& sv = mdl.verts[src];
                        V3 p = XformP(toModel, sv.pos) * (1.f / kUnitsPerMeter);
                        p.z -= maxZ;
                        p = p * scale;
                        const V3 n = Norm(XformN(toModel, sv.nrm));
                        VrHandVertex o{};
                        o.position[0] = p.x; o.position[1] = p.y; o.position[2] = p.z;
                        o.normal[0] = n.x; o.normal[1] = n.y; o.normal[2] = n.z;
                        o.uv[0] = sv.u;
                        o.uv[1] = sv.v;
                        o.joints[0] = 0;
                        o.weights[0] = 1.f;
                        it = idx.emplace(src, static_cast<std::uint16_t>(part.vertices.size())).first;
                        part.vertices.push_back(o);
                    }
                    part.indices.push_back(it->second);
                }
            }
            part.jointNames = names;
            part.jointParents = parents;
            part.bindMatrices = out.bindMatrices;
            part.inverseBindMatrices = out.inverseBindMatrices;
            part.baseColorTextureBytes = mdl.clothBmp.at(mdl.materials[mats[k]]);
            part.sourcePath = std::string("bm:glove_") + (k == 0 ? "cuff" : "cuffcap") + (vi == 0 ? "_hev_" : "_bare_")
                + (hand == 0 ? "left" : "right");
            Game::logMsg("BM hands %s %c: %s as modelled, cut behind the cuff, %zu triangles", vi == 0 ? "hev" : "bare", side,
                mdl.materials[mats[k]].c_str(), part.indices.size() / 3);
        }
        g_CuffValid[vi][hand] = g_Cuff[vi][hand].IsValid();
    }
    else do
    {
        const std::string sd(1, side);
        auto boneId = [&](const std::string& n) {
            for (size_t b = 0; b < mdl.bones.size(); ++b)
                if (_stricmp(mdl.bones[b].name.c_str(), n.c_str()) == 0)
                    return static_cast<int>(b);
            return -1;
        };
        const int fore = boneId(sd + "_Forearm");
        if (fore < 0)
            break;
        const V3 elbow = Col(mdl.bones[fore].world, 3);
        V3 axis = elbow - wristP;
        const float len = Len(axis);
        if (len < 1e-3f)
            break;
        axis = axis * (1.f / len);
        std::set<int> foreSet;
        for (const std::string& n : { sd + "_Forearm", std::string("SCI_Hand_Forearm_") + sd,
                 std::string("gman_arms_") + static_cast<char>(std::tolower(side)) })
            if (boneId(n) >= 0)
                foreSet.insert(boneId(n));
        // Skin reach past the wrist (hand-weighted skin vertices).
        float reach = 0.f;
        for (const int u : used)
            if (srcToJoint.count(DominantBone(mdl.verts[u])))
                reach = std::max(reach, Dot(mdl.verts[u].pos - wristP, axis));
        if (reach >= 1.f)
            break;
        // Sleeve = the non-skin material with the most forearm triangles.
        std::map<int, int> perMat;
        auto foreTri = [&](size_t t) {
            for (int k = 0; k < 3; ++k)
                if (!foreSet.count(DominantBone(mdl.verts[mdl.allTris[t][k]])))
                    return false;
            return true;
        };
        for (size_t t = 0; t < mdl.allTris.size(); ++t)
            if (!mdl.allTriSkin[t] && t < mdl.allTriMat.size() && foreTri(t))
                ++perMat[mdl.allTriMat[t]];
        int sleeve = -1, best = 0;
        for (const auto& kv : perMat)
            if (kv.second > best)
            {
                best = kv.second;
                sleeve = kv.first;
            }
        if (sleeve < 0 || best < 50 || sleeve >= static_cast<int>(mdl.materials.size()))
            break;
        const std::string& sleeveMat = mdl.materials[sleeve];
        const auto bmpIt = mdl.clothBmp.find(sleeveMat);
        if (bmpIt == mdl.clothBmp.end())
            break;
        // Squash about the wrist: P' = W + Q (P - W), Q = w I + (s - w) a a^T;
        // normals by Q^-1. Then the glove's own transform, origin and size.
        const float cuffLen = std::min(std::max(bmvr::g_GunHandCuff, 0.05f), 0.5f * len);
        const float s = cuffLen / len;
        const float w = std::max(0.05f, std::min(bmvr::g_GunHandStumpWidth, 1.f));
        auto squash = [&](V3 d, float sa, float wa) {
            const float al = Dot(d, axis);
            return d * wa + axis * ((sa - wa) * al);
        };
        // Straight on the hand (user 2026-12-01: the hand came out of the
        // cuff at a slight angle): the bind pose bends the wrist ~7 deg off
        // the forearm and the sleeve is not centred on the wrist joint. The
        // squashed sleeve is turned from the forearm axis onto the hand's
        // own (middle knuckle -> wrist) and its wrist end centred on the end
        // of the hand's skin.
        V3 handAxis = wristP - pos(1 + 2 * 3 + 0);   // finger_middle_0 -> wrist
        handAxis = Len(handAxis) > 1e-4f ? handAxis * (1.f / Len(handAxis)) : axis;
        const V3 rk = Cross(axis, handAxis);
        const float rs = Len(rk), rc = Dot(axis, handAxis);
        const V3 rkn = rs > 1e-6f ? rk * (1.f / rs) : V3{ 0, 0, 0 };
        auto rotate = [&](V3 v) {   // Rodrigues: axis -> handAxis
            if (rs <= 1e-6f)
                return v;
            return v * rc + Cross(rkn, v) * rs + rkn * (Dot(rkn, v) * (1.f - rc));
        };
        V3 sleeveEnd{}, skinEnd{};
        {
            float minAl = 1e9f;
            for (size_t t = 0; t < mdl.allTris.size(); ++t)
                if (t < mdl.allTriMat.size() && mdl.allTriMat[t] == sleeve && foreTri(t))
                    for (int k = 0; k < 3; ++k)
                        minAl = std::min(minAl, Dot(mdl.verts[mdl.allTris[t][k]].pos - wristP, axis));
            int n = 0;
            for (size_t t = 0; t < mdl.allTris.size(); ++t)
                if (t < mdl.allTriMat.size() && mdl.allTriMat[t] == sleeve && foreTri(t))
                    for (int k = 0; k < 3; ++k)
                    {
                        const V3 q = mdl.verts[mdl.allTris[t][k]].pos;
                        if (Dot(q - wristP, axis) < minAl + 1.f)
                        {
                            sleeveEnd = sleeveEnd + q;
                            ++n;
                        }
                    }
            sleeveEnd = n ? sleeveEnd * (1.f / n) : wristP;
            n = 0;
            for (const int u : used)
                if (srcToJoint.count(DominantBone(mdl.verts[u])) && Dot(mdl.verts[u].pos - wristP, axis) > reach - 0.5f)
                {
                    skinEnd = skinEnd + mdl.verts[u].pos;
                    ++n;
                }
            skinEnd = n ? skinEnd * (1.f / n) : wristP;
        }
        VrHandMeshAsset& cuff = g_Cuff[vi][hand];
        std::map<int, std::uint16_t> cuffIdx;
        auto addVert = [&](int src) -> std::uint16_t {
            auto it = cuffIdx.find(src);
            if (it != cuffIdx.end())
                return it->second;
            const SrcVert& sv = mdl.verts[src];
            const V3 pm = skinEnd + rotate(squash(sv.pos - sleeveEnd, s, w));
            V3 p = XformP(toModel, pm) * (1.f / kUnitsPerMeter);
            p.z -= maxZ;
            p = p * scale;
            const V3 n = Norm(XformN(toModel, rotate(Norm(squash(sv.nrm, 1.f / s, 1.f / w)))));
            VrHandVertex o{};
            o.position[0] = p.x; o.position[1] = p.y; o.position[2] = p.z;
            o.normal[0] = n.x; o.normal[1] = n.y; o.normal[2] = n.z;
            o.uv[0] = sv.u;
            o.uv[1] = sv.v;
            o.joints[0] = 0;
            o.weights[0] = 1.f;
            const std::uint16_t ni = static_cast<std::uint16_t>(cuff.vertices.size());
            cuff.vertices.push_back(o);
            cuffIdx[src] = ni;
            return ni;
        };
        for (size_t t = 0; t < mdl.allTris.size() && cuff.vertices.size() < 60000; ++t)
        {
            if (t >= mdl.allTriMat.size() || mdl.allTriMat[t] != sleeve || !foreTri(t))
                continue;
            for (int k = 0; k < 3; ++k)
                cuff.indices.push_back(addVert(mdl.allTris[t][k]));
        }
        if (cuff.indices.empty())
            break;
        // Open ends: fan each boundary loop (welded by position) to its centre.
        VrHandMeshAsset& cap = g_CuffCap[vi][hand];
        {
            std::map<std::array<int, 3>, int> weld;
            std::vector<int> wid(cuff.vertices.size());
            for (size_t v = 0; v < cuff.vertices.size(); ++v)
            {
                const std::array<int, 3> k = { static_cast<int>(std::lround(cuff.vertices[v].position[0] * 1e5f)),
                    static_cast<int>(std::lround(cuff.vertices[v].position[1] * 1e5f)),
                    static_cast<int>(std::lround(cuff.vertices[v].position[2] * 1e5f)) };
                wid[v] = weld.emplace(k, static_cast<int>(v)).first->second;
            }
            struct CE { int n = 0; std::uint16_t a = 0, b = 0; };
            std::map<std::pair<int, int>, CE> edges;
            for (size_t t = 0; t + 2 < cuff.indices.size(); t += 3)
                for (int e = 0; e < 3; ++e)
                {
                    const std::uint16_t a = cuff.indices[t + e], b = cuff.indices[t + (e + 1) % 3];
                    if (wid[a] == wid[b])
                        continue;
                    CE& x = edges[{ std::min(wid[a], wid[b]), std::max(wid[a], wid[b]) }];
                    ++x.n;
                    x.a = a;
                    x.b = b;
                }
            std::multimap<int, const CE*> from;
            for (const auto& kv : edges)
                if (kv.second.n == 1)
                    from.emplace(wid[kv.second.a], &kv.second);
            std::set<const CE*> usedE;
            for (const auto& st : from)
            {
                if (usedE.count(st.second))
                    continue;
                std::vector<const CE*> loop{ st.second };
                usedE.insert(st.second);
                const int first = wid[st.second->a];
                int at = wid[st.second->b];
                bool closed = false;
                while (loop.size() < 512)
                {
                    if (at == first)
                    {
                        closed = true;
                        break;
                    }
                    const CE* next = nullptr;
                    auto range = from.equal_range(at);
                    for (auto it = range.first; it != range.second; ++it)
                        if (!usedE.count(it->second))
                        {
                            next = it->second;
                            break;
                        }
                    if (!next)
                        break;
                    usedE.insert(next);
                    loop.push_back(next);
                    at = wid[next->b];
                }
                if (!closed || loop.size() < 3)
                    continue;
                VrHandVertex c{};
                for (const CE* e : loop)
                    for (int k = 0; k < 3; ++k)
                        c.position[k] += cuff.vertices[e->a].position[k] / static_cast<float>(loop.size());
                float nrm[3]{};
                for (const CE* e : loop)
                {
                    const float* a = cuff.vertices[e->a].position;
                    const float* b = cuff.vertices[e->b].position;
                    const float u[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
                    const float q[3] = { c.position[0] - b[0], c.position[1] - b[1], c.position[2] - b[2] };
                    nrm[0] += u[1] * q[2] - u[2] * q[1];
                    nrm[1] += u[2] * q[0] - u[0] * q[2];
                    nrm[2] += u[0] * q[1] - u[1] * q[0];
                }
                const float nl = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
                if (nl < 1e-12f)
                    continue;
                const std::uint16_t base = static_cast<std::uint16_t>(cap.vertices.size());
                for (const CE* e : loop)
                {
                    VrHandVertex v = cuff.vertices[e->a];
                    for (int k = 0; k < 3; ++k)
                        v.normal[k] = nrm[k] / nl;
                    v.uv[0] = 0.5f / 16.f;   // PaletteBmp texel 0 (the sleeve tint)
                    v.uv[1] = 0.5f;
                    cap.vertices.push_back(v);
                }
                for (int k = 0; k < 3; ++k)
                    c.normal[k] = nrm[k] / nl;
                c.uv[0] = 0.5f / 16.f;
                c.uv[1] = 0.5f;
                c.joints[0] = 0;
                c.weights[0] = 1.f;
                const std::uint16_t ci = static_cast<std::uint16_t>(cap.vertices.size());
                cap.vertices.push_back(c);
                for (size_t i = 0; i < loop.size(); ++i)
                {
                    cap.indices.push_back(static_cast<std::uint16_t>(base + (i + 1) % loop.size()));
                    cap.indices.push_back(static_cast<std::uint16_t>(base + i));
                    cap.indices.push_back(ci);
                }
            }
        }
        auto finish = [&](VrHandMeshAsset& a, const char* what) {
            a.jointNames = names;
            a.jointParents = parents;
            for (const M4& m : bind)
            {
                VrHandMatrix4 b, ib;
                const M4 inv = Inv(m);
                std::copy(std::begin(m.m), std::end(m.m), b.m.begin());
                std::copy(std::begin(inv.m), std::end(inv.m), ib.m.begin());
                a.bindMatrices.push_back(b);
                a.inverseBindMatrices.push_back(ib);
            }
            a.sourcePath = std::string("bm:glove_") + what + (vi == 0 ? "_hev_" : "_bare_") + (hand == 0 ? "left" : "right");
        };
        cuff.baseColorTextureBytes = bmpIt->second;
        finish(cuff, "cuff");
        if (!cap.vertices.empty())
        {
            std::array<float, 3> rgb = { 46.f, 44.f, 42.f };
            const auto c = mdl.clothRgb.find(sleeveMat);
            if (c != mdl.clothRgb.end())
                rgb = { c->second[0] * 0.8f, c->second[1] * 0.8f, c->second[2] * 0.8f };
            PaletteBmp(cap.baseColorTextureBytes, { rgb });
            finish(cap, "cuffcap");
        }
        g_CuffValid[vi][hand] = cuff.IsValid();
        Game::logMsg("BM hands %s %c: sleeve cuff from %s (skin reach %.2f u past the wrist), %zu triangles, %zu cap triangles",
            vi == 0 ? "hev" : "bare", side, sleeveMat.c_str(), reach, cuff.indices.size() / 3, cap.indices.size() / 3);
    } while (false);
    // "hev_glove" / "bare_hand" in the path selects the ValveBiped curl sign.
    out.sourcePath = std::string("bm:") + (packGlove ? "hev_glove_pack_" : vi == 0 ? "hev_glove_" : "bare_hand_") + (hand == 0 ? "left" : "right");
    if (!out.IsValid())
    {
        error = "built asset invalid";
        return false;
    }
    return true;
}

