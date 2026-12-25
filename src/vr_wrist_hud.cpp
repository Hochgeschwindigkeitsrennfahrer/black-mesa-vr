#include "vr_wrist_hud.h"

#include "vr.h"
#include "bmvr_flags.h"
#include "vr_gdi_canvas.h"
#include "vr_hands.h"
#include "vr_holo_look.h"
#include "vr_hud_icons.h"
#include "vr_mag_reload.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace holo = bmvr::holo;

namespace
{
    // c.z = mode, c.y = place for the flicker's lines, in kUnit game units:
    //  0 the disc   a.xy = place, 1 = its ring; b.xy = how full the gauges are 0..1 (left and right half, b.z > 0.5: x once
    //               round from the top), b.z = 0, 1, or 2: left one red; b.w = opacity
    //  3 a thin ring behind it   a.xy = place, b.w = opacity
    //  1 digit   a.xy = uv (texture: r = its glow, a = its shape); b = colour, opacity
    //  2 icon    a.xy = uv (its shape in the alpha); b = colour, opacity
    const char kWristPs[] = R"HLSL(
sampler2D gTex : register(s0);
struct PS_IN { float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
float4 main(PS_IN i) : COLOR0
{
    float mode = i.c.z;
    float4 o;
    if (mode > 0.5 && mode < 2.5)
    {
        float4 tx = tex2D(gTex, i.a.xy);
        o = float4(i.b.rgb * tx.a, tx.a);
        if (mode < 1.5)
            o += float4(i.b.rgb * tx.r * (1.0 - tx.a) * 0.6, (1.0 - tx.a) * tx.r * 0.3);
    }
    else
    {
        float r = length(i.a.xy), px = max(fwidth(r), 1e-4);
        float ring = 1.0 - smoothstep(0.006, 0.006 + px, abs(r - 1.0));
        float halo = exp(-abs(r - 1.0) * 16.0);
        if (mode > 2.5)
            o = float4(gBase.rgb * (ring * 0.9 + halo * 0.12), 0.0);
        else
        {
            // Smoked glass, clear towards its edge; its ring; a soft light in the upper half; the gauges inside the ring.
            float glass = 1.0 - smoothstep(0.86, 1.0, r);
            float shine = saturate(1.0 - length(i.a.xy - float2(0.0, 0.55)) * 1.1);
            float3 c = gBase.rgb * (ring * 0.75 + halo * 0.16 + shine * shine * 0.10 * glass);
            float2 q = abs(i.b.z - 1.0) < 0.5 ? float2(frac(atan2(i.a.x, i.a.y) / 6.2831853 + 1.0), i.b.x)
                : float2((atan2(abs(i.a.x), -i.a.y) / 3.1415927 - 0.14) / 0.72, i.a.x < 0.0 ? i.b.x : i.b.y);
            float band = 1.0 - smoothstep(0.022, 0.022 + px, abs(r - 0.9));
            float w = px / (abs(i.b.z - 1.0) < 0.5 ? 6.2831853 * 0.9 : 3.1415927 * 0.72 * 0.9);
            float inside = saturate(q.x / w + 0.5) * saturate((1.0 - q.x) / w + 0.5);
            float lit = saturate((q.y - q.x) / w + 0.5) * step(0.001, q.y);
            float3 col = i.b.z > 1.5 && i.a.x < 0.0 ? float3(1.0, 0.2, 0.13) : lerp(gBase.rgb, gHot.rgb, 0.35);
            c += col * band * inside * lerp(0.14, 1.0, lit);
            o = float4(c, max(0.62 * glass, band * inside * lit * 0.8));
        }
    }
    o.rgb *= Level(i.c.y);
    return o * i.b.w;
}
)HLSL";
    holo::ShaderPair g_WristShaders("Wrist HUD hologram", "the HUD stays on top of the hand", holo::kQuadVs, kWristPs);

