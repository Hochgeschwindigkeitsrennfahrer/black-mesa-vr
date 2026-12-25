#include "vr_holo_look.h"

#include "bmvr_flags.h"
#include "game.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>

namespace
{
    // What both looks are made of; the constants are holo::Tape's. Edges stay sharp at any size (fwidth) and the
    // scanlines fade to their average where finer than ~2 pixels (no shimmer). Lengths in wheel slot radii (~2 game
    // units); hover = 0 a slot at rest .. 1 the one pointed at.
    const char kShared[] = R"HLSL(
float4 gTime : register(c0);   // x = time (s), y = tape flicker, z = open 0..1, w = glitch 0..1
float4 gBase : register(c1);   // rgb = glow colour (amber / Calhoun blue)
float4 gHot : register(c2);    // rgb = hot core
float4 gNoise : register(c5);  // x = glitch seed, y = tracking band row, z = frame noise seed, w = tape effects 0 / 1

float Hash(float n) { return frac(sin(n) * 43758.5453); }
// Thin dark lines, faded to their average where finer than ~2 pixels.
float Lines(float x, float width)
{
    float w = max(fwidth(x), 1e-4);
    float d = abs(frac(x) - 0.5) * 2.0;
    float l = smoothstep(1.0 - width - w, 1.0 - width + w, d);
    return lerp(width, l, saturate(1.0 - w * 1.5));
}
float Band(float d, float halfW, float px)
{
    return 1.0 - smoothstep(halfW - px, halfW + px, abs(d));
}
// Distance to a box of half size h (< 0 inside).
float Box(float2 p, float2 h)
{
    float2 q = abs(p) - h;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
}
float Pulse() { return 0.5 + 0.5 * sin(gTime.x * 4.4); }
// Sideways shift of a tape row at height y: a faint line wobble always
// (time-base error), the rows in the tracking band more, and in a glitch
// the whole shape tears in blocks of rows.
float RowShift(float y)
{
    float g = gTime.w;
    float inBand = exp(-abs(y - gNoise.y) * 5.0);   // the tracking band drifting up
    float row = floor(y * 24.0);
    float wobble = (Hash(row * 1.31 + gNoise.z) - 0.5) * 0.008 * gNoise.w;
    float track = (Hash(row * 2.17 + gNoise.z * 1.7) - 0.5) * 0.035 * inBand * gNoise.w;
    float block = floor(y * 2.2 + Hash(gNoise.x) * 4.0);
    float tear = (Hash(block * 7.31 + gNoise.x) - 0.5) * 0.28 * g;
    float fine = (Hash(row * 0.73 + gNoise.x * 3.1) - 0.5) * 0.04 * g;
    return wobble + track + tear + fine;
}
// Fine static interlace lines (dark); a small jump in level in a glitch.
float Level(float y)
{
    float scanDark = Lines(y * 30.0, 0.4);
    return (1.0 - 0.22 * scanDark) * gTime.y * (1.0 + 0.2 * gTime.w * Hash(floor(y * 2.2) + gNoise.x));
}
// Colour bleed: faint on what is pointed at, a little more in a glitch (user 2026-12-12: toned down).
float Bleed(float hover) { return 0.006 * hover + 0.025 * gTime.w; }
float3 EdgeColour(float hover, float3 base, float3 hot) { return lerp(base, hot, 0.25 + 0.75 * hover); }
// A pane of dark glass with a lit outline. d = distance to its edge (< 0 inside), dR / dB = the same a Bleed to either
// side, ow = half the outline's width, sweepD = height above the bright band that goes up through it, age = seconds
// since it lit up.
float4 Glass(float d, float dR, float dB, float ow, float sweepD, float hover, float age, float3 base, float3 hot)
{
    float pulse = Pulse();
    float px = max(fwidth(d), 1e-4);
    float inside = 1.0 - smoothstep(-px, px, d);
    // Outline just inside the edge, with the tape's red / blue fringe either side.
    float edge = Band(d + ow, ow, px);
    float edgeR = Band(dR + ow, ow, px);
    float edgeB = Band(dB + ow, ow, px);
    // Glow up the inside walls, a halo outside.
    float inner = inside * exp(d * (9.0 - 3.0 * hover));
    float outer = (1.0 - inside) * exp(-max(d, 0.0) * (16.0 - 8.0 * hover));
    // The body.
    float body = inside * (0.06 + 0.07 * hover) + inner * (0.22 + 0.30 * hover + 0.10 * hover * pulse);
    // Pointed at: a flash as it lights, then a bright band sweeping up
    // through it about once a second.
    float boot = hover * exp(-age * 9.0);
    float sweep = inside * exp(-abs(sweepD) * 9.0) * hover * gNoise.w;   // tape effects only (user 2026-12-13)
    float3 c = base * body;
    c += EdgeColour(hover, base, hot) * edge * (0.85 + 0.45 * hover + 0.25 * hover * pulse);
    c += float3(1.0, 0.18, 0.06) * max(edgeR - edge, 0.0) * 0.35;
    c += float3(0.12, 0.55, 1.0) * max(edgeB - edge, 0.0) * 0.35;
    c += lerp(base, hot, 0.4 * hover) * outer * (0.16 + 0.55 * hover + 0.25 * hover * pulse);
    c += hot * (sweep * 0.32 + boot * inside * 0.55);
    return float4(c, inside * (0.6 + 0.12 * hover));
}
)HLSL";
}

