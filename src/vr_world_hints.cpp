#include "vr_world_hints.h"

#include "vr.h"
#include "bmvr_flags.h"
#include "game.h"
#include "vr_controller_models.h"
#include "vr_gdi_canvas.h"
#include "vr_holo_look.h"
#include "vr_mag_reload.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace ctlmodel = bmvr::ctlmodel;
using WorldHints::Goal;

namespace
{
    // ---- Which hints were shown ----

    // Usage hints are remembered per playthrough, on disk (user 2026-11-30:
    // they came back every time the game was started again). VR\
    // hints_seen.txt (Blue Shift: hints_seen_bshift.txt): "hint <name>
    // <count>" and "sound <group>" lines; the campaign's first map clears it
    // (a new game). Names, not numbers, so new hints never shift old counts.
    constexpr int kHintCount = static_cast<int>(VR::UsageHint::Count);
    const char* const kUsageHintNames[] = {
        "ChargingHandle", "RackSlide", "Pump", "FlickClose", "TiltDump", "CarryThrow", "MountedFire",
        "GrabMag", "GrabShell", "GrabRocket", "GrabLoader", "EjectMag", "InsertMag", "GrenadeThrow",
        "DrawString", "BothHands",
    };
    static_assert(sizeof(kUsageHintNames) / sizeof(kUsageHintNames[0]) == kHintCount, "a name for every usage hint");
    struct HintMemory
    {
        bool loaded = false;
        bool blueShift = false;
        int shown[kHintCount]{};
        std::vector<std::string> sounded; // groups whose first hint already blipped
    };
    HintMemory g_HintMemory;

    std::string HintMemoryFile()
    {
        return bmvr::VrFilePath(bmvr::IsBlueShift() ? "hints_seen_bshift.txt" : "hints_seen.txt");
    }

    void SaveHintMemory()
    {
        FILE* f = nullptr;
        if (fopen_s(&f, HintMemoryFile().c_str(), "wb") != 0 || !f)
            return;
        std::fprintf(f, "# Black Mesa VR: usage hints shown this playthrough (a new game clears it).\n");
        for (int i = 0; i < kHintCount; ++i)
            if (g_HintMemory.shown[i] > 0)
                std::fprintf(f, "hint %s %d\n", kUsageHintNames[i], g_HintMemory.shown[i]);
        for (const std::string& g : g_HintMemory.sounded)
            std::fprintf(f, "sound %s\n", g.c_str());
        std::fclose(f);
    }

    void LoadHintMemory()
    {
        if (g_HintMemory.loaded && g_HintMemory.blueShift == bmvr::IsBlueShift())
            return;
        g_HintMemory = HintMemory{};
        g_HintMemory.loaded = true;
        g_HintMemory.blueShift = bmvr::IsBlueShift();
        FILE* f = nullptr;
        if (fopen_s(&f, HintMemoryFile().c_str(), "rb") != 0 || !f)
            return;
        char line[128];
        int hints = 0;
        while (std::fgets(line, sizeof(line), f))
        {
            char kind[16]{}, name[64]{};
            int count = 0;
            const int got = std::sscanf(line, "%15s %63s %d", kind, name, &count);
            if (got >= 3 && std::strcmp(kind, "hint") == 0)
            {
                for (int i = 0; i < kHintCount; ++i)
                    if (std::strcmp(name, kUsageHintNames[i]) == 0)
                    {
                        g_HintMemory.shown[i] = count;
                        ++hints;
                    }
            }
            else if (got >= 2 && std::strcmp(kind, "sound") == 0)
                g_HintMemory.sounded.emplace_back(name);
        }
        std::fclose(f);
        Game::logMsg("Usage hints: %d already shown this playthrough (%s)", hints, HintMemoryFile().c_str());
    }

    // ---- The hint that is up ----

    constexpr float kFadeOutSec = 0.25f;
    constexpr float kMinShowSec = 0.3f;       // no step counts as done before that (its state may be a tick behind)
    constexpr float kModelWaitSec = 1.f;      // for the controller models, else it comes up without them

    struct Live
    {
        bool on = false, done = false, test = false;
        VR::UsageHint id{};
        WorldHints::Frame f;
        int weapon = 0;                       // MagReload weapon it came up with
        float waited = 0.f, maxSec = 0.f;
        bool pressed = false;                 // GrenadeThrow: the trigger was held
        DWORD tickMs = 0;                     // last UpdateWorldHint
    };
    std::mutex g_LiveLock;
    Live g_Live;
    std::atomic<bool> g_LiveOn{ false };      // g_Live.on

    // The drawn gun's parts (bone code -> game thread).
    std::atomic<bool> g_GunPartWanted{ false };
    struct GunPart
    {
        std::atomic<float> at[3]{};
        std::atomic<DWORD> ms{ 0 };
    };
    GunPart g_GunParts[2];                    // bolt, magazine
    GunPart& PartOf(Goal g) { return g_GunParts[g == Goal::GunMag ? 1 : 0]; }

    float SecondsNow()
    {
        LARGE_INTEGER f{}, c{};
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&c);
        return f.QuadPart ? static_cast<float>(std::fmod(static_cast<double>(c.QuadPart) / f.QuadPart, 600.0)) : 0.f;
    }

    // ---- Shaders ----

    // The look is the weapon wheel's (vr_holo_look, user 2026-12-25): its dark glass, outline, colours, scanlines and
    // tape effects, on a panel with sharp corners, with glowing text and one straight line to the button. From
    // Half-Life: Alyx's hints: the times of the flicker (kPanelOn, kTextOn, kOff) and how the controller glows towards
    // its edges, both written anew here (allowed by the user 2026-12-25). None of Valve's code, shaders, textures,
    // fonts or other files are in the mod, and none may be copied in.
    // Coordinates in kUnit game units. c.z = mode:
    //  0 panel   a.xy = place on it; b = half width, half height, opacity, seconds since it came up
    //  1 text    a.xy = uv (texture: r = its glow, a = its letters), a.z = uv per unit; b as above; c.xy = place on the panel
    //  2 marks   the four corners of a square: a.xy = place; b = strength, half its side, -, -
    //  3 line    a = across, along 0..1, -, its length
    //  4 path    as 3, along = the way to go; b.x = strength
    //  5 light   a.xy = place; b = strength, radius, -, -
    const char kHintPs[] = R"HLSL(
sampler2D gTex : register(s0);
float4 gHint : register(c3);   // x = fade out 1..0, y = how much it is lit, as a wheel slot pointed at 0..1
struct PS_IN { float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };

float Box(float2 p, float2 h)
{
    float2 q = abs(p) - h;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
}

