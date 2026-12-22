#include "vr_godrays.h"

#include "bmvr_flags.h"
#include "game.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>
#include <utility>

namespace bmvr
{
    namespace
    {
        uint32_t RegType(uint32_t p) { return ((p >> 28) & 7u) | (((p >> 11) & 3u) << 3); }
        uint32_t RegNum(uint32_t p) { return p & 0x7FFu; }

        // Instruction token indices (dcl/def/comments skipped), capped.
        template <class F>
        void ForEachInstruction(const uint32_t* t, F&& f)
        {
            for (size_t i = 1; i < 4096; )
            {
                const uint32_t tok = t[i];
                if (tok == 0x0000FFFFu)
                    return;
                if ((tok & 0xFFFFu) == 0xFFFEu)
                {
                    i += 1 + ((tok >> 16) & 0x7FFFu);
                    continue;
                }
                const uint32_t len = (tok >> 24) & 0xFu;
                const uint32_t op = tok & 0xFFFFu;
                if (op != 0x1F && op != 0x51)
                    if (!f(t + i, op, len))
                        return;
                i += 1 + len;
            }
        }

        constexpr uint32_t F(float v)
        {
            return __builtin_bit_cast(uint32_t, v);
        }

        // End token, first instruction (after dcl/def), highest temp +
        // constant register, vPos declared? 0 = not found.
        struct ShaderLayout
        {
            size_t end = 0, firstCode = 0;
            uint32_t maxTemp = 0, maxConst = 0;
            bool vpos = false;
        };
        ShaderLayout ScanShader(const uint32_t* t)
        {
            ShaderLayout s;
            for (size_t i = 1; i < 8192; )
            {
                const uint32_t tok = t[i];
                if (tok == 0x0000FFFFu)
                {
                    s.end = i;
                    break;
                }
                if ((tok & 0xFFFFu) == 0xFFFEu)
                {
                    i += 1 + ((tok >> 16) & 0x7FFFu);
                    continue;
                }
                const uint32_t op = tok & 0xFFFFu;
                const uint32_t len = (tok >> 24) & 0xFu;
                if (op != 0x1F && op != 0x51 && s.firstCode == 0)
                    s.firstCode = i;
                const uint32_t nParams = op == 0x51 ? 1u : len;   // def: register + 4 raw floats
                for (uint32_t k = 1; k <= nParams; ++k)
                {
                    const uint32_t p = t[i + k];
                    const uint32_t type = RegType(p);
                    if (type == 0)
                        s.maxTemp = std::max(s.maxTemp, RegNum(p));
                    else if (type == 2)
                        s.maxConst = std::max(s.maxConst, RegNum(p));
                    else if (type == 17 && RegNum(p) == 0)
                        s.vpos = true;
                }
                i += 1 + len;
            }
            return s;
        }

