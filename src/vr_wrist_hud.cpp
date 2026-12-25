#include "vr_wrist_hud.h"

#include "vr.h"
#include "bmvr_flags.h"
#include "vr_gdi_canvas.h"
#include "vr_hands.h"
#include "vr_holo_look.h"
#include "vr_hud_font.h"
#include "vr_hud_icons.h"
#include "vr_mag_reload.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace holo = bmvr::holo;

namespace
{
    // c.z = mode, c.y = place for the flicker's lines, in kUnit game units, b.w = opacity, b.z > 0.5: red.
    //  0 oval    a.xy = place, 1 = its ring; a.zw = its half axes, units; b.x = how much of the ring is lit 0..1, clockwise from
    //            the turn b.y
    //  1 digit   a.xy = uv (texture: r = its glow, a = its shape); b = colour, opacity
    //  2 icon    a.xy = uv (its shape in the alpha); b = colour, opacity
    //  3 cuff    a.x = turn round the arm 0..1, a.y = across it 0..1; b.x = how much is lit, to both sides of the turn b.y
    //  4 arcs    a as 0; b.x = how much of them is lit, from the bottom; c.x = style (Arcs), c.w = how much of the outer ones, < 0 none
    //  5 cells   a.xy = place 0..1, a.z = cells, a.w = width of one over its height; b.x = how much is lit
    const char kWristPs[] = R"HLSL(
sampler2D gTex : register(s0);
struct PS_IN { float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
// Distance to the oval's edge in units (< 0 inside), near it.
float Oval(float2 n, float2 axes)
{
    float r = max(length(n), 1e-3);
    return (r - 1.0) * r / max(length(n / axes), 1e-3);
}
float4 main(PS_IN i) : COLOR0
{
    float mode = i.c.z;
    float3 ink = i.b.z > 0.5 ? float3(1.0, 0.2, 0.13) : lerp(gBase.rgb, gHot.rgb, 0.2);
    float4 o;
    // Gradients: outside the branches.
    float edge = Oval(i.a.xy, max(i.a.zw, 0.01)), px = clamp(fwidth(edge), 1e-4, 0.2);
    float2 cell = float2(i.a.x * i.a.z, i.a.y), cw = max(fwidth(cell), 1e-4);
    float uw = max(fwidth(i.a.y), 1e-4);
    float4 tx = tex2D(gTex, i.a.xy);
    if (mode < 0.5)
    {
        // Smoked glass in one ring, which is the gauge.
        float glass = 1.0 - smoothstep(-0.12, 0.0, edge);
        float ring = 1.0 - smoothstep(0.03, 0.03 + px, abs(edge));
        float turn = frac(atan2(i.a.x, i.a.y) / 6.2831853 - i.b.y + 2.0), w = 0.004;
        float lit = max(saturate((i.b.x - turn) / w + 0.5) * step(0.001, i.b.x), step(0.999, i.b.x));
        o = float4(ink * (ring * lerp(0.22, 1.0, lit) + exp(-abs(edge) * 12.0) * 0.14 * lit), max(0.55 * glass, ring * lerp(0.5, 0.85, lit)));
    }
    else if (mode < 2.5)
    {
        o = float4(i.b.rgb * tx.a, tx.a);
        if (mode < 1.5)
            o += float4(i.b.rgb * tx.r * (1.0 - tx.a) * 0.6, (1.0 - tx.a) * tx.r * 0.3);
    }
    else if (mode < 3.5)
    {
        // A cuff of light round the arm, in pieces.
        const float n = 28.0;
        float t = i.a.x * n, f = abs(frac(t) - 0.5), tw = clamp(fwidth(t), 1e-4, 0.5);
        float body = 1.0 - smoothstep(0.36 - tw, 0.36 + tw, f);
        float across = smoothstep(0.0, uw, i.a.y) * smoothstep(0.0, uw, 1.0 - i.a.y);
        float mid = (floor(t) + 0.5) / n, d = abs(frac(mid - i.b.y + 1.5) - 0.5) * 2.0;
        float lit = step(d, i.b.x) * step(0.001, i.b.x);
        float edgeLit = lerp(0.6, 1.0, saturate(1.0 - i.a.y));   // brighter where the arm ends
        o = float4(ink * lerp(0.10, 0.85, lit) * edgeLit, lerp(0.35, 0.7, lit)) * body * across;
    }
    else if (mode < 4.5)
    {
        // Two brackets, at either end of x. Lit from the bottom: `gauge` of an arc that goes from -1 to 1.
        float turn = atan2(i.a.y, abs(i.a.x)) / 0.95, tw = 0.02, style = i.c.x;
        float arc = 1.0 - smoothstep(1.0 - tw, 1.0, abs(turn));
        float level = i.b.x * 2.0 - 1.0, on = step(0.001, i.b.x);
        float lit = saturate((level - turn) / tw + 0.5) * on;
        if (style < 1.5)
        {
            // Lines: a thin one outside, or (1) a second gauge there, c.w, none below 0.
            float line0 = 1.0 - smoothstep(0.045, 0.045 + px, abs(edge));
            o = float4(ink * (line0 * lerp(0.2, 1.0, lit) + exp(-abs(edge) * 14.0) * 0.16 * lit), line0 * lerp(0.45, 0.85, lit));
            if (style < 0.5)
            {
                float thin = 1.0 - smoothstep(0.012, 0.012 + px, abs(edge - 0.13));
                o += float4(ink * thin * 0.45, max(thin * 0.35 - o.a, 0.0));
            }
            else
            {
                float d2 = edge - 0.19;
                float line2 = (1.0 - smoothstep(0.034, 0.034 + px, abs(d2))) * step(-0.5, i.c.w);
                float lit2 = saturate((i.c.w * 2.0 - 1.0 - turn) / tw + 0.5) * step(0.001, i.c.w);
                float3 ink2 = lerp(gBase.rgb, gHot.rgb, 0.65);   // paler, so that the two are told apart
                o += float4(ink2 * (line2 * lerp(0.16, 0.85, lit2) + exp(-abs(d2) * 16.0) * 0.12 * lit2), line2 * lerp(0.4, 0.8, lit2));
            }
        }
        else if (style < 2.5)
        {
            // Blocks, ten an arc.
            float t = (turn + 1.0) * 5.0, bw = clamp(fwidth(t), 1e-4, 0.4);
            float body = (1.0 - smoothstep(0.40 - bw, 0.40 + bw, abs(frac(t) - 0.5))) * (1.0 - smoothstep(0.085, 0.085 + px, abs(edge - 0.05)));
            float blockLit = step(floor(t) + 0.5, i.b.x * 10.0 + 0.49) * on;
            o = float4(ink * lerp(0.18, 0.95, blockLit), lerp(0.45, 0.85, blockLit)) * body;
        }
        else if (style < 3.5)
        {
            // A scale: marks, every fifth longer, and a needle where it stands. A little shorter: whole at its ends.
            float t = (turn / 0.95 + 1.0) * 10.0, k = floor(t + 0.5), mw = clamp(fwidth(t), 1e-4, 0.5);
            float major = step(abs(frac(k / 5.0 + 0.5) - 0.5), 0.05);
            float long0 = lerp(0.10, 0.19, major);
            float mark = (1.0 - smoothstep(0.13, 0.13 + mw, abs(t - k))) * smoothstep(-px, 0.0, edge) * (1.0 - smoothstep(long0, long0 + px, edge));
            float base = 1.0 - smoothstep(0.012, 0.012 + px, abs(edge));
            float at = abs(turn - level * 0.95) * 0.95 * length(i.a.xy * i.a.zw), aw = max(fwidth(at), 1e-4);   // units along the arc
            float hand = (1.0 - smoothstep(0.022, 0.022 + aw, at)) * smoothstep(-0.13 - px, -0.13, edge) * (1.0 - smoothstep(0.24, 0.24 + px, edge));
            float scaleLit = saturate((level * 0.95 - turn) / tw + 0.5) * on;
            float bright = max(mark * lerp(0.25, 1.0, scaleLit), base * 0.4);
            o = float4(lerp(ink * bright, lerp(ink, gHot.rgb, 0.6), hand), max(max(mark * lerp(0.4, 0.8, scaleLit), base * 0.35), hand * 0.9));
        }
        else
        {
            // A wide band of light, brightest where it ends, between two fine lines.
            float in0 = smoothstep(-0.03 - px, -0.03, edge) * (1.0 - smoothstep(0.21, 0.21 + px, edge));
            float rims = 1.0 - smoothstep(0.011, 0.011 + px, min(abs(edge + 0.03), abs(edge - 0.21)));
            float head0 = exp(-max(level - turn, 0.0) * 5.0) * lit;
            o = float4(ink * (in0 * (0.05 + lit * 0.32 + head0 * 0.75) + rims * lerp(0.3, 0.6, lit)), max(in0 * lerp(0.35, 0.6, lit), rims * 0.6));
        }
        o *= arc;
    }
    else
    {
        // Slanted cells.
        float x = cell.x + (i.a.y - 0.5) * 0.35 / i.a.w;
        float f = abs(frac(x) - 0.5), k = floor(x);
        float gap = 0.5 - 0.10 / i.a.w, aa = cw.x + cw.y;
        float body = (1.0 - smoothstep(gap - aa, gap, f)) * smoothstep(0.0, cw.y, i.a.y) * smoothstep(0.0, cw.y, 1.0 - i.a.y)
            * step(0.0, k) * step(k, i.a.z - 0.5);
        float lit = step(k + 0.5, i.b.x * i.a.z + 0.49) * step(0.001, i.b.x);
        o = float4(ink * lerp(0.28, 1.0, lit), lerp(0.55, 0.85, lit)) * body;
    }
    o.rgb *= Level(i.c.y);
    return o * i.b.w;
}
)HLSL";
    holo::ShaderPair g_WristShaders("Wrist HUD hologram", "the HUD stays on top of the hand", holo::kQuadVs, kWristPs);