float4 main(PS_IN i) : COLOR0
{
    float t = gTime.x, open = gTime.z, hover = gHint.y;
    float mode = i.c.z;
    float3 base = gBase.rgb, hot = gHot.rgb;
    float3 ink = EdgeColour(hover, base, hot);
    float4 o;
    if (mode > 4.5)
    {
        float r = length(i.a.xy) / i.b.y;
        float k = exp(-r * r * 3.5) * (1.0 - smoothstep(0.8, 1.0, r)) * i.b.x * open;
        o = float4(hot * k * (0.8 + 0.2 * Pulse()), 0.0);
    }
    else if (mode > 2.5)
    {
        float x = abs(i.a.x);
        float px = max(fwidth(i.a.x), 1e-4);
        if (mode > 3.5)
        {
            // Chevrons walking the way the hand has to go, brighter towards the end.
            float s = (i.a.y * i.a.w + x * 0.8) / 0.34 - t * 1.1;
            float w = max(fwidth(s), 1e-4);
            float d = abs(frac(s) - 0.5);
            float on = 1.0 - smoothstep(0.15 - w, 0.15 + w, d);
            on = lerp(on, 0.3, saturate(w * 2.0 - 0.6));
            float strip = 1.0 - smoothstep(0.085 - px, 0.085 + px, x);
            float k = (0.35 + 0.65 * i.a.y) * i.b.x * saturate(i.a.y * 8.0) * saturate((1.0 - i.a.y) * 8.0) * saturate((open - i.a.y * 0.6) * 5.0);
            o = float4(ink * (on * strip + exp(-x * 14.0) * 0.16) * k, on * strip * 0.45 * k);
        }
        else
        {
            // A strand of light 1.5 mm wide, never thinner than a pixel.
            float k = saturate((open * 1.7 - i.a.y) * 10.0) * gTime.y;
            float core = Band(x, max(0.015, px * 0.65), px * 0.65);
            o = float4(ink * (core + exp(-x * 40.0) * 0.18) * k, core * 0.35 * k);
        }
    }
    else if (mode > 1.5)
    {
        float2 q = abs(i.a.xy);
        float d = max(q.x, q.y) - i.b.y;
        float px = max(fwidth(q.x) + fwidth(q.y), 1e-4) * 0.7;
        float hw = max(0.018, px * 0.7);
        float corner = saturate((min(q.x, q.y) - i.b.y * 0.52) / px);
        float edge = Band(d, hw, px) * corner;
        float halo = exp(-abs(d) * 20.0) * 0.3 * smoothstep(0.35, 0.65, min(q.x, q.y) / i.b.y);
        o = float4(ink * (edge + halo) * gTime.y, edge * 0.5) * i.b.x;
    }
    else
    {
        float2 p = mode > 0.5 ? i.c.xy : i.a.xy;
        float shift = RowShift(p.y), bleed = Bleed(hover);
        if (mode > 0.5)
        {
            // Letters in the outline's colour, hotter in the middle, with a soft glow round them.
            float mid = 1.0 - saturate(length(p / i.b.xy) * 0.85);
            float2 uv = i.a.xy + float2(shift * i.a.z, 0.0);
            float4 tx = tex2D(gTex, uv);
            float aR = tex2D(gTex, uv + float2(bleed * i.a.z, 0.0)).a;
            float aB = tex2D(gTex, uv - float2(bleed * i.a.z, 0.0)).a;
            float3 c = saturate(lerp(base, hot, 0.15 + 0.35 * mid) * 1.25) * tx.a;
            c += base * tx.r * (1.0 - tx.a) * (0.8 + 0.25 * Pulse());
            c += float3(1.0, 0.18, 0.06) * max(aR - tx.a, 0.0) * 0.4;
            c += float3(0.12, 0.55, 1.0) * max(aB - tx.a, 0.0) * 0.4;
            o = float4(c, tx.a + (1.0 - tx.a) * tx.r * 0.3);
        }
        else
        {
            float2 at = p + float2(shift, 0.0), side = float2(bleed, 0.0);
            float sweepY = (frac(i.b.w * 0.85) * 2.4 - 1.2) * i.b.y * 1.5;
            o = Glass(Box(at, i.b.xy), Box(at + side, i.b.xy), Box(at - side, i.b.xy), at.y - sweepY, hover, i.b.w, base, hot);
        }
        o.rgb *= Level(p.y);
        o *= i.b.z;
    }
    return o * gHint.x;
}
)HLSL";

    // The controller: bright where its surface turns away, nearly clear where it faces the eye.
    const char kControllerVs[] = R"HLSL(
float4 gProj : register(c0);
float4 gRow[3] : register(c1);   // grip space (m) -> eye space (right, up, forward)
float4 gDepth : register(c4);    // x, y = nearest / furthest it can be
struct VS_IN { float3 pos : POSITION0; float3 n : NORMAL0; };
struct VS_OUT { float4 pos : POSITION0; float3 n : TEXCOORD0; float3 v : TEXCOORD1; float3 g : TEXCOORD2; };
VS_OUT main(VS_IN i)
{
    VS_OUT o;
    float4 p = float4(i.pos, 1.0);
    float3 e = float3(dot(gRow[0], p), dot(gRow[1], p), dot(gRow[2], p));
    o.pos = float4(e.x * gProj.x + gProj.z * e.z, e.y * gProj.y + gProj.w * e.z,
        (e.z - gDepth.x) * gDepth.y / (gDepth.y - gDepth.x), e.z);
    o.n = float3(dot(gRow[0].xyz, i.n), dot(gRow[1].xyz, i.n), dot(gRow[2].xyz, i.n));
    o.v = e;
    o.g = i.pos;
    return o;
}
)HLSL";
    const char kControllerPs[] = R"HLSL(
