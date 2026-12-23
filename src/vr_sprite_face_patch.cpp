#include "vr_sprite_face_patch.h"

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>

// The axes follow BetterVR's particle fix for Breath of the Wild (Crementif,
// MIT licence, resources/eft-shaders/billboard.glsl): normal = towards one
// point both eyes share, right level with the horizon. Here in view space, and
// blended back to the view-aligned sprite right in front of the face.
namespace
{
    constexpr uint32_t kTemp = 0u, kInput = 1u, kConst = 2u;
    constexpr float kSideBias = 1e-3f;

    uint32_t RegType(uint32_t p) { return ((p >> 28) & 7u) | (((p >> 11) & 3u) << 3); }
    uint32_t RegNum(uint32_t p) { return p & 0x7FFu; }
    bool Relative(uint32_t p) { return (p & (1u << 13)) != 0; }

    float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
    void Cross(const float* a, const float* b, float* o)
    {
        o[0] = a[1] * b[2] - a[2] * b[1];
        o[1] = a[2] * b[0] - a[0] * b[2];
        o[2] = a[0] * b[1] - a[1] * b[0];
    }
    void Normalize(float* v)
    {
        const float l = std::sqrt(Dot(v, v));
        if (l > 1e-12f)
            for (int k = 0; k < 3; ++k)
                v[k] /= l;
    }
}