    // "0123456789" of the pixel font of the health / ammo HUD (vr_hud_font.h) in one row, each in a cell with room for its
    // glow (render thread).
    constexpr int kDot = 9, kCellW = 64, kCellH = 88, kGlow = 4;
    constexpr float kCapPx = 7.f * kDot;
    struct Digits
    {
        IDirect3DDevice9* device = nullptr;
        IDirect3DTexture9* gpu = nullptr;
    };
    Digits g_Digits;

    void ReleaseDigits()
    {
        if (g_Digits.gpu)
            g_Digits.gpu->Release();
        g_Digits = Digits{};
    }

    bool DigitsReady(IDirect3DDevice9* device)
    {
        if (g_Digits.device == device)
            return g_Digits.gpu != nullptr;
        g_Digits = Digits{};
        g_Digits.device = device;
        bmvr::Canvas c(kCellW * 10, kCellH);
        if (!c.ok())
            return false;
        c.fill(0, 0, c.w, c.h, RGB(0, 0, 0));
        for (int d = 0; d < 10; ++d)
        {
            const uint8_t* rows = bmvr::HudGlyph5x7(static_cast<char>('0' + d));
            for (int k = 0; rows && k < 35; ++k)
                if (rows[k / 5] & (0x10 >> (k % 5)))
                {
                    const int x = d * kCellW + (kCellW - 5 * kDot) / 2 + (k % 5) * kDot, y = (kCellH - 7 * kDot) / 2 + (k / 5) * kDot;
                    c.fill(x, y, x + kDot - 1, y + kDot - 1, RGB(255, 255, 255));
                }
        }
        c.whiteOnClear();
        c.glowInRed(kGlow);
        IDirect3DTexture9* sys = nullptr;
        if (!bmvr::Upload(device, c, sys, g_Digits.gpu) && g_Digits.gpu)
        {
            g_Digits.gpu->Release();
            g_Digits.gpu = nullptr;
        }
        if (sys)
            sys->Release();
        if (!g_Digits.gpu)
            Game::logMsg("Wrist HUD: no texture for its digits, the HUD stays on top of the hand");
        return g_Digits.gpu != nullptr;
    }

