#include "vr_world_hints.h"

#include "vr.h"
#include "bmvr_flags.h"
#include "game.h"
#include "vr_controller_models.h"
#include "vr_gdi_canvas.h"
#include "vr_hands.h"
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
        "FlickClose", "TiltDump", "MountedFire", "GrabMag", "GrabShell", "GrabRocket", "GrabLoader", "EjectMag",
        "GrenadeThrow", "BothHands",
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

    constexpr float kFadeOutSec = 0.2f;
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
    // Half-Life: Alyx's hints: the times of its going (kOff) and how the controller glows towards
    // its edges, both written anew here (allowed by the user 2026-12-25). None of Valve's code, shaders, textures,
    // fonts or other files are in the mod, and none may be copied in.
    // Coordinates in kUnit game units. c.z = mode:
    //  0 panel   a.xy = place on it; b = half width, half height, opacity, seconds since it came up
    //  1 text    a.xy = uv (texture: r = its glow, a = its letters), a.z = uv per unit; b as above; c.xy = place on the panel
    //  2 line    a = across, along 0..1, -, its length
    //  3 light   a.xy = place; b = strength, radius, -, -
    const char kHintPs[] = R"HLSL(
sampler2D gTex : register(s0);
float4 gHint : register(c3);   // x = opacity of lines and light, y = how much it is lit, as a wheel slot pointed at 0..1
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
    if (mode > 2.5)
    {
        float r = length(i.a.xy) / i.b.y;
        float k = exp(-r * r * 3.5) * (1.0 - smoothstep(0.8, 1.0, r)) * i.b.x * open;
        o = float4(hot * k * (0.8 + 0.2 * Pulse()), 0.0);
    }
    else if (mode > 1.5)
    {
        // A strand of light 1.5 mm wide, never thinner than a pixel.
        float x = abs(i.a.x);
        float px = max(fwidth(i.a.x), 1e-4);
        float k = saturate((open * 1.7 - i.a.y) * 10.0) * gTime.y;
        float core = Band(x, max(0.015, px * 0.65), px * 0.65);
        o = float4(ink * (core + exp(-x * 40.0) * 0.18) * k, core * 0.35 * k);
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
            o = Glass(Box(at, i.b.xy), Box(at + side, i.b.xy), Box(at - side, i.b.xy), 0.011, at.y - sweepY, hover, i.b.w, base, hot);
        }
        o.rgb *= Level(p.y);
        return o * i.b.z;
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
    return float4(c, dark * gPart.z) * gPart.y;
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

    // How it goes: Alyx's (world_hint.css). Time 0..1, opacity. It comes on and flickers as the reload guides do
    // (holo::BulbStart, GuideFlicker; user 2026-12-25: Alyx's own was too much).
    struct Key { float at, a; };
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
        // A straight line from a to z, its flat side to the head.
        void Line(const Vector& a, const Vector& z, const Vector& head, float half, float unit)
        {
            const float length = (z - a).Length();
            if (length < 0.05f)
                return;
            const float b[4]{};
            bmvr::holo::QuadVert c[4];
            for (int k = 0; k < 4; ++k)
            {
                const Vector& p = k < 2 ? a : z;
                const float across = (k & 1) ? half : -half;
                const Vector side = Unit(CrossProduct(z - a, p - head), Vector(0.f, 0.f, 1.f));
                c[k] = At(p + side * across, across / unit, k < 2 ? 0.f : 1.f, 0.f, length / unit, b, 0.f, 0.f, 2.f);
            }
            Quad(c);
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
        float age = 0.f;                    // the hint's then
        bmvr::holo::Tape tape;
    };
    Placed g_Placed;

    // Where the line from `end` to `at` meets the outline of a controller as the head sees it (the same point for both
    // eyes), a little short of it; without a model, `reach` from its middle. False = `end` is over the controller.
    bool EdgeTowards(const ctlmodel::HoloMesh* mesh, const Vector& origin, const Vector axes[3], const Vector& at, float reach,
        const Vector& end, const Vector& head, const Facing& f, Vector& out)
    {
        const Vector way = end - at, toAt = at - head;
        const float dist = toAt.Length();
        if (dist < 1.f)
            return false;
        const Vector ahead = toAt * (1.f / dist);
        // On the plane through `at` that faces the head: u along the line, v across it.
        const float x = way.Dot(f.right), y = way.Dot(f.up), len = std::sqrt(x * x + y * y);
        if (len < 0.01f)
            return false;
        const Vector u = (f.right * x + f.up * y) * (1.f / len), v = (f.up * x - f.right * y) * (1.f / len);
        float edge = mesh ? 0.f : reach;
        if (mesh)
        {
            static thread_local std::vector<std::pair<float, float>> s_at;
            s_at.resize(mesh->verts.size());
            for (size_t i = 0; i < s_at.size(); ++i)
            {
                const float* p = mesh->verts[i].p;
                const Vector d = origin + axes[0] * p[0] + axes[1] * p[1] + axes[2] * p[2] - at;
                const float k = dist / (std::max)(dist + d.Dot(ahead), 1.f);
                s_at[i] = { d.Dot(u) * k, d.Dot(v) * k };
            }
            for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3)
                for (int e = 0; e < 3; ++e)
                {
                    const auto& a = s_at[mesh->indices[i + e]];
                    const auto& b = s_at[mesh->indices[i + (e + 1) % 3]];
                    if ((a.second > 0.f) != (b.second > 0.f))
                        edge = (std::max)(edge, a.first + (b.first - a.first) * a.second / (a.second - b.second));
                }
        }
        edge += 0.15f;
        // Back onto the line itself.
        const float below = way.Dot(u) * dist - edge * way.Dot(ahead), k = below > 0.f ? edge * dist / below : 1.f;
        if (k >= 0.97f)
            return false;
        out = at + way * k;
        return true;
    }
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
    case UsageHint::GrabMag: case UsageHint::GrabShell: case UsageHint::GrabRocket: case UsageHint::GrabLoader:
        h.f.target[0] = { true, off, ctlmodel::kGrip };
        break;
    case UsageHint::EjectMag:
        button(bmvr::BindAction::Reload, -1);
        break;
    case UsageHint::GrenadeThrow:
        button(bmvr::BindAction::Fire, ctlmodel::kTrigger);
        break;
    case UsageHint::MountedFire:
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
    case UsageHint::GrabMag: case UsageHint::GrabShell: case UsageHint::GrabRocket: case UsageHint::GrabLoader:
        return !m_AmmoGrabReady;
    case UsageHint::EjectMag: return state != kDry;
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
            { "FLICK TO CLOSE" }, { "TILT UP TO DUMP" }, { "PRESS TRIGGER TO FIRE" }, { "MAGAZINES AT LEFT HIP" },
            { "SHELLS AT LEFT HIP" }, { "ROCKETS AT LEFT HIP" }, { "SPEED LOADERS AT LEFT HIP" },
            { "PRESS A TO EJECT MAGAZINE" }, { "HOLD TRIGGER, LET GO TO THROW" },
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
    g_LiveOn.store(h.on, std::memory_order_release);
}