namespace bmvr
{
    SpriteFacePatchInfo SpriteFacePatchBytecode(const uint32_t* t, int mv, int proj, std::vector<uint32_t>& out)
    {
        SpriteFacePatchInfo info;
        out.clear();
        auto no = [&](const char* why) { info.why = why; return info; };
        if (!t || (t[0] & 0xFFFF0000u) != 0xFFFE0000u || mv < 0 || proj < 0)
            return no("not a vertex shader");
        const uint32_t major = (t[0] >> 8) & 0xFFu;
        if (major < 2)
            return no("vs_1_x");
        const uint32_t tempLimit = major >= 3 ? 32u : 12u;

        size_t rowAt[3] = {}, projAt[4] = {}, firstProj = 0, lastProj = 0, end = 0;
        int rows = 0, projs = 0, depth = 0;
        uint32_t maxTemp = 0, posTemp = ~0u, posToken = 0;
        std::vector<std::pair<size_t, uint32_t>> tempWrites;
        for (size_t i = 1; i < 65536; )
        {
            const uint32_t tok = t[i];
            if (tok == 0x0000FFFFu)
            {
                end = i;
                break;
            }
            const uint32_t op = tok & 0xFFFFu;
            if (op == 0xFFFEu)
            {
                i += 1 + ((tok >> 16) & 0x7FFFu);
                continue;
            }
            const uint32_t len = (tok >> 24) & 0xFu;
            if (op == 0x51 || op == 0x30 || op == 0x2F)   // def, defi, defb
            {
                const uint32_t r = RegNum(t[i + 1]);
                if (op == 0x51 && r >= kSpriteFaceConstReg && r < kSpriteFaceConstReg + kSpriteFaceConstCount)
                    return no("constants in use");
                i += 1 + len;
                continue;
            }
            if (op == 0x1F)   // dcl
            {
                i += 1 + len;
                continue;
            }
            if (op == 0x26 || op == 0x28 || op == 0x29 || op == 0x1B)        // rep, if, ifc, loop
                ++depth;
            else if (op == 0x27 || op == 0x2B || op == 0x1D)                 // endrep, endif, endloop
                --depth;
            if (op == 0x19 || op == 0x1A || op == 0x1C || op == 0x1E)   // call, ret, label
                return no("subroutines");
            for (uint32_t k = 1; k <= len; ++k)
            {
                const uint32_t p = t[i + k];
                if (!(p & 0x80000000u))
                    continue;
                const uint32_t type = RegType(p), num = RegNum(p);
                if (type == kTemp && num > maxTemp)
                    maxTemp = num;
                if (type == kConst && num >= kSpriteFaceConstReg && num < kSpriteFaceConstReg + kSpriteFaceConstCount)
                    return no("constants in use");
                if (k == 1 && type == kTemp)
                    tempWrites.push_back({ i, num });
                if (k < 2 || type != kConst)
                    continue;
                const bool inRows = num >= uint32_t(mv) && num < uint32_t(mv) + 3;
                const bool inProj = num >= uint32_t(proj) && num < uint32_t(proj) + 4;
                if (!inRows && !inProj)
                    continue;
                if (op != 0x09 || len != 3 || Relative(p) || depth != 0 || ((p >> 16) & 0xFFu) != 0xE4u)
                    return no("matrix not read by plain dp4");
                const uint32_t other = t[i + (k == 2 ? 3 : 2)];
                if (((other >> 16) & 0xFFFu) != 0x0E4u || Relative(other))
                    return no("matrix source swizzled");
                if (inRows)
                {
                    if (RegType(other) != kInput || rowAt[num - mv])
                        return no("centre not from one input");
                    rowAt[num - mv] = i;
                    ++rows;
                }
                else
                {
                    if (RegType(other) != kTemp || projAt[num - proj] || (posTemp != ~0u && RegNum(other) != posTemp))
                        return no("position not in one temp");
                    posTemp = RegNum(other);
                    posToken = other;
                    projAt[num - proj] = i;
                    ++projs;
                    if (!firstProj)
                        firstProj = i;
                    lastProj = i;
                }
            }
            i += 1 + len;
        }
        if (!end || rows != 3 || projs != 4)
            return no("matrix rows missing");
        for (size_t r : rowAt)
            if (r > firstProj)
                return no("order");
        for (const auto& w : tempWrites)
            if (w.second == posTemp && w.first >= firstProj && w.first < lastProj)
                return no("position rewritten");
        if (maxTemp + 7 >= tempLimit)
            return no("no free temps");

        const uint32_t a = maxTemp + 1, b = a + 1, c = a + 2, d = a + 3, e = a + 4, r = a + 5, u = a + 6;
        const uint32_t k0 = kSpriteFaceConstReg, k1 = k0 + 1, k2 = k0 + 2, k3 = k0 + 3;
        constexpr uint32_t X = 1, Y = 2, Z = 4, XYZ = 7;
        constexpr uint32_t sXYZW = 0xE4u, sX = 0x00u, sY = 0x55u, sZ = 0xAAu, sW = 0xFFu;
        auto dst = [](uint32_t reg, uint32_t mask) { return 0x80000000u | (mask << 16) | reg; };
        auto tmp = [](uint32_t reg, uint32_t swz) { return 0x80000000u | (swz << 16) | reg; };
        auto con = [](uint32_t reg, uint32_t swz) { return 0xA0000000u | (swz << 16) | reg; };
        auto neg = [](uint32_t p) { return p | (1u << 24); };
        std::vector<uint32_t> add;
        auto ins = [&](uint32_t op, std::initializer_list<uint32_t> ops) {
            add.push_back(op | (uint32_t(ops.size()) << 24));
            add.insert(add.end(), ops);
        };
        for (uint32_t k = 0; k < 3; ++k)   // a = centre in view space
            ins(0x09, { dst(a, 1u << k), t[rowAt[k] + 2], t[rowAt[k] + 3] });
        ins(0x02, { dst(b, XYZ), posToken, neg(tmp(a, sXYZW)) });            // b = corner offset
        ins(0x02, { dst(c, XYZ), con(k0, sXYZW), neg(tmp(a, sXYZW)) });      // c = to the player
        ins(0x08, { dst(d, X), tmp(c, sXYZW), tmp(c, sXYZW) });
        ins(0x07, { dst(d, X), tmp(d, sX) });                               // 1 / distance
        ins(0x06, { dst(d, Y), tmp(d, sX) });                               // distance
        ins(0x05, { dst(c, XYZ), tmp(c, sXYZW), tmp(d, sX) });
        ins(0x04, { dst(d, Z), tmp(d, sY), con(k0, sW), neg(con(k1, sW)) }); // facing 0..1
        ins(0x0B, { dst(d, Z), tmp(d, sZ), con(k3, sX) });
        ins(0x0A, { dst(d, Z), tmp(d, sZ), con(k3, sY) });
        ins(0x12, { dst(e, XYZ), tmp(d, sZ), tmp(c, sXYZW), con(k3, 0x50u) }); // from (0,0,1)
        ins(0x24, { dst(c, XYZ), tmp(e, sXYZW) });                          // c = normal
        ins(0x21, { dst(e, XYZ), con(k1, sXYZW), tmp(c, sXYZW) });          // up x normal
        ins(0x02, { dst(e, XYZ), tmp(e, sXYZW), con(k2, sXYZW) });
        ins(0x24, { dst(r, XYZ), tmp(e, sXYZW) });                          // r = right
        ins(0x21, { dst(u, XYZ), tmp(c, sXYZW), tmp(r, sXYZW) });           // u = up
        ins(0x04, { dst(a, XYZ), tmp(b, sX), tmp(r, sXYZW), tmp(a, sXYZW) });
        ins(0x04, { dst(a, XYZ), tmp(b, sY), tmp(u, sXYZW), tmp(a, sXYZW) });
        ins(0x04, { dst(posTemp, XYZ), tmp(b, sZ), tmp(c, sXYZW), tmp(a, sXYZW) });

        out.reserve(end + 1 + add.size());
        out.insert(out.end(), t, t + firstProj);
        out.insert(out.end(), add.begin(), add.end());
        out.insert(out.end(), t + firstProj, t + end + 1);
        info.patched = true;
        info.centreTemp = a;
        return info;
    }