float4 gPart : register(c3);   // x = lit 0 / 1, y = strength, z = darkens what is behind 0 / 1
struct PS_IN { float3 n : TEXCOORD0; float3 v : TEXCOORD1; float3 g : TEXCOORD2; };
float4 main(PS_IN i) : COLOR0
{
    float facing = saturate(abs(dot(normalize(i.n), normalize(i.v))));
    float rim = 1.0 - facing;
    // Dark glass that lights up towards its edges, like a slot of the wheel.
    float glow = 0.59 * rim + 0.5 * pow(rim, 6.0);
    float3 c = lerp(EdgeColour(0.0, gBase.rgb, gHot.rgb), gHot.rgb, 0.4 * pow(rim, 6.0)) * pow(max(glow * min(glow, 1.0), 1e-6), 0.6);
    float dark = max(1.0 - pow(1.0 - min(glow, 1.0), 1.36), 0.4);
    // The button to press: the white of the wheel's cursor, breathing with the rest.
    c = lerp(c, lerp(gHot.rgb, 1.0, 0.65) * (0.75 + 0.25 * Pulse()) * (0.8 + 0.2 * facing), gPart.x);
    dark = lerp(dark, 0.95, gPart.x);
    c *= Level(i.g.z * 20.0);   // m -> about slot radii, as the panel's
    return float4(c, dark * gPart.z) * gPart.y * gTime.z;
}
)HLSL";

    bmvr::holo::ShaderPair g_HintShaders("Usage hint hologram", "usage hints are plain messages",
        bmvr::holo::kQuadVs, kHintPs);
    bmvr::holo::ShaderPair g_ControllerShaders("Controller hologram", "usage hints come without the controller",
        kControllerVs, kControllerPs);

    // ---- Text and controller meshes on the GPU (render thread) ----

    constexpr float kUnit = 2.f;                       // what the shaders call 1, game units (5 cm)
    constexpr const char* kFont = "Bahnschrift";       // Windows' DIN
    constexpr int kTextPx = 48, kLinePx = 56, kDetailPx = 32, kDetailLinePx = 38, kDetailGapPx = 8, kGlowPx = 20, kWrapPx = 780;
    constexpr float kUnitsPerPx = 0.0185f;             // capitals 0.6 units high: about 1.7 deg at arm's length

    constexpr float kLit = 0.35f;                      // between a wheel slot at rest and the one pointed at

    struct TextTexture
    {
        const int scale;                   // pixels per px of the sizes above
        IDirect3DDevice9* device = nullptr;
        IDirect3DTexture9* gpu = nullptr;
        char text[64]{}, detail[64]{};
        int w = 0, h = 0;
        bool failed = false;

        void Release()
        {
            if (gpu)
                gpu->Release();
            gpu = nullptr;
            device = nullptr;
        }
    };
    TextTexture g_Text{ 1 }, g_LoadingText{ 2 };

    // One line, or the two most even ones when it is wider than maxW. After a comma is a good place.
    std::vector<std::string> Lines(bmvr::Canvas& c, const char* text, int px, int maxW)
    {
        const std::string s = text;
        if (s.empty() || c.textWidth(text, px, true) <= maxW)
            return s.empty() ? std::vector<std::string>{} : std::vector<std::string>{ s };
        std::vector<std::string> best{ s };
        float bestW = 1e9f;
        for (size_t at = s.find(' '); at != std::string::npos; at = s.find(' ', at + 1))
        {
            const std::string a = s.substr(0, at), b = s.substr(at + 1);
            float w = static_cast<float>((std::max)(c.textWidth(a.c_str(), px, true), c.textWidth(b.c_str(), px, true)));
            if (at > 0 && s[at - 1] == ',')
                w *= 0.75f;
            if (w < bestW)
            {
                bestW = w;
                best = { a, b };
            }
        }
        return best;
    }

    // The letters' alpha, blurred, as red: the glow round them.
    void GlowInRed(bmvr::Canvas& c, int r)
    {
        std::vector<float> a(static_cast<size_t>(c.w) * c.h), b(a.size());
        for (size_t i = 0; i < a.size(); ++i)
            a[i] = static_cast<float>(c.px[i] >> 24);
        auto blur = [r](const std::vector<float>& from, std::vector<float>& to, int n, int lines, int step, int lineStep) {
            for (int l = 0; l < lines; ++l)
            {
                float sum = 0.f;
                for (int i = -r; i < n; ++i)
                {
                    if (i + r < n)
                        sum += from[static_cast<size_t>(l) * lineStep + static_cast<size_t>(i + r) * step];
                    if (i - r - 1 >= 0)
                        sum -= from[static_cast<size_t>(l) * lineStep + static_cast<size_t>(i - r - 1) * step];
                    if (i >= 0)
                        to[static_cast<size_t>(l) * lineStep + static_cast<size_t>(i) * step] = sum / (2 * r + 1);
                }
            }
        };
        for (int pass = 0; pass < 2; ++pass)
        {
            blur(a, b, c.w, c.h, 1, c.w);
            blur(b, a, c.h, c.w, c.w, 1);
        }
        for (size_t i = 0; i < a.size(); ++i)
            c.px[i] = (c.px[i] & 0xFF00FFFFu) | (static_cast<uint32_t>(std::clamp(a[i] * 1.6f, 0.f, 255.f)) << 16);
    }

    bool TextFor(IDirect3DDevice9* device, TextTexture& t, const char* text, const char* detailText)
    {
        if (t.device == device && (t.gpu || t.failed) && std::strcmp(t.text, text) == 0 && std::strcmp(t.detail, detailText) == 0)
            return t.gpu != nullptr;
        if (t.device == device)
            t.Release();
        t.gpu = nullptr;
        t.device = device;
        t.failed = true;
        strncpy_s(t.text, text, _TRUNCATE);
        strncpy_s(t.detail, detailText, _TRUNCATE);
        const int textPx = kTextPx * t.scale, linePx = kLinePx * t.scale, detailPx = kDetailPx * t.scale,
            detailLinePx = kDetailLinePx * t.scale, glowPx = kGlowPx * t.scale;
        std::vector<std::string> main, detail;
        int w = 0;
        {
            bmvr::Canvas probe(16, 16);
            if (!probe.ok())
                return false;
            probe.face = kFont;
            main = Lines(probe, text, textPx, kWrapPx * t.scale);
            detail = Lines(probe, detailText, detailPx, kWrapPx * t.scale);
            for (const std::string& l : main)
                w = (std::max)(w, probe.textWidth(l.c_str(), textPx, true));
            for (const std::string& l : detail)
                w = (std::max)(w, probe.textWidth(l.c_str(), detailPx, true));
        }
        w = (w + 2 * glowPx + 3) & ~3;
        const int h = 2 * glowPx + static_cast<int>(main.size()) * linePx
            + (detail.empty() ? 0 : kDetailGapPx * t.scale + static_cast<int>(detail.size()) * detailLinePx);
        bmvr::Canvas c(w, h);
        if (!c.ok())
            return false;
        c.face = kFont;
        c.fill(0, 0, w, h, RGB(0, 0, 0));
        int y = glowPx;
        for (const std::string& l : main)
        {
            c.text(l.c_str(), 0, y, w, y + linePx, RGB(255, 255, 255), textPx, true, DT_CENTER);
            y += linePx;
        }
        y += kDetailGapPx * t.scale;
        for (const std::string& l : detail)
        {
            c.text(l.c_str(), 0, y, w, y + detailLinePx, RGB(255, 255, 255), detailPx, true, DT_CENTER);
            y += detailLinePx;
        }
        c.whiteOnClear();
        GlowInRed(c, glowPx / 3);
        IDirect3DTexture9* sys = nullptr;
        const bool ok = Upload(device, c, sys, t.gpu);
        if (sys)
            sys->Release();
        if (!ok && t.gpu)
        {
            t.gpu->Release();
            t.gpu = nullptr;
        }
        t.failed = !ok;
        t.w = w;
        t.h = h;
        return ok;
    }

    struct GpuMesh
    {
        IDirect3DDevice9* device = nullptr;
        int generation = -1;
        IDirect3DVertexBuffer9* vb = nullptr;
        IDirect3DIndexBuffer9* ib = nullptr;
        UINT verts = 0, indices = 0;
        void Release()
        {
            if (vb) vb->Release();
            if (ib) ib->Release();
            *this = GpuMesh{};
        }
    };
    GpuMesh g_Mesh[2];

    template <class Buffer>
    bool Fill(Buffer* b, const void* data, UINT bytes)
    {
        void* to = nullptr;
        if (!b || FAILED(b->Lock(0, bytes, &to, D3DLOCK_DISCARD)) || !to)
            return false;
        std::memcpy(to, data, bytes);
        b->Unlock();
        return true;
    }

    bool MeshFor(IDirect3DDevice9* device, int hand, const ctlmodel::HoloMesh& mesh, int generation)
    {
        GpuMesh& g = g_Mesh[hand];
        if (g.device == device && g.generation == generation)
            return g.vb && g.ib;
        if (g.device == device)
            g.Release();
        g = GpuMesh{};
        g.device = device;
        g.generation = generation;
        const UINT vBytes = static_cast<UINT>(mesh.verts.size() * sizeof(mesh.verts[0]));
        const UINT iBytes = static_cast<UINT>(mesh.indices.size() * sizeof(uint32_t));
        // DEFAULT + DYNAMIC as the gloves (VrHandRendererD3D9::EnsureMeshResources).
        constexpr DWORD kUse = D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
        const bool ok = vBytes && iBytes
            && SUCCEEDED(device->CreateVertexBuffer(vBytes, kUse, 0, D3DPOOL_DEFAULT, &g.vb, nullptr))
            && SUCCEEDED(device->CreateIndexBuffer(iBytes, kUse, D3DFMT_INDEX32, D3DPOOL_DEFAULT, &g.ib, nullptr))
            && Fill(g.vb, mesh.verts.data(), vBytes) && Fill(g.ib, mesh.indices.data(), iBytes);
        if (!ok)
        {
            g.Release();
            g.device = device;
            g.generation = generation;
            Game::logMsg("Usage hint hologram: no buffers for the %s controller", hand ? "right" : "left");
            return false;
        }
        g.verts = static_cast<UINT>(mesh.verts.size());
        g.indices = static_cast<UINT>(mesh.indices.size());
        return true;
    }

    // ---- Geometry ----

    Vector Unit(Vector v, const Vector& otherwise)
    {
        return VectorNormalize(v) > 1e-3f ? v : otherwise;
    }
    float Smooth(float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3.f - 2.f * x); }

    // How the panel and then its text come on, and how both go: Alyx's flicker (world_hint.css). Time 0..1, opacity.
    struct Key { float at, a; };
    constexpr Key kPanelOn[] = { { 0.1f, 0.f }, { 0.11f, 0.3f }, { 0.25f, 0.3f }, { 0.26f, 0.1f }, { 0.31f, 0.4f }, { 0.4f, 0.2f },
        { 0.51f, 0.5f }, { 0.64f, 0.f }, { 0.78f, 0.6f }, { 0.83f, 0.1f }, { 0.84f, 0.7f }, { 0.89f, 0.f }, { 0.94f, 0.6f }, { 1.f, 1.f } };
    constexpr Key kTextOn[] = { { 0.5f, 0.f }, { 0.51f, 0.3f }, { 0.56f, 0.f }, { 0.61f, 0.4f }, { 0.69f, 0.f }, { 0.71f, 0.5f },
        { 0.74f, 0.f }, { 0.78f, 0.6f }, { 0.83f, 0.1f }, { 0.84f, 0.7f }, { 0.89f, 0.f }, { 0.94f, 0.6f }, { 1.f, 1.f } };
    constexpr Key kOff[] = { { 0.1f, 1.f }, { 0.11f, 0.3f }, { 0.35f, 0.4f }, { 0.51f, 0.2f }, { 0.64f, 0.f } };
    template <size_t N>
    float Opacity(const Key (&k)[N], float t)
    {
        if (t <= k[0].at)
            return k[0].a;
        for (size_t i = 1; i < N; ++i)
            if (t < k[i].at)
                return k[i - 1].a + (k[i].a - k[i - 1].a) * (t - k[i - 1].at) / (k[i].at - k[i - 1].at);
        return k[N - 1].a;
    }

    // A place seen from the head: axes of a flat shape facing it.
    struct Facing
    {
        Vector right, up;
        Facing(const Vector& at, const Vector& head, const Vector& upHint)
        {
            const Vector d = Unit(at - head, Vector(1.f, 0.f, 0.f));
            right = Unit(CrossProduct(d, upHint), Vector(0.f, -1.f, 0.f));
            up = CrossProduct(right, d);
        }
    };

    // Quads in eye space for g_HintShaders.
    struct Builder
    {
        const VR::EyeProjection& ep;
        std::vector<bmvr::holo::QuadVert> v;
        explicit Builder(const VR::EyeProjection& e) : ep(e) { v.reserve(256); }

        bmvr::holo::QuadVert At(const Vector& world, float a0, float a1, float a2, float a3, const float* b, float cx, float cy, float mode) const
        {
            const Vector d = world - ep.eye;
            return { d.Dot(ep.right), d.Dot(ep.up), d.Dot(ep.fwd), { a0, a1, a2, a3 }, { b[0], b[1], b[2], b[3] }, { cx, cy, mode, 0.f } };
        }
        void Quad(const bmvr::holo::QuadVert (&c)[4])
        {
            for (const int k : { 0, 1, 2, 2, 1, 3 })
                v.push_back(c[k]);
        }
        // Flat shape of half size (hw, hh) units round `at`; its coordinates in `unit`s, or a texture's.
        void Flat(const Vector& at, const Facing& f, float hw, float hh, float unit, float mode, const float* b)
        {
            bmvr::holo::QuadVert c[4];
            for (int k = 0; k < 4; ++k)
            {
                const float x = (k & 1) ? 1.f : -1.f, y = k < 2 ? 1.f : -1.f;
                const Vector w = at + f.right * (x * hw) + f.up * (y * hh);
                const float px = x * hw / unit, py = y * hh / unit;
                c[k] = mode == 1.f ? At(w, x * 0.5f + 0.5f, 0.5f - y * 0.5f, unit / (2.f * hw), 0.f, b, px, py, mode)
                                   : At(w, px, py, 0.f, 0.f, b, px, py, mode);
            }
            Quad(c);
        }
        // Ribbon through n points, facing the head.
        void Ribbon(const Vector* p, int n, const Vector& head, float half, float unit, float mode, float strength)
        {
            float total = 0.f;
            for (int i = 1; i < n; ++i)
                total += (p[i] - p[i - 1]).Length();
            if (total < 0.05f)
                return;
            const float b[4] = { strength, 0.f, 0.f, 0.f };
            float along = 0.f;
            bmvr::holo::QuadVert c[4];
            for (int i = 0; i < n; ++i)
            {
                if (i)
                    along += (p[i] - p[i - 1]).Length();
                const Vector tangent = p[(std::min)(i + 1, n - 1)] - p[(std::max)(i - 1, 0)];
                const Vector side = Unit(CrossProduct(tangent, p[i] - head), Vector(0.f, 0.f, 1.f)) * half;
                c[2] = At(p[i] - side, -half / unit, along / total, 0.f, total / unit, b, 0.f, 0.f, mode);
                c[3] = At(p[i] + side, half / unit, along / total, 0.f, total / unit, b, 0.f, 0.f, mode);
                if (i)
                    Quad(c);
                c[0] = c[2];
                c[1] = c[3];
            }
        }
    };

    // No render model for this controller: where the buttons sit on a Touch one, grip space (m), left hand (the
    // right one is its mirror image). From oculus_quest2_controller_left.
    void TouchPoint(int hand, int part, Vector& at, float& radius)
    {
        struct P { float x, y, z, r; };
        static constexpr P kParts[ctlmodel::kPartCount] = {
            { 0.0048f, -0.0468f, -0.0364f, 0.016f },   // trigger
            { 0.0074f, -0.0111f, -0.0093f, 0.014f },   // grip
            { 0.0056f, -0.0081f, -0.0395f, 0.007f },   // face1
            { 0.0136f, -0.0191f, -0.0456f, 0.007f },   // face2
            { -0.0068f, -0.0184f, -0.0510f, 0.010f },  // stick
            { -0.0120f, -0.0044f, -0.0381f, 0.006f },  // menu
            { 0.0056f, -0.0081f, -0.0395f, 0.007f }, { 0.0136f, -0.0191f, -0.0456f, 0.007f },   // face3, face4
            { 0.0048f, -0.0468f, -0.0364f, 0.016f },   // bumper
        };
        const P p = part >= 0 && part < ctlmodel::kPartCount ? kParts[part] : P{ 0.002f, -0.009f, -0.03f, 0.f };
        at = Vector(hand ? -p.x : p.x, p.y, p.z);
        radius = p.r;
    }

    // Where the plate is, kept from frame to frame in room space (walking and turning with the stick carry it along).
    struct Placed
    {
        uint32_t frame = 0;
        float seconds = 0.f;
        bool ok = false;
        Vector room{};
        float size = 1.f;
        float path = 0.f;                   // strength of the chevrons
        float age = 0.f;                    // the hint's then
        bmvr::holo::Tape tape;
    };
    Placed g_Placed;
}

