// Host test for src/vr_sprite_face_patch.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -Wall -Isrc tools/tests/sprite_face_test.cpp src/vr_sprite_face_patch.cpp -o /tmp/sf
//   /tmp/sf <spritecard_vs .dxso>...
// Shaders: ORIENTATION 0 combos of spritecard_vs20/vs30 (game bytecode, never
// committed). Runs the original and the patched bytecode in a small vs_2_0 /
// vs_3_0 interpreter and compares the corners with the CPU maths.
#include "vr_sprite_face_patch.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>

using V4 = float[4];
static int g_Fail;
static void Check(bool ok, const char* what) { if (!ok) { std::printf("  FAIL %s\n", what); ++g_Fail; } }

struct Machine
{
    float r[64][4]{}, v[16][4]{}, c[256][4]{}, o[32][4]{};
    bool unknown = false;
    void Run(const uint32_t* t)
    {
        for (size_t i = 1; t[i] != 0xFFFFu; )
        {
            const uint32_t op = t[i] & 0xFFFF;
            if (op == 0xFFFE) { i += 1 + ((t[i] >> 16) & 0x7FFF); continue; }
            const uint32_t len = (t[i] >> 24) & 0xF;
            if (op == 0x51) { std::memcpy(c[t[i + 1] & 0x7FF], &t[i + 2], 16); i += 1 + len; continue; }
            if (op == 0x1F || op == 0x30 || op == 0x2F) { i += 1 + len; continue; }
            auto src = [&](uint32_t p, float* out) {
                const uint32_t ty = ((p >> 28) & 7) | (((p >> 11) & 3) << 3), n = p & 0x7FF;
                const float* b = ty == 0 ? r[n] : ty == 1 ? v[n] : c[n];
                for (int k = 0; k < 4; ++k)
                {
                    float x = b[(p >> (16 + 2 * k)) & 3];
                    const uint32_t m = (p >> 24) & 0xF;
                    if (m == 11 || m == 12) x = std::fabs(x);
                    if (m == 1 || m == 12) x = -x;
                    out[k] = x;
                }
            };
            float s[4][4]{}, d[4]{};
            for (uint32_t k = 2; k <= len && k < 6; ++k) src(t[i + k], s[k - 2]);
            const float *a = s[0], *b = s[1], *e = s[2];
            const float d3 = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            const float l3 = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            for (int k = 0; k < 4; ++k)
                switch (op)
                {
                case 1: d[k] = a[k]; break;
                case 2: d[k] = a[k] + b[k]; break;
                case 4: d[k] = a[k] * b[k] + e[k]; break;
                case 5: d[k] = a[k] * b[k]; break;
                case 6: d[k] = 1.f / a[0]; break;
                case 7: d[k] = 1.f / std::sqrt(std::fabs(a[0])); break;
                case 8: d[k] = d3; break;
                case 9: d[k] = d3 + a[3] * b[3]; break;
                case 10: d[k] = std::fmin(a[k], b[k]); break;
                case 11: d[k] = std::fmax(a[k], b[k]); break;
                case 12: d[k] = a[k] < b[k] ? 1.f : 0.f; break;
                case 13: d[k] = a[k] >= b[k] ? 1.f : 0.f; break;
                case 14: d[k] = std::exp2(a[0]); break;
                case 15: d[k] = std::log2(std::fabs(a[0])); break;
                case 18: d[k] = a[k] * b[k] + (1 - a[k]) * e[k]; break;
                case 19: d[k] = a[k] - std::floor(a[k]); break;
                case 0x20: d[k] = std::pow(std::fabs(a[0]), b[0]); break;
                case 0x21: d[k] = k == 3 ? 0.f : a[(k + 1) % 3] * b[(k + 2) % 3] - a[(k + 2) % 3] * b[(k + 1) % 3]; break;
                case 0x23: d[k] = std::fabs(a[k]); break;
                case 0x24: d[k] = a[k] / l3; break;
                case 0x25: d[k] = k == 0 ? std::cos(a[0]) : std::sin(a[0]); break;
                default: unknown = true; std::printf("  opcode %x not known\n", op); return;
                }
            const uint32_t p = t[i + 1], ty = ((p >> 28) & 7) | (((p >> 11) & 3) << 3), n = p & 0x7FF;
            float* dst = ty == 0 ? r[n] : o[ty == 4 ? n : ty == 5 ? 4 + n : 8 + n];   // rasterizer, colour, o#/oT#
            for (int k = 0; k < 4; ++k)
                if (p & (1u << (16 + k)))
                    dst[k] = (p & (1u << 20)) ? std::fmin(std::fmax(d[k], 0.f), 1.f) : d[k];
            i += 1 + len;
        }
    }
};