bool VR::WorldHintVisible() const
{
    return g_LiveOn.load(std::memory_order_acquire) && !WeaponMenuOpen() && !SettingsPanelOpen();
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
        // In the hand as it is drawn (on the gun, a handle, a prop), not where the real one is (user 2026-12-25).
        const VrGloveRungXform& on = g_VrHandOnController[(t.hand == 1) != bmvr::g_LeftHanded ? 1 : 0];
        if (on.valid)
        {
            s.origin = on.Point(s.origin);
            for (Vector& a : s.axes)
                a = on.Dir(a);
        }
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
        s.reach = r > 0.f ? std::clamp(r * m_VRScale, 0.3f, 0.9f) : 1.4f;
    }
    if (count == 0)
        return;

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
        const Vector side = Unit(Vector(ep.right.x, ep.right.y, 0.f), ep.right);
        const float want = std::clamp((base - head).Length() / 22.f, 0.85f, 1.5f);
        const float size = fresh ? want : at.size;
        Vector to = base + Vector(0.f, 0.f, 5.8f + halfH * size) + side * (inward * 1.6f);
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
    }
    const Vector plate = ro + rx * at.room.x + ry * at.room.y + rz * at.room.z;
    // It grows as it opens and shrinks as it goes.
    const float size = at.size * (0.8f + 0.2f * Smooth(f.age / 0.3f)) * (0.9f + 0.1f * Smooth(f.fade)), unit = kUnit * size;
    const Facing face(plate, head, upHint);

    bmvr::holo::Tape tape = at.tape;
    tape.time[1] = bmvr::holo::GuideFlicker(f.seconds);
    tape.time[2] = open;
    const float off = Opacity(kOff, 1.f - f.fade), shows = bmvr::holo::BulbStart(f.age) * off;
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
                const float p[4] = { lit, strength * shows, dark, 0.f };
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

    // ---- Lines, plate, text ----
    Builder b(ep);
    const float panel[4] = { halfW * size / unit, halfH * size / unit, shows, f.age };
    for (int i = 0; i < count; ++i)
    {
        // One straight line from the middle of the panel's edge to the button (user 2026-12-25).
        const Shown& s = shown[i];
        const Facing sf(s.at, head, upHint);
        const Vector end = plate + face.up * ((s.at - plate).Dot(face.up) > 0.f ? halfH * size : -halfH * size);
        Vector from = s.at;
        // No button to press: only up to the controller's edge as seen (user 2026-12-25), not into it.
        if (s.part < 0 && !EdgeTowards(s.model ? &s.model->holo : nullptr, s.origin, s.axes, s.at, s.reach, end, head, sf, from))
            continue;
        b.Line(from, end, head, 0.2f * kUnit, kUnit);
        if (s.part >= 0)
        {
            // Without a model to light up there is only this at the button's usual place.
            const float radius = s.reach * 1.2f + 0.35f, light[4] = { s.model ? 0.4f : 1.f, radius / kUnit, 0.f, 0.f };
            b.Flat(s.at, sf, radius, radius, kUnit, 3.f, light);
        }
    }
    const float halo = 0.4f * unit;
    b.Flat(plate, face, halfW * size + halo, halfH * size + halo, unit, 0.f, panel);
    const UINT shapes = static_cast<UINT>(b.v.size());
    const float text[4] = { panel[0], panel[1], shows, f.age };
    b.Flat(plate, face, textW * size, textH * size, unit, 1.f, text);

    g_HintShaders.Bind(device);
    device->SetVertexShaderConstantF(0, proj, 1);
    tape.Set(device);
    const float hint[4] = { shows, kLit, 0.f, 0.f };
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