bool WorldHints::GunPartWanted() { return g_GunPartWanted.load(std::memory_order_relaxed); }

void WorldHints::PublishGunPart(Goal part, const Vector& at)
{
    GunPart& p = PartOf(part);
    p.at[0].store(at.x, std::memory_order_relaxed);
    p.at[1].store(at.y, std::memory_order_relaxed);
    p.at[2].store(at.z, std::memory_order_relaxed);
    const DWORD now = GetTickCount();
    p.ms.store(now ? now : 1, std::memory_order_release);
}

void VR::ResetUsageHints(const char* why)
{
    LoadHintMemory();
    const bool blue = g_HintMemory.blueShift;
    g_HintMemory = HintMemory{};
    g_HintMemory.loaded = true;
    g_HintMemory.blueShift = blue;
    SaveHintMemory();
    Game::logMsg("Usage hints: reset (%s)", why);
}

bool VR::ShowUsageHint(UsageHint id, const char* text, int maxPerStart, const char* detail)
{
    const int i = static_cast<int>(id);
    if (!bmvr::g_VrUsageHints || i < 0 || i >= kHintCount)
        return false;
    {
        // Still up from the last time (it stays until its step is done): not a second showing.
        std::lock_guard<std::mutex> lock(g_LiveLock);
        if (g_Live.on && !g_Live.done && !g_Live.test && g_Live.id == id && std::strcmp(g_Live.f.text, text) == 0)
            return true;
    }
    LoadHintMemory();
    if (g_HintMemory.shown[i] >= maxPerStart)
        return false;
    ++g_HintMemory.shown[i];
    const bool inWorld = StartWorldHint(id, text, detail, false);
    if (!inWorld)
        ShowToast(text, 4000, detail);
    // A short notification blip, like Half-Life: Alyx's hint sound: the HEV
    // suit's own (hev_vox). Only with a weapon's (or action's) first hint
    // this playthrough, not with each step after it (user 2026-11-30).
    char group[32];
    if (id == UsageHint::GrenadeThrow)
        strncpy_s(group, "grenade", _TRUNCATE);
    else if (id == UsageHint::CarryThrow)
        strncpy_s(group, "carry", _TRUNCATE);
    else if (id == UsageHint::MountedFire)
        strncpy_s(group, "mounted", _TRUNCATE);
    else
        std::snprintf(group, sizeof(group), "%s", MagReload::Def(MagReload::g_Weapon.load()).name);
    const bool firstOfGroup = std::find(g_HintMemory.sounded.begin(), g_HintMemory.sounded.end(), group)
        == g_HintMemory.sounded.end();
    if (firstOfGroup)
    {
        g_HintMemory.sounded.emplace_back(group);
        if (m_Game)
            m_Game->PlayUiSound("hev_vox/blip.wav");
    }
    SaveHintMemory();
    Game::logMsg("Usage hint %s: \"%s\"%s%s (%d/%d this playthrough%s)%s", kUsageHintNames[i], text, detail ? " / " : "",
        detail ? detail : "", g_HintMemory.shown[i], maxPerStart, firstOfGroup ? ", blip" : "", inWorld ? "" : ", as a message");
    return true;
}