    constexpr float kUnit = 2.f;   // what the shaders call 1, game units

    struct Colour { float r, g, b; };
    constexpr Colour kRed{ 1.f, 0.2f, 0.13f };

    // Row "Wrist HUD look" (VrWristHudLook). All: the readout itself lies on the end of the arm, upright.
    enum WristLook
    {
        kOval,      // a pane of glass the shape of the wrist on its end, its rim the gauge
        kCuff,      // a band of light round the arm, its lit part from the top down
        kArcs,      // brackets on the wrist, at the palm and the back of the hand (their styles in the shader's order)
        kArcsTwo,   // ... and armor / the reserve outside them
        kArcsBlocks,
        kArcsScale,
        kArcsBand,
        kCells,     // rows of cells under the numbers
        kPlain,     // the numbers
        kLooks
    };
    // Room of the readout on its diagonal, in half thicknesses of the arm.
    constexpr float kRoom[kLooks] = { 1.95f, 2.2f, 2.2f, 2.2f, 2.2f, 2.2f, 2.2f, 2.5f, 2.5f };

    // One wrist's readout. Places are in its own units from the upper left corner, x along the text, y down.
    struct Readout
    {
        const VR::EyeProjection& ep;
        Vector centre, right, up;
        float w, h, scale, alpha;
        std::vector<holo::QuadVert> plain, digits;
        struct Icon { IDirect3DTexture9* tex; holo::QuadVert v[6]; };
        std::vector<Icon> icons;