    void ViewEyeOrigin(const float* m, float out[3])
    {
        for (int k = 0; k < 3; ++k)
            out[k] = -(m[k] * m[3] + m[4 + k] * m[7] + m[8 + k] * m[11]);
    }

    SpriteFaceView MakeSpriteFaceView(const float* m, const float player[3], float farU)
    {
        SpriteFaceView v;
        for (int r = 0; r < 3; ++r)
        {
            v.player[r] = Dot(&m[r * 4], player) + m[r * 4 + 3];
            v.up[r] = m[r * 4 + 2];
            v.side[r] = m[r * 4];
        }
        v.farU = farU;
        v.nearU = farU * 0.5f;
        return v;
    }

    void SpriteFaceConstants(const SpriteFaceView* f, float out[16])
    {
        const SpriteFaceView stock;
        const SpriteFaceView& v = f ? *f : stock;
        const float slope = f ? 1.f / (std::fmax)(v.farU - v.nearU, 0.01f) : 0.f;
        for (int k = 0; k < 3; ++k)
        {
            out[k] = v.player[k];
            out[4 + k] = v.up[k];
            out[8 + k] = v.side[k] * kSideBias;
        }
        out[3] = slope;
        out[7] = v.nearU * slope;
        out[11] = 0.f;
        out[12] = 0.f;
        out[13] = 1.f;
        out[14] = out[15] = 0.f;
    }

    void SpriteFaceAxes(const SpriteFaceView& v, const float c[3], float axes[9])
    {
        float n[3] = { v.player[0] - c[0], v.player[1] - c[1], v.player[2] - c[2] };
        const float dist = std::sqrt(Dot(n, n));
        Normalize(n);
        float w = (dist - v.nearU) / (std::fmax)(v.farU - v.nearU, 0.01f);
        w = w < 0.f ? 0.f : (w > 1.f ? 1.f : w);
        n[0] *= w;
        n[1] *= w;
        n[2] = n[2] * w + (1.f - w);
        Normalize(n);
        float* right = axes;
        Cross(v.up, n, right);
        for (int k = 0; k < 3; ++k)
            right[k] += v.side[k] * kSideBias;
        Normalize(right);
        Cross(n, right, axes + 3);
        std::memcpy(axes + 6, n, sizeof(n));
    }

    int SpriteFaceQuads(const SpriteFaceView& v, void* positions, size_t stride, int count, int* skipped)
    {
        if (skipped)
            *skipped = -1;
        if (!positions || stride < 12)
            return 0;
        int turned = 0;
        auto* base = static_cast<unsigned char*>(positions);
        for (int q = 0; q + 3 < count; q += 4)
        {
            float p[4][3], c[3] = { 0.f, 0.f, 0.f };
            for (int i = 0; i < 4; ++i)
            {
                std::memcpy(p[i], base + size_t(q + i) * stride, 12);
                for (int k = 0; k < 3; ++k)
                    c[k] += p[i][k] * 0.25f;
            }
            float r2[4];
            for (int i = 0; i < 4; ++i)
            {
                p[i][0] -= c[0];
                p[i][1] -= c[1];
                p[i][2] -= c[2];
                r2[i] = p[i][0] * p[i][0] + p[i][1] * p[i][1];
            }
            if (!(r2[0] > 1e-8f) || !std::isfinite(r2[0]) || !std::isfinite(c[2]))
                continue;
            // A square in the view plane: opposite corners mirrored, both
            // diagonals as long and at a right angle, no depth.
            const float size = std::sqrt(r2[0]), tol = size * 0.02f + 0.002f * (1.f + std::fabs(c[0]) * 0.001f);
            bool square = std::fabs(p[0][0] + p[2][0]) < tol && std::fabs(p[0][1] + p[2][1]) < tol
                && std::fabs(std::sqrt(r2[1]) - size) < tol
                && std::fabs(p[0][0] * p[1][0] + p[0][1] * p[1][1]) < tol * size;
            for (int i = 0; i < 4 && square; ++i)
                square = std::fabs(p[i][2]) < tol;
            if (!square)
            {
                if (skipped && *skipped < 0)
                    *skipped = q / 4;
                continue;
            }
            float ax[9];
            SpriteFaceAxes(v, c, ax);
            for (int i = 0; i < 4; ++i)
            {
                float o[3];
                for (int k = 0; k < 3; ++k)
                    o[k] = c[k] + p[i][0] * ax[k] + p[i][1] * ax[3 + k] + p[i][2] * ax[6 + k];
                std::memcpy(base + size_t(q + i) * stride, o, 12);
            }
            ++turned;
        }
        return turned;
    }
}