// What each hint points at. False = no hologram shaders on this PC.
bool VR::StartWorldHint(UsageHint id, const char* text, const char* detail, bool test)
{
    g_HintShaders.Kick();
    g_ControllerShaders.Kick();
    if (g_HintShaders.Failed())
        return false;
    ctlmodel::Request(m_OpenXrLastInputState.reserved0, m_OpenXrLastInputState.systemName);

    Live h;
    h.on = true;
    h.test = test;
    h.id = id;
    h.weapon = MagReloadWeaponNow();
    h.tickMs = GetTickCount();
    strncpy_s(h.f.text, text ? text : "", _TRUNCATE);
    strncpy_s(h.f.detail, detail ? detail : "", _TRUNCATE);
    const int off = OffHandRole() == vr::TrackedControllerRole_LeftHand ? 0 : 1, gun = 1 - off;
    auto button = [&](bmvr::BindAction a, int otherwise) {
        const char* label = nullptr;
        int hand = gun;
        bool hold = false;
        bmvr::BindInput input{};
        h.f.target[0] = FindBoundButton(a, false, label, hand, hold, &input)
            ? WorldHints::Target{ true, hand, ctlmodel::PartOf(m_OpenXrLastInputState.reserved0, hand, input) }
            : WorldHints::Target{ true, gun, otherwise };
    };
    h.maxSec = 15.f;
    switch (id)
    {
    case UsageHint::ChargingHandle: case UsageHint::RackSlide: case UsageHint::Pump: case UsageHint::DrawString:
        h.f.target[0] = { true, off, ctlmodel::kGrip };
        h.f.goal = Goal::GunBolt;
        break;
    case UsageHint::InsertMag:
        h.f.target[0] = { true, off, ctlmodel::kGrip };
        h.f.goal = Goal::GunMag;
        break;
    case UsageHint::GrabMag: case UsageHint::GrabShell: case UsageHint::GrabRocket: case UsageHint::GrabLoader:
        h.f.target[0] = { true, off, ctlmodel::kGrip };
        h.f.goal = Goal::AmmoZone;
        break;
    case UsageHint::EjectMag:
        button(bmvr::BindAction::Reload, -1);
        break;
    case UsageHint::GrenadeThrow:
        button(bmvr::BindAction::Fire, ctlmodel::kTrigger);
        break;
    case UsageHint::MountedFire: case UsageHint::CarryThrow:
        button(bmvr::BindAction::Fire, ctlmodel::kTrigger);
        h.maxSec = 8.f;
        break;
    case UsageHint::BothHands:
        h.f.target[0] = { true, 0, ctlmodel::kGrip };
        h.f.target[1] = { true, 1, ctlmodel::kGrip };
        h.maxSec = 5.f;
        break;
    default:   // FlickClose, TiltDump: the gun hand itself
        h.f.target[0] = { true, gun, -1 };
        break;
    }
    std::lock_guard<std::mutex> lock(g_LiveLock);
    g_Live = h;
    g_LiveOn.store(true, std::memory_order_release);
    return true;
}

// Its step is done, or no longer the one to do.
bool VR::UsageHintDone(UsageHint id, int weapon, float age, bool& pressed) const
{
    using namespace MagReload;
    const int state = g_State.load();
    const bool fire = m_TriggerBeforeMagFilter.load(std::memory_order_acquire);
    switch (id)
    {
    case UsageHint::GrenadeThrow:
    {
        bool out = false;
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            out = m_VmClass.numpadKey == "grenade" && m_HasHeldWeapon && !m_EmptyHands;
        }
        const bool thrown = pressed && !fire;
        pressed = pressed || fire;
        return !out || thrown;
    }
    case UsageHint::MountedFire: return !m_OnGun || (fire && age > 1.f);
    case UsageHint::BothHands: return HeavyPropInHand(true) && HeavyPropInHand(false);
    default: break;
    }
    if (weapon != MagReloadWeaponNow())
        return true;
    switch (id)
    {
    case UsageHint::ChargingHandle: case UsageHint::RackSlide: case UsageHint::Pump: case UsageHint::DrawString:
        return !g_NeedRack.load();
    case UsageHint::GrabMag: case UsageHint::GrabShell: case UsageHint::GrabRocket: case UsageHint::GrabLoader:
        return !m_AmmoGrabReady;
    case UsageHint::EjectMag: return state != kDry;
    case UsageHint::InsertMag: return state != kInHand;
    case UsageHint::TiltDump: return g_357EjectTick.load() != 0;
    case UsageHint::FlickClose: return state == kLoaded;
    default: return false;
    }
}