        void Quad(float x, float y, float qw, float qh, float u0, float v0, float u1, float v1, float a2,
            const float (&b)[4], float mode, holo::QuadVert* out) const
        {
            holo::QuadVert c[4];
            for (int k = 0; k < 4; ++k)
            {
                const float fx = (k & 1) ? 1.f : 0.f, fy = k < 2 ? 0.f : 1.f;
                const float px = (x + fx * qw - w * 0.5f) * scale, py = (h * 0.5f - y - fy * qh) * scale;
                const Vector d = centre + right * px + up * py - ep.eye;
                c[k] = { d.Dot(ep.right), d.Dot(ep.up), d.Dot(ep.fwd),
                    { u0 + (u1 - u0) * fx, v0 + (v1 - v0) * fy, a2, 0.f }, { b[0], b[1], b[2], b[3] }, { px / kUnit, py / kUnit, mode, 0.f } };
            }
            int n = 0;
            for (const int k : { 0, 1, 2, 2, 1, 3 })
                out[n++] = c[k];
        }
        void Add(std::vector<holo::QuadVert>& to, float x, float y, float qw, float qh, float u0, float v0, float u1, float v1,
            float a2, const float (&b)[4], float mode)
        {
            to.resize(to.size() + 6);
            Quad(x, y, qw, qh, u0, v0, u1, v1, a2, b, mode, &to[to.size() - 6]);
        }
        static float Advance(float cap) { return cap * 6.f / 7.f; }
        static int Places(int value) { return value > 99 ? 3 : value > 9 ? 2 : 1; }
        // Capitals `cap` high.
        void Number(float x, float y, float cap, int value, const Colour& c)
        {
            char s[12];
            const int n = std::snprintf(s, sizeof(s), "%d", (std::max)(value, 0));
            const float px = cap / kCapPx, step = Advance(cap), qw = kCellW * px, qh = kCellH * px;
            for (int i = 0; i < n; ++i)
            {
                const int d = s[i] - '0';
                Add(digits, x + step * (i + 0.5f) - qw * 0.5f, y + cap * 0.5f - qh * 0.5f, qw, qh, d * 0.1f, 0.f, (d + 1) * 0.1f, 1.f, 0.f,
                    { c.r, c.g, c.b, alpha }, 1.f);
            }
        }
        // An icon and its number, in the middle.
        void Line(IDirect3DTexture9* tex, float y, float cap, int value, const Colour& c)
        {
            const float gap = cap * 0.22f, x = (w - cap - gap - Places(value) * Advance(cap)) * 0.5f;
            Picture(tex, x, y, cap, c);
            Number(x + cap + gap, y, cap, value, c);
        }
        void Picture(IDirect3DTexture9* tex, float x, float y, float size, const Colour& c, float strength = 1.f)
        {
            D3DSURFACE_DESC desc{};
            if (!tex || FAILED(tex->GetLevelDesc(0, &desc)) || !desc.Width || !desc.Height)
                return;
            const float aspect = static_cast<float>(desc.Width) / static_cast<float>(desc.Height);
            const float iw = aspect >= 1.f ? size : size * aspect, ih = aspect >= 1.f ? size / aspect : size;
            icons.push_back({ tex, {} });
            Quad(x + (size - iw) * 0.5f, y + (size - ih) * 0.5f, iw, ih, 0.f, 0.f, 1.f, 1.f, 0.f,
                { c.r, c.g, c.b, alpha * strength }, 2.f, icons.back().v);
        }
        // A row of n cells across the width, `lit` of them on.
        void Cells(float y, float ch, int n, float lit, bool red)
        {
            Add(plain, 0.f, y, w, ch, 0.f, 0.f, 1.f, 1.f, static_cast<float>(n), { lit, 0.f, red ? 1.f : 0.f, alpha }, 5.f);
            for (size_t i = plain.size() - 6; i < plain.size(); ++i)
                plain[i].a[3] = w / n / ch;
        }
        void Draw(IDirect3DDevice9* device, bool numbers) const
        {
            auto draw = [&](IDirect3DTexture9* tex, const holo::QuadVert* v, size_t n) {
                if (!n)
                    return;
                device->SetTexture(0, tex);
                device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(n / 3), v, sizeof(*v));
            };
            if (!numbers)
                return draw(nullptr, plain.data(), plain.size());
            draw(g_Digits.gpu, digits.data(), digits.size());
            for (const Icon& i : icons)
                draw(i.tex, i.v, 6);
            device->SetTexture(0, nullptr);
        }
    };

    // Up on the end of each arm (0 = the off hand's), once per frame. The world's up, never the head's (user 2026-12-25: the HUD
    // moved with the head). A hand that points straight up or down has none: there it goes on as it was.
    Vector g_Up[2]{};
    Vector OnEnd(const Vector& v, const VrDrawnWrist& at)
    {
        Vector p = v - at.out * v.Dot(at.out);
        return VectorNormalize(p) > 0.05f ? p : at.thumb;
    }
    void StepUp(int role, const VrDrawnWrist& at)
    {
        if (!at.valid)
            return;
        const float steep = std::sqrt((std::max)(1.f - at.out.z * at.out.z, 0.f)), t = std::clamp((steep - 0.1f) / 0.25f, 0.f, 1.f);
        const Vector was = OnEnd(g_Up[role], at), world = OnEnd(Vector(0.f, 0.f, 1.f), at);
        g_Up[role] = OnEnd(was * (1.f - t) + world * t, at);
    }

    // The arcs: how far out they lie along `palm` and `thumb`, units. 0.88: a bit smaller than first made (user 2026-12-25), still
    // outside the glove.
    constexpr float kMargin = 1.1f;   // round the arm, a little wider than the glove
    constexpr float kArcsSize = 0.88f;
    float ArcsPalm(const VrDrawnWrist& at) { return kArcsSize * (at.halfPalm * kMargin + 0.05f * at.hand); }
    float ArcsThumb(const VrDrawnWrist& at) { return kArcsSize * (at.halfThumb * kMargin + 0.05f * at.hand); }

    // Wrists side by side (a pistol in both hands): the arc of each that faces the other one goes, the outer two hold both
    // (user 2026-12-25). An arc shows what its twin does, so nothing is lost.
    struct ArcSides
    {
        float seen[2] = { 1.f, 1.f };   // at the back of the hand, at the palm
        int facing = 1;
    } g_Sides[2];
    void StepSides(const VrDrawnWrist& off, const VrDrawnWrist& gun, bool both, float dt)
    {
        constexpr float kNear = 1.5f, kGone = 0.5f, kFadeSec = 0.08f;   // units between the two where it begins, and where it is gone
        const VrDrawnWrist* const at[2] = { &off, &gun };
        Vector way = both ? gun.centre - off.centre : Vector(0.f, 0.f, 0.f);
        const float apart = VectorNormalize(way);
        float room = apart;
        for (int i = 0; both && i < 2; ++i)
        {
            const float p = way.Dot(at[i]->palm) * ArcsPalm(*at[i]), t = way.Dot(at[i]->thumb) * ArcsThumb(*at[i]);
            room -= std::sqrt(p * p + t * t);
        }
        const float gone = both && apart > 0.01f ? std::clamp((kNear - room) / (kNear - kGone), 0.f, 1.f) : 0.f;
        const float ease = 1.f - std::exp(-std::clamp(dt, 0.f, 0.1f) / kFadeSec);
        for (int i = 0; i < 2; ++i)
        {
            ArcSides& s = g_Sides[i];
            if (both)
                if (const float to = way.Dot(at[i]->palm) * (i ? -1.f : 1.f); std::fabs(to) > 0.12f)   // neither: as it was
                    s.facing = to > 0.f ? 1 : 0;
            for (int k = 0; k < 2; ++k)
                s.seen[k] += ((k == s.facing ? 1.f - gone : 1.f) - s.seen[k]) * ease;
        }
    }

    // The readout at the end of a wrist, with room for w x h, and what its look has round it. All of it lies on the end of the
    // arm and goes with it; the numbers do not turn with a twist, `level` stays up. gauge: 0..1; outer: the second one, -1 =
    // none; low: in red.
    Readout AtWrist(WristLook look, const VR::EyeProjection& ep, const Vector& head, const VrDrawnWrist& at, const ArcSides& sides, const Vector& level, float w,
        float h, float gauge, float outer, bool low)
    {
        const float ax = at.halfThumb * kMargin, ay = at.halfPalm * kMargin;
        const Vector end = at.centre + at.out * (0.045f * at.hand);   // closer, the uneven cut comes through the glass
        const bool arcs = look >= kArcs && look <= kArcsBand;
        const float scale = (arcs ? kArcsSize : 1.f) * kRoom[look] * at.halfPalm / std::sqrt(w * w + h * h);
        Vector face = head - end;
        VectorNormalize(face);
        const Vector up = OnEnd(level, at), right = CrossProduct(up, at.out), mid = end + at.out * (0.02f * at.hand);
        Readout r{ ep, mid, right, up, w, h, scale, 1.f, {}, {}, {} };
        const float red = low ? 1.f : 0.f, style = arcs ? static_cast<float>(look - kArcs) : 0.f;
        auto vert = [&](const Vector& p, const float (&a)[4], float b1, float c1, float mode, float seen = 1.f) {
            const Vector d = p - ep.eye;
            r.plain.push_back({ d.Dot(ep.right), d.Dot(ep.up), d.Dot(ep.fwd), { a[0], a[1], a[2], a[3] }, { gauge, b1, red, r.alpha * seen },
                { style, c1, mode, outer } });
        };
        // A pane round `o`: an oval with half axes a, b along x, y in it. half: only that side of x.
        auto pane = [&](const Vector& o, const Vector& x, const Vector& y, float a, float b, float edge, float b1, float mode, int half = 0,
            float seen = 1.f) {
            for (const int k : { 0, 1, 2, 2, 1, 3 })
            {
                const float u = (k & 1) ? (half < 0 ? 0.f : edge) : (half > 0 ? 0.f : -edge), v = k < 2 ? edge : -edge;
                vert(o + x * (u * a) + y * (v * b), { u, v, a, b }, b1, v * b / kUnit, mode, seen);
            }
        };
        if (look == kOval)
        {
            // The shader's turn is clockwise from `palm` to `thumb`; clockwise as seen from the end of the arm.
            const bool flip = CrossProduct(at.palm, at.thumb).Dot(at.out) > 0.f;
            const Vector x = flip ? at.thumb * -1.f : at.thumb;
            pane(end, x, at.palm, ax, ay, 1.3f, std::atan2(x.Dot(up) / ax, at.palm.Dot(up) / ay) / 6.2831853f, 0.f);
        }
        else if (arcs)
            // On the wrist, along the palm and the back of the hand; the numbers fit between them at any twist.
            for (const int side : { 0, 1 })
                pane(end, at.palm, at.thumb, ArcsPalm(at), ArcsThumb(at), 1.4f, 0.f, 4.f, side ? 1 : -1, sides.seen[side]);
        else if (look == kCuff)
        {
            const float ref = std::atan2(up.Dot(at.palm) / ay, up.Dot(at.thumb) / ax) / 6.2831853f + 1.f;   // lit from the top
            constexpr int kSides = 56;
            const Vector to = end, from = end - at.out * (0.12f * at.hand);
            auto rim = [&](const Vector& o, int k) {
                const float t = 6.2831853f * k / kSides;
                return o + at.thumb * (std::cos(t) * ax * 1.06f) + at.palm * (std::sin(t) * ay * 1.06f);
            };
            for (int k = 0; k < kSides; ++k)
                for (const int c : { 0, 1, 2, 2, 1, 3 })
                {
                    const int s = k + (c & 1);
                    const float v = c < 2 ? 0.f : 1.f;
                    vert(rim(c < 2 ? to : from, s), { static_cast<float>(s) / kSides, v, 0.f, 0.f }, ref, v * 0.1f, 3.f);
                }
        }
        // The numbers go as they are seen from the side, before they would be seen from behind.
        r.alpha = std::clamp(face.Dot(at.out) / 0.12f, 0.f, 1.f);
        return r;
    }
}