        // ps_3_0, hand-assembled:
        //   def c0, 2, -2, -1, 1
        //   def c1, 0.5, 0, 0, 0
        //   dcl vPos.xy
        //   add r0.xy, vPos, c1.x            pixel centre
        //   mul r0.xy, r0, c106              0..1 (c106.xy = 1 / target size, set by us:
        //                                    the stock mask PS reads no constants, so c50
        //                                    is whatever an earlier pass left, 2^24 on the
        //                                    bm_c0a0c tram = every pixel at the light)
        //   mad r0.xy, r0, c0.xy, c0.zw      NDC
        //   mov r0.z, c104.z                 the light's depth
        //   mov r0.w, c0.w
        //   dp4 r1.x..w, r0, c108..c111      inverse view-projection
        //   rcp r1.w, r1.w
        //   mad r1.xyz, r1, r1.w, -c107      V = ray to the light's depth plane (view depth zL)
        //   dp3 r2.x, r1, c105               V . a (a = reference axis, unit)
        //   mul r2.x, r2.x, c104.w           1 / view depth of the threshold point
        //   mad_sat r2.x, r2.x, c104.x, c104.y   -> depth buffer value
        // Threshold on each pixel's ray: the point whose depth along `a`
        // equals the light's (L . a), i.e. the stock test as seen from a head
        // facing `a`. On the ray V (view depth zL) that point has view depth
        // zL (L . a) / (V . a), so 1 / depth = (V . a) / (zL (L . a)).
        // Pixels facing away from `a` get depth 1 (only the sky passes).
        //   mov oDepth, r2.x
        //   mov oC0, c1.y                    the game's mask colour (0)
        const uint32_t kMaskPs[] = {
            0xFFFF0300u,
            0x05000051u, 0xA00F0000u, F(2.f), F(-2.f), F(-1.f), F(1.f),
            0x05000051u, 0xA00F0001u, F(0.5f), 0u, 0u, 0u,
            0x0200001Fu, 0x80000000u, 0x90031000u,
            0x03000002u, 0x80030000u, 0x90E41000u, 0xA0000001u,
            0x03000005u, 0x80030000u, 0x80E40000u, 0xA0E4006Au,
            0x04000004u, 0x80030000u, 0x80E40000u, 0xA0E40000u, 0xA0EE0000u,
            0x02000001u, 0x80040000u, 0xA0AA0068u,
            0x02000001u, 0x80080000u, 0xA0FF0000u,
            0x03000009u, 0x80010001u, 0x80E40000u, 0xA0E4006Cu,
            0x03000009u, 0x80020001u, 0x80E40000u, 0xA0E4006Du,
            0x03000009u, 0x80040001u, 0x80E40000u, 0xA0E4006Eu,
            0x03000009u, 0x80080001u, 0x80E40000u, 0xA0E4006Fu,
            0x02000006u, 0x80080001u, 0x80FF0001u,
            0x04000004u, 0x80070001u, 0x80E40001u, 0x80FF0001u, 0xA1E4006Bu,
            0x03000008u, 0x80010002u, 0x80E40001u, 0xA0E40069u,
            0x03000005u, 0x80010002u, 0x80000002u, 0xA0FF0068u,
            0x04000004u, 0x80110002u, 0x80000002u, 0xA0000068u, 0xA0550068u,
            0x02000001u, 0x900F0800u, 0x80000002u,
            0x02000001u, 0x800F0800u, 0xA0550001u,
            0x0000FFFFu,
        };

        // Light screen positions per eye, in the order of the blur draws
        // (np_gr_quality 2 draws one set per light). The mask of the k-th
        // light uses the k-th blur of the same eye from the previous frame.
        constexpr int kMaxLights = 8;
        struct EyeLights
        {
            float uv[kMaxLights][2] = {};
            int count = 0;        // stored last frame
            int pending = 0;      // stored this frame
            int maskIndex = 0;
        };
        std::mutex g_Mutex;
        EyeLights g_Eye[3];
        int g_LastEye = 0;
        bool g_Logged = false;
        unsigned g_TraceSeq = 0;

        // bmvr_godray_log: one line per draw while the budget lasts.
        bool TraceTake()
        {
            if (!(g_GodRayLog >= 1.f))
                return false;
            g_GodRayLog -= 1.f;
            ++g_TraceSeq;
            return true;
        }

        void EnterEye(int eye)
        {
            if (eye == g_LastEye)
                return;
            g_LastEye = eye;
            EyeLights& e = g_Eye[eye];
            if (g_GodRayLog >= 1.f)
                Game::logMsg("God rays trace: enter eye %d (blurs stored %d, last %d, masks drawn %d)",
                    eye, e.pending, e.count, e.maskIndex);
            if (e.pending > 0)
                e.count = e.pending;
            e.pending = 0;
            e.maskIndex = 0;
        }
    }

    bool GodRayIsMaskVs(const uint32_t* t)
    {
        if (!t || t[0] != 0xFFFE0300u)
            return false;
        int count = 0;
        bool depthFromC27 = false;
        ForEachInstruction(t, [&](const uint32_t* in, uint32_t op, uint32_t len) {
            ++count;
            // mov o<n>.z, c27.zzzz
            if (op == 0x01 && len == 2 && RegType(in[1]) == 6 && ((in[1] >> 16) & 0xFu) == 0x4u
                && RegType(in[2]) == 2 && RegNum(in[2]) == 27 && ((in[2] >> 16) & 0xFFu) == 0xAAu)
                depthFromC27 = true;
            return count < 16;
        });
        return depthFromC27 && count <= 6;
    }