// Game thread, once per input update after the reload steps.
void VR::UpdateWorldHint()
{
    g_HintShaders.Kick();   // for the first hint and the first level change
    // bmvr_test_hint N: hint N (1 = the first name in the memory file) stays up, uncounted; past the last one LOADING.
    static int s_test = 0;
    const int test = static_cast<int>(bmvr::g_TestHint);
    if (test != s_test)
    {
        s_test = test;
        static const char* const kText[kHintCount][2] = {
            { "PULL THE CHARGING HANDLE" }, { "RACK THE SLIDE" }, { "PUMP IT" }, { "FLICK TO CLOSE" }, { "TILT UP TO DUMP" },
            { "THROW" }, { "PRESS TRIGGER TO FIRE" }, { "GRAB A MAGAZINE" }, { "GRAB A SHELL" }, { "GRAB A ROCKET" },
            { "GRAB A SPEED LOADER" }, { "PRESS A TO EJECT MAGAZINE" }, { "PUSH IT UP INTO THE GRIP" },
            { "HOLD TRIGGER, LET GO TO THROW" }, { "PULL THE HANDLE BACK" },
            { "TOO HEAVY FOR ONE HAND", "PUT THE WEAPON AWAY, USE BOTH HANDS" },
        };
        if (test == kHintCount + 1)
            ShowToast("LOADING", 3600000);
        else if (std::strcmp(m_ToastText, "LOADING") == 0)
            m_ToastUntilMs = 0;
        if (test >= 1 && test <= kHintCount)
            StartWorldHint(static_cast<UsageHint>(test - 1), kText[test - 1][0], kText[test - 1][1], true);
        else
        {
            std::lock_guard<std::mutex> lock(g_LiveLock);
            g_Live.done = true;
        }
    }

    if (!g_LiveOn.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(g_LiveLock);
    Live& h = g_Live;
    const DWORD now = GetTickCount();
    const float dt = (std::min)(static_cast<float>(now - h.tickMs), 100.f) * 0.001f;
    h.tickMs = now;
    if (WeaponMenuOpen() || SettingsPanelOpen())
        return;   // out of sight meanwhile
    if (h.f.age <= 0.f && h.waited < kModelWaitSec && ctlmodel::Loading())
    {
        h.waited += dt;
        return;
    }
    h.f.age += dt;
    if (!h.done && !h.test)
    {
        const bool late = h.f.age > h.maxSec;
        h.done = late || !bmvr::g_VrUsageHints
            || (h.f.age > kMinShowSec && UsageHintDone(h.id, h.weapon, h.f.age, h.pressed));
        if (h.done)
            Game::logMsg("Usage hint %s: %s after %.1f s", kUsageHintNames[static_cast<int>(h.id)], late ? "not done, off" : "done", h.f.age);
    }
    if (h.done)
        h.f.fade -= dt / kFadeOutSec;
    h.on = h.f.fade > 0.f;
    g_GunPartWanted.store(h.on && (h.f.goal == Goal::GunBolt || h.f.goal == Goal::GunMag), std::memory_order_relaxed);
    g_LiveOn.store(h.on, std::memory_order_release);
}

bool VR::WorldHintVisible() const
{
    return g_LiveOn.load(std::memory_order_acquire) && !WeaponMenuOpen() && !SettingsPanelOpen();
}

// The middle of the front half of the grab zone the ammo is in (tracking space): where a hand comes into it.
bool VR::AmmoZoneSpot(Vector& at) const
{
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
    {
        if (static_cast<int>(std::lround(bmvr::g_GestureLeft[z])) != bmvr::kGestureAmmo)
            continue;
        Vector o, ahead, side;
        GestureBox b;
        if (z == bmvr::kGestureHead)
        {
            if (!ForeheadFrame(o, ahead, side))
                return false;
            b = ForeheadBoxMeters();
        }
        else
        {
            GestureZone gz;
            if (!m_BodyFrameValid || !SlotGestureZone(z, true, gz))
                return false;
            b = GestureBoxMeters(gz);
            b.back = (std::max)(b.back, -0.35f);
            o = m_ZoneOrigin;
            ahead = m_ZoneFwd;
            side = m_ZoneRight * (b.side * (bmvr::g_LeftHanded ? -1.f : 1.f));   // inverse of ZoneCoords
        }
        at = o + ahead * ((b.back + 3.f * b.front) * 0.25f * scale) + side * ((b.latLo + b.latHi) * 0.5f * scale)
            + Vector(0.f, 0.f, (b.lo + b.hi) * 0.5f * scale);
        return true;
    }
    return false;
}

void VR::CaptureWorldHint(WorldHints::Frame& out) const
{
    out = WorldHints::Frame{};
    if (!WorldHintVisible())
        return;
    {
        std::lock_guard<std::mutex> lock(g_LiveLock);
        // No input updates (loading, paused): not up.
        if (!g_Live.on || g_Live.f.age <= 0.f || GetTickCount() - g_Live.tickMs > 500)
            return;
        out = g_Live.f;
    }
    static std::atomic<uint32_t> s_frame{ 0 };
    out.on = true;
    out.frame = ++s_frame;
    out.seconds = SecondsNow();
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    std::memcpy(out.gripAxes, m_CtrlGripAxes, sizeof(out.gripAxes));
    if (out.goal == Goal::AmmoZone)
        out.goalOk = AmmoZoneSpot(out.goalPos);
    else if (out.goal != Goal::None)
    {
        const GunPart& p = PartOf(out.goal);
        const DWORD ms = p.ms.load(std::memory_order_acquire);
        out.goalOk = ms != 0 && GetTickCount() - ms < 150;
        out.goalPos = Vector(p.at[0].load(std::memory_order_relaxed), p.at[1].load(std::memory_order_relaxed),
            p.at[2].load(std::memory_order_relaxed));
    }
}

void VR::ReleaseWorldHintGpu()
{
    for (GpuMesh& m : g_Mesh)
        m.Release();
    g_Text.Release();
    g_LoadingText.Release();
}

void VR::DrawWorldHint(IDirect3DDevice9* device, const EyeProjection& ep, const WorldHints::Frame& f, const HintHands& hands,
    IDirect3DSurface9* eyeDepth, const D3DVIEWPORT9& eyeVp)
{
    if (!f.on || f.fade <= 0.f || !g_HintShaders.Ready(device) || !TextFor(device, g_Text, f.text, f.detail))
        return;
    const Vector head = HeadDrawOrigin();
    // Up for whatever faces the head: the world's, a little of the head's own, so looking straight down at the
    // hands still has one.
    const Vector upHint = Unit(Vector(0.f, 0.f, 1.f) + ep.up * 0.35f, ep.up);
    const float open = Smooth(f.age / 0.28f);

    // ---- The controllers it is about ----
    struct Shown
    {
        int hand = 0, part = -1;
        const ctlmodel::HandModel* model = nullptr;
        Vector origin, axes[3];         // grip space (m) -> world
        Vector at;                      // the button, or the middle of the controller
        float reach = 0.f;              // units from there to its edge
        bool marked = false;            // no model to light up: corner marks round it
        Vector World(const Vector& p) const { return origin + axes[0] * p.x + axes[1] * p.y + axes[2] * p.z; }
    };
    Shown shown[2];
    int count = 0;
    const std::shared_ptr<const ctlmodel::Models> models = ctlmodel::Current();
    for (const WorldHints::Target& t : f.target)
    {
        if (!t.on || !hands.ok[t.hand])
            continue;
        Shown& s = shown[count++];
        s.hand = t.hand;
        s.part = t.part;
        Vector hf, hr, hu;
        QAngle::AngleVectors(hands.ang[t.hand], &hf, &hr, &hu);
        for (int k = 0; k < 3; ++k)
        {
            const Vector& a = f.gripAxes[t.hand][k];
            s.axes[k] = (hf * a.x + hr * a.y + hu * a.z) * m_VRScale;
        }
        s.origin = hands.pos[t.hand];
        if (models && models->hand[t.hand].ok && models->hand[t.hand].gripKnown && !models->hand[t.hand].holo.indices.empty())
            s.model = &models->hand[t.hand];
        Vector p;
        float r = 0.f;
        TouchPoint(t.hand, t.part, p, r);
        const bool lit = s.model && t.part >= 0 && s.model->holo.count[t.part] > 0;
        if (lit || (s.model && t.part < 0))
        {
            const float* c = lit ? s.model->holo.centre[t.part] : s.model->gripCenter;
            p = Vector(c[0], c[1], c[2]);
            if (lit)
                r = s.model->holo.radius[t.part];
        }
        s.at = s.World(p);
        s.marked = !lit && r > 0.f;
        s.reach = r > 0.f ? std::clamp(r * m_VRScale, 0.3f, 0.9f) : 1.4f;
    }
    if (count == 0)
        return;

    // ---- Where that hand has to go ----
    const bool gunGoal = f.goalOk && f.goal != Goal::AmmoZone;
    const Vector goal = !f.goalOk ? Vector{} : gunGoal ? f.goalPos : ControllerTrackingToWorld(hands.body, f.goalPos, hands.track);
    const float goalMarks = gunGoal ? 0.75f : 2.f;

    // ---- The panel: size, then place ----
    // Half sizes, at size 1; the texture has room for the glow round the text.
    const float textW = g_Text.w * kUnitsPerPx * 0.5f, textH = g_Text.h * kUnitsPerPx * 0.5f;
    const float halfW = textW - kGlowPx * kUnitsPerPx + 0.85f, halfH = textH - kGlowPx * kUnitsPerPx + 0.36f;

    // Room space: turned and carried with the player.
    const Vector ro = ControllerTrackingToWorld(hands.body, Vector(0.f, 0.f, 0.f), hands.track);
    const Vector rx = ControllerTrackingToWorld(hands.body, Vector(1.f, 0.f, 0.f), hands.track) - ro;
    const Vector ry = ControllerTrackingToWorld(hands.body, Vector(0.f, 1.f, 0.f), hands.track) - ro;
    const Vector rz = ControllerTrackingToWorld(hands.body, Vector(0.f, 0.f, 1.f), hands.track) - ro;
    Placed& at = g_Placed;
    if (at.frame != f.frame)
    {
        at.frame = f.frame;
        float dt = f.seconds - at.seconds;
        const bool fresh = !at.ok || dt < 0.f || dt > 0.5f;
        at.seconds = f.seconds;
        at.tape.Step(f.seconds, fresh || f.age < at.age);
        at.age = f.age;
        at.ok = true;

        // Above the hand and a little towards the middle of the view: the line slants down to the button.
        Vector base = shown[0].at;
        float inward = shown[0].hand == 0 ? 1.f : -1.f;
        if (count == 2)
        {
            base = (shown[0].at + shown[1].at) * 0.5f;
            inward = 0.f;
        }
        else if (gunGoal)
        {
            // At the gun: over it, clear of both hands.
            base = goal * 0.7f + base * 0.3f;
            inward *= 0.5f;
        }
        const Vector side = Unit(Vector(ep.right.x, ep.right.y, 0.f), ep.right);
        const float want = std::clamp((base - head).Length() / 22.f, 0.85f, 1.5f);
        const float size = fresh ? want : at.size;
        Vector to = base + Vector(0.f, 0.f, (gunGoal ? 5.f : 5.8f) + halfH * size) + side * (inward * 1.6f);
        // Never out of sight, wherever the hand is.
        {
            const Vector d = to - head;
            const float dist = std::clamp(d.Length(), 15.f, 30.f);
            const float x = d.Dot(ep.fwd), y = d.Dot(ep.right), z = d.Dot(ep.up);
            const float yaw = std::clamp(std::atan2(y, x), DEG2RAD(-18.f), DEG2RAD(18.f));
            const float pitch = std::clamp(std::atan2(z, std::sqrt(x * x + y * y)), DEG2RAD(-24.f), DEG2RAD(13.f));
            to = head + (ep.fwd * (std::cos(pitch) * std::cos(yaw)) + ep.right * (std::cos(pitch) * std::sin(yaw))
                + ep.up * std::sin(pitch)) * dist;
        }
        const Vector rel = to - ro;
        const Vector room(rel.Dot(rx), rel.Dot(ry), rel.Dot(rz));
        const float k = fresh ? 1.f : 1.f - std::exp(-dt / 0.11f);
        at.room = fresh ? room : at.room + (room - at.room) * k;
        at.size += (want - at.size) * k;

        // Chevrons only while the hand is still away from where it has to go.
        const float gap = f.goalOk ? (goal - shown[0].at).Length() : 0.f;
        const float strength = Smooth((gap - 3.f) / 3.f);
        at.path = fresh ? strength : at.path + (strength - at.path) * k;
    }
    const Vector plate = ro + rx * at.room.x + ry * at.room.y + rz * at.room.z;
    // It grows as it opens and shrinks as it goes.
    const float size = at.size * (0.8f + 0.2f * Smooth(f.age / 0.3f)) * (0.9f + 0.1f * f.fade), unit = kUnit * size;
    const Facing face(plate, head, upHint);

    bmvr::holo::Tape tape = at.tape;
    tape.time[2] = open;
    float proj[4];
    ep.ShaderScale(proj);
    bmvr::holo::SetGlowState(device);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);

    // ---- Controller holograms ----
    if (g_ControllerShaders.Ready(device))
    {
        IDirect3DSurface9* oldDepth = nullptr;
        device->GetDepthStencilSurface(&oldDepth);
        const bool depth = eyeDepth && SUCCEEDED(device->SetDepthStencilSurface(eyeDepth));
        for (int i = 0; i < count; ++i)
        {
            const Shown& s = shown[i];
            if (!s.model || !MeshFor(device, s.hand, s.model->holo, ctlmodel::Generation()))
                continue;
            const Vector o = s.origin - ep.eye;
            const float mid = (s.at - ep.eye).Dot(ep.fwd), reach = 0.16f * m_VRScale;
            if (mid < -reach)
                continue;
            const Vector* view[3] = { &ep.right, &ep.up, &ep.fwd };
            float rows[4][4]{};
            for (int r = 0; r < 3; ++r)
            {
                for (int k = 0; k < 3; ++k)
                    rows[r][k] = s.axes[k].Dot(*view[r]);
                rows[r][3] = o.Dot(*view[r]);
            }
            rows[3][0] = (std::max)(0.8f, mid - reach);
            rows[3][1] = (std::max)(mid, 0.8f) + reach;
            g_ControllerShaders.Bind(device);
            device->SetVertexShaderConstantF(0, proj, 1);
            device->SetVertexShaderConstantF(1, rows[0], 4);
            tape.Set(device);
            const GpuMesh& g = g_Mesh[s.hand];
            device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL);
            device->SetStreamSource(0, g.vb, 0, sizeof(ctlmodel::HoloMesh::Vert));
            device->SetIndices(g.ib);
            auto draw = [&](UINT first, UINT n) {
                if (n >= 3)
                    device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, g.verts, first, n / 3);
            };
            const UINT litFirst = s.part >= 0 ? s.model->holo.first[s.part] : g.indices;
            const UINT litCount = s.part >= 0 ? s.model->holo.count[s.part] : 0;
            auto look = [&](float lit, float strength, float dark) {
                const float p[4] = { lit, strength * f.fade, dark, 0.f };
                device->SetPixelShaderConstantF(3, p, 1);
            };
            if (depth)
            {
                // Its nearest faces only, so it looks solid: its own depth first, squeezed into the very front of
                // the eye's depth range (over the hand, the gun and the world; nothing reads the depth after this).
                D3DVIEWPORT9 vp = eyeVp;
                vp.MaxZ = 0.0005f;
                device->SetViewport(&vp);
                device->SetRenderState(D3DRS_DEPTHBIAS, 0);
                device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
                device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
                device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
                device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
                device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
                draw(0, g.indices);
                device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
            }
            look(0.f, depth ? 1.f : 0.45f, depth ? 1.f : 0.f);
            draw(0, litFirst);
            draw(litFirst + litCount, g.indices - litFirst - litCount);
            look(1.f, 1.f, 1.f);
            draw(litFirst, litCount);
            if (depth)
            {
                device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
                device->SetViewport(&eyeVp);
                // On the far side of the controller: seen through it.
                look(1.f, 0.2f, 0.f);
                draw(litFirst, litCount);
            }
        }
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        device->SetDepthStencilSurface(oldDepth);
        if (oldDepth)
            oldDepth->Release();
    }

    // ---- Path, marks, lines, plate, text ----
    Builder b(ep);
    // The marks close in on their place as the hint opens.
    const float settle = 1.f + 0.9f * (1.f - open);
    auto marks = [&](const Vector& c, const Facing& fc, float side, float strength) {
        const float w[4] = { strength * open, side * settle / kUnit, 0.f, 0.f };
        const float half = side * settle + 0.5f;
        b.Flat(c, fc, half, half, kUnit, 2.f, w);
    };
    // From c towards p, seen from the head: out of what is there. square = marks of that half side round it.
    auto edgeOf = [&](const Vector& c, const Facing& fc, float reach, bool square, const Vector& p) {
        const Vector d = p - c;
        const float x = d.Dot(fc.right), y = d.Dot(fc.up);
        const float n = square ? (std::max)(std::fabs(x), std::fabs(y)) : std::sqrt(x * x + y * y);
        return n < 1e-3f ? c : c + (fc.right * x + fc.up * y) * (reach / n);
    };
    if (f.goalOk)
    {
        const Facing fc(goal, head, upHint);
        marks(goal, fc, goalMarks, 1.f);
        if (at.path > 0.01f)
        {
            const Shown& s = shown[0];
            const Facing sf(s.at, head, upHint);
            const Vector p0 = edgeOf(s.at, sf, s.reach, s.marked, goal), p2 = edgeOf(goal, fc, goalMarks, true, s.at);
            const Vector p1 = (p0 + p2) * 0.5f + Vector(0.f, 0.f, 0.16f * (p2 - p0).Length());
            constexpr int kPoints = 17;
            Vector p[kPoints];
            for (int i = 0; i < kPoints; ++i)
            {
                const float t = static_cast<float>(i) / (kPoints - 1);
                p[i] = p0 * ((1.f - t) * (1.f - t)) + p1 * (2.f * t * (1.f - t)) + p2 * (t * t);
            }
            b.Ribbon(p, kPoints, head, 0.3f * kUnit, kUnit, 4.f, at.path);
        }
    }
    const float panel[4] = { halfW * size / unit, halfH * size / unit, Opacity(kPanelOn, f.age / 0.3f) * Opacity(kOff, 1.f - f.fade), f.age };
    for (int i = 0; i < count; ++i)
    {
        // One straight line from the middle of the panel's edge to the button (user 2026-12-25).
        const Shown& s = shown[i];
        const Facing sf(s.at, head, upHint);
        const Vector end = plate + face.up * ((s.at - plate).Dot(face.up) > 0.f ? halfH * size : -halfH * size);
        const Vector p[2] = { s.marked ? edgeOf(s.at, sf, s.reach, true, end) : s.at, end };
        b.Ribbon(p, 2, head, 0.2f * kUnit, kUnit, 3.f, 1.f);
        if (s.marked)
            marks(s.at, sf, s.reach, 1.f);
        else if (s.part >= 0)
        {
            const float radius = s.reach * 1.2f + 0.35f, light[4] = { 0.4f, radius / kUnit, 0.f, 0.f };
            b.Flat(s.at, sf, radius, radius, kUnit, 5.f, light);
        }
    }
    const float halo = 0.4f * unit;
    b.Flat(plate, face, halfW * size + halo, halfH * size + halo, unit, 0.f, panel);
    const UINT shapes = static_cast<UINT>(b.v.size());
    const float text[4] = { panel[0], panel[1], Opacity(kTextOn, f.age / 0.4f) * Opacity(kOff, 1.f - f.fade), f.age };
    b.Flat(plate, face, textW * size, textH * size, unit, 1.f, text);

    g_HintShaders.Bind(device);
    device->SetVertexShaderConstantF(0, proj, 1);
    tape.Set(device);
    const float hint[4] = { f.fade, kLit, 0.f, 0.f };
    device->SetPixelShaderConstantF(3, hint, 1);
    device->SetFVF(bmvr::holo::kQuadFvf);
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, shapes / 3, b.v.data(), sizeof(b.v[0]));
    device->SetTexture(0, g_Text.gpu);
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(b.v.size() - shapes) / 3, b.v.data() + shapes, sizeof(b.v[0]));
    device->SetTexture(0, nullptr);
}