static float Rnd(std::mt19937& g, float a, float b) { return std::uniform_real_distribution<float>(a, b)(g); }

// Source view: rows right, up, -forward.
static void View(float yaw, float pitch, float roll, const float eye[3], float m[16])
{
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const float f[3] = { cp * cy, cp * sy, -sp }, r0[3] = { sy, -cy, 0 };
    const float u0[3] = { r0[1] * f[2] - r0[2] * f[1], r0[2] * f[0] - r0[0] * f[2], r0[0] * f[1] - r0[1] * f[0] };
    const float c = std::cos(roll), s = std::sin(roll);
    std::memset(m, 0, 64);
    for (int k = 0; k < 3; ++k)
    {
        m[k] = c * r0[k] - s * u0[k];
        m[4 + k] = s * r0[k] + c * u0[k];
        m[8 + k] = -f[k];
    }
    for (int r = 0; r < 3; ++r)
        m[r * 4 + 3] = -(m[r * 4] * eye[0] + m[r * 4 + 1] * eye[1] + m[r * 4 + 2] * eye[2]);
    m[15] = 1;
}

int main(int argc, char** argv)
{
    std::mt19937 g(7);
    // 1. Quads: head yaw / pitch / roll and the two eyes give the same world corners.
    float worstTurn = 0.f, worstEdge = 0.f;
    for (int n = 0; n < 20000; ++n)
    {
        const float mid[3] = { Rnd(g, -8000, 8000), Rnd(g, -8000, 8000), Rnd(g, -2000, 2000) };
        const float cw[3] = { mid[0] + Rnd(g, -400, 400), mid[1] + Rnd(g, -400, 400), mid[2] + Rnd(g, -200, 200) };
        const float dx = cw[0] - mid[0], dy = cw[1] - mid[1], dz = cw[2] - mid[2];
        const float flat = std::sqrt(dx * dx + dy * dy);
        if (flat < 40 || flat < 0.2f * std::fabs(dz)) continue;
        const float rot = Rnd(g, 0, 6.28f), rad = Rnd(g, 2, 60);
        float ref[4][3];
        for (int h = 0; h < 4; ++h)
        {
            float m[16], eye[3] = { mid[0], mid[1], mid[2] };
            const float yaw = std::atan2(dy, dx) + Rnd(g, -0.9f, 0.9f), pitch = Rnd(g, -0.7f, 0.7f), roll = Rnd(g, -0.6f, 0.6f);
            View(yaw, pitch, roll, eye, m);
            for (int k = 0; k < 3; ++k) eye[k] += m[k] * ((h & 1) ? 1.25f : -1.25f);
            View(yaw, pitch, roll, eye, m);
            const bmvr::SpriteFaceView v = bmvr::MakeSpriteFaceView(m, mid, 24.f);
            float quad[4][5];
            for (int i = 0; i < 4; ++i)
            {
                const float a = rot + i * 1.5707963f;
                for (int k = 0; k < 3; ++k)
                    quad[i][k] = m[k * 4] * cw[0] + m[k * 4 + 1] * cw[1] + m[k * 4 + 2] * cw[2] + m[k * 4 + 3];
                quad[i][0] += rad * std::cos(a);
                quad[i][1] += rad * std::sin(a);
            }
            if (bmvr::SpriteFaceQuads(v, quad, sizeof(quad[0]), 4) != 1) { Check(false, "square not recognised"); break; }
            for (int i = 0; i < 4; ++i)
            {
                float w[3];
                for (int k = 0; k < 3; ++k)
                    w[k] = m[k] * (quad[i][0] - m[3]) + m[4 + k] * (quad[i][1] - m[7]) + m[8 + k] * (quad[i][2] - m[11]);
                if (h == 0) { std::memcpy(ref[i], w, 12); continue; }
                const float e = std::hypot(w[0] - ref[i][0], std::hypot(w[1] - ref[i][1], w[2] - ref[i][2]));
                worstTurn = std::fmax(worstTurn, e / rad);
            }
            const float ex = quad[0][0] - quad[1][0], ey = quad[0][1] - quad[1][1], ez = quad[0][2] - quad[1][2];
            worstEdge = std::fmax(worstEdge, std::fabs(std::sqrt(ex * ex + ey * ey + ez * ez) / (rad * 1.41421356f) - 1.f));
        }
    }
    std::printf("quads: worst corner move between head poses and eyes %.4f of the radius, size error %.5f\n", worstTurn, worstEdge);
    Check(worstTurn < 0.01f && worstEdge < 0.002f, "world-fixed quads");
    {
        bmvr::SpriteFaceView v; v.farU = 24; v.nearU = 12;
        float tracer[4][3] = { { -1, 0, -100 }, { 1, 0, -100 }, { 1, 40, -160 }, { -1, 40, -160 } };
        float rect[4][3] = { { -10, -2, -100 }, { 10, -2, -100 }, { 10, 2, -100 }, { -10, 2, -100 } };
        Check(!bmvr::SpriteFaceQuads(v, tracer, 12, 4) && !bmvr::SpriteFaceQuads(v, rect, 12, 4), "other shapes left alone");
    }
    // 2. Shaders.
    for (int a = 1; a < argc; ++a)
    {
        std::ifstream f(argv[a], std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::vector<uint32_t> t(bytes.size() / 4 + 1, 0xFFFFu), out;
        std::memcpy(t.data(), bytes.data(), bytes.size() / 4 * 4);
        const auto info = bmvr::SpriteFacePatchBytecode(t.data(), 48, 51, out);
        if (!info.patched) { std::printf("%s: not patched (%s)\n", argv[a], info.why); ++g_Fail; continue; }
        // The soft-particle screen position (texcoord7) follows the corner, too.
        int screenOut = 8 + 7;
        for (size_t i = 1; ((t[0] >> 8) & 0xFF) >= 3 && t[i] != 0xFFFFu; i += 1 + ((t[i] & 0xFFFF) == 0xFFFE ? (t[i] >> 16) & 0x7FFF : (t[i] >> 24) & 0xF))
            if ((t[i] & 0xFFFF) == 0x1F && (t[i + 1] & 0xF001F) == 0x70005 && ((t[i + 2] >> 28) & 7) == 6)
                screenOut = 8 + int(t[i + 2] & 0x7FF);
        float worstOff = 0.f, worstOn = 0.f, worstOther = 0.f;
        for (int n = 0; n < 400; ++n)
        {
            Machine base;
            float eye[3] = { Rnd(g, -300, 300), Rnd(g, -300, 300), Rnd(g, -100, 100) }, mid[3], m[16];
            View(Rnd(g, -3, 3), Rnd(g, -0.6f, 0.6f), Rnd(g, -0.5f, 0.5f), eye, m);
            for (int k = 0; k < 3; ++k) mid[k] = eye[k] + 1.25f * m[k];
            for (int k = 0; k < 3; ++k) base.v[1][k] = eye[k] - m[8 + k] * Rnd(g, 5, 300) + m[k] * Rnd(g, -60, 60);
            base.v[1][3] = 1;
            for (int k = 0; k < 4; ++k) { base.v[0][k] = 0.5f; base.v[2][k] = base.v[3][k] = base.v[6][k] = Rnd(g, 0, 1); }
            for (int q = 7; q < 16; ++q) for (float& x : base.v[q]) x = Rnd(g, 0, 1);
            base.v[4][1] = Rnd(g, 0, 6); base.v[4][2] = Rnd(g, 1, 40); base.v[4][3] = (n & 1) ? Rnd(g, -1, 1) : 0.f;
            base.v[5][0] = float(n & 1); base.v[5][1] = float((n >> 1) & 1);
            base.c[0][1] = 1; base.c[0][3] = 0.5f;
            std::memcpy(base.c[2], eye, 12);
            std::memcpy(base.c[48], m, 48);
            const float P[16] = { 0.8f, 0, 0.3f, 0, 0, 0.9f, 0.05f, 0, 0, 0, -1.0001f, -4, 0, 0, -1, 0 };
            std::memcpy(base.c[51], P, 64);
            base.c[55][0] = 1; base.c[55][1] = 0.7f;
            const float size[4] = { 0, 1e6f, 1e6f, 2e6f };
            std::memcpy(base.c[56], size, 16);
            base.c[57][0] = 1e6f; base.c[57][1] = 1;
            base.c[58][0] = base.c[59][1] = base.c[60][2] = 1;
            base.c[14][0] = base.c[14][1] = 1;
            Machine org = base, off = base, on = base;
            org.Run(t.data());
            bmvr::SpriteFaceConstants(nullptr, off.c[bmvr::kSpriteFaceConstReg]);
            off.Run(out.data());
            const bmvr::SpriteFaceView view = bmvr::MakeSpriteFaceView(m, mid, 24.f);
            bmvr::SpriteFaceConstants(&view, on.c[bmvr::kSpriteFaceConstReg]);
            on.Run(out.data());
            if (org.unknown || on.unknown) { Check(false, "interpreter"); break; }
            // Expected: the game's view-space corner turned with the CPU maths.
            // projection: x = .8 vx + .3 vz, y = .9 vy + .05 vz, w = -vz
            const bool vs3 = ((t[0] >> 8) & 0xFF) >= 3;
            const float *po = org.o[vs3 ? 8 : 0], *pf = off.o[vs3 ? 8 : 0], *pn = on.o[vs3 ? 8 : 0];
            float c[3], corner[3] = { 0, 0, -po[3] }, ax[9], want[3];
            corner[0] = (po[0] - 0.3f * corner[2]) / 0.8f; corner[1] = (po[1] - 0.05f * corner[2]) / 0.9f;
            for (int k = 0; k < 3; ++k) c[k] = m[k * 4] * base.v[1][0] + m[k * 4 + 1] * base.v[1][1] + m[k * 4 + 2] * base.v[1][2] + m[k * 4 + 3];
            bmvr::SpriteFaceAxes(view, c, ax);
            for (int k = 0; k < 3; ++k) want[k] = c[k] + (corner[0] - c[0]) * ax[k] + (corner[1] - c[1]) * ax[3 + k] + (corner[2] - c[2]) * ax[6 + k];
            const float wx = 0.8f * want[0] + 0.3f * want[2], wy = 0.9f * want[1] + 0.05f * want[2], ww = -want[2];
            for (int k = 0; k < 4; ++k) worstOff = std::fmax(worstOff, std::fabs(po[k] - pf[k]));
            worstOn = std::fmax(worstOn, std::fmax(std::fabs(pn[0] - wx), std::fmax(std::fabs(pn[1] - wy), std::fabs(pn[3] - ww))));
            for (int q = 0; q < 32; ++q)   // colours and texture coordinates untouched (not position, not the soft-particle screen position)
                for (int k = 0; k < 4; ++k)
                    if (q != (vs3 ? 8 : 0) && q != screenOut && !(std::fabs(org.o[q][k] - on.o[q][k]) < 1e-3f) && org.o[q][k] == org.o[q][k])
                        worstOther = std::fmax(worstOther, std::fabs(org.o[q][k] - on.o[q][k]));
        }
        std::printf("%s: patched r%u.., off %.5f, on %.5f, other outputs %.5f\n", argv[a], info.centreTemp, worstOff, worstOn, worstOther);
        Check(worstOff < 0.01f && worstOn < 0.05f, "corner positions");
        Check(worstOther < 0.001f, "other outputs changed");
    }
    std::printf(g_Fail ? "FAILED (%d)\n" : "all ok\n", g_Fail);
    return g_Fail != 0;
}