    bool GodRayIsBlurPs(const uint32_t* t)
    {
        if (!t || t[0] != 0xFFFF0300u)
            return false;
        int index = 0, texld = 0;
        bool add = false, mul = false;
        uint32_t reg = 0;
        ForEachInstruction(t, [&](const uint32_t* in, uint32_t op, uint32_t len) {
            if (index == 0)
                // add rN.xy, c10, -vM
                add = op == 0x02 && len == 3 && RegType(in[1]) == 0 && ((in[1] >> 16) & 0xFu) == 0x3u
                    && RegType(in[2]) == 2 && RegNum(in[2]) == 10
                    && RegType(in[3]) == 1 && ((in[3] >> 24) & 0xFu) == 1u;
            else if (index == 1)
            {
                // mul rN.xy, rN, c9.x
                reg = RegNum(in[1]);
                mul = op == 0x05 && len == 3 && RegType(in[1]) == 0 && RegType(in[2]) == 0 && RegNum(in[2]) == reg
                    && RegType(in[3]) == 2 && RegNum(in[3]) == 9;
            }
            if (op == 0x42)
                ++texld;
            ++index;
            return index < 1024;
        });
        return add && mul && texld >= 4;
    }

    bool GodRayJitterBlurPs(const uint32_t* t, std::vector<uint32_t>& out)
    {
        out.clear();
        if (!GodRayIsBlurPs(t))
            return false;
        const ShaderLayout s = ScanShader(t);
        if (s.end == 0 || s.firstCode == 0 || s.vpos || s.maxTemp >= 31 || s.maxConst >= 223)
            return false;
        const size_t end = s.end, firstCode = s.firstCode;
        const uint32_t J = s.maxTemp + 1, K = std::max(s.maxConst + 1, 1u);
        // Instructions 0 and 1 are the add/mul GodRayIsBlurPs checked; the
        // third must be the first tap position: mad rA.zw, rD, c(1/N), vM.
        size_t third = firstCode;
        for (int n = 0; n < 2; ++n)
        {
            third += 1 + ((t[third] >> 24) & 0xFu);
            while ((t[third] & 0xFFFFu) == 0xFFFEu)
                third += 1 + ((t[third] >> 16) & 0x7FFFu);
        }
        if ((t[third] & 0xFFFFu) != 0x04 || ((t[third] >> 24) & 0xFu) != 4
            || RegType(t[third + 3]) != 2 || RegType(t[third + 4]) != 1)
            return false;
        const uint32_t step = t[third + 3];   // c(1/N), the game's tap spacing
        const uint32_t rJ = 0x80000000u | J;
        const uint32_t cK = 0xA0000000u | K;
        out.assign(t, t + firstCode);
        // dcl vPos.xy; def cK = interleaved gradient noise + 0.5 offset
        const uint32_t head[] = {
            0x0200001Fu, 0x80000000u, 0x90031000u,
            0x05000051u, cK | 0x000F0000u, F(0.06711056f), F(0.00583715f), F(52.9829189f), F(0.5f),
        };
        out.insert(out.end(), std::begin(head), std::end(head));
        out.insert(out.end(), t + firstCode, t + third);
        // rJ.x = (frac(52.98 * frac(dot(vPos, c.xy))) + 0.5) * step
        const uint32_t jitter[] = {
            0x03000005u, rJ | 0x00030000u, 0x90E41000u, cK | 0x00E40000u,      // mul rJ.xy, vPos, cK
            0x03000002u, rJ | 0x00010000u, rJ | 0x00000000u, rJ | 0x00550000u, // add rJ.x, rJ.x, rJ.y
            0x02000013u, rJ | 0x00010000u, rJ | 0x00000000u,                   // frc rJ.x, rJ.x
            0x03000005u, rJ | 0x00010000u, rJ | 0x00000000u, cK | 0x00AA0000u, // mul rJ.x, rJ.x, cK.z
            0x02000013u, rJ | 0x00010000u, rJ | 0x00000000u,                   // frc rJ.x, rJ.x
            0x03000002u, rJ | 0x00010000u, rJ | 0x00000000u, cK | 0x00FF0000u, // add rJ.x, rJ.x, cK.w
            0x03000005u, rJ | 0x00010000u, rJ | 0x00000000u, step,             // mul rJ.x, rJ.x, step
        };
        out.insert(out.end(), std::begin(jitter), std::end(jitter));
        const size_t at = out.size();
        out.insert(out.end(), t + third, t + end + 1);
        out[at + 3] = rJ;                                                       // mad rA.zw, rD, rJ.x, vM
        return true;
    }