// LOADING on the eye pair the helper then holds, frozen, through a level change: the hints' text, twice their size, at
// once and still (user 2026-11-30: no animation in a frozen picture). Head-locked, 30 units ahead, 5 down.
// False = no shaders (yet).
bool VR::DrawLoadingText(IDirect3DDevice9* device, const EyeProjection& ep)
{
    if (!g_HintShaders.Ready(device) || !TextFor(device, g_LoadingText, m_ToastText, ""))
        return false;
    const Vector head = HeadDrawOrigin(), at = head + ep.fwd * 30.f - ep.up * 5.f;
    const float w = g_LoadingText.w * kUnitsPerPx * 0.5f, h = g_LoadingText.h * kUnitsPerPx * 0.5f;
    const float unit = kUnit * static_cast<float>(g_LoadingText.scale);
    const float shape[4] = { w / unit, h / unit, 1.f, 10.f }, hint[4] = { 1.f, kLit, 0.f, 0.f };
    Builder b(ep);
    b.Flat(at, Facing(at, head, ep.up), w, h, unit, 1.f, shape);
    float proj[4];
    ep.ShaderScale(proj);
    bmvr::holo::SetGlowState(device);
    g_HintShaders.Bind(device);
    device->SetVertexShaderConstantF(0, proj, 1);
    bmvr::holo::Tape{}.Set(device);
    device->SetPixelShaderConstantF(3, hint, 1);
    device->SetFVF(bmvr::holo::kQuadFvf);
    device->SetTexture(0, g_LoadingText.gpu);
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(b.v.size() / 3), b.v.data(), sizeof(b.v[0]));
    device->SetTexture(0, nullptr);
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
    return true;
}
