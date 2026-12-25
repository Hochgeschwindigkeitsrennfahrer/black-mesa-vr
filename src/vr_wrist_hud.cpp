#include "vr_wrist_hud.h"

#include "vr.h"
#include "bmvr_flags.h"
#include "vr_gdi_canvas.h"
#include "vr_hands.h"
#include "vr_holo_look.h"
#include "vr_hud_icons.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace holo = bmvr::holo;

namespace
{
    // c.z = mode, c.y = place for the flicker's lines, in kUnit game units:
    //  0 the wrist's end   a.x = 0 middle .. 1 outline; b.w = opacity
    //  1 digit   a.xy = uv (texture: r = its glow, a = its shape); b = colour, opacity
    //  2 icon    a.xy = uv (its shape in the alpha); b = colour, opacity
    const char kWristPs[] = R"HLSL(
sampler2D gTex : register(s0);
struct PS_IN { float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
float4 main(PS_IN i) : COLOR0
{
    float mode = i.c.z;
    float4 o;
    if (mode > 0.5)
    {
        float4 tx = tex2D(gTex, i.a.xy);
        o = float4(i.b.rgb * tx.a, tx.a);
        if (mode < 1.5)
            o += float4(i.b.rgb * tx.r * (1.0 - tx.a) * 0.6, (1.0 - tx.a) * tx.r * 0.3);
    }
    else
    {
        // Dark, with a thin lit line just inside the outline and its glow inwards.
        float r = i.a.x, px = max(fwidth(r), 1e-4);
        float rim = 1.0 - smoothstep(0.01, 0.01 + px, abs(r - 0.93));
        float glow = pow(saturate(r / 0.93), 6.0) * step(r, 0.93);
        o = float4(gBase.rgb * (rim * 0.8 + glow * 0.14 + 0.02), 0.82 * (1.0 - smoothstep(0.97, 1.0, r)));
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
        // Capitals `cap` high, right-aligned in `field` digits from x; the empty places as dim zeros.
        void Number(float x, float y, float cap, int value, int field, bool zeros, const Colour& c)
        {
            char s[12];
            const int n = std::snprintf(s, sizeof(s), "%d", (std::max)(value, 0));
            field = (std::max)(field, n);
            const float px = cap / kCapPx, step = Advance(cap), qw = kCellW * px, qh = kCellH * px;
            for (int i = 0; i < field; ++i)
            {
                const bool empty = i < field - n;
                if (empty && !zeros)
                    continue;
                const int d = empty ? 0 : s[i - (field - n)] - '0';
                Add(digits, x + step * (i + 0.5f) - qw * 0.5f, y + cap * 0.5f - qh * 0.5f, qw, qh, d * 0.1f, 0.f, (d + 1) * 0.1f, 1.f, 0.f,
                    { c.r, c.g, c.b, alpha * (empty ? 0.2f : 1.f) }, 1.f);
            }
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

    // A readout w x h in the end of a wrist, as large as fits, a little below its rim. It turns with the hand: `up` is fixed to it.
    Readout In(const VR::EyeProjection& ep, const Vector& head, const VrDrawnWrist& at, const Vector& hint, float w, float h)
    {
        Vector up = hint - at.out * hint.Dot(at.out);
        VectorNormalize(up);
        const Vector right = CrossProduct(up, at.out);
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
        for (int i = 0; i < at.edges; ++i)
            for (int a = 0; a < 2; ++a)
            {
                const float d = (at.rim[i][0] - at.centre).Dot(a ? up : right);
                lo[a] = (std::min)(lo[a], d);
                hi[a] = (std::max)(hi[a], d);
            }
        const Vector mid = at.centre + right * (0.5f * (lo[0] + hi[0])) + up * (0.5f * (lo[1] + hi[1]));
        const float fw = w / (std::max)(hi[0] - lo[0], 0.1f), fh = h / (std::max)(hi[1] - lo[1], 0.1f);
        Vector eye = head - at.centre;
        VectorNormalize(eye);
        const float t = std::clamp((eye.Dot(at.out) - 0.1f) / 0.25f, 0.f, 1.f), alpha = t * t * (3.f - 2.f * t);
        Readout r{ ep, mid - at.out * 0.12f, right, up, w, h, 0.86f / std::sqrt(fw * fw + fh * fh), alpha, {}, {}, {} };
        auto add = [&](const Vector& p, float edge) {
            const Vector d = p - ep.eye, l = p - mid;
            r.plain.push_back({ d.Dot(ep.right), d.Dot(ep.up), d.Dot(ep.fwd), { edge, 0.f, 0.f, 0.f }, { 0.f, 0.f, 0.f, alpha },
                { l.Dot(right) / kUnit, l.Dot(up) / kUnit, 0.f, 0.f } });
        };
        for (int i = 0; i < at.edges; ++i)
        {
            add(at.rim[i][0], 1.f);
            add(at.rim[i][1], 1.f);
            add(at.centre, 0.f);
        }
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
    const int zeros = static_cast<int>(bmvr::g_HudLeadingZeros + 0.5f);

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
        struct Row { int value; const char* icon; bool low; };
        Row rows[3];
        int n = 0;
        rows[n++] = { health, "hud_health_overlay.vtf", health <= bmvr::kHudLowHealth };
        if (armor >= 0 && armor <= 200)
            rows[n++] = { armor, "hud_hev_overlay.vtf", false };
        if (air >= 0 && air <= 100)
            rows[n++] = { air, "damage_drown.vtf", air <= 25 };
        constexpr float kIcon = 0.5f, kRow = 0.62f, kCap = 0.46f, kGap = 0.12f;
        const float rowW = kIcon + kGap + 3.f * Readout::Advance(kCap);
        int hurts = 0;
        for (const bmvr::HazardIcon& hz : bmvr::kHazardIcons)
            hurts += (hazards & hz.bit) ? 1 : 0;
        const float hurtsW = hurts * kIcon + (hurts - 1) * kGap, w = (std::max)(rowW, hurtsW);
        // Up: the palm under a gun, else between it and the thumb's side.
        const Vector up = WantsOffhandGloveWeaponGripCurl() ? off.palm : off.thumb + off.palm * 0.6f;
        Readout p = In(ep, head, off, up, w, (n + (hurts ? 1 : 0)) * kRow - (kRow - kIcon));
        float y = 0.f;
        for (int i = 0; i < n; ++i, y += kRow)
        {
            const Colour& c = rows[i].low ? kRed : bright;
            const float x = (w - rowW) * 0.5f;
            p.Picture(bmvr::AcquireHudIcon(device, rows[i].icon), x, y, kIcon, c);
            p.Number(x + kIcon + kGap, y + (kIcon - kCap) * 0.5f, kCap, rows[i].value, 3, zeros < 2, c);
        }
        float x = (w - hurtsW) * 0.5f;
        for (const bmvr::HazardIcon& hz : bmvr::kHazardIcons)
            if (hazards & hz.bit)
            {
                p.Picture(bmvr::AcquireHudIcon(device, hz.vtf), x, y, kIcon, kRed, bmvr::HazardPulse());
                x += kIcon + kGap;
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
        const int field = bmvr::AmmoHudDigits(model.c_str());
        constexpr float kBig = 0.8f, kSmall = 0.4f, kGap = 0.1f, kRow = 0.52f;
        const int cells = (showClip && showReserve ? 1 : 0) + (showSecond ? 1 : 0);
        const float bigW = field * Readout::Advance(kBig), fieldW = field * Readout::Advance(kSmall), cellW = fieldW + kGap + kSmall;
        // The big number alone where its rounds stand below it anyway.
        const float upperW = bigW + (cells ? 0.f : kGap + kBig), w = (std::max)(upperW, cells ? cellW : 0.f);
        Readout p = In(ep, head, gun, gun.thumb, w, kBig + (cells ? 0.06f + cells * kRow : 0.f));
        const int first = showClip ? clip : reserve;
        if (showClip || showReserve)
        {
            // Nothing left in the gun: red.
            const Colour& c = first == 0 ? kRed : bright;
            const float x = (w - upperW) * 0.5f;
            p.Number(x, 0.f, kBig, first, field, zeros < 1, c);
            if (!cells)
                p.Picture(icon, x + bigW + kGap, 0.f, kBig, c);
        }
        const float x = (w - cellW) * 0.5f;
        float y = kBig + 0.18f;
        auto lesser = [&](int value, bool pad, IDirect3DTexture9* tex) {
            p.Number(x, y, kSmall, value, field, pad, dim);
            p.Picture(tex, x + fieldW + kGap, y, kSmall, dim);
            y += kRow;
        };
        if (showClip && showReserve)
            lesser(reserve, zeros < 1, icon);
        if (showSecond)
            lesser(secondary, false, bmvr::AcquireHudIcon(device, bmvr::SecondaryAmmoIconVtf(model.c_str(), nullptr)));
        readouts.push_back(std::move(p));
    }

    float proj[4];
    ep.ShaderScale(proj);
    holo::SetGlowState(device);
    g_WristShaders.Bind(device);
    device->SetVertexShaderConstantF(0, proj, 1);
    s_tape.Set(device);
    // Hidden by the gun and the world, as the glove is; 2% nearer than it lies, so that the glove's own end does not hide it.
    if (sceneDepth && zFar > zNear && SUCCEEDED(device->SetDepthStencilSurface(sceneDepth)))
    {
        const float a = zFar / (zFar - zNear), depth[4] = { a, -a * zNear / 0.98f, 0.f, 0.f };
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