    bool GodRayIsFinalPs(const uint32_t* t)
    {
        if (!t || t[0] != 0xFFFF0300u)
            return false;
        bool c10 = false, c11 = false, dp2add = false, pw = false;
        int texld = 0, count = 0;
        ForEachInstruction(t, [&](const uint32_t* in, uint32_t op, uint32_t len) {
            ++count;
            if (op == 0x42)
                ++texld;
            if (op == 0x5A)
                dp2add = true;
            if (op == 0x20)
                pw = true;
            for (uint32_t k = 2; k <= len; ++k)
                if (RegType(in[k]) == 2)
                {
                    c10 |= RegNum(in[k]) == 10;
                    c11 |= RegNum(in[k]) == 11;
                }
            return count < 256;
        });
        // count: the plain variant is ~30 instructions; the one with a sun
        // disc (newLight DiskRadius, bm_c5a1a ending) 68. Missed, the
        // quarter blur left it reading the game's unwritten full-size blur
        // (0 = nothing occluded): full glow everywhere, also for a light
        // behind the eye (stock: clipped mask -> nothing), with the disc cut
        // out as a black star (2026-11-28 #10/#11).
        return c10 && c11 && dp2add && pw && texld >= 1 && texld <= 4 && count < 160;
    }

    bool GodRaySunPatchPs(const uint32_t* t, std::vector<uint32_t>& out)
    {
        out.clear();
        if (!GodRayIsFinalPs(t))
            return false;
        const ShaderLayout s = ScanShader(t);
        if (s.end == 0 || s.firstCode == 0 || s.maxTemp >= 29 || s.maxConst >= kGodRaySunConstReg)
            return false;
        const uint32_t Q = s.maxTemp + 1, V = s.maxTemp + 2, D = s.maxTemp + 3;
        // M = the texcoord input (register type 1) read next to c10.
        int M = -1;
        int replaced = 0, fades = 0;
        out.assign(t, t + s.end + 1);
        for (size_t i = s.firstCode; i < s.end; )
        {
            const uint32_t tok = out[i];
            if ((tok & 0xFFFFu) == 0xFFFEu)
            {
                i += 1 + ((tok >> 16) & 0x7FFFu);
                continue;
            }
            const uint32_t op = tok & 0xFFFFu;
            const uint32_t len = (tok >> 24) & 0xFu;
            // add, sub, mad, mul, dp2add (dst + sources)
            if (op == 0x02 || op == 0x03 || op == 0x04 || op == 0x05 || op == 0x5A)
            {
                bool c10 = false;
                for (uint32_t k = 2; k <= len; ++k)
                    c10 |= RegType(out[i + k]) == 2 && RegNum(out[i + k]) == 10;
                for (uint32_t k = 2; c10 && k <= len; ++k)
                {
                    const uint32_t p = out[i + k];
                    if (RegType(p) != 1)
                        continue;
                    if (M < 0)
                        M = static_cast<int>(RegNum(p));
                    if (static_cast<int>(RegNum(p)) != M)
                        return out.clear(), false;
                    out[i + k] = (p & ~(0x70000000u | 0x00001800u | 0x7FFu)) | V;   // vM -> rV
                    ++replaced;
                }
            }
            // The falloff: pow rN, distance, c11.w -> our own distance rD.x
            else if (op == 0x20 && len == 3 && RegType(out[i + 3]) == 2 && RegNum(out[i + 3]) == 11)
            {
                if (RegType(out[i + 2]) != 0 || replaced == 0)
                    return out.clear(), false;
                out[i + 2] = 0x80000000u | D;
                ++fades;
            }
            i += 1 + len;
        }
        if (M < 0 || replaced == 0 || fades != 1)
            return out.clear(), false;
        const uint32_t vM = 0x90E40000u | static_cast<uint32_t>(M);
        const uint32_t cA = 0xA0000000u | kGodRaySunConstReg;
        const uint32_t rQ = 0x80000000u | Q, rV = 0x80000000u | V, rD = 0x80000000u | D;
        const uint32_t cS = cA + 3;   // x = disc, y = fade (1 = level plane, 0 = stock), z = 0, w = 1e-12
        const uint32_t cN = cA + 4;   // near weight = sat(plane distance^2 * x + y): 1 at the light, 0 away from it
        const uint32_t prologue[] = {
            0x0400005Au, rQ | 0x00010000u, vM, cA | 0x00E40000u, cA | 0x00AA0000u,               // dp2add rQ.x, vM, c107, c107.z
            0x0400005Au, rQ | 0x00020000u, vM, (cA + 1) | 0x00E40000u, (cA + 1) | 0x00AA0000u,   // dp2add rQ.y, vM, c108, c108.z
            0x0400005Au, rQ | 0x00040000u, vM, (cA + 2) | 0x00E40000u, (cA + 2) | 0x00AA0000u,   // dp2add rQ.z, vM, c109, c109.z
            0x0300000Bu, rQ | 0x00010000u, rQ | 0x00000000u, cA | 0x00FF0000u,                    // max rQ.x, rQ.x, c107.w
            0x02000006u, rQ | 0x00080000u, rQ | 0x00000000u,                                       // rcp rQ.w, rQ.x
            0x04000004u, rV | 0x00030000u, rQ | 0x00A90000u, rQ | 0x00FF0000u, 0xA0E4000Au,       // mad rV.xy, rQ.yzzz, rQ.w, c10
            0x03000002u, rQ | 0x00030000u, rV | 0x00E40000u, 0xA1E4000Au,                         // add rQ.xy, rV, -c10
            0x0400005Au, rQ | 0x00010000u, rQ | 0x00E40000u, rQ | 0x00E40000u, cS | 0x00AA0000u,  // dp2add rQ.x, rQ, rQ, c110.z
            0x04000004u, rQ | 0x00110000u, rQ | 0x00000000u, cN | 0x00000000u, cN | 0x00550000u,  // mad_sat rQ.x, rQ.x, c111.x, c111.y
            0x0300000Bu, rQ | 0x00010000u, rQ | 0x00000000u, cS | 0x00550000u,                    // max rQ.x, rQ.x, c110.y
            0x04000012u, rD | 0x00030000u, rQ | 0x00000000u, rV | 0x00E40000u, vM,                // lrp rD.xy, rQ.x, rV, vM
            0x04000012u, rV | 0x00030000u, cS | 0x00000000u, rV | 0x00E40000u, vM,                // lrp rV.xy, c110.x, rV, vM
            // rD.x = the game's distance: |(rD - c10) * (c10.w, 1)|, at least 1e-6
            0x03000002u, rD | 0x00030000u, rD | 0x00E40000u, 0xA1E4000Au,                         // add rD.xy, rD, -c10
            0x03000005u, rD | 0x00010000u, rD | 0x00000000u, 0xA0FF000Au,                         // mul rD.x, rD.x, c10.w
            0x0400005Au, rD | 0x00010000u, rD | 0x00E40000u, rD | 0x00E40000u, cS | 0x00AA0000u,  // dp2add rD.x, rD, rD, c110.z
            0x0300000Bu, rD | 0x00010000u, rD | 0x00000000u, cS | 0x00FF0000u,                    // max rD.x, rD.x, c110.w
            0x02000007u, rD | 0x00010000u, rD | 0x00000000u,                                       // rsq rD.x, rD.x
            0x02000006u, rD | 0x00010000u, rD | 0x00000000u,                                       // rcp rD.x, rD.x
        };
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(s.firstCode), std::begin(prologue), std::end(prologue));
        return true;
    }

    bool GodRayView(const float viewProj[16], float out[20])
    {
        double a[4][8] = {};
        for (int r = 0; r < 4; ++r)
        {
            for (int k = 0; k < 4; ++k)
            {
                if (!std::isfinite(viewProj[r * 4 + k]))
                    return false;
                a[r][k] = viewProj[r * 4 + k];
            }
            a[r][4 + r] = 1.0;
        }
        // w row = the view axis; zero = a flat (screen-space) matrix.
        if (!(std::hypot(a[3][0], a[3][1], a[3][2]) > 1e-3))
            return false;
        for (int c = 0; c < 4; ++c)
        {
            int p = c;
            for (int r = c + 1; r < 4; ++r)
                if (std::fabs(a[r][c]) > std::fabs(a[p][c]))
                    p = r;
            if (std::fabs(a[p][c]) < 1e-9)
                return false;
            if (p != c)
                std::swap(a[p], a[c]);
            const double d = a[c][c];
            for (double& x : a[c])
                x /= d;
            for (int r = 0; r < 4; ++r)
            {
                const double f = a[r][c];
                if (r == c || f == 0.0)
                    continue;
                for (int k = 0; k < 8; ++k)
                    a[r][k] -= f * a[c][k];
            }
        }
        // The eye has clip x = y = w = 0: the inverse's z column.
        const double w = a[3][6];
        if (std::fabs(w) < 1e-12)
            return false;
        for (int k = 0; k < 3; ++k)
            out[k] = static_cast<float>(a[k][6] / w);
        out[3] = 0.f;
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                out[4 + r * 4 + k] = static_cast<float>(a[r][4 + k]);
        return true;
    }

    bool GodRaySunConstants(int eye, const float c10[4], const float eyePos[4], const float m[16], float out[20])
    {
        if ((!g_GodRayDiscWorld && !g_GodRayFadeWorld) || (eye != 1 && eye != 2) || !std::isfinite(c10[0]) || !std::isfinite(c10[1])
            || !(c10[3] > 0.1f && c10[3] < 10.f))
            return false;
        // Same check as the mask: a projection's w row (w the same over the screen).
        if (!(std::fabs(m[14]) > 1e-12f && std::fabs(m[12]) < 1e-4f * std::fabs(m[14])
            && std::fabs(m[13]) < 1e-4f * std::fabs(m[14])))
            return false;
        // Ray direction through UV (u, v), linear in u and v: the point at
        // NDC depth 0.5 minus the eye, both times w (w > 0 kept forward).
        auto ray = [&](float u, float v, float r[3]) {
            const float p[4] = { 2.f * u - 1.f, 1.f - 2.f * v, 0.5f, 1.f };
            float w4[4];
            for (int k = 0; k < 4; ++k)
                w4[k] = m[k * 4] * p[0] + m[k * 4 + 1] * p[1] + m[k * 4 + 2] * p[2] + m[k * 4 + 3] * p[3];
            const float sgn = w4[3] < 0.f ? -1.f : 1.f;
            for (int k = 0; k < 3; ++k)
                r[k] = sgn * (w4[k] - eyePos[k] * w4[3]);
        };
        auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
        float g0[3], gu[3], gv[3], tmp[3];
        ray(0.f, 0.f, g0);
        ray(1.f, 0.f, tmp);
        for (int k = 0; k < 3; ++k) gu[k] = tmp[k] - g0[k];
        ray(0.f, 1.f, tmp);
        for (int k = 0; k < 3; ++k) gv[k] = tmp[k] - g0[k];
        // View axis f (perpendicular to the screen's u and v directions);
        // F = every ray's length along it. Scale so rays are (tan x, tan y, 1).
        float f[3] = { gu[1] * gv[2] - gu[2] * gv[1], gu[2] * gv[0] - gu[0] * gv[2], gu[0] * gv[1] - gu[1] * gv[0] };
        const float fl = std::sqrt(dot(f, f));
        if (!(fl > 0.f) || !std::isfinite(fl))
            return false;
        for (float& x : f) x /= fl;
        float F = dot(g0, f) + 0.5f * dot(gu, f) + 0.5f * dot(gv, f);
        if (std::fabs(F) < 1e-12f)
            return false;
        if (F < 0.f)
        {
            for (float& x : f) x = -x;
            F = -F;
        }
        for (int k = 0; k < 3; ++k)
        {
            g0[k] /= F;
            gu[k] /= F;
            gv[k] /= F;
        }
        const float spanU = std::sqrt(dot(gu, gu)), spanV = std::sqrt(dot(gv, gv));   // tangent per UV unit
        if (!(spanU > 1e-4f) || !(spanV > 1e-4f))
            return false;
        // The light's direction n; right = n x up(world z), up' = right x n.
        float n[3];
        for (int k = 0; k < 3; ++k) n[k] = g0[k] + c10[0] * gu[k] + c10[1] * gv[k];
        const float nl = std::sqrt(dot(n, n));
        if (!(nl > 0.f))
            return false;
        for (float& x : n) x /= nl;
        float right[3] = { n[1], -n[0], 0.f };
        const float rl = std::sqrt(dot(right, right));
        // Light within ~6 deg of straight up/down: no level frame, stock.
        if (!(rl > 0.1f))
            return false;
        for (float& x : right) x /= rl;
        const float up[3] = { right[1] * n[2] - right[2] * n[1], right[2] * n[0] - right[0] * n[2], right[0] * n[1] - right[1] * n[0] };
        // Rows over (u, v, 1): depth along n, right / spanU, -up / spanV (UV v runs down).
        auto row = [&](const float* axis, float scale, float* o) {
            o[0] = scale * dot(gu, axis);
            o[1] = scale * dot(gv, axis);
            o[2] = scale * dot(g0, axis);
            o[3] = 0.f;
        };
        row(n, 1.f, out);
        out[3] = 0.02f;   // ~89 deg from the light: pushed far off instead of mirrored
        // The game's distance is |(du * c10.w, dv)| with c10.w = the target's
        // width / height: round only where pixels are square. PSVR2 eyes are
        // 2.79 x 2.15 in tangents on 3328 x 3184 (sun 25 % too wide), so the
        // sideways offset is scaled to come out in the same unit as dv.
        row(right, 1.f / (spanV * c10[3]), out + 4);
        row(up, -1.f / spanV, out + 8);
        out[12] = g_GodRayDiscWorld ? 1.f : 0.f;
        out[13] = g_GodRayFadeWorld ? 1.f : 0.f;
        out[14] = 0.f;
        out[15] = 1e-12f;
        // The glow close to the sun reads as part of it (Xen suns have almost
        // no disc): on the plane up to ~11 deg from the light, back to the
        // game's own distance by ~27 deg, so the rays at the edge of the view
        // keep the stock look.
        constexpr float kNearFull = 0.2f * 0.2f, kNearEnd = 0.5f * 0.5f;   // tan^2
        // Off again as the light leaves the view (45..60 deg off the view axis,
        // the same for both eyes): the plane distance is much shorter than the
        // stock one there and would spread the glow of an unseen sun inwards.
        const float offAxis = std::acos(std::clamp(dot(n, f), -1.f, 1.f)) * 57.29578f;
        const float seen = g_GodRayDiscWorld ? std::clamp((60.f - offAxis) / 15.f, 0.f, 1.f) : 0.f;
        out[16] = -seen * spanV * spanV / (kNearEnd - kNearFull);
        out[17] = seen * kNearEnd / (kNearEnd - kNearFull);
        out[18] = 0.f;
        out[19] = 0.f;
        if (TraceTake())
            Game::logMsg("God rays trace %u: sun plane eye %d uv %.3f,%.3f dir (%.3f %.3f %.3f) eye (%.0f %.0f %.0f) span %.3f x %.3f disc %d fade %d",
                g_TraceSeq, eye, c10[0], c10[1], n[0], n[1], n[2], eyePos[0], eyePos[1], eyePos[2], spanU, spanV,
                int(g_GodRayDiscWorld), int(g_GodRayFadeWorld));
        return true;
    }

    int GodRayBlurDivisor()
    {
        const int v = static_cast<int>(g_GodRayBlurScale + 0.5f);
        return v == 1 ? 2 : v == 2 ? 4 : 1;
    }

    const uint32_t* GodRayMaskPs(size_t* tokens)
    {
        if (tokens)
            *tokens = std::size(kMaskPs);
        return kMaskPs;
    }

    void GodRayNoteBlur(int eye, const float c10[4])
    {
        if (eye != 1 && eye != 2)
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        EnterEye(eye);
        EyeLights& e = g_Eye[eye];
        if (e.pending < kMaxLights)
        {
            e.uv[e.pending][0] = c10[0];
            e.uv[e.pending][1] = c10[1];
            ++e.pending;
        }
        if (TraceTake())
            Game::logMsg("God rays trace %u: blur eye %d #%d uv %.3f,%.3f", g_TraceSeq, eye, e.pending - 1, c10[0], c10[1]);
    }

    bool GodRayMaskConstants(int eye, float lightDepth, const float eyePos[4], const float m[16], float out[8])
    {
        if (!g_GodRayRadialMask || (eye != 1 && eye != 2))
            return false;
        float u, v;
        int k = 0, count = 0;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            EnterEye(eye);
            EyeLights& e = g_Eye[eye];
            k = e.maskIndex++;
            count = e.count;
            if (k >= e.count)
            {
                if (TraceTake())
                    Game::logMsg("God rays trace %u: mask eye %d #%d of %d stored: no blur position, stock mask", g_TraceSeq, eye, k, count);
                return false;
            }
            u = e.uv[k][0];
            v = e.uv[k][1];
        }
        const bool trace = TraceTake();
        if (!(lightDepth > 0.f && lightDepth < 1.f) || !std::isfinite(u) || !std::isfinite(v))
        {
            if (trace)
                Game::logMsg("God rays trace %u: mask eye %d #%d/%d uv %.3f,%.3f depth %.6f: rejected, stock mask", g_TraceSeq, eye, k, count, u, v, lightDepth);
            return false;
        }
        // The light: its screen position at its depth, unprojected.
        const float p[4] = { 2.f * u - 1.f, 1.f - 2.f * v, lightDepth, 1.f };
        float w4[4];
        for (int r = 0; r < 4; ++r)
            w4[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3] * p[3];
        if (!(w4[3] > 1e-12f))
            return false;
        const float dx = w4[0] / w4[3] - eyePos[0], dy = w4[1] / w4[3] - eyePos[1], dz = w4[2] / w4[3] - eyePos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float viewZ = 1.f / w4[3];           // c55 row = 1 / view depth
        // m's last row must be a projection's w row.
        const bool invOk = std::fabs(m[14]) > 1e-12f && std::fabs(m[12]) < 1e-4f * std::fabs(m[14])
            && std::fabs(m[13]) < 1e-4f * std::fabs(m[14]);
        if (!(dist > 1.f && dist < 1e7f) || !invOk)
        {
            if (trace)
                Game::logMsg("God rays trace %u: mask eye %d #%d/%d uv %.3f,%.3f depth %.6f dist %.1f: rejected, stock mask", g_TraceSeq, eye, k, count, u, v, lightDepth, dist);
            return false;
        }
        // Reference axis: level, toward the light's yaw (a flat player
        // looking level at it: the look the maps were made with). A light
        // nearly overhead has no yaw: face it directly.
        const float horiz = std::sqrt(dx * dx + dy * dy);
        float a[3];
        if (horiz > 0.25f * dist)
        {
            a[0] = dx / horiz;
            a[1] = dy / horiz;
            a[2] = 0.f;
        }
        else
        {
            a[0] = dx / dist;
            a[1] = dy / dist;
            a[2] = dz / dist;
        }
        const float along = dx * a[0] + dy * a[1] + dz * a[2];   // light depth along a
        if (trace)
            Game::logMsg("God rays trace %u: mask eye %d #%d/%d uv %.3f,%.3f depth %.6f light (%.0f %.0f %.0f) %.0f u away, view depth %.0f, level axis (%.2f %.2f %.2f) along %.0f%s",
                g_TraceSeq, eye, k, count, u, v, lightDepth, w4[0] / w4[3], w4[1] / w4[3], w4[2] / w4[3], dist, viewZ,
                a[0], a[1], a[2], along, along > 1.f ? "" : ": rejected, stock mask");
        if (trace)
            Game::logMsg("God rays trace %u: depth map A %.6g B %.6g (inv rows c55 %.6g %.6g %.6g %.6g): at the light ours %.6f stock %.6f",
                g_TraceSeq, -m[15] / m[14], 1.f / m[14], m[12], m[13], m[14], m[15],
                (1.f / m[14]) * (1.f / viewZ) - m[15] / m[14], lightDepth);
        if (!(along > 1.f))
            return false;
        out[0] = 1.f / m[14];                      // depth = w * (1 / c55.z) - c55.w / c55.z
        out[1] = -m[15] / m[14];
        out[2] = lightDepth;
        out[3] = 1.f / (along * viewZ);
        out[4] = a[0];
        out[5] = a[1];
        out[6] = a[2];
        out[7] = 0.f;
        if (!g_Logged)
        {
            g_Logged = true;
            Game::logMsg("God rays: level mask on (eye %d light at %.3f,%.3f depth %.6f: %.0f u from the eye, %.0f u along the view, %.0f u along the level axis)",
                eye, u, v, lightDepth, dist, viewZ, along);
        }
        return true;
    }
}