void VR::ReleaseWristHudGpu() { ReleaseDigits(); }

void VR::DrawWristHud(IDirect3DDevice9* device, const EyeProjection& ep, IDirect3DSurface9* sceneDepth, float zNear, float zFar,
    bool& healthDrawn, bool& ammoDrawn)
{
    healthDrawn = ammoDrawn = false;
    g_WristShaders.Kick();
    int health = -1, armor = -1, clip = -1, reserve = -1, secondary = -1, air = -1;
    if (!m_Game || !g_WristShaders.Ready(device) || !DigitsReady(device)
        || !HudValuesForDraw(health, armor, clip, reserve, secondary, air))
        return;
    const VrDrawnWrist &off = g_VrDrawnWrist[0], &gun = g_VrDrawnWrist[1];
    const Vector head = HeadDrawOrigin();
    const holo::Colours hud = holo::HudColours();
    auto ink = [&](float hot, float level) {
        auto mix = [&](int k) { return (std::min)((hud.base[k] + (hud.hot[k] - hud.base[k]) * hot) * level, 1.f); };
        return Colour{ mix(0), mix(1), mix(2) };
    };
    const Colour bright = ink(0.35f, 1.15f), dim = ink(0.15f, 1.05f);   // the lower lines: smaller, and as readable on a bright floor
    const auto look = static_cast<WristLook>(std::clamp(static_cast<int>(bmvr::g_VrWristHudLook + 0.5f), 0, kLooks - 1));
    // Cells: under a number, their height and all they take.
    constexpr float kCellH1 = 0.17f, kCellGap = 0.1f;
    const float cells = look == kCells ? kCellH1 + kCellGap : 0.f;

    const bool showClip = clip >= 0 && clip <= 999, showReserve = reserve >= 0 && reserve <= 999, showSecond = secondary >= 0 && secondary <= 999;
    const bool showHealth = off.valid && health >= 0 && health <= 200;
    const bool showAmmo = gun.valid && !GunOutOfSight() && (showClip || showReserve || showSecond);

    // Once per frame, the same for both eyes.
    static holo::Tape s_tape;
    const float now = OverlaySeconds();
    if (now != s_tape.t)
    {
        s_tape.Step(now, false);
        StepUp(0, off);
        StepUp(1, gun);
        StepSides(off, gun, showHealth && showAmmo, s_tape.dt);
    }

    std::vector<Readout> readouts;
    if (showHealth)
    {
        healthDrawn = true;
        const int hazards = HudHazardsForDraw();
        int hurts = 0;
        for (const bmvr::HazardIcon& hz : bmvr::kHazardIcons)
            hurts += (hazards & hz.bit) ? 1 : 0;
        const bool showArmor = armor >= 0 && armor <= 200, showAir = air >= 0 && air <= 100, low = health <= bmvr::kHudLowHealth;
        constexpr float kBig = 0.62f, kSmall = 0.4f, kGap = 0.2f, kIcon = 0.42f;
        const float hurtsW = hurts * kIcon + (hurts - 1) * 0.08f;
        // Room for three places, so that it does not change its size with the numbers.
        const float w = (std::max)(1.22f * kBig + 3.f * Readout::Advance(kBig), hurtsW);
        const float h = kBig + cells + (showArmor ? kGap + kSmall + cells : 0.f) + (showAir ? kGap + kSmall : 0.f) + (hurts ? kGap + kIcon : 0.f);
        Readout p = AtWrist(look, ep, head, off, g_Sides[0], g_Up[0], w, h, health * 0.01f, showArmor ? (std::min)(armor * 0.01f, 1.f) : -1.f, low);
        p.Line(bmvr::AcquireHudIcon(device, "hud_health_overlay.vtf"), 0.f, kBig, health, low ? kRed : bright);
        float y = kBig + kGap;
        if (cells > 0.f)
        {
            p.Cells(kBig + kCellGap, kCellH1, 10, health * 0.01f, low);
            y += cells;
        }
        if (showArmor)
        {
            p.Line(bmvr::AcquireHudIcon(device, "hud_hev_overlay.vtf"), y, kSmall, armor, dim);
            if (cells > 0.f)
                p.Cells(y + kSmall + kCellGap, kCellH1, 10, armor * 0.01f, false);
            y += kSmall + kGap + cells;
        }
        if (showAir)
        {
            p.Line(bmvr::AcquireHudIcon(device, "damage_drown.vtf"), y, kSmall, air, air <= 25 ? kRed : bright);
            y += kSmall + kGap;
        }
        float x = (w - hurtsW) * 0.5f;
        for (const bmvr::HazardIcon& hz : bmvr::kHazardIcons)
            if (hazards & hz.bit)
            {
                p.Picture(bmvr::AcquireHudIcon(device, hz.vtf), x, y, kIcon, kRed, bmvr::HazardPulse());
                x += kIcon + 0.08f;
            }
        readouts.push_back(std::move(p));
    }

    // Always here, not beside the gun (user 2026-12-25). Weapons without a hand (hivehand) have no wrist to show it at: those
    // keep the panel, but a wrist missing for a moment does not bring it back.
    static float s_ammoAt = -10.f;
    ammoDrawn = now >= s_ammoAt && now - s_ammoAt < 1.f;
    if (showAmmo)
    {
        ammoDrawn = true;
        s_ammoAt = now;
        std::string model;
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            model = m_LastViewmodelModel;
        }
        IDirect3DTexture9* icon = bmvr::AcquireHudIcon(device, bmvr::PrimaryAmmoIconVtf(model.c_str(), nullptr));
        constexpr float kBig = 0.76f, kSmall = 0.46f, kGap = 0.16f;
        const bool both = showClip && showReserve;
        const int first = showClip ? clip : showReserve ? reserve : secondary;
        const int lines = (both ? 1 : 0) + (showSecond && (showClip || showReserve) ? 1 : 0);
        const float w = 3.f * Readout::Advance(kBig), h = kBig + cells + lines * (kGap + kSmall);
        // The magazine once round; guns without one: all of it.
        const int kind = MagReloadWeaponKind(), full = showClip && kind != MagReload::kWeaponNone ? MagReload::Def(kind).maxClip : 0;
        const float gauge = full > 0 ? static_cast<float>(clip) / full : first > 0 ? 1.f : 0.f;
        // The reserve, of what the player can carry of it.
        const int most = m_AmmoMost.load(std::memory_order_relaxed);
        const float spare = showReserve && most > 0 ? (std::min)(static_cast<float>(reserve) / most, 1.f) : -1.f;
        Readout p = AtWrist(look, ep, head, gun, g_Sides[1], g_Up[1], w, h, gauge, spare, first == 0);
        // Nothing left in the gun: red.
        p.Number((w - Readout::Places(first) * Readout::Advance(kBig)) * 0.5f, 0.f, kBig, first, first == 0 ? kRed : bright);
        // A cell per round where they fit.
        if (cells > 0.f)
            p.Cells(kBig + kCellGap, kCellH1, full > 0 && full <= 12 ? full : 10, gauge, first == 0);
        float y = kBig + kGap + cells;
        if (both)
        {
            p.Line(icon, y, kSmall, reserve, dim);
            y += kSmall + kGap;
        }
        if (showSecond && (showClip || showReserve))
            p.Line(bmvr::AcquireHudIcon(device, bmvr::SecondaryAmmoIconVtf(model.c_str(), nullptr)), y, kSmall, secondary, dim);
        readouts.push_back(std::move(p));
    }

    float proj[4];
    ep.ShaderScale(proj);
    holo::SetGlowState(device);
    g_WristShaders.Bind(device);
    device->SetVertexShaderConstantF(0, proj, 1);
    s_tape.Set(device);
    // Hidden by the gun and the world, as the glove is. The numbers a little less: the arm's end is round (the gun hand's most)
    // and came through their lower lines, so what is up to kOver nearer than they are (2 to 3 cm at arm's length) does not hide them.
    const bool tested = sceneDepth && zFar > zNear && SUCCEEDED(device->SetDepthStencilSurface(sceneDepth));
    auto depthOver = [&](bool over) {
        constexpr float kOver = 0.05f;
        const float a = zFar / (zFar - zNear), depth[4] = { a, -a * zNear * (over ? 1.f + kOver : 1.f), 0.f, 0.f };
        if (tested)
            device->SetVertexShaderConstantF(1, depth, 1);
    };
    if (tested)
    {
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    }
    device->SetFVF(holo::kQuadFvf);
    for (const bool numbers : { false, true })
    {
        depthOver(numbers || look == kCells);
        for (const Readout& p : readouts)
            p.Draw(device, numbers);
    }
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
}
