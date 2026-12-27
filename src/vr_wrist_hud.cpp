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
    // c.z = mode, c.y = place for the flicker's lines, in kUnit game units, b.w = opacity.
    //  1 digit   a.xy = uv (texture: r = its glow, a = its shape); b = colour, opacity
    //  2 icon    a.xy = uv (its shape in the alpha); b = colour, opacity
    //  3 arc     a.xy = place, 1 = its oval; a.zw = the oval's half axes, units; b.x = how much of it is lit, from the bottom;
    //            b.y > 0: in so many plates, and paler; b.z > 0: red, so bright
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
    float4 o;
    // Gradients: outside the branches.
    float edge = Oval(i.a.xy, max(i.a.zw, 0.01)), px = clamp(fwidth(edge), 1e-4, 0.2);
    float4 tx = tex2D(gTex, i.a.xy);
    if (mode < 2.5)
    {
        o = float4(i.b.rgb * tx.a, tx.a);
        if (mode < 1.5)
            o += float4(i.b.rgb * tx.r * (1.0 - tx.a) * 0.6, (1.0 - tx.a) * tx.r * 0.3);
    }
    else
    {
        // A bracket at either end of x. Lit from the bottom: `gauge` of an arc that goes from -1 to 1.
        float turn = atan2(i.a.y, abs(i.a.x)) / 0.95, tw = 0.02;
        float arc = 1.0 - smoothstep(1.0 - tw, 1.0, abs(turn)), on = step(0.001, i.b.x);
        float lit = saturate((i.b.x * 2.0 - 1.0 - turn) / tw + 0.5) * on;
        float plated = step(0.5, i.b.y), red = step(0.001, i.b.z), empty = red * (1.0 - on);   // all of it unlit, so brighter
        float3 ink = lerp(lerp(gBase.rgb, gHot.rgb, lerp(0.2, 0.65, plated)), float3(1.0, 0.2, 0.13) * i.b.z, red);
        // Plates: five of armor, one for each round of the reserve the player can carry (user 2026-12-27). In one row: the
        // more, the thinner. Finer than the eye's pixels they run together to an even band.
        float p = (turn + 1.0) * 0.5 * i.b.y, fw = fwidth(p), pw = clamp(fw, 1e-4, 0.38);
        float plate = lerp(1.0 - smoothstep(0.42 - pw, 0.42 + pw, abs(frac(p) - 0.5)), 0.8, saturate(fw * 2.0 - 1.0));
        plate = lerp(1.0, plate, plated);
        float wide = lerp(0.045, 0.06, plated);
        float band = (1.0 - smoothstep(wide, wide + px, abs(edge))) * plate;
        o = float4(ink * (band * lerp(0.2 + 0.35 * empty, 1.0, lit) + exp(-abs(edge) * 14.0) * 0.16 * lit * plate), band * lerp(0.45, 0.85, lit));
        // A thin line outside goes with it (lit all along it read as full) and has its plates.
        float thin = (1.0 - smoothstep(0.012, 0.012 + px, abs(edge - 0.13))) * plate * lerp(0.3, 1.0, lit);
        o += float4(ink * thin * 0.45, max(thin * 0.35 - o.a, 0.0));
        o *= arc;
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

    constexpr float kUnit = 2.f;      // what the shaders call 1, game units
    constexpr float kSize = 0.72f;    // smaller than first made, close round the glove (user 2026-12-25 to -28)

    struct Colour { float r, g, b; };
    constexpr Colour kRed{ 1.f, 0.2f, 0.13f };
    constexpr float kDimZero = 0.25f;   // a leading zero's strength

    // The readout lies on the end of the arm, upright, between two brackets on the wrist: health and armor, the magazine and the
    // reserve. Row "Wrist HUD look" (VrWristHudLook): 0 both alike, 1 armor / the reserve in plates (user 2026-12-28, instead of
    // an oval, a double arc and numbers only).
    // Blue Shift has no brackets: they cut into the guard's sleeves (user 2026-12-26).
    bool Arcs() { return !bmvr::IsBlueShift(); }
    bool Plated() { return bmvr::g_VrWristHudLook > 0.5f; }
    // Size of the readout's diagonal, in half thicknesses of the arm. Blue Shift: the guard's cuff leaves less room than the
    // glove, at 2.5 "150" on the gun hand ran into it (seen headless).
    float Room() { return kSize * (Arcs() ? 2.2f : 2.05f); }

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
        // Capitals `cap` high. zeros > 0: a field of so many places, the ones in front of the number dim zeros
        // (row "Leading zeros", as in the HUD on the hands).
        void Number(float x, float y, float cap, int value, const Colour& c, int zeros = 0)
        {
            char s[12];
            const int n = std::snprintf(s, sizeof(s), "%0*d", (std::max)(zeros, 1), (std::max)(value, 0));
            const int pad = n - Places(value);
            const float px = cap / kCapPx, step = Advance(cap), qw = kCellW * px, qh = kCellH * px;
            for (int i = 0; i < n; ++i)
            {
                const int d = s[i] - '0';
                Add(digits, x + step * (i + 0.5f) - qw * 0.5f, y + cap * 0.5f - qh * 0.5f, qw, qh, d * 0.1f, 0.f, (d + 1) * 0.1f, 1.f, 0.f,
                    { c.r, c.g, c.b, i < pad ? alpha * kDimZero : alpha }, 1.f);
            }
        }
        // A number and its icon behind it, as in the flat HUD, in the middle.
        void Line(IDirect3DTexture9* tex, float y, float cap, int value, const Colour& c, int zeros = 0)
        {
            const float gap = cap * 0.22f, wide = (std::max)(Places(value), zeros) * Advance(cap), x = (w - cap - gap - wide) * 0.5f;
            Number(x, y, cap, value, c, zeros);
            Picture(tex, x + wide + gap, y, cap, c);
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
    // moved with the head), or with the row "Wrist HUD numbers stay level" off the wrist's (user 2026-12-26). A hand that points straight up or down has none: there it goes on as it was.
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
        if (!bmvr::g_VrWristHudLevel)
        {
            g_Up[role] = at.thumb;   // as the arcs lie
            return;
        }
        const float steep = std::sqrt((std::max)(1.f - at.out.z * at.out.z, 0.f)), t = std::clamp((steep - 0.1f) / 0.25f, 0.f, 1.f);
        const Vector was = OnEnd(g_Up[role], at), world = OnEnd(Vector(0.f, 0.f, 1.f), at);
        g_Up[role] = OnEnd(was * (1.f - t) + world * t, at);
    }

    constexpr float kMargin = 1.1f;   // round the arm, a little wider than the glove
    // The oval the brackets lie on: x to the inner one's middle, half axes a, b (units).
    struct ArcOval { Vector x, y; float a, b; };
    ArcOval OvalOf(int role, const VrDrawnWrist& at)
    {
        const float halfPalm = kSize * (at.halfPalm * kMargin + 0.05f * at.hand), halfThumb = kSize * (at.halfThumb * kMargin + 0.05f * at.hand);
        ArcOval o{ at.palm, at.thumb, halfPalm, halfThumb };
        // Row "Wrist HUD arcs stay level" (user 2026-12-28): upright with the numbers, the inner one toward the other hand.
        // The oval keeps its shape: fitted to the arm at every twist it seemed to morph (user 2026-12-28).
        if (bmvr::g_VrWristHudLevel && bmvr::g_VrWristHudArcsLevel)
        {
            o.y = OnEnd(g_Up[role], at);
            o.x = CrossProduct(o.y, at.out) * ((role == 1) != bmvr::g_LeftHanded ? -1.f : 1.f);
        }
        // Row "Wrist HUD: round arcs" (user 2026-12-28): a circle that keeps clear of the arm's wider side,
        // or with the row "Wrist HUD: tighter round arcs" goes by its narrower one, over the glove's edge (the numbers still fit in it).
        if (bmvr::g_VrWristHudRound)
            o.a = o.b = bmvr::g_VrWristHudSnug ? (std::min)(halfPalm, halfThumb) : (std::max)(halfPalm, halfThumb);
        return o;
    }

    // Wrists side by side (a pistol in both hands): the arc of each that faces the other one goes, the outer two hold both
    // (user 2026-12-25). An arc left alone shows health / the magazine (AtWrist).
    struct ArcSides
    {
        float seen[2] = { 1.f, 1.f };   // the outer one (at the back of the hand), the inner one (at the palm)
        int facing = 1;
    } g_Sides[2];
    void StepSides(const VrDrawnWrist& off, const VrDrawnWrist& gun, bool both, float dt)
    {
        constexpr float kNear = 1.5f, kGone = 0.5f, kFadeSec = 0.08f;   // units between the two where it begins, and where it is gone
        const ArcOval at[2] = { OvalOf(0, off), OvalOf(1, gun) };
        Vector way = both ? gun.centre - off.centre : Vector(0.f, 0.f, 0.f);
        const float apart = VectorNormalize(way);
        float room = apart;
        for (int i = 0; both && i < 2; ++i)
        {
            const float p = way.Dot(at[i].x) * at[i].a, t = way.Dot(at[i].y) * at[i].b;
            room -= std::sqrt(p * p + t * t);
        }
        const float gone = both && apart > 0.01f ? std::clamp((kNear - room) / (kNear - kGone), 0.f, 1.f) : 0.f;
        const float ease = 1.f - std::exp(-std::clamp(dt, 0.f, 0.1f) / kFadeSec);
        for (int i = 0; i < 2; ++i)
        {
            ArcSides& s = g_Sides[i];
            if (both)
                if (const float to = way.Dot(at[i].x) * (i ? -1.f : 1.f); std::fabs(to) > 0.12f)   // neither: as it was
                    s.facing = to > 0.f ? 1 : 0;
            for (int k = 0; k < 2; ++k)
                s.seen[k] += ((k == s.facing ? 1.f - gone : 1.f) - s.seen[k]) * ease;
        }
    }

    // One bracket. level: 0..1, < 0 = nothing to show; red: how bright, 0 = in the HUD's colour; plates: 0 = in one piece.
    struct Gauge { float level = -1.f, red = 0.f; int plates = 0; };

    // The readout at the end of a wrist, with room for w x h, and the brackets round it. All of it lies on the end of the arm
    // and goes with it; the numbers do not turn with a twist. gauges: the outer one, at the back of the hand,
    // and the inner one; first: the one that takes the other's place when it has nothing to show or its bracket is gone.
    Readout AtWrist(int role, const VR::EyeProjection& ep, const Vector& head, const VrDrawnWrist& at, float w, float h,
        const Gauge (&gauges)[2], int first)
    {
        const Vector end = at.centre + at.out * (0.045f * at.hand);   // closer, the uneven cut comes through
        const float scale = Room() * at.halfPalm / std::sqrt(w * w + h * h);
        Vector face = head - end;
        VectorNormalize(face);
        const Vector up = OnEnd(g_Up[role], at), right = CrossProduct(up, at.out), mid = end + at.out * (0.02f * at.hand);
        Readout r{ ep, mid, right, up, w, h, scale, 1.f, {}, {}, {} };
        const ArcSides& sides = g_Sides[role];
        const ArcOval oval = OvalOf(role, at);
        // The numbers fit between them at any twist.
        for (int side = 0; Arcs() && side < 2; ++side)
        {
            const Gauge& g = gauges[side != first && (gauges[side].level < 0.f || sides.seen[first] <= 0.5f) ? first : side];
            constexpr float kEdge = 1.4f;
            for (const int k : { 0, 1, 2, 2, 1, 3 })
            {
                const float u = (k & 1) ? (side ? kEdge : 0.f) : (side ? 0.f : -kEdge), v = k < 2 ? kEdge : -kEdge;
                const Vector d = end + oval.x * (u * oval.a) + oval.y * (v * oval.b) - ep.eye;
                r.plain.push_back({ d.Dot(ep.right), d.Dot(ep.up), d.Dot(ep.fwd), { u, v, oval.a, oval.b },
                    { g.level, static_cast<float>(g.plates), g.red, sides.seen[side] }, { 0.f, v * oval.b / kUnit, 3.f, 0.f } });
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

    const int noZeros = static_cast<int>(bmvr::g_HudLeadingZeros + 0.5f), healthZeros = noZeros < 2 ? 3 : 0;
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
        const float h = kBig + (showArmor ? kGap + kSmall : 0.f) + (showAir ? kGap + kSmall : 0.f) + (hurts ? kGap + kIcon : 0.f);
        // Low health pulses with the heart, and with it armor that has run out: steady beside it that drew the eye first. What
        // else is red stays as it is (user 2026-12-28).
        const float glow = low ? HeartGlow() : 1.f;
        const Colour beating{ kRed.r * glow, kRed.g * glow, kRed.b * glow };
        const Gauge gauges[2] = { { health * 0.01f, low ? glow : 0.f, 0 },
            { showArmor ? (std::min)(armor * 0.01f, 1.f) : -1.f, armor == 0 ? glow : 0.f, Plated() ? 5 : 0 } };
        Readout p = AtWrist(0, ep, head, off, w, h, gauges, 0);
        p.Line(bmvr::AcquireHudIcon(device, "hud_health_overlay.vtf"), 0.f, kBig, health,
            low ? beating : bright, healthZeros);
        float y = kBig + kGap;
        if (showArmor)
        {
            p.Line(bmvr::AcquireHudIcon(device, "hud_hev_overlay.vtf"), y, kSmall, armor, armor == 0 ? beating : dim, healthZeros);
            y += kSmall + kGap;
        }
        if (showAir)
        {
            p.Line(bmvr::AcquireHudIcon(device, "damage_drown.vtf"), y, kSmall, air, air <= 25 ? kRed : bright, healthZeros);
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
        const float w = 3.f * Readout::Advance(kBig), h = kBig + lines * (kGap + kSmall);
        // The magazine; guns without one: all of it.
        const int kind = MagReloadWeaponKind(), full = showClip && kind != MagReload::kWeaponNone ? MagReload::Def(kind).maxClip : 0;
        float gauge = full > 0 ? static_cast<float>(clip) / full : first > 0 ? 1.f : 0.f;
        // The reserve, of what the player can carry of it. Guns without a magazine have only that.
        const int most = m_AmmoMost.load(std::memory_order_relaxed);
        float spare = showReserve && most > 0 ? (std::min)(static_cast<float>(reserve) / most, 1.f) : -1.f;
        if (!showClip && spare >= 0.f)
        {
            gauge = spare;
            spare = -1.f;
        }
        const int zeros = noZeros < 1 ? bmvr::AmmoHudDigits(model.c_str()) : 0;
        // The reserve on the outside, at the back of the hand, the magazine at the palm (user 2026-12-28).
        const Gauge gauges[2] = { { spare, spare == 0.f ? 1.f : 0.f, Plated() ? most : 0 }, { gauge, first == 0 ? 1.f : 0.f, 0 } };
        Readout p = AtWrist(1, ep, head, gun, w, h, gauges, 1);
        // What has run out is red, all over the HUD (user 2026-12-27).
        p.Number((w - (std::max)(Readout::Places(first), zeros) * Readout::Advance(kBig)) * 0.5f, 0.f, kBig, first, first == 0 ? kRed : bright, zeros);
        float y = kBig + kGap;
        if (both)
        {
            p.Line(icon, y, kSmall, reserve, reserve == 0 ? kRed : dim, zeros);
            y += kSmall + kGap;
        }
        if (showSecond && (showClip || showReserve))
            p.Line(bmvr::AcquireHudIcon(device, bmvr::SecondaryAmmoIconVtf(model.c_str(), nullptr)), y, kSmall, secondary, secondary == 0 ? kRed : dim);
        readouts.push_back(std::move(p));
    }

    float proj[4];
    ep.ShaderScale(proj);
    holo::SetGlowState(device);
    g_WristShaders.Bind(device);
    device->SetVertexShaderConstantF(0, proj, 1);
    s_tape.Set(device);
    // Hidden by the gun and the world, as the glove is, but a little less: the arm's end is round (the gun hand's most) and
    // came through the arcs and the lower lines, so what is up to kOver nearer (2 to 3 cm at arm's length) does not hide them.
    const bool tested = sceneDepth && zFar > zNear && SUCCEEDED(device->SetDepthStencilSurface(sceneDepth));
    if (tested)
    {
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        constexpr float kOver = 0.05f;
        const float a = zFar / (zFar - zNear), depth[4] = { a, -a * zNear * (1.f + kOver), 0.f, 0.f };
        device->SetVertexShaderConstantF(1, depth, 1);
    }
    device->SetFVF(holo::kQuadFvf);
    for (const bool numbers : { false, true })
        for (const Readout& p : readouts)
            p.Draw(device, numbers);
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
}