    // "0123456789" in one row, each in a cell with room for its glow (render thread).
    constexpr int kFontPx = 64, kCellW = 64, kCellH = 88, kGlow = 4;
    constexpr float kCapPx = 0.7f * kFontPx;
    struct Digits
    {
        IDirect3DDevice9* device = nullptr;
        IDirect3DTexture9* gpu = nullptr;
        float advance = 0.f;   // px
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
        c.face = holo::kFont;
        c.fill(0, 0, c.w, c.h, RGB(0, 0, 0));
        for (int d = 0; d < 10; ++d)
        {
            const char s[2] = { static_cast<char>('0' + d), 0 };
            c.text(s, d * kCellW, 0, (d + 1) * kCellW, kCellH, RGB(255, 255, 255), kFontPx, true, DT_CENTER);
        }
        g_Digits.advance = static_cast<float>(c.textWidth("0", kFontPx, true));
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
        static float Advance(float cap) { return g_Digits.advance / kCapPx * cap; }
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
        void Draw(IDirect3DDevice9* device) const
        {
            auto draw = [&](IDirect3DTexture9* tex, const holo::QuadVert* v, size_t n) {
                if (!n)
                    return;
                device->SetTexture(0, tex);
                device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(n / 3), v, sizeof(*v));
            };
            draw(nullptr, plain.data(), plain.size());
            draw(g_Digits.gpu, digits.data(), digits.size());
            for (const Icon& i : icons)
                draw(i.tex, i.v, 6);
            device->SetTexture(0, nullptr);
        }
    };

    // The disc off the end of a wrist, with room for w x h in it. It goes with the hand and leans a little to the eyes; `hint`
    // is up on it. gauges as in mode 0 of the shader.
    Readout Disc(const VR::EyeProjection& ep, const Vector& head, const VrDrawnWrist& at, const Vector& hint, float seconds, float w, float h,
        const float (&gauges)[3])
    {
        constexpr float kLean = 0.4f;   // rad at most
        const float radius = 0.35f * at.hand, gap = 0.3f * at.hand;
        const Vector mid = at.centre + at.out * gap;
        Vector eye = head - mid;
        VectorNormalize(eye);
        const float facing = eye.Dot(at.out), t = std::clamp(facing / 0.3f, 0.f, 1.f), alpha = t * t * (3.f - 2.f * t);
        Vector aside = eye - at.out * facing, face = at.out;
        if (VectorNormalize(aside) > 0.001f)
        {
            const float lean = (std::min)(0.6f * std::acos(std::clamp(facing, -1.f, 1.f)), kLean);
            face = at.out * std::cos(lean) + aside * std::sin(lean);
        }
        Vector up = hint - face * hint.Dot(face);
        VectorNormalize(up);
        const Vector right = CrossProduct(up, face);
        Readout r{ ep, mid + face * (0.05f * at.hand), right, up, w, h, 1.5f * radius / std::sqrt(w * w + h * h), alpha, {}, {}, {} };
        auto round = [&](const Vector& c, float size, const float (&b)[4], float mode) {
            constexpr float kHalo = 1.2f;
            for (const int k : { 0, 1, 2, 2, 1, 3 })
            {
                const float x = (k & 1) ? kHalo : -kHalo, y = k < 2 ? kHalo : -kHalo;
                const Vector l = right * (x * size) + up * (y * size), d = c + l - ep.eye;
                r.plain.push_back({ d.Dot(ep.right), d.Dot(ep.up), d.Dot(ep.fwd), { x, y, 0.f, 0.f }, { b[0], b[1], b[2], b[3] },
                    { x * size / kUnit, y * size / kUnit, mode, 0.f } });
            }
        };
        // Rings on their way from the arm to the disc.
        for (int i = 0; i < 3; ++i)
        {
            const float f = std::fmod(seconds * 0.22f + i / 3.f, 1.f);
            round(at.centre + at.out * (gap * f), radius * (0.62f + 0.36f * f), { 0.f, 0.f, 0.f, alpha * 0.45f * std::sin(3.1415927f * f) }, 3.f);
        }
        round(mid, radius, { gauges[0], gauges[1], gauges[2], alpha }, 0.f);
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
    const Colour bright = ink(0.35f, 1.15f), dim = ink(0.f, 0.75f);

    // Once per frame, the same for both eyes.
    static holo::Tape s_tape;
    const float now = OverlaySeconds();
    if (now != s_tape.t)
        s_tape.Step(now, false);

    std::vector<Readout> readouts;
    if (off.valid && health >= 0 && health <= 200)
    {
        healthDrawn = true;
        const int hazards = HudHazardsForDraw();
        int hurts = 0;
        for (const bmvr::HazardIcon& hz : bmvr::kHazardIcons)
            hurts += (hazards & hz.bit) ? 1 : 0;
        const bool showArmor = armor >= 0 && armor <= 200, showAir = air >= 0 && air <= 100, low = health <= bmvr::kHudLowHealth;
        constexpr float kBig = 0.62f, kSmall = 0.4f, kGap = 0.2f, kIcon = 0.42f;
        // Up: the palm under a gun, else between it and the thumb's side.
        const Vector up = WantsOffhandGloveWeaponGripCurl() ? off.palm : off.thumb + off.palm * 0.6f;
        const float hurtsW = hurts * kIcon + (hurts - 1) * 0.08f;
        // Room for three places, so that it does not change its size with the numbers.
        const float w = (std::max)(1.22f * kBig + 3.f * Readout::Advance(kBig), hurtsW);
        const float h = kBig + ((showArmor ? 1 : 0) + (showAir ? 1 : 0)) * (kGap + kSmall) + (hurts ? kGap + kIcon : 0.f);
        Readout p = Disc(ep, head, off, up, now, w, h, { health * 0.01f, showArmor ? armor * 0.01f : 0.f, low ? 2.f : 0.f });
        p.Line(bmvr::AcquireHudIcon(device, "hud_health_overlay.vtf"), 0.f, kBig, health, low ? kRed : bright);
        float y = kBig + kGap;
        if (showArmor)
        {
            p.Line(bmvr::AcquireHudIcon(device, "hud_hev_overlay.vtf"), y, kSmall, armor, dim);
            y += kSmall + kGap;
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

    const bool showClip = clip >= 0 && clip <= 999, showReserve = reserve >= 0 && reserve <= 999, showSecond = secondary >= 0 && secondary <= 999;
    if (gun.valid && WantsOffhandGloveWeaponGripCurl() && !GunOutOfSight() && (showClip || showReserve || showSecond))
    {
        ammoDrawn = true;
        std::string model;
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            model = m_LastViewmodelModel;
        }
        IDirect3DTexture9* icon = bmvr::AcquireHudIcon(device, bmvr::PrimaryAmmoIconVtf(model.c_str(), nullptr));
        constexpr float kBig = 0.8f, kSmall = 0.36f, kGap = 0.2f;
        const bool both = showClip && showReserve;
        const int first = showClip ? clip : showReserve ? reserve : secondary;
        const int lines = (both ? 1 : 0) + (showSecond && (showClip || showReserve) ? 1 : 0);
        const float w = 3.f * Readout::Advance(kBig), h = kBig + lines * (kGap + kSmall);
        // The magazine once round; guns without one: no gauge.
        const int kind = MagReloadWeaponKind(), full = showClip && kind != MagReload::kWeaponNone ? MagReload::Def(kind).maxClip : 0;
        Readout p = Disc(ep, head, gun, gun.thumb, now, w, h, { full > 0 ? (std::min)(static_cast<float>(clip) / full, 1.f) : 0.f, 0.f, 1.f });
        // Nothing left in the gun: red.
        p.Number((w - Readout::Places(first) * Readout::Advance(kBig)) * 0.5f, 0.f, kBig, first, first == 0 ? kRed : bright);
        float y = kBig + kGap;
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
    // Hidden by the gun and the world, as the glove is.
    if (sceneDepth && zFar > zNear && SUCCEEDED(device->SetDepthStencilSurface(sceneDepth)))
    {
        const float a = zFar / (zFar - zNear), depth[4] = { a, -a * zNear, 0.f, 0.f };
        device->SetVertexShaderConstantF(1, depth, 1);
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    }
    device->SetFVF(holo::kQuadFvf);
    for (const Readout& p : readouts)
        if (p.alpha > 0.01f)
            p.Draw(device);
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
}