namespace bmvr::holo
{
    const char kQuadVs[] = R"HLSL(
float4 gProj : register(c0);   // x, y = scale (right, up); z, w = off-center offset (x, y)
float4 gDepth : register(c1);  // depth = x + y / distance (ShaderPair::Bind)
struct VS_IN { float3 pos : POSITION0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
struct VS_OUT { float4 pos : POSITION0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
VS_OUT main(VS_IN i)
{
    VS_OUT o;
    float z = i.pos.z;
    o.pos = float4(i.pos.x * gProj.x + gProj.z * z, i.pos.y * gProj.y + gProj.w * z, z * gDepth.x + gDepth.y, z);
    o.a = i.a;
    o.b = i.b;
    o.c = i.c;
    return o;
}
)HLSL";
}

bmvr::holo::Colours bmvr::holo::HudColours()
{
    if (UseBlueHud())
        return { { 0.18f, 0.60f, 1.f, 1.f }, { 0.72f, 0.92f, 1.f, 1.f } };
    return { { 1.f, 0.58f, 0.07f, 1.f }, { 1.f, 0.88f, 0.50f, 1.f } };
}

float bmvr::holo::BulbStart(float t)
{
    return t < 0.04f ? 0.55f : t < 0.09f ? 0.05f : t < 0.15f ? 0.85f : t < 0.21f ? 0.12f : t < 0.26f ? 1.f : t < 0.30f ? 0.45f
        : t < 0.40f ? 0.6f + 4.f * (t - 0.30f) : 1.f;
}

float bmvr::holo::GuideFlicker(float seconds)
{
    const float x = std::sin(std::floor(seconds * 14.f)) * 43758.5453f;
    return 0.88f + 0.12f * (x - std::floor(x));
}

void bmvr::holo::Tape::Step(float seconds, bool opened)
{
    dt = seconds - t;
    if (dt < 0.f || dt > 0.1f)
        dt = 0.011f;
    t = seconds;
    auto hash = [](float n) { const float x = std::sin(n) * 43758.5453f; return x - std::floor(x); };
    // Tape effects off (row "Weapon menu animations", default; user 2026-12-13,
    // a tester: too cluttered and animated): no flicker, wobble, sweeping band or
    // glitches and no opening animation (user 2026-12-14: the reveal and the tape
    // catching felt jarring without the rest): it is there at once. The
    // still scanlines stay.
    const bool tape = g_WeaponMenuTapeFx;
    if (opened)
    {
        m_OpenT = t;
        // The tape catching as it comes up (tape effects only).
        m_GlitchAt = tape ? t : -10.f;
        m_GlitchLen = 0.12f;
        m_GlitchAmp = 0.5f;
        m_NextGlitch = t + 1.5f + 1.5f * hash(t * 3.1f);
    }
    // Glitch bursts tearing all of it (user 2026-12-12; then: a middle
    // ground between a rare single row and bursts every 0.5-1.8 s): every
    // 1.5-3.5 s, 60-140 ms long, stuttering on and off inside the burst;
    // rarely a second hit right after.
    if (t >= m_NextGlitch && tape)
    {
        m_GlitchAt = t;
        m_GlitchLen = 0.06f + 0.08f * hash(t * 1.7f);
        m_GlitchAmp = 0.35f + 0.4f * hash(t * 2.3f);
        m_NextGlitch = t + (hash(t * 5.9f) < 0.1f ? 0.3f : 1.5f + 2.f * hash(t * 4.1f));
    }
    const float since = t - m_GlitchAt;
    time[0] = t;
    // Milder than the reload guides: the wheel is read at a glance.
    time[1] = tape ? 0.88f + 0.12f * hash(std::floor(t * 14.f)) : 1.f;
    time[2] = tape ? std::clamp((t - m_OpenT) / 0.15f, 0.f, 1.f) : 1.f;
    time[3] = (since >= 0.f && since < m_GlitchLen)
        ? m_GlitchAmp * (hash(std::floor(t * 30.f) * 0.71f) > 0.3f ? 1.f : 0.35f) : 0.f;
    // Shader seeds kept small (GPU sin loses precision on big numbers):
    // glitch rows change 24 times a second, the row wobble 30, the
    // tracking band drifts up through the wheel every ~14 s.
    noise[0] = std::fmod(std::floor(t * 24.f), 89.f) * 2.11f + 0.5f;
    noise[1] = (t * 0.07f - std::floor(t * 0.07f)) * 12.f - 6.f;
    noise[2] = std::fmod(std::floor(t * 30.f), 97.f) * 1.37f;
    noise[3] = tape ? 1.f : 0.f;
}

void bmvr::holo::Tape::Set(IDirect3DDevice9* device) const
{
    const Colours hud = HudColours();
    device->SetPixelShaderConstantF(0, time, 1);
    device->SetPixelShaderConstantF(1, hud.base, 1);
    device->SetPixelShaderConstantF(2, hud.hot, 1);
    device->SetPixelShaderConstantF(5, noise, 1);
}

void bmvr::holo::SetGlowState(IDirect3DDevice9* device)
{
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetTexture(0, nullptr);
}

void bmvr::holo::ShaderPair::Kick()
{
    int expect = kIdle;
    if (!m_State.compare_exchange_strong(expect, kCompiling, std::memory_order_acq_rel))
        return;
    std::thread([this] {
        HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");
        if (!dll)
            dll = LoadLibraryA("d3dcompiler_43.dll");
        auto compile = dll ? reinterpret_cast<pD3DCompile>(GetProcAddress(dll, "D3DCompile")) : nullptr;
        auto build = [&](const std::string& src, const char* target, std::vector<DWORD>& out) -> bool {
            ID3DBlob* code = nullptr;
            ID3DBlob* err = nullptr;
            const HRESULT hr = compile(src.data(), src.size(), m_Name, nullptr, nullptr, "main", target, 0, 0, &code, &err);
            const bool ok = SUCCEEDED(hr) && code && code->GetBufferSize() >= 4;
            if (ok)
            {
                out.resize((code->GetBufferSize() + 3) / 4);
                std::memcpy(out.data(), code->GetBufferPointer(), code->GetBufferSize());
            }
            else
                Game::logMsg("%s: %s compile failed: %s", m_Name, target,
                    err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            if (code)
                code->Release();
            if (err)
                err->Release();
            return ok;
        };
        if (!compile)
            Game::logMsg("%s: D3DCompile missing, %s", m_Name, m_Without);
        const bool ok = compile && build(m_VsSource, "vs_3_0", m_VsCode)
            && build(std::string(kShared) + m_PsSource, "ps_3_0", m_PsCode);
        m_State.store(ok ? kReady : kFailed, std::memory_order_release);
    }).detach();
}

bool bmvr::holo::ShaderPair::Ready(IDirect3DDevice9* device)
{
    if (m_State.load(std::memory_order_acquire) != kReady)
        return false;
    if (m_Device == device)
        return m_Vs && m_Ps;
    // A new device: the old shaders went with the old one.
    m_Device = device;
    m_Vs = nullptr;
    m_Ps = nullptr;
    const bool ok = SUCCEEDED(device->CreateVertexShader(m_VsCode.data(), &m_Vs)) && m_Vs
        && SUCCEEDED(device->CreatePixelShader(m_PsCode.data(), &m_Ps)) && m_Ps;
    Game::logMsg("%s: shaders %s%s", m_Name, ok ? "ready" : "unavailable, ", ok ? "" : m_Without);
    return ok;
}

bool bmvr::holo::ShaderPair::Bind(IDirect3DDevice9* device)
{
    if (!Ready(device))
        return false;
    device->SetVertexShader(m_Vs);
    device->SetPixelShader(m_Ps);
    const float depth[4] = { 1.f, -1.f, 0.f, 0.f };
    device->SetVertexShaderConstantF(1, depth, 1);
    return true;
}
